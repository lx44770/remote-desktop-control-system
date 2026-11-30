#include "downloader.h"

#include "common/crypto.h"
#include "tool_manager.h"

#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <chrono>
#include <cwctype>
#include <filesystem>
#include <vector>

namespace rdp::server {
namespace {

constexpr std::uint64_t kMaxFileBytes = 100ull * 1024ull * 1024ull;
constexpr std::uint64_t kTimeoutMs = 60000;

std::wstring WideFromUtf8(const std::string& text) {
  if (text.empty()) {
    return {};
  }
  const int size = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                                       nullptr, 0);
  if (size <= 0) {
    return {};
  }
  std::wstring result(static_cast<std::size_t>(size), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), result.data(), size);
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

std::string LowerAscii(std::string text) {
  for (char& c : text) {
    if (c >= 'A' && c <= 'Z') {
      c = static_cast<char>(c - 'A' + 'a');
    }
  }
  return text;
}

bool IsHex64(const std::string& text) {
  if (text.size() != 64) {
    return false;
  }
  for (const char c : text) {
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) {
      return false;
    }
  }
  return true;
}

DownloadResult Fail(const char* code, const wchar_t* message) {
  DownloadResult result;
  result.code = code;
  result.message = Utf8FromWide(message);
  return result;
}

struct WinHttpHandles {
  HINTERNET session = nullptr;
  HINTERNET connect = nullptr;
  HINTERNET request = nullptr;
  ~WinHttpHandles() {
    if (request != nullptr) {
      WinHttpCloseHandle(request);
    }
    if (connect != nullptr) {
      WinHttpCloseHandle(connect);
    }
    if (session != nullptr) {
      WinHttpCloseHandle(session);
    }
  }
};

}  // namespace

