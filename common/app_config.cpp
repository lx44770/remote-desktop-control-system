#include "common/app_config.h"

#include "common/channel_codec.h"
#include "common/crypto.h"

#include <windows.h>

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>

namespace rdp::config {
namespace {

// 临时诊断日志；正式实现移除
void CfgLog(const char* format, ...) {
  wchar_t enabled[8]{};
  if (GetEnvironmentVariableW(L"RDP_DIAG_LOG", enabled, 8) == 0) {
    return;
  }
  char buffer[512]{};
  va_list args;
  va_start(args, format);
  vsnprintf(buffer, sizeof(buffer), format, args);
  va_end(args);
  strcat_s(buffer, sizeof(buffer), "\r\n");

  wchar_t temp[MAX_PATH]{};
  if (GetTempPathW(MAX_PATH, temp) == 0) {
    return;
  }
  const std::wstring path = std::wstring(temp) + L"rdp_r2_poc\\config.log";
  HANDLE file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr,
                            OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return;
  }
  DWORD written = 0;
  WriteFile(file, buffer, static_cast<DWORD>(strlen(buffer)), &written, nullptr);
  CloseHandle(file);
}

constexpr wchar_t kDirectoryName[] = L"RemoteDesktop";
constexpr wchar_t kServerFileName[] = L"server.ini";
constexpr wchar_t kClientFileName[] = L"client.ini";

bool EnsureDirectory(const std::wstring& path, std::wstring* error) {
  if (path.empty()) {
    if (error != nullptr) {
      *error = L"无法定位配置目录";
    }
    return false;
  }
  if (CreateDirectoryW(path.c_str(), nullptr) == FALSE) {
    const DWORD code = GetLastError();
    if (code != ERROR_ALREADY_EXISTS) {
      if (error != nullptr) {
        wchar_t buffer[160]{};
        swprintf_s(buffer, L"创建配置目录失败 (0x%08lX)",
                   static_cast<unsigned long>(code));
        *error = buffer;
      }
      return false;
    }
  }
  return true;
}

std::wstring ReadIniString(const std::wstring& path, const wchar_t* section,
                           const wchar_t* key) {
  wchar_t buffer[4096]{};
  GetPrivateProfileStringW(section, key, L"", buffer, 4096, path.c_str());
  return buffer;
}

bool WriteIniString(const std::wstring& path, const wchar_t* section, const wchar_t* key,
                    const std::wstring& value) {
  return WritePrivateProfileStringW(section, key, value.c_str(), path.c_str()) != FALSE;
}

bool FileExists(const std::wstring& path) {
  const DWORD attributes = GetFileAttributesW(path.c_str());
  return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool EncryptKey(const std::wstring& key, std::wstring* encoded, std::wstring* error) {
  encoded->clear();
  if (key.empty()) {
    return true;
  }
  const std::string utf8 = [&key]() {
    const int size = WideCharToMultiByte(CP_UTF8, 0, key.c_str(), static_cast<int>(key.size()),
                                         nullptr, 0, nullptr, nullptr);
    if (size <= 0) {
      return std::string();
    }
    std::string result(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, key.c_str(), static_cast<int>(key.size()), result.data(), size,
                        nullptr, nullptr);
    return result;
  }();
  std::string blob;
  if (!rdp::crypto::DpapiProtect(utf8, &blob, error)) {
    return false;
  }
  const std::string encoded_ascii = rdp::channel::Base64Encode(blob);
  encoded->clear();
  encoded->reserve(encoded_ascii.size());
  for (const char c : encoded_ascii) {
    encoded->push_back(static_cast<wchar_t>(static_cast<unsigned char>(c)));
  }
  CfgLog("EncryptKey ok blob=%zu encoded=%zu", blob.size(), encoded->size());
  return true;
}

bool DecryptKey(const std::wstring& encoded, std::wstring* key, std::wstring* error) {
  key->clear();
  CfgLog("DecryptKey encoded_len=%zu", encoded.size());
  if (encoded.empty()) {
    return true;
  }
  std::string text;
  text.reserve(encoded.size());
  for (const wchar_t c : encoded) {
    if (c < 0 || c > 0x7F) {
      if (error != nullptr) {
        *error = L"密钥配置损坏，请重新输入";
      }
      return false;
    }
    text.push_back(static_cast<char>(c));
  }
  std::string blob;
  if (!rdp::channel::Base64Decode(text, &blob)) {
    if (error != nullptr) {
      *error = L"密钥配置损坏，请重新输入";
    }
    return false;
  }
  std::string utf8;
  if (!rdp::crypto::DpapiUnprotect(blob, &utf8, error)) {
    CfgLog("DpapiUnprotect failed blob=%zu", blob.size());
    if (error != nullptr) {
      *error = L"密钥解密失败，请重新输入";
    }
    return false;
  }
  CfgLog("DpapiUnprotect ok plain=%zu", utf8.size());
  if (utf8.empty()) {
    return true;
  }
  const int size = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()),
                                       nullptr, 0);
  if (size <= 0) {
    if (error != nullptr) {
      *error = L"密钥配置损坏，请重新输入";
    }
    return false;
  }
  key->resize(static_cast<std::size_t>(size));
  MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()), key->data(), size);
  return true;
}

}  // namespace

