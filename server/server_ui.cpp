#include "common/net_util.h"

#include "server_ui.h"

#include "common/app_config.h"
#include "common/autostart.h"
#include "common/json.h"
#include "common/log.h"
#include "common/protocol.h"
#include "common/transfer_protocol.h"
#include "common/ui_theme.h"
#include "command_server.h"
#include "elevation.h"
#include "server_controller.h"
#include "sharing_session.h"
#include "transfer_server.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <memory>
#include <string>
#include <vector>

namespace rdp::server {
namespace {

constexpr wchar_t kClassName[] = L"RdpServerWindow";
constexpr wchar_t kWindowTitle[] = L"远程桌面 · 被控端";
constexpr int kRelayEditId = 1001;
constexpr int kKeyEditId = 1002;
constexpr int kAllowControlId = 1501;
constexpr int kAutostartId = 1502;
constexpr int kStartButtonId = 2001;
constexpr int kStopButtonId = 2002;
constexpr int kElevateButtonId = 2003;
// 通道帧投递到 UI 线程，由 CommandServer 解析
constexpr UINT kServerChannelFrameMessage = WM_APP + 20;
constexpr UINT kServerAutoStartMessage = WM_APP + 23;

struct ChannelFrame {
  long attendee_id = -1;
  std::string data;
};

// 启动参数由 RunServerUi 解析，WM_CREATE 读取
bool g_autostart_flag = false;
bool g_reconnect_flag = false;

enum class UiState {
  kIdle,
  kRunning,
  kError,
};

struct Layout {
  RECT title;
  RECT subtitle;
  RECT relay_label;
  RECT relay_frame;
  RECT relay_edit;
  RECT key_label;
  RECT key_frame;
  RECT key_edit;
  RECT allow_control;
  RECT autostart;
  RECT primary_button;
  RECT secondary_button;
  RECT elevate_button;
  RECT info;
  RECT status;
};

struct ServerUi {
  HWND hwnd = nullptr;
  HWND relay_edit = nullptr;
  HWND key_edit = nullptr;
  HWND allow_control = nullptr;
  HWND autostart = nullptr;
  HWND start_button = nullptr;
  HWND stop_button = nullptr;
  HWND elevate_button = nullptr;
  HFONT title_font = nullptr;
  HFONT body_font = nullptr;
  HFONT small_font = nullptr;
  HFONT button_font = nullptr;
  HBRUSH edit_brush = nullptr;
  UINT dpi = 96;
  Layout layout{};
  UiState state = UiState::kIdle;
  std::wstring status_text = L"未开始";
  COLORREF status_color = RGB(0xA9, 0xB4, 0xCA);
  int focused_edit = 0;
  std::unique_ptr<ServerController> controller;
  std::unique_ptr<SharingSession> sharing;
  std::unique_ptr<CommandServer> commands;
  std::unique_ptr<TransferServer> transfer;
  bool live_status_active = false;
  // 分享会话的邀请票据；断线后复用以避免重新创建会话
  std::wstring invitation_text;
  std::string invitation_address;
  uint16_t invitation_port = 0;
  UINT generation = 0;
  uint16_t local_rdp_port = 0;
  bool allow_control_enabled = false;
  bool autostart_enabled = false;
  bool reconnect_mode = false;
  bool start_on_show = false;
  bool elevated = false;
  bool elevating = false;
  std::uint32_t pending_elevate_msg_id = 0;
  long pending_elevate_attendee = -1;
  ULONGLONG start_tick = 0;
  std::wstring startup_notice;
};

// 临时诊断日志；正式实现移除
void SrvLog(const char* format, ...) {
  wchar_t enabled[8]{};
  if (GetEnvironmentVariableW(L"RDP_DIAG_LOG", enabled, 8) == 0) {
    return;
  }
  char buffer[384]{};
  va_list args;
  va_start(args, format);
  vsnprintf(buffer, sizeof(buffer), format, args);
  va_end(args);
  strcat_s(buffer, sizeof(buffer), "\r\n");

  wchar_t temp[MAX_PATH]{};
  if (GetTempPathW(MAX_PATH, temp) == 0) {
    return;
  }
  const std::wstring path = std::wstring(temp) + L"rdp_r2_poc\\server_ui.log";
  HANDLE file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr,
                            OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return;
  }
  DWORD written = 0;
  WriteFile(file, buffer, static_cast<DWORD>(strlen(buffer)), &written, nullptr);
  CloseHandle(file);
}

// 布局调试覆盖：RDP_UI_DPI=96/120/144，仅影响窗口与控件尺寸
UINT UiDpi(HWND hwnd) {
  UINT dpi = rdp::ui::GetSystemDpi(hwnd);
  wchar_t value[8]{};
  if (GetEnvironmentVariableW(L"RDP_UI_DPI", value, 8) > 0) {
    const int parsed = _wtoi(value);
    if (parsed >= 96 && parsed <= 192) {
      dpi = static_cast<UINT>(parsed);
    }
  }
  return dpi;
}

int S(const ServerUi* ui, int value) {
  return rdp::ui::ScaleForDpi(value, ui->dpi);
}

std::wstring GetText(HWND hwnd) {
  const int length = GetWindowTextLengthW(hwnd);
  if (length <= 0) {
    return {};
  }
  std::wstring text(static_cast<std::size_t>(length) + 1, L'\0');
  GetWindowTextW(hwnd, text.data(), length + 1);
  text.resize(static_cast<std::size_t>(length));
  return text;
}

std::wstring Trim(std::wstring text) {
  const auto not_space = [](wchar_t c) { return std::iswspace(c) == 0; };
  text.erase(text.begin(), std::find_if(text.begin(), text.end(), not_space));
  text.erase(std::find_if(text.rbegin(), text.rend(), not_space).base(), text.end());
  return text;
}

bool IsValidRelayAddress(const std::wstring& address) {
  const std::size_t colon = address.rfind(L':');
  if (colon == std::wstring::npos || colon == 0 || colon + 1 >= address.size()) {
    return false;
  }
  for (std::size_t i = colon + 1; i < address.size(); ++i) {
    if (address[i] < L'0' || address[i] > L'9') {
      return false;
    }
  }
  const int port = _wtoi(address.c_str() + colon + 1);
  return port > 0 && port <= 65535;
}

std::string NarrowAscii(const std::wstring& text);

bool ParseRelayAddress(const std::wstring& address, std::string* host, uint16_t* port) {
  if (!IsValidRelayAddress(address) || host == nullptr || port == nullptr) {
    return false;
  }
  const std::size_t colon = address.rfind(L':');
  *host = NarrowAscii(address.substr(0, colon));
  if (host->empty()) {
    return false;
  }
  *port = static_cast<uint16_t>(_wtoi(address.c_str() + colon + 1));
  return true;
}

std::string NarrowAscii(const std::wstring& text) {
  std::string result;
  result.reserve(text.size());
  for (wchar_t c : text) {
    if (c < 0x20 || c > 0x7E) {
      return {};
    }
    result.push_back(static_cast<char>(c));
  }
  return result;
}

RECT Inset(const RECT& rect, int x, int y) {
  return RECT{rect.left + x, rect.top + y, rect.right - x, rect.bottom - y};
}

Layout ComputeLayout(const ServerUi* ui) {
  Layout layout{};
  RECT client{};
  GetClientRect(ui->hwnd, &client);

  const int margin = S(ui, 28);
  const int label_height = S(ui, 18);
  const int frame_height = S(ui, 44);
  const int row_gap = S(ui, 14);
  const int button_height = S(ui, 40);
  const int status_height = S(ui, 34);
  const int width = client.right;

  int y = margin;
  layout.title = {margin, y, width - margin, y + S(ui, 34)};
  y = layout.title.bottom + S(ui, 2);
  layout.subtitle = {margin, y, width - margin, y + S(ui, 20)};
  y = layout.subtitle.bottom + S(ui, 22);

  layout.relay_label = {margin, y, width - margin, y + label_height};
  y += label_height + S(ui, 6);
  layout.relay_frame = {margin, y, width - margin, y + frame_height};
  layout.relay_edit = Inset(layout.relay_frame, S(ui, 14), S(ui, 10));
  y = layout.relay_frame.bottom + row_gap;

  layout.key_label = {margin, y, width - margin, y + label_height};
  y += label_height + S(ui, 6);
  layout.key_frame = {margin, y, width - margin, y + frame_height};
  layout.key_edit = Inset(layout.key_frame, S(ui, 14), S(ui, 10));
  y = layout.key_frame.bottom + S(ui, 16);

  layout.allow_control = {margin, y, width - margin, y + S(ui, 28)};
  y += S(ui, 28) + S(ui, 10);
  layout.autostart = {margin, y, width - margin, y + S(ui, 28)};
  y += S(ui, 28) + S(ui, 16);

  layout.primary_button = {margin, y, margin + S(ui, 128), y + button_height};
  layout.secondary_button = {layout.primary_button.right + S(ui, 12), y,
                             layout.primary_button.right + S(ui, 12) + S(ui, 104),
                             y + button_height};
  layout.elevate_button = {layout.secondary_button.right + S(ui, 12), y,
                           layout.secondary_button.right + S(ui, 12) + S(ui, 180),
                           y + button_height};
  y += button_height + S(ui, 20);

  layout.status = {margin, client.bottom - margin - status_height, width - margin,
                   client.bottom - margin};
  layout.info = {margin, y, width - margin, layout.status.top - S(ui, 18)};
  if (layout.info.bottom < layout.info.top) {
    layout.info.bottom = layout.info.top;
  }
  return layout;
}

void ApplyState(ServerUi* ui, UiState state, const std::wstring& text, COLORREF color) {
  ui->state = state;
  ui->status_text = text + (ui->elevated ? L" · 管理员" : L" · 标准用户");
  ui->status_color = color;

  const bool idle = state == UiState::kIdle || state == UiState::kError;
  EnableWindow(ui->start_button, idle ? TRUE : FALSE);
  EnableWindow(ui->stop_button, idle ? FALSE : TRUE);
  EnableWindow(ui->elevate_button, (!ui->elevated && !ui->elevating) ? TRUE : FALSE);
  InvalidateRect(ui->start_button, nullptr, TRUE);
  InvalidateRect(ui->stop_button, nullptr, TRUE);
  InvalidateRect(ui->elevate_button, nullptr, TRUE);
  InvalidateRect(ui->hwnd, &ui->layout.status, FALSE);
}

void CreateChildControls(ServerUi* ui) {
  HINSTANCE instance = GetModuleHandleW(nullptr);

  ui->relay_edit =
      CreateWindowExW(0, L"EDIT", L"127.0.0.1:9000",
                      WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | ES_LEFT, 0, 0, 0, 0, ui->hwnd,
                      reinterpret_cast<HMENU>(static_cast<INT_PTR>(kRelayEditId)), instance, nullptr);
  ui->key_edit =
      CreateWindowExW(0, L"EDIT", L"",
                      WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | ES_LEFT, 0, 0, 0, 0, ui->hwnd,
                      reinterpret_cast<HMENU>(static_cast<INT_PTR>(kKeyEditId)), instance, nullptr);
  ui->allow_control = CreateWindowExW(
      0, L"BUTTON", L"允许键鼠控制",
      WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, 0, 0, 0, 0, ui->hwnd,
      reinterpret_cast<HMENU>(static_cast<INT_PTR>(kAllowControlId)), instance, nullptr);
  ui->autostart = CreateWindowExW(
      0, L"BUTTON", L"登录时自动启动",
      WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, 0, 0, 0, 0, ui->hwnd,
      reinterpret_cast<HMENU>(static_cast<INT_PTR>(kAutostartId)), instance, nullptr);

  ui->start_button = CreateWindowExW(
      0, L"BUTTON", L"开始分享",
      WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, 0, 0, 0, 0, ui->hwnd,
      reinterpret_cast<HMENU>(static_cast<INT_PTR>(kStartButtonId)), instance, nullptr);
  ui->stop_button = CreateWindowExW(
      0, L"BUTTON", L"停 止",
      WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, 0, 0, 0, 0, ui->hwnd,
      reinterpret_cast<HMENU>(static_cast<INT_PTR>(kStopButtonId)), instance, nullptr);
  ui->elevate_button = CreateWindowExW(
      0, L"BUTTON", L"以管理员身份重启",
      WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, 0, 0, 0, 0, ui->hwnd,
      reinterpret_cast<HMENU>(static_cast<INT_PTR>(kElevateButtonId)), instance, nullptr);

  SendMessageW(ui->relay_edit, WM_SETFONT, reinterpret_cast<WPARAM>(ui->body_font), TRUE);
  SendMessageW(ui->key_edit, WM_SETFONT, reinterpret_cast<WPARAM>(ui->body_font), TRUE);
  SendMessageW(ui->allow_control, WM_SETFONT, reinterpret_cast<WPARAM>(ui->body_font), TRUE);
  SendMessageW(ui->autostart, WM_SETFONT, reinterpret_cast<WPARAM>(ui->body_font), TRUE);
  SendMessageW(ui->start_button, WM_SETFONT, reinterpret_cast<WPARAM>(ui->button_font), TRUE);
  SendMessageW(ui->stop_button, WM_SETFONT, reinterpret_cast<WPARAM>(ui->button_font), TRUE);
  SendMessageW(ui->elevate_button, WM_SETFONT, reinterpret_cast<WPARAM>(ui->button_font), TRUE);
  EnableWindow(ui->elevate_button, ui->elevated ? FALSE : TRUE);
  SendMessageW(ui->relay_edit, EM_SETLIMITTEXT, 128, 0);
  SendMessageW(ui->key_edit, EM_SETLIMITTEXT, 64, 0);
}

void MoveControls(ServerUi* ui) {
  MoveWindow(ui->relay_edit, ui->layout.relay_edit.left, ui->layout.relay_edit.top,
             ui->layout.relay_edit.right - ui->layout.relay_edit.left,
             ui->layout.relay_edit.bottom - ui->layout.relay_edit.top, TRUE);
  MoveWindow(ui->key_edit, ui->layout.key_edit.left, ui->layout.key_edit.top,
             ui->layout.key_edit.right - ui->layout.key_edit.left,
             ui->layout.key_edit.bottom - ui->layout.key_edit.top, TRUE);
  MoveWindow(ui->allow_control, ui->layout.allow_control.left, ui->layout.allow_control.top,
             ui->layout.allow_control.right - ui->layout.allow_control.left,
             ui->layout.allow_control.bottom - ui->layout.allow_control.top, TRUE);
  MoveWindow(ui->autostart, ui->layout.autostart.left, ui->layout.autostart.top,
             ui->layout.autostart.right - ui->layout.autostart.left,
             ui->layout.autostart.bottom - ui->layout.autostart.top, TRUE);
  MoveWindow(ui->start_button, ui->layout.primary_button.left, ui->layout.primary_button.top,
             ui->layout.primary_button.right - ui->layout.primary_button.left,
             ui->layout.primary_button.bottom - ui->layout.primary_button.top, TRUE);
  MoveWindow(ui->stop_button, ui->layout.secondary_button.left, ui->layout.secondary_button.top,
             ui->layout.secondary_button.right - ui->layout.secondary_button.left,
             ui->layout.secondary_button.bottom - ui->layout.secondary_button.top, TRUE);
  MoveWindow(ui->elevate_button, ui->layout.elevate_button.left, ui->layout.elevate_button.top,
             ui->layout.elevate_button.right - ui->layout.elevate_button.left,
             ui->layout.elevate_button.bottom - ui->layout.elevate_button.top, TRUE);
}

void PaintServer(ServerUi* ui) {
  PAINTSTRUCT ps{};
  HDC hdc = BeginPaint(ui->hwnd, &ps);

  RECT client{};
  GetClientRect(ui->hwnd, &client);
  HDC memory = CreateCompatibleDC(hdc);
  HBITMAP bitmap = CreateCompatibleBitmap(hdc, client.right, client.bottom);
  HGDIOBJ old_bitmap = SelectObject(memory, bitmap);
  SetBkMode(memory, TRANSPARENT);

  rdp::ui::PaintWindowBackground(ui->hwnd, memory, client);

  const rdp::ui::Theme& theme = rdp::ui::GetTheme();
  const bool high_contrast = rdp::ui::IsHighContrastEnabled();
  const COLORREF title_color = high_contrast ? GetSysColor(COLOR_WINDOWTEXT) : theme.text;
  const COLORREF muted_color = high_contrast ? GetSysColor(COLOR_WINDOWTEXT) : theme.text_muted;

  rdp::ui::DrawTextLine(memory, ui->layout.title, ui->title_font, title_color,
                        L"开始桌面分享", DT_LEFT | DT_VCENTER | DT_SINGLELINE);
  rdp::ui::DrawTextLine(memory, ui->layout.subtitle, ui->small_font, muted_color,
                        L"创建桌面分享，等待主控端凭相同密钥接入",
                        DT_LEFT | DT_VCENTER | DT_SINGLELINE);

  rdp::ui::DrawTextLine(memory, ui->layout.relay_label, ui->small_font, muted_color, L"中转地址",
                        DT_LEFT | DT_VCENTER | DT_SINGLELINE);
  rdp::ui::DrawInputFrame(memory, ui->layout.relay_frame, S(ui, 10),
                          ui->focused_edit == kRelayEditId, true);

  rdp::ui::DrawTextLine(memory, ui->layout.key_label, ui->small_font, muted_color, L"密钥",
                        DT_LEFT | DT_VCENTER | DT_SINGLELINE);
  rdp::ui::DrawInputFrame(memory, ui->layout.key_frame, S(ui, 10),
                          ui->focused_edit == kKeyEditId, true);

  rdp::ui::DrawInfoPanel(
      memory, ui->layout.info, ui->small_font,
      L"被控端说明\n"
      L"· 开始分享后创建桌面分享会话，并下发邀请票据\n"
      L"· 主控端凭相同密钥经中转接入\n"
      L"· 支持多位主控同时观看，同一时刻仅一位可控\n"
      L"· 侧信道 RDPCTL 仅接受当前控制者的白名单指令");

  rdp::ui::DrawStatusBar(memory, ui->layout.status, ui->small_font, ui->status_color,
                         ui->status_text);

  BitBlt(hdc, 0, 0, client.right, client.bottom, memory, 0, 0, SRCCOPY);

  SelectObject(memory, old_bitmap);
  DeleteObject(bitmap);
  DeleteDC(memory);
  EndPaint(ui->hwnd, &ps);
}

std::wstring ExePath() {
  wchar_t buffer[MAX_PATH]{};
  const DWORD length = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
  return length == 0 || length >= MAX_PATH ? std::wstring() : std::wstring(buffer, length);
}

void SaveConfig(ServerUi* ui, bool quiet) {
  rdp::config::ServerConfig config;
  config.relay_address = Trim(GetText(ui->relay_edit));
  config.key = Trim(GetText(ui->key_edit));
  config.allow_control = ui->allow_control_enabled;
  config.autostart = ui->autostart_enabled;
  std::wstring error;
  if (!rdp::config::SaveServerConfig(config, &error) && !error.empty()) {
    if (!quiet) {
      MessageBoxW(ui->hwnd, error.c_str(), L"配置保存失败", MB_ICONWARNING);
    } else {
      ui->status_text += L"（配置保存失败）";
      InvalidateRect(ui->hwnd, &ui->layout.status, FALSE);
    }
    rdp::log::Warn(L"server: save config failed");
  }
}

rdp::json::Value BuildStatus(ServerUi* ui) {
  rdp::json::Value data = rdp::json::Value::Object();
  data.Set("app", rdp::json::Value(std::string("server")));
  data.Set("version", rdp::json::Value(std::string("R2")));
  data.Set("pid", rdp::json::Value(static_cast<double>(GetCurrentProcessId())));
  data.Set("admin", rdp::json::Value(IsProcessElevated()));
  data.Set("viewers", rdp::json::Value(static_cast<double>(
                          ui->sharing != nullptr ? ui->sharing->attendee_count() : 0)));
  data.Set("allow_control",
           rdp::json::Value(ui->sharing != nullptr && ui->sharing->allow_control()));
  data.Set("controller",
           rdp::json::Value(ui->sharing != nullptr && ui->sharing->has_controller()));
  data.Set("sharing", rdp::json::Value(ui->sharing != nullptr));
  const ULONGLONG uptime =
      ui->start_tick == 0 ? 0 : (GetTickCount64() - ui->start_tick) / 1000;
  data.Set("uptime_s", rdp::json::Value(static_cast<double>(uptime)));
  return data;
}

void BeginElevation(ServerUi* ui, std::uint32_t msg_id, long attendee_id) {
  if (ui->elevated || ui->elevating) {
    return;
  }
  ui->elevating = true;
  ui->pending_elevate_msg_id = msg_id;
  ui->pending_elevate_attendee = attendee_id;
  EnableWindow(ui->elevate_button, FALSE);
  StartElevationThread(ui->hwnd, ui->generation);
}

// 释放分享会话及其邀请票据
void ReleaseSharing(ServerUi* ui) {
  if (ui->transfer != nullptr) {
    ui->transfer->Abort();
    ui->transfer.reset();
  }
  if (ui->commands != nullptr) {
    ui->commands->StopDebug();
    ui->commands->Stop();
    ui->commands.reset();
  }
  ui->sharing.reset();
  ui->invitation_text.clear();
  ui->invitation_address.clear();
  ui->invitation_port = 0;
  ui->local_rdp_port = 0;
}

// 统一刷新运行状态：在线主控数量 + 控制权归属
void UpdateRunningStatus(ServerUi* ui) {
  const rdp::ui::Theme& theme = rdp::ui::GetTheme();
  std::size_t count = 0;
  bool has_controller = false;
  if (ui->sharing != nullptr) {
    count = ui->sharing->attendee_count();
    has_controller = ui->sharing->has_controller();
  } else if (ui->controller != nullptr) {
    count = ui->controller->ViewerCount();
  }

  if (count == 0) {
    ApplyState(ui, UiState::kRunning, L"等待主控连接…", theme.primary_start);
    return;
  }

  std::wstring text = L"已连接 " + std::to_wstring(count) + L" 位主控";
  text += has_controller ? L"，控制权：第 1 位主控" : L"，仅观看";
  ApplyState(ui, UiState::kRunning, text, theme.success);
}

// 传输/诊断期间覆盖状态栏；结束后恢复在线人数状态
void UpdateLiveStatus(ServerUi* ui) {
  const bool transfer_busy = ui->transfer != nullptr && ui->transfer->busy();
  const bool command_busy = ui->commands != nullptr && ui->commands->busy();
  if (!transfer_busy && !command_busy) {
    if (ui->live_status_active) {
      ui->live_status_active = false;
      UpdateRunningStatus(ui);
    }
    return;
  }
  if (ui->state != UiState::kRunning) {
    return;
  }
  std::wstring text;
  if (transfer_busy) {
    const std::uint64_t total = ui->transfer->total_bytes();
    const std::uint64_t done = ui->transfer->progress_bytes();
    const int percent = total > 0 ? static_cast<int>(done * 100 / total) : 0;
    text = ui->transfer->receiving() ? L"接收传输 " : L"发送传输 ";
    text += std::to_wstring(percent) + L"%";
  } else {
    text = ui->commands != nullptr ? ui->commands->CurrentActivity() : std::wstring();
    if (text.empty()) {
      text = L"执行诊断命令…";
    }
  }
  text += ui->elevated ? L" · 管理员" : L" · 标准用户";
  ui->live_status_active = true;
  if (ui->status_text != text) {
    ui->status_text = text;
    InvalidateRect(ui->hwnd, &ui->layout.status, FALSE);
  }
}

void OnPaired(ServerUi* ui) {
  if (ui->controller == nullptr || ui->sharing != nullptr) {
    return;
  }

  auto sharing = std::make_unique<SharingSession>();
  sharing->SetEventCallback([ui](SharingEvent event, const std::wstring& name, long level) {
    if (ui->sharing == nullptr) {
      return;
    }
    (void)event;
    (void)name;
    (void)level;
    UpdateRunningStatus(ui);
  });
  sharing->SetChannelDataCallback([ui](long attendee_id, const std::string& frame) {
    auto* copy = new ChannelFrame{attendee_id, frame};
    if (PostMessageW(ui->hwnd, kServerChannelFrameMessage, 0,
                     reinterpret_cast<LPARAM>(copy)) == FALSE) {
      delete copy;
    }
  });

  std::wstring invitation;
  std::wstring error;
  std::string local_address;
  uint16_t local_port = 0;
  if (!sharing->Open(&invitation, &local_address, &local_port, &error)) {
    ApplyState(ui, UiState::kError, error.empty() ? L"创建分享会话失败" : error,
               rdp::ui::GetTheme().error);
    if (ui->controller != nullptr) {
      ui->controller->Stop();
      ui->controller.reset();
    }
    return;
  }

  std::wstring control_error;
  SrvLog("paired allow=%d attendees=%zu", ui->allow_control_enabled ? 1 : 0,
         sharing->attendee_count());
  sharing->SetAllowControl(ui->allow_control_enabled, &control_error);
  const bool side_channel = sharing->has_side_channel();
  ui->sharing = std::move(sharing);
  ui->transfer = std::make_unique<TransferServer>(
      [ui](long attendee_id, std::uint32_t msg_id, const std::string& json) {
        if (ui->sharing != nullptr) {
          ui->sharing->SendChannelData(attendee_id, msg_id, json, nullptr);
        }
      },
      [ui](long attendee_id, const std::string& message, std::wstring* error) {
        return ui->sharing != nullptr && ui->sharing->SendChannelRaw(attendee_id, message, error);
      },
      [ui]() { return ui->commands != nullptr && ui->commands->busy(); });
  ui->transfer->SetLegacyChannel(ui->sharing->channel_legacy());
  ui->local_rdp_port = local_port;
  ui->invitation_text = invitation;
  ui->invitation_address = local_address;
  ui->invitation_port = local_port;

  ui->commands = std::make_unique<CommandServer>(
      ui->hwnd,
      [ui](long attendee_id, std::uint32_t msg_id, const std::string& json) {
        if (ui->sharing != nullptr) {
          std::wstring send_error;
          ui->sharing->SendChannelData(attendee_id, msg_id, json, &send_error);
        }
      },
      [ui]() -> long {
        return ui->sharing != nullptr ? ui->sharing->controller_attendee_id() : -1;
      },
      [ui]() { return BuildStatus(ui); },
      []() { return IsProcessElevated(); },
      [ui]() { return ui->transfer != nullptr && ui->transfer->busy(); });
  ui->commands->SetTransferHandler(
      [ui](long attendee_id, const rdp::command::Request& request) {
        return ui->transfer != nullptr && ui->transfer->HandleCommand(attendee_id, request);
      });
  ui->commands->SetSessionProvider([ui]() {
    SnapshotSessionState state;
    if (ui->sharing != nullptr) {
      state.sharing = true;
      state.viewers = static_cast<int>(ui->sharing->attendee_count());
      state.has_controller = ui->sharing->has_controller();
    }
    return state;
  });
  ui->commands->Start();

  if (ui->controller != nullptr) {
    ui->controller->ProvideInvitation(invitation, local_address, local_port);
  }
  ApplyState(ui, UiState::kRunning,
             side_channel ? L"等待主控连接…" : L"等待主控连接…（侧信道不可用）",
             rdp::ui::GetTheme().primary_start);
  rdp::log::Info(L"server: sharing session opened");
}

void OnStart(ServerUi* ui) {
  const std::wstring relay = Trim(GetText(ui->relay_edit));
  const std::wstring key_text = Trim(GetText(ui->key_edit));
  const std::string key = NarrowAscii(key_text);
  const rdp::ui::Theme& theme = rdp::ui::GetTheme();

  if (!IsValidRelayAddress(relay)) {
    ApplyState(ui, UiState::kError, L"中转地址应形如 127.0.0.1:9000", theme.error);
    rdp::log::Warn(L"server: invalid relay address");
    return;
  }
  if (!rdp::protocol::IsValidKey(key)) {
    ApplyState(ui, UiState::kError, L"密钥只能包含字母、数字、下划线、短横线（1–64 位）",
               theme.error);
    rdp::log::Warn(L"server: invalid key");
    return;
  }

  std::string host;
  uint16_t port = 0;
  if (!ParseRelayAddress(relay, &host, &port)) {
    ApplyState(ui, UiState::kError, L"中转地址解析失败", theme.error);
    return;
  }

  SrvLog("start allow=%d", ui->allow_control_enabled ? 1 : 0);
  SaveConfig(ui, false);
  ui->start_tick = GetTickCount64();
  ui->generation += 1;
  if (ui->controller == nullptr) {
    ui->controller = std::make_unique<ServerController>(ui->hwnd);
  }
  ui->controller->Start(host, port, key, ui->generation, ui->reconnect_mode);
  // 分享会话仍有效时复用原邀请票据，只重建中转连接（Win7 无法重复创建会话）
  if (ui->sharing != nullptr && !ui->invitation_text.empty()) {
    ui->controller->ProvideInvitation(ui->invitation_text, ui->invitation_address,
                                      ui->invitation_port);
  }
  ApplyState(ui, UiState::kRunning, L"正在连接中转并等待主控…", theme.primary_start);
  rdp::log::Info(L"server: start requested");
}

void OnStop(ServerUi* ui) {
  ui->generation += 1;
  if (ui->controller != nullptr) {
    ui->controller->Stop();
    ui->controller.reset();
  }
  ReleaseSharing(ui);
  ApplyState(ui, UiState::kIdle, L"未开始", rdp::ui::GetTheme().idle);
  rdp::log::Info(L"server: stopped by user");
}

void OnCommand(ServerUi* ui, WPARAM wparam) {
  const int id = LOWORD(wparam);
  const int code = HIWORD(wparam);

  if (id == kRelayEditId || id == kKeyEditId) {
    if (code == EN_SETFOCUS) {
      ui->focused_edit = id;
      InvalidateRect(ui->hwnd, &ui->layout.relay_frame, FALSE);
      InvalidateRect(ui->hwnd, &ui->layout.key_frame, FALSE);
    } else if (code == EN_KILLFOCUS) {
      ui->focused_edit = 0;
      InvalidateRect(ui->hwnd, &ui->layout.relay_frame, FALSE);
      InvalidateRect(ui->hwnd, &ui->layout.key_frame, FALSE);
    }
    return;
  }

  if (code != BN_CLICKED) {
    return;
  }
  if (id == kStartButtonId) {
    OnStart(ui);
  } else if (id == kStopButtonId) {
    OnStop(ui);
  } else if (id == kAllowControlId) {
    // 自绘按钮无内建勾选状态，由父窗口维护
    ui->allow_control_enabled = !ui->allow_control_enabled;
    SrvLog("allow toggle -> %d", ui->allow_control_enabled ? 1 : 0);
    if (ui->sharing != nullptr) {
      std::wstring error;
      ui->sharing->SetAllowControl(ui->allow_control_enabled, &error);
      if (ui->state == UiState::kRunning) {
        UpdateRunningStatus(ui);
      }
    }
    SaveConfig(ui, true);
    InvalidateRect(ui->allow_control, nullptr, TRUE);
  } else if (id == kAutostartId) {
    const bool enable = !ui->autostart_enabled;
    std::wstring error;
    if (!rdp::autostart::SetEnabled(enable, ExePath(), &error)) {
      ApplyState(ui, ui->state, error, rdp::ui::GetTheme().error);
      InvalidateRect(ui->autostart, nullptr, TRUE);
      return;
    }
    ui->autostart_enabled = enable;
    SaveConfig(ui, true);
    InvalidateRect(ui->autostart, nullptr, TRUE);
  } else if (id == kElevateButtonId) {
    if (ui->elevated || ui->elevating) {
      return;
    }
    if (MessageBoxW(ui->hwnd, L"将断开当前连接并以管理员身份重启，是否继续？", L"提权确认",
                    MB_ICONQUESTION | MB_YESNO) != IDYES) {
      return;
    }
    BeginElevation(ui, 0, -1);
  }
}

void OnDrawItem(ServerUi* ui, LPARAM lparam) {
  auto* item = reinterpret_cast<DRAWITEMSTRUCT*>(lparam);
  if (item->CtlID != kStartButtonId && item->CtlID != kStopButtonId &&
      item->CtlID != kAllowControlId && item->CtlID != kAutostartId &&
      item->CtlID != kElevateButtonId) {
    return;
  }

  rdp::ui::FillControlBackground(ui->hwnd, item->hwndItem, item->hDC, item->rcItem);

  wchar_t text[128]{};
  GetWindowTextW(item->hwndItem, text, 128);

  if (item->CtlID == kAllowControlId || item->CtlID == kAutostartId) {
    const bool checked = item->CtlID == kAllowControlId ? ui->allow_control_enabled
                                                        : ui->autostart_enabled;
    rdp::ui::DrawCheckBox(item->hDC, item->rcItem, text, ui->body_font, checked,
                          (item->itemState & ODS_DISABLED) == 0,
                          (item->itemState & ODS_FOCUS) != 0);
    return;
  }

  rdp::ui::DrawGlossButton(item->hDC, item->rcItem, text, ui->button_font,
                           item->CtlID == kStartButtonId,
                           (item->itemState & ODS_SELECTED) != 0,
                           (item->itemState & ODS_DISABLED) == 0,
                           (item->itemState & ODS_FOCUS) != 0);
}

void DestroyUi(ServerUi* ui) {
  if (ui->title_font != nullptr) {
    DeleteObject(ui->title_font);
  }
  if (ui->body_font != nullptr) {
    DeleteObject(ui->body_font);
  }
  if (ui->small_font != nullptr) {
    DeleteObject(ui->small_font);
  }
  if (ui->button_font != nullptr) {
    DeleteObject(ui->button_font);
  }
  if (ui->edit_brush != nullptr) {
    DeleteObject(ui->edit_brush);
  }
  delete ui;
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
  auto* ui = reinterpret_cast<ServerUi*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

  switch (message) {
    case WM_CREATE: {
      auto* created = new ServerUi();
      created->hwnd = hwnd;
      created->dpi = UiDpi(hwnd);
      created->title_font = rdp::ui::CreateUiFont(created->dpi, 18, true);
      created->body_font = rdp::ui::CreateUiFont(created->dpi, 10, false);
      created->small_font = rdp::ui::CreateUiFont(created->dpi, 9, false);
      created->button_font = rdp::ui::CreateUiFont(created->dpi, 10, true);
      created->edit_brush = CreateSolidBrush(RGB(0xFF, 0xFF, 0xFF));
      created->elevated = IsProcessElevated();
      created->autostart_enabled = rdp::autostart::IsEnabled();
      created->reconnect_mode = g_reconnect_flag;
      created->start_on_show = g_autostart_flag || g_reconnect_flag;
      created->start_tick = GetTickCount64();
      SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(created));
      CreateChildControls(created);
      created->layout = ComputeLayout(created);
      MoveControls(created);
      SetTimer(hwnd, 1, 200, nullptr);

      rdp::config::ServerConfig config;
      std::wstring config_error;
      if (rdp::config::LoadServerConfig(&config, &config_error)) {
        if (!config.relay_address.empty()) {
          SetWindowTextW(created->relay_edit, config.relay_address.c_str());
        }
        if (!config.key.empty()) {
          SetWindowTextW(created->key_edit, config.key.c_str());
        }
        created->allow_control_enabled = config.allow_control;
      }
      ApplyState(created, UiState::kIdle,
                 config_error.empty() ? L"未开始" : (L"未开始（" + config_error + L"）"),
                 config_error.empty() ? rdp::ui::GetTheme().idle : rdp::ui::GetTheme().warning);
      InvalidateRect(created->allow_control, nullptr, TRUE);
      InvalidateRect(created->autostart, nullptr, TRUE);
      return 0;
    }
    case WM_SIZE: {
      if (ui != nullptr) {
        ui->layout = ComputeLayout(ui);
        MoveControls(ui);
        InvalidateRect(hwnd, nullptr, FALSE);
      }
      return 0;
    }
    case WM_ERASEBKGND:
      return 1;
    case WM_PAINT:
      if (ui != nullptr) {
        PaintServer(ui);
        return 0;
      }
      break;
    case WM_DRAWITEM:
      if (ui != nullptr) {
        OnDrawItem(ui, lparam);
        return TRUE;
      }
      break;
    case WM_COMMAND:
      if (ui != nullptr) {
        OnCommand(ui, wparam);
      }
      return 0;
    case kServerPairedMessage:
      if (ui != nullptr && static_cast<UINT>(wparam) == ui->generation) {
        OnPaired(ui);
      }
      return 0;
    case kServerViewingMessage:
      if (ui != nullptr && static_cast<UINT>(wparam) == ui->generation) {
        UpdateRunningStatus(ui);
      }
      return 0;
    case kServerViewersChangedMessage:
      if (ui != nullptr && static_cast<UINT>(wparam) == ui->generation) {
        if (ui->sharing != nullptr) {
          UpdateRunningStatus(ui);
        }
      }
      return 0;
    case kServerViewerAttachedMessage:
      if (ui != nullptr && static_cast<UINT>(lparam) == ui->generation &&
          ui->sharing != nullptr) {
        ui->sharing->ExpectViewer(static_cast<unsigned int>(wparam));
      }
      return 0;
    case kServerViewerDetachedMessage:
      if (ui != nullptr && static_cast<UINT>(lparam) == ui->generation) {
        if (ui->sharing != nullptr) {
          // 中继侧 viewer 断开：立即中止其未完成的传输（兜底为块超时）
          const long attendee_id = ui->sharing->TerminateViewer(static_cast<unsigned int>(wparam));
          if (ui->transfer != nullptr && attendee_id >= 0) {
            ui->transfer->AbortFor(attendee_id);
          }
          UpdateRunningStatus(ui);
        }
      }
      return 0;
    case kServerChannelFrameMessage: {
      auto* frame = reinterpret_cast<ChannelFrame*>(lparam);
      if (frame == nullptr) {
        return 0;
      }
      if (ui != nullptr && ui->transfer != nullptr &&
          rdp::transfer::IsTransferMessage(frame->data)) {
        ui->transfer->HandleFrame(frame->attendee_id, frame->data);
      } else if (ui != nullptr && ui->commands != nullptr) {
        ui->commands->HandleFrame(frame->attendee_id, frame->data);
      }
      delete frame;
      return 0;
    }
    case kCommandReplyMessage: {
      auto* reply = reinterpret_cast<CommandReply*>(lparam);
      if (ui != nullptr && ui->sharing != nullptr && reply != nullptr) {
        std::wstring send_error;
        ui->sharing->SendChannelData(reply->attendee_id, reply->msg_id, reply->json, &send_error);
      }
      delete reply;
      return 0;
    }
    case kCommandElevateMessage: {
      auto* request = reinterpret_cast<ElevateRequest*>(lparam);
      if (ui != nullptr && request != nullptr) {
        BeginElevation(ui, request->msg_id, request->attendee_id);
      }
      delete request;
      return 0;
    }
    case kElevateLaunchedMessage:
      if (ui != nullptr && static_cast<UINT>(wparam) == ui->generation) {
        SrvLog("elevate launched, exiting low-priv process");
        if (ui->controller != nullptr) {
          ui->controller->Stop();
          ui->controller.reset();
        }
        ReleaseSharing(ui);
        DestroyWindow(hwnd);
      }
      return 0;
    case kElevateFailedMessage:
      if (ui != nullptr && static_cast<UINT>(wparam) == ui->generation) {
        const DWORD code = static_cast<DWORD>(lparam);
        SrvLog("elevate failed code=%lu", static_cast<unsigned long>(code));
        const bool cancelled = code == ERROR_CANCELLED;
        ui->elevating = false;
        EnableWindow(ui->elevate_button, ui->elevated ? FALSE : TRUE);
        std::wstring text = cancelled ? L"已取消提权" : L"提权失败";
        if (!cancelled) {
          wchar_t buffer[96]{};
          swprintf_s(buffer, L"提权失败 (0x%08lX)", static_cast<unsigned long>(code));
          text = buffer;
        }
        ApplyState(ui, ui->state == UiState::kRunning ? UiState::kRunning : UiState::kIdle, text,
                   cancelled ? rdp::ui::GetTheme().warning : rdp::ui::GetTheme().error);
        if (ui->pending_elevate_msg_id != 0 && ui->commands != nullptr) {
          if (cancelled) {
            ui->commands->ReplyCancelled(ui->pending_elevate_msg_id,
                                         ui->pending_elevate_attendee);
          } else {
            ui->commands->ReplyError(ui->pending_elevate_msg_id, ui->pending_elevate_attendee,
                                     "E_ELEVATE", "提权失败");
          }
        }
        ui->pending_elevate_msg_id = 0;
        ui->pending_elevate_attendee = -1;
      }
      return 0;
    case kServerAutoStartMessage:
      if (ui != nullptr && ui->start_on_show) {
        ui->start_on_show = false;
        OnStart(ui);
      }
      return 0;
    case kServerErrorMessage:
      if (ui != nullptr && static_cast<UINT>(wparam) == ui->generation) {
        std::wstring error_text =
            ui->controller != nullptr ? ui->controller->LastError() : L"分享失败";
        if (error_text.empty()) {
          error_text = L"分享失败";
        }
        ui->generation += 1;
        ui->controller.reset();
        if (ui->sharing != nullptr && !ui->invitation_text.empty()) {
          // 保留分享会话，允许点击“开始分享”复用邀请重试
          ApplyState(ui, UiState::kError, error_text + L"；可点击“开始分享”重试",
                     rdp::ui::GetTheme().error);
          EnableWindow(ui->stop_button, TRUE);
          return 0;
        }
        ReleaseSharing(ui);
        ApplyState(ui, UiState::kError, error_text, rdp::ui::GetTheme().error);
      }
      return 0;
    case kServerDisconnectedMessage:
      if (ui != nullptr && static_cast<UINT>(wparam) == ui->generation) {
        ui->generation += 1;
        if (ui->controller != nullptr) {
          ui->controller->Stop();
          ui->controller.reset();
        }
        // 主控断开后自动恢复等待：保留分享会话并复用邀请，便于其手动重连
        OnStart(ui);
      }
      return 0;
    case WM_CTLCOLOREDIT: {
      HDC dc = reinterpret_cast<HDC>(wparam);
      if (rdp::ui::IsHighContrastEnabled()) {
        // 高对比度下使用系统窗口色，避免白字白底
        SetTextColor(dc, GetSysColor(COLOR_WINDOWTEXT));
        SetBkColor(dc, GetSysColor(COLOR_WINDOW));
        return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_WINDOW));
      }
      SetTextColor(dc, GetSysColor(COLOR_WINDOWTEXT));
      SetBkColor(dc, RGB(0xFF, 0xFF, 0xFF));
      return reinterpret_cast<LRESULT>(ui != nullptr && ui->edit_brush != nullptr
                                           ? ui->edit_brush
                                           : GetSysColorBrush(COLOR_WINDOW));
    }
    case WM_GETMINMAXINFO: {
      auto* info = reinterpret_cast<MINMAXINFO*>(lparam);
      if (ui != nullptr) {
        info->ptMinTrackSize.x = S(ui, 600);
        info->ptMinTrackSize.y = S(ui, 600);
      }
      return 0;
    }
    case WM_TIMER:
      if (ui != nullptr && wparam == 1) {
        if (ui->transfer != nullptr) {
          ui->transfer->OnTick(GetTickCount64());
        }
        UpdateLiveStatus(ui);
      }
      return 0;
    case WM_DESTROY:
      if (ui != nullptr) {
        KillTimer(hwnd, 1);
        if (ui->controller != nullptr) {
          ui->controller->Stop();
          ui->controller.reset();
        }
        ReleaseSharing(ui);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        DestroyUi(ui);
      }
      PostQuitMessage(0);
      return 0;
    default:
      break;
  }
  return DefWindowProcW(hwnd, message, wparam, lparam);
}

}  // namespace

