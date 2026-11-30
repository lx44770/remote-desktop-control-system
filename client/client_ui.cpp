#include "common/net_util.h"

#include "client_ui.h"

#include "client_controller.h"
#include "command_client.h"
#include "common/app_config.h"
#include "common/backup_archive.h"
#include "common/channel_codec.h"
#include "common/crypto.h"
#include "common/json.h"
#include "common/log.h"
#include "common/monitor_info.h"
#include "common/protocol.h"
#include "common/r4_protocol.h"
#include "common/shell_commands.h"
#include "common/ui_theme.h"
#include "r3_tools_window.h"
#include "transfer_client.h"
#include "viewer_host.h"

#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstring>
#include <cwctype>
#include <memory>
#include <string>
#include <vector>

namespace rdp::client {
namespace {

constexpr wchar_t kClassName[] = L"RdpClientWindow";
constexpr wchar_t kWindowTitle[] = L"远程桌面 · 主控端";
constexpr int kRelayEditId = 1001;
constexpr int kKeyEditId = 1002;
constexpr int kUrlEditId = 1003;
constexpr int kShaEditId = 1004;
constexpr int kConnectButtonId = 2001;
constexpr int kDisconnectButtonId = 2002;
constexpr int kDownloadButtonId = 2003;
constexpr int kExecButtonId = 2004;
constexpr int kStatusButtonId = 2005;
constexpr int kElevateButtonId = 2006;
constexpr int kTransferButtonId = 2007;
constexpr int kShellButtonId = 2008;
constexpr UINT_PTR kQualityTimerId = 1;
constexpr int kWeakNetworkStallMs = 3000;
constexpr UINT kClientChannelFrameMessage = WM_APP + 26;

enum class UiState {
  kIdle,
  kConnecting,
  kWaitingPeer,
  kViewing,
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
  RECT primary_button;
  RECT secondary_button;
  RECT url_label;
  RECT url_frame;
  RECT url_edit;
  RECT download_button;
  RECT sha_label;
  RECT sha_frame;
  RECT sha_edit;
  RECT exec_button;
  RECT status_button;
  RECT elevate_button;
  RECT transfer_button;
  RECT shell_button;
  RECT tools_result;
  RECT viewer;
  RECT status;
};

struct ClientUi {
  HWND hwnd = nullptr;
  HWND relay_edit = nullptr;
  HWND key_edit = nullptr;
  HWND url_edit = nullptr;
  HWND sha_edit = nullptr;
  HWND connect_button = nullptr;
  HWND disconnect_button = nullptr;
  HWND download_button = nullptr;
  HWND exec_button = nullptr;
  HWND status_button = nullptr;
  HWND elevate_button = nullptr;
  HWND transfer_button = nullptr;
  HWND shell_button = nullptr;
  HFONT title_font = nullptr;
  HFONT body_font = nullptr;
  HFONT small_font = nullptr;
  HFONT button_font = nullptr;
  HBRUSH edit_brush = nullptr;
  UINT dpi = 96;
  Layout layout{};
  UiState state = UiState::kIdle;
  std::wstring status_text = L"未连接";
  COLORREF status_color = RGB(0xA9, 0xB4, 0xCA);
  int focused_edit = 0;
  std::unique_ptr<ClientController> controller;
  std::unique_ptr<ViewerHost> viewer;
  std::unique_ptr<CommandClient> commands;
  std::unique_ptr<TransferClient> transfer;
  HWND tools_window = nullptr;
  std::wstring last_download_path;
  std::wstring tools_result;
  COLORREF tools_result_color = RGB(0xA9, 0xB4, 0xCA);
  bool channel_ready = false;
  bool elev_requested = false;
  UINT generation = 0;
  bool weak_network = false;
  // R4 运维辅助
  std::wstring snapshot_dir;
  rdp::r4::SnapshotSummary snapshot_summary;
  bool snapshot_pending = false;
  std::wstring snapshot_pending_dir;
  std::string snapshot_pending_sha;
  bool action_pending = false;
  std::wstring action_type;
  std::wstring action_detail;
  // R5 备份上传与双屏
  bool backup_request_pending = false;
  bool backup_pending = false;
  bool monitor_request_pending = false;
  std::wstring backup_temp_dir;
  std::wstring backup_local_path;
  std::wstring backup_save_dir;
  std::wstring backup_archive_name;
  std::string backup_sha;
  std::uint32_t backup_files = 0;
  std::uint64_t backup_size = 0;
  std::uint32_t backup_partial = 0;
  std::uint64_t backup_elapsed = 0;
  rdp::monitor::MonitorLayout monitor_layout;
  int monitor_index = 0;
};

// POC 临时诊断日志；正式实现移除
void UiLog(const char* format, ...) {
  wchar_t enabled[8]{};
  if (GetEnvironmentVariableW(L"RDP_DIAG_LOG", enabled, 8) == 0) {
    return;
  }
  char buffer[512]{};
  va_list args;
  va_start(args, format);
  vsnprintf(buffer, sizeof(buffer), format, args);
  va_end(args);
  strcat_s(buffer, sizeof(buffer), "\r\n");

  wchar_t temp[MAX_PATH]{};
  if (GetTempPathW(MAX_PATH, temp) == 0) {
    return;
  }
  const std::wstring path = std::wstring(temp) + L"rdp_r2_poc\\client_ui.log";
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

int S(const ClientUi* ui, int value) {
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

std::wstring Utf8ToWide(const std::string& text) {
  if (text.empty()) {
    return {};
  }
  const int size = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                                       nullptr, 0);
  if (size <= 0) {
    return {};
  }
  std::wstring result(static_cast<std::size_t>(size), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), result.data(),
                      size);
  return result;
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

std::string Utf8FromWide(const std::wstring& text) {
  if (text.empty()) {
    return {};
  }
  const int size = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                                       nullptr, 0, nullptr, nullptr);
  if (size <= 0) {
    return {};
  }
  std::string result(static_cast<std::size_t>(size), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), result.data(),
                      size, nullptr, nullptr);
  return result;
}

// snapshot_20261126_203344/snapshot.rdpkg → rdp_snapshot_20261126_203344
std::wstring LocalBundleDirName(const std::string& bundle_relative) {
  std::string name = bundle_relative;
  const std::size_t slash = name.find_first_of("/\\");
  if (slash != std::string::npos) {
    name.resize(slash);
  }
  for (char& c : name) {
    const bool safe = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
                      (c >= 'A' && c <= 'Z') || c == '_' || c == '-';
    if (!safe) {
      c = '_';
    }
  }
  if (name.empty()) {
    name = "snapshot";
  }
  return Utf8ToWide("rdp_" + name);
}

// backup_20261126_203344/Documents.rdbak → Documents.rdbak（本地安全文件名）
std::wstring LocalArchiveName(const std::string& bundle_relative) {
  const std::size_t slash = bundle_relative.find_last_of("/\\");
  std::wstring name =
      Utf8ToWide(slash == std::string::npos ? bundle_relative : bundle_relative.substr(slash + 1));
  for (wchar_t& c : name) {
    if (c < 0x20 || c == L'<' || c == L'>' || c == L':' || c == L'"' || c == L'/' ||
        c == L'\\' || c == L'|' || c == L'?' || c == L'*') {
      c = L'_';
    }
  }
  if (name.empty()) {
    name = L"backup.rdbak";
  }
  return name;
}

// 同名不覆盖：追加 _1、_2…（公共实现见 common/backup_archive）
std::wstring UniqueSavePath(const std::wstring& directory, const std::wstring& name) {
  return rdp::backup::UniqueDestinationPath(directory, name);
}

std::wstring FormatSizeText(std::uint64_t bytes) {
  wchar_t buffer[64]{};
  if (bytes >= 1024ull * 1024ull) {
    swprintf_s(buffer, L"%.1f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
  } else if (bytes >= 1024) {
    swprintf_s(buffer, L"%.1f KB", static_cast<double>(bytes) / 1024.0);
  } else {
    swprintf_s(buffer, L"%llu 字节", static_cast<unsigned long long>(bytes));
  }
  return buffer;
}

RECT ToMonitorRect(const rdp::monitor::MonitorRect& rect) {
  RECT result{rect.x, rect.y, rect.x + rect.w, rect.y + rect.h};
  return result;
}

std::wstring MonitorLabel(const rdp::monitor::MonitorEntry& entry, std::size_t position) {
  std::wstring text = L"显示器 " + std::to_wstring(position + 1) + L" · " +
                      std::to_wstring(entry.rect.w) + L"×" + std::to_wstring(entry.rect.h);
  if (entry.primary) {
    text += L" · 主屏";
  }
  if (!entry.device.empty()) {
    text += L" · " + Utf8ToWide(entry.device);
  }
  return text;
}

bool ReadWholeFile(const std::wstring& path, std::string* data) {
  HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return false;
  }
  LARGE_INTEGER size{};
  if (GetFileSizeEx(file, &size) == FALSE || size.QuadPart <= 0 ||
      size.QuadPart > 60ll * 1024 * 1024) {
    CloseHandle(file);
    return false;
  }
  data->resize(static_cast<std::size_t>(size.QuadPart));
  std::size_t offset = 0;
  bool ok = true;
  while (offset < data->size()) {
    const DWORD chunk =
        static_cast<DWORD>(std::min<std::size_t>(data->size() - offset, 1024 * 1024));
    DWORD read = 0;
    if (ReadFile(file, data->data() + offset, chunk, &read, nullptr) == FALSE || read == 0) {
      ok = false;
      break;
    }
    offset += read;
  }
  CloseHandle(file);
  return ok && offset == data->size();
}

bool WriteWholeFile(const std::wstring& path, const std::string& data) {
  HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return false;
  }
  bool ok = true;
  std::size_t offset = 0;
  while (offset < data.size()) {
    const DWORD chunk =
        static_cast<DWORD>(std::min<std::size_t>(data.size() - offset, 1024 * 1024));
    DWORD written = 0;
    if (WriteFile(file, data.data() + offset, chunk, &written, nullptr) == FALSE ||
        written != chunk) {
      ok = false;
      break;
    }
    offset += written;
  }
  CloseHandle(file);
  if (!ok) {
    DeleteFileW(path.c_str());
  }
  return ok;
}

