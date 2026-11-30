#pragma once

#include <winsock2.h>

#include <cstdint>
#include <memory>
#include <string>

#include "common/net_util.h"

namespace rdp::net {

class RelaySession {
 public:
  RelaySession();
  ~RelaySession();

  RelaySession(const RelaySession&) = delete;
  RelaySession& operator=(const RelaySession&) = delete;

  bool Connect(const std::string& host, uint16_t port, int timeout_ms, std::string* error);
  // 被控端注册：发送 REGISTER 并等待 READY，成功后连接保持常驻
  bool RegisterServer(const std::string& key, int timeout_ms, std::string* error);
  bool ConnectAsViewer(const std::string& key, int timeout_ms, std::string* error);
  // 被控端为指定主控建立数据连接：发送 ATTACH 并等待 PAIR
  bool Attach(const std::string& key, uint32_t viewer_id, int timeout_ms, std::string* error);
  bool ReadLine(std::string* line, int timeout_ms, std::string* error);
  // 读取一行；超时返回 false 且 timed_out=true，连接仍可继续使用
  bool ReadLineIfAny(std::string* line, int timeout_ms, bool* timed_out, std::string* error);
  // 读取握手后的定长载荷（可跨 ReadLine 的残余缓冲）
  bool ReadExact(std::size_t size, std::string* data, int timeout_ms, std::string* error);

  // 最近一次握手失败时的中转错误码（无错误时为 0）
  int last_error_code() const { return last_error_code_; }

  SOCKET socket() const { return socket_; }
  std::string TakeBuffered();
  SOCKET ReleaseSocket();
  void Shutdown();
  void Close();

 private:
  bool SendRequestAndWaitPair(const std::string& request, int timeout_ms, std::string* error);
  bool SendRequestAndWait(const std::string& request, bool expect_ready, int timeout_ms,
                          std::string* error);

  SOCKET socket_ = INVALID_SOCKET;
  std::unique_ptr<LineReader> reader_;
  int last_error_code_ = 0;
};

}  // namespace rdp::net
