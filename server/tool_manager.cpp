#include "tool_manager.h"

#include "common/app_config.h"
#include "common/crypto.h"

#include <windows.h>

#include <algorithm>
#include <cwctype>
#include <vector>

namespace rdp::server {
namespace {

std::wstring Trim(std::wstring text) {
  const auto not_space = [](wchar_t c) { return std::iswspace(c) == 0; };
  text.erase(text.begin(), std::find_if(text.begin(), text.end(), not_space));
  text.erase(std::find_if(text.rbegin(), text.rend(), not_space).base(), text.end());
  return text;
}

std::wstring Lower(std::wstring text) {
  std::transform(text.begin(), text.end(), text.begin(),
                 [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
  return text;
}

std::wstring WideFromAscii(const std::string& text) {
  std::wstring result;
  result.reserve(text.size());
  for (const unsigned char c : text) {
    result.push_back(static_cast<wchar_t>(c));
  }
  return result;
}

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

std::wstring Canonicalize(const std::wstring& path) {
  const DWORD needed = GetFullPathNameW(path.c_str(), 0, nullptr, nullptr);
  if (needed == 0) {
    return {};
  }
  std::wstring buffer(static_cast<std::size_t>(needed), L'\0');
  const DWORD length = GetFullPathNameW(path.c_str(), needed, buffer.data(), nullptr);
  if (length == 0) {
    return {};
  }
  buffer.resize(static_cast<std::size_t>(length));
  return buffer;
}

bool IsAbsolutePath(const std::wstring& path) {
  return (path.size() >= 2 && path[1] == L':') || (!path.empty() && path[0] == L'\\');
}

std::wstring RootPrefix() {
  return Lower(ToolsDirectory()) + L"\\";
}

std::wstring VerifiedIniPath() {
  return ToolsDirectory() + L"\\.verified.ini";
}

std::wstring VerifiedKey(const std::wstring& canonical_path) {
  return WideFromAscii(rdp::crypto::Sha256Hex(Utf8FromWide(Lower(canonical_path))));
}

bool IsReservedName(const std::wstring& stem) {
  static const wchar_t* kReserved[] = {L"con", L"prn", L"aux", L"nul", L"com1", L"com2",
                                       L"com3", L"com4", L"com5", L"com6", L"com7", L"com8",
                                       L"com9", L"lpt1", L"lpt2", L"lpt3", L"lpt4", L"lpt5",
                                       L"lpt6", L"lpt7", L"lpt8", L"lpt9"};
  const std::wstring lower = Lower(stem);
  for (const wchar_t* name : kReserved) {
    if (lower == name) {
      return true;
    }
  }
  return false;
}

std::string RelativeFileForAudit(const std::wstring& canonical_path) {
  const std::wstring root = ToolsDirectory();
  if (!root.empty() && Lower(canonical_path).rfind(Lower(root) + L"\\", 0) == 0) {
    return Utf8FromWide(canonical_path.substr(root.size() + 1));
  }
  const std::size_t slash = canonical_path.find_last_of(L"\\/");
  return Utf8FromWide(slash == std::wstring::npos ? canonical_path
                                                  : canonical_path.substr(slash + 1));
}

}  // namespace

std::wstring ToolsDirectory() {
  wchar_t temp[MAX_PATH]{};
  if (GetTempPathW(MAX_PATH, temp) == 0) {
    return {};
  }
  return std::wstring(temp) + L"rdp_tools";
}

bool EnsureToolsDirectory(std::wstring* error) {
  const std::wstring directory = ToolsDirectory();
  if (directory.empty()) {
    if (error != nullptr) {
      *error = L"无法定位临时目录";
    }
    return false;
  }
  if (CreateDirectoryW(directory.c_str(), nullptr) == FALSE) {
    const DWORD code = GetLastError();
    if (code != ERROR_ALREADY_EXISTS) {
      if (error != nullptr) {
        wchar_t buffer[160]{};
        swprintf_s(buffer, L"创建工具目录失败 (0x%08lX)",
                   static_cast<unsigned long>(code));
        *error = buffer;
      }
      return false;
    }
  }
  return true;
}

bool IsPathInsideTools(const std::wstring& canonical) {
  if (canonical.empty()) {
    return false;
  }
  return Lower(canonical).rfind(RootPrefix(), 0) == 0;
}

std::wstring TransferDirectory() {
  wchar_t temp[MAX_PATH]{};
  if (GetTempPathW(MAX_PATH, temp) == 0) {
    return {};
  }
  return std::wstring(temp) + L"rdp_transfer";
}

bool EnsureTransferDirectory(std::wstring* error) {
  const std::wstring directory = TransferDirectory();
  if (directory.empty()) {
    if (error != nullptr) {
      *error = L"无法定位临时目录";
    }
    return false;
  }
  if (CreateDirectoryW(directory.c_str(), nullptr) == FALSE) {
    const DWORD code = GetLastError();
    if (code != ERROR_ALREADY_EXISTS) {
      if (error != nullptr) {
        wchar_t buffer[160]{};
        swprintf_s(buffer, L"创建传输目录失败 (0x%08lX)",
                   static_cast<unsigned long>(code));
        *error = buffer;
      }
      return false;
    }
  }
  return true;
}

bool ResolveRetrievePath(const std::wstring& input, std::wstring* canonical,
                         std::wstring* error) {
  if (canonical == nullptr) {
    return false;
  }
  const std::wstring trimmed = Trim(input);
  if (trimmed.empty()) {
    if (error != nullptr) {
      *error = L"路径为空";
    }
    return false;
  }
  if (trimmed.size() > 240) {
    if (error != nullptr) {
      *error = L"路径过长";
    }
    return false;
  }
  if (IsAbsolutePath(trimmed) || trimmed[0] == L'/' ||
      (trimmed.size() >= 2 && trimmed[0] == L'\\' && trimmed[1] == L'\\')) {
    if (error != nullptr) {
      *error = L"仅允许受控目录内的相对路径";
    }
    return false;
  }
  if (trimmed.find(L':') != std::wstring::npos) {
    if (error != nullptr) {
      *error = L"不允许盘符或数据流";
    }
    return false;
  }
  // 拒绝 . 与 .. 路径段
  std::size_t start = 0;
  while (start <= trimmed.size()) {
    const std::size_t slash = trimmed.find_first_of(L"\\/", start);
    const std::wstring part =
        trimmed.substr(start, slash == std::wstring::npos ? std::wstring::npos : slash - start);
    if (part == L"." || part == L"..") {
      if (error != nullptr) {
        *error = L"路径不允许包含 . 或 ..";
      }
      return false;
    }
    if (slash == std::wstring::npos) {
      break;
    }
    start = slash + 1;
  }

  const std::wstring tools = ToolsDirectory();
  const std::wstring transfer = TransferDirectory();
  if (tools.empty() || transfer.empty()) {
    if (error != nullptr) {
      *error = L"无法定位受控目录";
    }
    return false;
  }

  const std::wstring roots[] = {tools, transfer};
  for (const auto& root : roots) {
    const std::wstring candidate = Canonicalize(root + L"\\" + trimmed);
    if (candidate.empty()) {
      continue;
    }
    const std::wstring lower = Lower(candidate);
    if (lower.rfind(Lower(root) + L"\\", 0) != 0) {
      continue;
    }
    const DWORD attributes = GetFileAttributesW(candidate.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
      continue;
    }
    *canonical = candidate;
    return true;
  }
  if (error != nullptr) {
    *error = L"文件不存在";
  }
  return false;
}

bool ResolveToolPath(const std::wstring& input, std::wstring* canonical, std::wstring* error) {
  if (canonical == nullptr) {
    return false;
  }
  const std::wstring trimmed = Trim(input);
  if (trimmed.empty()) {
    if (error != nullptr) {
      *error = L"路径为空";
    }
    return false;
  }
  if (trimmed.size() >= 2 && trimmed[0] == L'\\' && trimmed[1] == L'\\') {
    if (error != nullptr) {
      *error = L"不允许 UNC 路径";
    }
    return false;
  }
  for (std::size_t index = 2; index < trimmed.size(); ++index) {
    if (trimmed[index] == L':') {
      if (error != nullptr) {
        *error = L"不允许备用数据流";
      }
      return false;
    }
  }

  const std::wstring tools = ToolsDirectory();
  if (tools.empty()) {
    if (error != nullptr) {
      *error = L"无法定位工具目录";
    }
    return false;
  }
  const std::wstring candidate =
      IsAbsolutePath(trimmed) ? trimmed : tools + L"\\" + trimmed;
  const std::wstring resolved = Canonicalize(candidate);
  if (resolved.empty()) {
    if (error != nullptr) {
      *error = L"路径无法规范化";
    }
    return false;
  }
  if (Lower(resolved) == Lower(tools) || !IsPathInsideTools(resolved)) {
    if (error != nullptr) {
      *error = L"路径超出工具目录";
    }
    return false;
  }
  *canonical = resolved;
  return true;
}

std::wstring SanitizeFileName(const std::wstring& name) {
  std::wstring base = name;
  const std::size_t slash = base.find_last_of(L"\\/");
  if (slash != std::wstring::npos) {
    base = base.substr(slash + 1);
  }
  const std::size_t query = base.find_first_of(L"?#");
  if (query != std::wstring::npos) {
    base.resize(query);
  }

  std::wstring result;
  result.reserve(base.size());
  for (const wchar_t c : base) {
    if ((c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') ||
        c == L'.' || c == L'_' || c == L'-') {
      result.push_back(c);
    } else {
      result.push_back(L'_');
    }
  }
  if (result.size() > 64) {
    result.resize(64);
  }
  if (result.empty() || result == L"." || result == L"..") {
    result = L"download.bin";
  }

  const std::size_t dot = result.find(L'.');
  const std::wstring stem = dot == std::wstring::npos ? result : result.substr(0, dot);
  if (IsReservedName(stem)) {
    result = L"_" + result;
  }
  return result;
}

bool RecordVerifiedFile(const std::wstring& canonical_path, const std::string& sha256,
                        std::wstring* error) {
  if (!EnsureToolsDirectory(error)) {
    return false;
  }
  const std::wstring key = VerifiedKey(canonical_path);
  const std::wstring value = WideFromAscii(sha256);
  if (WritePrivateProfileStringW(L"files", key.c_str(), value.c_str(),
                                 VerifiedIniPath().c_str()) == FALSE) {
    if (error != nullptr) {
      *error = L"写入校验记录失败";
    }
    return false;
  }
  return true;
}

bool LoadVerifiedHash(const std::wstring& canonical_path, std::string* sha256) {
  if (sha256 == nullptr) {
    return false;
  }
  wchar_t buffer[128]{};
  const std::wstring key = VerifiedKey(canonical_path);
  GetPrivateProfileStringW(L"files", key.c_str(), L"", buffer, 128,
                           VerifiedIniPath().c_str());
  sha256->clear();
  for (const wchar_t* p = buffer; *p != L'\0'; ++p) {
    if (*p > 0x7F) {
      return false;
    }
    sha256->push_back(static_cast<char>(*p));
  }
  return !sha256->empty();
}

bool ExecTool(const std::wstring& path, std::uint32_t* pid, std::string* error_code,
              std::wstring* error_message) {
  auto fail = [&](const char* code, const wchar_t* message) {
    if (error_code != nullptr) {
      *error_code = code;
    }
    if (error_message != nullptr) {
      *error_message = message;
    }
    return false;
  };

  std::wstring canonical;
  std::wstring resolve_error;
  if (!ResolveToolPath(path, &canonical, &resolve_error)) {
    return fail("E_PATH", resolve_error.c_str());
  }

  std::string verified;
  if (!LoadVerifiedHash(canonical, &verified)) {
    return fail("E_NOTVERIFIED", L"文件没有校验记录，请先下发");
  }
  std::string actual;
  if (!rdp::crypto::Sha256FileHex(canonical, &actual, nullptr)) {
    return fail("E_IO", L"读取文件失败");
  }
  if (Lower(WideFromAscii(actual)) != Lower(WideFromAscii(verified))) {
    return fail("E_NOTVERIFIED", L"文件校验失败，拒绝执行");
  }

  const std::size_t slash = canonical.find_last_of(L"\\/");
  const std::wstring workdir =
      slash == std::wstring::npos ? ToolsDirectory() : canonical.substr(0, slash);

  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process{};
  if (!CreateProcessW(canonical.c_str(), nullptr, nullptr, nullptr, FALSE,
                      CREATE_NEW_PROCESS_GROUP, nullptr, workdir.c_str(), &startup, &process)) {
    if (error_message != nullptr) {
      wchar_t buffer[160]{};
      swprintf_s(buffer, L"启动进程失败 (0x%08lX)", static_cast<unsigned long>(GetLastError()));
      *error_message = buffer;
    }
    if (error_code != nullptr) {
      *error_code = "E_EXEC";
    }
    return false;
  }
  if (pid != nullptr) {
    *pid = process.dwProcessId;
  }
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);
  return true;
}

void AppendAudit(const std::string& cmd, const std::string& result, const std::wstring& file,
                 std::uint64_t size, std::uint32_t pid, std::uint64_t elapsed_ms) {
  std::wstring directory = rdp::config::ConfigDirectory();
  if (directory.empty()) {
    return;
  }
  CreateDirectoryW(directory.c_str(), nullptr);

  SYSTEMTIME now{};
  GetLocalTime(&now);
  wchar_t line[512]{};
  swprintf_s(line, L"%04u-%02u-%02u %02u:%02u:%02u | %hs | %hs",
             static_cast<unsigned int>(now.wYear), static_cast<unsigned int>(now.wMonth),
             static_cast<unsigned int>(now.wDay), static_cast<unsigned int>(now.wHour),
             static_cast<unsigned int>(now.wMinute), static_cast<unsigned int>(now.wSecond),
             cmd.c_str(), result.c_str());

  std::wstring full = line;
  if (!file.empty()) {
    full += L" | file=" + file;
  }
  if (size > 0) {
    full += L" | size=" + std::to_wstring(size);
  }
  if (pid > 0) {
    full += L" | pid=" + std::to_wstring(pid);
  }
  if (elapsed_ms != kAuditNoElapsed) {
    full += L" | elapsed_ms=" + std::to_wstring(elapsed_ms);
  }
  full += L"\r\n";

  const std::string utf8 = Utf8FromWide(full);
  HANDLE log = CreateFileW((directory + L"\\audit.log").c_str(), FILE_APPEND_DATA,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
  if (log == INVALID_HANDLE_VALUE) {
    return;
  }
  DWORD written = 0;
  WriteFile(log, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
  CloseHandle(log);
}

}  // namespace rdp::server
