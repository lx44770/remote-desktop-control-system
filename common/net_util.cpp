#include "net_util.h"

#include <algorithm>
#include <chrono>
#include <vector>

namespace rdp::net {
namespace {

long long NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

bool SendNonBlocking(SOCKET socket, const char* data, std::size_t size,
                     const std::atomic<bool>& stopping) {
  std::size_t sent = 0;
  while (sent < size) {
    if (stopping.load()) {
      return false;
    }
    fd_set write_set;
    FD_ZERO(&write_set);
    FD_SET(socket, &write_set);
    timeval timeout{0, 200000};
    const int selected = select(0, nullptr, &write_set, nullptr, &timeout);
    if (selected == 0) {
      continue;
    }
    if (selected == SOCKET_ERROR) {
      return false;
    }
    const int chunk = static_cast<int>(std::min<std::size_t>(size - sent, 0x7FFFFFFF));
    const int written = send(socket, data + sent, chunk, 0);
    if (written > 0) {
      sent += static_cast<std::size_t>(written);
      continue;
    }
    if (written == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK) {
      continue;
    }
    return false;
  }
  return true;
}

}  // namespace

bool InitializeWinsock() {
  WSADATA data{};
  return WSAStartup(MAKEWORD(2, 2), &data) == 0;
}

void ShutdownWinsock() {
  WSACleanup();
}

void CloseSocket(SOCKET socket) {
  if (socket != INVALID_SOCKET) {
    closesocket(socket);
  }
}

std::string LastSocketError() {
  return "WSA error " + std::to_string(WSAGetLastError());
}

SOCKET ConnectWithTimeout(const std::string& host, uint16_t port, int timeout_ms,
                          std::string* error) {
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_protocol = IPPROTO_TCP;

  addrinfo* addresses = nullptr;
  const std::string port_text = std::to_string(port);
  const int resolve = getaddrinfo(host.c_str(), port_text.c_str(), &hints, &addresses);
  if (resolve != 0) {
    if (error != nullptr) {
      *error = "resolve failed: " + std::to_string(resolve);
    }
    return INVALID_SOCKET;
  }

  SOCKET connected = INVALID_SOCKET;
  std::string last_error = "connect failed";
  for (addrinfo* address = addresses; address != nullptr; address = address->ai_next) {
    SOCKET candidate = socket(address->ai_family, address->ai_socktype, address->ai_protocol);
    if (candidate == INVALID_SOCKET) {
      last_error = LastSocketError();
      continue;
    }

    u_long non_blocking = 1;
    ioctlsocket(candidate, FIONBIO, &non_blocking);

    const int result =
        connect(candidate, address->ai_addr, static_cast<int>(address->ai_addrlen));
    if (result == SOCKET_ERROR) {
      const int code = WSAGetLastError();
      if (code != WSAEWOULDBLOCK && code != WSAEINPROGRESS) {
        closesocket(candidate);
        last_error = "connect failed: " + std::to_string(code);
        continue;
      }

      fd_set write_set;
      fd_set error_set;
      FD_ZERO(&write_set);
      FD_ZERO(&error_set);
      FD_SET(candidate, &write_set);
      FD_SET(candidate, &error_set);
      timeval timeout{timeout_ms / 1000, (timeout_ms % 1000) * 1000};
      const int selected = select(0, nullptr, &write_set, &error_set, &timeout);
      if (selected <= 0) {
        closesocket(candidate);
        last_error = selected == 0 ? "connect timeout" : LastSocketError();
        continue;
      }

      int socket_error = 0;
      int length = sizeof(socket_error);
      if (getsockopt(candidate, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&socket_error),
                     &length) != 0 ||
          socket_error != 0) {
        closesocket(candidate);
        last_error = "connect failed: " + std::to_string(socket_error);
        continue;
      }
    }

    u_long blocking = 0;
    ioctlsocket(candidate, FIONBIO, &blocking);
    SetNoDelay(candidate);
    SetKeepAlive(candidate);
    connected = candidate;
    break;
  }