bool WriteClipboardText(HWND owner, const std::wstring& text) {
  if (OpenClipboard(owner) == FALSE) {
    return false;
  }
  EmptyClipboard();
  const std::size_t bytes = (text.size() + 1) * sizeof(wchar_t);
  HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
  if (memory == nullptr) {
    CloseClipboard();
    return false;
  }
  void* target = GlobalLock(memory);
  if (target == nullptr) {
    GlobalFree(memory);
    CloseClipboard();
    return false;
  }
  memcpy(target, text.c_str(), bytes);
  GlobalUnlock(memory);
  if (SetClipboardData(CF_UNICODETEXT, memory) == nullptr) {
    GlobalFree(memory);
    CloseClipboard();
    return false;
  }
  CloseClipboard();
  return true;
}

// 建议动作结果追加到主控快照目录 actions.txt（时间/类型/内容/结果/退出码/输出前 1 KB）
void AppendActionLog(ClientUi* ui, bool ok, const std::string& code,
                     const rdp::json::Value& data) {
  if (ui->snapshot_dir.empty()) {
    return;
  }
  SYSTEMTIME now{};
  GetLocalTime(&now);
  wchar_t time_text[32]{};
  swprintf_s(time_text, L"%04u-%02u-%02u %02u:%02u:%02u", static_cast<unsigned>(now.wYear),
             static_cast<unsigned>(now.wMonth), static_cast<unsigned>(now.wDay),
             static_cast<unsigned>(now.wHour), static_cast<unsigned>(now.wMinute),
             static_cast<unsigned>(now.wSecond));

  std::wstring extra;
  if (data.Find("exit_code") != nullptr) {
    extra = L"退出码 " + std::to_wstring(static_cast<int>(data.GetNumber("exit_code")));
  } else if (data.GetNumber("pid") > 0) {
    extra = L"pid=" + std::to_wstring(static_cast<std::uint32_t>(data.GetNumber("pid")));
  }
  std::string output;
  rdp::channel::Base64Decode(data.GetString("output"), &output);
  std::wstring output_text = Utf8ToWide(output);
  for (wchar_t& c : output_text) {
    if (c == L'\r' || c == L'\n' || c == L'\t') {
      c = L' ';
    }
  }
  if (output_text.size() > 1024) {
    output_text.resize(1024);
    output_text += L"…";
  }

  std::wstring line = time_text + std::wstring(L" | ") + ui->action_type + L" | " +
                      ui->action_detail + L" | " + (ok ? L"OK" : Utf8ToWide(code));
  if (!extra.empty()) {
    line += L" | " + extra;
  }
  if (!output_text.empty()) {
    line += L" | 输出: " + output_text;
  }
  line += L"\r\n";

  const std::string utf8 = Utf8FromWide(line);
  HANDLE file = CreateFileW((ui->snapshot_dir + L"\\actions.txt").c_str(), FILE_APPEND_DATA,
                            FILE_SHARE_READ, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                            nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return;
  }
  DWORD written = 0;
  WriteFile(file, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
  CloseHandle(file);
}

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

RECT Inset(const RECT& rect, int x, int y) {
  RECT result{rect.left + x, rect.top + y, rect.right - x, rect.bottom - y};
  return result;
}

Layout ComputeLayout(const ClientUi* ui) {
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
  y = layout.subtitle.bottom + S(ui, 24);

  layout.relay_label = {margin, y, width - margin, y + label_height};
  y += label_height + S(ui, 6);
  layout.relay_frame = {margin, y, width - margin, y + frame_height};
  layout.relay_edit = Inset(layout.relay_frame, S(ui, 14), S(ui, 10));
  y = layout.relay_frame.bottom + row_gap;

  layout.key_label = {margin, y, width - margin, y + label_height};
  y += label_height + S(ui, 6);
  layout.key_frame = {margin, y, width - margin, y + frame_height};
  layout.key_edit = Inset(layout.key_frame, S(ui, 14), S(ui, 10));
  y = layout.key_frame.bottom + S(ui, 20);

  layout.primary_button = {margin, y, margin + S(ui, 120), y + button_height};
  layout.secondary_button = {layout.primary_button.right + S(ui, 12), y,
                             layout.primary_button.right + S(ui, 12) + S(ui, 104),
                             y + button_height};
  y += button_height + S(ui, 4);

  const int tool_height = S(ui, 38);
  const int tool_label_width = S(ui, 56);
  const int tool_action_width = S(ui, 96);
  const int tool_gap = S(ui, 8);

  layout.url_label = {margin, y, margin + tool_label_width, y + tool_height};
  layout.url_frame = {margin + tool_label_width + tool_gap, y,
                      width - margin - tool_action_width - S(ui, 10), y + tool_height};
  layout.url_edit = Inset(layout.url_frame, S(ui, 12), S(ui, 8));
  layout.download_button = {width - margin - tool_action_width, y, width - margin,
                            y + tool_height};
  y += tool_height + tool_gap;

  layout.sha_label = {margin, y, margin + tool_label_width, y + tool_height};
  layout.sha_frame = {margin + tool_label_width + tool_gap, y,
                      width - margin - tool_action_width - S(ui, 10), y + tool_height};
  layout.sha_edit = Inset(layout.sha_frame, S(ui, 12), S(ui, 8));
  layout.exec_button = {width - margin - tool_action_width, y, width - margin,
                        y + tool_height};
  y += tool_height + S(ui, 12);

  layout.transfer_button = {margin, y, margin + S(ui, 104), y + S(ui, 34)};
  layout.shell_button = {layout.transfer_button.right + S(ui, 10), y,
                         layout.transfer_button.right + S(ui, 10) + S(ui, 104), y + S(ui, 34)};
  y += S(ui, 34) + S(ui, 12);

  layout.status_button = {margin, y, margin + S(ui, 104), y + S(ui, 36)};
  layout.elevate_button = {layout.status_button.right + S(ui, 10), y,
                           layout.status_button.right + S(ui, 10) + S(ui, 120),
                           y + S(ui, 36)};
  layout.tools_result = {layout.elevate_button.right + S(ui, 14), y, width - margin,
                         y + S(ui, 36)};
  y += S(ui, 36) + S(ui, 18);

  layout.status = {margin, client.bottom - margin - status_height, width - margin,
                   client.bottom - margin};
  layout.viewer = {margin, y, width - margin, layout.status.top - S(ui, 18)};
  if (layout.viewer.bottom < layout.viewer.top) {
    layout.viewer.bottom = layout.viewer.top;
  }
  return layout;
}

void ApplyState(ClientUi* ui, UiState state, const std::wstring& text, COLORREF color) {
  ui->state = state;
  ui->status_text = text;
  ui->status_color = color;

  const bool idle = state == UiState::kIdle || state == UiState::kError;
  EnableWindow(ui->connect_button, idle ? TRUE : FALSE);
  EnableWindow(ui->disconnect_button, idle ? FALSE : TRUE);
  InvalidateRect(ui->connect_button, nullptr, TRUE);
  InvalidateRect(ui->disconnect_button, nullptr, TRUE);

  const bool tools = state == UiState::kViewing && ui->channel_ready && ui->commands != nullptr;
  EnableWindow(ui->download_button, tools ? TRUE : FALSE);
  EnableWindow(ui->exec_button, tools ? TRUE : FALSE);
  EnableWindow(ui->status_button, tools ? TRUE : FALSE);
  EnableWindow(ui->elevate_button, (tools && !ui->elev_requested) ? TRUE : FALSE);
  EnableWindow(ui->transfer_button, tools ? TRUE : FALSE);
  EnableWindow(ui->shell_button, tools ? TRUE : FALSE);
  InvalidateRect(ui->download_button, nullptr, TRUE);
  InvalidateRect(ui->exec_button, nullptr, TRUE);
  InvalidateRect(ui->status_button, nullptr, TRUE);
  InvalidateRect(ui->elevate_button, nullptr, TRUE);
  InvalidateRect(ui->transfer_button, nullptr, TRUE);
  InvalidateRect(ui->shell_button, nullptr, TRUE);
  InvalidateRect(ui->hwnd, &ui->layout.tools_result, FALSE);
  InvalidateRect(ui->hwnd, &ui->layout.status, FALSE);

  if (state == UiState::kViewing) {
    SetTimer(ui->hwnd, kQualityTimerId, 1000, nullptr);
  } else {
    KillTimer(ui->hwnd, kQualityTimerId);
    ui->weak_network = false;
  }
}

void CreateChildControls(ClientUi* ui) {
  HINSTANCE instance = GetModuleHandleW(nullptr);

  ui->relay_edit =
      CreateWindowExW(0, L"EDIT", L"127.0.0.1:9000",
                      WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | ES_LEFT, 0, 0, 0, 0, ui->hwnd,
                      reinterpret_cast<HMENU>(static_cast<INT_PTR>(kRelayEditId)), instance, nullptr);
  ui->key_edit =
      CreateWindowExW(0, L"EDIT", L"",
                      WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | ES_LEFT, 0, 0, 0, 0, ui->hwnd,
                      reinterpret_cast<HMENU>(static_cast<INT_PTR>(kKeyEditId)), instance, nullptr);
  ui->url_edit =
      CreateWindowExW(0, L"EDIT", L"",
                      WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | ES_LEFT, 0, 0, 0, 0, ui->hwnd,
                      reinterpret_cast<HMENU>(static_cast<INT_PTR>(kUrlEditId)), instance, nullptr);
  ui->sha_edit =
      CreateWindowExW(0, L"EDIT", L"",
                      WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | ES_LEFT, 0, 0, 0, 0, ui->hwnd,
                      reinterpret_cast<HMENU>(static_cast<INT_PTR>(kShaEditId)), instance, nullptr);

  ui->connect_button = CreateWindowExW(
      0, L"BUTTON", L"连 接",
      WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, 0, 0, 0, 0, ui->hwnd,
      reinterpret_cast<HMENU>(static_cast<INT_PTR>(kConnectButtonId)), instance, nullptr);
  ui->disconnect_button = CreateWindowExW(
      0, L"BUTTON", L"断 开",
      WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, 0, 0, 0, 0, ui->hwnd,
      reinterpret_cast<HMENU>(static_cast<INT_PTR>(kDisconnectButtonId)), instance, nullptr);
  ui->download_button = CreateWindowExW(
      0, L"BUTTON", L"下发文件",
      WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, 0, 0, 0, 0, ui->hwnd,
      reinterpret_cast<HMENU>(static_cast<INT_PTR>(kDownloadButtonId)), instance, nullptr);
  ui->exec_button = CreateWindowExW(
      0, L"BUTTON", L"运行已下发",
      WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, 0, 0, 0, 0, ui->hwnd,
      reinterpret_cast<HMENU>(static_cast<INT_PTR>(kExecButtonId)), instance, nullptr);
  ui->status_button = CreateWindowExW(
      0, L"BUTTON", L"状态诊断",
      WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, 0, 0, 0, 0, ui->hwnd,
      reinterpret_cast<HMENU>(static_cast<INT_PTR>(kStatusButtonId)), instance, nullptr);
  ui->elevate_button = CreateWindowExW(
      0, L"BUTTON", L"请求提权",
      WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, 0, 0, 0, 0, ui->hwnd,
      reinterpret_cast<HMENU>(static_cast<INT_PTR>(kElevateButtonId)), instance, nullptr);
  ui->transfer_button = CreateWindowExW(
      0, L"BUTTON", L"文件传输",
      WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, 0, 0, 0, 0, ui->hwnd,
      reinterpret_cast<HMENU>(static_cast<INT_PTR>(kTransferButtonId)), instance, nullptr);
  ui->shell_button = CreateWindowExW(
      0, L"BUTTON", L"诊断命令",
      WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, 0, 0, 0, 0, ui->hwnd,
      reinterpret_cast<HMENU>(static_cast<INT_PTR>(kShellButtonId)), instance, nullptr);

  SendMessageW(ui->relay_edit, WM_SETFONT, reinterpret_cast<WPARAM>(ui->body_font), TRUE);
  SendMessageW(ui->key_edit, WM_SETFONT, reinterpret_cast<WPARAM>(ui->body_font), TRUE);
  SendMessageW(ui->url_edit, WM_SETFONT, reinterpret_cast<WPARAM>(ui->body_font), TRUE);
  SendMessageW(ui->sha_edit, WM_SETFONT, reinterpret_cast<WPARAM>(ui->body_font), TRUE);
  SendMessageW(ui->connect_button, WM_SETFONT, reinterpret_cast<WPARAM>(ui->button_font), TRUE);
  SendMessageW(ui->disconnect_button, WM_SETFONT, reinterpret_cast<WPARAM>(ui->button_font), TRUE);
  SendMessageW(ui->download_button, WM_SETFONT, reinterpret_cast<WPARAM>(ui->button_font), TRUE);
  SendMessageW(ui->exec_button, WM_SETFONT, reinterpret_cast<WPARAM>(ui->button_font), TRUE);
  SendMessageW(ui->status_button, WM_SETFONT, reinterpret_cast<WPARAM>(ui->button_font), TRUE);
  SendMessageW(ui->elevate_button, WM_SETFONT, reinterpret_cast<WPARAM>(ui->button_font), TRUE);
  SendMessageW(ui->transfer_button, WM_SETFONT, reinterpret_cast<WPARAM>(ui->button_font), TRUE);
  SendMessageW(ui->shell_button, WM_SETFONT, reinterpret_cast<WPARAM>(ui->button_font), TRUE);
  SendMessageW(ui->relay_edit, EM_SETLIMITTEXT, 128, 0);
  SendMessageW(ui->key_edit, EM_SETLIMITTEXT, 64, 0);
  SendMessageW(ui->url_edit, EM_SETLIMITTEXT, 2048, 0);
  SendMessageW(ui->sha_edit, EM_SETLIMITTEXT, 64, 0);
}

void MoveControls(ClientUi* ui) {
  MoveWindow(ui->relay_edit, ui->layout.relay_edit.left, ui->layout.relay_edit.top,
             ui->layout.relay_edit.right - ui->layout.relay_edit.left,
             ui->layout.relay_edit.bottom - ui->layout.relay_edit.top, TRUE);
  MoveWindow(ui->key_edit, ui->layout.key_edit.left, ui->layout.key_edit.top,
             ui->layout.key_edit.right - ui->layout.key_edit.left,
             ui->layout.key_edit.bottom - ui->layout.key_edit.top, TRUE);
  MoveWindow(ui->url_edit, ui->layout.url_edit.left, ui->layout.url_edit.top,
             ui->layout.url_edit.right - ui->layout.url_edit.left,
             ui->layout.url_edit.bottom - ui->layout.url_edit.top, TRUE);
  MoveWindow(ui->sha_edit, ui->layout.sha_edit.left, ui->layout.sha_edit.top,
             ui->layout.sha_edit.right - ui->layout.sha_edit.left,
             ui->layout.sha_edit.bottom - ui->layout.sha_edit.top, TRUE);
  MoveWindow(ui->download_button, ui->layout.download_button.left,
             ui->layout.download_button.top,
             ui->layout.download_button.right - ui->layout.download_button.left,
             ui->layout.download_button.bottom - ui->layout.download_button.top, TRUE);
  MoveWindow(ui->exec_button, ui->layout.exec_button.left, ui->layout.exec_button.top,
             ui->layout.exec_button.right - ui->layout.exec_button.left,
             ui->layout.exec_button.bottom - ui->layout.exec_button.top, TRUE);
  MoveWindow(ui->status_button, ui->layout.status_button.left, ui->layout.status_button.top,
             ui->layout.status_button.right - ui->layout.status_button.left,
             ui->layout.status_button.bottom - ui->layout.status_button.top, TRUE);
  MoveWindow(ui->elevate_button, ui->layout.elevate_button.left, ui->layout.elevate_button.top,
             ui->layout.elevate_button.right - ui->layout.elevate_button.left,
             ui->layout.elevate_button.bottom - ui->layout.elevate_button.top, TRUE);
  MoveWindow(ui->transfer_button, ui->layout.transfer_button.left, ui->layout.transfer_button.top,
             ui->layout.transfer_button.right - ui->layout.transfer_button.left,
             ui->layout.transfer_button.bottom - ui->layout.transfer_button.top, TRUE);
  MoveWindow(ui->shell_button, ui->layout.shell_button.left, ui->layout.shell_button.top,
             ui->layout.shell_button.right - ui->layout.shell_button.left,
             ui->layout.shell_button.bottom - ui->layout.shell_button.top, TRUE);
  MoveWindow(ui->connect_button, ui->layout.primary_button.left, ui->layout.primary_button.top,
             ui->layout.primary_button.right - ui->layout.primary_button.left,
             ui->layout.primary_button.bottom - ui->layout.primary_button.top, TRUE);
  MoveWindow(ui->disconnect_button, ui->layout.secondary_button.left,
             ui->layout.secondary_button.top,
             ui->layout.secondary_button.right - ui->layout.secondary_button.left,
             ui->layout.secondary_button.bottom - ui->layout.secondary_button.top, TRUE);
}

void PaintClient(ClientUi* ui) {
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
                        L"连接到被控端", DT_LEFT | DT_VCENTER | DT_SINGLELINE);
  rdp::ui::DrawTextLine(memory, ui->layout.subtitle, ui->small_font, muted_color,
                        L"输入与被控端一致的密钥，经中转建立会话",
                        DT_LEFT | DT_VCENTER | DT_SINGLELINE);

  rdp::ui::DrawTextLine(memory, ui->layout.relay_label, ui->small_font, muted_color, L"中转地址",
                        DT_LEFT | DT_VCENTER | DT_SINGLELINE);
  rdp::ui::DrawInputFrame(memory, ui->layout.relay_frame, S(ui, 10),
                          ui->focused_edit == kRelayEditId, true);

  rdp::ui::DrawTextLine(memory, ui->layout.key_label, ui->small_font, muted_color, L"密钥",
                        DT_LEFT | DT_VCENTER | DT_SINGLELINE);
  rdp::ui::DrawInputFrame(memory, ui->layout.key_frame, S(ui, 10),
                          ui->focused_edit == kKeyEditId, true);

  rdp::ui::DrawTextLine(memory, ui->layout.url_label, ui->small_font, muted_color, L"文件 URL",
                        DT_LEFT | DT_VCENTER | DT_SINGLELINE);
  rdp::ui::DrawInputFrame(memory, ui->layout.url_frame, S(ui, 8),
                          ui->focused_edit == kUrlEditId, true);
  rdp::ui::DrawTextLine(memory, ui->layout.sha_label, ui->small_font, muted_color, L"SHA256",
                        DT_LEFT | DT_VCENTER | DT_SINGLELINE);
  rdp::ui::DrawInputFrame(memory, ui->layout.sha_frame, S(ui, 8),
                          ui->focused_edit == kShaEditId, true);
  rdp::ui::DrawTextLine(memory, ui->layout.tools_result, ui->small_font,
                        ui->tools_result_color, ui->tools_result,
                        DT_LEFT | DT_VCENTER | DT_END_ELLIPSIS | DT_SINGLELINE);

  rdp::ui::DrawViewerPanel(memory, ui->layout.viewer, ui->small_font,
                           L"连接成功后在此显示被控端桌面");
  rdp::ui::DrawStatusBar(memory, ui->layout.status, ui->small_font, ui->status_color,
                         ui->status_text);

  BitBlt(hdc, 0, 0, client.right, client.bottom, memory, 0, 0, SRCCOPY);

  SelectObject(memory, old_bitmap);
  DeleteObject(bitmap);
  DeleteDC(memory);
  EndPaint(ui->hwnd, &ps);
}

