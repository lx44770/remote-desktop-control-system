#include "r3_tools_window.h"

#include "common/shell_commands.h"
#include "common/ui_theme.h"

#include <commdlg.h>
#include <shlobj.h>

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

namespace rdp::client {
namespace {

constexpr wchar_t kClassName[] = L"RdpToolsWindow";
constexpr wchar_t kTitle[] = L"文件传输与诊断";

constexpr int kRemoteEditId = 1001;
constexpr int kProgressId = 1002;
constexpr int kComboId = 1003;
constexpr int kTargetEditId = 1004;
constexpr int kOutputEditId = 1005;
constexpr int kShellStatusId = 1006;
constexpr int kDebugPortEditId = 1007;
constexpr int kDebugStatusId = 1008;
constexpr int kSnapshotStatusId = 1009;
constexpr int kBackupDirEditId = 1011;
constexpr int kBackupStatusId = 1012;
constexpr int kMonitorComboId = 1013;
constexpr int kMonitorStatusId = 1014;
constexpr int kUploadButtonId = 3001;
constexpr int kDownloadButtonId = 3002;
constexpr int kCancelButtonId = 3003;
constexpr int kRunButtonId = 3004;
constexpr int kDebugPrepareButtonId = 3005;
constexpr int kDebugStopButtonId = 3006;
constexpr int kSnapshotButtonId = 3007;
constexpr int kOpenSnapshotButtonId = 3008;
constexpr int kCopySummaryButtonId = 3009;
constexpr int kSuggestActionButtonId = 3010;
constexpr int kChooseBackupButtonId = 3011;
constexpr int kStartBackupButtonId = 3012;
constexpr int kCancelBackupButtonId = 3013;
constexpr int kRefreshMonitorButtonId = 3014;

constexpr wchar_t kActionClassName[] = L"RdpActionDialog";
constexpr int kActionTypeId = 1101;
constexpr int kActionCmdId = 1102;
constexpr int kActionTargetId = 1103;
constexpr int kActionToolId = 1104;
constexpr int kActionOkId = 3101;
constexpr int kActionCancelId = 3102;

void ToolsLog(const char* format, ...) {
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
  const std::wstring path = std::wstring(temp) + L"rdp_r2_poc\\tools.log";
  HANDLE file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr,
                            OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return;
  }
  DWORD written = 0;
  WriteFile(file, buffer, static_cast<DWORD>(strlen(buffer)), &written, nullptr);
  CloseHandle(file);
}

struct ToolsState {
  ToolsCallbacks callbacks;
  HWND transfer_label = nullptr;
  HWND remote_label = nullptr;
  HWND shell_label = nullptr;
  HWND remote_edit = nullptr;
  HWND progress = nullptr;
  HWND combo = nullptr;
  HWND target_edit = nullptr;
  HWND output = nullptr;
  HWND shell_status = nullptr;
  HWND upload_button = nullptr;
  HWND download_button = nullptr;
  HWND cancel_button = nullptr;
  HWND run_button = nullptr;
  HWND r4_label = nullptr;
  HWND port_edit = nullptr;
  HWND debug_prepare_button = nullptr;
  HWND debug_stop_button = nullptr;
  HWND debug_status = nullptr;
  HWND snapshot_button = nullptr;
  HWND open_snapshot_button = nullptr;
  HWND copy_summary_button = nullptr;
  HWND suggest_action_button = nullptr;
  HWND snapshot_status = nullptr;
  HWND backup_label = nullptr;
  HWND backup_dir_edit = nullptr;
  HWND choose_backup_button = nullptr;
  HWND start_backup_button = nullptr;
  HWND cancel_backup_button = nullptr;
  HWND backup_status = nullptr;
  HWND monitor_combo = nullptr;
  HWND refresh_monitor_button = nullptr;
  HWND monitor_status = nullptr;
  std::wstring backup_save_dir;
  HWND action_dialog = nullptr;
  std::wstring last_tool_path;
  bool noauth_confirmed = false;
  HFONT body_font = nullptr;
  HFONT button_font = nullptr;
  UINT dpi = 96;
};

ToolsState* StateOf(HWND hwnd) {
  return reinterpret_cast<ToolsState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
}

int Scaled(ToolsState* state, int value) {
  return rdp::ui::ScaleForDpi(value, state != nullptr ? state->dpi : 96);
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

std::wstring FileNameOf(const std::wstring& path) {
  const std::size_t slash = path.find_last_of(L"\\/");
  return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

HWND MakeButton(HWND parent, HINSTANCE instance, int id, const wchar_t* text, ToolsState* state) {
  HWND button = CreateWindowExW(
      0, L"BUTTON", text, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, 0, 0, 0, 0, parent,
      reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, nullptr);
  SendMessageW(button, WM_SETFONT, reinterpret_cast<WPARAM>(state->button_font), TRUE);
  return button;
}

void LayoutControls(HWND hwnd, ToolsState* state) {
  RECT client{};
  GetClientRect(hwnd, &client);
  const int margin = Scaled(state, 20);
  const int full = client.right - margin * 2;
  int y = Scaled(state, 16);

  MoveWindow(state->transfer_label, margin, y, full, Scaled(state, 20), TRUE);
  y += Scaled(state, 24);
  MoveWindow(state->upload_button, margin, y, Scaled(state, 130), Scaled(state, 34), TRUE);
  y += Scaled(state, 46);

  MoveWindow(state->remote_label, margin, y, full, Scaled(state, 18), TRUE);
  MoveWindow(state->remote_edit, margin, y + Scaled(state, 18), full, Scaled(state, 28), TRUE);
  y += Scaled(state, 56);

  MoveWindow(state->download_button, margin, y, Scaled(state, 130), Scaled(state, 34), TRUE);
  y += Scaled(state, 44);

  MoveWindow(state->progress, margin, y + Scaled(state, 6), full - Scaled(state, 100),
             Scaled(state, 22), TRUE);
  MoveWindow(state->cancel_button, margin + full - Scaled(state, 90), y, Scaled(state, 90),
             Scaled(state, 30), TRUE);
  y += Scaled(state, 44);

  MoveWindow(state->r4_label, margin, y, full, Scaled(state, 20), TRUE);
  y += Scaled(state, 24);
  MoveWindow(state->port_edit, margin, y, Scaled(state, 76), Scaled(state, 28), TRUE);
  MoveWindow(state->debug_prepare_button, margin + Scaled(state, 84), y, Scaled(state, 120),
             Scaled(state, 30), TRUE);
  MoveWindow(state->debug_stop_button, margin + Scaled(state, 212), y, Scaled(state, 80),
             Scaled(state, 30), TRUE);
  y += Scaled(state, 36);
  MoveWindow(state->debug_status, margin, y, full, Scaled(state, 18), TRUE);
  y += Scaled(state, 24);
  MoveWindow(state->snapshot_button, margin, y, Scaled(state, 120), Scaled(state, 30), TRUE);
  MoveWindow(state->open_snapshot_button, margin + Scaled(state, 128), y, Scaled(state, 110),
             Scaled(state, 30), TRUE);
  MoveWindow(state->copy_summary_button, margin + Scaled(state, 246), y, Scaled(state, 90),
             Scaled(state, 30), TRUE);
  MoveWindow(state->suggest_action_button, margin + Scaled(state, 344), y, Scaled(state, 120),
             Scaled(state, 30), TRUE);
  y += Scaled(state, 36);
  MoveWindow(state->snapshot_status, margin, y, full, Scaled(state, 18), TRUE);
  y += Scaled(state, 24);

  MoveWindow(state->backup_label, margin, y, full, Scaled(state, 20), TRUE);
  y += Scaled(state, 24);
  MoveWindow(state->backup_dir_edit, margin, y, full - Scaled(state, 138), Scaled(state, 28), TRUE);
  MoveWindow(state->choose_backup_button, margin + full - Scaled(state, 130), y, Scaled(state, 130),
             Scaled(state, 30), TRUE);
  y += Scaled(state, 36);
  MoveWindow(state->start_backup_button, margin, y, Scaled(state, 100), Scaled(state, 30), TRUE);
  MoveWindow(state->cancel_backup_button, margin + Scaled(state, 108), y, Scaled(state, 70),
             Scaled(state, 30), TRUE);
  MoveWindow(state->backup_status, margin + Scaled(state, 190), y + Scaled(state, 6),
             full - Scaled(state, 190), Scaled(state, 22), TRUE);
  y += Scaled(state, 40);

  MoveWindow(state->monitor_combo, margin, y, Scaled(state, 340), Scaled(state, 200), TRUE);
  MoveWindow(state->refresh_monitor_button, margin + Scaled(state, 348), y, Scaled(state, 90),
             Scaled(state, 30), TRUE);
  MoveWindow(state->monitor_status, margin + Scaled(state, 450), y + Scaled(state, 6),
             full - Scaled(state, 450), Scaled(state, 22), TRUE);
  y += Scaled(state, 42);

  MoveWindow(state->shell_label, margin, y, full, Scaled(state, 20), TRUE);
  y += Scaled(state, 24);
  MoveWindow(state->combo, margin, y, Scaled(state, 220), Scaled(state, 200), TRUE);
  MoveWindow(state->target_edit, margin + Scaled(state, 232), y, Scaled(state, 190),
             Scaled(state, 28), TRUE);
  MoveWindow(state->run_button, margin + Scaled(state, 432), y, Scaled(state, 90),
             Scaled(state, 30), TRUE);
  y += Scaled(state, 42);

  const int bottom = client.bottom - margin;
  const int output_height = bottom - y - Scaled(state, 30);
  MoveWindow(state->output, margin, y, full, output_height > 40 ? output_height : 40, TRUE);
  MoveWindow(state->shell_status, margin, bottom - Scaled(state, 22), full, Scaled(state, 20),
             TRUE);
}

void OnCreate(HWND hwnd, ToolsState* state) {
  HINSTANCE instance = GetModuleHandleW(nullptr);
  state->dpi = rdp::ui::GetSystemDpi(hwnd);
  state->body_font = rdp::ui::CreateUiFont(state->dpi, 10, false);
  state->button_font = rdp::ui::CreateUiFont(state->dpi, 10, true);

  state->transfer_label =
      CreateWindowExW(0, L"STATIC", L"文件传输（被控端受控目录）", WS_CHILD | WS_VISIBLE, 0, 0, 0,
                      0, hwnd, nullptr, instance, nullptr);
  state->upload_button = MakeButton(hwnd, instance, kUploadButtonId, L"上传文件…", state);
  state->download_button = MakeButton(hwnd, instance, kDownloadButtonId, L"取回文件…", state);
  state->cancel_button = MakeButton(hwnd, instance, kCancelButtonId, L"取消", state);
  state->run_button = MakeButton(hwnd, instance, kRunButtonId, L"运行", state);

  state->remote_label = CreateWindowExW(
      0, L"STATIC", L"远程相对路径（rdp_tools 或 rdp_transfer 下）", WS_CHILD | WS_VISIBLE, 0, 0,
      0, 0, hwnd, nullptr, instance, nullptr);
  state->remote_edit = CreateWindowExW(
      WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 0, 0, 0, 0, hwnd,
      reinterpret_cast<HMENU>(static_cast<INT_PTR>(kRemoteEditId)), instance, nullptr);
  state->progress = CreateWindowExW(0, L"STATIC", L"空闲", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0,
                                   hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kProgressId)),
                                   instance, nullptr);

  state->r4_label = CreateWindowExW(0, L"STATIC", L"运维辅助（VS 远程调试 / 现场快照）",
                                    WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, hwnd, nullptr, instance,
                                    nullptr);
  state->port_edit = CreateWindowExW(
      WS_EX_CLIENTEDGE, L"EDIT", L"4026", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | ES_NUMBER, 0, 0,
      0, 0, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kDebugPortEditId)), instance,
      nullptr);
  state->debug_prepare_button =
      MakeButton(hwnd, instance, kDebugPrepareButtonId, L"准备远程调试", state);
  state->debug_stop_button = MakeButton(hwnd, instance, kDebugStopButtonId, L"停止", state);
  state->debug_status = CreateWindowExW(
      0, L"STATIC", L"远程调试：未启动", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, hwnd,
      reinterpret_cast<HMENU>(static_cast<INT_PTR>(kDebugStatusId)), instance, nullptr);
  state->snapshot_button = MakeButton(hwnd, instance, kSnapshotButtonId, L"采集现场快照", state);
  state->open_snapshot_button =
      MakeButton(hwnd, instance, kOpenSnapshotButtonId, L"打开快照目录", state);
  state->copy_summary_button =
      MakeButton(hwnd, instance, kCopySummaryButtonId, L"复制摘要", state);
  state->suggest_action_button =
      MakeButton(hwnd, instance, kSuggestActionButtonId, L"执行建议动作", state);
  state->snapshot_status = CreateWindowExW(
      0, L"STATIC", L"现场快照：尚未采集", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, hwnd,
      reinterpret_cast<HMENU>(static_cast<INT_PTR>(kSnapshotStatusId)), instance, nullptr);

  state->backup_label = CreateWindowExW(
      0, L"STATIC", L"备份上传（被控端目录打包后回传保存）", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0,
      hwnd, nullptr, instance, nullptr);
  state->backup_dir_edit = CreateWindowExW(
      WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 0, 0, 0, 0, hwnd,
      reinterpret_cast<HMENU>(static_cast<INT_PTR>(kBackupDirEditId)), instance, nullptr);
  state->choose_backup_button =
      MakeButton(hwnd, instance, kChooseBackupButtonId, L"选择保存目录…", state);
  state->start_backup_button = MakeButton(hwnd, instance, kStartBackupButtonId, L"开始备份", state);
  state->cancel_backup_button =
      MakeButton(hwnd, instance, kCancelBackupButtonId, L"取消", state);
  state->backup_status = CreateWindowExW(
      0, L"STATIC", L"备份：空闲", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, hwnd,
      reinterpret_cast<HMENU>(static_cast<INT_PTR>(kBackupStatusId)), instance, nullptr);
  state->monitor_combo = CreateWindowExW(
      WS_EX_CLIENTEDGE, L"COMBOBOX", L"",
      WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL, 0, 0, 0, 0, hwnd,
      reinterpret_cast<HMENU>(static_cast<INT_PTR>(kMonitorComboId)), instance, nullptr);
  SendMessageW(state->monitor_combo, CB_ADDSTRING, 0,
               reinterpret_cast<LPARAM>(L"（点击刷新获取显示器）"));
  SendMessageW(state->monitor_combo, CB_SETCURSEL, 0, 0);
  state->refresh_monitor_button =
      MakeButton(hwnd, instance, kRefreshMonitorButtonId, L"刷新", state);
  state->monitor_status = CreateWindowExW(
      0, L"STATIC", L"显示器：未获取", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, hwnd,
      reinterpret_cast<HMENU>(static_cast<INT_PTR>(kMonitorStatusId)), instance, nullptr);

  wchar_t profile[MAX_PATH]{};
  if (GetEnvironmentVariableW(L"USERPROFILE", profile, MAX_PATH) > 0) {
    const std::wstring documents = std::wstring(profile) + L"\\Documents";
    if (GetFileAttributesW(documents.c_str()) != INVALID_FILE_ATTRIBUTES) {
      SetWindowTextW(state->backup_dir_edit, documents.c_str());
    }
  }

  state->shell_label =
      CreateWindowExW(0, L"STATIC", L"诊断命令（白名单）", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0,
                      hwnd, nullptr, instance, nullptr);
  state->combo = CreateWindowExW(
      WS_EX_CLIENTEDGE, L"COMBOBOX", L"",
      WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL, 0, 0, 0, 0, hwnd,
      reinterpret_cast<HMENU>(static_cast<INT_PTR>(kComboId)), instance, nullptr);
  for (const auto& spec : rdp::shell::Commands()) {
    SendMessageW(state->combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(spec.name));
  }
  SendMessageW(state->combo, CB_SETCURSEL, 0, 0);
  state->target_edit = CreateWindowExW(
      WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 0, 0, 0, 0, hwnd,
      reinterpret_cast<HMENU>(static_cast<INT_PTR>(kTargetEditId)), instance, nullptr);
  state->output = CreateWindowExW(
      WS_EX_CLIENTEDGE, L"EDIT", L"",
      WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL, 0, 0, 0,
      0, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kOutputEditId)), instance, nullptr);
  state->shell_status = CreateWindowExW(
      0, L"STATIC", L"", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, hwnd,
      reinterpret_cast<HMENU>(static_cast<INT_PTR>(kShellStatusId)), instance, nullptr);

  HFONT body = state->body_font;
  SendMessageW(state->remote_edit, WM_SETFONT, reinterpret_cast<WPARAM>(body), TRUE);
  SendMessageW(state->combo, WM_SETFONT, reinterpret_cast<WPARAM>(body), TRUE);
  SendMessageW(state->target_edit, WM_SETFONT, reinterpret_cast<WPARAM>(body), TRUE);
  SendMessageW(state->output, WM_SETFONT, reinterpret_cast<WPARAM>(body), TRUE);
  SendMessageW(state->progress, WM_SETFONT, reinterpret_cast<WPARAM>(body), TRUE);
  SendMessageW(state->shell_status, WM_SETFONT, reinterpret_cast<WPARAM>(body), TRUE);
  SendMessageW(state->port_edit, WM_SETFONT, reinterpret_cast<WPARAM>(body), TRUE);
  SendMessageW(state->debug_status, WM_SETFONT, reinterpret_cast<WPARAM>(body), TRUE);
  SendMessageW(state->snapshot_status, WM_SETFONT, reinterpret_cast<WPARAM>(body), TRUE);
  SendMessageW(state->backup_dir_edit, WM_SETFONT, reinterpret_cast<WPARAM>(body), TRUE);
  SendMessageW(state->backup_status, WM_SETFONT, reinterpret_cast<WPARAM>(body), TRUE);
  SendMessageW(state->monitor_combo, WM_SETFONT, reinterpret_cast<WPARAM>(body), TRUE);
  SendMessageW(state->monitor_status, WM_SETFONT, reinterpret_cast<WPARAM>(body), TRUE);
  EnableWindow(state->cancel_button, FALSE);
  EnableWindow(state->target_edit, FALSE);
  EnableWindow(state->open_snapshot_button, FALSE);
  EnableWindow(state->copy_summary_button, FALSE);
  EnableWindow(state->suggest_action_button, FALSE);
  EnableWindow(state->cancel_backup_button, FALSE);
  LayoutControls(hwnd, state);
}

