#pragma once

#include <cstddef>
#include <string>

namespace rdp::crypto {

std::string Sha256Hex(const void* data, std::size_t size);
std::string Sha256Hex(const std::string& data);
bool Sha256FileHex(const std::wstring& path, std::string* hex, std::wstring* error);

// 当前用户范围 DPAPI；失败时不返回明文回退
bool DpapiProtect(const std::string& plaintext, std::string* blob, std::wstring* error);
bool DpapiUnprotect(const std::string& blob, std::string* plaintext, std::wstring* error);

}  // namespace rdp::crypto
