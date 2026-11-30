#include "common/backup_archive.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cwctype>
#include <string>
#include <vector>

namespace rdp::backup {
namespace {

constexpr std::uint32_t kLocalHeaderSig = 0x04034B50;
constexpr std::uint32_t kCentralHeaderSig = 0x02014B50;
constexpr std::uint32_t kEndRecordSig = 0x06054B50;
constexpr std::uint16_t kFlagUtf8 = 0x0800;
constexpr std::uint16_t kVersionNeeded = 20;

struct ZipEntry {
  std::string name;
  std::uint32_t crc = 0;
  std::uint32_t size = 0;
  std::uint32_t offset = 0;
};

// 宽字符转 UTF-8；失败返回空串
std::string Utf8FromWide(const std::wstring& text) {
  if (text.empty()) {
    return {};
  }
  const int size = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                                       nullptr, 0, nullptr, nullptr);
  if (size <= 0) {
    return {};
  }
  std::string result(static_cast<std::size_t>(size), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), result.data(), size,
                      nullptr, nullptr);
  return result;
}

// 去除末尾斜杠；盘符根保留 "X:\" 形式
std::wstring TrimTrailingSlashes(std::wstring path) {
  while (path.size() > 3 && (path.back() == L'\\' || path.back() == L'/')) {
    path.pop_back();
  }
  return path;
}

std::wstring Lowercase(std::wstring text) {
  if (!text.empty()) {
    CharLowerBuffW(text.data(), static_cast<DWORD>(text.size()));
  }
  return text;
}

bool IsAbsolutePath(const std::wstring& path) {
  if (path.size() >= 3 && iswalpha(path[0]) != 0 && path[1] == L':' &&
      (path[2] == L'\\' || path[2] == L'/')) {
    return true;
  }
  return path.size() >= 2 && path[0] == L'\\' && path[1] == L'\\';
}

bool IsDriveRoot(const std::wstring& path) {
  return path.size() == 3 && path[1] == L':' && (path[2] == L'\\' || path[2] == L'/');
}

std::wstring EnvironmentValue(const wchar_t* name) {
  const DWORD needed = GetEnvironmentVariableW(name, nullptr, 0);
  if (needed == 0) {
    return {};
  }
  std::wstring value(needed, L'\0');
  const DWORD written = GetEnvironmentVariableW(name, value.data(), needed);
  if (written == 0 || written >= needed) {
    return {};
  }
  value.resize(written);
  return value;
}

// 系统关键目录：%SystemRoot%、%ProgramFiles%、%ProgramFiles(x86)%、%ProgramData%
std::vector<std::wstring> ForbiddenRoots() {
  std::vector<std::wstring> roots;
  const wchar_t* names[] = {L"SystemRoot", L"ProgramFiles", L"ProgramFiles(x86)",
                            L"ProgramData"};
  for (const wchar_t* name : names) {
    std::wstring value = EnvironmentValue(name);
    if (!value.empty()) {
      roots.push_back(TrimTrailingSlashes(std::move(value)));
    }
  }
  return roots;
}

bool IsSameOrInside(const std::wstring& path, const std::wstring& parent) {
  if (parent.empty()) {
    return false;
  }
  const std::wstring child_text = Lowercase(path);
  const std::wstring parent_text = Lowercase(parent);
  if (child_text == parent_text) {
    return true;
  }
  if (child_text.size() <= parent_text.size()) {
    return false;
  }
  if (child_text.compare(0, parent_text.size(), parent_text) != 0) {
    return false;
  }
  const wchar_t boundary = child_text[parent_text.size()];
  return boundary == L'\\' || boundary == L'/';
}

// zip 条目相对路径白名单：非空、'/' 分隔、无盘符/反斜杠/空段/./..
bool IsSafeEntryName(const std::string& name) {
  if (name.empty() || name.size() > kEntryNameMaxBytes) {
    return false;
  }
  if (name.front() == '/' || name.back() == '/') {
    return false;
  }
  if (name.find('\\') != std::string::npos || name.find(':') != std::string::npos) {
    return false;
  }
  std::size_t start = 0;
  for (;;) {
    const std::size_t end = name.find('/', start);
    const std::string segment =
        name.substr(start, end == std::string::npos ? std::string::npos : end - start);
    if (segment.empty() || segment == "." || segment == "..") {
      return false;
    }
    if (end == std::string::npos) {
      return true;
    }
    start = end + 1;
  }
}

