#include "relay_session.h"

#include "common/protocol.h"

namespace rdp::net {

RelaySession::RelaySession() = default;

RelaySession::~RelaySession() {
  Close();
}

bool RelaySession::Connect(const std::string& host, uint16_t port, int timeout_ms,
                           std::string* error) {
  Close();
  socket_ = ConnectWithTimeout(host, port, timeout_ms, error);
  if (socket_ == INVALID_SOCKET) {
    return false;
  }
  reader_ = std::make_unique<LineReader>(socket_);
  return true;
}

bool RelaySession::RegisterServer(const std::string& key, int timeout_ms, std::string* error) {
  return SendRequestAndWait(rdp::protocol::MakeRegister(key), true, timeout_ms, error);
}

bool RelaySession::ConnectAsViewer(const std::string& key, int timeout_ms, std::string* error) {
  return SendRequestAndWaitPair(rdp::protocol::MakeConnect(key), timeout_ms, error);
}

bool RelaySession::Attach(const std::string& key, uint32_t viewer_id, int timeout_ms,
                          std::string* error) {
  const std::string request = rdp::protocol::MakeAttach(key, viewer_id);
  if (request.empty()) {
    if (error != nullptr) {
      *error = "invalid attach request";
    }
    return false;
  }
  return SendRequestAndWaitPair(request, timeout_ms, error);
}

std::string RelaySession::TakeBuffered() {
  SetSocketTimeouts(socket_, 0);
  return reader_ != nullptr ? reader_->TakeBuffered() : std::string();
}

bool RelaySession::ReadLineIfAny(std::string* line, int timeout_ms, bool* timed_out,
                                 std::string* error) {
  if (timed_out != nullptr) {
    *timed_out = false;
  }
  if (reader_ == nullptr) {
    if (error != nullptr) {
      *error = "not connected";
    }
    return false;
  }
  std::string local_error;
  if (reader_->ReadLine(line, timeout_ms, &local_error)) {
    return true;
  }
  if (local_error == "recv timeout") {
    if (timed_out != nullptr) {
      *timed_out = true;
    }
    return false;
  }
  if (error != nullptr) {
    *error = local_error;
  }
  return false;
}

bool RelaySession::ReadLine(std::string* line, int timeout_ms, std::string* error) {
  if (reader_ == nullptr) {
    if (error != nullptr) {
      *error = "not connected";
    }
    return false;
  }
  return reader_->ReadLine(line, timeout_ms, error);
}

bool RelaySession::ReadExact(std::size_t size, std::string* data, int timeout_ms,
                             std::string* error) {
  if (socket_ == INVALID_SOCKET || reader_ == nullptr) {
    if (error != nullptr) {
      *error = "not connected";
    }
    return false;
  }
  return reader_->ReadExact(size, data, timeout_ms, error);
}

SOCKET RelaySession::ReleaseSocket() {
  SetSocketTimeouts(socket_, 0);
  const SOCKET socket = socket_;
  socket_ = INVALID_SOCKET;
  reader_.reset();
  return socket;
}

void RelaySession::Shutdown() {
  if (socket_ != INVALID_SOCKET) {
    shutdown(socket_, SD_BOTH);
  }
}

void RelaySession::Close() {
  if (socket_ != INVALID_SOCKET) {
    CloseSocket(socket_);
    socket_ = INVALID_SOCKET;
  }
  reader_.reset();
}

bool RelaySession::SendRequestAndWaitPair(const std::string& request, int timeout_ms,
                                          std::string* error) {
  return SendRequestAndWait(request, false, timeout_ms, error);
}

bool RelaySession::SendRequestAndWait(const std::string& request, bool expect_ready,
                                      int timeout_ms, std::string* error) {
  last_error_code_ = 0;
  if (socket_ == INVALID_SOCKET || reader_ == nullptr) {
    if (error != nullptr) {
      *error = "not connected";
    }
    return false;
  }

  if (!SendAll(socket_, request.data(), request.size(), timeout_ms, error)) {
    return false;
  }

  std::string line;
  if (!reader_->ReadLine(&line, timeout_ms, error)) {
    return false;
  }

  rdp::protocol::Message message;
  if (!rdp::protocol::ParseLine(line, &message)) {
    if (error != nullptr) {
      *error = "unexpected response: " + line;
    }
    return false;
  }

  const rdp::protocol::MessageType expected =
      expect_ready ? rdp::protocol::MessageType::kReady : rdp::protocol::MessageType::kPair;
  if (message.type == expected) {
    SetSocketTimeouts(socket_, 0);
    return true;
  }
  if (message.type == rdp::protocol::MessageType::kError) {
    last_error_code_ = message.error_code;
    if (error != nullptr) {
      *error = "relay error " + std::to_string(message.error_code) + " " + message.error_text;
    }
    return false;
  }

  if (error != nullptr) {
    *error = "unexpected response: " + line;
  }
  return false;
}

}  // namespace rdp::net
