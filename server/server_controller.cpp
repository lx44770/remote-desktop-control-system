#include "common/config.h"
#include "common/log.h"
#include "common/net_util.h"
#include "common/protocol.h"
#include "common/relay_session.h"

#include "server_controller.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <thread>

namespace rdp::server {
namespace {

std::string WideToUtf8(const std::wstring& text) {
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

// POC 临时诊断日志；正式实现移除
void CtrlLog(const char* format, ...) {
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
  const std::wstring path = std::wstring(temp) + L"rdp_r2_poc\\server_controller.log";
  HANDLE file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr,
                            OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return;
  }
  DWORD written = 0;
  WriteFile(file, buffer, static_cast<DWORD>(strlen(buffer)), &written, nullptr);
  CloseHandle(file);
}

// 解析中转控制行 "VIEWER <id>"，非法返回 0
uint32_t ParseViewerLine(const std::string& line) {
  constexpr char kPrefix[] = "VIEWER ";
  if (line.rfind(kPrefix, 0) != 0) {
    return 0;
  }
  const char* text = line.c_str() + sizeof(kPrefix) - 1;
  char* end = nullptr;
  const unsigned long value = std::strtoul(text, &end, 10);
  if (end == text || *end != '\0' || value == 0 || value > 0xFFFFFFFFul) {
    return 0;
  }
  return static_cast<uint32_t>(value);
}

}  // namespace

struct ServerController::Shared {
  HWND notify = nullptr;
  UINT generation = 0;
  std::string host;
  uint16_t port = 0;
  std::string key;

  std::mutex mutex;
  std::condition_variable condition;
  std::atomic<bool> stopping{false};
  bool invitation_ready = false;
  std::wstring invitation;
  std::string local_address;
  uint16_t local_port = 0;
  SOCKET control_socket = INVALID_SOCKET;
  std::map<uint32_t, std::shared_ptr<rdp::net::Pump>> pumps;
  std::wstring last_error;
  bool reconnect = false;
};

ServerController::ServerController(HWND notify) : notify_(notify) {
  shared_ = std::make_shared<Shared>();
  shared_->notify = notify_;
}

ServerController::~ServerController() {
  Stop();
}

void ServerController::Start(const std::string& host, uint16_t port, const std::string& key,
                             UINT generation, bool reconnect) {
  Stop();
  shared_ = std::make_shared<Shared>();
  shared_->notify = notify_;
  shared_->generation = generation;
  shared_->host = host;
  shared_->port = port;
  shared_->key = key;
  shared_->reconnect = reconnect;

  auto shared = shared_;
  std::thread([shared] { RunControlWorker(shared); }).detach();
}

void ServerController::Stop() {
  if (shared_ == nullptr) {
    return;
  }

  SOCKET control_socket = INVALID_SOCKET;
  {
    std::lock_guard<std::mutex> lock(shared_->mutex);
    shared_->stopping.store(true);
    shared_->invitation_ready = true;
    control_socket = shared_->control_socket;
  }
  shared_->condition.notify_all();

  if (control_socket != INVALID_SOCKET) {
    shutdown(control_socket, SD_BOTH);
  }
  StopPumps(shared_);
}

void ServerController::StopPumps(const std::shared_ptr<Shared>& shared) {
  std::map<uint32_t, std::shared_ptr<rdp::net::Pump>> pumps;
  {
    std::lock_guard<std::mutex> lock(shared->mutex);
    pumps.swap(shared->pumps);
  }
  for (auto& item : pumps) {
    if (item.second != nullptr) {
      item.second->Stop();
    }
  }
}

void ServerController::ProvideInvitation(const std::wstring& invitation,
                                         const std::string& local_address, uint16_t local_port) {
  if (shared_ == nullptr) {
    return;
  }
  {
    std::lock_guard<std::mutex> lock(shared_->mutex);
    shared_->invitation = invitation;
    shared_->local_address = local_address;
    shared_->local_port = local_port;
    shared_->invitation_ready = true;
  }
  shared_->condition.notify_all();
}

bool ServerController::active() const {
  return shared_ != nullptr && !shared_->stopping.load();
}

std::wstring ServerController::LastError() const {
  if (shared_ == nullptr) {
    return {};
  }
  std::lock_guard<std::mutex> lock(shared_->mutex);
  return shared_->last_error;
}

std::size_t ServerController::ViewerCount() const {
  if (shared_ == nullptr) {
    return 0;
  }
  std::lock_guard<std::mutex> lock(shared_->mutex);
  return shared_->pumps.size();
}

void ServerController::RunControlWorker(std::shared_ptr<Shared> shared) {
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
    post(kServerErrorMessage);
  };