void OnUpload(HWND hwnd, ToolsState* state) {
  wchar_t file[MAX_PATH * 4]{};
  OPENFILENAMEW dialog{};
  dialog.lStructSize = sizeof(dialog);
  dialog.hwndOwner = hwnd;
  dialog.lpstrFilter = L"所有文件\0*.*\0";
  dialog.lpstrFile = file;
  dialog.nMaxFile = static_cast<DWORD>(std::size(file));
  dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
  if (GetOpenFileNameW(&dialog) && state->callbacks.upload) {
    state->callbacks.upload(file);
  }
}

void OnDownload(HWND hwnd, ToolsState* state) {
  const std::wstring remote = GetText(state->remote_edit);
  if (remote.empty()) {
    MessageBoxW(hwnd, L"请输入远程文件相对路径", L"取回文件", MB_OK | MB_ICONINFORMATION);
    return;
  }
  wchar_t file[MAX_PATH * 4]{};
  const std::wstring name = FileNameOf(remote);
  wcscpy_s(file, std::size(file), name.c_str());
  OPENFILENAMEW dialog{};
  dialog.lStructSize = sizeof(dialog);
  dialog.hwndOwner = hwnd;
  dialog.lpstrFilter = L"所有文件\0*.*\0";
  dialog.lpstrFile = file;
  dialog.nMaxFile = static_cast<DWORD>(std::size(file));
  dialog.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
  if (GetSaveFileNameW(&dialog) && state->callbacks.download) {
    state->callbacks.download(remote, file);
  }
}

