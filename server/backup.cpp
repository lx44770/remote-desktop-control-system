#include "backup.h"

#include "common/backup_archive.h"
#include "common/crypto.h"

#include "tool_manager.h"

#include <windows.h>

#include <cstdio>
#include <string>
#include <vector>

namespace rdp::server {
namespace {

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

std::wstring FileNameOf(const std::wstring& path) {
  const std::size_t slash = path.find_last_of(L"\\/");
  return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

void DeleteDirectoryRecursive(const std::wstring& directory) {
  WIN32_FIND_DATAW data{};
  HANDLE find = FindFirstFileW((directory + L"\\*").c_str(), &data);
  if (find != INVALID_HANDLE_VALUE) {
    do {
      const std::wstring name = data.cFileName;
      if (name == L"." || name == L"..") {
        continue;
      }
      const std::wstring path = directory + L"\\" + name;
      if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        DeleteDirectoryRecursive(path);
      } else {
        DeleteFileW(path.c_str());
      }
    } while (FindNextFileW(find, &data) != FALSE);
    FindClose(find);
  }
  RemoveDirectoryW(directory.c_str());
}

// 归档文件名：目录名截断到 80 字符，非法字符替换为 _
std::wstring ArchiveBaseName(const std::wstring& directory_name) {
  std::wstring name = directory_name;
  for (wchar_t& c : name) {
    if (c < 0x20 || c == L'<' || c == L'>' || c == L':' || c == L'"' || c == L'/' ||
        c == L'\\' || c == L'|' || c == L'?' || c == L'*') {
      c = L'_';
    }
  }
  if (name.size() > 80) {
    name.resize(80);
  }
  if (name.empty() || name == L"." || name == L"..") {
    name = L"backup";
  }
  return name;
}

std::uint64_t FileSize(const std::wstring& path) {
  WIN32_FILE_ATTRIBUTE_DATA data{};
  if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data) == FALSE) {
    return 0;
  }
  return (static_cast<std::uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
}

}  // namespace

void CleanupOldBackups(std::uint64_t keep_ms) {
  const std::wstring root = TransferDirectory();
  if (root.empty()) {
    return;
  }
  FILETIME now_file{};
  GetSystemTimeAsFileTime(&now_file);
  ULARGE_INTEGER now{};
  now.LowPart = now_file.dwLowDateTime;
  now.HighPart = now_file.dwHighDateTime;
  const ULONGLONG keep = keep_ms * 10000ull;

  WIN32_FIND_DATAW data{};
  HANDLE find = FindFirstFileW((root + L"\\backup_*").c_str(), &data);
  if (find == INVALID_HANDLE_VALUE) {
    return;
  }
  do {
    if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
      continue;
    }
    ULARGE_INTEGER modified{};
    modified.LowPart = data.ftLastWriteTime.dwLowDateTime;
    modified.HighPart = data.ftLastWriteTime.dwHighDateTime;
    if (now.QuadPart > modified.QuadPart && now.QuadPart - modified.QuadPart > keep) {
      DeleteDirectoryRecursive(root + L"\\" + data.cFileName);
    }
  } while (FindNextFileW(find, &data) != FALSE);
  FindClose(find);
}