  rdp::net::RelaySession control;
  std::string error;
  CtrlLog("control connect host=%s port=%u", shared->host.c_str(),
          static_cast<unsigned int>(shared->port));

  // 提权重启时旧进程可能仍占用密钥：409 时有限重试
  constexpr int kMaxReconnectAttempts = 30;
  constexpr int kReconnectDelayMs = 500;
  bool registered = false;
  int attempts = 0;
  for (;;) {
    if (!control.Connect(shared->host, shared->port, rdp::config::kConnectTimeoutMs, &error)) {
      CtrlLog("control connect failed: %s", error.c_str());
      fail(L"连接中转失败：" + Utf8ToWide(error));
      return;
    }
    CtrlLog("control connected");
    {
      std::lock_guard<std::mutex> lock(shared->mutex);
      shared->control_socket = control.socket();
    }

    if (control.RegisterServer(shared->key, rdp::config::kPairWaitMs, &error)) {
      registered = true;
      CtrlLog("register ok");
      break;
    }
    const int code = control.last_error_code();
    CtrlLog("register failed code=%d error=%s attempt=%d", code, error.c_str(), attempts);
    if (!shared->reconnect || code != 409 || attempts >= kMaxReconnectAttempts ||
        shared->stopping.load()) {
      fail(code == 409 ? L"密钥已被其他被控端占用" : L"注册到中转失败：" + Utf8ToWide(error));
      return;
    }
    ++attempts;
    control.Close();
    {
      std::lock_guard<std::mutex> lock(shared->mutex);
      shared->control_socket = INVALID_SOCKET;
    }
    Sleep(kReconnectDelayMs);
  }
  if (!registered) {
    return;
  }
  if (shared->stopping.load()) {
    return;
  }
  post(kServerPairedMessage);

  for (;;) {
    if (shared->stopping.load()) {
      break;
    }
    std::string line;
    bool timed_out = false;
    if (control.ReadLineIfAny(&line, rdp::config::kControlPollMs, &timed_out, &error)) {
      const uint32_t viewer_id = ParseViewerLine(line);
      CtrlLog("control line len=%zu viewer=%u", line.size(),
              static_cast<unsigned int>(viewer_id));
      if (viewer_id != 0) {
        std::thread([shared, viewer_id] { RunViewerSession(shared, viewer_id); }).detach();
      } else {
        rdp::log::Info(L"server: unexpected control line");
      }
      continue;
    }
    if (timed_out) {
      continue;
    }
    if (!shared->stopping.load()) {
      fail(L"与控制中转断开：" + Utf8ToWide(error));
    }
    break;
  }

  {
    std::lock_guard<std::mutex> lock(shared->mutex);
    shared->control_socket = INVALID_SOCKET;
  }
  StopPumps(shared);
}

