#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace rdp::backup {

// R5 指令名
constexpr const char* kCmdBackupPrepare = "backup_prepare";

// 备份包限制：单文件 100 MB、总量 98 MB（为 zip 头预留）、最多 5000 个文件
constexpr std::uint64_t kFileMaxBytes = 100ull * 1024 * 1024;
constexpr std::uint64_t kTotalMaxBytes = 98ull * 1024 * 1024;
constexpr std::uint32_t kMaxFiles = 5000;
constexpr std::size_t kEntryNameMaxBytes = 1024;
constexpr std::size_t kPathMaxChars = 32767;

struct BackupFile {
  std::string name;   // UTF-8 相对路径，'/' 分隔
  std::wstring path;  // 绝对源路径
  std::uint64_t size = 0;
};

struct BackupCollect {
  bool ok = false;
  std::string code;  // OK / E_ARG / E_NOTFOUND / E_TOOBIG / E_IO
  std::wstring message;
  std::wstring root;  // 规范化后的绝对目录（无尾斜杠）
  std::vector<BackupFile> files;
  std::uint64_t total_bytes = 0;
};

// 校验备份源目录并递归收集普通文件：
// 仅接受绝对目录；拒绝盘符根与系统关键目录（含子目录）；不跟随 reparse point；
// 超过单文件/总量/文件数上限返回 E_TOOBIG；目录不存在返回 E_NOTFOUND。
BackupCollect CollectBackupFiles(const std::wstring& input_directory);

// 将文件写入 zip（store 模式、UTF-8 名称）；读取失败的文件名加入 failed 并继续。
// 返回 false 表示创建或写入归档失败（部分文件全部失败时由调用方判定）。
bool WriteBackupZip(const std::wstring& zip_path, const std::vector<BackupFile>& files,
                    std::vector<std::string>* failed, std::uint32_t* written,
                    std::wstring* error);

// 主控保存路径：同名时追加 _1、_2…（不覆盖），最多尝试 999 次
std::wstring UniqueDestinationPath(const std::wstring& directory, const std::wstring& file_name);

}  // namespace rdp::backup