void SetFailure(BackupCollect* result, const char* code, const std::wstring& message) {
  result->ok = false;
  result->code = code;
  result->message = message;
}

struct Collector {
  BackupCollect* result = nullptr;
  bool aborted = false;

  void Fail(const char* code, const std::wstring& message) {
    SetFailure(result, code, message);
    aborted = true;
  }

  // 递归收集；跳过 reparse point，超过上限即中止
  void Visit(const std::wstring& directory, const std::wstring& relative) {
    if (aborted) {
      return;
    }
    WIN32_FIND_DATAW data{};
    const std::wstring pattern = directory + L"\\*";
    HANDLE find = FindFirstFileW(pattern.c_str(), &data);
    if (find == INVALID_HANDLE_VALUE) {
      return;
    }
    do {
      const std::wstring name = data.cFileName;
      if (name == L"." || name == L"..") {
        continue;
      }
      if ((data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        continue;
      }
      const std::wstring child = directory + L"\\" + name;
      const std::wstring child_relative =
          relative.empty() ? name : relative + L"\\" + name;
      if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        Visit(child, child_relative);
        if (aborted) {
          break;
        }
        continue;
      }

      const std::uint64_t size =
          (static_cast<std::uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
      if (size > kFileMaxBytes) {
        Fail("E_TOOBIG", L"单个文件超过 100 MB：" + child_relative);
        break;
      }
      if (result->files.size() >= kMaxFiles) {
        Fail("E_TOOBIG", L"文件数量超过 5000 个");
        break;
      }
      if (result->total_bytes + size > kTotalMaxBytes) {
        Fail("E_TOOBIG", L"备份内容超过 98 MB");
        break;
      }
      std::string entry_name = Utf8FromWide(child_relative);
      std::replace(entry_name.begin(), entry_name.end(), '\\', '/');
      if (!IsSafeEntryName(entry_name)) {
        Fail("E_ARG", L"文件名不合法或过长：" + child_relative);
        break;
      }
      result->files.push_back({std::move(entry_name), child, size});
      result->total_bytes += size;
    } while (FindNextFileW(find, &data) != FALSE);
    FindClose(find);
  }
};

std::uint32_t Crc32(const std::string& data) {
  static const std::array<std::uint32_t, 256> table = [] {
    std::array<std::uint32_t, 256> values{};
    for (std::uint32_t index = 0; index < 256; ++index) {
      std::uint32_t crc = index;
      for (int bit = 0; bit < 8; ++bit) {
        crc = (crc & 1) != 0 ? (0xEDB88320u ^ (crc >> 1)) : (crc >> 1);
      }
      values[index] = crc;
    }
    return values;
  }();
  std::uint32_t crc = 0xFFFFFFFFu;
  for (unsigned char byte : data) {
    crc = table[(crc ^ byte) & 0xFF] ^ (crc >> 8);
  }
  return crc ^ 0xFFFFFFFFu;
}

void AppendU16(std::string* out, std::uint16_t value) {
  out->push_back(static_cast<char>(value & 0xFF));
  out->push_back(static_cast<char>((value >> 8) & 0xFF));
}

void AppendU32(std::string* out, std::uint32_t value) {
  for (int shift = 0; shift < 32; shift += 8) {
    out->push_back(static_cast<char>((value >> shift) & 0xFF));
  }
}

bool WriteAll(HANDLE file, const void* data, std::size_t size) {
  const char* bytes = static_cast<const char*>(data);
  while (size > 0) {
    const DWORD chunk =
        static_cast<DWORD>(std::min<std::size_t>(size, static_cast<std::size_t>(1) << 20));
    DWORD written = 0;
    if (WriteFile(file, bytes, chunk, &written, nullptr) == FALSE || written != chunk) {
      return false;
    }
    bytes += written;
    size -= written;
  }
  return true;
}

bool WriteAll(HANDLE file, const std::string& data) {
  return WriteAll(file, data.data(), data.size());
}

// 读取单个文件；超过单文件上限按读取失败处理
bool ReadWholeFile(const std::wstring& path, std::string* data) {
  HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
                            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
                            nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return false;
  }
  LARGE_INTEGER size{};
  if (GetFileSizeEx(file, &size) == FALSE || size.QuadPart < 0) {
    CloseHandle(file);
    return false;
  }
  if (static_cast<std::uint64_t>(size.QuadPart) > kFileMaxBytes) {
    CloseHandle(file);
    return false;
  }
  data->resize(static_cast<std::size_t>(size.QuadPart));
  bool ok = true;
  std::size_t offset = 0;
  while (offset < data->size()) {
    const DWORD chunk = static_cast<DWORD>(
        std::min<std::size_t>(data->size() - offset, static_cast<std::size_t>(1) << 20));
    DWORD read = 0;
    if (ReadFile(file, data->data() + offset, chunk, &read, nullptr) == FALSE || read == 0) {
      ok = false;
      break;
    }
    offset += read;
  }
  CloseHandle(file);
  return ok;
}

}  // namespace