void ServerController::RunViewerSession(std::shared_ptr<Shared> shared, uint32_t viewer_id) {
  auto post = [&shared](UINT message) {
    if (shared->notify != nullptr) {
      PostMessageW(shared->notify, message, static_cast<WPARAM>(shared->generation), 0);
    }
  };
  auto postViewer = [&shared](UINT message, uint32_t id) {
    if (shared->notify != nullptr) {
      PostMessageW(shared->notify, message, static_cast<WPARAM>(id),
                   static_cast<LPARAM>(shared->generation));
    }
  };

  if (shared->stopping.load()) {
    return;
  }

  std::string error;
  rdp::net::RelaySession relay;
  CtrlLog("viewer %u attach connect", viewer_id);
  if (!relay.Connect(shared->host, shared->port, rdp::config::kConnectTimeoutMs, &error)) {
    CtrlLog("viewer attach connect failed: %s", error.c_str());
    rdp::log::Info(L"server: viewer attach connect failed");
    return;
  }
  if (!relay.Attach(shared->key, viewer_id, rdp::config::kPairWaitMs, &error)) {
    CtrlLog("viewer attach rejected: %s", error.c_str());
    rdp::log::Info(L"server: viewer attach rejected");
    return;
  }
  CtrlLog("viewer %u attached", viewer_id);

  std::wstring invitation;
  std::string local_address;
  uint16_t local_port = 0;
  {
    std::unique_lock<std::mutex> lock(shared->mutex);
    const bool ready = shared->condition.wait_for(lock, std::chrono::seconds(20), [&shared] {
      return shared->stopping.load() || shared->invitation_ready;
    });
    if (!ready || shared->stopping.load()) {
      CtrlLog("viewer %u invitation wait failed ready=%d stopping=%d", viewer_id, ready ? 1 : 0,
              shared->stopping.load() ? 1 : 0);
      return;
    }
    invitation = shared->invitation;
    local_address = shared->local_address;
    local_port = shared->local_port;
  }

  const std::string invitation_utf8 = WideToUtf8(invitation);
  const std::string header = rdp::protocol::MakeInviteHeader(invitation_utf8.size());
  if (!rdp::net::SendAll(relay.socket(), header.data(), header.size(), 20000, &error) ||
      !rdp::net::SendAll(relay.socket(), invitation_utf8.data(), invitation_utf8.size(), 20000,
                         &error)) {
    CtrlLog("viewer %u send invitation failed: %s", viewer_id, error.c_str());
    rdp::log::Info(L"server: send invitation failed");
    return;
  }
  CtrlLog("viewer %u invitation sent", viewer_id);

  std::string line;
  if (!relay.ReadLine(&line, 20000, &error)) {
    CtrlLog("viewer %u ack failed: %s", viewer_id, error.c_str());
    rdp::log::Info(L"server: wait ack failed");
    return;
  }
  CtrlLog("viewer %u ack line=%s", viewer_id, line.c_str());
  rdp::protocol::Message message;
  if (!rdp::protocol::ParseLine(line, &message) ||
      message.type != rdp::protocol::MessageType::kAck) {
    rdp::log::Info(L"server: unexpected ack");
    return;
  }

  const std::string connect_address =
      local_address.empty() ? std::string("127.0.0.1") : local_address;
  // 先登记查看者编号，使随后的出席者加入事件能绑定到该主控
  postViewer(kServerViewerAttachedMessage, viewer_id);
  const SOCKET local_socket =
      rdp::net::ConnectWithTimeout(connect_address, local_port, 5000, &error);
  if (local_socket == INVALID_SOCKET) {
    CtrlLog("viewer %u local rdp connect failed: %s", viewer_id, error.c_str());
    postViewer(kServerViewerDetachedMessage, viewer_id);
    rdp::log::Info(L"server: connect local rdp failed");
    return;
  }
  CtrlLog("viewer %u local rdp connected", viewer_id);

  const std::string buffered = relay.TakeBuffered();
  const SOCKET relay_socket = relay.ReleaseSocket();
  auto pump =
      std::make_shared<rdp::net::Pump>(relay_socket, local_socket, buffered, std::string(),
                                       rdp::config::PumpBufferSize());
  {
    std::lock_guard<std::mutex> lock(shared->mutex);
    if (shared->stopping.load()) {
      pump->Stop();
      pump->Join();
      postViewer(kServerViewerDetachedMessage, viewer_id);
      return;
    }
    shared->pumps[viewer_id] = pump;
  }

  CtrlLog("viewer %u pump start", viewer_id);
  pump->Start();
  post(kServerViewingMessage);
  pump->Join();
  CtrlLog("viewer %u pump end", viewer_id);
  postViewer(kServerViewerDetachedMessage, viewer_id);

  {
    std::lock_guard<std::mutex> lock(shared->mutex);
    auto item = shared->pumps.find(viewer_id);
    if (item != shared->pumps.end() && item->second == pump) {
      shared->pumps.erase(item);
    }
  }
  if (!shared->stopping.load()) {
    post(kServerViewersChangedMessage);
  }
}

}  // namespace rdp::server
