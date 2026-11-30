#include "common/net_util.h"

#include "client_controller.h"

#include "common/config.h"
#include "common/invitation.h"
#include "common/protocol.h"
#include "common/relay_session.h"

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>

namespace rdp::client {
namespace {

// POC 临时诊断日志；正式实现移除
void CliLog(const char* format, ...) {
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
  const std::wstring path = std::wstring(temp) + L"rdp_r2_poc\\client_controller.log";
  HANDLE file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr,
                            OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return;
  }
  DWORD written = 0;
  WriteFile(file, buffer, static_cast<DWORD>(strlen(buffer)), &written, nullptr);
  CloseHandle(file);
}

std::wstring Utf8ToWide(const std::string& text) {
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

}  // namespace

struct ClientController::Shared {
  HWND notify = nullptr;
  UINT generation = 0;
  std::string host;
  uint16_t port = 0;
  std::string key;

  std::mutex mutex;
  std::atomic<bool> stopping{false};
  bool invitation_ready = false;
  std::wstring invitation;
  SOCKET relay_socket = INVALID_SOCKET;
  SOCKET listener = INVALID_SOCKET;
  std::shared_ptr<rdp::net::Pump> pump;
  std::wstring last_error;
};

ClientController::ClientController(HWND notify) : notify_(notify) {
  shared_ = std::make_shared<Shared>();
  shared_->notify = notify_;
}

ClientController::~ClientController() {
  Stop();
}

void ClientController::Start(const std::string& host, uint16_t port, const std::string& key,
                             UINT generation) {
  Stop();
  shared_ = std::make_shared<Shared>();
  shared_->notify = notify_;
  shared_->generation = generation;
  shared_->host = host;
  shared_->port = port;
  shared_->key = key;

  auto shared = shared_;
  std::thread([shared] { RunWorker(shared); }).detach();
}

void ClientController::Stop() {
  if (shared_ == nullptr) {
    return;
  }

  SOCKET relay_socket = INVALID_SOCKET;
  SOCKET listener = INVALID_SOCKET;
  std::shared_ptr<rdp::net::Pump> pump;
  {
    std::lock_guard<std::mutex> lock(shared_->mutex);
    shared_->stopping.store(true);
    relay_socket = shared_->relay_socket;
    listener = shared_->listener;
    shared_->listener = INVALID_SOCKET;
    pump = shared_->pump;
  }

  if (relay_socket != INVALID_SOCKET) {
    shutdown(relay_socket, SD_BOTH);
  }
  if (listener != INVALID_SOCKET) {
    // 监听句柄归 Stop 所有：worker 通过句柄比对避免重复关闭
    rdp::net::CloseSocket(listener);
  }
  if (pump != nullptr) {
    pump->Stop();
  }
}

bool ClientController::active() const {
  return shared_ != nullptr && !shared_->stopping.load();
}

std::wstring ClientController::LastError() const {
  if (shared_ == nullptr) {
    return {};
  }
  std::lock_guard<std::mutex> lock(shared_->mutex);
  return shared_->last_error;
}

bool ClientController::stalled(int threshold_ms) const {
  if (shared_ == nullptr) {
    return false;
  }
  std::shared_ptr<rdp::net::Pump> pump;
  {
    std::lock_guard<std::mutex> lock(shared_->mutex);
    pump = shared_->pump;
  }
  return pump != nullptr && pump->idle_ms() > threshold_ms;
}

bool ClientController::TakeInvitation(std::wstring* invitation) {
  if (shared_ == nullptr || invitation == nullptr) {
    return false;
  }
  std::lock_guard<std::mutex> lock(shared_->mutex);
  if (!shared_->invitation_ready) {
    return false;
  }
  shared_->invitation_ready = false;
  *invitation = std::move(shared_->invitation);
  shared_->invitation.clear();
  return true;
}

void ClientController::RunWorker(std::shared_ptr<Shared> shared) {
  auto post = [&shared](UINT message) {
    if (shared->notify != nullptr) {
      PostMessageW(shared->notify, message, static_cast<WPARAM>(shared->generation), 0);
    }
  };
  auto fail = [&shared, &post](const std::wstring& message) {
    if (shared->stopping.load()) {
      return;
    }
    {
      std::lock_guard<std::mutex> lock(shared->mutex);
      shared->last_error = message;
    }
    post(kClientErrorMessage);
  };
  // 监听句柄由 worker 创建并短暂登记到 Shared；关闭责任只落在一方
  auto release_listener = [&shared](SOCKET listener) {
    bool owned = false;
    {
      std::lock_guard<std::mutex> lock(shared->mutex);
      if (shared->listener == listener) {
        shared->listener = INVALID_SOCKET;
        owned = true;
      }
    }
    if (owned) {
      rdp::net::CloseSocket(listener);
    }
  };

  rdp::net::RelaySession relay;
  std::string error;
  CliLog("worker start host=%s port=%u key_len=%zu", shared->host.c_str(),
         static_cast<unsigned int>(shared->port), shared->key.size());
  if (!relay.Connect(shared->host, shared->port, 5000, &error)) {
    CliLog("connect failed: %s", error.c_str());
    fail(L"连接中转失败：" + Utf8ToWide(error));
    return;
  }
  CliLog("connect ok");
  {
    std::lock_guard<std::mutex> lock(shared->mutex);
    shared->relay_socket = relay.socket();
  }
  if (shared->stopping.load()) {
    return;
  }

  if (!relay.ConnectAsViewer(shared->key, 15000, &error)) {
    const int code = relay.last_error_code();
    CliLog("viewer connect failed code=%d error=%s", code, error.c_str());
    if (code == 503) {
      fail(L"被控端观看人数已满");
    } else if (code == 408) {
      fail(L"被控端未完成接入，请重试");
    } else if (code == 404) {
      fail(L"未找到被控端");
    } else {
      fail(L"配对失败：" + Utf8ToWide(error));
    }
    return;
  }
  if (shared->stopping.load()) {
    return;
  }
  CliLog("viewer connect ok");
  post(kClientPairedMessage);

  std::string line;
  if (!relay.ReadLine(&line, 20000, &error)) {
    CliLog("read invite line failed: %s", error.c_str());
    fail(L"等待被控端邀请失败：" + Utf8ToWide(error));
    return;
  }
  CliLog("invite line=%s", line.c_str());
  rdp::protocol::Message message;
  if (!rdp::protocol::ParseLine(line, &message)) {
    fail(L"邀请消息格式错误");
    return;
  }
  if (message.type == rdp::protocol::MessageType::kError) {
    fail(L"中转返回错误：" + Utf8ToWide(message.error_text));
    return;
  }
  if (message.type != rdp::protocol::MessageType::kInvite || message.invite_length == 0 ||
      message.invite_length > rdp::protocol::kMaxInviteLength) {
    fail(L"未收到有效的邀请票据");
    return;
  }

  std::string xml;
  if (!relay.ReadExact(message.invite_length, &xml, 20000, &error)) {
    fail(L"读取邀请票据失败：" + Utf8ToWide(error));
    return;
  }

  uint16_t loopback_port = 0;
  SOCKET listener = rdp::net::CreateLoopbackListener(&loopback_port, &error);
  if (listener == INVALID_SOCKET) {
    fail(L"创建本机回环监听失败：" + Utf8ToWide(error));
    return;
  }
  {
    std::lock_guard<std::mutex> lock(shared->mutex);
    if (shared->stopping.load()) {
      rdp::net::CloseSocket(listener);
      return;
    }
    shared->listener = listener;
  }

  std::string rewritten;
  if (!rdp::invitation::RewriteForLoopback(xml, "127.0.0.1", loopback_port, &rewritten)) {
    release_listener(listener);
    fail(L"邀请票据缺少可用的监听端点");
    return;
  }

  {
    std::lock_guard<std::mutex> lock(shared->mutex);
    shared->invitation = Utf8ToWide(rewritten);
    shared->invitation_ready = true;
  }
  CliLog("invitation ready loopback_port=%u", static_cast<unsigned int>(loopback_port));
  post(kClientInvitationMessage);

  // Viewer 在 UI 线程 Connect 后会回连本机监听
  SOCKET viewer_socket = rdp::net::AcceptWithTimeout(listener, 10000, &shared->stopping, &error);
  release_listener(listener);
  if (viewer_socket == INVALID_SOCKET) {
    CliLog("accept viewer failed: %s", error.c_str());
    fail(L"等待 Viewer 建立连接失败：" + Utf8ToWide(error));
    return;
  }
  CliLog("viewer connected");
  if (shared->stopping.load()) {
    rdp::net::CloseSocket(viewer_socket);
    return;
  }

  const std::string ack = rdp::protocol::MakeAck();
  if (!rdp::net::SendAll(relay.socket(), ack.data(), ack.size(), 10000, &error)) {
    rdp::net::CloseSocket(viewer_socket);
    fail(L"发送确认失败：" + Utf8ToWide(error));
    return;
  }

  const std::string buffered = relay.TakeBuffered();
  const SOCKET relay_socket = relay.ReleaseSocket();
  auto pump =
      std::make_shared<rdp::net::Pump>(relay_socket, viewer_socket, buffered, std::string(),
                                       rdp::config::PumpBufferSize());
  {
    std::lock_guard<std::mutex> lock(shared->mutex);
    if (shared->stopping.load()) {
      pump->Stop();
      pump->Join();
      return;
    }
    shared->relay_socket = INVALID_SOCKET;
    shared->pump = pump;
  }

  CliLog("pump start");
  pump->Start();
  post(kClientViewingMessage);
  pump->Join();
  CliLog("pump end");

  {
    std::lock_guard<std::mutex> lock(shared->mutex);
    shared->pump.reset();
  }
  if (!shared->stopping.load()) {
    post(kClientDisconnectedMessage);
  }
}

}  // namespace rdp::client