void OnRun(HWND hwnd, ToolsState* state) {
  const int index = static_cast<int>(SendMessageW(state->combo, CB_GETCURSEL, 0, 0));
  const auto& commands = rdp::shell::Commands();
  if (index < 0 || static_cast<std::size_t>(index) >= commands.size()) {
    return;
  }
  const auto& spec = commands[static_cast<std::size_t>(index)];
  const std::wstring target = GetText(state->target_edit);
  if (spec.needs_target && target.empty()) {
    MessageBoxW(hwnd, L"该命令需要目标地址", L"诊断命令", MB_OK | MB_ICONINFORMATION);
    return;
  }
  if (state->callbacks.shell) {
    state->callbacks.shell(spec.id, target);
  }
}

std::wstring TrimText(const std::wstring& text);

// 选择本机目录（备份保存位置）
std::wstring PickFolder(HWND owner, const wchar_t* title) {
  BROWSEINFOW info{};
  info.hwndOwner = owner;
  info.lpszTitle = title;
  info.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
  LPITEMIDLIST idlist = SHBrowseForFolderW(&info);
  if (idlist == nullptr) {
    return {};
  }
  wchar_t path[MAX_PATH]{};
  std::wstring result;
  if (SHGetPathFromIDListW(idlist, path) != FALSE) {
    result = path;
  }
  CoTaskMemFree(idlist);
  return result;
}

