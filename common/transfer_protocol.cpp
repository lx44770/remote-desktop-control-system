#include "common/transfer_protocol.h"

#include "common/channel_codec.h"

#include <cwctype>
#include <vector>

namespace rdp::transfer {
namespace {

constexpr const char* kDataPrefix = "RDT1|";
constexpr const char* kAckPrefix = "RDT1A|";
constexpr const char* kEndPrefix = "RDT1E|";
constexpr std::uint32_t kMaxChunks = 1000000;

bool Split(const std::string& text, char separator, std::size_t max_parts,
           std::vector<std::string>* parts) {
  parts->clear();
  std::size_t start = 0;
  for (std::size_t i = 0; i < text.size() && parts->size() + 1 < max_parts; ++i) {
    if (text[i] == separator) {
      parts->push_back(text.substr(start, i - start));
      start = i + 1;
    }
  }
  parts->push_back(text.substr(start));
  return true;
}

bool ParseU32(const std::string& text, std::uint32_t* value) {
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

bool IsReservedBase(const std::wstring& base) {
  std::wstring upper;
  upper.reserve(base.size());
  for (const wchar_t c : base) {
    upper.push_back(static_cast<wchar_t>(std::towupper(c)));
  }
  if (upper == L"CON" || upper == L"PRN" || upper == L"AUX" || upper == L"NUL") {
    return true;
  }
  if (upper.size() == 4) {
    const wchar_t digit = upper[3];
    const std::wstring prefix = upper.substr(0, 3);
    if ((prefix == L"COM" || prefix == L"LPT") && digit >= L'1' && digit <= L'9') {
      return true;
    }
  }
  return false;
}

}  // namespace

bool IsTransferMessage(const std::string& message) {
  return message.rfind("RDT1", 0) == 0;
}

std::string EncodeData(std::uint32_t xfer, std::uint32_t seq, std::uint32_t total,
                       const std::string& data) {
  std::string message = kDataPrefix;
  message += std::to_string(xfer);
  message += "|";
  message += std::to_string(seq);
  message += "|";
  message += std::to_string(total);
  message += "|";
  message += rdp::channel::Base64Encode(data);
  return message;
}

bool ParseData(const std::string& message, Data* data) {
  if (data == nullptr || message.rfind(kDataPrefix, 0) != 0) {
    return false;
  }
  std::vector<std::string> parts;
  Split(message, '|', 5, &parts);
  if (parts.size() != 5 || parts[0] != "RDT1") {
    return false;
  }
  Data parsed;
  if (!ParseU32(parts[1], &parsed.xfer) || !ParseU32(parts[2], &parsed.seq) ||
      !ParseU32(parts[3], &parsed.total)) {
    return false;
  }
  if (parsed.total == 0 || parsed.total > kMaxChunks || parsed.seq >= parsed.total) {
    return false;
  }
  if (!rdp::channel::Base64Decode(parts[4], &parsed.data)) {
    return false;
  }
  *data = std::move(parsed);
  return true;
}

std::string EncodeAck(std::uint32_t xfer, std::uint32_t next_seq) {
  std::string message = kAckPrefix;
  message += std::to_string(xfer);
  message += "|";
  message += std::to_string(next_seq);
  return message;
}

bool ParseAck(const std::string& message, Ack* ack) {
  if (ack == nullptr || message.rfind(kAckPrefix, 0) != 0) {
    return false;
  }
  std::vector<std::string> parts;
  Split(message, '|', 3, &parts);
  if (parts.size() != 3 || parts[0] != "RDT1A") {
    return false;
  }
  Ack parsed;
  if (!ParseU32(parts[1], &parsed.xfer) || !ParseU32(parts[2], &parsed.next_seq)) {
    return false;
  }
  *ack = parsed;
  return true;
}

std::string EncodeEnd(std::uint32_t xfer, bool ok, const std::string& code,
                      const std::string& sha256) {
  std::string message = kEndPrefix;
  message += std::to_string(xfer);
  message += ok ? "|1|" : "|0|";
  message += code;
  message += "|";
  message += sha256;
  return message;
}

bool ParseEnd(const std::string& message, End* end) {
  if (end == nullptr || message.rfind(kEndPrefix, 0) != 0) {
    return false;
  }
  std::vector<std::string> parts;
  Split(message, '|', 5, &parts);
  if (parts.size() != 5 || parts[0] != "RDT1E") {
    return false;
  }
  End parsed;
  if (!ParseU32(parts[1], &parsed.xfer)) {
    return false;
  }
  if (parts[2] != "0" && parts[2] != "1") {
    return false;
  }
  parsed.ok = parts[2] == "1";
  parsed.code = parts[3];
  parsed.sha256 = parts[4];
  if (!parsed.ok && parsed.code.empty()) {
    parsed.code = "E_INTERNAL";
  }
  *end = parsed;
  return true;
}

std::uint32_t ChunkCount(std::uint64_t size, std::size_t chunk_bytes) {
  if (size == 0 || chunk_bytes == 0) {
    return 0;
  }
  const std::uint64_t count = (size + chunk_bytes - 1) / chunk_bytes;
  return count > kMaxChunks ? kMaxChunks : static_cast<std::uint32_t>(count);
}

bool IsSafeFileName(const std::wstring& name) {
  if (name.empty() || name.size() > 200) {
    return false;
  }
  if (name == L"." || name == L"..") {
    return false;
  }
  if (name.back() == L' ' || name.back() == L'.') {
    return false;
  }
  for (const wchar_t c : name) {
    if (c < 0x20) {
      return false;
    }
    switch (c) {
      case L'\\':
      case L'/':
      case L':':
      case L'*':
      case L'?':
      case L'"':
      case L'<':
      case L'>':
      case L'|':
        return false;
      default:
        break;
    }
  }
  const std::size_t dot = name.find(L'.');
  const std::wstring base = dot == std::wstring::npos ? name : name.substr(0, dot);
  return !IsReservedBase(base);
}

}  // namespace rdp::transfer
