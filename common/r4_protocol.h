#pragma once

#include "common/json.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace rdp::r4 {

// R4 指令名
constexpr const char* kCmdDebugPrepare = "debug_prepare";
constexpr const char* kCmdDebugStop = "debug_stop";
constexpr const char* kCmdSnapshotPrepare = "snapshot_prepare";

// 远程调试端口：1024–65535，缺省 4026
constexpr std::uint32_t kDebugPortDefault = 4026;
constexpr std::uint32_t kDebugPortMin = 1024;
constexpr std::uint32_t kDebugPortMax = 65535;

bool IsValidDebugPort(std::uint32_t port);

// 从指令 args 读取 port：缺省返回默认端口；非法（非整数或越界）返回 0
std::uint32_t DebugPortFromArgs(const rdp::json::Value& args);

// 快照 bundle（RDPSNAP1）限制
constexpr std::size_t kBundleNameMaxBytes = 128;
constexpr std::uint64_t kBundleFileMaxBytes = 20ull * 1024 * 1024;
constexpr std::uint64_t kBundleTotalMaxBytes = 50ull * 1024 * 1024;
constexpr std::uint32_t kBundleMaxFiles = 16;

struct BundleFile {
  std::string name;
  std::string data;
};

// 快照 bundle 的文件名白名单（screen.png / report.txt / screen.error.txt）
bool IsSnapshotFileName(const std::string& name);

// 编码为 RDPSNAP1 字节流；名称非法/重复、单文件或总量超限时返回 false
bool EncodeBundle(const std::vector<BundleFile>& files, std::string* bytes);

// 解析 RDPSNAP1 字节流；magic 不符、截断、尾随数据、名称/大小非法均返回 false
bool DecodeBundle(const std::string& bytes, std::vector<BundleFile>* files);

// 名称列表文本（回执 partial 字段，JSON 层无数组）：name;name
std::string JoinNames(const std::vector<std::string>& names);
std::vector<std::string> SplitNames(const std::string& text);

// 主控端快照摘要（固定文本，便于单测与状态栏显示）
struct SnapshotSummary {
  std::string time;
  std::string computer;
  int processes = 0;
  int errors = 0;
  std::vector<std::string> missing;
};

std::string FormatSnapshotSummary(const SnapshotSummary& summary);

}  // namespace rdp::r4
