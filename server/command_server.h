#pragma once

#include "common/channel_codec.h"
#include "common/command.h"
#include "common/json.h"

#include "snapshot.h"

#include <windows.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace rdp::server {

constexpr UINT kCommandReplyMessage = WM_APP + 18;
constexpr UINT kCommandElevateMessage = WM_APP + 19;

struct CommandReply {
  std::uint32_t msg_id = 0;
  long attendee_id = -1;
  std::string json;
};

struct ElevateRequest {
  std::uint32_t msg_id = 0;
  long attendee_id = -1;
};

// 侧信道指令：UI 线程解析/权限/轻量指令，工作线程执行下载与进程启动。
class CommandServer {
 public:
  using ReplyCallback =
      std::function<void(long attendee_id, std::uint32_t msg_id, const std::string& json)>;
  using ControllerQuery = std::function<long()>;
  using StatusProvider = std::function<rdp::json::Value()>;
  using AdminQuery = std::function<bool()>;
  using BusyQuery = std::function<bool()>;
  using TransferHandler = std::function<bool(long, const rdp::command::Request&)>;

  CommandServer(HWND notify, ReplyCallback reply, ControllerQuery controller,
                StatusProvider status, AdminQuery is_admin, BusyQuery transfer_busy);
  ~CommandServer();

  CommandServer(const CommandServer&) = delete;
  CommandServer& operator=(const CommandServer&) = delete;

  void Start();
  void Stop();
  // 在 UI 线程调用：接收一帧并重组
  void HandleFrame(long attendee_id, const std::string& frame);
  // 传输指令交给 TransferServer；返回 true 表示已处理
  void SetTransferHandler(TransferHandler handler) { transfer_handler_ = std::move(handler); }
  // 快照需要共享会话状态，由 server_ui 注入
  void SetSessionProvider(std::function<SnapshotSessionState()> provider) {
    session_provider_ = std::move(provider);
  }
  // 停止由本对象启动的 msvsmon（停止分享/退出时调用），可在 UI 线程调用
  void StopDebug();
  // 当前后台任务描述（状态栏用），空闲返回空
  std::wstring CurrentActivity();
  bool busy() const { return processing_.load(); }
  // UAC 被拒绝/提权失败后由 UI 线程补发
  void ReplyCancelled(std::uint32_t msg_id, long attendee_id);
  void ReplyError(std::uint32_t msg_id, long attendee_id, const std::string& code,
                  const std::string& message);

 private:
  struct Job {
    std::uint32_t msg_id = 0;
    long attendee_id = -1;
    std::string cmd;
    std::string url;
    std::string sha256;
    std::string dest;
    std::string path;
    int shell_id = 0;
    std::wstring shell_target;
    std::uint16_t debug_port = 0;
  };

  void HandleRequest(long attendee_id, const rdp::command::Request& request);
  bool Enqueue(Job job);
  void RunWorker();
  void ProcessJob(const Job& job);
  void PostReply(std::uint32_t msg_id, long attendee_id, const std::string& json);
  void SetActivity(const std::wstring& text);

  HWND notify_ = nullptr;
  ReplyCallback reply_;
  ControllerQuery controller_;
  StatusProvider status_;
  AdminQuery is_admin_;
  BusyQuery transfer_busy_;
  TransferHandler transfer_handler_;
  std::function<SnapshotSessionState()> session_provider_;
  rdp::channel::FrameAssembler assembler_;

  std::mutex debug_mutex_;
  std::uint32_t debug_pid_ = 0;
  std::uint16_t debug_port_ = 0;
  std::wstring debug_path_;
  std::wstring debug_version_;

  std::mutex activity_mutex_;
  std::wstring activity_;

  std::mutex mutex_;
  std::condition_variable condition_;
  std::deque<Job> queue_;
  std::atomic<bool> stopping_{false};
  std::atomic<bool> cancel_{false};
  std::atomic<bool> processing_{false};
  std::thread worker_;
  bool started_ = false;
};

}  // namespace rdp::server