void OnChooseBackupDir(HWND hwnd, ToolsState* state) {
  const std::wstring selected = PickFolder(hwnd, L"选择备份保存目录");
  if (selected.empty()) {
    return;
  }
  state->backup_save_dir = selected;
  SetWindowTextW(state->backup_status, (L"备份：保存到 " + selected).c_str());
}

void OnStartBackup(HWND hwnd, ToolsState* state) {
  const std::wstring source = TrimText(GetText(state->backup_dir_edit));
  if (source.empty()) {
    MessageBoxW(hwnd, L"请输入被控端要备份的绝对目录", L"备份上传", MB_OK | MB_ICONINFORMATION);
    return;
  }
  if (state->backup_save_dir.empty()) {
    MessageBoxW(hwnd, L"请先选择保存目录", L"备份上传", MB_OK | MB_ICONINFORMATION);
    return;
  }
  if (state->callbacks.backup) {
    state->callbacks.backup(source, state->backup_save_dir);
  }
}

std::wstring TrimText(const std::wstring& text) {
  std::size_t begin = 0;
  while (begin < text.size() && iswspace(text[begin]) != 0) {
    ++begin;
  }
  std::size_t end = text.size();
  while (end > begin && iswspace(text[end - 1]) != 0) {
    --end;
  }
  return text.substr(begin, end - begin);
}