BackupResult PrepareBackup(const std::wstring& input_directory) {
  BackupResult result;
  const ULONGLONG started = GetTickCount64();
  auto finish = [&result, started]() {
    result.elapsed_ms = GetTickCount64() - started;
    return result;
  };

  CleanupOldBackups();

  result.source_name = FileNameOf(input_directory);
  result.dir_name = Utf8FromWide(result.source_name);

  const rdp::backup::BackupCollect collect = rdp::backup::CollectBackupFiles(input_directory);
  if (!collect.ok) {
    result.code = collect.code;
    result.message = collect.message;
    return finish();
  }
  result.source_name = FileNameOf(collect.root);
  result.dir_name = Utf8FromWide(result.source_name);
  result.requested = static_cast<std::uint32_t>(collect.files.size());

  std::wstring error;
  if (!EnsureTransferDirectory(&error)) {
    result.code = "E_IO";
    result.message = error.empty() ? L"无法创建传输目录" : error;
    return finish();
  }
  const std::wstring root = TransferDirectory();

  SYSTEMTIME now{};
  GetLocalTime(&now);
  std::wstring directory;
  // 同一秒内可能多次备份：追加序号，避免时间目录冲突
  for (int attempt = 0; attempt < 100 && directory.empty(); ++attempt) {
    wchar_t name[80]{};
    if (attempt == 0) {
      swprintf_s(name, L"backup_%04u%02u%02u_%02u%02u%02u", static_cast<unsigned>(now.wYear),
                 static_cast<unsigned>(now.wMonth), static_cast<unsigned>(now.wDay),
                 static_cast<unsigned>(now.wHour), static_cast<unsigned>(now.wMinute),
                 static_cast<unsigned>(now.wSecond));
    } else {
      swprintf_s(name, L"backup_%04u%02u%02u_%02u%02u%02u_%d", static_cast<unsigned>(now.wYear),
                 static_cast<unsigned>(now.wMonth), static_cast<unsigned>(now.wDay),
                 static_cast<unsigned>(now.wHour), static_cast<unsigned>(now.wMinute),
                 static_cast<unsigned>(now.wSecond), attempt);
    }
    const std::wstring candidate = root + L"\\" + name;
    if (CreateDirectoryW(candidate.c_str(), nullptr) != FALSE) {
      directory = candidate;
      break;
    }
    if (GetLastError() != ERROR_ALREADY_EXISTS) {
      break;
    }
  }
  if (directory.empty()) {
    result.code = "E_IO";
    result.message = L"无法创建备份目录";
    return finish();
  }
  result.directory = directory;

  const std::wstring archive_name = ArchiveBaseName(result.source_name) + L".rdbak";
  const std::wstring archive_path = directory + L"\\" + archive_name;
  const std::wstring part_path = archive_path + L".part";
  std::vector<std::string> failed;
  std::uint32_t written = 0;
  if (!rdp::backup::WriteBackupZip(part_path, collect.files, &failed, &written, &error)) {
    DeleteFileW(part_path.c_str());
    DeleteDirectoryRecursive(directory);
    result.code = "E_IO";
    result.message = error.empty() ? L"写入备份包失败" : error;
    return finish();
  }
  if (!collect.files.empty() && written == 0) {
    DeleteFileW(part_path.c_str());
    DeleteDirectoryRecursive(directory);
    result.code = "E_IO";
    result.message = L"所有文件读取失败";
    return finish();
  }
  if (MoveFileExW(part_path.c_str(), archive_path.c_str(), MOVEFILE_REPLACE_EXISTING) == FALSE) {
    DeleteFileW(part_path.c_str());
    DeleteDirectoryRecursive(directory);
    result.code = "E_IO";
    result.message = L"无法完成备份包写入";
    return finish();
  }

  if (!rdp::crypto::Sha256FileHex(archive_path, &result.sha256, &error)) {
    DeleteDirectoryRecursive(directory);
    result.code = "E_IO";
    result.message = error.empty() ? L"计算备份校验值失败" : error;
    return finish();
  }

  result.size = FileSize(archive_path);
  result.files = written;
  result.partial = std::move(failed);
  result.bundle_relative = Utf8FromWide(FileNameOf(directory) + L"/" + archive_name);
  result.ok = true;
  result.code = result.partial.empty() ? "OK" : "E_PARTIAL";
  result.message = result.partial.empty()
                       ? L"备份完成"
                       : L"备份部分完成：" + std::to_wstring(result.partial.size()) +
                             L" 个文件读取失败";
  return finish();
}

}  // namespace rdp::server