void DestroyViewer(ClientUi* ui) {
  if (ui->commands != nullptr) {
    ui->commands->Reset();
    ui->commands.reset();
  }
  if (ui->transfer != nullptr) {
    ui->transfer->Reset();
    ui->transfer.reset();
  }
  if (IsWindow(ui->tools_window)) {
    DestroyWindow(ui->tools_window);
  }
  ui->tools_window = nullptr;
  ui->channel_ready = false;
  ui->elev_requested = false;
  // 断线后不会再有回执：清掉进行中的快照/建议动作状态，避免误判后续传输结果
  ui->snapshot_pending = false;
  ui->snapshot_pending_dir.clear();
  ui->snapshot_pending_sha.clear();
  ui->action_pending = false;
  // R5：断线清理备份临时文件与显示器状态
  ui->backup_request_pending = false;
  ui->backup_pending = false;
  if (!ui->backup_local_path.empty()) {
    DeleteFileW(ui->backup_local_path.c_str());
  }
  if (!ui->backup_temp_dir.empty()) {
    RemoveDirectoryW(ui->backup_temp_dir.c_str());
  }
  ui->backup_local_path.clear();
  ui->backup_temp_dir.clear();
  ui->monitor_request_pending = false;
  ui->monitor_layout.monitors.clear();
  ui->monitor_index = 0;
  if (ui->viewer != nullptr) {
    ui->viewer->Disconnect();
    ui->viewer.reset();
  }
  InvalidateRect(ui->hwnd, &ui->layout.viewer, FALSE);
}

