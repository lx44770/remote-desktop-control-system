#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace rdp::protocol {

// 握手阶段单行长度上限（含命令与参数）
constexpr std::size_t kMaxLineLength = 128;
// 票据 XML 载荷上限
constexpr std::size_t kMaxInviteLength = 1024 * 1024;
// 密钥长度上限
constexpr std::size_t kMaxKeyLength = 64;

enum class MessageType {
  kInvalid,
  kRegister,
  kConnect,
  kPair,
  kReady,
  kAck,
  kError,
  kInvite,
  kAttach,
};

struct Message {
  MessageType type = MessageType::kInvalid;
  std::string key;
  uint32_t viewer_id = 0;
  int error_code = 0;
  std::string error_text;
  std::size_t invite_length = 0;
};

// 密钥仅允许字母、数字、下划线与短横线，长度 1..64
bool IsValidKey(const std::string& key);

// 解析一行握手消息；line 可带或不带换行符
bool ParseLine(const std::string& line, Message* out);

std::string MakeRegister(const std::string& key);
std::string MakeConnect(const std::string& key);
std::string MakeAttach(const std::string& key, uint32_t viewer_id);
std::string MakePair();
std::string MakeReady();
std::string MakeAck();
std::string MakeError(int code, const std::string& text);
std::string MakeInviteHeader(std::size_t length);

}  // namespace rdp::protocol
