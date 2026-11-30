#include "sharing_session.h"

#include "common/channel_codec.h"
#include "common/config.h"
#include "common/invitation.h"
#include "common/log.h"

#include <ocidl.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <cwchar>

namespace rdp::server {
namespace {

// rdpsharercom.dll 中的 RDPSession 类
const CLSID kSharingSessionClsid = {0x9B78F0E6,
                                    0x3E05,
                                    0x4A5B,
                                    {0xB2, 0xE8, 0xE7, 0x43, 0xA8, 0x95, 0x6B, 0x65}};

std::wstring BstrToWString(BSTR value) {
  if (value == nullptr) {
    return {};
  }
  return std::wstring(value, SysStringLen(value));
}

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

std::wstring FormatError(const wchar_t* prefix, HRESULT hr) {
  wchar_t buffer[160]{};
  swprintf_s(buffer, L"%s (0x%08X)", prefix, static_cast<unsigned int>(hr));
  return buffer;
}

std::wstring RemoteName(IRDPSRAPIAttendee* attendee) {
  BSTR name = nullptr;
  if (attendee == nullptr || FAILED(attendee->get_RemoteName(&name))) {
    return L"主控端";
  }
  std::wstring result = BstrToWString(name);
  SysFreeString(name);
  return result.empty() ? L"主控端" : result;
}

long AttendeeId(IRDPSRAPIAttendee* attendee) {
  long id = 0;
  if (attendee == nullptr || FAILED(attendee->get_Id(&id))) {
    return -1;
  }
  return id;
}

// POC 临时诊断日志；正式实现移除
void PocLog(const char* format, ...) {
  wchar_t enabled[8]{};
  if (GetEnvironmentVariableW(L"RDP_DIAG_LOG", enabled, 8) == 0) {
    return;
  }
  char buffer[512]{};
  va_list args;
  va_start(args, format);
  vsnprintf(buffer, sizeof(buffer), format, args);
  va_end(args);
  strcat_s(buffer, sizeof(buffer), "\r\n");

  wchar_t temp[MAX_PATH]{};
  if (GetTempPathW(MAX_PATH, temp) == 0) {
    return;
  }
  const std::wstring path = std::wstring(temp) + L"rdp_r2_poc\\server.log";
  HANDLE file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr,
                            OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return;
  }
  DWORD written = 0;
  WriteFile(file, buffer, static_cast<DWORD>(strlen(buffer)), &written, nullptr);
  CloseHandle(file);
}

}  // namespace

class SharingSession::EventSink : public IDispatch {
 public:
  explicit EventSink(SharingSession* owner) : owner_(owner) {}

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override {
    if (object == nullptr) {
      return E_POINTER;
    }
    if (riid == IID_IUnknown || riid == IID_IDispatch || riid == __uuidof(_IRDPSessionEvents)) {
      *object = static_cast<IDispatch*>(this);
      AddRef();
      return S_OK;
    }
    *object = nullptr;
    return E_NOINTERFACE;
  }

  ULONG STDMETHODCALLTYPE AddRef() override {
    return ++references_;
  }

  ULONG STDMETHODCALLTYPE Release() override {
    const ULONG references = --references_;
    if (references == 0) {
      delete this;
    }
    return references;
  }

