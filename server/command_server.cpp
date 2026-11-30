#include "command_server.h"

#include "common/backup_archive.h"
#include "common/crypto.h"
#include "common/monitor_info.h"
#include "common/r4_protocol.h"
#include "common/shell_commands.h"
#include "backup.h"
#include "debug_helper.h"
#include "downloader.h"
#include "shell_runner.h"
#include "tool_manager.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace rdp::server {
namespace {

// 临时诊断日志；正式实现移除
void CmdLog(const char* format, ...) {
  wchar_t enabled[8]{};
  if (GetEnvironmentVariableW(L"RDP_DIAG_LOG", enabled, 8) == 0) {
    return;
  }
  char buffer[384]{};
  va_list args;
  va_start(args, format);
  vsnprintf(buffer, sizeof(buffer), format, args);
  va_end(args);
  strcat_s(buffer, sizeof(buffer), "\r\n");

  wchar_t temp[MAX_PATH]{};
  if (GetTempPathW(MAX_PATH, temp) == 0) {
    return;
  }
  const std::wstring path = std::wstring(temp) + L"rdp_r2_poc\\command_server.log";
  HANDLE file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr,
                            OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return;
  }
  DWORD written = 0;
  WriteFile(file, buffer, static_cast<DWORD>(strlen(buffer)), &written, nullptr);
  CloseHandle(file);
}

constexpr std::size_t kMaxQueue = 4;
constexpr std::size_t kMaxPad = 16000;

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

std::wstring FileNameOf(const std::wstring& path) {
  const std::size_t slash = path.find_last_of(L"\\/");
  return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

// files 字段文本：name:size;name:size（JSON 层不支持数组）
std::string FormatFileSizes(const std::vector<SnapshotItem>& files) {
  std::string text;
  for (std::size_t i = 0; i < files.size(); ++i) {
    if (i != 0) {
      text += ';';
    }
    text += files[i].name;
    text += ':';
    text += std::to_string(files[i].size);
  }
  return text;
}

}  // namespace

CommandServer::CommandServer(HWND notify, ReplyCallback reply, ControllerQuery controller,
                             StatusProvider status, AdminQuery is_admin, BusyQuery transfer_busy)
    : notify_(notify),
      reply_(std::move(reply)),
      controller_(std::move(controller)),
      status_(std::move(status)),
      is_admin_(std::move(is_admin)),
      transfer_busy_(std::move(transfer_busy)) {}

CommandServer::~CommandServer() {
  Stop();
}

void CommandServer::Start() {
  if (started_) {
    return;
  }
  started_ = true;
  stopping_.store(false);
  cancel_.store(false);
  worker_ = std::thread([this] { RunWorker(); });
}

void CommandServer::Stop() {
  if (!started_) {
    return;
  }
  StopDebug();
  stopping_.store(true);
  cancel_.store(true);
  condition_.notify_all();
  {
    std::lock_guard<std::mutex> lock(mutex_);
    queue_.clear();
  }
  if (worker_.joinable()) {
    worker_.join();
  }
  started_ = false;
}

void CommandServer::HandleFrame(long attendee_id, const std::string& frame) {
  std::uint32_t msg_id = 0;
  std::string payload;
  std::string error;
  if (!assembler_.AddFrame(frame, &msg_id, &payload, &error)) {
    return;
  }

  rdp::command::Request request;
  std::string code;
  std::string message;
  if (!rdp::command::ParseRequest(payload, &request, &code, &message)) {
    if (reply_) {
      reply_(attendee_id, msg_id,
             rdp::command::MakeResponse(msg_id, false, code, message,
                                        rdp::json::Value::Object()));
    }
    return;
  }
  HandleRequest(attendee_id, request);
}

void CommandServer::ReplyCancelled(std::uint32_t msg_id, long attendee_id) {
  ReplyError(msg_id, attendee_id, "E_CANCELLED", "已取消提权");
}

void CommandServer::ReplyError(std::uint32_t msg_id, long attendee_id,
                               const std::string& code, const std::string& message) {
  if (reply_) {
    reply_(attendee_id, msg_id,
           rdp::command::MakeResponse(msg_id, false, code, message,
                                      rdp::json::Value::Object()));
  }
}

