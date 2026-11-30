#include "common/r4_protocol.h"

#include <cmath>
#include <cstring>

namespace rdp::r4 {
namespace {

constexpr char kBundleMagic[] = "RDPSNAP1\n";
constexpr std::size_t kBundleMagicSize = sizeof(kBundleMagic) - 1;

void AppendU32(std::string* out, std::uint32_t value) {
  for (int shift = 0; shift < 32; shift += 8) {
    out->push_back(static_cast<char>((value >> shift) & 0xFF));
  }
}

void AppendU64(std::string* out, std::uint64_t value) {
  for (int shift = 0; shift < 64; shift += 8) {
    out->push_back(static_cast<char>((value >> shift) & 0xFF));
  }
}

bool ReadU32(const std::string& bytes, std::size_t* pos, std::uint32_t* value) {
  if (bytes.size() - *pos < 4) {
    return false;
  }
  std::uint32_t result = 0;
  for (int i = 0; i < 4; ++i) {
    result |= static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[*pos + i])) << (8 * i);
  }
  *pos += 4;
  *value = result;
  return true;
}

bool ReadU64(const std::string& bytes, std::size_t* pos, std::uint64_t* value) {
  if (bytes.size() - *pos < 8) {
    return false;
  }
  std::uint64_t result = 0;
  for (int i = 0; i < 8; ++i) {
    result |= static_cast<std::uint64_t>(static_cast<unsigned char>(bytes[*pos + i])) << (8 * i);
  }
  *pos += 8;
  *value = result;
  return true;
}

}  // namespace

bool IsValidDebugPort(std::uint32_t port) {
  return port >= kDebugPortMin && port <= kDebugPortMax;
}

std::uint32_t DebugPortFromArgs(const rdp::json::Value& args) {
  const rdp::json::Value* port = args.Find("port");
  if (port == nullptr || port->is_null()) {
    return kDebugPortDefault;
  }
  if (!port->is_number()) {
    return 0;
  }
  const double value = port->AsNumber();
  if (!std::isfinite(value) || std::floor(value) != value ||
      value < static_cast<double>(kDebugPortMin) || value > static_cast<double>(kDebugPortMax)) {
    return 0;
  }
  return static_cast<std::uint32_t>(value);
}

bool IsSnapshotFileName(const std::string& name) {
  return name == "screen.png" || name == "report.txt" || name == "screen.error.txt";
}

bool EncodeBundle(const std::vector<BundleFile>& files, std::string* bytes) {
  if (bytes == nullptr || files.size() > kBundleMaxFiles) {
    return false;
  }
  std::uint64_t total = 0;
  for (std::size_t i = 0; i < files.size(); ++i) {
    const BundleFile& file = files[i];
    if (!IsSnapshotFileName(file.name)) {
      return false;
    }
    for (std::size_t j = 0; j < i; ++j) {
      if (files[j].name == file.name) {
        return false;
      }
    }
    if (static_cast<std::uint64_t>(file.data.size()) > kBundleFileMaxBytes) {
      return false;
    }
    total += static_cast<std::uint64_t>(file.data.size());
  }
  if (total > kBundleTotalMaxBytes) {
    return false;
  }

  std::string out;
  out.reserve(kBundleMagicSize + 4 + static_cast<std::size_t>(total) +
              files.size() * (4 + 8) + 64);
  out.append(kBundleMagic, kBundleMagicSize);
  AppendU32(&out, static_cast<std::uint32_t>(files.size()));
  for (const BundleFile& file : files) {
    AppendU32(&out, static_cast<std::uint32_t>(file.name.size()));
    out += file.name;
    AppendU64(&out, static_cast<std::uint64_t>(file.data.size()));
    out += file.data;
  }
  *bytes = std::move(out);
  return true;
}

bool DecodeBundle(const std::string& bytes, std::vector<BundleFile>* files) {
  if (files == nullptr || bytes.size() < kBundleMagicSize ||
      std::memcmp(bytes.data(), kBundleMagic, kBundleMagicSize) != 0) {
    return false;
  }

  std::size_t pos = kBundleMagicSize;
  std::uint32_t count = 0;
  if (!ReadU32(bytes, &pos, &count) || count > kBundleMaxFiles) {
    return false;
  }

  std::vector<BundleFile> parsed;
  parsed.reserve(count);
  std::uint64_t total = 0;
  for (std::uint32_t i = 0; i < count; ++i) {
    std::uint32_t name_length = 0;
    if (!ReadU32(bytes, &pos, &name_length) || name_length == 0 ||
        name_length > kBundleNameMaxBytes || bytes.size() - pos < name_length) {
      return false;
    }
    BundleFile file;
    file.name = bytes.substr(pos, name_length);
    pos += name_length;
    if (!IsSnapshotFileName(file.name)) {
      return false;
    }
    for (const BundleFile& existing : parsed) {
      if (existing.name == file.name) {
        return false;
      }
    }

    std::uint64_t size = 0;
    if (!ReadU64(bytes, &pos, &size) || size > kBundleFileMaxBytes) {
      return false;
    }
    total += size;
    if (total > kBundleTotalMaxBytes || bytes.size() - pos < size) {
      return false;
    }
    file.data = bytes.substr(pos, static_cast<std::size_t>(size));
    pos += static_cast<std::size_t>(size);
    parsed.push_back(std::move(file));
  }

  if (pos != bytes.size()) {
    return false;
  }
  *files = std::move(parsed);
  return true;
}

std::string JoinNames(const std::vector<std::string>& names) {
  std::string text;
  for (std::size_t i = 0; i < names.size(); ++i) {
    if (i != 0) {
      text += ';';
    }
    text += names[i];
  }
  return text;
}

std::vector<std::string> SplitNames(const std::string& text) {
  std::vector<std::string> names;
  if (text.empty()) {
    return names;
  }
  std::size_t start = 0;
  for (;;) {
    const std::size_t end = text.find(';', start);
    names.push_back(text.substr(start, end == std::string::npos ? std::string::npos : end - start));
    if (end == std::string::npos) {
      break;
    }
    start = end + 1;
  }
  return names;
}

std::string FormatSnapshotSummary(const SnapshotSummary& summary) {
  std::string text = "快照 ";
  text += summary.time.empty() ? "-" : summary.time;
  text += " | ";
  text += summary.computer.empty() ? "-" : summary.computer;
  text += " | 进程 ";
  text += std::to_string(summary.processes);
  text += " | 错误 ";
  text += std::to_string(summary.errors);
  if (!summary.missing.empty()) {
    text += " | 缺失 ";
    for (std::size_t i = 0; i < summary.missing.size(); ++i) {
      if (i != 0) {
        text += ",";
      }
      text += summary.missing[i];
    }
  }
  return text;
}

}  // namespace rdp::r4