std::wstring ConfigDirectory() {
  wchar_t appdata[MAX_PATH]{};
  const DWORD length = GetEnvironmentVariableW(L"APPDATA", appdata, MAX_PATH);
  if (length == 0 || length >= MAX_PATH) {
    return {};
  }
  return std::wstring(appdata) + L"\\" + kDirectoryName;
}

std::wstring ServerConfigPath() {
  const std::wstring directory = ConfigDirectory();
  return directory.empty() ? std::wstring() : directory + L"\\" + kServerFileName;
}

std::wstring ClientConfigPath() {
  const std::wstring directory = ConfigDirectory();
  return directory.empty() ? std::wstring() : directory + L"\\" + kClientFileName;
}

bool LoadServerConfig(ServerConfig* config, std::wstring* error) {
  if (config == nullptr) {
    return false;
  }
  *config = ServerConfig{};
  const std::wstring path = ServerConfigPath();
  if (path.empty() || !FileExists(path)) {
    return false;
  }

  CfgLog("LoadServerConfig path=%ls exists=%d", path.c_str(), FileExists(path) ? 1 : 0);
  config->relay_address = ReadIniString(path, L"relay", L"address");
  config->allow_control = GetPrivateProfileIntW(L"options", L"allow_control", 0, path.c_str()) != 0;
  config->autostart = GetPrivateProfileIntW(L"options", L"autostart", 0, path.c_str()) != 0;

  std::wstring decode_error;
  if (!DecryptKey(ReadIniString(path, L"security", L"key_enc"), &config->key, &decode_error)) {
    if (error != nullptr) {
      *error = decode_error;
    }
  }
  return true;
}

bool SaveServerConfig(const ServerConfig& config, std::wstring* error) {
  const std::wstring directory = ConfigDirectory();
  if (!EnsureDirectory(directory, error)) {
    return false;
  }
  const std::wstring path = ServerConfigPath();

  WriteIniString(path, L"relay", L"address", config.relay_address);
  WriteIniString(path, L"options", L"allow_control", config.allow_control ? L"1" : L"0");
  WriteIniString(path, L"options", L"autostart", config.autostart ? L"1" : L"0");

  std::wstring encoded;
  if (!EncryptKey(config.key, &encoded, error)) {
    return false;
  }
  WriteIniString(path, L"security", L"key_enc", encoded);
  return true;
}

bool LoadClientConfig(ClientConfig* config, std::wstring* error) {
  if (config == nullptr) {
    return false;
  }
  *config = ClientConfig{};
  const std::wstring path = ClientConfigPath();
  if (path.empty() || !FileExists(path)) {
    return false;
  }

  config->relay_address = ReadIniString(path, L"relay", L"address");
  std::wstring decode_error;
  if (!DecryptKey(ReadIniString(path, L"security", L"key_enc"), &config->key, &decode_error)) {
    if (error != nullptr) {
      *error = decode_error;
    }
  }
  return true;
}

bool SaveClientConfig(const ClientConfig& config, std::wstring* error) {
  const std::wstring directory = ConfigDirectory();
  if (!EnsureDirectory(directory, error)) {
    return false;
  }
  const std::wstring path = ClientConfigPath();

  WriteIniString(path, L"relay", L"address", config.relay_address);
  std::wstring encoded;
  if (!EncryptKey(config.key, &encoded, error)) {
    return false;
  }
  WriteIniString(path, L"security", L"key_enc", encoded);
  return true;
}

}  // namespace rdp::config
