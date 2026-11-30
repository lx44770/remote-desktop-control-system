#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace rdp::server {

struct ShellResult {
  bool ok = false;
  std::string code;     // OK / E_TIMEOUT / E_EXEC
  std::string message;  // 失败提示（UTF-8）
  int exit_code = 0;
  std::string output_b64;  // UTF-8 文本的 base64
  bool truncated = false;
  std::uint64_t elapsed_ms = 0;
};

// 执行固定命令行：无窗口、合并 stdout/stderr、超时终止、输出截断
ShellResult RunShellCommand(const std::wstring& command_line, std::uint32_t timeout_ms,
                            std::size_t output_cap);

}  // namespace rdp::server
