#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "viewer_host.h"

#include "common/log.h"

#include <ocidl.h>

#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace rdp::client {
namespace {

// rdpviewerax.dll 中的 RDPViewer 类（ActiveX，无 ProgID）
constexpr wchar_t kViewerClsid[] = L"{32be5ed2-5c86-480f-a914-0ff8885a1b3f}";

using AtlAxWinInitFn = BOOL(WINAPI*)();
using AtlAxGetControlFn = HRESULT(WINAPI*)(HWND, IUnknown**);

struct AtlApi {
  HMODULE module = nullptr;
  AtlAxWinInitFn init = nullptr;
  AtlAxGetControlFn get_control = nullptr;
  bool ready = false;
};

// 仅在 UI 线程调用；atl.dll 在进程内常驻，避免控件宿主类被反复注册/注销
AtlApi& GetAtlApi() {
  static AtlApi api;
  static bool attempted = false;
  if (attempted) {
    return api;
  }
  attempted = true;

  api.module = LoadLibraryW(L"atl.dll");
  if (api.module == nullptr) {
    rdp::log::Warn(L"client: atl.dll not available");
    return api;
  }
  api.init = reinterpret_cast<AtlAxWinInitFn>(GetProcAddress(api.module, "AtlAxWinInit"));
  api.get_control =
      reinterpret_cast<AtlAxGetControlFn>(GetProcAddress(api.module, "AtlAxGetControl"));
  if (api.init == nullptr || api.get_control == nullptr) {
    rdp::log::Warn(L"client: atl.dll exports missing");
    return api;
  }
  api.ready = api.init() != FALSE;
  if (!api.ready) {
    rdp::log::Warn(L"client: AtlAxWinInit failed");
  }
  return api;
}

std::wstring FormatHresult(const wchar_t* prefix, HRESULT hr) {
  wchar_t buffer[160]{};
  swprintf_s(buffer, L"%s (0x%08X)", prefix, static_cast<unsigned int>(hr));
  return buffer;
}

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
  const std::wstring path = std::wstring(temp) + L"rdp_r2_poc\\client.log";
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

class ViewerHost::EventSink : public IDispatch {
 public:
  explicit EventSink(ViewerHost* owner) : owner_(owner) {}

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

  ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }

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

  HRESULT STDMETHODCALLTYPE GetTypeInfo(UINT, LCID, ITypeInfo**) override { return E_NOTIMPL; }

  HRESULT STDMETHODCALLTYPE GetIDsOfNames(REFIID, LPOLESTR*, UINT, LCID, DISPID*) override {
    return E_NOTIMPL;
  }

  HRESULT STDMETHODCALLTYPE Invoke(DISPID disp_id, REFIID, LCID, WORD, DISPPARAMS* params,
                                   VARIANT*, EXCEPINFO*, UINT*) override {
    PocLog("viewer event disp=%ld args=%u", static_cast<long>(disp_id),
           params != nullptr ? params->cArgs : 0);
    if (disp_id != DISPID_RDPSRAPI_EVENT_ON_VIRTUAL_CHANNEL_DATARECEIVED || params == nullptr) {
      return S_OK;
    }
    for (UINT i = 0; i < params->cArgs; ++i) {
      VARIANT& argument = params->rgvarg[i];
      if (argument.vt == VT_BSTR && argument.bstrVal != nullptr) {
        owner_->HandleChannelFrame(WideToUtf8(BstrToWString(argument.bstrVal)));
        break;
      }
    }
    return S_OK;
  }

 private:
  std::atomic<ULONG> references_{1};
  ViewerHost* owner_ = nullptr;
};

ViewerHost::ViewerHost() = default;

ViewerHost::~ViewerHost() {
  Disconnect();
}

