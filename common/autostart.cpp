#include "common/autostart.h"

#include <windows.h>

#include <string>

namespace rdp::autostart {
namespace {

constexpr wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";

std::wstring FormatWinError(const wchar_t* prefix, DWORD code) {
  wchar_t buffer[160]{};
  swprintf_s(buffer, L"%s (0x%08lX)", prefix, static_cast<unsigned long>(code));
  return buffer;
}

}  // namespace

std::wstring BuildRunCommand(const std::wstring& exe_path) {
  if (exe_path.empty()) {
    return {};
  }
  std::wstring command = L"\"" + exe_path + L"\" --autostart";
  return command;
}

bool IsEnabled() {
  HKEY key = nullptr;
  if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_READ, &key) != ERROR_SUCCESS) {
    return false;
  }
  wchar_t buffer[1024]{};
  DWORD type = 0;
  DWORD size = sizeof(buffer);
  const LONG result =
      RegQueryValueExW(key, kRunValueName, nullptr, &type, reinterpret_cast<BYTE*>(buffer), &size);
  RegCloseKey(key);
  return result == ERROR_SUCCESS && type == REG_SZ;
}

bool SetEnabled(bool enabled, const std::wstring& exe_path, std::wstring* error) {
  HKEY key = nullptr;
  const LONG open =
      RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key,
                      nullptr);
  if (open != ERROR_SUCCESS) {
    if (error != nullptr) {
      *error = FormatWinError(L"无法写入自启注册表", static_cast<DWORD>(open));
    }
    return false;
  }

  LONG result = ERROR_SUCCESS;
  if (enabled) {
    const std::wstring command = BuildRunCommand(exe_path);
    if (command.empty()) {
      result = ERROR_INVALID_PARAMETER;
    } else {
      result = RegSetValueExW(key, kRunValueName, 0, REG_SZ,
                              reinterpret_cast<const BYTE*>(command.c_str()),
                              static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)));
    }
  } else {
    result = RegDeleteValueW(key, kRunValueName);
    if (result == ERROR_FILE_NOT_FOUND) {
      result = ERROR_SUCCESS;
    }
  }
  RegCloseKey(key);

  if (result != ERROR_SUCCESS) {
    if (error != nullptr) {
      *error = FormatWinError(enabled ? L"写入自启项失败" : L"删除自启项失败",
                              static_cast<DWORD>(result));
    }
    return false;
  }
  return true;
}

}  // namespace rdp::autostart
