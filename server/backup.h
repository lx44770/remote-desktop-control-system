#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace rdp::server {

struct BackupResult {
  bool ok = false;
  std::string code;  // OK / E_PARTIAL / E_ARG / E_NOTFOUND / E_TOOBIG / E_IO
  std::wstring message;
  std::wstring source_name;     // 被控目录名（审计用，不含完整路径）
  std::wstring directory;       // rdp_transfer\backup_<ts>
  std::string bundle_relative;  // backup_<ts>/<目录名>.rdbak
  std::string dir_name;         // 被控目录名（UTF-8）
  std::uint64_t size = 0;
  std::string sha256;
  std::uint32_t files = 0;      // 实际打包文件数
  std::uint32_t requested = 0;  // 收集到的文件数
  std::vector<std::string> partial;
  std::uint64_t elapsed_ms = 0;
};

// 备份打包：校验目录 → 递归收集 → zip(store) 写入 .part → 重命名 → SHA256
BackupResult PrepareBackup(const std::wstring& input_directory);

// 删除 rdp_transfer\backup_* 中超过 keep_ms 的目录
void CleanupOldBackups(std::uint64_t keep_ms = 24ull * 60 * 60 * 1000);

}  // namespace rdp::server
