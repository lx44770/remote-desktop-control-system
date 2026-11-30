#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace rdp::server {

// 由 server_ui 提供的共享会话状态
struct SnapshotSessionState {
  bool sharing = false;
  int viewers = 0;
  bool has_controller = false;
};

struct SnapshotItem {
  std::string name;
  std::uint64_t size = 0;
};

struct SnapshotResult {
  bool ok = false;
  std::string code;  // OK / E_PARTIAL / E_IO
  std::wstring message;
  std::wstring directory;
  std::string bundle_relative;  // snapshot_<ts>/snapshot.rdpkg
  std::uint64_t size = 0;
  std::string sha256;
  std::vector<SnapshotItem> files;
  std::vector<std::string> missing;
  std::wstring time_text;  // yyyy-MM-dd HH:mm:ss
  std::wstring computer;
  int processes = 0;
  int errors = 0;
  std::uint64_t elapsed_ms = 0;
};

using SnapshotSessionProvider = std::function<SnapshotSessionState()>;

// 采集现场快照：rdp_transfer\snapshot_<ts>\ 下生成 screen.png / report.txt / snapshot.rdpkg
SnapshotResult CaptureSnapshot(const SnapshotSessionProvider& session);

// 删除 rdp_transfer\snapshot_* 中超过 keep_ms 的目录
void CleanupOldSnapshots(std::uint64_t keep_ms = 24ull * 60 * 60 * 1000);

}  // namespace rdp::server