void OnDebugPrepare(HWND hwnd, ToolsState* state) {
  const std::wstring text = TrimText(GetText(state->port_edit));
  const int port = _wtoi(text.c_str());
  if (port < 1024 || port > 65535) {
    MessageBoxW(hwnd, L"端口需为 1024–65535 的整数", L"远程调试", MB_OK | MB_ICONINFORMATION);
    return;
  }
  if (!state->noauth_confirmed) {
    const wchar_t* prompt =
        L"无认证模式（/noauth）会允许同网段访问调试端口。\n\n"
        L"仅在可信网络使用；停止分享时会自动结束调试器。\n\n是否继续？";
    if (MessageBoxW(hwnd, prompt, L"远程调试安全确认", MB_YESNO | MB_ICONWARNING) != IDYES) {
      return;
    }
    state->noauth_confirmed = true;
  }
  if (state->callbacks.debug_prepare) {
    state->callbacks.debug_prepare(port);
  }
}

struct ActionDialogState {
  ToolsState* tools = nullptr;
  HWND type_combo = nullptr;
  HWND cmd_combo = nullptr;
  HWND target_edit = nullptr;
  HWND tool_label = nullptr;
  HWND tool_edit = nullptr;
  HWND hint = nullptr;
};

ActionDialogState* ActionStateOf(HWND hwnd) {
  return reinterpret_cast<ActionDialogState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
}

void UpdateActionFields(ActionDialogState* dialog) {
  const bool tool =
      SendMessageW(dialog->type_combo, CB_GETCURSEL, 0, 0) == 1;
  EnableWindow(dialog->cmd_combo, tool ? FALSE : TRUE);
  EnableWindow(dialog->target_edit, tool ? FALSE : TRUE);
  EnableWindow(dialog->tool_edit, tool ? TRUE : FALSE);
}

void LayoutActionDialog(HWND hwnd, ActionDialogState* dialog) {
  RECT client{};
  GetClientRect(hwnd, &client);
  ToolsState* tools = dialog->tools;
  const int margin = Scaled(tools, 18);
  const int full = client.right - margin * 2;
  int y = Scaled(tools, 14);

  MoveWindow(dialog->hint, margin, y, full, Scaled(tools, 40), TRUE);
  y += Scaled(tools, 46);
  MoveWindow(dialog->type_combo, margin + Scaled(tools, 52), y, Scaled(tools, 180),
             Scaled(tools, 200), TRUE);
  y += Scaled(tools, 36);
  MoveWindow(dialog->cmd_combo, margin, y, Scaled(tools, 300), Scaled(tools, 200), TRUE);
  MoveWindow(dialog->target_edit, margin + Scaled(tools, 310), y, full - Scaled(tools, 310),
             Scaled(tools, 28), TRUE);
  y += Scaled(tools, 40);
  MoveWindow(dialog->tool_label, margin, y, full, Scaled(tools, 18), TRUE);
  y += Scaled(tools, 20);
  MoveWindow(dialog->tool_edit, margin, y, full, Scaled(tools, 28), TRUE);
  y += Scaled(tools, 44);

  const int button_width = Scaled(tools, 100);
  const int button_height = Scaled(tools, 32);
  MoveWindow(GetDlgItem(hwnd, kActionOkId), margin + full - button_width * 2 - Scaled(tools, 12),
             y, button_width, button_height, TRUE);
  MoveWindow(GetDlgItem(hwnd, kActionCancelId), margin + full - button_width, y, button_width,
             button_height, TRUE);
}

void OnActionOk(HWND hwnd, ActionDialogState* dialog) {
  ToolsState* tools = dialog->tools;
  if (tools == nullptr || !tools->callbacks.execute_action) {
    DestroyWindow(hwnd);
    return;
  }
  const bool tool = SendMessageW(dialog->type_combo, CB_GETCURSEL, 0, 0) == 1;
  if (tool) {
    const std::wstring path = TrimText(GetText(dialog->tool_edit));
    if (path.empty()) {
      MessageBoxW(hwnd, L"请输入已下发工具在被控端的路径", L"执行建议动作",
                  MB_OK | MB_ICONINFORMATION);
      return;
    }
    tools->callbacks.execute_action(1, 0, path);
  } else {
    const int index = static_cast<int>(SendMessageW(dialog->cmd_combo, CB_GETCURSEL, 0, 0));
    const auto& commands = rdp::shell::Commands();
    if (index < 0 || static_cast<std::size_t>(index) >= commands.size()) {
      return;
    }
    const auto& spec = commands[static_cast<std::size_t>(index)];
    const std::wstring target = TrimText(GetText(dialog->target_edit));
    if (spec.needs_target && target.empty()) {
      MessageBoxW(hwnd, L"该命令需要目标地址", L"执行建议动作", MB_OK | MB_ICONINFORMATION);
      return;
    }
    tools->callbacks.execute_action(0, spec.id, target);
  }
  DestroyWindow(hwnd);
}

