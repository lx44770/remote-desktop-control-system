#include "elevation.h"

#include <shellapi.h>

#include <string>
#include <thread>

namespace rdp::server {
namespace {

std::wstring ModulePath() {
  wchar_t buffer[MAX_PATH]{};
  const DWORD length = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
  if (length == 0 || length >= MAX_PATH) {
    return {};
  }
  return std::wstring(buffer, length);
}

std::wstring ParentDirectory(const std::wstring& path) {
  const std::size_t slash = path.find_last_of(L"\\/");
  return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash);
}

void ElevateThreadMain(HWND notify, UINT generation) {
  // 验收测试钩子：仅在显式开启诊断日志时生效，模拟 UAC 取消/成功
  wchar_t diag[8]{};
  wchar_t test_mode[32]{};
  if (GetEnvironmentVariableW(L"RDP_DIAG_LOG", diag, 8) > 0 &&
      GetEnvironmentVariableW(L"RDP_ELEVATE_TEST", test_mode, 32) > 0) {
    if (wcscmp(test_mode, L"cancel") == 0) {
      PostMessageW(notify, kElevateFailedMessage, static_cast<WPARAM>(generation),
                   static_cast<LPARAM>(ERROR_CANCELLED));
      return;
    }
    if (wcscmp(test_mode, L"success") == 0) {
      PostMessageW(notify, kElevateLaunchedMessage, static_cast<WPARAM>(generation), 0);
      return;
    }
  }

  const std::wstring exe = ModulePath();
  if (exe.empty()) {
    PostMessageW(notify, kElevateFailedMessage, static_cast<WPARAM>(generation),
                 static_cast<LPARAM>(ERROR_FILE_NOT_FOUND));
    return;
  }

  SHELLEXECUTEINFOW info{};
  info.cbSize = sizeof(info);
  info.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
  info.lpVerb = L"runas";
  info.lpFile = exe.c_str();
  info.lpParameters = L"--reconnect";
  info.lpDirectory = ParentDirectory(exe).c_str();
  info.nShow = SW_SHOWNORMAL;

  if (!ShellExecuteExW(&info)) {
    PostMessageW(notify, kElevateFailedMessage, static_cast<WPARAM>(generation),
                 static_cast<LPARAM>(GetLastError()));
    return;
  }
  if (info.hProcess != nullptr) {
    CloseHandle(info.hProcess);
  }
  PostMessageW(notify, kElevateLaunchedMessage, static_cast<WPARAM>(generation), 0);
}

}  // namespace

bool IsProcessElevated() {
  HANDLE token = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
    return false;
  }
  TOKEN_ELEVATION elevation{};
  DWORD size = sizeof(elevation);
  const bool elevated = GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation),
                                             &size) != FALSE &&
                        elevation.TokenIsElevated != 0;
  CloseHandle(token);
  return elevated;
}

void StartElevationThread(HWND notify, UINT generation) {
  std::thread([notify, generation] { ElevateThreadMain(notify, generation); }).detach();
}

}  // namespace rdp::server
