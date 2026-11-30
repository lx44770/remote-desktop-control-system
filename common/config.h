#pragma once

#include <cstddef>

namespace rdp::config {

// 连接中转、等待配对、票据与 ACK 的超时（毫秒）
constexpr int kConnectTimeoutMs = 5000;
constexpr int kPairWaitMs = 15000;
constexpr int kInviteWaitMs = 20000;
constexpr int kAckWaitMs = 20000;
constexpr int kAcceptTimeoutMs = 10000;

// 数据泵缓冲区大小（字节）
constexpr std::size_t kPumpBufferSize = 65536;

// 同一被控端允许同时在线的主控数量上限（需与中转 -max-viewers 一致）
constexpr int kMaxViewers = 4;

// 被控端控制连接读取 VIEWER 行的轮询窗口（毫秒）
constexpr int kControlPollMs = 1000;

// 读取 RDP_PUMP_BUFFER（4 KB..1 MB），非法或未设置时返回默认值
std::size_t PumpBufferSize();

}  // namespace rdp::config
