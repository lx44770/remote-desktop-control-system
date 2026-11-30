#pragma once

#include <atomic>
#include <cstdint>
#include <string>

namespace rdp::server {

struct DownloadResult {
  bool ok = false;
  std::string code;
  std::string message;
  std::string path;  // UTF-8 绝对路径
  std::uint64_t size = 0;
  std::string sha256;
  std::uint64_t elapsed_ms = 0;
};

// 下载到 %TEMP%\rdp_tools；dest 为空时取 URL 文件名，否则按工具目录内相对路径解析
DownloadResult DownloadToTools(const std::string& url, const std::string& expected_sha256,
                               const std::wstring& dest,
                               const std::atomic<bool>* cancel = nullptr);

}  // namespace rdp::server
