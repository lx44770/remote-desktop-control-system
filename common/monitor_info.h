#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace rdp::monitor {

// R5 指令名
constexpr const char* kCmdMonitorList = "monitor_list";

constexpr std::size_t kDeviceMaxBytes = 64;
constexpr std::size_t kMaxMonitors = 16;

struct MonitorRect {
  int x = 0;
  int y = 0;
  int w = 0;
  int h = 0;
};

struct MonitorEntry {
  int index = 0;
  MonitorRect rect;
  bool primary = false;
  std::string device;  // 已去掉 \\.\ 前缀
};

struct MonitorLayout {
  MonitorRect virtual_rect;
  std::vector<MonitorEntry> monitors;
};

// 枚举当前显示器（EnumDisplayMonitors）与虚拟桌面矩形
MonitorLayout QueryMonitors();

// 编码 "x,y,w,h"
std::string EncodeRect(const MonitorRect& rect);
bool DecodeRect(const std::string& text, MonitorRect* rect);

// 编码 "idx,x,y,w,h,primary,device;..."（device 中 , 与 ; 替换为 _）
std::string EncodeMonitors(const std::vector<MonitorEntry>& monitors);
bool DecodeMonitors(const std::string& text, std::vector<MonitorEntry>* monitors);

}  // namespace rdp::monitor