DownloadResult DownloadToTools(const std::string& url, const std::string& expected_sha256,
                               const std::wstring& dest, const std::atomic<bool>* cancel) {
  const auto start = std::chrono::steady_clock::now();
  if (url.empty() || url.size() > 2048) {
    return Fail("E_URL", L"URL 为空或超过 2048 字节");
  }
  if (!IsHex64(expected_sha256)) {
    return Fail("E_ARG", L"SHA256 必须是 64 位十六进制");
  }
  std::wstring error;
  if (!EnsureToolsDirectory(&error)) {
    return Fail("E_IO", error.c_str());
  }

  const std::wstring wide_url = WideFromUtf8(url);
  URL_COMPONENTS components{};
  components.dwStructSize = sizeof(components);
  components.dwSchemeLength = static_cast<DWORD>(-1);
  components.dwHostNameLength = static_cast<DWORD>(-1);
  components.dwUrlPathLength = static_cast<DWORD>(-1);
  components.dwExtraInfoLength = static_cast<DWORD>(-1);
  if (!WinHttpCrackUrl(wide_url.c_str(), static_cast<DWORD>(wide_url.size()), 0, &components)) {
    return Fail("E_URL", L"URL 解析失败");
  }
  if (components.nScheme != INTERNET_SCHEME_HTTP && components.nScheme != INTERNET_SCHEME_HTTPS) {
    return Fail("E_URL", L"仅支持 http/https");
  }
  const std::wstring host(components.lpszHostName, components.dwHostNameLength);
  if (host.empty()) {
    return Fail("E_URL", L"URL 缺少主机名");
  }
  std::wstring target_path(components.lpszUrlPath, components.dwUrlPathLength);
  if (target_path.empty()) {
    target_path = L"/";
  }
  if (components.lpszExtraInfo != nullptr && components.dwExtraInfoLength > 0) {
    target_path.append(components.lpszExtraInfo, components.dwExtraInfoLength);
  }

  std::wstring file_name;
  if (dest.empty()) {
    std::wstring url_path(components.lpszUrlPath, components.dwUrlPathLength);
    file_name = SanitizeFileName(url_path);
  }

  std::wstring target;
  if (dest.empty()) {
    target = ToolsDirectory() + L"\\" + file_name;
  } else if (!ResolveToolPath(dest, &target, &error)) {
    return Fail("E_ARG", error.c_str());
  }
  std::error_code ec;
  std::filesystem::create_directories(std::filesystem::path(target).parent_path(), ec);
  if (file_name.empty()) {
    const std::size_t slash = target.find_last_of(L"\\/");
    file_name = slash == std::wstring::npos ? target : target.substr(slash + 1);
  }
  const std::wstring part_path = target + L".part";

  WinHttpHandles handles;
  handles.session = WinHttpOpen(L"RemoteDesktop/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  if (handles.session == nullptr) {
    return Fail("E_NET", L"初始化 WinHTTP 失败");
  }
  DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_1 |
                    WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
  WinHttpSetOption(handles.session, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols,
                   sizeof(protocols));
  WinHttpSetTimeouts(handles.session, 15000, 15000, 15000, 15000);

  handles.connect = WinHttpConnect(handles.session, host.c_str(), components.nPort, 0);
  if (handles.connect == nullptr) {
    return Fail("E_NET", L"连接下载主机失败");
  }
  handles.request = WinHttpOpenRequest(
      handles.connect, L"GET", target_path.c_str(), nullptr, WINHTTP_NO_REFERER,
      WINHTTP_DEFAULT_ACCEPT_TYPES,
      components.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
  if (handles.request == nullptr) {
    return Fail("E_NET", L"创建下载请求失败");
  }
  if (!WinHttpSendRequest(handles.request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                          WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
      !WinHttpReceiveResponse(handles.request, nullptr)) {
    return Fail("E_NET", L"下载请求失败或超时");
  }

  DWORD status = 0;
  DWORD status_size = sizeof(status);
  if (!WinHttpQueryHeaders(handles.request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                           WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size,
                           WINHTTP_NO_HEADER_INDEX)) {
    return Fail("E_NET", L"读取 HTTP 状态失败");
  }
  if (status != 200) {
    return Fail("E_HTTP", L"服务器返回非 200 状态");
  }

  DWORD content_length = 0;
  DWORD length_size = sizeof(content_length);
  if (WinHttpQueryHeaders(handles.request,
                          WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER,
                          WINHTTP_HEADER_NAME_BY_INDEX, &content_length, &length_size,
                          WINHTTP_NO_HEADER_INDEX) &&
      content_length > kMaxFileBytes) {
    return Fail("E_TOOBIG", L"文件超过 100 MB");
  }

  HANDLE file = CreateFileW(part_path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return Fail("E_IO", L"创建临时文件失败");
  }

  std::uint64_t total = 0;
  bool failed = false;
  DownloadResult result;
  std::vector<char> buffer(64 * 1024);
  while (!failed) {
    if (cancel != nullptr && cancel->load()) {
      result = Fail("E_CANCELLED", L"下载已取消");
      failed = true;
      break;
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - start)
                             .count();
    if (elapsed > static_cast<long long>(kTimeoutMs)) {
      result = Fail("E_NET", L"下载超时（60 秒）");
      failed = true;
      break;
    }

    DWORD available = 0;
    if (!WinHttpQueryDataAvailable(handles.request, &available)) {
      result = Fail("E_NET", L"读取下载数据失败");
      failed = true;
      break;
    }
    if (available == 0) {
      break;
    }
    const DWORD chunk = std::min<DWORD>(available, static_cast<DWORD>(buffer.size()));
    DWORD read = 0;
    if (!WinHttpReadData(handles.request, buffer.data(), chunk, &read)) {
      result = Fail("E_NET", L"读取下载数据失败");
      failed = true;
      break;
    }
    if (read == 0) {
      break;
    }
    total += read;
    if (total > kMaxFileBytes) {
      result = Fail("E_TOOBIG", L"文件超过 100 MB");
      failed = true;
      break;
    }
    DWORD written = 0;
    if (!WriteFile(file, buffer.data(), read, &written, nullptr) || written != read) {
      result = Fail("E_IO", L"写入文件失败");
      failed = true;
      break;
    }
  }
  CloseHandle(file);

  if (failed) {
    DeleteFileW(part_path.c_str());
    AppendAudit("download", result.code, file_name, 0, 0);
    return result;
  }

  std::string actual;
  if (!rdp::crypto::Sha256FileHex(part_path, &actual, &error)) {
    DeleteFileW(part_path.c_str());
    result = Fail("E_IO", error.c_str());
    AppendAudit("download", result.code, file_name, 0, 0);
    return result;
  }
  if (LowerAscii(actual) != LowerAscii(expected_sha256)) {
    DeleteFileW(part_path.c_str());
    result = Fail("E_HASH", L"SHA256 校验失败，文件已删除");
    AppendAudit("download", result.code, file_name, 0, 0);
    return result;
  }
  if (!MoveFileExW(part_path.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING)) {
    DeleteFileW(part_path.c_str());
    result = Fail("E_IO", L"保存下载文件失败");
    AppendAudit("download", result.code, file_name, 0, 0);
    return result;
  }
  if (!RecordVerifiedFile(target, actual, &error)) {
    // 校验记录失败不影响文件存在，但阻止执行
    result = Fail("E_IO", error.c_str());
    AppendAudit("download", result.code, file_name, total, 0);
    return result;
  }

  result.ok = true;
  result.code = "OK";
  result.message = "下载完成";
  result.path = Utf8FromWide(target);
  result.size = total;
  result.sha256 = actual;
  result.elapsed_ms = static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                                                            start)
          .count());
  AppendAudit("download", "OK", file_name, total, 0);
  return result;
}

}  // namespace rdp::server