void StopController(ClientUi* ui) {
  if (ui->controller != nullptr) {
    ui->controller->Stop();
    ui->controller.reset();
  }
}

bool IsHex64(const std::wstring& text) {
  if (text.size() != 64) {
    return false;
  }
  for (const wchar_t c : text) {
    if (!((c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f') || (c >= L'A' && c <= L'F'))) {
      return false;
    }
  }
  return true;
}

void SetToolResult(ClientUi* ui, const std::wstring& text, COLORREF color) {
  ui->tools_result = text;
  ui->tools_result_color = color;
  InvalidateRect(ui->hwnd, &ui->layout.tools_result, FALSE);
}

// 快照回执：解析摘要并启动 bundle 下载
void HandleSnapshotResult(ClientUi* ui, bool ok, const std::string& code,
                          const std::string& message, const rdp::json::Value& data) {
  const rdp::ui::Theme& theme = rdp::ui::GetTheme();
  const std::string bundle = data.GetString("bundle");
  if (!ok || bundle.empty()) {
    const std::wstring detail = message.empty() ? Utf8ToWide(code) : Utf8ToWide(message);
    if (IsWindow(ui->tools_window)) {
      UpdateSnapshotStatus(ui->tools_window, L"现场快照：采集失败（" + detail + L"）", true);
    }
    SetToolResult(ui, L"快照采集失败：" + detail, theme.error);
    return;
  }

  rdp::r4::SnapshotSummary summary;
  summary.time = data.GetString("time");
  summary.computer = data.GetString("computer");
  summary.processes = static_cast<int>(data.GetNumber("processes"));
  summary.errors = static_cast<int>(data.GetNumber("errors"));
  summary.missing = rdp::r4::SplitNames(data.GetString("partial"));
  ui->snapshot_summary = summary;

  wchar_t temp[MAX_PATH]{};
  GetTempPathW(MAX_PATH, temp);
  const std::wstring directory = std::wstring(temp) + LocalBundleDirName(bundle);
  CreateDirectoryW(directory.c_str(), nullptr);
  const std::wstring bundle_path = directory + L"\\snapshot.rdpkg";

  std::wstring error;
  if (ui->transfer == nullptr ||
      !ui->transfer->StartDownload(Utf8ToWide(bundle), bundle_path, &error)) {
    const std::wstring detail = error.empty() ? L"传输占用或不可用" : error;
    if (IsWindow(ui->tools_window)) {
      UpdateSnapshotStatus(ui->tools_window, L"现场快照：回传失败（" + detail + L"）", true);
    }
    SetToolResult(ui, L"快照回传失败：" + detail, theme.error);
    return;
  }
  ui->snapshot_pending = true;
  ui->snapshot_pending_dir = directory;
  ui->snapshot_pending_sha = data.GetString("sha256");
  if (IsWindow(ui->tools_window)) {
    UpdateSnapshotStatus(ui->tools_window, L"现场快照：正在回传…", false);
  }
  SetToolResult(ui, L"正在回传快照…", theme.primary_start);
}

// bundle 下载完成：校验 SHA、解包、更新摘要与动作入口
void FinishSnapshotDownload(ClientUi* ui, bool ok, const std::wstring& message) {
  ui->snapshot_pending = false;
  const rdp::ui::Theme& theme = rdp::ui::GetTheme();
  const std::wstring directory = ui->snapshot_pending_dir;
  const std::wstring bundle_path = directory + L"\\snapshot.rdpkg";
  std::wstring error;
  do {
    if (!ok) {
      error = message.empty() ? L"传输失败" : message;
      break;
    }
    std::string actual;
    if (!rdp::crypto::Sha256FileHex(bundle_path, &actual, &error)) {
      error = error.empty() ? L"SHA256 校验失败" : error;
      break;
    }
    if (!ui->snapshot_pending_sha.empty() &&
        _stricmp(actual.c_str(), ui->snapshot_pending_sha.c_str()) != 0) {
      error = L"快照校验值不匹配";
      break;
    }
    std::string bytes;
    if (!ReadWholeFile(bundle_path, &bytes)) {
      error = L"读取快照包失败";
      break;
    }
    std::vector<rdp::r4::BundleFile> files;
    if (!rdp::r4::DecodeBundle(bytes, &files)) {
      error = L"快照包格式非法";
      break;
    }
    for (const rdp::r4::BundleFile& file : files) {
      if (!WriteWholeFile(directory + L"\\" + Utf8ToWide(file.name), file.data)) {
        error = L"写入快照文件失败";
        break;
      }
    }
  } while (false);

  if (!error.empty()) {
    DeleteFileW(bundle_path.c_str());
    if (IsWindow(ui->tools_window)) {
      UpdateSnapshotStatus(ui->tools_window, L"现场快照：回传失败（" + error + L"）", true);
    }
    SetToolResult(ui, L"快照回传失败：" + error, theme.error);
    return;
  }

  DeleteFileW(bundle_path.c_str());
  ui->snapshot_dir = directory;
  const std::wstring summary_text =
      Utf8ToWide(rdp::r4::FormatSnapshotSummary(ui->snapshot_summary));
  if (IsWindow(ui->tools_window)) {
    UpdateSnapshotStatus(ui->tools_window, summary_text + L" · " + directory,
                         !ui->snapshot_summary.missing.empty());
    SetSnapshotActionsEnabled(ui->tools_window, TRUE);
  }
  SetToolResult(ui, L"快照已保存：" + directory,
                ui->snapshot_summary.missing.empty() ? theme.success : theme.warning);
}

// 备份回执：校验字段并启动 rdpkg 下载
void HandleBackupResult(ClientUi* ui, bool ok, const std::string& code,
                        const std::string& message, const rdp::json::Value& data) {
  const rdp::ui::Theme& theme = rdp::ui::GetTheme();
  const std::string bundle = data.GetString("bundle");
  if (!ok || bundle.empty()) {
    const std::wstring detail = message.empty() ? Utf8ToWide(code) : Utf8ToWide(message);
    if (IsWindow(ui->tools_window)) {
      UpdateBackupStatus(ui->tools_window, L"备份：打包失败（" + detail + L"）", true);
      SetBackupBusy(ui->tools_window, false);
    }
    SetToolResult(ui, L"备份打包失败：" + detail, theme.error);
    return;
  }

  ui->backup_sha = data.GetString("sha256");
  ui->backup_files = static_cast<std::uint32_t>(data.GetNumber("files"));
  ui->backup_size = static_cast<std::uint64_t>(data.GetNumber("size"));
  ui->backup_partial =
      static_cast<std::uint32_t>(rdp::r4::SplitNames(data.GetString("partial")).size());
  ui->backup_elapsed = static_cast<std::uint64_t>(data.GetNumber("elapsed_ms"));
  ui->backup_archive_name = LocalArchiveName(bundle);

  wchar_t temp[MAX_PATH]{};
  GetTempPathW(MAX_PATH, temp);
  const std::wstring directory = std::wstring(temp) + LocalBundleDirName(bundle);
  CreateDirectoryW(directory.c_str(), nullptr);
  const std::wstring local_path = directory + L"\\" + ui->backup_archive_name;
  DeleteFileW(local_path.c_str());

  std::wstring error;
  if (ui->transfer == nullptr ||
      !ui->transfer->StartDownload(Utf8ToWide(bundle), local_path, &error)) {
    const std::wstring detail = error.empty() ? L"传输占用或不可用" : error;
    DeleteFileW(local_path.c_str());
    RemoveDirectoryW(directory.c_str());
    if (IsWindow(ui->tools_window)) {
      UpdateBackupStatus(ui->tools_window, L"备份：回传失败（" + detail + L"）", true);
      SetBackupBusy(ui->tools_window, false);
    }
    SetToolResult(ui, L"备份回传失败：" + detail, theme.error);
    return;
  }
  ui->backup_pending = true;
  ui->backup_temp_dir = directory;
  ui->backup_local_path = local_path;
  if (IsWindow(ui->tools_window)) {
    UpdateBackupStatus(ui->tools_window, L"备份：正在回传…", false);
  }
  SetToolResult(ui, L"正在回传备份包…", theme.primary_start);
}

// 备份下载完成：SHA 校验 → 保存到用户目录（同名追加 _1）
void FinishBackupDownload(ClientUi* ui, bool ok, const std::wstring& message) {
  ui->backup_pending = false;
  const rdp::ui::Theme& theme = rdp::ui::GetTheme();
  std::wstring saved_path;
  std::wstring error;
  do {
    if (!ok) {
      error = message.empty() ? L"传输失败" : message;
      break;
    }
    std::string actual;
    if (!rdp::crypto::Sha256FileHex(ui->backup_local_path, &actual, &error)) {
      error = error.empty() ? L"SHA256 校验失败" : error;
      break;
    }
    if (!ui->backup_sha.empty() && _stricmp(actual.c_str(), ui->backup_sha.c_str()) != 0) {
      error = L"备份校验值不匹配";
      break;
    }
    if (ui->backup_save_dir.empty()) {
      error = L"保存目录为空";
      break;
    }
    const std::wstring target = UniqueSavePath(ui->backup_save_dir, ui->backup_archive_name);
    if (MoveFileExW(ui->backup_local_path.c_str(), target.c_str(), 0) == FALSE) {
      error = L"保存备份包失败";
      break;
    }
    saved_path = target;
  } while (false);

  if (!error.empty()) {
    DeleteFileW(ui->backup_local_path.c_str());
    RemoveDirectoryW(ui->backup_temp_dir.c_str());
    if (IsWindow(ui->tools_window)) {
      UpdateBackupStatus(ui->tools_window, L"备份：保存失败（" + error + L"）", true);
      SetBackupBusy(ui->tools_window, false);
    }
    SetToolResult(ui, L"备份保存失败：" + error, theme.error);
    return;
  }

  RemoveDirectoryW(ui->backup_temp_dir.c_str());
  std::wstring status = L"备份已保存：" + saved_path + L"（" +
                        std::to_wstring(ui->backup_files) + L" 个文件，" +
                        FormatSizeText(ui->backup_size) + L"，" +
                        std::to_wstring(ui->backup_elapsed) + L" ms）";
  if (ui->backup_partial > 0) {
    status += L"，失败 " + std::to_wstring(ui->backup_partial) + L" 个";
  }
  status += L" · 可用资源管理器解压";
  if (IsWindow(ui->tools_window)) {
    UpdateBackupStatus(ui->tools_window, status, ui->backup_partial > 0);
    SetBackupBusy(ui->tools_window, false);
  }
  SetToolResult(ui, (ui->backup_partial > 0 ? L"备份部分完成：" : L"备份已保存：") + saved_path,
                ui->backup_partial > 0 ? theme.warning : theme.success);
}

// 应用显示器选择：0 = 全部，i = monitors[i-1]；失败保持整屏并提示
void ApplyMonitorFocus(ClientUi* ui) {
  if (ui->viewer == nullptr || ui->monitor_layout.monitors.empty()) {
    return;
  }
  const std::size_t count = ui->monitor_layout.monitors.size();
  if (count < 2 || ui->monitor_index <= 0 || static_cast<std::size_t>(ui->monitor_index) > count) {
    ui->viewer->ResetFocus();
    if (IsWindow(ui->tools_window)) {
      UpdateMonitorStatus(ui->tools_window,
                          L"显示器：" + std::to_wstring(count) + L" 个 · 整屏查看", false);
    }
    return;
  }
  const std::size_t position = static_cast<std::size_t>(ui->monitor_index) - 1;
  const rdp::monitor::MonitorEntry& entry = ui->monitor_layout.monitors[position];
  if (!ui->viewer->SetFocusMonitor(ToMonitorRect(ui->monitor_layout.virtual_rect),
                                   ToMonitorRect(entry.rect))) {
    ui->viewer->ResetFocus();
    ui->monitor_index = 0;
    if (IsWindow(ui->tools_window)) {
      std::vector<std::wstring> items;
      items.push_back(L"全部显示器");
      for (std::size_t i = 0; i < count; ++i) {
        items.push_back(MonitorLabel(ui->monitor_layout.monitors[i], i));
      }
      SetMonitorList(ui->tools_window, items, 0);
      UpdateMonitorStatus(ui->tools_window, L"显示器：聚焦不可用，已保持整屏", true);
    }
    SetToolResult(ui, L"该显示器聚焦不可用，已保持整屏查看", rdp::ui::GetTheme().warning);
    return;
  }
  if (IsWindow(ui->tools_window)) {
    UpdateMonitorStatus(ui->tools_window, L"显示器：聚焦 " + MonitorLabel(entry, position), false);
  }
}

void HandleMonitorResult(ClientUi* ui, bool ok, const std::string& message,
                         const rdp::json::Value& data) {
  const rdp::ui::Theme& theme = rdp::ui::GetTheme();
  if (!ok) {
    const std::wstring detail =
        message.empty() ? L"获取失败" : Utf8ToWide(message);
    if (IsWindow(ui->tools_window)) {
      UpdateMonitorStatus(ui->tools_window, L"显示器：" + detail, true);
    }
    SetToolResult(ui, L"获取显示器失败：" + detail, theme.error);
    return;
  }

  rdp::monitor::MonitorRect virtual_rect;
  std::vector<rdp::monitor::MonitorEntry> monitors;
  if (!rdp::monitor::DecodeRect(data.GetString("virtual"), &virtual_rect) ||
      !rdp::monitor::DecodeMonitors(data.GetString("monitors"), &monitors)) {
    if (IsWindow(ui->tools_window)) {
      UpdateMonitorStatus(ui->tools_window, L"显示器：返回数据非法", true);
    }
    SetToolResult(ui, L"显示器数据非法", theme.error);
    return;
  }
  ui->monitor_layout.virtual_rect = virtual_rect;
  ui->monitor_layout.monitors = monitors;

  std::vector<std::wstring> items;
  if (monitors.size() < 2) {
    ui->monitor_index = 0;
    if (monitors.size() == 1) {
      items.push_back(MonitorLabel(monitors[0], 0));
    }
  } else {
    items.push_back(L"全部显示器");
    for (std::size_t i = 0; i < monitors.size(); ++i) {
      items.push_back(MonitorLabel(monitors[i], i));
    }
    if (ui->monitor_index > static_cast<int>(monitors.size())) {
      ui->monitor_index = 0;
    }
  }
  if (IsWindow(ui->tools_window)) {
    SetMonitorList(ui->tools_window, items, ui->monitor_index);
    UpdateMonitorStatus(ui->tools_window,
                        L"显示器：" + std::to_wstring(monitors.size()) + L" 个" +
                            (monitors.size() < 2 ? L"（仅整屏）" : L""),
                        false);
  }
  ApplyMonitorFocus(ui);
  SetToolResult(ui, L"已获取 " + std::to_wstring(monitors.size()) + L" 个显示器", theme.success);
}

void HandleCommandResult(ClientUi* ui, std::uint32_t id, bool ok, const std::string& code,
                         const std::string& message, const rdp::json::Value& data) {
  UiLog("cmd result id=%u ok=%d code=%s message=%s", id, ok ? 1 : 0, code.c_str(),
        message.c_str());
  (void)id;
  const rdp::ui::Theme& theme = rdp::ui::GetTheme();

  // 建议动作的最终回执：写入 actions.txt 后继续走常规展示
  if (ui->action_pending) {
    ui->action_pending = false;
    AppendActionLog(ui, ok, code, data);
  }

  // R5：备份/显示器请求失败（服务端拒绝时 data 为空，需要按请求类型复位状态）
  const std::wstring failure_text = message.empty() ? Utf8ToWide(code) : Utf8ToWide(message);
  if (ui->backup_request_pending) {
    ui->backup_request_pending = false;
    if (!ok && IsWindow(ui->tools_window)) {
      UpdateBackupStatus(ui->tools_window, L"备份：" + failure_text, true);
      SetBackupBusy(ui->tools_window, false);
    }
  }
  if (ui->monitor_request_pending) {
    ui->monitor_request_pending = false;
    if (!ok && IsWindow(ui->tools_window)) {
      UpdateMonitorStatus(ui->tools_window, L"显示器：" + failure_text, true);
    }
  }

  // R5 备份回执（bundle + dir_name）
  if (data.Find("dir_name") != nullptr && data.Find("bundle") != nullptr) {
    HandleBackupResult(ui, ok, code, message, data);
    return;
  }

  // R5 显示器列表回执
  if (data.Find("monitors") != nullptr && data.Find("virtual") != nullptr) {
    HandleMonitorResult(ui, ok, message, data);
    return;
  }

  // R4 现场快照回执
  if (data.Find("bundle") != nullptr) {
    HandleSnapshotResult(ui, ok, code, message, data);
    return;
  }

  // R4 停止远程调试回执
  if (data.Find("stopped") != nullptr) {
    const bool stopped = data.GetBool("stopped");
    if (IsWindow(ui->tools_window)) {
      UpdateDebugStatus(ui->tools_window, stopped ? L"远程调试：已停止" : L"远程调试：未启动",
                        false);
    }
    SetToolResult(ui, stopped ? L"已停止远程调试" : L"远程调试未启动", theme.success);
    return;
  }

  // R4 远程调试就绪回执
  if (data.Find("port") != nullptr && data.Find("version") != nullptr) {
    const std::wstring host = Utf8ToWide(data.GetString("host"));
    const std::wstring version = Utf8ToWide(data.GetString("version"));
    const std::wstring warning = Utf8ToWide(data.GetString("warning"));
    const int port = static_cast<int>(data.GetNumber("port"));
    std::wstring text = L"远程调试：已就绪 " + (host.empty() ? std::wstring(L"本机") : host) +
                        L":" + std::to_wstring(port);
    if (!version.empty()) {
      text += L" (" + version + L")";
    }
    if (!warning.empty()) {
      text += L" · " + warning;
    }
    if (IsWindow(ui->tools_window)) {
      UpdateDebugStatus(ui->tools_window, text, !warning.empty() || !ok);
    }
    SetToolResult(ui, text, !ok ? theme.error : (!warning.empty() ? theme.warning : theme.success));
    return;
  }

  // R3 诊断命令回执：输出为 base64(UTF-8)，优先交给工具窗口显示
  if (data.Find("cmd_id") != nullptr) {
    std::string output_b64 = data.GetString("output");
    std::string bytes;
    rdp::channel::Base64Decode(output_b64, &bytes);
    std::wstring text = Utf8ToWide(bytes);
    if (data.GetBool("truncated")) {
      if (!text.empty() && text.back() != L'\n') {
        text += L"\r\n";
      }
      text += L"[输出已截断]";
    }
    if (text.empty()) {
      // 失败时优先展示服务端原因（如“传输进行中，请稍后”），无原因再回退错误码
      text = ok ? L"命令完成（无输出）"
                : (message.empty() ? Utf8ToWide(code) : Utf8ToWide(message));
    }
    if (IsWindow(ui->tools_window)) {
      // 成功回执附退出码与耗时，便于判断命令是否异常退出
      std::wstring status;
      if (data.Find("exit_code") != nullptr) {
        const int exit_code = static_cast<int>(data.GetNumber("exit_code"));
        const long long elapsed = static_cast<long long>(data.GetNumber("elapsed_ms"));
        status = (ok ? L"命令完成" : L"命令失败") + std::wstring(L" · 退出码 ") +
                 std::to_wstring(exit_code) + L" · " + std::to_wstring(elapsed) + L" ms";
      }
      UpdateShellResult(ui->tools_window, ok, text, status);
    }
    SetToolResult(ui, ok ? L"命令完成" : Utf8ToWide(code),
                  ok ? theme.success : theme.error);
    return;
  }
  if (ok && code == "OK") {
    // status 回执同时含 pid/admin/viewers，需先按字段结构区分，避免误判为 exec 结果
    if (data.Find("viewers") != nullptr) {
      const bool admin = data.GetBool("admin");
      const int viewers = static_cast<int>(data.GetNumber("viewers"));
      const bool allow = data.GetBool("allow_control");
      SetToolResult(ui, std::wstring(admin ? L"管理员" : L"标准用户") + L"，主控 " +
                            std::to_wstring(viewers) + L" 位，" +
                            (allow ? L"允许键鼠" : L"仅观看"),
                    theme.success);
      return;
    }
    const std::string path = data.GetString("path");
    if (!path.empty()) {
      ui->last_download_path = Utf8ToWide(path);
      if (IsWindow(ui->tools_window)) {
        UpdateLastToolPath(ui->tools_window, ui->last_download_path);
      }
      const std::size_t slash = ui->last_download_path.find_last_of(L"\\/");
      const std::wstring name = slash == std::wstring::npos
                                    ? ui->last_download_path
                                    : ui->last_download_path.substr(slash + 1);
      SetToolResult(ui,
                    L"下发完成：" + name + L"（" +
                        std::to_wstring(static_cast<std::uint64_t>(data.GetNumber("size"))) +
                        L" 字节）",
                    theme.success);
      return;
    }
    const double pid = data.GetNumber("pid");
    if (pid > 0) {
      SetToolResult(ui, L"已启动，pid=" + std::to_wstring(static_cast<std::uint32_t>(pid)),
                    theme.success);
      return;
    }
    SetToolResult(ui, message.empty() ? L"指令完成" : Utf8ToWide(message), theme.success);
    return;
  }

  if (code == "E_CANCELLED" || code == "E_ELEVATE" || code == "E_ADMIN") {
    ui->elev_requested = false;
    EnableWindow(ui->elevate_button, TRUE);
  }
  const std::wstring detail = message.empty() ? Utf8ToWide(code) : Utf8ToWide(message);
  SetToolResult(ui, (code.empty() ? L"失败：" : Utf8ToWide(code) + L"：") + detail, theme.error);
}

void StartTools(ClientUi* ui) {
  if (ui->commands != nullptr) {
    return;
  }
  ui->commands = std::make_unique<CommandClient>(
      [ui](const std::vector<std::string>& frames, std::wstring* error) {
        return ui->viewer != nullptr && ui->viewer->SendChannelFrames(frames, error);
      },
      [ui](std::uint32_t id, bool ok, const std::string& code, const std::string& message,
           const rdp::json::Value& data) {
        HandleCommandResult(ui, id, ok, code, message, data);
      },
      [ui](std::uint32_t, const std::string& code, const std::string& message) {
        if (code == "E_ELEVATING") {
          ui->elev_requested = true;
          EnableWindow(ui->elevate_button, FALSE);
          SetToolResult(
              ui,
              message.empty() ? L"已请求提权，等待现场确认 UAC…" : Utf8ToWide(message),
              rdp::ui::GetTheme().warning);
        } else {
          SetToolResult(ui, Utf8ToWide(message), rdp::ui::GetTheme().primary_start);
        }
      });
  ui->transfer = std::make_unique<TransferClient>(
      [ui](const std::vector<std::string>& frames, std::wstring* error) {
        return ui->viewer != nullptr && ui->viewer->SendChannelFrames(frames, error);
      },
      [ui](const std::string& message, std::wstring* error) {
        return ui->viewer != nullptr && ui->viewer->SendChannelMessage(message, error);
      },
      [ui](const std::wstring& text, int) {
        if (IsWindow(ui->tools_window)) {
          UpdateTransferProgress(ui->tools_window, text, 0);
          if (ui->backup_pending) {
            UpdateBackupStatus(ui->tools_window, L"备份：" + text, false);
          }
        }
      },
      [ui](bool ok, const std::wstring& message) {
        if (ui->backup_pending) {
          FinishBackupDownload(ui, ok, message);
          return;
        }
        if (ui->snapshot_pending) {
          FinishSnapshotDownload(ui, ok, message);
          return;
        }
        if (IsWindow(ui->tools_window)) {
          UpdateTransferResult(ui->tools_window, ok, message);
        }
        SetToolResult(ui, message, ok ? rdp::ui::GetTheme().success : rdp::ui::GetTheme().error);
      });
}

void OnInvitation(ClientUi* ui) {
  if (ui->controller == nullptr) {
    return;
  }
  std::wstring invitation;
  if (!ui->controller->TakeInvitation(&invitation)) {
    return;
  }

  if (ui->viewer == nullptr) {
    ui->viewer = std::make_unique<ViewerHost>();
  }
  ui->viewer->SetChannelFrameCallback([hwnd = ui->hwnd](const std::string& frame) {
    auto* copy = new std::string(frame);
    if (PostMessageW(hwnd, kClientChannelFrameMessage, 0, reinterpret_cast<LPARAM>(copy)) ==
        FALSE) {
      delete copy;
    }
  });
  std::wstring error;
  if (!ui->viewer->Create(ui->hwnd, ui->layout.viewer, &error) ||
      !ui->viewer->Connect(invitation, L"主控端", &error)) {
    ui->generation += 1;
    StopController(ui);
    DestroyViewer(ui);
    ApplyState(ui, UiState::kError,
               error.empty() ? L"无法启动远程桌面 Viewer" : error, rdp::ui::GetTheme().error);
    return;
  }

  ui->channel_ready = ui->viewer->channel_ready();
  StartTools(ui);
  if (!ui->channel_ready) {
    SetToolResult(ui, L"侧信道不可用，仅可看屏", rdp::ui::GetTheme().warning);
  } else {
    SetToolResult(ui, L"", rdp::ui::GetTheme().idle);
  }
  ApplyState(ui, UiState::kWaitingPeer, L"正在建立桌面连接…", rdp::ui::GetTheme().primary_start);
}

void OnConnect(ClientUi* ui) {
  const std::wstring relay = Trim(GetText(ui->relay_edit));
  const std::wstring key_text = Trim(GetText(ui->key_edit));
  const std::string key = NarrowAscii(key_text);
  const rdp::ui::Theme& theme = rdp::ui::GetTheme();

  if (!IsValidRelayAddress(relay)) {
    ApplyState(ui, UiState::kError, L"中转地址应形如 127.0.0.1:9000", theme.error);
    rdp::log::Warn(L"client: invalid relay address");
    return;
  }
  if (!rdp::protocol::IsValidKey(key)) {
    ApplyState(ui, UiState::kError, L"密钥只能包含字母、数字、下划线、短横线（1–64 位）",
               theme.error);
    rdp::log::Warn(L"client: invalid key");
    return;
  }

  std::string host;
  uint16_t port = 0;
  if (!ParseRelayAddress(relay, &host, &port)) {
    ApplyState(ui, UiState::kError, L"中转地址解析失败", theme.error);
    return;
  }

  DestroyViewer(ui);
  ui->generation += 1;
  if (ui->controller == nullptr) {
    ui->controller = std::make_unique<ClientController>(ui->hwnd);
  }
  rdp::config::ClientConfig config;
  config.relay_address = relay;
  config.key = key_text;
  std::wstring config_error;
  if (!rdp::config::SaveClientConfig(config, &config_error) && !config_error.empty()) {
    SetToolResult(ui, config_error, theme.warning);
  }

  ui->controller->Start(host, port, key, ui->generation);
  ApplyState(ui, UiState::kConnecting, L"正在连接中转…", theme.primary_start);
  rdp::log::Info(L"client: connect requested");
}

void OnDisconnect(ClientUi* ui) {
  ui->generation += 1;
  StopController(ui);
  DestroyViewer(ui);
  ApplyState(ui, UiState::kIdle, L"未连接", rdp::ui::GetTheme().idle);
  rdp::log::Info(L"client: disconnected by user");
}

void OnCommand(ClientUi* ui, WPARAM wparam) {
  const int id = LOWORD(wparam);
  const int code = HIWORD(wparam);

  if (id == kRelayEditId || id == kKeyEditId || id == kUrlEditId || id == kShaEditId) {
    if (code == EN_SETFOCUS) {
      ui->focused_edit = id;
    } else if (code == EN_KILLFOCUS) {
      ui->focused_edit = 0;
    } else {
      return;
    }
    InvalidateRect(ui->hwnd, &ui->layout.relay_frame, FALSE);
    InvalidateRect(ui->hwnd, &ui->layout.key_frame, FALSE);
    InvalidateRect(ui->hwnd, &ui->layout.url_frame, FALSE);
    InvalidateRect(ui->hwnd, &ui->layout.sha_frame, FALSE);
    return;
  }

  if (code != BN_CLICKED) {
    return;
  }
  if (id == kConnectButtonId) {
    OnConnect(ui);
  } else if (id == kDisconnectButtonId) {
    OnDisconnect(ui);
  } else if (id == kDownloadButtonId) {
    if (ui->commands == nullptr) {
      SetToolResult(ui, L"侧信道不可用", rdp::ui::GetTheme().error);
      return;
    }
    const std::wstring url = Trim(GetText(ui->url_edit));
    const std::wstring sha = Trim(GetText(ui->sha_edit));
    if (url.size() > 2048 ||
        (url.rfind(L"http://", 0) != 0 && url.rfind(L"https://", 0) != 0)) {
      SetToolResult(ui, L"URL 必须以 http:// 或 https:// 开头", rdp::ui::GetTheme().error);
      return;
    }
    if (!IsHex64(sha)) {
      SetToolResult(ui, L"SHA256 必须是 64 位十六进制", rdp::ui::GetTheme().error);
      return;
    }
    std::wstring error;
    if (!ui->commands->SendDownload(url, NarrowAscii(sha), &error)) {
      SetToolResult(ui, error, rdp::ui::GetTheme().error);
      return;
    }
    UiLog("send download url_len=%zu", url.size());
    SetToolResult(ui, L"正在下发…", rdp::ui::GetTheme().primary_start);
  } else if (id == kExecButtonId) {
    if (ui->commands == nullptr) {
      SetToolResult(ui, L"侧信道不可用", rdp::ui::GetTheme().error);
      return;
    }
    if (ui->last_download_path.empty()) {
      SetToolResult(ui, L"请先下发文件", rdp::ui::GetTheme().error);
      return;
    }
    std::wstring error;
    if (!ui->commands->SendExec(ui->last_download_path, &error)) {
      SetToolResult(ui, error, rdp::ui::GetTheme().error);
      return;
    }
    SetToolResult(ui, L"正在启动…", rdp::ui::GetTheme().primary_start);
  } else if (id == kStatusButtonId) {
    if (ui->commands == nullptr) {
      SetToolResult(ui, L"侧信道不可用", rdp::ui::GetTheme().error);
      return;
    }
    std::wstring error;
    if (!ui->commands->SendStatus(&error)) {
      SetToolResult(ui, error, rdp::ui::GetTheme().error);
      return;
    }
    UiLog("send status");
    SetToolResult(ui, L"正在查询…", rdp::ui::GetTheme().primary_start);
  } else if (id == kElevateButtonId) {
    if (ui->commands == nullptr) {
      SetToolResult(ui, L"侧信道不可用", rdp::ui::GetTheme().error);
      return;
    }
    std::wstring error;
    if (!ui->commands->SendElevate(&error)) {
      SetToolResult(ui, error, rdp::ui::GetTheme().error);
      return;
    }
    ui->elev_requested = true;
    EnableWindow(ui->elevate_button, FALSE);
    SetToolResult(ui, L"已请求提权，等待现场确认 UAC…", rdp::ui::GetTheme().warning);
  } else if (id == kTransferButtonId || id == kShellButtonId) {
    UiLog("open tools commands=%p transfer=%p", static_cast<void*>(ui->commands.get()),
          static_cast<void*>(ui->transfer.get()));
    if (ui->commands == nullptr || ui->transfer == nullptr) {
      SetToolResult(ui, L"侧信道不可用", rdp::ui::GetTheme().error);
      return;
    }
    if (!IsWindow(ui->tools_window)) {
      ToolsCallbacks callbacks;
      callbacks.upload = [ui](const std::wstring& local_path) {
        std::wstring error;
        if (ui->transfer != nullptr && !ui->transfer->StartUpload(local_path, &error)) {
          if (IsWindow(ui->tools_window)) {
            UpdateTransferResult(ui->tools_window, false, error);
          }
          SetToolResult(ui, error, rdp::ui::GetTheme().error);
        }
      };
      callbacks.download = [ui](const std::wstring& remote_path,
                                const std::wstring& local_path) {
        std::wstring error;
        if (ui->transfer != nullptr &&
            !ui->transfer->StartDownload(remote_path, local_path, &error)) {
          if (IsWindow(ui->tools_window)) {
            UpdateTransferResult(ui->tools_window, false, error);
          }
          SetToolResult(ui, error, rdp::ui::GetTheme().error);
        }
      };
      callbacks.shell = [ui](int cmd_id, const std::wstring& target) {
        std::wstring error;
        if (ui->commands == nullptr || !ui->commands->SendShell(cmd_id, target, &error)) {
          if (IsWindow(ui->tools_window)) {
            UpdateShellResult(ui->tools_window, false, error);
          }
          return;
        }
        if (IsWindow(ui->tools_window)) {
          UpdateShellPending(ui->tools_window, L"正在执行…");
        }
      };
      callbacks.cancel = [ui]() {
        if (ui->transfer != nullptr) {
          ui->transfer->Cancel();
        }
      };
      callbacks.debug_prepare = [ui](int port) {
        const rdp::ui::Theme& theme = rdp::ui::GetTheme();
        if (ui->commands == nullptr) {
          SetToolResult(ui, L"侧信道不可用", theme.error);
          return;
        }
        std::wstring error;
        if (!ui->commands->SendDebugPrepare(port, &error)) {
          if (IsWindow(ui->tools_window)) {
            UpdateDebugStatus(ui->tools_window, L"远程调试：" + error, true);
          }
          SetToolResult(ui, error, theme.error);
          return;
        }
        if (IsWindow(ui->tools_window)) {
          UpdateDebugStatus(ui->tools_window, L"远程调试：正在准备…", false);
        }
      };
      callbacks.debug_stop = [ui]() {
        const rdp::ui::Theme& theme = rdp::ui::GetTheme();
        if (ui->commands == nullptr) {
          SetToolResult(ui, L"侧信道不可用", theme.error);
          return;
        }
        std::wstring error;
        if (!ui->commands->SendDebugStop(&error)) {
          if (IsWindow(ui->tools_window)) {
            UpdateDebugStatus(ui->tools_window, L"远程调试：" + error, true);
          }
          SetToolResult(ui, error, theme.error);
          return;
        }
        if (IsWindow(ui->tools_window)) {
          UpdateDebugStatus(ui->tools_window, L"远程调试：正在停止…", false);
        }
      };
      callbacks.snapshot = [ui]() {
        const rdp::ui::Theme& theme = rdp::ui::GetTheme();
        if (ui->commands == nullptr) {
          SetToolResult(ui, L"侧信道不可用", theme.error);
          return;
        }
        std::wstring error;
        if (!ui->commands->SendSnapshot(&error)) {
          if (IsWindow(ui->tools_window)) {
            UpdateSnapshotStatus(ui->tools_window, L"现场快照：" + error, true);
          }
          SetToolResult(ui, error, theme.error);
          return;
        }
        if (IsWindow(ui->tools_window)) {
          UpdateSnapshotStatus(ui->tools_window, L"现场快照：正在采集…", false);
        }
      };
      callbacks.open_snapshot = [ui]() {
        if (ui->snapshot_dir.empty()) {
          SetToolResult(ui, L"请先采集现场快照", rdp::ui::GetTheme().error);
          return;
        }
        ShellExecuteW(ui->hwnd, L"open", ui->snapshot_dir.c_str(), nullptr, nullptr,
                      SW_SHOWNORMAL);
      };
      callbacks.copy_summary = [ui]() {
        const rdp::ui::Theme& theme = rdp::ui::GetTheme();
        if (ui->snapshot_dir.empty()) {
          SetToolResult(ui, L"请先采集现场快照", theme.error);
          return;
        }
        std::string bytes;
        if (!ReadWholeFile(ui->snapshot_dir + L"\\report.txt", &bytes)) {
          SetToolResult(ui, L"读取 report.txt 失败", theme.error);
          return;
        }
        if (bytes.size() >= 3 && static_cast<unsigned char>(bytes[0]) == 0xEF &&
            static_cast<unsigned char>(bytes[1]) == 0xBB &&
            static_cast<unsigned char>(bytes[2]) == 0xBF) {
          bytes.erase(0, 3);
        }
        if (!WriteClipboardText(ui->hwnd, Utf8ToWide(bytes))) {
          SetToolResult(ui, L"写入剪贴板失败", theme.error);
          return;
        }
        SetToolResult(ui, L"快照摘要已复制到剪贴板", theme.success);
      };
      callbacks.execute_action = [ui](int type, int cmd_id, const std::wstring& target_or_path) {
        const rdp::ui::Theme& theme = rdp::ui::GetTheme();
        if (ui->commands == nullptr) {
          SetToolResult(ui, L"侧信道不可用", theme.error);
          return;
        }
        if (ui->snapshot_dir.empty()) {
          SetToolResult(ui, L"请先采集现场快照，建议动作会记录到快照目录", theme.error);
          return;
        }
        std::wstring error;
        if (type == 1) {
          if (target_or_path.empty()) {
            SetToolResult(ui, L"工具路径为空", theme.error);
            return;
          }
          if (!ui->commands->SendExec(target_or_path, &error)) {
            SetToolResult(ui, error, theme.error);
            return;
          }
          ui->action_type = L"工具";
          ui->action_detail = target_or_path;
        } else {
          const auto* spec = rdp::shell::Find(cmd_id);
          if (spec == nullptr) {
            SetToolResult(ui, L"未知诊断命令", theme.error);
            return;
          }
          if (!ui->commands->SendShell(cmd_id, target_or_path, &error)) {
            SetToolResult(ui, error, theme.error);
            return;
          }
          ui->action_type = L"命令";
          ui->action_detail = std::wstring(spec->name) +
                              (target_or_path.empty() ? std::wstring() : L" " + target_or_path);
        }
        ui->action_pending = true;
        SetToolResult(ui, L"正在执行建议动作…", theme.primary_start);
      };
      callbacks.backup = [ui](const std::wstring& source_dir, const std::wstring& save_dir) {
        const rdp::ui::Theme& theme = rdp::ui::GetTheme();
        if (ui->commands == nullptr) {
          SetToolResult(ui, L"侧信道不可用", theme.error);
          return;
        }
        ui->backup_save_dir = save_dir;
        ui->backup_files = 0;
        ui->backup_size = 0;
        ui->backup_partial = 0;
        ui->backup_elapsed = 0;
        std::wstring error;
        if (!ui->commands->SendBackup(source_dir, &error)) {
          if (IsWindow(ui->tools_window)) {
            UpdateBackupStatus(ui->tools_window, L"备份：" + error, true);
            SetBackupBusy(ui->tools_window, false);
          }
          SetToolResult(ui, error, theme.error);
          return;
        }
        ui->backup_request_pending = true;
        if (IsWindow(ui->tools_window)) {
          UpdateBackupStatus(ui->tools_window, L"备份：正在打包…", false);
          SetBackupBusy(ui->tools_window, true);
        }
        SetToolResult(ui, L"正在打包备份…", theme.primary_start);
      };
      callbacks.backup_cancel = [ui]() {
        const rdp::ui::Theme& theme = rdp::ui::GetTheme();
        if (ui->backup_pending && ui->transfer != nullptr) {
          // 传输取消后由完成回调统一复位
          ui->transfer->Cancel();
          return;
        }
        if (ui->backup_request_pending && ui->commands != nullptr) {
          ui->commands->Reset();
        }
        ui->backup_request_pending = false;
        if (IsWindow(ui->tools_window)) {
          UpdateBackupStatus(ui->tools_window, L"备份：已取消", false);
          SetBackupBusy(ui->tools_window, false);
        }
        SetToolResult(ui, L"已取消备份", theme.idle);
      };
      callbacks.monitor_select = [ui](int index) {
        ui->monitor_index = index;
        ApplyMonitorFocus(ui);
      };
      callbacks.monitor_refresh = [ui]() {
        const rdp::ui::Theme& theme = rdp::ui::GetTheme();
        if (ui->commands == nullptr) {
          SetToolResult(ui, L"侧信道不可用", theme.error);
          return;
        }
        std::wstring error;
        if (!ui->commands->SendMonitorList(&error)) {
          if (IsWindow(ui->tools_window)) {
            UpdateMonitorStatus(ui->tools_window, L"显示器：" + error, true);
          }
          SetToolResult(ui, error, theme.error);
          return;
        }
        ui->monitor_request_pending = true;
        if (IsWindow(ui->tools_window)) {
          UpdateMonitorStatus(ui->tools_window, L"显示器：正在获取…", false);
        }
      };
      ui->tools_window = CreateToolsWindow(ui->hwnd, std::move(callbacks));
    } else {
      SetForegroundWindow(ui->tools_window);
    }
  }
}

void OnDrawItem(ClientUi* ui, LPARAM lparam) {
  auto* item = reinterpret_cast<DRAWITEMSTRUCT*>(lparam);
  if (item->CtlID != kConnectButtonId && item->CtlID != kDisconnectButtonId &&
      item->CtlID != kDownloadButtonId && item->CtlID != kExecButtonId &&
      item->CtlID != kStatusButtonId && item->CtlID != kElevateButtonId &&
      item->CtlID != kTransferButtonId && item->CtlID != kShellButtonId) {
    return;
  }

  rdp::ui::FillControlBackground(ui->hwnd, item->hwndItem, item->hDC, item->rcItem);

  wchar_t text[64]{};
  GetWindowTextW(item->hwndItem, text, 64);
  rdp::ui::DrawGlossButton(item->hDC, item->rcItem, text, ui->button_font,
                           item->CtlID == kConnectButtonId,
                           (item->itemState & ODS_SELECTED) != 0,
                           (item->itemState & ODS_DISABLED) == 0,
                           (item->itemState & ODS_FOCUS) != 0);
}

void DestroyUi(ClientUi* ui) {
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
  auto* ui = reinterpret_cast<ClientUi*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

  switch (message) {
    case WM_CREATE: {
      auto* created = new ClientUi();
      created->hwnd = hwnd;
      created->dpi = UiDpi(hwnd);
      created->title_font = rdp::ui::CreateUiFont(created->dpi, 18, true);
      created->body_font = rdp::ui::CreateUiFont(created->dpi, 10, false);
      created->small_font = rdp::ui::CreateUiFont(created->dpi, 9, false);
      created->button_font = rdp::ui::CreateUiFont(created->dpi, 10, true);
      created->edit_brush = CreateSolidBrush(RGB(0xFF, 0xFF, 0xFF));
      SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(created));
      CreateChildControls(created);
      created->layout = ComputeLayout(created);
      MoveControls(created);

      rdp::config::ClientConfig config;
      std::wstring config_error;
      if (rdp::config::LoadClientConfig(&config, &config_error)) {
        if (!config.relay_address.empty()) {
          SetWindowTextW(created->relay_edit, config.relay_address.c_str());
        }
        if (!config.key.empty()) {
          SetWindowTextW(created->key_edit, config.key.c_str());
        }
      }
      ApplyState(created, UiState::kIdle,
                 config_error.empty() ? L"未连接" : (L"未连接（" + config_error + L"）"),
                 config_error.empty() ? rdp::ui::GetTheme().idle
                                      : rdp::ui::GetTheme().warning);
      return 0;
    }
    case WM_SIZE: {
      if (ui != nullptr) {
        ui->layout = ComputeLayout(ui);
        MoveControls(ui);
        if (ui->viewer != nullptr) {
          ui->viewer->SetBounds(ui->layout.viewer);
        }
        InvalidateRect(hwnd, nullptr, FALSE);
      }
      return 0;
    }
    case WM_ERASEBKGND:
      return 1;
    case WM_PAINT:
      if (ui != nullptr) {
        PaintClient(ui);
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
    case kClientPairedMessage:
      if (ui != nullptr && static_cast<UINT>(wparam) == ui->generation) {
        UiLog("paired message");
        ApplyState(ui, UiState::kWaitingPeer, L"已配对，等待被控端下发邀请…",
                   rdp::ui::GetTheme().primary_start);
      }
      return 0;
    case kClientInvitationMessage:
      if (ui != nullptr && static_cast<UINT>(wparam) == ui->generation) {
        OnInvitation(ui);
      }
      return 0;
    case kClientViewingMessage:
      if (ui != nullptr && static_cast<UINT>(wparam) == ui->generation) {
        ui->channel_ready = ui->viewer != nullptr && ui->viewer->channel_ready();
        ApplyState(ui, UiState::kViewing, L"已连接，正在显示被控桌面", rdp::ui::GetTheme().success);
      }
      return 0;
    case kClientChannelFrameMessage: {
      auto* frame = reinterpret_cast<std::string*>(lparam);
      if (ui != nullptr && frame != nullptr) {
        if (ui->transfer != nullptr) {
          ui->transfer->OnFrame(*frame);
        }
        if (ui->commands != nullptr) {
          ui->commands->OnFrame(*frame);
        }
      }
      delete frame;
      return 0;
    }
    case kClientErrorMessage:
      if (ui != nullptr && static_cast<UINT>(wparam) == ui->generation) {
        std::wstring error_text =
            ui->controller != nullptr ? ui->controller->LastError() : L"连接失败";
        if (error_text.empty()) {
          error_text = L"连接失败";
        }
        UiLog("client error=%ls", error_text.c_str());
        ui->generation += 1;
        StopController(ui);
        DestroyViewer(ui);
        ApplyState(ui, UiState::kError, error_text, rdp::ui::GetTheme().error);
      }
      return 0;
    case kClientDisconnectedMessage:
      if (ui != nullptr && static_cast<UINT>(wparam) == ui->generation) {
        const bool elevated = ui->elev_requested || (ui->commands != nullptr &&
                                                     ui->commands->elevating());
        ui->generation += 1;
        StopController(ui);
        DestroyViewer(ui);
        ApplyState(ui, UiState::kIdle,
                   elevated ? L"被控端已提权重启，请点击“连接”重连" : L"被控端已断开，可重新连接",
                   rdp::ui::GetTheme().idle);
      }
      return 0;
    case WM_TIMER:
      if (ui != nullptr && wparam == kQualityTimerId && ui->commands != nullptr) {
        ui->commands->OnTick(GetTickCount64());
      }
      if (ui != nullptr && wparam == kQualityTimerId && ui->transfer != nullptr) {
        ui->transfer->OnTick(GetTickCount64());
      }
      if (ui != nullptr && wparam == kQualityTimerId &&
          ui->state == UiState::kViewing && ui->controller != nullptr) {
        const bool stalled = ui->controller->stalled(kWeakNetworkStallMs);
        if (stalled != ui->weak_network) {
          ui->weak_network = stalled;
          ApplyState(ui, UiState::kViewing,
                     stalled ? L"网络较差，画面可能卡顿" : L"已连接，正在显示被控桌面",
                     stalled ? rdp::ui::GetTheme().warning : rdp::ui::GetTheme().success);
        }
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
        info->ptMinTrackSize.x = S(ui, 760);
        info->ptMinTrackSize.y = S(ui, 820);
      }
      return 0;
    }
    case WM_DESTROY:
      if (ui != nullptr) {
        StopController(ui);
        DestroyViewer(ui);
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

int RunClientUi(HINSTANCE instance) {
  // Viewer 为 ActiveX 控件，UI 线程需以 STA 初始化 OLE
  const HRESULT ole_result = OleInitialize(nullptr);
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
    rdp::ui::ShutdownTheme();
    if (winsock_ready) {
      rdp::net::ShutdownWinsock();
    }
    if (SUCCEEDED(ole_result)) {
      OleUninitialize();
    }
    return 1;
  }

  const UINT dpi = UiDpi(nullptr);
  RECT window_rect{0, 0, rdp::ui::ScaleForDpi(900, dpi), rdp::ui::ScaleForDpi(880, dpi)};
  AdjustWindowRectEx(&window_rect, WS_OVERLAPPEDWINDOW, FALSE, 0);
  rdp::ui::FitWindowToWorkArea(&window_rect);

  HWND hwnd = CreateWindowExW(0, kClassName, kWindowTitle, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                              window_rect.left, window_rect.top,
                              window_rect.right - window_rect.left,
                              window_rect.bottom - window_rect.top, nullptr, nullptr, instance,
                              nullptr);
  if (hwnd == nullptr) {
    rdp::ui::ShutdownTheme();
    if (winsock_ready) {
      rdp::net::ShutdownWinsock();
    }
    if (SUCCEEDED(ole_result)) {
      OleUninitialize();
    }
    return 1;
  }

  ShowWindow(hwnd, SW_SHOW);
  UpdateWindow(hwnd);
  rdp::log::Info(L"client: ui ready");

  MSG msg{};
  while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }

  rdp::ui::ShutdownTheme();
  if (winsock_ready) {
    rdp::net::ShutdownWinsock();
  }
  if (SUCCEEDED(ole_result)) {
    OleUninitialize();
  }
  return 0;
}

}  // namespace rdp::client
