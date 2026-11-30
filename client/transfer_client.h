#pragma once

#include "common/channel_codec.h"
#include "common/json.h"
#include "common/transfer_protocol.h"

#include <windows.h>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace rdp::client {

// R3 主控端双向传输：控制消息走 RD2/JSON，数据走 RDT1 裸帧。
class TransferClient {
 public:
  using SendFrames = std::function<bool(const std::vector<std::string>&, std::wstring*)>;
  using SendRaw = std::function<bool(const std::string&, std::wstring*)>;
  using ProgressCallback = std::function<void(const std::wstring& text, int percent)>;
  using ResultCallback = std::function<void(bool ok, const std::wstring& message)>;

  TransferClient(SendFrames send, SendRaw send_raw, ProgressCallback progress,
                 ResultCallback result);
  ~TransferClient();

  TransferClient(const TransferClient&) = delete;
  TransferClient& operator=(const TransferClient&) = delete;

  void Reset();
  bool busy() const { return state_ != State::kIdle; }
  bool uploading() const { return state_ == State::kUpload; }
  bool StartUpload(const std::wstring& local_path, std::wstring* error);
  bool StartDownload(const std::wstring& remote_path, const std::wstring& local_path,
                     std::wstring* error);
  void Cancel();
  void OnFrame(const std::string& frame);
  void OnTick(std::uint64_t now_ms);

 private:
  enum class State { kIdle, kBegin, kUpload, kDownload, kEnd };

  bool SendJson(const std::string& cmd, const rdp::json::Value& args, std::uint64_t timeout_ms,
                std::wstring* error);
  void SendUploadWindow();
  void SendEndCommand();
  void SendCancelCommand();
  void HandleJson(const std::string& payload);
  void HandleData(const rdp::transfer::Data& data);
  void HandleAck(const rdp::transfer::Ack& ack);
  void HandleEnd(const rdp::transfer::End& end);
  void ReportProgress();
  void Finish(bool ok, const std::wstring& message);
  void Cleanup(bool delete_partial);

  SendFrames send_;
  SendRaw send_raw_;
  ProgressCallback progress_;
  ResultCallback result_;
  rdp::channel::FrameAssembler assembler_;

  State state_ = State::kIdle;
  bool upload_ = false;
  std::uint32_t next_id_ = 0x40000000;
  std::uint32_t pending_id_ = 0;
  std::uint64_t deadline_ms_ = 0;
  std::uint32_t xfer_ = 0;
  std::uint64_t size_ = 0;
  std::uint64_t transferred_ = 0;
  std::uint32_t total_chunks_ = 0;
  std::uint32_t next_seq_ = 0;
  std::uint32_t last_acked_ = 0;
  std::size_t chunk_bytes_ = rdp::transfer::kLegacyChunkBytes;
  std::string sha_expected_;
  std::string remote_name_utf8_;
  std::wstring local_path_;
  std::wstring part_path_;
  HANDLE file_ = INVALID_HANDLE_VALUE;
  std::uint64_t start_ms_ = 0;
  std::uint64_t last_ms_ = 0;
};

}  // namespace rdp::client
