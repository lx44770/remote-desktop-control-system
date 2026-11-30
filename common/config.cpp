#include "config.h"

#include <windows.h>

#include <cwchar>

namespace rdp::config {
namespace {

constexpr std::size_t kMinPumpBuffer = 4096;
constexpr std::size_t kMaxPumpBuffer = 1024 * 1024;

}  // namespace

std::size_t PumpBufferSize() {
  wchar_t text[32]{};
  const DWORD length = GetEnvironmentVariableW(L"RDP_PUMP_BUFFER", text, 32);
  if (length == 0 || length >= 32) {
    return kPumpBufferSize;
  }

  wchar_t* end = nullptr;
  const unsigned long long value = std::wcstoull(text, &end, 10);
  if (end == text || *end != L'\0') {
    return kPumpBufferSize;
  }
  if (value < kMinPumpBuffer) {
    return kMinPumpBuffer;
  }
  if (value > kMaxPumpBuffer) {
    return kMaxPumpBuffer;
  }
  return static_cast<std::size_t>(value);
}

}  // namespace rdp::config