  freeaddrinfo(addresses);
  if (connected == INVALID_SOCKET && error != nullptr) {
    *error = last_error;
  }
  return connected;
}

bool SetNoDelay(SOCKET socket) {
  const int enabled = 1;
  return setsockopt(socket, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&enabled),
                    sizeof(enabled)) == 0;
}

bool SetKeepAlive(SOCKET socket) {
  const int enabled = 1;
  return setsockopt(socket, SOL_SOCKET, SO_KEEPALIVE, reinterpret_cast<const char*>(&enabled),
                    sizeof(enabled)) == 0;
}

bool SetSocketTimeouts(SOCKET socket, int timeout_ms) {
  const DWORD timeout = timeout_ms > 0 ? static_cast<DWORD>(timeout_ms) : 0;
  const bool receive_ok =
      setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout),
                 sizeof(timeout)) == 0;
  const bool send_ok =
      setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout),
                 sizeof(timeout)) == 0;
  return receive_ok && send_ok;
}

bool SendAll(SOCKET socket, const char* data, std::size_t size, int timeout_ms,
             std::string* error) {
  if (size == 0) {
    return true;
  }
  SetSocketTimeouts(socket, timeout_ms);

  std::size_t sent = 0;
  while (sent < size) {
    const int chunk = static_cast<int>(std::min<std::size_t>(size - sent, 0x7FFFFFFF));
    const int written = send(socket, data + sent, chunk, 0);
    if (written > 0) {
      sent += static_cast<std::size_t>(written);
      continue;
    }
    if (written == 0) {
      if (error != nullptr) {
        *error = "connection closed";
      }
      return false;
    }
    const int code = WSAGetLastError();
    if (error != nullptr) {
      *error = code == WSAETIMEDOUT ? "send timeout" : LastSocketError();
    }
    return false;
  }
  return true;
}

bool RecvN(SOCKET socket, char* buffer, std::size_t size, int timeout_ms, std::string* error) {
  if (size == 0) {
    return true;
  }
  SetSocketTimeouts(socket, timeout_ms);

  std::size_t received = 0;
  while (received < size) {
    const int chunk = static_cast<int>(std::min<std::size_t>(size - received, 0x7FFFFFFF));
    const int read = recv(socket, buffer + received, chunk, 0);
    if (read > 0) {
      received += static_cast<std::size_t>(read);
      continue;
    }
    if (read == 0) {
      if (error != nullptr) {
        *error = "connection closed";
      }
      return false;
    }
    const int code = WSAGetLastError();
    if (error != nullptr) {
      *error = code == WSAETIMEDOUT ? "recv timeout" : LastSocketError();
    }
    return false;
  }
  return true;
}

SOCKET CreateLoopbackListener(uint16_t* port, std::string* error) {
  if (port == nullptr) {
    if (error != nullptr) {
      *error = "null port";
    }
    return INVALID_SOCKET;
  }

  SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (listener == INVALID_SOCKET) {
    if (error != nullptr) {
      *error = LastSocketError();
    }
    return INVALID_SOCKET;
  }

  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  address.sin_port = 0;
  if (bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
    if (error != nullptr) {
      *error = "bind failed: " + LastSocketError();
    }
    CloseSocket(listener);
    return INVALID_SOCKET;
  }
  if (listen(listener, 4) != 0) {
    if (error != nullptr) {
      *error = "listen failed: " + LastSocketError();
    }
    CloseSocket(listener);
    return INVALID_SOCKET;
  }

  int length = sizeof(address);
  if (getsockname(listener, reinterpret_cast<sockaddr*>(&address), &length) != 0) {
    if (error != nullptr) {
      *error = "getsockname failed: " + LastSocketError();
    }
    CloseSocket(listener);
    return INVALID_SOCKET;
  }
  *port = ntohs(address.sin_port);
  SetNoDelay(listener);
  return listener;
}

