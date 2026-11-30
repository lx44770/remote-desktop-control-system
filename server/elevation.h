#pragma once

#include <windows.h>

namespace rdp::server {

constexpr UINT kElevateLaunchedMessage = WM_APP + 21;
constexpr UINT kElevateFailedMessage = WM_APP + 22;

bool IsProcessElevated();

// 在独立线程执行 runas；结果通过 PostMessage(kElevateLaunchedMessage/FailedMessage) 回 UI。
// FailedMessage 的 lparam 为 Win32 错误码。
void StartElevationThread(HWND notify, UINT generation);

}  // namespace rdp::server
