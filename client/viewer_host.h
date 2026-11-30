#pragma once

#include <windows.h>
#include <rdpencomapi.h>
#include <wrl/client.h>

#include <functional>
#include <string>
#include <vector>

namespace rdp::client {

// 在主控 UI 线程（STA）内嵌入 IRDPSRAPIViewer ActiveX 控件。
// 宿主优先使用系统 atl.dll 的 AtlAxWin 窗口类；不可用时返回明确错误。
class ViewerHost {
 public:
  using ChannelFrameCallback = std::function<void(const std::string& frame)>;

  ViewerHost();
  ~ViewerHost();

  ViewerHost(const ViewerHost&) = delete;
  ViewerHost& operator=(const ViewerHost&) = delete;

  bool Create(HWND parent, const RECT& bounds, std::wstring* error);
  void SetBounds(const RECT& bounds);
  // R5 双屏：按显示器裁剪聚焦；monitor 等于 virtual_desktop 时恢复整屏
  bool SetFocusMonitor(const RECT& virtual_desktop, const RECT& monitor);
  void ResetFocus();
  bool focus_active() const { return focus_active_; }
  bool Connect(const std::wstring& invitation, const std::wstring& name, std::wstring* error);
  void Disconnect();
  bool created() const { return host_window_ != nullptr; }

  void SetChannelFrameCallback(ChannelFrameCallback callback);
  bool channel_ready() const { return channel_ != nullptr; }
  bool SendChannelFrames(const std::vector<std::string>& frames, std::wstring* error);
  // 发送单条裸消息（R3 传输帧）
  bool SendChannelMessage(const std::string& message, std::wstring* error);

 private:
  class EventSink;

  bool CreateChannel(std::wstring* error);
  void HandleChannelFrame(const std::string& frame);

  HWND parent_ = nullptr;
  HWND host_window_ = nullptr;
  RECT last_bounds_{};
  RECT focus_virtual_{};
  RECT focus_monitor_{};
  bool focus_active_ = false;
  Microsoft::WRL::ComPtr<IRDPSRAPIViewer> viewer_;
  Microsoft::WRL::ComPtr<IRDPSRAPIVirtualChannel> channel_;
  Microsoft::WRL::ComPtr<IConnectionPoint> channel_connection_point_;
  Microsoft::WRL::ComPtr<IDispatch> channel_sink_;
  DWORD channel_cookie_ = 0;
  ChannelFrameCallback channel_callback_;
};

}  // namespace rdp::client