SOCKET AcceptWithTimeout(SOCKET listener, int timeout_ms, const std::atomic<bool>* stopping,
                         std::string* error) {
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds((std::max)(timeout_ms, 0));
  for (;;) {
    if (stopping != nullptr && stopping->load()) {
      if (error != nullptr) {
        *error = "stopped";
      }
      return INVALID_SOCKET;
    }

    fd_set read_set;
    FD_ZERO(&read_set);
    FD_SET(listener, &read_set);
    timeval timeout{0, 200000};
    const int selected = select(0, &read_set, nullptr, nullptr, &timeout);
    if (selected > 0) {
      const SOCKET accepted = accept(listener, nullptr, nullptr);
      if (accepted == INVALID_SOCKET) {
        if (stopping != nullptr && stopping->load()) {
          if (error != nullptr) {
            *error = "stopped";
          }
        } else if (error != nullptr) {
          *error = "accept failed: " + LastSocketError();
        }
        return INVALID_SOCKET;
      }
      SetNoDelay(accepted);
      SetKeepAlive(accepted);
      return accepted;
    }
    if (selected == SOCKET_ERROR) {
      if (stopping != nullptr && stopping->load()) {
        if (error != nullptr) {
          *error = "stopped";
        }
      } else if (error != nullptr) {
        *error = "select failed: " + LastSocketError();
      }
      return INVALID_SOCKET;
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      if (error != nullptr) {
        *error = "accept timeout";
      }
      return INVALID_SOCKET;
    }
  }
}

LineReader::LineReader(SOCKET socket, std::size_t max_line_length)
    : socket_(socket), max_line_length_(max_line_length) {}

bool LineReader::ReadLine(std::string* line, int timeout_ms, std::string* error) {
  SetSocketTimeouts(socket_, timeout_ms);
  for (;;) {
    const std::size_t newline = buffer_.find('\n');
    if (newline != std::string::npos) {
      std::string result = buffer_.substr(0, newline);
      buffer_.erase(0, newline + 1);
      if (!result.empty() && result.back() == '\r') {
        result.pop_back();
      }
      if (result.size() > max_line_length_) {
        if (error != nullptr) {
          *error = "handshake line too long";
        }
        return false;
      }
      *line = std::move(result);
      return true;
    }
    if (buffer_.size() > max_line_length_) {
      if (error != nullptr) {
        *error = "handshake line too long";
      }
      return false;
    }

    char chunk[256];
    const int read = recv(socket_, chunk, sizeof(chunk), 0);
    if (read > 0) {
      buffer_.append(chunk, static_cast<std::size_t>(read));
      continue;
    }
    if (read == 0) {
      if (error != nullptr) {
        *error = "connection closed";
      }
      return false;
    }
    const int code = WSAGetLastError();
    if (error != nullptr) {
      *error = code == WSAETIMEDOUT ? "recv timeout" : LastSocketError();
    }
    return false;
  }
}

std::string LineReader::TakeBuffered() {
  std::string result;
  result.swap(buffer_);
  return result;
}

bool LineReader::ReadExact(std::size_t size, std::string* data, int timeout_ms,
                           std::string* error) {
  if (data == nullptr) {
    if (error != nullptr) {
      *error = "null output";
    }
    return false;
  }
  data->clear();
  if (size == 0) {
    return true;
  }

  SetSocketTimeouts(socket_, timeout_ms);
  while (data->size() < size) {
    if (!buffer_.empty()) {
      const std::size_t take = std::min<std::size_t>(buffer_.size(), size - data->size());
      data->append(buffer_.data(), take);
      buffer_.erase(0, take);
      continue;
    }

    char chunk[8192];
    const int want = static_cast<int>(std::min<std::size_t>(sizeof(chunk), size - data->size()));
    const int read = recv(socket_, chunk, want, 0);
    if (read > 0) {
      data->append(chunk, static_cast<std::size_t>(read));
      continue;
    }
    if (read == 0) {
      if (error != nullptr) {
        *error = "connection closed";
      }
      return false;
    }
    const int code = WSAGetLastError();
    if (error != nullptr) {
      *error = code == WSAETIMEDOUT ? "recv timeout" : LastSocketError();
    }
    return false;
  }
  return true;
}

