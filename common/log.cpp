#include "log.h"

#include <windows.h>

namespace rdp::log {
namespace {

const wchar_t* LevelName(Level level) {
  switch (level) {
    case Level::kWarn:
      return L"WARN";
    case Level::kError:
      return L"ERROR";
    default:
      return L"INFO";
  }
}

}  // namespace

void Write(Level level, const std::wstring& message) {
  const std::wstring line = L"[" + std::wstring(LevelName(level)) + L"] " + message + L"\n";
  OutputDebugStringW(line.c_str());
}

void Info(const std::wstring& message) {
  Write(Level::kInfo, message);
}

void Warn(const std::wstring& message) {
  Write(Level::kWarn, message);
}

void Error(const std::wstring& message) {
  Write(Level::kError, message);
}

}  // namespace rdp::log