LRESULT CALLBACK ActionProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
  ActionDialogState* dialog = ActionStateOf(hwnd);
  switch (message) {
    case WM_CREATE: {
      auto* created = new ActionDialogState();
      created->tools = reinterpret_cast<ToolsState*>(
          reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams);
      SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(created));
      HINSTANCE instance = GetModuleHandleW(nullptr);
      ToolsState* tools = created->tools;
      created->hint = CreateWindowExW(
          0, L"STATIC",
          L"该动作可能来自外部 AI 建议，仅允许白名单命令或已下发工具；请确认后执行。",
          WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, hwnd, nullptr, instance, nullptr);
      CreateWindowExW(0, L"STATIC", L"类型", WS_CHILD | WS_VISIBLE, Scaled(tools, 18),
                      Scaled(tools, 62), Scaled(tools, 46), Scaled(tools, 20), hwnd, nullptr,
                      instance, nullptr);
      created->type_combo = CreateWindowExW(
          WS_EX_CLIENTEDGE, L"COMBOBOX", L"",
          WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL, 0, 0, 0, 0, hwnd,
          reinterpret_cast<HMENU>(static_cast<INT_PTR>(kActionTypeId)), instance, nullptr);
      SendMessageW(created->type_combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"白名单命令"));
      SendMessageW(created->type_combo, CB_ADDSTRING, 0,
                   reinterpret_cast<LPARAM>(L"已下发工具"));
      SendMessageW(created->type_combo, CB_SETCURSEL, 0, 0);

      created->cmd_combo = CreateWindowExW(
          WS_EX_CLIENTEDGE, L"COMBOBOX", L"",
          WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL, 0, 0, 0, 0, hwnd,
          reinterpret_cast<HMENU>(static_cast<INT_PTR>(kActionCmdId)), instance, nullptr);
      for (const auto& spec : rdp::shell::Commands()) {
        SendMessageW(created->cmd_combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(spec.name));
      }
      SendMessageW(created->cmd_combo, CB_SETCURSEL, 0, 0);
      created->target_edit = CreateWindowExW(
          WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 0, 0, 0, 0,
          hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kActionTargetId)), instance, nullptr);
      created->tool_label = CreateWindowExW(
          0, L"STATIC", L"工具路径（被控端 rdp_tools 相对路径）", WS_CHILD | WS_VISIBLE, 0, 0, 0,
          0, hwnd, nullptr, instance, nullptr);
      created->tool_edit = CreateWindowExW(
          WS_EX_CLIENTEDGE, L"EDIT", tools != nullptr ? tools->last_tool_path.c_str() : L"",
          WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 0, 0, 0, 0, hwnd,
          reinterpret_cast<HMENU>(static_cast<INT_PTR>(kActionToolId)), instance, nullptr);
      CreateWindowExW(0, L"BUTTON", L"执行", WS_CHILD | WS_VISIBLE | WS_TABSTOP, 0, 0, 0, 0,
                      hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kActionOkId)), instance,
                      nullptr);
      CreateWindowExW(0, L"BUTTON", L"取消", WS_CHILD | WS_VISIBLE | WS_TABSTOP, 0, 0, 0, 0,
                      hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kActionCancelId)),
                      instance, nullptr);

      if (tools != nullptr) {
        for (HWND control : {created->hint, created->type_combo, created->cmd_combo,
                             created->target_edit, created->tool_label, created->tool_edit}) {
          SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(tools->body_font), TRUE);
        }
        SendMessageW(GetDlgItem(hwnd, kActionOkId), WM_SETFONT,
                     reinterpret_cast<WPARAM>(tools->button_font), TRUE);
        SendMessageW(GetDlgItem(hwnd, kActionCancelId), WM_SETFONT,
                     reinterpret_cast<WPARAM>(tools->button_font), TRUE);
        tools->action_dialog = hwnd;
      }
      UpdateActionFields(created);
      LayoutActionDialog(hwnd, created);
      return 0;
    }
    case WM_SIZE:
      if (dialog != nullptr) {
        LayoutActionDialog(hwnd, dialog);
      }
      return 0;
    case WM_COMMAND: {
      const int id = LOWORD(wparam);
      const int code = HIWORD(wparam);
      if (id == kActionTypeId && code == CBN_SELCHANGE && dialog != nullptr) {
        UpdateActionFields(dialog);
        return 0;
      }
      if (code == BN_CLICKED && dialog != nullptr) {
        if (id == kActionOkId) {
          OnActionOk(hwnd, dialog);
          return 0;
        }
        if (id == kActionCancelId) {
          DestroyWindow(hwnd);
          return 0;
        }
      }
      return 0;
    }
    case WM_CLOSE:
      DestroyWindow(hwnd);
      return 0;
    case WM_DESTROY:
      if (dialog != nullptr) {
        if (dialog->tools != nullptr && dialog->tools->action_dialog == hwnd) {
          dialog->tools->action_dialog = nullptr;
        }
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        delete dialog;
      }
      return 0;
    default:
      break;
  }
  return DefWindowProcW(hwnd, message, wparam, lparam);
}

void OnSuggestAction(HWND hwnd, ToolsState* state) {
  if (IsWindow(state->action_dialog)) {
    SetForegroundWindow(state->action_dialog);
    return;
  }
  static bool registered = false;
  HINSTANCE instance = GetModuleHandleW(nullptr);
  if (!registered) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = ActionProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kActionClassName;
    RegisterClassExW(&wc);
    registered = true;
  }

  RECT owner{};
  GetWindowRect(hwnd, &owner);
  const int width = Scaled(state, 640);
  const int height = Scaled(state, 320);
  const int x = owner.left + ((owner.right - owner.left) - width) / 2;
  const int y = owner.top + ((owner.bottom - owner.top) - height) / 2;
  HWND dialog = CreateWindowExW(WS_EX_DLGMODALFRAME, kActionClassName, L"执行建议动作",
                                WS_POPUP | WS_CAPTION | WS_SYSMENU, x, y, width, height, hwnd,
                                nullptr, instance, state);
  if (dialog == nullptr) {
    return;
  }
  ShowWindow(dialog, SW_SHOW);
  UpdateWindow(dialog);
}