Pump::Pump(SOCKET a, SOCKET b, std::string initial_a_to_b, std::string initial_b_to_a,
           std::size_t buffer_size)
    : a_(a),
      b_(b),
      initial_a_(std::move(initial_a_to_b)),
      initial_b_(std::move(initial_b_to_a)),
      buffer_size_(buffer_size == 0 ? 65536 : buffer_size) {
  last_activity_ms_.store(NowMs());
  u_long non_blocking = 1;
  if (a_ != INVALID_SOCKET) {
    ioctlsocket(a_, FIONBIO, &non_blocking);
  }
  if (b_ != INVALID_SOCKET) {
    ioctlsocket(b_, FIONBIO, &non_blocking);
  }
}

Pump::~Pump() {
  Stop();
  Join();
}

void Pump::Start() {
  if (thread_a_.joinable() || thread_b_.joinable()) {
    return;
  }
  thread_a_ = std::thread(&Pump::CopyDirection, this, b_, a_, initial_a_);
  thread_b_ = std::thread(&Pump::CopyDirection, this, a_, b_, initial_b_);
}

void Pump::Stop() {
  stopping_.store(true);
  if (a_ != INVALID_SOCKET) {
    shutdown(a_, SD_BOTH);
  }
  if (b_ != INVALID_SOCKET) {
    shutdown(b_, SD_BOTH);
  }
}

void Pump::Join() {
  if (thread_a_.joinable()) {
    thread_a_.join();
  }
  if (thread_b_.joinable()) {
    thread_b_.join();
  }
  CloseSocket(a_);
  a_ = INVALID_SOCKET;
  CloseSocket(b_);
  b_ = INVALID_SOCKET;
}

std::string Pump::error() const {
  std::lock_guard<std::mutex> lock(error_mutex_);
  return error_;
}

long long Pump::idle_ms() const {
  const long long idle = NowMs() - last_activity_ms_.load();
  return idle > 0 ? idle : 0;
}

void Pump::CopyDirection(SOCKET dst, SOCKET src, std::string initial) {
  if (!initial.empty() && !SendNonBlocking(dst, initial.data(), initial.size(), stopping_)) {
    if (!stopping_.load()) {
      Fail("initial send failed");
    }
    return;
  }

  std::vector<char> buffer(buffer_size_);
  for (;;) {
    if (stopping_.load()) {
      return;
    }

    fd_set read_set;
    FD_ZERO(&read_set);
    FD_SET(src, &read_set);
    timeval timeout{0, 200000};
    const int selected = select(0, &read_set, nullptr, nullptr, &timeout);
    if (selected == 0) {
      continue;
    }
    if (selected == SOCKET_ERROR) {
      if (!stopping_.load()) {
        Fail(LastSocketError());
      }
      return;
    }

    const int read = recv(src, buffer.data(), static_cast<int>(buffer.size()), 0);
    if (read > 0) {
      last_activity_ms_.store(NowMs());
      if (!SendNonBlocking(dst, buffer.data(), static_cast<std::size_t>(read), stopping_)) {
        if (!stopping_.load()) {
          Fail("send failed");
        }
        return;
      }
      last_activity_ms_.store(NowMs());
      continue;
    }
    if (stopping_.load()) {
      return;
    }
    if (read == 0) {
      Fail("connection closed");
      return;
    }
    const int code = WSAGetLastError();
    if (code == WSAEWOULDBLOCK) {
      continue;
    }
    Fail(code == WSAETIMEDOUT ? "recv timeout" : LastSocketError());
    return;
  }
}

void Pump::Fail(const std::string& message) {
  if (stopping_.load()) {
    return;
  }
  failed_.store(true);
  {
    std::lock_guard<std::mutex> lock(error_mutex_);
    if (error_.empty()) {
      error_ = message;
    }
  }
  stopping_.store(true);
  if (a_ != INVALID_SOCKET) {
    shutdown(a_, SD_BOTH);
  }
  if (b_ != INVALID_SOCKET) {
    shutdown(b_, SD_BOTH);
  }
}

}  // namespace rdp::net