bool ViewerHost::Create(HWND parent, const RECT& bounds, std::wstring* error) {
  parent_ = parent;
  if (host_window_ != nullptr) {
    SetBounds(bounds);
    return true;
  }

  const AtlApi& api = GetAtlApi();
  if (!api.ready) {
    if (error != nullptr) {
      *error = L"当前系统缺少 ActiveX 宿主组件（atl.dll），无法显示远程桌面";
    }
    return false;
  }

  host_window_ = CreateWindowExW(
      0, L"AtlAxWin", kViewerClsid, WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, bounds.left,
      bounds.top, bounds.right - bounds.left, bounds.bottom - bounds.top, parent, nullptr,
      GetModuleHandleW(nullptr), nullptr);
  if (host_window_ == nullptr) {
    if (error != nullptr) {
      wchar_t buffer[160]{};
      swprintf_s(buffer, L"创建 Viewer 宿主窗口失败 (0x%08X)",
                 static_cast<unsigned int>(GetLastError()));
      *error = buffer;
    }
    return false;
  }

  IUnknown* control = nullptr;
  HRESULT hr = api.get_control(host_window_, &control);
  if (FAILED(hr) || control == nullptr) {
    DestroyWindow(host_window_);
    host_window_ = nullptr;
    if (error != nullptr) {
      *error = FormatHresult(L"创建 Viewer 控件失败", hr);
    }
    return false;
  }

  hr = control->QueryInterface(__uuidof(IRDPSRAPIViewer),
                               reinterpret_cast<void**>(viewer_.GetAddressOf()));
  control->Release();
  if (FAILED(hr) || viewer_ == nullptr) {
    viewer_.Reset();
    DestroyWindow(host_window_);
    host_window_ = nullptr;
    if (error != nullptr) {
      *error = FormatHresult(L"获取 Viewer 接口失败", hr);
    }
    return false;
  }

  viewer_->put_SmartSizing(VARIANT_TRUE);
  BSTR waiting = SysAllocString(L"正在建立桌面连接…");
  if (waiting != nullptr) {
    viewer_->put_DisconnectedText(waiting);
    SysFreeString(waiting);
  }

  // 通道必须在 Connect 前创建；失败只影响侧信道，不影响看屏
  std::wstring channel_error;
  if (!CreateChannel(&channel_error)) {
    rdp::log::Warn(L"client: create RDPCTL channel failed");
  }

  ShowWindow(host_window_, SW_SHOW);
  return true;
}

bool ViewerHost::CreateChannel(std::wstring* error) {
  if (viewer_ == nullptr) {
    if (error != nullptr) {
      *error = L"Viewer 尚未创建";
    }
    return false;
  }
  if (channel_ != nullptr) {
    return true;
  }

  // 诊断开关：强制侧信道不可用，用于验证“仅看屏”降级路径
  wchar_t disabled[8]{};
  if (GetEnvironmentVariableW(L"RDP_NO_CHANNEL", disabled, 8) > 0 && disabled[0] == L'1') {
    if (error != nullptr) {
      *error = L"侧信道已被 RDP_NO_CHANNEL 禁用";
    }
    return false;
  }

  Microsoft::WRL::ComPtr<IRDPSRAPIVirtualChannelManager> manager;
  HRESULT hr = viewer_->get_VirtualChannelManager(&manager);
  if (FAILED(hr) || manager == nullptr) {
    if (error != nullptr) {
      *error = FormatHresult(L"获取虚拟通道管理器失败", hr);
    }
    return false;
  }

  const unsigned long attempts[] = {CHANNEL_FLAGS_LEGACY, 0, CHANNEL_FLAGS_UNCOMPRESSED,
                                    CHANNEL_FLAGS_DYNAMIC};
  BSTR name = SysAllocString(L"RDPCTL");
  HRESULT last = E_FAIL;
  for (const unsigned long flags : attempts) {
    channel_.Reset();
    last = manager->CreateVirtualChannel(name, CHANNEL_PRIORITY_MED, flags,
                                         channel_.GetAddressOf());
    if (SUCCEEDED(last)) {
      PocLog("client channel created flags=%lu", flags);
      break;
    }
    PocLog("client channel flags=%lu failed hr=0x%08X", flags,
           static_cast<unsigned int>(last));
  }
  SysFreeString(name);
  if (FAILED(last) || channel_ == nullptr) {
    channel_.Reset();
    if (error != nullptr) {
      *error = FormatHresult(L"创建虚拟通道失败", last);
    }
    return false;
  }

  Microsoft::WRL::ComPtr<IConnectionPointContainer> container;
  hr = viewer_.As(&container);
  if (FAILED(hr) || container == nullptr) {
    channel_.Reset();
    if (error != nullptr) {
      *error = FormatHresult(L"获取 Viewer 连接点容器失败", hr);
    }
    return false;
  }
  hr = container->FindConnectionPoint(__uuidof(_IRDPSessionEvents),
                                      channel_connection_point_.GetAddressOf());
  if (FAILED(hr) || channel_connection_point_ == nullptr) {
    channel_.Reset();
    if (error != nullptr) {
      *error = FormatHresult(L"订阅 Viewer 事件失败", hr);
    }
    return false;
  }

  channel_sink_.Attach(new EventSink(this));
  hr = channel_connection_point_->Advise(channel_sink_.Get(), &channel_cookie_);
  if (FAILED(hr)) {
    channel_cookie_ = 0;
    channel_sink_.Reset();
    channel_connection_point_.Reset();
    channel_.Reset();
    if (error != nullptr) {
      *error = FormatHresult(L"订阅虚拟通道事件失败", hr);
    }
    return false;
  }
  return true;
}

