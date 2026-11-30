#include "command_client.h"

#include "common/backup_archive.h"
#include "common/monitor_info.h"

#include <windows.h>

#include <string>

namespace rdp::client {
namespace {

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

}  // namespace

CommandClient::CommandClient(SendFrames send, ResultCallback result, ProgressCallback progress)
    : send_(std::move(send)), result_(std::move(result)), progress_(std::move(progress)) {}

void CommandClient::Reset() {
  assembler_.Reset();
  pending_id_ = 0;
  deadline_ms_ = 0;
  elevating_ = false;
}

bool CommandClient::SendPing(const std::string& pad, std::wstring* error) {
  rdp::json::Value args = rdp::json::Value::Object();
  if (!pad.empty()) {
    args.Set("pad", rdp::json::Value(pad));
  }
  return SendRequest("ping", args, 5000, error);
}

bool CommandClient::SendStatus(std::wstring* error) {
  return SendRequest("status", rdp::json::Value::Object(), 5000, error);
}

bool CommandClient::SendDownload(const std::wstring& url, const std::string& sha256,
                                 std::wstring* error) {
  rdp::json::Value args = rdp::json::Value::Object();
  args.Set("url", rdp::json::Value(Utf8FromWide(url)));
  args.Set("sha256", rdp::json::Value(sha256));
  return SendRequest("download", args, 90000, error);
}

bool CommandClient::SendExec(const std::wstring& path, std::wstring* error) {
  rdp::json::Value args = rdp::json::Value::Object();
  args.Set("path", rdp::json::Value(Utf8FromWide(path)));
  return SendRequest("exec", args, 15000, error);
}

bool CommandClient::SendShell(int cmd_id, const std::wstring& target, std::wstring* error) {
  rdp::json::Value args = rdp::json::Value::Object();
  args.Set("cmd_id", rdp::json::Value(static_cast<double>(cmd_id)));
  if (!target.empty()) {
    args.Set("target", rdp::json::Value(Utf8FromWide(target)));
  }
  return SendRequest("shell_run", args, 45000, error);
}

bool CommandClient::SendDebugPrepare(int port, std::wstring* error) {
  rdp::json::Value args = rdp::json::Value::Object();
  args.Set("port", rdp::json::Value(static_cast<double>(port)));
  return SendRequest("debug_prepare", args, 30000, error);
}

bool CommandClient::SendDebugStop(std::wstring* error) {
  return SendRequest("debug_stop", rdp::json::Value::Object(), 30000, error);
}

bool CommandClient::SendSnapshot(std::wstring* error) {
  return SendRequest("snapshot_prepare", rdp::json::Value::Object(), 30000, error);
}

bool CommandClient::SendBackup(const std::wstring& path, std::wstring* error) {
  rdp::json::Value args = rdp::json::Value::Object();
  args.Set("path", rdp::json::Value(Utf8FromWide(path)));
  return SendRequest(rdp::backup::kCmdBackupPrepare, args, 180000, error);
}

bool CommandClient::SendMonitorList(std::wstring* error) {
  return SendRequest(rdp::monitor::kCmdMonitorList, rdp::json::Value::Object(), 8000, error);
}

bool CommandClient::SendElevate(std::wstring* error) {
  if (elevating_) {
    if (error != nullptr) {
      *error = L"提权请求已发送";
    }
    return false;
  }

  const std::uint32_t id = next_id_++;
  rdp::json::Value root = rdp::json::Value::Object();
  root.Set("v", rdp::json::Value(1.0));
  root.Set("id", rdp::json::Value(static_cast<double>(id)));
  root.Set("cmd", rdp::json::Value(std::string("elevate")));
  root.Set("args", rdp::json::Value::Object());

  std::vector<std::string> frames;
  std::string codec_error;
  if (!rdp::channel::EncodeFrames(id, rdp::json::Serialize(root), &frames, &codec_error) ||
      !send_(frames, error)) {
    return false;
  }
  elevating_ = true;
  return true;
}

bool CommandClient::SendRequest(const std::string& cmd, const rdp::json::Value& args,
                                std::uint64_t timeout_ms, std::wstring* error) {
  if (pending_id_ != 0) {
    if (error != nullptr) {
      *error = L"上一条指令尚未完成";
    }
    return false;
  }

  const std::uint32_t id = next_id_++;
  rdp::json::Value root = rdp::json::Value::Object();
  root.Set("v", rdp::json::Value(1.0));
  root.Set("id", rdp::json::Value(static_cast<double>(id)));
  root.Set("cmd", rdp::json::Value(cmd));
  root.Set("args", args);

  std::vector<std::string> frames;
  std::string codec_error;
  if (!rdp::channel::EncodeFrames(id, rdp::json::Serialize(root), &frames, &codec_error)) {
    if (error != nullptr) {
      *error = L"指令分帧失败";
    }
    return false;
  }
  if (!send_(frames, error)) {
    return false;
  }
  pending_id_ = id;
  deadline_ms_ = GetTickCount64() + timeout_ms;
  return true;
}

void CommandClient::OnFrame(const std::string& frame) {
  std::uint32_t msg_id = 0;
  std::string payload;
  std::string error;
  if (!assembler_.AddFrame(frame, &msg_id, &payload, &error)) {
    return;
  }

  rdp::json::Value root;
  if (!rdp::json::Parse(payload, &root)) {
    return;
  }
  const rdp::json::Value* id_value = root.Find("id");
  const std::uint32_t id =
      id_value != nullptr && id_value->is_number()
          ? static_cast<std::uint32_t>(id_value->AsNumber())
          : msg_id;
  const bool ok = root.GetBool("ok");
  const std::string code = root.GetString("code");
  const std::string message = root.GetString("message");

  if (id == pending_id_ && (code == "E_ACCEPTED" || code == "E_ELEVATING")) {
    if (progress_) {
      progress_(id, code, message);
    }
    return;
  }
  if (elevating_ && code == "E_ELEVATING") {
    if (progress_) {
      progress_(id, code, message);
    }
    return;
  }

  if (id == pending_id_) {
    pending_id_ = 0;
    deadline_ms_ = 0;
    const rdp::json::Value* data = root.Find("data");
    if (result_) {
      result_(id, ok, code, message,
              data != nullptr ? *data : rdp::json::Value::Object());
    }
    return;
  }

  if (elevating_ && (code == "E_CANCELLED" || code == "E_ELEVATE" || code == "E_ADMIN")) {
    elevating_ = false;
    if (result_) {
      result_(id, ok, code, message, rdp::json::Value::Object());
    }
    return;
  }

  // 提权通过后连接断开前可能收到其他回执，忽略
}

void CommandClient::OnTick(std::uint64_t now_ms) {
  if (pending_id_ == 0 || deadline_ms_ == 0 || now_ms <= deadline_ms_) {
    return;
  }
  const std::uint32_t id = pending_id_;
  pending_id_ = 0;
  deadline_ms_ = 0;
  if (result_) {
    result_(id, false, "E_TIMEOUT", "指令超时", rdp::json::Value::Object());
  }
}

}  // namespace rdp::client
