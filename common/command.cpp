#include "common/command.h"

#include "common/backup_archive.h"
#include "common/monitor_info.h"
#include "common/r4_protocol.h"

#include <cmath>

namespace rdp::command {
namespace {

bool SetError(std::string* error_code, std::string* error_message, const char* code,
              const char* message) {
  if (error_code != nullptr) {
    *error_code = code;
  }
  if (error_message != nullptr) {
    *error_message = message;
  }
  return false;
}

bool IsKnownCommandInternal(const std::string& cmd) {
  return cmd == "status" || cmd == "ping" || cmd == "download" || cmd == "exec" ||
         cmd == "elevate" || cmd == "transfer_begin" || cmd == "transfer_end" ||
         cmd == "transfer_cancel" || cmd == "shell_run" ||
         cmd == rdp::r4::kCmdDebugPrepare || cmd == rdp::r4::kCmdDebugStop ||
         cmd == rdp::r4::kCmdSnapshotPrepare || cmd == rdp::backup::kCmdBackupPrepare ||
         cmd == rdp::monitor::kCmdMonitorList;
}

}  // namespace

bool ParseRequest(const std::string& payload, Request* request, std::string* error_code,
                  std::string* error_message) {
  if (request == nullptr) {
    return SetError(error_code, error_message, "E_INTERNAL", "内部错误");
  }
  if (payload.size() > kMaxPayloadBytes) {
    return SetError(error_code, error_message, "E_SIZE", "指令超过 32 KB");
  }

  rdp::json::Value root;
  std::string parse_error;
  if (!rdp::json::Parse(payload, &root, &parse_error) || !root.is_object()) {
    return SetError(error_code, error_message, "E_JSON", "指令不是合法 JSON 对象");
  }

  const rdp::json::Value* version = root.Find("v");
  if (version == nullptr || !version->is_number() ||
      version->AsNumber() != static_cast<double>(kProtocolVersion)) {
    return SetError(error_code, error_message, "E_VERSION", "不支持的协议版本");
  }

  const rdp::json::Value* id = root.Find("id");
  if (id == nullptr || !id->is_number()) {
    return SetError(error_code, error_message, "E_ID", "缺少有效 id");
  }
  const double id_number = id->AsNumber();
  if (!std::isfinite(id_number) || id_number < 1.0 || id_number > 4294967295.0 ||
      std::floor(id_number) != id_number) {
    return SetError(error_code, error_message, "E_ID", "id 超出范围");
  }

  const rdp::json::Value* cmd = root.Find("cmd");
  if (cmd == nullptr || !cmd->is_string() || cmd->AsString().empty()) {
    return SetError(error_code, error_message, "E_CMD", "缺少 cmd");
  }

  rdp::json::Value args = rdp::json::Value::Object();
  const rdp::json::Value* raw_args = root.Find("args");
  if (raw_args != nullptr && !raw_args->is_null()) {
    if (!raw_args->is_object()) {
      return SetError(error_code, error_message, "E_ARG", "args 必须是对象");
    }
    args = *raw_args;
  }

  request->id = static_cast<std::uint32_t>(id_number);
  request->cmd = cmd->AsString();
  request->args = std::move(args);
  return true;
}

bool IsKnownCommand(const std::string& cmd) {
  return IsKnownCommandInternal(cmd);
}

std::string MakeResponse(std::uint32_t id, bool ok, const std::string& code,
                         const std::string& message, const rdp::json::Value& data) {
  rdp::json::Value root = rdp::json::Value::Object();
  root.Set("v", rdp::json::Value(static_cast<double>(kProtocolVersion)));
  root.Set("id", rdp::json::Value(static_cast<double>(id)));
  root.Set("ok", rdp::json::Value(ok));
  root.Set("code", rdp::json::Value(code));
  root.Set("message", rdp::json::Value(message));
  root.Set("data", data);
  return rdp::json::Serialize(root);
}

std::string MakeProgress(std::uint32_t id, const std::string& code,
                         const std::string& message) {
  return MakeResponse(id, true, code, message, rdp::json::Value::Object());
}

}  // namespace rdp::command
