#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace rdp::channel {

// 非 legacy 虚拟通道单条消息上限 1024 字节，按 800 字符/帧保守分片。
constexpr std::size_t kMaxFrameSize = 800;
constexpr std::size_t kMaxPayloadBytes = 32 * 1024;
constexpr int kMaxFrames = 64;
constexpr std::size_t kMaxChunkChars = 700;
constexpr std::uint64_t kReassemblyTimeoutMs = 10000;

std::string Base64Encode(const std::string& data);
bool Base64Decode(const std::string& text, std::string* out);

// 将一条逻辑消息编码为若干 ASCII 帧：RD2|<msg_id>|<seq>|<total>|<base64>
bool EncodeFrames(std::uint32_t msg_id, const std::string& payload,
                  std::vector<std::string>* frames, std::string* error = nullptr);

// 按 msg_id 重组分片；AddFrame 返回 true 表示收到完整消息。
class FrameAssembler {
 public:
  bool AddFrame(const std::string& frame, std::uint32_t* msg_id, std::string* payload,
                std::string* error = nullptr);
  void Reset();
  void PurgeExpired(std::uint64_t now_ms);

 private:
  struct Pending {
    int total = 0;
    int received = 0;
    std::vector<std::string> chunks;
    std::uint64_t last_ms = 0;
  };

  std::map<std::uint32_t, Pending> pending_;
};

}  // namespace rdp::channel
