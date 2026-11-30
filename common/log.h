#pragma once

#include <string>

namespace rdp::log {

enum class Level {
  kInfo,
  kWarn,
  kError,
};

void Write(Level level, const std::wstring& message);
void Info(const std::wstring& message);
void Warn(const std::wstring& message);
void Error(const std::wstring& message);

}  // namespace rdp::log
