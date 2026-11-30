#pragma once

#include <windows.h>

#include <cstdint>
#include <memory>
#include <string>

namespace rdp::client {

constexpr UINT kClientPairedMessage = WM_APP + 21;
constexpr UINT kClientInvitationMessage = WM_APP + 22;
constexpr UINT kClientViewingMessage = WM_APP + 23;
constexpr UINT kClientErrorMessage = WM_APP + 24;
constexpr UINT kClientDisconnectedMessage = WM_APP + 25;

// 主控网络线程：连接中转 → 配对 → 收 INVITE → 本机监听并改写票据
// → 等待 Viewer 回连 → 发 ACK → 双向泵。
class ClientController {
 public:
  explicit ClientController(HWND notify);
  ~ClientController();

  ClientController(const ClientController&) = delete;
  ClientController& operator=(const ClientController&) = delete;

  void Start(const std::string& host, uint16_t port, const std::string& key, UINT generation);
  void Stop();
  bool active() const;
  std::wstring LastError() const;
  // 链路仍在但数据流停滞超过阈值（弱网卡顿提示用）
  bool stalled(int threshold_ms) const;
  // 取出改写后的票据（仅一次）；由 UI 线程创建并连接 Viewer
  bool TakeInvitation(std::wstring* invitation);

 private:
  struct Shared;
  static void RunWorker(std::shared_ptr<Shared> shared);

  HWND notify_ = nullptr;
  std::shared_ptr<Shared> shared_;
};

}  // namespace rdp::client
