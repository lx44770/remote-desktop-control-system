#pragma once

#include "common/channel_codec.h"
#include "common/json.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace rdp::client {

// 主控端侧信道命令：串行发送 status/ping/download/exec；elevate 独立不阻塞。
class CommandClient {
 public:
  using SendFrames = std::function<bool(const std::vector<std::string>&, std::wstring*)>;
  using ResultCallback = std::function<void(std::uint32_t id, bool ok, const std::string& code,
                                            const std::string& message,
                                            const rdp::json::Value& data)>;
  using ProgressCallback =
      std::function<void(std::uint32_t id, const std::string& code, const std::string& message)>;

  CommandClient(SendFrames send, ResultCallback result, ProgressCallback progress);

  void Reset();
  bool busy() const { return pending_id_ != 0; }
  bool elevating() const { return elevating_; }
  std::uint32_t pending_id() const { return pending_id_; }

  bool SendPing(const std::string& pad, std::wstring* error);
  bool SendStatus(std::wstring* error);
  bool SendDownload(const std::wstring& url, const std::string& sha256, std::wstring* error);
  bool SendExec(const std::wstring& path, std::wstring* error);
  bool SendElevate(std::wstring* error);
  // R3 诊断命令：cmd_id 对应 common/shell_commands.h 白名单
  bool SendShell(int cmd_id, const std::wstring& target, std::wstring* error);
  // R4 运维辅助
  bool SendDebugPrepare(int port, std::wstring* error);
  bool SendDebugStop(std::wstring* error);
  bool SendSnapshot(std::wstring* error);
  // R5 备份与显示器
  bool SendBackup(const std::wstring& path, std::wstring* error);
  bool SendMonitorList(std::wstring* error);

  void OnFrame(const std::string& frame);
  void OnTick(std::uint64_t now_ms);

 private:
  bool SendRequest(const std::string& cmd, const rdp::json::Value& args, std::uint64_t timeout_ms,
                   std::wstring* error);

  SendFrames send_;
  ResultCallback result_;
  ProgressCallback progress_;
  rdp::channel::FrameAssembler assembler_;
  std::uint32_t next_id_ = 1;
  std::uint32_t pending_id_ = 0;
  std::uint64_t deadline_ms_ = 0;
  bool elevating_ = false;
};

}  // namespace rdp::client