void ViewerHost::SetChannelFrameCallback(ChannelFrameCallback callback) {
  channel_callback_ = std::move(callback);
}

void ViewerHost::HandleChannelFrame(const std::string& frame) {
  if (channel_callback_ && !frame.empty()) {
    channel_callback_(frame);
  }
}

bool ViewerHost::SendChannelFrames(const std::vector<std::string>& frames, std::wstring* error) {
  if (channel_ == nullptr) {
    if (error != nullptr) {
      *error = L"侧信道不可用";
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
    // Viewer 侧上行目标是服务端（HOST=0）；POC 若失败再尝试 EVERYONE
    HRESULT hr = channel_->SendData(data, CONST_ATTENDEE_ID_HOST, 0);
    if (FAILED(hr)) {
      PocLog("client SendData host failed hr=0x%08X", static_cast<unsigned int>(hr));
      hr = channel_->SendData(data, CONST_ATTENDEE_ID_EVERYONE, 0);
    }
    PocLog("client SendData len=%zu hr=0x%08X", frame.size(), static_cast<unsigned int>(hr));
    SysFreeString(data);
    if (FAILED(hr)) {
      if (error != nullptr) {
        *error = FormatHresult(L"发送侧信道数据失败", hr);
      }
      return false;
    }
  }
  return true;
}

bool ViewerHost::SendChannelMessage(const std::string& message, std::wstring* error) {
  std::vector<std::string> frames;
  frames.push_back(message);
  return SendChannelFrames(frames, error);
}

void ViewerHost::SetBounds(const RECT& bounds) {
  last_bounds_ = bounds;
  if (host_window_ == nullptr) {
    return;
  }
  if (focus_active_) {
    // 窗口尺寸变化后按当前聚焦重新计算（保持裁剪与缩放）
    if (SetFocusMonitor(focus_virtual_, focus_monitor_)) {
      return;
    }
    focus_active_ = false;
  }
  SetWindowPos(host_window_, nullptr, bounds.left, bounds.top, bounds.right - bounds.left,
               bounds.bottom - bounds.top, SWP_NOZORDER | SWP_NOACTIVATE);
}

bool ViewerHost::SetFocusMonitor(const RECT& virtual_desktop, const RECT& monitor) {
  if (host_window_ == nullptr) {
    return false;
  }
  const int virtual_width = virtual_desktop.right - virtual_desktop.left;
  const int virtual_height = virtual_desktop.bottom - virtual_desktop.top;
  const int monitor_width = monitor.right - monitor.left;
  const int monitor_height = monitor.bottom - monitor.top;
  const int host_width = last_bounds_.right - last_bounds_.left;
  const int host_height = last_bounds_.bottom - last_bounds_.top;
  if (virtual_width <= 0 || virtual_height <= 0 || monitor_width <= 0 || monitor_height <= 0 ||
      host_width <= 0 || host_height <= 0) {
    return false;
  }
  if (monitor.left < virtual_desktop.left || monitor.top < virtual_desktop.top ||
      monitor.right > virtual_desktop.right || monitor.bottom > virtual_desktop.bottom) {
    return false;
  }
  // 单显示器/整屏：直接恢复
  if (monitor_width >= virtual_width && monitor_height >= virtual_height) {
    ResetFocus();
    return true;
  }

  const double scale = std::min(static_cast<double>(host_width) / monitor_width,
                                static_cast<double>(host_height) / monitor_height);
  const int control_width = static_cast<int>(std::lround(virtual_width * scale));
  const int control_height = static_cast<int>(std::lround(virtual_height * scale));
  if (control_width <= 0 || control_height <= 0) {
    return false;
  }
  const int left = last_bounds_.left - static_cast<int>(
                                           std::lround((monitor.left - virtual_desktop.left) *
                                                       scale));
  const int top = last_bounds_.top - static_cast<int>(
                                          std::lround((monitor.top - virtual_desktop.top) *
                                                      scale));
  // 控件放大后由父窗口客户区裁剪，仅保留目标显示器区域
  if (SetWindowPos(host_window_, nullptr, left, top, control_width, control_height,
                   SWP_NOZORDER | SWP_NOACTIVATE) == FALSE) {
    return false;
  }
  focus_virtual_ = virtual_desktop;
  focus_monitor_ = monitor;
  focus_active_ = true;
  return true;
}

void ViewerHost::ResetFocus() {
  focus_active_ = false;
  if (host_window_ == nullptr) {
    return;
  }
  SetWindowPos(host_window_, nullptr, last_bounds_.left, last_bounds_.top,
               last_bounds_.right - last_bounds_.left, last_bounds_.bottom - last_bounds_.top,
               SWP_NOZORDER | SWP_NOACTIVATE);
}

bool ViewerHost::Connect(const std::wstring& invitation, const std::wstring& name,
                         std::wstring* error) {
  if (viewer_ == nullptr) {
    if (error != nullptr) {
      *error = L"Viewer 尚未创建";
    }
    return false;
  }

  BSTR connection = SysAllocString(invitation.c_str());
  BSTR attendee = SysAllocString(name.c_str());
  BSTR password = SysAllocString(L"");
  if (connection == nullptr || attendee == nullptr || password == nullptr) {
    SysFreeString(connection);
    SysFreeString(attendee);
    SysFreeString(password);
    if (error != nullptr) {
      *error = L"内存不足，无法启动 Viewer";
    }
    return false;
  }

  const HRESULT hr = viewer_->Connect(connection, attendee, password);
  SysFreeString(connection);
  SysFreeString(attendee);
  SysFreeString(password);
  if (FAILED(hr)) {
    if (error != nullptr) {
      *error = FormatHresult(L"Viewer 连接票据失败", hr);
    }
    return false;
  }

  rdp::log::Info(L"client: viewer connect requested");
  return true;
}

void ViewerHost::Disconnect() {
  if (channel_connection_point_ != nullptr && channel_cookie_ != 0) {
    channel_connection_point_->Unadvise(channel_cookie_);
    channel_cookie_ = 0;
  }
  channel_sink_.Reset();
  channel_connection_point_.Reset();
  channel_.Reset();
  if (viewer_ != nullptr) {
    viewer_->Disconnect();
    viewer_.Reset();
  }
  if (host_window_ != nullptr) {
    DestroyWindow(host_window_);
    host_window_ = nullptr;
  }
  focus_active_ = false;
}

}  // namespace rdp::client