  HRESULT STDMETHODCALLTYPE GetTypeInfoCount(UINT* count) override {
    if (count != nullptr) {
      *count = 0;
    }
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE GetTypeInfo(UINT, LCID, ITypeInfo**) override {
    return E_NOTIMPL;
  }

  HRESULT STDMETHODCALLTYPE GetIDsOfNames(REFIID, LPOLESTR*, UINT, LCID, DISPID*) override {
    return E_NOTIMPL;
  }

  HRESULT STDMETHODCALLTYPE Invoke(DISPID disp_id, REFIID, LCID, WORD, DISPPARAMS* params,
                                   VARIANT*, EXCEPINFO*, UINT*) override {
    if (params == nullptr) {
      return S_OK;
    }

    if (disp_id == DISPID_RDPSRAPI_EVENT_ON_VIRTUAL_CHANNEL_DATARECEIVED) {
      long attendee_id = -1;
      std::string frame;
      for (UINT i = 0; i < params->cArgs; ++i) {
        VARIANT& argument = params->rgvarg[i];
        if (argument.vt == VT_I4) {
          attendee_id = argument.lVal;
        } else if (argument.vt == VT_BSTR && argument.bstrVal != nullptr) {
          frame = WideToUtf8(BstrToWString(argument.bstrVal));
        }
      }
      PocLog("event 314 attendee=%ld len=%zu", attendee_id, frame.size());
      owner_->HandleChannelData(attendee_id, frame);
      return S_OK;
    }
    if (disp_id == DISPID_RDPSRAPI_EVENT_ON_VIRTUAL_CHANNEL_JOIN ||
        disp_id == DISPID_RDPSRAPI_EVENT_ON_VIRTUAL_CHANNEL_LEAVE ||
        disp_id == DISPID_RDPSRAPI_EVENT_ON_VIRTUAL_CHANNEL_SENDCOMPLETED) {
      PocLog("event channel disp=%ld args=%u", static_cast<long>(disp_id), params->cArgs);
      return S_OK;
    }

    Microsoft::WRL::ComPtr<IRDPSRAPIAttendee> attendee;
    long requested_level = CTRL_LEVEL_VIEW;
    for (UINT i = 0; i < params->cArgs; ++i) {
      VARIANT& argument = params->rgvarg[i];
      if (argument.vt == VT_DISPATCH && argument.pdispVal != nullptr) {
        argument.pdispVal->QueryInterface(__uuidof(IRDPSRAPIAttendee),
                                          reinterpret_cast<void**>(attendee.GetAddressOf()));
      } else if (argument.vt == VT_UNKNOWN && argument.punkVal != nullptr) {
        argument.punkVal->QueryInterface(__uuidof(IRDPSRAPIAttendee),
                                         reinterpret_cast<void**>(attendee.GetAddressOf()));
      } else if (argument.vt == VT_I4) {
        requested_level = argument.lVal;
      } else if (argument.vt == VT_INT) {
        requested_level = argument.intVal;
      } else if (argument.vt == VT_UI4) {
        requested_level = static_cast<long>(argument.ulVal);
      }
    }

    if (disp_id == DISPID_RDPSRAPI_EVENT_ON_ATTENDEE_CONNECTED ||
        disp_id == DISPID_RDPSRAPI_EVENT_ON_ATTENDEE_DISCONNECTED ||
        disp_id == DISPID_RDPSRAPI_EVENT_ON_CTRLLEVEL_CHANGE_REQUEST) {
      owner_->HandleEvent(static_cast<int>(disp_id), attendee, requested_level);
    }
    return S_OK;
  }

 private:
  std::atomic<ULONG> references_{1};
  SharingSession* owner_ = nullptr;
};

SharingSession::SharingSession() = default;

SharingSession::~SharingSession() {
  Close();
}

void SharingSession::SetEventCallback(EventCallback callback) {
  callback_ = std::move(callback);
}

void SharingSession::SetChannelDataCallback(ChannelDataCallback callback) {
  channel_callback_ = std::move(callback);
}

bool SharingSession::Open(std::wstring* invitation_text, std::string* local_address,
                          uint16_t* local_port, std::wstring* error) {
  Close();
  channel_error_.clear();

  HRESULT hr = CoCreateInstance(kSharingSessionClsid, nullptr, CLSCTX_INPROC_SERVER,
                                __uuidof(IRDPSRAPISharingSession),
                                reinterpret_cast<void**>(session_.GetAddressOf()));
  if (FAILED(hr)) {
    if (error != nullptr) {
      *error = FormatError(L"创建分享会话失败", hr);
    }
    return false;
  }

  hr = session_->Open();
  if (FAILED(hr)) {
    if (error != nullptr) {
      *error = FormatError(L"打开分享会话失败", hr);
    }
    Close();
    return false;
  }

  Microsoft::WRL::ComPtr<IRDPSRAPIInvitationManager> invitations;
  hr = session_->get_Invitations(&invitations);
  if (FAILED(hr) || invitations == nullptr) {
    if (error != nullptr) {
      *error = FormatError(L"获取邀请管理器失败", hr);
    }
    Close();
    return false;
  }

  BSTR auth = SysAllocString(L"RemoteDesktop");
  BSTR group = SysAllocString(L"RemoteDesktopGroup");
  BSTR password = SysAllocString(L"");
  hr = invitations->CreateInvitation(auth, group, password, rdp::config::kMaxViewers,
                                     &invitation_);
  SysFreeString(auth);
  SysFreeString(group);
  SysFreeString(password);
  if (FAILED(hr) || invitation_ == nullptr) {
    if (error != nullptr) {
      *error = FormatError(L"创建邀请失败", hr);
    }
    Close();
    return false;
  }

  // 侧信道须在主控连接前创建；失败不阻断看屏与控制
  Microsoft::WRL::ComPtr<IRDPSRAPIVirtualChannelManager> channel_manager;
  hr = session_->get_VirtualChannelManager(&channel_manager);
  if (SUCCEEDED(hr) && channel_manager != nullptr) {
    const struct {
      CHANNEL_PRIORITY priority;
      unsigned long flags;
    } attempts[] = {
        {CHANNEL_PRIORITY_MED, CHANNEL_FLAGS_LEGACY},
        {CHANNEL_PRIORITY_MED, 0},
        {CHANNEL_PRIORITY_MED, CHANNEL_FLAGS_UNCOMPRESSED},
        {CHANNEL_PRIORITY_LO, CHANNEL_FLAGS_DYNAMIC},
    };
    HRESULT last = E_FAIL;
    for (const auto& attempt : attempts) {
      channel_.Reset();
      BSTR channel_name = SysAllocString(L"RDPCTL");
      last = channel_manager->CreateVirtualChannel(channel_name, attempt.priority, attempt.flags,
                                                   channel_.GetAddressOf());
      SysFreeString(channel_name);
      if (SUCCEEDED(last)) {
        channel_legacy_ = (attempt.flags & CHANNEL_FLAGS_LEGACY) != 0;
        channel_info_ = L"flags=" + std::to_wstring(attempt.flags) +
                        L" prio=" + std::to_wstring(static_cast<int>(attempt.priority));
        PocLog("channel created flags=%lu prio=%d", attempt.flags,
               static_cast<int>(attempt.priority));
        break;
      }
    }
    if (FAILED(last)) {
      channel_.Reset();
      channel_error_ = FormatError(L"创建 RDPCTL 通道失败", last);
      rdp::log::Warn(L"server: create RDPCTL channel failed");
    } else {
      channel_error_.clear();
    }
  } else {
    channel_error_ = FormatError(L"获取虚拟通道管理器失败", hr);
    rdp::log::Warn(L"server: virtual channel manager unavailable");
  }

  BSTR connection = nullptr;
  hr = invitation_->get_ConnectionString(&connection);
  if (FAILED(hr) || connection == nullptr) {
    if (error != nullptr) {
      *error = FormatError(L"读取票据失败", hr);
    }
    SysFreeString(connection);
    Close();
    return false;
  }
  const std::wstring xml = BstrToWString(connection);
  SysFreeString(connection);

  rdp::invitation::Listener listener;
  if (!rdp::invitation::ParsePreferredListener(WideToUtf8(xml), &listener)) {
    if (error != nullptr) {
      *error = L"票据解析失败，未找到监听端点";
    }
    Close();
    return false;
  }

  Microsoft::WRL::ComPtr<IConnectionPointContainer> container;
  hr = session_.As(&container);
  if (FAILED(hr) || container == nullptr) {
    if (error != nullptr) {
      *error = FormatError(L"获取连接点容器失败", hr);
    }
    Close();
    return false;
  }
  hr = container->FindConnectionPoint(__uuidof(_IRDPSessionEvents),
                                     connection_point_.GetAddressOf());
  if (FAILED(hr) || connection_point_ == nullptr) {
    if (error != nullptr) {
      *error = FormatError(L"查找分享事件失败", hr);
    }
    Close();
    return false;
  }

  sink_.Attach(new EventSink(this));
  hr = connection_point_->Advise(sink_.Get(), &cookie_);
  if (FAILED(hr)) {
    if (error != nullptr) {
      *error = FormatError(L"订阅分享事件失败", hr);
    }
    Close();
    return false;
  }

  if (invitation_text != nullptr) {
    *invitation_text = xml;
  }
  if (local_address != nullptr) {
    *local_address = listener.address;
  }
  if (local_port != nullptr) {
    *local_port = listener.port;
  }
  return true;
}

void SharingSession::Close() {
  if (connection_point_ != nullptr && cookie_ != 0) {
    connection_point_->Unadvise(cookie_);
    cookie_ = 0;
  }
  sink_.Reset();
  invitation_.Reset();
  channel_.Reset();
  if (session_ != nullptr) {
    session_->Close();
  }
  session_.Reset();
  connection_point_.Reset();
  attendees_.clear();
  viewer_attendees_.clear();
  pending_viewers_.clear();
  // 注意：不清空 channel_callback_，Open() 内部的 Close() 会先执行
  channel_error_.clear();
  channel_info_.clear();
  controller_id_.store(-1);
}

bool SharingSession::SetAllowControl(bool allow, std::wstring* error) {
  allow_control_ = allow;
  const bool ok = UpdateControlLevels();
  if (!ok && error != nullptr) {
    *error = L"设置控制权限失败";
  }
  return ok;
}

// 同时可看、同一时刻仅最早加入的出席者可键鼠控制
bool SharingSession::UpdateControlLevels() {
  const long controller_id =
      (allow_control_ && !attendees_.empty()) ? AttendeeId(attendees_.front().Get()) : -1;
  controller_id_.store(controller_id);
  bool ok = true;
  for (std::size_t index = 0; index < attendees_.size(); ++index) {
    auto& attendee = attendees_[index];
    if (attendee == nullptr) {
      continue;
    }
    const CTRL_LEVEL level =
        (allow_control_ && index == 0) ? CTRL_LEVEL_INTERACTIVE : CTRL_LEVEL_VIEW;
    if (FAILED(attendee->put_ControlLevel(level))) {
      ok = false;
    }
  }
  return ok;
}

void SharingSession::ExpectViewer(unsigned int viewer_id) {
  pending_viewers_.push_back(viewer_id);
}

void SharingSession::HandleChannelData(long attendee_id, const std::string& frame) {
  PocLog("HandleChannelData attendee=%ld len=%zu cb=%d", attendee_id, frame.size(),
         channel_callback_ ? 1 : 0);
  if (channel_callback_ && attendee_id >= 0 && !frame.empty()) {
    channel_callback_(attendee_id, frame);
  }
}

bool SharingSession::SendChannelData(long attendee_id, std::uint32_t msg_id,
                                     const std::string& payload, std::wstring* error) {
  if (channel_ == nullptr) {
    if (error != nullptr) {
      *error = L"侧信道不可用";
    }
    return false;
  }

  std::vector<std::string> frames;
  std::string encode_error;
  if (!rdp::channel::EncodeFrames(msg_id, payload, &frames, &encode_error)) {
    if (error != nullptr) {
      *error = L"指令分帧失败";
    }
    return false;
  }

  for (const auto& frame : frames) {
    const std::wstring wide(frame.begin(), frame.end());
    BSTR data = SysAllocStringLen(wide.c_str(), static_cast<UINT>(wide.size()));
    if (data == nullptr) {
      if (error != nullptr) {
        *error = L"内存不足";
      }
      return false;
    }
    const HRESULT hr = channel_->SendData(data, attendee_id, 0);
    SysFreeString(data);
    if (FAILED(hr)) {
      if (error != nullptr) {
        *error = FormatError(L"发送侧信道数据失败", hr);
      }
      return false;
    }
  }
  return true;
}

bool SharingSession::SendChannelRaw(long attendee_id, const std::string& message,
                                    std::wstring* error) {
  if (channel_ == nullptr) {
    if (error != nullptr) {
      *error = L"侧信道不可用";
    }
    return false;
  }
  if (message.empty()) {
    return true;
  }
  // R3 裸帧为 ASCII（base64/数字），逐字符转宽即可
  const std::wstring wide(message.begin(), message.end());
  BSTR data = SysAllocStringLen(wide.c_str(), static_cast<UINT>(wide.size()));
  if (data == nullptr) {
    if (error != nullptr) {
      *error = L"内存不足";
    }
    return false;
  }
  const HRESULT hr = channel_->SendData(data, attendee_id, 0);
  SysFreeString(data);
  if (FAILED(hr)) {
    if (error != nullptr) {
      *error = FormatError(L"发送传输数据失败", hr);
    }
    return false;
  }
  return true;
}

long SharingSession::TerminateViewer(unsigned int viewer_id) {
  auto item = viewer_attendees_.find(viewer_id);
  if (item == viewer_attendees_.end()) {
    // 尚未绑定出席者：从等待队列移除即可
    for (auto it = pending_viewers_.begin(); it != pending_viewers_.end(); ++it) {
      if (*it == viewer_id) {
        pending_viewers_.erase(it);
        break;
      }
    }
    return -1;
  }

  long attendee_id = -1;
  auto attendee = item->second;
  viewer_attendees_.erase(item);
  if (attendee != nullptr) {
    attendee_id = AttendeeId(attendee.Get());
    attendees_.erase(
        std::remove_if(attendees_.begin(), attendees_.end(),
                       [attendee_id](const auto& current) {
                         return AttendeeId(current.Get()) == attendee_id;
                       }),
        attendees_.end());
    attendee->TerminateConnection();
  }
  UpdateControlLevels();
  return attendee_id;
}

void SharingSession::HandleEvent(int event_id, Microsoft::WRL::ComPtr<IRDPSRAPIAttendee> attendee,
                                 long requested_level) {
  if (attendee == nullptr) {
    return;
  }

  const long id = AttendeeId(attendee.Get());
  if (event_id == DISPID_RDPSRAPI_EVENT_ON_ATTENDEE_CONNECTED) {
    const bool exists = std::any_of(attendees_.begin(), attendees_.end(),
                                    [id](const auto& item) { return AttendeeId(item.Get()) == id; });
    if (!exists) {
      attendees_.push_back(attendee);
    }
    if (!pending_viewers_.empty()) {
      viewer_attendees_[pending_viewers_.front()] = attendee;
      pending_viewers_.pop_front();
    }
    if (channel_ == nullptr && session_ != nullptr) {
      // 部分系统仅在会话有出席者后才允许创建通道；此处补一次尝试
      Microsoft::WRL::ComPtr<IRDPSRAPIVirtualChannelManager> manager;
      if (SUCCEEDED(session_->get_VirtualChannelManager(&manager)) && manager != nullptr) {
        BSTR name = SysAllocString(L"RDPCTL");
        const HRESULT channel_hr =
            manager->CreateVirtualChannel(name, CHANNEL_PRIORITY_MED, 0, channel_.GetAddressOf());
        SysFreeString(name);
        if (SUCCEEDED(channel_hr)) {
          channel_error_.clear();
          channel_legacy_ = false;
          channel_info_ = L"flags=0 prio=1 (late)";
        } else {
          channel_.Reset();
          channel_error_ = FormatError(L"出席者加入后创建通道失败", channel_hr);
        }
      }
    }
    if (channel_ != nullptr) {
      const HRESULT access = channel_->SetAccess(id, CHANNEL_ACCESS_ENUM_SENDRECEIVE);
      PocLog("SetAccess attendee=%ld hr=0x%08X", id, static_cast<unsigned int>(access));
    }
    UpdateControlLevels();
    const CTRL_LEVEL level =
        (allow_control_ && AttendeeId(attendees_.front().Get()) == id) ? CTRL_LEVEL_INTERACTIVE
                                                                      : CTRL_LEVEL_VIEW;
    if (callback_) {
      callback_(SharingEvent::kAttendeeConnected, RemoteName(attendee.Get()), level);
    }
    return;
  }

  if (event_id == DISPID_RDPSRAPI_EVENT_ON_ATTENDEE_DISCONNECTED) {
    attendees_.erase(
        std::remove_if(attendees_.begin(), attendees_.end(),
                       [id](const auto& item) { return AttendeeId(item.Get()) == id; }),
        attendees_.end());
    for (auto it = viewer_attendees_.begin(); it != viewer_attendees_.end(); ++it) {
      if (AttendeeId(it->second.Get()) == id) {
        viewer_attendees_.erase(it);
        break;
      }
    }
    UpdateControlLevels();
    if (callback_) {
      callback_(SharingEvent::kAttendeeDisconnected, RemoteName(attendee.Get()), CTRL_LEVEL_NONE);
    }
    return;
  }

  if (event_id == DISPID_RDPSRAPI_EVENT_ON_CTRLLEVEL_CHANGE_REQUEST) {
    const bool is_controller = allow_control_ && !attendees_.empty() &&
                               AttendeeId(attendees_.front().Get()) == id;
    const long level = (is_controller && requested_level >= CTRL_LEVEL_INTERACTIVE)
                           ? CTRL_LEVEL_INTERACTIVE
                           : CTRL_LEVEL_VIEW;
    attendee->put_ControlLevel(static_cast<CTRL_LEVEL>(level));
    if (callback_) {
      callback_(SharingEvent::kControlLevelChanged, RemoteName(attendee.Get()), level);
    }
  }
}

}  // namespace rdp::server
