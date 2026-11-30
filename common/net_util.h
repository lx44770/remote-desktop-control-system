#pragma once

#include <winsock2.h>
#include <ws2tcpip.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>

namespace rdp::net {

bool InitializeWinsock();
void ShutdownWinsock();
void CloseSocket(SOCKET socket);
std::string LastSocketError();

SOCKET ConnectWithTimeout(const std::string& host, uint16_t port, int timeout_ms,
                          std::string* error);
bool SetNoDelay(SOCKET socket);
bool SetKeepAlive(SOCKET socket);
bool SetSocketTimeouts(SOCKET socket, int timeout_ms);

bool SendAll(SOCKET socket, const char* data, std::size_t size, int timeout_ms, std::string* error);
bool RecvN(SOCKET socket, char* buffer, std::size_t size, int timeout_ms, std::string* error);

// 在 127.0.0.1 上创建临时监听；port 返回系统分配的端口（回环改写用）
SOCKET CreateLoopbackListener(uint16_t* port, std::string* error);
// 带超时/停止标志的 accept；stopping 置位时尽快返回
SOCKET AcceptWithTimeout(SOCKET listener, int timeout_ms, const std::atomic<bool>* stopping,
                         std::string* error);

class LineReader {
 public:
  explicit LineReader(SOCKET socket, std::size_t max_line_length = 128);

  bool ReadLine(std::string* line, int timeout_ms, std::string* error);
  // 读取固定长度载荷；优先消费 ReadLine 遗留的缓冲，剩余数据仍留给 TakeBuffered
  bool ReadExact(std::size_t size, std::string* data, int timeout_ms, std::string* error);
  std::string TakeBuffered();

 private:
  SOCKET socket_ = INVALID_SOCKET;
  std::string buffer_;
  std::size_t max_line_length_ = 128;
};

class Pump {
 public:
  Pump(SOCKET a, SOCKET b, std::string initial_a_to_b = {}, std::string initial_b_to_a = {},
       std::size_t buffer_size = 65536);
  ~Pump();

  Pump(const Pump&) = delete;
  Pump& operator=(const Pump&) = delete;

  void Start();
  void Stop();
  void Join();
  bool ok() const { return !failed_.load(); }
  std::string error() const;
  // 距最近一次成功收发的空闲毫秒数，用于弱网卡顿提示
  long long idle_ms() const;

 private:
  void CopyDirection(SOCKET dst, SOCKET src, std::string initial);
  void Fail(const std::string& message);

  SOCKET a_ = INVALID_SOCKET;
  SOCKET b_ = INVALID_SOCKET;
  std::string initial_a_;
  std::string initial_b_;
  std::size_t buffer_size_ = 65536;
  std::thread thread_a_;
  std::thread thread_b_;
  std::atomic<bool> stopping_{false};
  std::atomic<bool> failed_{false};
  std::atomic<long long> last_activity_ms_{0};
  mutable std::mutex error_mutex_;
  std::string error_;
};

}  // namespace rdp::net
