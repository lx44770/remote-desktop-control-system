#include "common/channel_codec.h"

#include <windows.h>

#include <cctype>

namespace rdp::channel {
namespace {

constexpr char kBase64Alphabet[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

int Base64Value(char c) {
  if (c >= 'A' && c <= 'Z') {
    return c - 'A';
  }
  if (c >= 'a' && c <= 'z') {
    return c - 'a' + 26;
  }
  if (c >= '0' && c <= '9') {
    return c - '0' + 52;
  }
  if (c == '+') {
    return 62;
  }
  if (c == '/') {
    return 63;
  }
  return -1;
}

bool ParseUnsigned(const std::string& text, std::uint32_t* value) {
  if (text.empty() || text.size() > 10) {
    return false;
  }
  std::uint64_t result = 0;
  for (const char c : text) {
    if (c < '0' || c > '9') {
      return false;
    }
    result = result * 10 + static_cast<std::uint64_t>(c - '0');
    if (result > 0xFFFFFFFFull) {
      return false;
    }
  }
  *value = static_cast<std::uint32_t>(result);
  return true;
}

bool ParseSmallInt(const std::string& text, int* value) {
  if (text.empty() || text.size() > 3) {
    return false;
  }
  int result = 0;
  for (const char c : text) {
    if (c < '0' || c > '9') {
      return false;
    }
    result = result * 10 + (c - '0');
  }
  *value = result;
  return true;
}

}  // namespace

std::string Base64Encode(const std::string& data) {
  std::string result;
  result.reserve(((data.size() + 2) / 3) * 4);
  for (std::size_t index = 0; index < data.size(); index += 3) {
    const unsigned int b0 = static_cast<unsigned char>(data[index]);
    const unsigned int b1 =
        index + 1 < data.size() ? static_cast<unsigned char>(data[index + 1]) : 0;
    const unsigned int b2 =
        index + 2 < data.size() ? static_cast<unsigned char>(data[index + 2]) : 0;
    const unsigned int value = (b0 << 16) | (b1 << 8) | b2;

    result.push_back(kBase64Alphabet[(value >> 18) & 0x3F]);
    result.push_back(kBase64Alphabet[(value >> 12) & 0x3F]);
    result.push_back(index + 1 < data.size() ? kBase64Alphabet[(value >> 6) & 0x3F] : '=');
    result.push_back(index + 2 < data.size() ? kBase64Alphabet[value & 0x3F] : '=');
  }
  return result;
}

bool Base64Decode(const std::string& text, std::string* out) {
  if (out == nullptr || text.size() % 4 != 0) {
    return false;
  }
  out->clear();
  out->reserve((text.size() / 4) * 3);
  for (std::size_t index = 0; index < text.size(); index += 4) {
    const int c0 = Base64Value(text[index]);
    const int c1 = Base64Value(text[index + 1]);
    const bool pad2 = text[index + 2] == '=';
    const bool pad3 = text[index + 3] == '=';
    const int c2 = pad2 ? 0 : Base64Value(text[index + 2]);
    const int c3 = pad3 ? 0 : Base64Value(text[index + 3]);
    if (c0 < 0 || c1 < 0 || c2 < 0 || c3 < 0 || (pad2 && !pad3)) {
      return false;
    }
    if (pad2 && index + 4 != text.size()) {
      return false;
    }
    const unsigned int value =
        (static_cast<unsigned int>(c0) << 18) | (static_cast<unsigned int>(c1) << 12) |
        (static_cast<unsigned int>(c2) << 6) | static_cast<unsigned int>(c3);
    out->push_back(static_cast<char>((value >> 16) & 0xFF));
    if (!pad2) {
      out->push_back(static_cast<char>((value >> 8) & 0xFF));
    }
    if (!pad3) {
      out->push_back(static_cast<char>(value & 0xFF));
    }
  }
  return true;
}

bool EncodeFrames(std::uint32_t msg_id, const std::string& payload,
                  std::vector<std::string>* frames, std::string* error) {
  if (frames == nullptr) {
    return false;
  }
  frames->clear();
  if (payload.size() > kMaxPayloadBytes) {
    if (error != nullptr) {
      *error = "payload too large";
    }
    return false;
  }

  const std::string encoded = Base64Encode(payload);
  const int total = encoded.empty()
                        ? 1
                        : static_cast<int>((encoded.size() + kMaxChunkChars - 1) / kMaxChunkChars);
  if (total > kMaxFrames) {
    if (error != nullptr) {
      *error = "too many frames";
    }
    return false;
  }

  for (int seq = 0; seq < total; ++seq) {
    const std::size_t begin = static_cast<std::size_t>(seq) * kMaxChunkChars;
    const std::string chunk = encoded.substr(begin, kMaxChunkChars);
    std::string frame = "RD2|" + std::to_string(msg_id) + "|" + std::to_string(seq) + "|" +
                        std::to_string(total) + "|" + chunk;
    if (frame.size() > kMaxFrameSize) {
      if (error != nullptr) {
        *error = "frame too large";
      }
      frames->clear();
      return false;
    }
    frames->push_back(std::move(frame));
  }
  return true;
}

bool FrameAssembler::AddFrame(const std::string& frame, std::uint32_t* msg_id,
                              std::string* payload, std::string* error) {
  if (msg_id == nullptr || payload == nullptr) {
    return false;
  }
  if (frame.size() > kMaxFrameSize) {
    if (error != nullptr) {
      *error = "frame too large";
    }
    return false;
  }

  const std::size_t p1 = frame.find('|');
  const std::size_t p2 = p1 == std::string::npos ? std::string::npos : frame.find('|', p1 + 1);
  const std::size_t p3 = p2 == std::string::npos ? std::string::npos : frame.find('|', p2 + 1);
  const std::size_t p4 = p3 == std::string::npos ? std::string::npos : frame.find('|', p3 + 1);
  if (p1 == std::string::npos || p2 == std::string::npos || p3 == std::string::npos ||
      p4 == std::string::npos) {
    if (error != nullptr) {
      *error = "malformed frame";
    }
    return false;
  }
  if (frame.compare(0, p1, "RD2") != 0) {
    if (error != nullptr) {
      *error = "bad frame header";
    }
    return false;
  }

  std::uint32_t id = 0;
  int seq = 0;
  int total = 0;
  if (!ParseUnsigned(frame.substr(p1 + 1, p2 - p1 - 1), &id) ||
      !ParseSmallInt(frame.substr(p2 + 1, p3 - p2 - 1), &seq) ||
      !ParseSmallInt(frame.substr(p3 + 1, p4 - p3 - 1), &total)) {
    if (error != nullptr) {
      *error = "bad frame fields";
    }
    return false;
  }
  if (total < 1 || total > kMaxFrames || seq >= total) {
    if (error != nullptr) {
      *error = "bad frame range";
    }
    return false;
  }

  const std::string chunk = frame.substr(p4 + 1);
  if (chunk.size() > kMaxChunkChars) {
    if (error != nullptr) {
      *error = "chunk too large";
    }
    return false;
  }

  const std::uint64_t now = GetTickCount64();
  PurgeExpired(now);

  auto [item, inserted] = pending_.try_emplace(id);
  Pending& pending = item->second;
  if (inserted) {
    pending.total = total;
    pending.chunks.assign(static_cast<std::size_t>(total), std::string());
    pending.last_ms = now;
  } else if (pending.total != total) {
    // 同 id 但分片总数变化：丢弃旧状态重新开始
    pending = Pending{};
    pending.total = total;
    pending.chunks.assign(static_cast<std::size_t>(total), std::string());
    pending.last_ms = now;
  }

  if (pending.chunks[static_cast<std::size_t>(seq)].empty() && !chunk.empty()) {
    pending.chunks[static_cast<std::size_t>(seq)] = chunk;
    ++pending.received;
  } else if (chunk.empty() && pending.chunks[static_cast<std::size_t>(seq)].empty()) {
    // 空载荷分片（total=1 时合法）
    ++pending.received;
  }
  pending.last_ms = now;

  if (pending.received < pending.total) {
    return false;
  }

  std::string encoded;
  for (const auto& piece : pending.chunks) {
    encoded.append(piece);
  }
  std::string decoded;
  if (!Base64Decode(encoded, &decoded)) {
    pending_.erase(id);
    if (error != nullptr) {
      *error = "bad base64";
    }
    return false;
  }
  if (decoded.size() > kMaxPayloadBytes) {
    pending_.erase(id);
    if (error != nullptr) {
      *error = "payload too large";
    }
    return false;
  }

  *msg_id = id;
  *payload = std::move(decoded);
  pending_.erase(id);
  return true;
}

void FrameAssembler::Reset() {
  pending_.clear();
}

void FrameAssembler::PurgeExpired(std::uint64_t now_ms) {
  for (auto it = pending_.begin(); it != pending_.end();) {
    if (now_ms > it->second.last_ms && now_ms - it->second.last_ms > kReassemblyTimeoutMs) {
      it = pending_.erase(it);
    } else {
      ++it;
    }
  }
}

}  // namespace rdp::channel
