#pragma once

#include <string>

namespace rdp::autostart {

constexpr wchar_t kRunValueName[] = L"RemoteDesktopServer";

std::wstring BuildRunCommand(const std::wstring& exe_path);
bool IsEnabled();
bool SetEnabled(bool enabled, const std::wstring& exe_path, std::wstring* error);

}  // namespace rdp::autostart