void CommandServer::HandleRequest(long attendee_id, const rdp::command::Request& request) {
  auto reply = [&](bool ok, const std::string& code, const std::string& message,
                   const rdp::json::Value& data) {
    if (reply_) {
      reply_(attendee_id, request.id,
             rdp::command::MakeResponse(request.id, ok, code, message, data));
    }
  };

  const long controller = controller_ ? controller_() : -1;
  CmdLog("request cmd=%s attendee=%ld controller=%ld", request.cmd.c_str(), attendee_id,
         controller);
  if (controller < 0 || controller != attendee_id) {
    // shell 失败也要带 cmd_id，主控端才能把错误显示在诊断窗口
    rdp::json::Value data = rdp::json::Value::Object();
    if (request.cmd == "shell_run") {
      const double cmd_number = request.args.GetNumber("cmd_id");
      if (std::isfinite(cmd_number)) {
        data.Set("cmd_id", rdp::json::Value(cmd_number));
      }
    }
    reply(false, "E_PERM", "仅当前控制者可以发送指令", data);
    return;
  }

  if (!rdp::command::IsKnownCommand(request.cmd)) {
    reply(false, "E_CMD", "未知指令", rdp::json::Value::Object());
    return;
  }

  if (transfer_handler_ && (request.cmd == "transfer_begin" || request.cmd == "transfer_end" ||
                            request.cmd == "transfer_cancel")) {
    transfer_handler_(attendee_id, request);
    return;
  }

  if (request.cmd == "status") {
    rdp::json::Value data =
        status_ ? status_() : rdp::json::Value::Object();
    reply(true, "OK", "", data);
    return;
  }

  if (request.cmd == "ping") {
    const rdp::json::Value* pad = request.args.Find("pad");
    if (pad != nullptr && !pad->is_null()) {
      if (!pad->is_string() || pad->AsString().size() > kMaxPad) {
        reply(false, "E_ARG", "pad 参数非法", rdp::json::Value::Object());
        return;
      }
    }
    rdp::json::Value data = rdp::json::Value::Object();
    data.Set("pong", rdp::json::Value(true));
    data.Set("server_ms", rdp::json::Value(static_cast<double>(GetTickCount64())));
    data.Set("pad_len", rdp::json::Value(static_cast<double>(
                           pad != nullptr && pad->is_string() ? pad->AsString().size() : 0)));
    reply(true, "OK", "pong", data);
    return;
  }

  if (request.cmd == "download") {
    if (transfer_busy_ && transfer_busy_()) {
      reply(false, "E_BUSY", "传输进行中，请稍后", rdp::json::Value::Object());
      return;
    }
    const std::string url = request.args.GetString("url");
    const std::string sha256 = request.args.GetString("sha256");
    const std::string dest = request.args.GetString("dest");
    if (url.empty() || url.size() > 2048 || !IsHex64(sha256)) {
      reply(false, "E_ARG", "url/sha256 参数非法", rdp::json::Value::Object());
      return;
    }
    Job job;
    job.msg_id = request.id;
    job.attendee_id = attendee_id;
    job.cmd = request.cmd;
    job.url = url;
    job.sha256 = sha256;
    job.dest = dest;
    if (!Enqueue(std::move(job))) {
      reply(false, "E_BUSY", "已有下载或执行任务", rdp::json::Value::Object());
      return;
    }
    reply(true, "E_ACCEPTED", "已受理", rdp::json::Value::Object());
    return;
  }

  if (request.cmd == "exec") {
    if (transfer_busy_ && transfer_busy_()) {
      reply(false, "E_BUSY", "传输进行中，请稍后", rdp::json::Value::Object());
      return;
    }
    const std::string path = request.args.GetString("path");
    if (path.empty() || path.size() > 260) {
      reply(false, "E_ARG", "path 参数非法", rdp::json::Value::Object());
      return;
    }
    Job job;
    job.msg_id = request.id;
    job.attendee_id = attendee_id;
    job.cmd = request.cmd;
    job.path = path;
    if (!Enqueue(std::move(job))) {
      reply(false, "E_BUSY", "已有下载或执行任务", rdp::json::Value::Object());
      return;
    }
    reply(true, "E_ACCEPTED", "已受理", rdp::json::Value::Object());
    return;
  }

  if (request.cmd == "shell_run") {
    const double cmd_number = request.args.GetNumber("cmd_id");
    if (!std::isfinite(cmd_number) || std::floor(cmd_number) != cmd_number || cmd_number < 1 ||
        cmd_number > 1000) {
      reply(false, "E_ARG", "cmd_id 参数非法", rdp::json::Value::Object());
      return;
    }
    const int shell_id = static_cast<int>(cmd_number);
    // 失败回执也带上 cmd_id，主控端才能把错误显示在诊断窗口
    rdp::json::Value echo = rdp::json::Value::Object();
    echo.Set("cmd_id", rdp::json::Value(cmd_number));
    if (transfer_busy_ && transfer_busy_()) {
      reply(false, "E_BUSY", "传输进行中，请稍后", echo);
      return;
    }
    const auto* spec = rdp::shell::Find(shell_id);
    if (spec == nullptr) {
      reply(false, "E_CMD", "未知诊断命令", echo);
      return;
    }
    const std::wstring target = WideFromUtf8(request.args.GetString("target"));
    std::wstring build_error;
    const std::wstring line = rdp::shell::BuildCommandLine(*spec, target, &build_error);
    if (line.empty()) {
      reply(false, "E_ARG", Utf8FromWide(build_error), echo);
      return;
    }
    Job job;
    job.msg_id = request.id;
    job.attendee_id = attendee_id;
    job.cmd = "shell";
    job.shell_id = shell_id;
    job.shell_target = target;
    if (!Enqueue(std::move(job))) {
      reply(false, "E_BUSY", "已有下载/执行或诊断任务", echo);
      return;
    }
    reply(true, "E_ACCEPTED", "已受理", rdp::json::Value::Object());
    return;
  }

  if (request.cmd == rdp::r4::kCmdDebugPrepare) {
    const std::uint32_t port = rdp::r4::DebugPortFromArgs(request.args);
    if (port == 0) {
      reply(false, "E_ARG", "端口需为 1024–65535 的整数", rdp::json::Value::Object());
      return;
    }
    if (transfer_busy_ && transfer_busy_()) {
      reply(false, "E_BUSY", "传输进行中，请稍后", rdp::json::Value::Object());
      return;
    }
    Job job;
    job.msg_id = request.id;
    job.attendee_id = attendee_id;
    job.cmd = "debug_prepare";
    job.debug_port = static_cast<std::uint16_t>(port);
    if (!Enqueue(std::move(job))) {
      reply(false, "E_BUSY", "已有下载/执行或诊断任务", rdp::json::Value::Object());
      return;
    }
    reply(true, "E_ACCEPTED", "正在准备远程调试", rdp::json::Value::Object());
    return;
  }

  if (request.cmd == rdp::r4::kCmdDebugStop) {
    Job job;
    job.msg_id = request.id;
    job.attendee_id = attendee_id;
    job.cmd = "debug_stop";
    if (!Enqueue(std::move(job))) {
      reply(false, "E_BUSY", "已有下载/执行或诊断任务", rdp::json::Value::Object());
      return;
    }
    reply(true, "E_ACCEPTED", "正在停止远程调试", rdp::json::Value::Object());
    return;
  }

  if (request.cmd == rdp::r4::kCmdSnapshotPrepare) {
    if (transfer_busy_ && transfer_busy_()) {
      reply(false, "E_BUSY", "传输进行中，请稍后", rdp::json::Value::Object());
      return;
    }
    Job job;
    job.msg_id = request.id;
    job.attendee_id = attendee_id;
    job.cmd = "snapshot_prepare";
    if (!Enqueue(std::move(job))) {
      reply(false, "E_BUSY", "已有下载/执行或诊断任务", rdp::json::Value::Object());
      return;
    }
    reply(true, "E_ACCEPTED", "正在采集现场快照", rdp::json::Value::Object());
    return;
  }

  if (request.cmd == rdp::monitor::kCmdMonitorList) {
    const rdp::monitor::MonitorLayout layout = rdp::monitor::QueryMonitors();
    rdp::json::Value data = rdp::json::Value::Object();
    data.Set("virtual", rdp::json::Value(rdp::monitor::EncodeRect(layout.virtual_rect)));
    data.Set("monitors", rdp::json::Value(rdp::monitor::EncodeMonitors(layout.monitors)));
    reply(true, "OK", "", data);
    return;
  }

  if (request.cmd == rdp::backup::kCmdBackupPrepare) {
    const std::string path = request.args.GetString("path");
    if (path.empty() || path.size() > 8192) {
      reply(false, "E_ARG", "备份目录参数非法", rdp::json::Value::Object());
      return;
    }
    if (transfer_busy_ && transfer_busy_()) {
      reply(false, "E_BUSY", "传输进行中，请稍后", rdp::json::Value::Object());
      return;
    }
    Job job;
    job.msg_id = request.id;
    job.attendee_id = attendee_id;
    job.cmd = "backup_prepare";
    job.path = path;
    if (!Enqueue(std::move(job))) {
      reply(false, "E_BUSY", "已有下载/执行或诊断任务", rdp::json::Value::Object());
      return;
    }
    reply(true, "E_ACCEPTED", "正在打包备份", rdp::json::Value::Object());
    return;
  }

  if (request.cmd == "elevate") {
    if (is_admin_ && is_admin_()) {
      reply(false, "E_ADMIN", "当前已是管理员", rdp::json::Value::Object());
      return;
    }
    auto* elevate = new ElevateRequest{request.id, attendee_id};
    if (notify_ == nullptr ||
        PostMessageW(notify_, kCommandElevateMessage, 0,
                     reinterpret_cast<LPARAM>(elevate)) == FALSE) {
      delete elevate;
      reply(false, "E_ELEVATE", "无法触发提权", rdp::json::Value::Object());
      return;
    }
    reply(true, "E_ELEVATING", "已触发提权，请在现场确认 UAC", rdp::json::Value::Object());
    return;
  }

  reply(false, "E_CMD", "未知指令", rdp::json::Value::Object());
}