void OnCommand(HWND hwnd, ToolsState* state, WPARAM wparam, LPARAM lparam) {
  (void)lparam;
  const int id = LOWORD(wparam);
  const int code = HIWORD(wparam);
  if (id == kComboId && code == CBN_SELCHANGE) {
    const int index = static_cast<int>(SendMessageW(state->combo, CB_GETCURSEL, 0, 0));
    const auto& commands = rdp::shell::Commands();
    const bool needs_target =
        index >= 0 && static_cast<std::size_t>(index) < commands.size() &&
        commands[static_cast<std::size_t>(index)].needs_target;
    EnableWindow(state->target_edit, needs_target ? TRUE : FALSE);
    return;
  }
  if (id == kMonitorComboId && code == CBN_SELCHANGE) {
    const int index = static_cast<int>(SendMessageW(state->monitor_combo, CB_GETCURSEL, 0, 0));
    if (index >= 0 && state->callbacks.monitor_select) {
      state->callbacks.monitor_select(index);
    }
    return;
  }
  if (code != BN_CLICKED) {
    return;
  }
  if (id == kUploadButtonId) {
    OnUpload(hwnd, state);
  } else if (id == kDownloadButtonId) {
    OnDownload(hwnd, state);
  } else if (id == kRunButtonId) {
    OnRun(hwnd, state);
  } else if (id == kCancelButtonId) {
    if (state->callbacks.cancel) {
      state->callbacks.cancel();
    }
  } else if (id == kDebugPrepareButtonId) {
    OnDebugPrepare(hwnd, state);
  } else if (id == kDebugStopButtonId) {
    if (state->callbacks.debug_stop) {
      state->callbacks.debug_stop();
    }
  } else if (id == kSnapshotButtonId) {
    if (state->callbacks.snapshot) {
      state->callbacks.snapshot();
    }
  } else if (id == kOpenSnapshotButtonId) {
    if (state->callbacks.open_snapshot) {
      state->callbacks.open_snapshot();
    }
  } else if (id == kCopySummaryButtonId) {
    if (state->callbacks.copy_summary) {
      state->callbacks.copy_summary();
    }
  } else if (id == kSuggestActionButtonId) {
    OnSuggestAction(hwnd, state);
  } else if (id == kChooseBackupButtonId) {
    OnChooseBackupDir(hwnd, state);
  } else if (id == kStartBackupButtonId) {
    OnStartBackup(hwnd, state);
  } else if (id == kCancelBackupButtonId) {
    if (state->callbacks.backup_cancel) {
      state->callbacks.backup_cancel();
    }
  } else if (id == kRefreshMonitorButtonId) {
    if (state->callbacks.monitor_refresh) {
      state->callbacks.monitor_refresh();
    }
  }
}

LRESULT CALLBACK ToolsProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
  ToolsState* state = StateOf(hwnd);
  switch (message) {
    case WM_CREATE: {
      auto* created = new ToolsState();
      created->callbacks = *reinterpret_cast<ToolsCallbacks*>(
          reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams);
      SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(created));
      OnCreate(hwnd, created);
      return 0;
    }
    case WM_SIZE:
      if (state != nullptr) {
        LayoutControls(hwnd, state);
      }
      return 0;
    case WM_COMMAND:
      if (state != nullptr) {
        OnCommand(hwnd, state, wparam, lparam);
      }
      return 0;
    case WM_DRAWITEM: {
      auto* item = reinterpret_cast<DRAWITEMSTRUCT*>(lparam);
      if (state == nullptr || item == nullptr) {
        return 0;
      }
      if (item->CtlID != kUploadButtonId && item->CtlID != kDownloadButtonId &&
          item->CtlID != kCancelButtonId && item->CtlID != kRunButtonId &&
          item->CtlID != kDebugPrepareButtonId && item->CtlID != kDebugStopButtonId &&
          item->CtlID != kSnapshotButtonId && item->CtlID != kOpenSnapshotButtonId &&
          item->CtlID != kCopySummaryButtonId && item->CtlID != kSuggestActionButtonId &&
          item->CtlID != kChooseBackupButtonId && item->CtlID != kStartBackupButtonId &&
          item->CtlID != kCancelBackupButtonId && item->CtlID != kRefreshMonitorButtonId) {
        return 0;
      }
      rdp::ui::FillControlBackground(hwnd, item->hwndItem, item->hDC, item->rcItem);
      wchar_t text[64]{};
      GetWindowTextW(item->hwndItem, text, 64);
      rdp::ui::DrawGlossButton(item->hDC, item->rcItem, text, state->button_font,
                               item->CtlID == kUploadButtonId,
                               (item->itemState & ODS_SELECTED) != 0,
                               (item->itemState & ODS_DISABLED) == 0,
                               (item->itemState & ODS_FOCUS) != 0);
      return 0;
    }
    case WM_CLOSE:
      DestroyWindow(hwnd);
      return 0;
    case WM_DESTROY:
      if (state != nullptr) {
        if (IsWindow(state->action_dialog)) {
          DestroyWindow(state->action_dialog);
          state->action_dialog = nullptr;
        }
        if (state->body_font != nullptr) {
          DeleteObject(state->body_font);
        }
        if (state->button_font != nullptr) {
          DeleteObject(state->button_font);
        }
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        delete state;
      }
      return 0;
    default:
      break;
  }
  return DefWindowProcW(hwnd, message, wparam, lparam);
}

}  // namespace

HWND CreateToolsWindow(HWND owner, ToolsCallbacks callbacks) {
  static bool registered = false;
  HINSTANCE instance = GetModuleHandleW(nullptr);
  if (!registered) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = ToolsProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kClassName;
    const ATOM atom = RegisterClassExW(&wc);
    ToolsLog("register tools class atom=%u err=%lu", static_cast<unsigned>(atom),
             static_cast<unsigned long>(GetLastError()));
    registered = true;
  }

  RECT owner_rect{};
  GetWindowRect(owner, &owner_rect);
  // 窗口尺寸随系统 DPI 缩放，否则高 DPI 下右侧控件会被裁掉
  const UINT dpi = rdp::ui::GetSystemDpi(owner);
  const int width = rdp::ui::ScaleForDpi(620, dpi);
  const int height = rdp::ui::ScaleForDpi(900, dpi);
  const int x = owner_rect.left + ((owner_rect.right - owner_rect.left) - width) / 2;
  const int y = owner_rect.top + ((owner_rect.bottom - owner_rect.top) - height) / 2;

  auto* params = new ToolsCallbacks(std::move(callbacks));
  HWND hwnd = CreateWindowExW(0, kClassName, kTitle,
                              WS_OVERLAPPEDWINDOW & ~WS_MAXIMIZEBOX, x, y, width, height, owner,
                              nullptr, instance, params);
  const DWORD create_error = GetLastError();
  ToolsLog("create tools hwnd=%p err=%lu registered=%d", hwnd,
           static_cast<unsigned long>(create_error), registered ? 1 : 0);
  delete params;
  if (hwnd == nullptr) {
    return nullptr;
  }
  ShowWindow(hwnd, SW_SHOW);
  UpdateWindow(hwnd);
  return hwnd;
}