BackupCollect CollectBackupFiles(const std::wstring& input_directory) {
  BackupCollect result;
  const bool invalid_input = input_directory.empty() ||
                             input_directory.size() > kPathMaxChars ||
                             input_directory.find(L'\0') != std::wstring::npos;
  if (invalid_input) {
    SetFailure(&result, "E_ARG", L"备份目录为空或过长");
    return result;
  }
  if (!IsAbsolutePath(input_directory)) {
    SetFailure(&result, "E_ARG", L"请输入绝对路径");
    return result;
  }

  const DWORD needed = GetFullPathNameW(input_directory.c_str(), 0, nullptr, nullptr);
  if (needed == 0 || needed > kPathMaxChars) {
    SetFailure(&result, "E_ARG", L"无法解析备份目录");
    return result;
  }
  std::wstring full(needed, L'\0');
  const DWORD written =
      GetFullPathNameW(input_directory.c_str(), needed, full.data(), nullptr);
  if (written == 0 || written >= needed) {
    SetFailure(&result, "E_ARG", L"无法解析备份目录");
    return result;
  }
  full.resize(written);
  full = TrimTrailingSlashes(std::move(full));

  const DWORD attributes = GetFileAttributesW(full.c_str());
  if (attributes == INVALID_FILE_ATTRIBUTES) {
    const DWORD error = GetLastError();
    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
      SetFailure(&result, "E_NOTFOUND", L"备份目录不存在");
    } else {
      SetFailure(&result, "E_IO", L"无法访问备份目录");
    }
    return result;
  }
  if ((attributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
    SetFailure(&result, "E_ARG", L"备份源不是目录");
    return result;
  }
  if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
    SetFailure(&result, "E_ARG", L"不支持链接目录作为备份源");
    return result;
  }
  if (IsDriveRoot(full)) {
    SetFailure(&result, "E_ARG", L"不能备份盘符根目录");
    return result;
  }
  for (const std::wstring& root : ForbiddenRoots()) {
    if (IsSameOrInside(full, root)) {
      SetFailure(&result, "E_ARG", L"不能备份系统关键目录及其子目录");
      return result;
    }
  }

  result.root = full;
  Collector collector;
  collector.result = &result;
  collector.Visit(full, std::wstring());
  if (collector.aborted) {
    return result;
  }

  std::sort(result.files.begin(), result.files.end(),
            [](const BackupFile& left, const BackupFile& right) {
              return left.name < right.name;
            });
  result.ok = true;
  result.code = "OK";
  result.message = L"已收集 " + std::to_wstring(result.files.size()) + L" 个文件";
  return result;
}