bool CommandServer::Enqueue(Job job) {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (stopping_.load() || queue_.size() >= kMaxQueue) {
      return false;
    }
    queue_.push_back(std::move(job));
  }
  condition_.notify_one();
  return true;
}

void CommandServer::RunWorker() {
  for (;;) {
    Job job;
    {
      std::unique_lock<std::mutex> lock(mutex_);
      condition_.wait(lock, [this] { return stopping_.load() || !queue_.empty(); });
      if (queue_.empty()) {
        if (stopping_.load()) {
          return;
        }
        continue;
      }
      job = std::move(queue_.front());
      queue_.pop_front();
    }
    if (stopping_.load()) {
      return;
    }
    processing_.store(true);
    if (job.cmd == "debug_prepare") {
      SetActivity(L"准备远程调试…");
    } else if (job.cmd == "snapshot_prepare") {
      SetActivity(L"采集现场快照…");
    } else if (job.cmd == "backup_prepare") {
      SetActivity(L"备份打包中…");
    } else {
      SetActivity(std::wstring());
    }
    ProcessJob(job);
    SetActivity(std::wstring());
    processing_.store(false);
  }
}

void CommandServer::ProcessJob(const Job& job) {
  if (job.cmd == "download") {
    const DownloadResult result =
        DownloadToTools(job.url, job.sha256, WideFromUtf8(job.dest), &cancel_);
    rdp::json::Value data = rdp::json::Value::Object();
    if (result.ok) {
      data.Set("path", rdp::json::Value(result.path));
      data.Set("size", rdp::json::Value(static_cast<double>(result.size)));
      data.Set("sha256", rdp::json::Value(result.sha256));
      data.Set("elapsed_ms", rdp::json::Value(static_cast<double>(result.elapsed_ms)));
    }
    PostReply(job.msg_id, job.attendee_id,
              rdp::command::MakeResponse(job.msg_id, result.ok, result.code, result.message, data));
    return;
  }

  if (job.cmd == "exec") {
    const std::wstring path = WideFromUtf8(job.path);
    std::uint32_t pid = 0;
    std::string code;
    std::wstring message;
    const bool ok = ExecTool(path, &pid, &code, &message);
    rdp::json::Value data = rdp::json::Value::Object();
    if (ok) {
      data.Set("pid", rdp::json::Value(static_cast<double>(pid)));
      data.Set("path", rdp::json::Value(job.path));
    }
    AppendAudit("exec", ok ? "OK" : code, FileNameOf(path), 0, pid);
    PostReply(job.msg_id, job.attendee_id,
              rdp::command::MakeResponse(job.msg_id, ok, ok ? "OK" : code,
                                         ok ? "已启动" : Utf8FromWide(message), data));
    return;
  }

  if (job.cmd == "shell") {
    const auto* spec = rdp::shell::Find(job.shell_id);
    ShellResult result;
    std::string code = "E_CMD";
    std::string message = "未知诊断命令";
    if (spec != nullptr) {
      std::wstring build_error;
      const std::wstring line =
          rdp::shell::BuildCommandLine(*spec, job.shell_target, &build_error);
      if (line.empty()) {
        code = "E_ARG";
        message = Utf8FromWide(build_error);
      } else {
        result = RunShellCommand(line, 30 * 1000, 16 * 1024);
        code = result.code;
        message = result.ok ? "命令完成" : result.message;
      }
    }
    rdp::json::Value data = rdp::json::Value::Object();
    data.Set("cmd_id", rdp::json::Value(static_cast<double>(job.shell_id)));
    data.Set("exit_code", rdp::json::Value(static_cast<double>(result.exit_code)));
    data.Set("output", rdp::json::Value(result.output_b64));
    data.Set("truncated", rdp::json::Value(result.truncated));
    data.Set("elapsed_ms", rdp::json::Value(static_cast<double>(result.elapsed_ms)));
    AppendAudit("shell", code, std::wstring(), 0,
                static_cast<std::uint32_t>(result.exit_code));
    PostReply(job.msg_id, job.attendee_id,
              rdp::command::MakeResponse(job.msg_id, result.ok, code, message, data));
    return;
  }

  if (job.cmd == "debug_prepare") {
    std::lock_guard<std::mutex> lock(debug_mutex_);
    rdp::json::Value data = rdp::json::Value::Object();
    const bool already_running = debug_pid_ != 0 && IsProcessAlive(debug_pid_);
    if (already_running) {
      const bool elevated = is_admin_ && is_admin_();
      data.Set("host", rdp::json::Value(Utf8FromWide(LocalIPv4Address())));
      data.Set("port", rdp::json::Value(static_cast<double>(debug_port_)));
      data.Set("version", rdp::json::Value(Utf8FromWide(debug_version_)));
      data.Set("path", rdp::json::Value(Utf8FromWide(debug_path_)));
      data.Set("pid", rdp::json::Value(static_cast<double>(debug_pid_)));
      data.Set("elevated", rdp::json::Value(elevated));
      if (!elevated) {
        data.Set("warning", rdp::json::Value(std::string(
                                "未提权：首次监听可能触发被控端防火墙提示，请在共享画面中允许")));
      }
      PostReply(job.msg_id, job.attendee_id,
                rdp::command::MakeResponse(job.msg_id, true, "OK", "VS 远程调试已就绪", data));
      return;
    }
    debug_pid_ = 0;

    const DebugLaunchResult launch = StartMsvsMon(job.debug_port);
    if (launch.ok) {
      debug_pid_ = launch.pid;
      debug_port_ = launch.port;
      debug_path_ = launch.path;
      debug_version_ = launch.version;
    }
    data.Set("host", rdp::json::Value(Utf8FromWide(launch.host)));
    data.Set("port", rdp::json::Value(static_cast<double>(launch.port)));
    data.Set("version", rdp::json::Value(Utf8FromWide(launch.version)));
    data.Set("path", rdp::json::Value(Utf8FromWide(launch.path)));
    data.Set("pid", rdp::json::Value(static_cast<double>(launch.pid)));
    data.Set("elevated", rdp::json::Value(launch.elevated));
    if (!launch.warning.empty()) {
      data.Set("warning", rdp::json::Value(Utf8FromWide(launch.warning)));
    }
    AppendAudit("debug", launch.code, L"port=" + std::to_wstring(job.debug_port), 0, launch.pid,
                launch.elapsed_ms);
    PostReply(job.msg_id, job.attendee_id,
              rdp::command::MakeResponse(job.msg_id, launch.ok,
                                         launch.ok ? "OK" : launch.code,
                                         Utf8FromWide(launch.message), data));
    return;
  }

  if (job.cmd == "debug_stop") {
    std::lock_guard<std::mutex> lock(debug_mutex_);
    const std::uint32_t pid = debug_pid_;
    bool stopped = false;
    if (pid != 0) {
      stopped = StopMsvsMon(pid);
      if (stopped) {
        debug_pid_ = 0;
        debug_port_ = 0;
        debug_path_.clear();
        debug_version_.clear();
      }
    }
    rdp::json::Value data = rdp::json::Value::Object();
    data.Set("stopped", rdp::json::Value(stopped));
    AppendAudit("debug", pid == 0 ? "E_NOTFOUND" : (stopped ? "OK" : "E_EXEC"), L"stop", 0, pid, 0);
    PostReply(job.msg_id, job.attendee_id,
              rdp::command::MakeResponse(job.msg_id, true, "OK",
                                         stopped ? "已停止远程调试" : "远程调试未启动", data));
    return;
  }

  if (job.cmd == "snapshot_prepare") {
    const SnapshotResult snapshot = CaptureSnapshot(session_provider_);
    AppendAudit("snapshot", snapshot.code, FileNameOf(snapshot.directory), snapshot.size, 0,
                snapshot.elapsed_ms);
    rdp::json::Value data = rdp::json::Value::Object();
    data.Set("bundle", rdp::json::Value(snapshot.bundle_relative));
    data.Set("size", rdp::json::Value(static_cast<double>(snapshot.size)));
    data.Set("sha256", rdp::json::Value(snapshot.sha256));
    data.Set("time", rdp::json::Value(Utf8FromWide(snapshot.time_text)));
    data.Set("computer", rdp::json::Value(Utf8FromWide(snapshot.computer)));
    data.Set("processes", rdp::json::Value(static_cast<double>(snapshot.processes)));
    data.Set("errors", rdp::json::Value(static_cast<double>(snapshot.errors)));
    data.Set("files", rdp::json::Value(FormatFileSizes(snapshot.files)));
    data.Set("partial", rdp::json::Value(rdp::r4::JoinNames(snapshot.missing)));
    PostReply(job.msg_id, job.attendee_id,
              rdp::command::MakeResponse(job.msg_id, snapshot.ok, snapshot.code,
                                         Utf8FromWide(snapshot.message), data));
    return;
  }
  if (job.cmd == "backup_prepare") {
    const BackupResult backup = PrepareBackup(WideFromUtf8(job.path));
    AppendAudit("backup", backup.code, backup.source_name, backup.size, 0, backup.elapsed_ms);
    rdp::json::Value data = rdp::json::Value::Object();
    data.Set("bundle", rdp::json::Value(backup.bundle_relative));
    data.Set("size", rdp::json::Value(static_cast<double>(backup.size)));
    data.Set("sha256", rdp::json::Value(backup.sha256));
    data.Set("files", rdp::json::Value(static_cast<double>(backup.files)));
    data.Set("partial", rdp::json::Value(rdp::r4::JoinNames(backup.partial)));
    data.Set("dir_name", rdp::json::Value(backup.dir_name));
    data.Set("elapsed_ms", rdp::json::Value(static_cast<double>(backup.elapsed_ms)));
    PostReply(job.msg_id, job.attendee_id,
              rdp::command::MakeResponse(job.msg_id, backup.ok, backup.code,
                                         Utf8FromWide(backup.message), data));
    return;
  }
}

void CommandServer::StopDebug() {
  std::lock_guard<std::mutex> lock(debug_mutex_);
  if (debug_pid_ != 0) {
    StopMsvsMon(debug_pid_);
    debug_pid_ = 0;
    debug_port_ = 0;
    debug_path_.clear();
    debug_version_.clear();
  }
}

std::wstring CommandServer::CurrentActivity() {
  std::lock_guard<std::mutex> lock(activity_mutex_);
  return activity_;
}

void CommandServer::SetActivity(const std::wstring& text) {
  std::lock_guard<std::mutex> lock(activity_mutex_);
  activity_ = text;
}

void CommandServer::PostReply(std::uint32_t msg_id, long attendee_id, const std::string& json) {
  auto* reply = new CommandReply{msg_id, attendee_id, json};
  if (notify_ == nullptr ||
      PostMessageW(notify_, kCommandReplyMessage, 0, reinterpret_cast<LPARAM>(reply)) == FALSE) {
    delete reply;
  }
}

}  // namespace rdp::server
