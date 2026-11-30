#include "common/shell_commands.h"

#include <windows.h>

namespace rdp::shell {
namespace {

const std::vector<CommandSpec> kCommands = {
    {1, L"ipconfig /all", L"ipconfig.exe", L"/all", false},
    {2, L"tasklist", L"tasklist.exe", L"", false},
    {3, L"systeminfo", L"systeminfo.exe", L"", false},
    {4, L"whoami /groups", L"whoami.exe", L"/groups", false},
    {5, L"netstat -ano", L"netstat.exe", L"-ano", false},
    {6, L"ping（4 次）", L"ping.exe", L"-n 4", true},
};

bool IsTargetChar(wchar_t c) {
  if (c >= L'a' && c <= L'z') {
    return true;
  }
  if (c >= L'A' && c <= L'Z') {
    return true;
  }
  if (c >= L'0' && c <= L'9') {
    return true;
  }
  return c == L'.' || c == L'-';
}

}  // namespace

const std::vector<CommandSpec>& Commands() { return kCommands; }

const CommandSpec* Find(int id) {
  for (const auto& spec : kCommands) {
    if (spec.id == id) {
      return &spec;
    }
  }
  return nullptr;
}

bool IsValidTarget(const std::wstring& target) {
  if (target.empty() || target.size() > 253) {
    return false;
  }
  if (target.front() == L'.' || target.front() == L'-' || target.back() == L'.' ||
      target.back() == L'-') {
    return false;
  }
  if (target.find(L"..") != std::wstring::npos) {
    return false;
  }
  for (const wchar_t c : target) {
    if (!IsTargetChar(c)) {
      return false;
    }
  }
  // 纯数字/点组合按 IPv4 校验，避免明显非法地址
  bool dots = target.find(L'.') != std::wstring::npos;
  bool digits = true;
  for (const wchar_t c : target) {
    if (!(c >= L'0' && c <= L'9') && c != L'.') {
      digits = false;
      break;
    }
  }
  if (dots && digits) {
    int part = 0;
    int parts = 0;
    bool has_digit = false;
    for (const wchar_t c : target) {
      if (c == L'.') {
        if (!has_digit || part > 255) {
          return false;
        }
        ++parts;
        part = 0;
        has_digit = false;
      } else {
        part = part * 10 + static_cast<int>(c - L'0');
        has_digit = true;
        if (part > 2550) {
          return false;
        }
      }
    }
    if (!has_digit || part > 255 || parts != 3) {
      return false;
    }
  }
  return true;
}

std::wstring BuildCommandLine(const CommandSpec& spec, const std::wstring& target,
                              std::wstring* error) {
  wchar_t system_dir[MAX_PATH]{};
  const UINT length = GetSystemDirectoryW(system_dir, MAX_PATH);
  if (length == 0 || length >= MAX_PATH) {
    if (error != nullptr) {
      *error = L"读取系统目录失败";
    }
    return {};
  }
  if (spec.needs_target && !IsValidTarget(target)) {
    if (error != nullptr) {
      *error = L"目标地址非法";
    }
    return {};
  }

  std::wstring line = L"\"";
  line += system_dir;
  line += L"\\";
  line += spec.exe;
  line += L"\"";
  if (spec.args != nullptr && spec.args[0] != L'\0') {
    line += L" ";
    line += spec.args;
  }
  if (spec.needs_target) {
    line += L" ";
    line += target;
  }
  return line;
}

}  // namespace rdp::shell