bool WriteBackupZip(const std::wstring& zip_path, const std::vector<BackupFile>& files,
                    std::vector<std::string>* failed, std::uint32_t* written,
                    std::wstring* error) {
  if (failed != nullptr) {
    failed->clear();
  }
  if (written != nullptr) {
    *written = 0;
  }

  HANDLE archive = CreateFileW(zip_path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
  if (archive == INVALID_HANDLE_VALUE) {
    if (error != nullptr) {
      *error = L"无法创建备份包";
    }
    return false;
  }

  SYSTEMTIME now{};
  GetLocalTime(&now);
  const std::uint16_t dos_date = static_cast<std::uint16_t>(
      ((std::min<unsigned>(now.wYear, 2107u) - 1980u) << 9) | (now.wMonth << 5) | now.wDay);
  const std::uint16_t dos_time = static_cast<std::uint16_t>(
      (now.wHour << 11) | (now.wMinute << 5) | (now.wSecond / 2));

  std::vector<ZipEntry> entries;
  std::uint64_t offset = 0;
  std::uint32_t count = 0;
  bool ok = true;

  for (const BackupFile& item : files) {
    if (!IsSafeEntryName(item.name)) {
      if (failed != nullptr) {
        failed->push_back(item.name);
      }
      continue;
    }
    std::string data;
    if (!ReadWholeFile(item.path, &data)) {
      if (failed != nullptr) {
        failed->push_back(item.name);
      }
      continue;
    }

    const std::uint32_t crc = Crc32(data);
    const std::uint32_t size = static_cast<std::uint32_t>(data.size());
    std::string header;
    header.reserve(30 + item.name.size());
    AppendU32(&header, kLocalHeaderSig);
    AppendU16(&header, kVersionNeeded);
    AppendU16(&header, kFlagUtf8);
    AppendU16(&header, 0);
    AppendU16(&header, dos_time);
    AppendU16(&header, dos_date);
    AppendU32(&header, crc);
    AppendU32(&header, size);
    AppendU32(&header, size);
    AppendU16(&header, static_cast<std::uint16_t>(item.name.size()));
    AppendU16(&header, 0);
    header += item.name;

    if (!WriteAll(archive, header) || !WriteAll(archive, data)) {
      ok = false;
      break;
    }
    ZipEntry entry;
    entry.name = item.name;
    entry.crc = crc;
    entry.size = size;
    entry.offset = static_cast<std::uint32_t>(offset);
    entries.push_back(std::move(entry));
    offset += header.size() + data.size();
    ++count;
  }

  if (ok) {
    const std::uint64_t directory_offset = offset;
    std::uint64_t directory_size = 0;
    for (const ZipEntry& entry : entries) {
      std::string central;
      central.reserve(46 + entry.name.size());
      AppendU32(&central, kCentralHeaderSig);
      AppendU16(&central, kVersionNeeded);
      AppendU16(&central, kVersionNeeded);
      AppendU16(&central, kFlagUtf8);
      AppendU16(&central, 0);
      AppendU16(&central, dos_time);
      AppendU16(&central, dos_date);
      AppendU32(&central, entry.crc);
      AppendU32(&central, entry.size);
      AppendU32(&central, entry.size);
      AppendU16(&central, static_cast<std::uint16_t>(entry.name.size()));
      AppendU16(&central, 0);
      AppendU16(&central, 0);
      AppendU16(&central, 0);
      AppendU16(&central, 0);
      AppendU32(&central, 0);
      AppendU32(&central, entry.offset);
      central += entry.name;
      if (!WriteAll(archive, central)) {
        ok = false;
        break;
      }
      directory_size += central.size();
    }

    if (ok) {
      std::string record;
      AppendU32(&record, kEndRecordSig);
      AppendU16(&record, 0);
      AppendU16(&record, 0);
      AppendU16(&record, static_cast<std::uint16_t>(entries.size()));
      AppendU16(&record, static_cast<std::uint16_t>(entries.size()));
      AppendU32(&record, static_cast<std::uint32_t>(directory_size));
      AppendU32(&record, static_cast<std::uint32_t>(directory_offset));
      AppendU16(&record, 0);
      ok = WriteAll(archive, record);
    }
  }

  CloseHandle(archive);
  if (!ok) {
    DeleteFileW(zip_path.c_str());
    if (error != nullptr) {
      *error = L"写入备份包失败";
    }
    return false;
  }
  if (written != nullptr) {
    *written = count;
  }
  return true;
}

std::wstring UniqueDestinationPath(const std::wstring& directory, const std::wstring& file_name) {
  const std::wstring base = directory + L"\\" + file_name;
  if (GetFileAttributesW(base.c_str()) == INVALID_FILE_ATTRIBUTES) {
    return base;
  }
  const std::size_t dot = file_name.find_last_of(L'.');
  const std::wstring stem =
      dot == std::wstring::npos ? file_name : file_name.substr(0, dot);
  const std::wstring extension =
      dot == std::wstring::npos ? std::wstring() : file_name.substr(dot);
  for (int index = 1; index < 1000; ++index) {
    const std::wstring candidate =
        directory + L"\\" + stem + L"_" + std::to_wstring(index) + extension;
    if (GetFileAttributesW(candidate.c_str()) == INVALID_FILE_ATTRIBUTES) {
      return candidate;
    }
  }
  return base;
}

}  // namespace rdp::backup
