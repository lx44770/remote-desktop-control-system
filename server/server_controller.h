#pragma once

#include <windows.h>

#include <cstdint>
#include <memory>
#include <string>

namespace rdp::server {

constexpr UINT kServerPairedMessage = WM_APP + 11;
constexpr UINT kServerViewingMessage = WM_APP + 12;
constexpr UINT kServerErrorMessage = WM_APP + 13;
constexpr UINT kServerDisconnectedMessage = WM_APP + 14;
constexpr UINT kServerViewersChangedMessage = WM_APP + 15;
constexpr UINT kServerViewerAttachedMessage = WM_APP + 16;
constexpr UINT kServerViewerDetachedMessage = WM_APP + 17;

class ServerController {
 public:
  explicit ServerController(HWND notify);
  ~ServerController();

  ServerController(const ServerController&) = delete;
  ServerController& operator=(const ServerController&) = delete;

  void Start(const std::string& host, uint16_t port, const std::string& key, UINT generation,
             bool reconnect = false);
  void Stop();
  void ProvideInvitation(const std::wstring& invitation, const std::string& local_address,
                         uint16_t local_port);
  bool active() const;
  std::wstring LastError() const;
  // 当前在线的数据泵数量（约等于已接入主控数）
  std::size_t ViewerCount() const;

 private:
  struct Shared;
  static void RunControlWorker(std::shared_ptr<Shared> shared);
  static void RunViewerSession(std::shared_ptr<Shared> shared, uint32_t viewer_id);
  static void StopPumps(const std::shared_ptr<Shared>& shared);

  HWND notify_ = nullptr;
  std::shared_ptr<Shared> shared_;
};

}  // namespace rdp::server
