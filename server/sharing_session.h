#pragma once

#include <windows.h>
#include <rdpencomapi.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdint>
#include <deque>
#include <map>
#include <functional>
#include <string>
#include <vector>

namespace rdp::server {

enum class SharingEvent {
  kAttendeeConnected,
  kAttendeeDisconnected,
  kControlLevelChanged,
};

class SharingSession {
 public:
  using EventCallback =
      std::function<void(SharingEvent event, const std::wstring& remote_name, long control_level)>;
  using ChannelDataCallback = std::function<void(long attendee_id, const std::string& frame)>;

  SharingSession();
  ~SharingSession();

  SharingSession(const SharingSession&) = delete;
  SharingSession& operator=(const SharingSession&) = delete;

  void SetEventCallback(EventCallback callback);
  // 侧信道（RDPCTL）收到的原始帧；回调可能不在 UI 线程，调用方需自行投递
  void SetChannelDataCallback(ChannelDataCallback callback);
  bool Open(std::wstring* invitation, std::string* local_address, uint16_t* local_port,
            std::wstring* error);
  void Close();
  bool SetAllowControl(bool allow, std::wstring* error);
  bool allow_control() const { return allow_control_; }
  // 当前在线出席者数量
  std::size_t attendee_count() const { return attendees_.size(); }
  // 授权开启且至少一位出席者时，最早加入者持有控制权
  bool has_controller() const { return allow_control_ && !attendees_.empty(); }
  // 当前控制者出席者 id；无控制者返回 -1
  long controller_attendee_id() const { return controller_id_.load(); }
  bool has_side_channel() const { return channel_ != nullptr; }
  const std::wstring& channel_error() const { return channel_error_; }
  const std::wstring& channel_info() const { return channel_info_; }
  // 在 UI 线程调用；将一条逻辑消息分帧发送给指定出席者（msg_id 由调用方保留）
  bool SendChannelData(long attendee_id, std::uint32_t msg_id, const std::string& payload,
                       std::wstring* error);
  // 发送一条裸消息（R3 传输帧，不套 RD2 分帧）；消息过长由调用方控制
  bool SendChannelRaw(long attendee_id, const std::string& message, std::wstring* error);
  bool channel_legacy() const { return channel_legacy_; }
  // 数据泵启动前登记查看者编号，下一次出席者加入时绑定
  void ExpectViewer(unsigned int viewer_id);
  // 中继侧 viewer 断开：移除对应出席者并返回其 attendee id（无匹配返回 -1）
  long TerminateViewer(unsigned int viewer_id);

 private:
  class EventSink;

  void HandleEvent(int event_id, Microsoft::WRL::ComPtr<IRDPSRAPIAttendee> attendee,
                   long requested_level);
  void HandleChannelData(long attendee_id, const std::string& frame);
  // 按“仅最早出席者可控制”重算所有出席者的控制级别
  bool UpdateControlLevels();

  Microsoft::WRL::ComPtr<IRDPSRAPISharingSession> session_;
  Microsoft::WRL::ComPtr<IRDPSRAPIInvitation> invitation_;
  Microsoft::WRL::ComPtr<IRDPSRAPIVirtualChannel> channel_;
  Microsoft::WRL::ComPtr<IConnectionPoint> connection_point_;
  Microsoft::WRL::ComPtr<IDispatch> sink_;
  DWORD cookie_ = 0;
  EventCallback callback_;
  ChannelDataCallback channel_callback_;
  std::wstring channel_error_;
  std::wstring channel_info_;
  std::atomic<long> controller_id_{-1};
  bool allow_control_ = false;
  bool channel_legacy_ = false;
  std::vector<Microsoft::WRL::ComPtr<IRDPSRAPIAttendee>> attendees_;
  // 查看者编号 → 出席者；以及等待绑定的查看者队列
  std::map<unsigned int, Microsoft::WRL::ComPtr<IRDPSRAPIAttendee>> viewer_attendees_;
  std::deque<unsigned int> pending_viewers_;
};

}  // namespace rdp::server
