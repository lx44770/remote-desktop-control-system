#include "common/crypto.h"

#include <windows.h>
#include <bcrypt.h>
#include <dpapi.h>

#include <cstdio>
#include <vector>

namespace rdp::crypto {
namespace {

constexpr char kEntropy[] = "RemoteDesktopR2";

std::wstring FormatWinError(const wchar_t* prefix, DWORD code) {
  wchar_t buffer[160]{};
  swprintf_s(buffer, L"%s (0x%08lX)", prefix, static_cast<unsigned long>(code));
  return buffer;
}

bool HashBuffer(const void* data, std::size_t size, unsigned char* digest,
                std::wstring* error) {
  BCRYPT_ALG_HANDLE algorithm = nullptr;
  BCRYPT_HASH_HANDLE hash = nullptr;
  std::vector<unsigned char> object;
  bool ok = false;

  do {
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) {
      if (error != nullptr) {
        *error = L"SHA256 算法不可用";
      }
      break;
    }
    DWORD object_size = 0;
    DWORD result_size = 0;
    if (BCryptGetProperty(algorithm, BCRYPT_OBJECT_LENGTH,
                          reinterpret_cast<PUCHAR>(&object_size), sizeof(object_size),
                          &result_size, 0) != 0) {
      if (error != nullptr) {
        *error = L"SHA256 参数读取失败";
      }
      break;
    }
    object.resize(object_size);
    if (BCryptCreateHash(algorithm, &hash, object.data(), object_size, nullptr, 0, 0) != 0) {
      if (error != nullptr) {
        *error = L"SHA256 初始化失败";
      }
      break;
    }
    if (size > 0 &&
        BCryptHashData(hash, const_cast<PUCHAR>(static_cast<const unsigned char*>(data)),
                       static_cast<ULONG>(size), 0) != 0) {
      if (error != nullptr) {
        *error = L"SHA256 计算失败";
      }
      break;
    }
    if (BCryptFinishHash(hash, digest, 32, 0) != 0) {
      if (error != nullptr) {
        *error = L"SHA256 计算失败";
      }
      break;
    }
    ok = true;
  } while (false);

  if (hash != nullptr) {
    BCryptDestroyHash(hash);
  }
  if (algorithm != nullptr) {
    BCryptCloseAlgorithmProvider(algorithm, 0);
  }
  return ok;
}

std::string HexEncode(const unsigned char* data, std::size_t size) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string result;
  result.reserve(size * 2);
  for (std::size_t index = 0; index < size; ++index) {
    result.push_back(kHex[data[index] >> 4]);
    result.push_back(kHex[data[index] & 0x0F]);
  }
  return result;
}

}  // namespace

std::string Sha256Hex(const void* data, std::size_t size) {
  unsigned char digest[32]{};
  if (!HashBuffer(data, size, digest, nullptr)) {
    return {};
  }
  return HexEncode(digest, sizeof(digest));
}

std::string Sha256Hex(const std::string& data) {
  return Sha256Hex(data.data(), data.size());
}

bool Sha256FileHex(const std::wstring& path, std::string* hex, std::wstring* error) {
  if (hex == nullptr) {
    return false;
  }
  HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    if (error != nullptr) {
      *error = FormatWinError(L"打开文件失败", GetLastError());
    }
    return false;
  }

  BCRYPT_ALG_HANDLE algorithm = nullptr;
  BCRYPT_HASH_HANDLE hash = nullptr;
  std::vector<unsigned char> object;
  bool ok = false;
  unsigned char digest[32]{};
  std::vector<unsigned char> buffer(64 * 1024);

  do {
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) {
      if (error != nullptr) {
        *error = L"SHA256 算法不可用";
      }
      break;
    }
    DWORD object_size = 0;
    DWORD result_size = 0;
    if (BCryptGetProperty(algorithm, BCRYPT_OBJECT_LENGTH,
                          reinterpret_cast<PUCHAR>(&object_size), sizeof(object_size),
                          &result_size, 0) != 0) {
      if (error != nullptr) {
        *error = L"SHA256 参数读取失败";
      }
      break;
    }
    object.resize(object_size);
    if (BCryptCreateHash(algorithm, &hash, object.data(), object_size, nullptr, 0, 0) != 0) {
      if (error != nullptr) {
        *error = L"SHA256 初始化失败";
      }
      break;
    }

    while (true) {
      DWORD read = 0;
      if (!ReadFile(file, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr)) {
        if (error != nullptr) {
          *error = FormatWinError(L"读取文件失败", GetLastError());
        }
        break;
      }
      if (read == 0) {
        ok = true;
        break;
      }
      if (BCryptHashData(hash, buffer.data(), read, 0) != 0) {
        if (error != nullptr) {
          *error = L"SHA256 计算失败";
        }
        break;
      }
    }
    if (!ok) {
      break;
    }
    if (BCryptFinishHash(hash, digest, 32, 0) != 0) {
      if (error != nullptr) {
        *error = L"SHA256 计算失败";
      }
      ok = false;
      break;
    }
    *hex = HexEncode(digest, sizeof(digest));
  } while (false);

  if (hash != nullptr) {
    BCryptDestroyHash(hash);
  }
  if (algorithm != nullptr) {
    BCryptCloseAlgorithmProvider(algorithm, 0);
  }
  CloseHandle(file);
  return ok;
}

bool DpapiProtect(const std::string& plaintext, std::string* blob, std::wstring* error) {
  if (blob == nullptr) {
    return false;
  }
  DATA_BLOB input{};
  input.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(plaintext.data()));
  input.cbData = static_cast<DWORD>(plaintext.size());
  DATA_BLOB entropy{};
  entropy.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(kEntropy));
  entropy.cbData = static_cast<DWORD>(sizeof(kEntropy) - 1);
  DATA_BLOB output{};
  if (!CryptProtectData(&input, L"RemoteDesktop", &entropy, nullptr, nullptr,
                        CRYPTPROTECT_UI_FORBIDDEN, &output)) {
    if (error != nullptr) {
      *error = FormatWinError(L"DPAPI 加密失败", GetLastError());
    }
    return false;
  }
  blob->assign(reinterpret_cast<const char*>(output.pbData), output.cbData);
  LocalFree(output.pbData);
  return true;
}

bool DpapiUnprotect(const std::string& blob, std::string* plaintext, std::wstring* error) {
  if (plaintext == nullptr) {
    return false;
  }
  DATA_BLOB input{};
  input.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(blob.data()));
  input.cbData = static_cast<DWORD>(blob.size());
  DATA_BLOB entropy{};
  entropy.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(kEntropy));
  entropy.cbData = static_cast<DWORD>(sizeof(kEntropy) - 1);
  DATA_BLOB output{};
  if (!CryptUnprotectData(&input, nullptr, &entropy, nullptr, nullptr,
                          CRYPTPROTECT_UI_FORBIDDEN, &output)) {
    if (error != nullptr) {
      *error = FormatWinError(L"DPAPI 解密失败", GetLastError());
    }
    return false;
  }
  plaintext->assign(reinterpret_cast<const char*>(output.pbData), output.cbData);
  LocalFree(output.pbData);
  return true;
}

}  // namespace rdp::crypto
