#pragma once

#include "common/json.h"

#include <cstdint>
#include <string>

namespace rdp::command {

constexpr std::uint32_t kProtocolVersion = 1;
constexpr std::size_t kMaxPayloadBytes = 32 * 1024;

struct Request {
  std::uint32_t id = 0;
  std::string cmd;
  rdp::json::Value args;
};

// 解析并校验请求外壳（v/id/cmd/args）；失败时给出错误码与中文提示。
bool ParseRequest(const std::string& payload, Request* request, std::string* error_code,
                  std::string* error_message);

bool IsKnownCommand(const std::string& cmd);

std::string MakeResponse(std::uint32_t id, bool ok, const std::string& code,
                         const std::string& message, const rdp::json::Value& data);

std::string MakeProgress(std::uint32_t id, const std::string& code, const std::string& message);

}  // namespace rdp::command
