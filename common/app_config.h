#pragma once

#include <string>

namespace rdp::config {

struct ServerConfig {
  std::wstring relay_address;
  std::wstring key;
  bool allow_control = false;
  bool autostart = false;
};

struct ClientConfig {
  std::wstring relay_address;
  std::wstring key;
};

std::wstring ConfigDirectory();
std::wstring ServerConfigPath();
std::wstring ClientConfigPath();

// 文件不存在时返回 false 且 error 为空；字段损坏时返回 true 且 error 说明原因。
bool LoadServerConfig(ServerConfig* config, std::wstring* error);
bool SaveServerConfig(const ServerConfig& config, std::wstring* error);
bool LoadClientConfig(ClientConfig* config, std::wstring* error);
bool SaveClientConfig(const ClientConfig& config, std::wstring* error);

}  // namespace rdp::config
