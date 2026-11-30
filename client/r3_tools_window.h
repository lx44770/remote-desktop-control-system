#pragma once

#include <windows.h>

#include <functional>
#include <string>
#include <vector>

namespace rdp::client {

struct ToolsCallbacks {
  std::function<void(const std::wstring& local_path)> upload;
  std::function<void(const std::wstring& remote_path, const std::wstring& local_path)> download;
  std::function<void(int cmd_id, const std::wstring& target)> shell;
  std::function<void()> cancel;
  // R4 运维辅助
  std::function<void(int port)> debug_prepare;
  std::function<void()> debug_stop;
  std::function<void()> snapshot;
  std::function<void()> open_snapshot;
  std::function<void()> copy_summary;
  // type: 0 = 白名单命令（cmd_id+target），1 = 已下发工具（path）
  std::function<void(int type, int cmd_id, const std::wstring& target_or_path)> execute_action;
  // R5 备份上传与显示器
  std::function<void(const std::wstring& source_dir, const std::wstring& save_dir)> backup;
  std::function<void()> backup_cancel;
  std::function<void(int index)> monitor_select;
  std::function<void()> monitor_refresh;
};

HWND CreateToolsWindow(HWND owner, ToolsCallbacks callbacks);
void UpdateTransferProgress(HWND hwnd, const std::wstring& text, int percent);
void UpdateTransferResult(HWND hwnd, bool ok, const std::wstring& text);
void UpdateShellPending(HWND hwnd, const std::wstring& text);
// status 为空时按 ok 显示“命令完成/命令失败”
void UpdateShellResult(HWND hwnd, bool ok, const std::wstring& text,
                       const std::wstring& status = std::wstring());
void UpdateDebugStatus(HWND hwnd, const std::wstring& text, bool warning);
void UpdateSnapshotStatus(HWND hwnd, const std::wstring& text, bool warning);
// 快照就绪后才允许“打开快照目录/复制摘要/执行建议动作”
void SetSnapshotActionsEnabled(HWND hwnd, bool enabled);
// 建议动作对话框的工具路径预填（最近一次下发成功的工具）
void UpdateLastToolPath(HWND hwnd, const std::wstring& path);
// R5：备份状态与忙碌态（打包/回传期间禁用开始、启用取消）
void UpdateBackupStatus(HWND hwnd, const std::wstring& text, bool warning);
void SetBackupBusy(HWND hwnd, bool busy);
// R5：显示器下拉列表与状态
void SetMonitorList(HWND hwnd, const std::vector<std::wstring>& items, int selected);
void UpdateMonitorStatus(HWND hwnd, const std::wstring& text, bool warning);

}  // namespace rdp::client
