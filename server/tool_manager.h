#pragma once

#include <cstdint>
#include <string>

namespace rdp::server {

std::wstring ToolsDirectory();
bool EnsureToolsDirectory(std::wstring* error);

// R3 传输目录：%TEMP%\rdp_transfer
std::wstring TransferDirectory();
bool EnsureTransferDirectory(std::wstring* error);

// 相对路径按工具目录解析；拒绝绝对路径越界、UNC、ADS 与 ..
bool ResolveToolPath(const std::wstring& input, std::wstring* canonical, std::wstring* error);
bool IsPathInsideTools(const std::wstring& canonical);

// 取回文件：仅允许 rdp_tools / rdp_transfer 及其子目录；返回规范化路径
bool ResolveRetrievePath(const std::wstring& input, std::wstring* canonical,
                         std::wstring* error);

// 从 URL 路径或用户输入生成安全的单段文件名
std::wstring SanitizeFileName(const std::wstring& name);

bool RecordVerifiedFile(const std::wstring& canonical_path, const std::string& sha256,
                        std::wstring* error);
bool LoadVerifiedHash(const std::wstring& canonical_path, std::string* sha256);

// 仅执行工具目录内且校验记录匹配的文件
bool ExecTool(const std::wstring& path, std::uint32_t* pid, std::string* error_code,
              std::wstring* error_message);

// 审计日志：不含密钥、DPAPI 密文与完整 URL；elapsed_ms 仅传输类记录使用（0 也会记录）
constexpr std::uint64_t kAuditNoElapsed = ~static_cast<std::uint64_t>(0);
void AppendAudit(const std::string& cmd, const std::string& result, const std::wstring& file,
                 std::uint64_t size, std::uint32_t pid,
                 std::uint64_t elapsed_ms = kAuditNoElapsed);

}  // namespace rdp::server
