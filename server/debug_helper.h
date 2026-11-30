#pragma once

#include <cstdint>
#include <string>

namespace rdp::server {

struct MsvsMonLocation {
  std::wstring exe;
  std::wstring version;
  bool x64 = true;
};

// 定位 msvsmon.exe：%TEMP%\rdp_tools\msvsmon → VS2022/2019 安装目录（按位数优先）。
// 单测可通过环境变量 RDP_TEST_MSVSMON_DIR / RDP_TEST_VS_ROOT 注入假路径。
bool LocateMsvsMon(bool prefer_x64, MsvsMonLocation* location, std::wstring* error);

// 本机首个非回环 IPv4 地址（点分十进制）；失败返回空
std::wstring LocalIPv4Address();

struct DebugLaunchResult {
  bool ok = false;
  std::string code;
  std::wstring message;
  std::wstring host;
  std::uint16_t port = 0;
  std::wstring version;
  std::wstring path;
  std::uint32_t pid = 0;
  bool elevated = false;
  std::wstring warning;
  std::uint64_t elapsed_ms = 0;
};

// 以固定参数 /noauth /anyuser /silent /port 启动；等待 500 ms 做存活检查
DebugLaunchResult StartMsvsMon(std::uint16_t port);

// 结束指定 pid 的 msvsmon；进程已不存在也返回 true
bool StopMsvsMon(std::uint32_t pid);

bool IsProcessAlive(std::uint32_t pid);

}  // namespace rdp::server
