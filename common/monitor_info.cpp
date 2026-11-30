#include "common/monitor_info.h"

#include <windows.h>

#include <cerrno>
#include <climits>
#include <cstdlib>
#include <string>
#include <vector>

namespace rdp::monitor {
namespace {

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
  WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), result.data(), size,
                      nullptr, nullptr);
  return result;
}

std::vector<std::string> Split(const std::string& text, char separator) {
  std::vector<std::string> parts;
  std::size_t start = 0;
  for (;;) {
    const std::size_t end = text.find(separator, start);
    parts.push_back(text.substr(start, end == std::string::npos ? std::string::npos : end - start));
    if (end == std::string::npos) {
      return parts;
    }
    start = end + 1;
  }
}

bool ParseInt(const std::string& text, int* value) {
  if (text.empty() || value == nullptr) {
    return false;
  }
  errno = 0;
  char* end = nullptr;
  const long parsed = std::strtol(text.c_str(), &end, 10);
  if (errno != 0 || end == text.c_str() || *end != '\0' || parsed < INT_MIN ||
      parsed > INT_MAX) {
    return false;
  }
  *value = static_cast<int>(parsed);
  return true;
}

BOOL CALLBACK EnumMonitorProc(HMONITOR monitor, HDC, LPRECT, LPARAM context) {
  auto* monitors = reinterpret_cast<std::vector<MonitorEntry>*>(context);
  MONITORINFOEXW info{};
  info.cbSize = sizeof(info);
  if (GetMonitorInfoW(monitor, &info) == FALSE) {
    return TRUE;
  }
  MonitorEntry entry;
  entry.index = static_cast<int>(monitors->size());
  entry.rect.x = info.rcMonitor.left;
  entry.rect.y = info.rcMonitor.top;
  entry.rect.w = info.rcMonitor.right - info.rcMonitor.left;
  entry.rect.h = info.rcMonitor.bottom - info.rcMonitor.top;
  entry.primary = (info.dwFlags & MONITORINFOF_PRIMARY) != 0;
  std::wstring device = info.szDevice;
  if (device.compare(0, 4, L"\\\\.\\") == 0) {
    device.erase(0, 4);
  }
  entry.device = Utf8FromWide(device);
  monitors->push_back(std::move(entry));
  return TRUE;
}

std::string SafeDevice(const std::string& device) {
  std::string safe = device.substr(0, kDeviceMaxBytes);
  for (char& c : safe) {
    if (c == ',' || c == ';') {
      c = '_';
    }
  }
  return safe;
}

}  // namespace

MonitorLayout QueryMonitors() {
  MonitorLayout layout;
  layout.virtual_rect.x = GetSystemMetrics(SM_XVIRTUALSCREEN);
  layout.virtual_rect.y = GetSystemMetrics(SM_YVIRTUALSCREEN);
  layout.virtual_rect.w = GetSystemMetrics(SM_CXVIRTUALSCREEN);
  layout.virtual_rect.h = GetSystemMetrics(SM_CYVIRTUALSCREEN);
  EnumDisplayMonitors(nullptr, nullptr, EnumMonitorProc,
                      reinterpret_cast<LPARAM>(&layout.monitors));
  if (layout.monitors.size() > kMaxMonitors) {
    layout.monitors.resize(kMaxMonitors);
  }
  return layout;
}

std::string EncodeRect(const MonitorRect& rect) {
  return std::to_string(rect.x) + "," + std::to_string(rect.y) + "," +
         std::to_string(rect.w) + "," + std::to_string(rect.h);
}

bool DecodeRect(const std::string& text, MonitorRect* rect) {
  if (rect == nullptr) {
    return false;
  }
  const std::vector<std::string> parts = Split(text, ',');
  if (parts.size() != 4) {
    return false;
  }
  MonitorRect parsed;
  if (!ParseInt(parts[0], &parsed.x) || !ParseInt(parts[1], &parsed.y) ||
      !ParseInt(parts[2], &parsed.w) || !ParseInt(parts[3], &parsed.h)) {
    return false;
  }
  if (parsed.w < 0 || parsed.h < 0) {
    return false;
  }
  *rect = parsed;
  return true;
}

std::string EncodeMonitors(const std::vector<MonitorEntry>& monitors) {
  std::string text;
  for (std::size_t i = 0; i < monitors.size() && i < kMaxMonitors; ++i) {
    const MonitorEntry& entry = monitors[i];
    if (i != 0) {
      text += ';';
    }
    text += std::to_string(entry.index);
    text += ',';
    text += EncodeRect(entry.rect);
    text += ',';
    text += entry.primary ? '1' : '0';
    text += ',';
    text += SafeDevice(entry.device);
  }
  return text;
}

bool DecodeMonitors(const std::string& text, std::vector<MonitorEntry>* monitors) {
  if (monitors == nullptr) {
    return false;
  }
  std::vector<MonitorEntry> parsed;
  if (!text.empty()) {
    const std::vector<std::string> items = Split(text, ';');
    if (items.size() > kMaxMonitors) {
      return false;
    }
    for (const std::string& item : items) {
      const std::vector<std::string> fields = Split(item, ',');
      if (fields.size() != 7) {
        return false;
      }
      MonitorEntry entry;
      int primary = 0;
      if (!ParseInt(fields[0], &entry.index) || entry.index < 0 ||
          entry.index >= static_cast<int>(kMaxMonitors)) {
        return false;
      }
      for (const MonitorEntry& existing : parsed) {
        if (existing.index == entry.index) {
          return false;
        }
      }
      MonitorRect rect;
      if (!ParseInt(fields[1], &rect.x) || !ParseInt(fields[2], &rect.y) ||
          !ParseInt(fields[3], &rect.w) || !ParseInt(fields[4], &rect.h) || rect.w <= 0 ||
          rect.h <= 0) {
        return false;
      }
      entry.rect = rect;
      if (!ParseInt(fields[5], &primary) || (primary != 0 && primary != 1)) {
        return false;
      }
      entry.primary = primary == 1;
      if (fields[6].size() > kDeviceMaxBytes) {
        return false;
      }
      entry.device = fields[6];
      parsed.push_back(std::move(entry));
    }
  }
  *monitors = std::move(parsed);
  return true;
}

}  // namespace rdp::monitor
