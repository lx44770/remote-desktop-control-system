#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace rdp::transfer {

constexpr std::uint64_t kMaxFileBytes = 100ull * 1024 * 1024;
// legacy 通道可发大消息；非 legacy（1024 上限）自动降为小块
constexpr std::size_t kLegacyChunkBytes = 32 * 1024;
constexpr std::size_t kSmallChunkBytes = 512;
constexpr std::size_t kWindowChunks = 4;
constexpr std::uint64_t kChunkTimeoutMs = 10 * 1000;
constexpr std::uint64_t kTransferTimeoutMs = 10 * 60 * 1000;

bool IsTransferMessage(const std::string& message);

// 数据帧：RDT1|<xfer>|<seq>|<total>|<base64>
std::string EncodeData(std::uint32_t xfer, std::uint32_t seq, std::uint32_t total,
                       const std::string& data);

struct Data {
  std::uint32_t xfer = 0;
  std::uint32_t seq = 0;
  std::uint32_t total = 0;
  std::string data;
};
bool ParseData(const std::string& message, Data* data);

// ACK：RDT1A|<xfer>|<next_seq>
std::string EncodeAck(std::uint32_t xfer, std::uint32_t next_seq);
struct Ack {
  std::uint32_t xfer = 0;
  std::uint32_t next_seq = 0;
};
bool ParseAck(const std::string& message, Ack* ack);

// 结束帧：RDT1E|<xfer>|<0|1>|<code>|<sha256>
std::string EncodeEnd(std::uint32_t xfer, bool ok, const std::string& code,
                      const std::string& sha256);
struct End {
  std::uint32_t xfer = 0;
  bool ok = false;
  std::string code;
  std::string sha256;
};
bool ParseEnd(const std::string& message, End* end);

std::uint32_t ChunkCount(std::uint64_t size, std::size_t chunk_bytes);

// 单段文件名：拒绝路径分隔符、盘符、保留名与首尾空白/点
bool IsSafeFileName(const std::wstring& name);

}  // namespace rdp::transfer
