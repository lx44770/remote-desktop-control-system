#include "protocol.h"

#include <cctype>

namespace rdp::protocol {
namespace {

constexpr char kRegisterPrefix[] = "REGISTER ";
constexpr char kConnectPrefix[] = "CONNECT ";
constexpr char kAttachPrefix[] = "ATTACH ";
constexpr char kErrorPrefix[] = "ERR ";
constexpr char kInvitePrefix[] = "INVITE ";

bool IsKeyChar(char c) {
  const unsigned char value = static_cast<unsigned char>(c);
  return std::isalnum(value) != 0 || c == '_' || c == '-';
}

std::string StripLineEnding(std::string line) {
  while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) {
    line.pop_back();
  }
  return line;
}

bool StartsWith(const std::string& text, const char* prefix) {
  return text.rfind(prefix, 0) == 0;
}

bool ParseLength(const std::string& text, std::size_t* value) {
  if (text.empty()) {
    return false;
  }
  std::size_t result = 0;
  for (char c : text) {
    if (c < '0' || c > '9') {
      return false;
    }
    const std::size_t digit = static_cast<std::size_t>(c - '0');
    if (result > (kMaxInviteLength - digit) / 10) {
      return false;
    }
    result = result * 10 + digit;
  }
  if (result > kMaxInviteLength) {
    return false;
  }
  *value = result;
  return true;
}

bool ParseErrorCode(const std::string& text, int* value) {
  if (text.size() != 3) {
    return false;
  }
  int code = 0;
  for (char c : text) {
    if (c < '0' || c > '9') {
      return false;
    }
    code = code * 10 + (c - '0');
  }
  if (code < 100 || code > 599) {
    return false;
  }
  *value = code;
  return true;
}

bool ParseViewerId(const std::string& text, uint32_t* value) {
  if (text.empty() || text.size() > 10) {
    return false;
  }
  uint64_t result = 0;
  for (char c : text) {
    if (c < '0' || c > '9') {
      return false;
    }
    result = result * 10 + static_cast<uint64_t>(c - '0');
  }
  if (result == 0 || result > 0xFFFFFFFFull) {
    return false;
  }
  *value = static_cast<uint32_t>(result);
  return true;
}

}  // namespace

bool IsValidKey(const std::string& key) {
  if (key.empty() || key.size() > kMaxKeyLength) {
    return false;
  }
  for (char c : key) {
    if (!IsKeyChar(c)) {
      return false;
    }
  }
  return true;
}

bool ParseLine(const std::string& line, Message* out) {
  if (out == nullptr) {
    return false;
  }
  *out = Message{};

  const std::string text = StripLineEnding(line);
  if (text.empty() || text.size() > kMaxLineLength) {
    return false;
  }

  if (text == "PAIR") {
    out->type = MessageType::kPair;
    return true;
  }
  if (text == "READY") {
    out->type = MessageType::kReady;
    return true;
  }
  if (text == "ACK") {
    out->type = MessageType::kAck;
    return true;
  }

  if (StartsWith(text, kAttachPrefix)) {
    const std::string rest = text.substr(sizeof(kAttachPrefix) - 1);
    const std::size_t separator = rest.find(' ');
    if (separator == std::string::npos) {
      return false;
    }
    const std::string key = rest.substr(0, separator);
    uint32_t viewer_id = 0;
    if (!IsValidKey(key) || !ParseViewerId(rest.substr(separator + 1), &viewer_id)) {
      return false;
    }
    out->type = MessageType::kAttach;
    out->key = key;
    out->viewer_id = viewer_id;
    return true;
  }

  if (StartsWith(text, kRegisterPrefix)) {
    const std::string key = text.substr(sizeof(kRegisterPrefix) - 1);
    if (!IsValidKey(key)) {
      return false;
    }
    out->type = MessageType::kRegister;
    out->key = key;
    return true;
  }

  if (StartsWith(text, kConnectPrefix)) {
    const std::string key = text.substr(sizeof(kConnectPrefix) - 1);
    if (!IsValidKey(key)) {
      return false;
    }
    out->type = MessageType::kConnect;
    out->key = key;
    return true;
  }

  if (StartsWith(text, kErrorPrefix)) {
    const std::string rest = text.substr(sizeof(kErrorPrefix) - 1);
    const std::size_t separator = rest.find(' ');
    if (separator == std::string::npos) {
      return false;
    }
    const std::string code_text = rest.substr(0, separator);
    const std::string message_text = rest.substr(separator + 1);
    if (message_text.empty()) {
      return false;
    }
    int code = 0;
    if (!ParseErrorCode(code_text, &code)) {
      return false;
    }
    out->type = MessageType::kError;
    out->error_code = code;
    out->error_text = message_text;
    return true;
  }

  if (StartsWith(text, kInvitePrefix)) {
    std::size_t length = 0;
    if (!ParseLength(text.substr(sizeof(kInvitePrefix) - 1), &length)) {
      return false;
    }
    out->type = MessageType::kInvite;
    out->invite_length = length;
    return true;
  }

  return false;
}

std::string MakeRegister(const std::string& key) {
  return "REGISTER " + key + "\n";
}

std::string MakeConnect(const std::string& key) {
  return "CONNECT " + key + "\n";
}

std::string MakeAttach(const std::string& key, uint32_t viewer_id) {
  if (!IsValidKey(key) || viewer_id == 0) {
    return {};
  }
  return "ATTACH " + key + " " + std::to_string(viewer_id) + "\n";
}

std::string MakePair() {
  return "PAIR\n";
}

std::string MakeReady() {
  return "READY\n";
}

std::string MakeAck() {
  return "ACK\n";
}

std::string MakeError(int code, const std::string& text) {
  return "ERR " + std::to_string(code) + " " + text + "\n";
}

std::string MakeInviteHeader(std::size_t length) {
  return "INVITE " + std::to_string(length) + "\n";
}

}  // namespace rdp::protocol
