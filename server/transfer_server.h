#pragma once

#include "common/command.h"
#include "common/json.h"
#include "common/transfer_protocol.h"

#include <windows.h>

#include <cstdint>
#include <functional>
#include <string>

namespace rdp::server {

// R3 双向文件传输：控制消息走 JSON，数据走 RDT1 裸帧；全部在 UI 线程驱动。
class TransferServer {
 public:
  using Reply = std::function<void(long attendee_id, std::uint32_t msg_id, const std::string& json)>;
  using SendRaw =
      std::function<bool(long attendee_id, const std::string& message, std::wstring* error)>;
  using BusyQuery = std::function<bool()>;

  TransferServer(Reply reply, SendRaw send, BusyQuery command_busy);
  ~TransferServer();

  TransferServer(const TransferServer&) = delete;
  TransferServer& operator=(const TransferServer&) = delete;

  void SetLegacyChannel(bool legacy) { legacy_ = legacy; }
  // 返回 true 表示该指令属于传输层并已处理
  bool HandleCommand(long attendee_id, const rdp::command::Request& request);
  // 处理 RDT1 裸帧（数据/ACK/结束）
  void HandleFrame(long attendee_id, const std::string& message);
  void OnTick(std::uint64_t now_ms);
  void Abort();
  // 主控断开时立即中止其传输并清理临时文件；返回是否确有传输被中止
  bool AbortFor(long attendee_id);

  bool busy() const { return state_ != State::kIdle; }
  bool receiving() const { return state_ == State::kReceiving; }
  bool sending() const { return state_ == State::kSending || state_ == State::kWaitEnd; }
  std::uint64_t progress_bytes() const { return transferred_; }
  std::uint64_t total_bytes() const { return size_; }

 private:
  enum class State { kIdle, kReceiving, kSending, kWaitEnd };

  bool BeginUpload(long attendee_id, const rdp::command::Request& request);
  bool BeginDownload(long attendee_id, const rdp::command::Request& request);
  bool EndUpload(long attendee_id, const rdp::command::Request& request);
  bool EndDownload(long attendee_id, const rdp::command::Request& request);
  bool Cancel(long attendee_id, const rdp::command::Request& request);
  void HandleData(long attendee_id, const rdp::transfer::Data& data);
  void HandleAck(long attendee_id, const rdp::transfer::Ack& ack);
  void SendWindow();
  void SendEnd(bool ok, const std::string& code);
  void Reset(bool delete_partial);
  void ReplyJson(std::uint32_t msg_id, bool ok, const std::string& code,
                 const std::string& message, const rdp::json::Value& data);
  std::size_t ChunkBytes() const;

  Reply reply_;
  SendRaw send_;
  BusyQuery command_busy_;

  State state_ = State::kIdle;
  bool legacy_ = true;
  std::uint32_t next_xfer_id_ = 1;
  std::uint32_t xfer_id_ = 0;
  long attendee_id_ = -1;
  long reply_attendee_ = -1;
  std::uint32_t begin_msg_id_ = 0;
  std::string name_utf8_;
  std::string sha_expected_;
  std::wstring temp_path_;
  std::wstring final_path_;
  HANDLE file_ = INVALID_HANDLE_VALUE;
  std::uint64_t size_ = 0;
  std::uint64_t transferred_ = 0;
  std::uint32_t total_chunks_ = 0;
  std::uint32_t next_seq_ = 0;
  std::uint32_t last_acked_ = 0;
  std::uint64_t start_ms_ = 0;
  std::uint64_t last_ms_ = 0;
};

}  // namespace rdp::server