int RunServerUi(HINSTANCE instance) {
  int argc = 0;
  LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  if (argv != nullptr) {
    for (int index = 1; index < argc; ++index) {
      if (wcscmp(argv[index], L"--autostart") == 0) {
        g_autostart_flag = true;
      } else if (wcscmp(argv[index], L"--reconnect") == 0) {
        g_reconnect_flag = true;
      }
    }
    LocalFree(argv);
  }

  const HRESULT com_result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  const bool winsock_ready = rdp::net::InitializeWinsock();
  rdp::ui::InitializeTheme();

  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.style = CS_HREDRAW | CS_VREDRAW;
  wc.lpfnWndProc = WndProc;
  wc.hInstance = instance;
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.lpszClassName = kClassName;
  if (RegisterClassExW(&wc) == 0) {
    return 1;
  }

  const UINT dpi = UiDpi(nullptr);
  RECT window_rect{0, 0, rdp::ui::ScaleForDpi(640, dpi), rdp::ui::ScaleForDpi(620, dpi)};
  AdjustWindowRectEx(&window_rect, WS_OVERLAPPEDWINDOW, FALSE, 0);
  rdp::ui::FitWindowToWorkArea(&window_rect);

  HWND hwnd = CreateWindowExW(0, kClassName, kWindowTitle, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                              window_rect.left, window_rect.top,
                              window_rect.right - window_rect.left,
                              window_rect.bottom - window_rect.top, nullptr, nullptr, instance,
                              nullptr);
  if (hwnd == nullptr) {
    rdp::ui::ShutdownTheme();
    return 1;
  }

  ShowWindow(hwnd, SW_SHOW);
  UpdateWindow(hwnd);
  if (g_autostart_flag || g_reconnect_flag) {
    PostMessageW(hwnd, kServerAutoStartMessage, 0, 0);
  }
  rdp::log::Info(L"server: ui ready");

  MSG msg{};
  while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }

  rdp::ui::ShutdownTheme();
  if (winsock_ready) {
    rdp::net::ShutdownWinsock();
  }
  if (SUCCEEDED(com_result)) {
    CoUninitialize();
  }
  return 0;
}

}  // namespace rdp::server