void UpdateTransferProgress(HWND hwnd, const std::wstring& text, int percent) {
  ToolsState* state = StateOf(hwnd);
  if (state == nullptr) {
    return;
  }
  (void)percent;
  SetWindowTextW(state->progress, text.c_str());
  EnableWindow(state->upload_button, FALSE);
  EnableWindow(state->download_button, FALSE);
  EnableWindow(state->cancel_button, TRUE);
}

void UpdateTransferResult(HWND hwnd, bool ok, const std::wstring& text) {
  ToolsState* state = StateOf(hwnd);
  if (state == nullptr) {
    return;
  }
  (void)ok;
  SetWindowTextW(state->progress, text.c_str());
  EnableWindow(state->upload_button, TRUE);
  EnableWindow(state->download_button, TRUE);
  EnableWindow(state->cancel_button, FALSE);
}

void UpdateShellPending(HWND hwnd, const std::wstring& text) {
  ToolsState* state = StateOf(hwnd);
  if (state == nullptr) {
    return;
  }
  SetWindowTextW(state->output, text.c_str());
  SetWindowTextW(state->shell_status, L"正在执行…");
}

void UpdateShellResult(HWND hwnd, bool ok, const std::wstring& text,
                       const std::wstring& status) {
  ToolsState* state = StateOf(hwnd);
  if (state == nullptr) {
    return;
  }
  SetWindowTextW(state->output, text.c_str());
  SendMessageW(state->output, EM_SETSEL, static_cast<WPARAM>(-1), static_cast<LPARAM>(-1));
  SendMessageW(state->output, EM_SCROLLCARET, 0, 0);
  SetWindowTextW(state->shell_status,
                 status.empty() ? (ok ? L"命令完成" : L"命令失败") : status.c_str());
}

void UpdateDebugStatus(HWND hwnd, const std::wstring& text, bool warning) {
  ToolsState* state = StateOf(hwnd);
  if (state == nullptr) {
    return;
  }
  SetWindowTextW(state->debug_status, (warning ? L"注意：" + text : text).c_str());
}

void UpdateSnapshotStatus(HWND hwnd, const std::wstring& text, bool warning) {
  ToolsState* state = StateOf(hwnd);
  if (state == nullptr) {
    return;
  }
  SetWindowTextW(state->snapshot_status, (warning ? L"注意：" + text : text).c_str());
}

void SetSnapshotActionsEnabled(HWND hwnd, bool enabled) {
  ToolsState* state = StateOf(hwnd);
  if (state == nullptr) {
    return;
  }
  EnableWindow(state->open_snapshot_button, enabled ? TRUE : FALSE);
  EnableWindow(state->copy_summary_button, enabled ? TRUE : FALSE);
  EnableWindow(state->suggest_action_button, enabled ? TRUE : FALSE);
}

void UpdateLastToolPath(HWND hwnd, const std::wstring& path) {
  ToolsState* state = StateOf(hwnd);
  if (state == nullptr) {
    return;
  }
  state->last_tool_path = path;
}

void UpdateBackupStatus(HWND hwnd, const std::wstring& text, bool warning) {
  ToolsState* state = StateOf(hwnd);
  if (state == nullptr) {
    return;
  }
  SetWindowTextW(state->backup_status, (warning ? L"注意：" + text : text).c_str());
}

void SetBackupBusy(HWND hwnd, bool busy) {
  ToolsState* state = StateOf(hwnd);
  if (state == nullptr) {
    return;
  }
  EnableWindow(state->start_backup_button, busy ? FALSE : TRUE);
  EnableWindow(state->choose_backup_button, busy ? FALSE : TRUE);
  EnableWindow(state->backup_dir_edit, busy ? FALSE : TRUE);
  EnableWindow(state->cancel_backup_button, busy ? TRUE : FALSE);
}

void SetMonitorList(HWND hwnd, const std::vector<std::wstring>& items, int selected) {
  ToolsState* state = StateOf(hwnd);
  if (state == nullptr) {
    return;
  }
  SendMessageW(state->monitor_combo, CB_RESETCONTENT, 0, 0);
  static const std::wstring kEmpty = L"（无显示器）";
  if (items.empty()) {
    SendMessageW(state->monitor_combo, CB_ADDSTRING, 0,
                 reinterpret_cast<LPARAM>(kEmpty.c_str()));
  } else {
    for (const std::wstring& item : items) {
      SendMessageW(state->monitor_combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(item.c_str()));
    }
  }
  const int count = items.empty() ? 1 : static_cast<int>(items.size());
  int index = selected >= 0 && selected < count ? selected : 0;
  SendMessageW(state->monitor_combo, CB_SETCURSEL, static_cast<WPARAM>(index), 0);
  EnableWindow(state->monitor_combo, count > 1 ? TRUE : FALSE);
}

void UpdateMonitorStatus(HWND hwnd, const std::wstring& text, bool warning) {
  ToolsState* state = StateOf(hwnd);
  if (state == nullptr) {
    return;
  }
  SetWindowTextW(state->monitor_status, (warning ? L"注意：" + text : text).c_str());
}

}  // namespace rdp::client
