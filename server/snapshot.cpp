#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <winsock2.h>
#include <windows.h>
#include <gdiplus.h>
#include <iphlpapi.h>
#include <psapi.h>
#include <tlhelp32.h>
#include <winternl.h>
#include <ws2ipdef.h>
#include <ws2tcpip.h>

#include "snapshot.h"

#include "common/crypto.h"
#include "common/r4_protocol.h"

#include "elevation.h"
#include "tool_manager.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <vector>

namespace rdp::server {
namespace {

constexpr std::size_t kMaxReportBytes = 64 * 1024;

std::string Utf8FromWide(const std::wstring& text) {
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

std::wstring FileNameOf(const std::wstring& path) {
  const std::size_t slash = path.find_last_of(L"\\/");
  return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

bool WriteFileBytes(const std::wstring& path, const std::string& data) {
  HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return false;
  }
  bool ok = true;
  std::size_t offset = 0;
  while (offset < data.size()) {
    const DWORD chunk =
        static_cast<DWORD>(std::min<std::size_t>(data.size() - offset, 1024 * 1024));
    DWORD written = 0;
    if (WriteFile(file, data.data() + offset, chunk, &written, nullptr) == FALSE ||
        written != chunk) {
      ok = false;
      break;
    }
    offset += written;
  }
  CloseHandle(file);
  if (!ok) {
    DeleteFileW(path.c_str());
  }
  return ok;
}

bool ReadFileBytes(const std::wstring& path, std::string* data) {
  if (data == nullptr) {
    return false;
  }
  HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return false;
  }
  LARGE_INTEGER size{};
  if (GetFileSizeEx(file, &size) == FALSE || size.QuadPart <= 0 ||
      static_cast<std::uint64_t>(size.QuadPart) > rdp::r4::kBundleFileMaxBytes) {
    CloseHandle(file);
    return false;
  }
  data->resize(static_cast<std::size_t>(size.QuadPart));
  std::size_t offset = 0;
  bool ok = true;
  while (offset < data->size()) {
    const DWORD chunk =
        static_cast<DWORD>(std::min<std::size_t>(data->size() - offset, 1024 * 1024));
    DWORD read = 0;
    if (ReadFile(file, data->data() + offset, chunk, &read, nullptr) == FALSE || read == 0) {
      ok = false;
      break;
    }
    offset += read;
  }
  CloseHandle(file);
  return ok && offset == data->size();
}

std::wstring FormatTimeText(const SYSTEMTIME& time) {
  wchar_t buffer[32]{};
  swprintf_s(buffer, L"%04u-%02u-%02u %02u:%02u:%02u", static_cast<unsigned>(time.wYear),
             static_cast<unsigned>(time.wMonth), static_cast<unsigned>(time.wDay),
             static_cast<unsigned>(time.wHour), static_cast<unsigned>(time.wMinute),
             static_cast<unsigned>(time.wSecond));
  return buffer;
}

std::wstring UptimeText(ULONGLONG milliseconds) {
  const ULONGLONG total_seconds = milliseconds / 1000;
  const ULONGLONG days = total_seconds / 86400;
  const ULONGLONG hours = (total_seconds % 86400) / 3600;
  const ULONGLONG minutes = (total_seconds % 3600) / 60;
  const ULONGLONG seconds = total_seconds % 60;
  wchar_t buffer[64]{};
  swprintf_s(buffer, L"%llu 天 %02llu:%02llu:%02llu", days, hours, minutes, seconds);
  return buffer;
}

std::wstring SystemVersionText() {
  using RtlGetVersionFn = LONG(WINAPI*)(PRTL_OSVERSIONINFOW);
  RTL_OSVERSIONINFOW info{};
  info.dwOSVersionInfoSize = sizeof(info);
  const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
  if (ntdll != nullptr) {
    const auto fn = reinterpret_cast<RtlGetVersionFn>(GetProcAddress(ntdll, "RtlGetVersion"));
    if (fn != nullptr) {
      fn(&info);
    }
  }
  if (info.dwMajorVersion == 0) {
    return L"Windows（版本未知）";
  }
  const wchar_t* name = L"Windows";
  if (info.dwMajorVersion == 6 && info.dwMinorVersion == 1) {
    name = L"Windows 7";
  } else if (info.dwMajorVersion == 6 && info.dwMinorVersion == 2) {
    name = L"Windows 8";
  } else if (info.dwMajorVersion == 6 && info.dwMinorVersion == 3) {
    name = L"Windows 8.1";
  } else if (info.dwMajorVersion == 10) {
    name = L"Windows 10/11";
  }
  wchar_t buffer[128]{};
  swprintf_s(buffer, L"%s %lu.%lu.%lu", name, info.dwMajorVersion, info.dwMinorVersion,
             info.dwBuildNumber);
  return buffer;
}

std::wstring NativeArchText() {
  SYSTEM_INFO info{};
  GetNativeSystemInfo(&info);
  switch (info.wProcessorArchitecture) {
    case PROCESSOR_ARCHITECTURE_AMD64:
      return L"x64";
    case PROCESSOR_ARCHITECTURE_INTEL:
      return L"x86";
    case PROCESSOR_ARCHITECTURE_ARM64:
      return L"ARM64";
    default:
      return L"未知";
  }
}

std::wstring CurrentUserName() {
  wchar_t user[256]{};
  DWORD size = 256;
  std::wstring name;
  if (GetUserNameW(user, &size) != FALSE) {
    name = user;
  }
  wchar_t domain[256]{};
  DWORD domain_size = 256;
  if (GetEnvironmentVariableW(L"USERDOMAIN", domain, domain_size) != 0) {
    return std::wstring(domain) + L"\\" + name;
  }
  return name;
}

void AppendSystemInfo(std::wstring* text, const SYSTEMTIME& now) {
  *text += L"=== 远程桌面现场快照 ===\r\n";
  *text += L"--- 系统 ---\r\n";
  *text += L"时间: " + FormatTimeText(now) + L"\r\n";
  wchar_t computer[MAX_COMPUTERNAME_LENGTH + 1]{};
  DWORD computer_size = MAX_COMPUTERNAME_LENGTH + 1;
  if (GetComputerNameW(computer, &computer_size) != FALSE) {
    *text += L"计算机名: ";
    *text += computer;
    *text += L"\r\n";
  }
  *text += L"当前用户: " + CurrentUserName() + L"\r\n";
  *text += L"系统: " + SystemVersionText() + L" (" + NativeArchText() + L")\r\n";
  *text += L"本程序: " + std::wstring(sizeof(void*) == 8 ? L"x64" : L"x86") +
           (IsProcessElevated() ? L"（管理员）" : L"（标准用户）") + L"\r\n";
  *text += L"运行时长: " + UptimeText(GetTickCount64()) + L"\r\n";
}

std::wstring FormatSockaddr(const SOCKADDR* address) {
  if (address == nullptr) {
    return {};
  }
  wchar_t buffer[128]{};
  if (address->sa_family == AF_INET) {
    const auto* ipv4 = reinterpret_cast<const SOCKADDR_IN*>(address);
    if (InetNtopW(AF_INET, &ipv4->sin_addr, buffer, 128) != nullptr) {
      return buffer;
    }
  } else if (address->sa_family == AF_INET6) {
    const auto* ipv6 = reinterpret_cast<const SOCKADDR_IN6*>(address);
    if (InetNtopW(AF_INET6, &ipv6->sin6_addr, buffer, 128) != nullptr) {
      return buffer;
    }
  }
  return {};
}

void AppendNetwork(std::wstring* text) {
  *text += L"--- 网络 ---\r\n";
  ULONG size = 32 * 1024;
  std::vector<BYTE> buffer(size);
  bool ready = false;
  for (int attempt = 0; attempt < 3; ++attempt) {
    const ULONG code =
        GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST, nullptr,
                             reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data()), &size);
    if (code == NO_ERROR) {
      ready = true;
      break;
    }
    if (code != ERROR_BUFFER_OVERFLOW) {
      break;
    }
    buffer.resize(size);
  }
  if (!ready) {
    *text += L"（网络信息不可用）\r\n";
    return;
  }

  bool any = false;
  const auto* adapter = reinterpret_cast<const IP_ADAPTER_ADDRESSES*>(buffer.data());
  for (; adapter != nullptr; adapter = adapter->Next) {
    if (adapter->OperStatus != IfOperStatusUp ||
        adapter->IfType == IF_TYPE_SOFTWARE_LOOPBACK) {
      continue;
    }
    any = true;
    *text += L"适配器: ";
    *text += adapter->FriendlyName != nullptr ? adapter->FriendlyName : L"未知";
    *text += L"\r\n";

    std::wstring ipv4;
    std::wstring ipv6;
    for (const IP_ADAPTER_UNICAST_ADDRESS* unicast = adapter->FirstUnicastAddress;
         unicast != nullptr; unicast = unicast->Next) {
      const std::wstring address = FormatSockaddr(unicast->Address.lpSockaddr);
      if (address.empty()) {
        continue;
      }
      std::wstring& target =
          unicast->Address.lpSockaddr->sa_family == AF_INET ? ipv4 : ipv6;
      if (!target.empty()) {
        target += L", ";
      }
      target += address;
    }
    if (!ipv4.empty()) {
      *text += L"  IPv4: " + ipv4 + L"\r\n";
    }
    if (!ipv6.empty()) {
      *text += L"  IPv6: " + ipv6 + L"\r\n";
    }
    if (ipv4.empty() && ipv6.empty()) {
      *text += L"  （无 IP 地址）\r\n";
    }

    std::wstring gateway;
    for (const IP_ADAPTER_GATEWAY_ADDRESS* entry = adapter->FirstGatewayAddress; entry != nullptr;
         entry = entry->Next) {
      const std::wstring address = FormatSockaddr(entry->Address.lpSockaddr);
      if (address.empty()) {
        continue;
      }
      if (!gateway.empty()) {
        gateway += L", ";
      }
      gateway += address;
    }
    if (!gateway.empty()) {
      *text += L"  网关: " + gateway + L"\r\n";
    }

    std::wstring dns;
    for (const IP_ADAPTER_DNS_SERVER_ADDRESS* entry = adapter->FirstDnsServerAddress;
         entry != nullptr; entry = entry->Next) {
      const std::wstring address = FormatSockaddr(entry->Address.lpSockaddr);
      if (address.empty()) {
        continue;
      }
      if (!dns.empty()) {
        dns += L", ";
      }
      dns += address;
    }
    if (!dns.empty()) {
      *text += L"  DNS: " + dns + L"\r\n";
    }
  }
  if (!any) {
    *text += L"（无已连接适配器）\r\n";
  }
}

struct ProcessEntry {
  std::wstring name;
  DWORD pid = 0;
  SIZE_T memory = 0;
};

int AppendProcesses(std::wstring* text, int max_entries) {
  std::vector<ProcessEntry> entries;
  HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snapshot == INVALID_HANDLE_VALUE) {
    *text += L"--- 进程 ---\r\n（无法枚举进程）\r\n";
    return 0;
  }
  PROCESSENTRY32W entry{};
  entry.dwSize = sizeof(entry);
  if (Process32FirstW(snapshot, &entry) != FALSE) {
    do {
      ProcessEntry item;
      item.name = entry.szExeFile;
      item.pid = entry.th32ProcessID;
      HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID);
      if (process != nullptr) {
        PROCESS_MEMORY_COUNTERS counters{};
        if (GetProcessMemoryInfo(process, &counters, sizeof(counters)) != FALSE) {
          item.memory = counters.WorkingSetSize;
        }
        CloseHandle(process);
      }
      entries.push_back(std::move(item));
    } while (Process32NextW(snapshot, &entry) != FALSE);
  }
  CloseHandle(snapshot);

  std::sort(entries.begin(), entries.end(),
            [](const ProcessEntry& left, const ProcessEntry& right) {
              return left.memory > right.memory;
            });
  const int total = static_cast<int>(entries.size());
  *text += L"--- 进程（前 " + std::to_wstring(max_entries) + L" 条，按内存降序）---\r\n";
  const int limit = std::min(total, max_entries);
  for (int index = 0; index < limit; ++index) {
    wchar_t line[320]{};
    swprintf_s(line, L"%s\t%lu\t%.1f MB\r\n", entries[static_cast<std::size_t>(index)].name.c_str(),
               static_cast<unsigned long>(entries[static_cast<std::size_t>(index)].pid),
               static_cast<double>(entries[static_cast<std::size_t>(index)].memory) /
                   (1024.0 * 1024.0));
    *text += line;
  }
  return total;
}

std::wstring EventTimeText(DWORD seconds) {
  const time_t stamp = static_cast<time_t>(seconds);
  struct tm local {};
  if (localtime_s(&local, &stamp) != 0) {
    return L"?";
  }
  wchar_t buffer[32]{};
  swprintf_s(buffer, L"%04d-%02d-%02d %02d:%02d:%02d", local.tm_year + 1900, local.tm_mon + 1,
             local.tm_mday, local.tm_hour, local.tm_min, local.tm_sec);
  return buffer;
}

int AppendEventErrors(std::wstring* text, int max_entries) {
  *text += L"--- 最近 24 小时应用错误（最多 " + std::to_wstring(max_entries) + L" 条）---\r\n";
  HANDLE log = OpenEventLogW(nullptr, L"Application");
  if (log == nullptr) {
    *text += L"事件日志不可用\r\n";
    return 0;
  }

  const time_t cutoff = time(nullptr) - 24 * 60 * 60;
  std::vector<BYTE> buffer(256 * 1024);
  int count = 0;
  int scanned = 0;
  for (;;) {
    DWORD read = 0;
    DWORD needed = 0;
    if (ReadEventLogW(log, EVENTLOG_SEQUENTIAL_READ | EVENTLOG_BACKWARDS_READ, 0, buffer.data(),
                      static_cast<DWORD>(buffer.size()), &read, &needed) == FALSE) {
      break;
    }
    DWORD offset = 0;
    while (offset < read && count < max_entries && scanned < 400) {
      auto* record = reinterpret_cast<EVENTLOGRECORD*>(buffer.data() + offset);
      if (record->Length < sizeof(EVENTLOGRECORD) || offset + record->Length > read) {
        offset = read;
        break;
      }
      ++scanned;
      if (record->EventType == EVENTLOG_ERROR_TYPE &&
          static_cast<time_t>(record->TimeGenerated) >= cutoff) {
        const BYTE* base = reinterpret_cast<const BYTE*>(record);
        std::wstring source;
        if (sizeof(EVENTLOGRECORD) + sizeof(wchar_t) <= record->Length) {
          source = reinterpret_cast<const wchar_t*>(base + sizeof(EVENTLOGRECORD));
        }
        std::wstring preview;
        if (record->NumStrings > 0 && record->StringOffset >= sizeof(EVENTLOGRECORD) &&
            record->StringOffset < record->Length) {
          preview = reinterpret_cast<const wchar_t*>(base + record->StringOffset);
          for (wchar_t& c : preview) {
            if (c == L'\r' || c == L'\n' || c == L'\t') {
              c = L' ';
            }
          }
          if (preview.size() > 200) {
            preview.resize(200);
          }
        }
        wchar_t line[512]{};
        swprintf_s(line, L"%s 来源=%s ID=%lu %s\r\n", EventTimeText(record->TimeGenerated).c_str(),
                   source.c_str(), static_cast<unsigned long>(record->EventID & 0xFFFF),
                   preview.c_str());
        *text += line;
        ++count;
      }
      offset += record->Length;
    }
    if (read == 0) {
      break;
    }
  }
  CloseEventLog(log);
  if (count == 0) {
    *text += L"（无）\r\n";
  }
  return count;
}

void AppendSession(std::wstring* text, const SnapshotSessionState& state) {
  *text += L"--- 共享会话 ---\r\n";
  if (!state.sharing) {
    *text += L"未分享\r\n";
    return;
  }
  *text += L"已分享，主控 " + std::to_wstring(state.viewers) + L" 位，";
  *text += state.has_controller ? L"控制者：第 1 位主控\r\n" : L"仅观看\r\n";
}

bool GetPngEncoder(CLSID* clsid) {
  UINT count = 0;
  UINT size = 0;
  if (Gdiplus::GetImageEncodersSize(&count, &size) != Gdiplus::Ok || size == 0) {
    return false;
  }
  std::vector<BYTE> buffer(size);
  auto* codecs = reinterpret_cast<Gdiplus::ImageCodecInfo*>(buffer.data());
  if (Gdiplus::GetImageEncoders(count, size, codecs) != Gdiplus::Ok) {
    return false;
  }
  for (UINT index = 0; index < count; ++index) {
    if (wcscmp(codecs[index].MimeType, L"image/png") == 0) {
      *clsid = codecs[index].Clsid;
      return true;
    }
  }
  return false;
}

bool CaptureScreenPng(const std::wstring& path, std::wstring* error) {
  const int width = GetSystemMetrics(SM_CXVIRTUALSCREEN);
  const int height = GetSystemMetrics(SM_CYVIRTUALSCREEN);
  const int left = GetSystemMetrics(SM_XVIRTUALSCREEN);
  const int top = GetSystemMetrics(SM_YVIRTUALSCREEN);
  if (width <= 0 || height <= 0) {
    *error = L"屏幕尺寸无效";
    return false;
  }

  HDC screen = GetDC(nullptr);
  if (screen == nullptr) {
    *error = L"无法获取屏幕 DC";
    return false;
  }
  HDC memory = CreateCompatibleDC(screen);
  HBITMAP bitmap = CreateCompatibleBitmap(screen, width, height);
  bool copied = false;
  if (memory != nullptr && bitmap != nullptr) {
    HGDIOBJ previous = SelectObject(memory, bitmap);
    copied = BitBlt(memory, 0, 0, width, height, screen, left, top, SRCCOPY | CAPTUREBLT) != FALSE;
    if (!copied) {
      *error = L"截屏失败，可能处于锁屏或安全桌面";
    }
    SelectObject(memory, previous);
  } else {
    *error = L"创建截屏位图失败";
  }
  if (memory != nullptr) {
    DeleteDC(memory);
  }
  ReleaseDC(nullptr, screen);

  bool saved = false;
  if (copied) {
    ULONG_PTR token = 0;
    Gdiplus::GdiplusStartupInput input;
    if (Gdiplus::GdiplusStartup(&token, &input, nullptr) == Gdiplus::Ok) {
      CLSID clsid{};
      if (GetPngEncoder(&clsid)) {
        {
          Gdiplus::Bitmap image(bitmap, nullptr);
          saved = image.Save(path.c_str(), &clsid, nullptr) == Gdiplus::Ok;
        }
        if (!saved) {
          *error = L"PNG 编码失败";
        }
      } else {
        *error = L"缺少 PNG 编码器";
      }
      Gdiplus::GdiplusShutdown(token);
    } else {
      *error = L"GDI+ 初始化失败";
    }
  }
  if (bitmap != nullptr) {
    DeleteObject(bitmap);
  }
  return saved;
}

void DeleteDirectoryRecursive(const std::wstring& directory) {
  WIN32_FIND_DATAW data{};
  HANDLE find = FindFirstFileW((directory + L"\\*").c_str(), &data);
  if (find != INVALID_HANDLE_VALUE) {
    do {
      const std::wstring name = data.cFileName;
      if (name == L"." || name == L"..") {
        continue;
      }
      const std::wstring path = directory + L"\\" + name;
      if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        DeleteDirectoryRecursive(path);
      } else {
        DeleteFileW(path.c_str());
      }
    } while (FindNextFileW(find, &data) != FALSE);
    FindClose(find);
  }
  RemoveDirectoryW(directory.c_str());
}

std::string TruncateUtf8(std::string text, std::size_t limit) {
  if (text.size() <= limit) {
    return text;
  }
  text.resize(limit);
  while (!text.empty() && (static_cast<unsigned char>(text.back()) & 0xC0) == 0x80) {
    text.pop_back();
  }
  return text;
}

}  // namespace

void CleanupOldSnapshots(std::uint64_t keep_ms) {
  const std::wstring root = TransferDirectory();
  if (root.empty()) {
    return;
  }
  FILETIME now_file{};
  GetSystemTimeAsFileTime(&now_file);
  ULARGE_INTEGER now{};
  now.LowPart = now_file.dwLowDateTime;
  now.HighPart = now_file.dwHighDateTime;
  const ULONGLONG keep = keep_ms * 10000ull;

  WIN32_FIND_DATAW data{};
  HANDLE find = FindFirstFileW((root + L"\\snapshot_*").c_str(), &data);
  if (find == INVALID_HANDLE_VALUE) {
    return;
  }
  do {
    if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
      continue;
    }
    ULARGE_INTEGER modified{};
    modified.LowPart = data.ftLastWriteTime.dwLowDateTime;
    modified.HighPart = data.ftLastWriteTime.dwHighDateTime;
    if (now.QuadPart > modified.QuadPart && now.QuadPart - modified.QuadPart > keep) {
      DeleteDirectoryRecursive(root + L"\\" + data.cFileName);
    }
  } while (FindNextFileW(find, &data) != FALSE);
  FindClose(find);
}

SnapshotResult CaptureSnapshot(const SnapshotSessionProvider& session) {
  SnapshotResult result;
  const ULONGLONG started = GetTickCount64();
  auto finish = [&result, started]() {
    result.elapsed_ms = GetTickCount64() - started;
    return result;
  };

  CleanupOldSnapshots();

  std::wstring error;
  if (!EnsureTransferDirectory(&error)) {
    result.code = "E_IO";
    result.message = error.empty() ? L"无法创建传输目录" : error;
    return finish();
  }
  const std::wstring root = TransferDirectory();

  SYSTEMTIME now{};
  GetLocalTime(&now);
  result.time_text = FormatTimeText(now);
  wchar_t computer[MAX_COMPUTERNAME_LENGTH + 1]{};
  DWORD computer_size = MAX_COMPUTERNAME_LENGTH + 1;
  if (GetComputerNameW(computer, &computer_size) != FALSE) {
    result.computer = computer;
  }

  std::wstring directory;
  for (int attempt = 0; attempt < 3 && directory.empty(); ++attempt) {
    wchar_t name[64]{};
    swprintf_s(name, L"snapshot_%04u%02u%02u_%02u%02u%02u", static_cast<unsigned>(now.wYear),
               static_cast<unsigned>(now.wMonth), static_cast<unsigned>(now.wDay),
               static_cast<unsigned>(now.wHour), static_cast<unsigned>(now.wMinute),
               static_cast<unsigned>(now.wSecond));
    const std::wstring candidate = root + L"\\" + name;
    if (CreateDirectoryW(candidate.c_str(), nullptr) != FALSE) {
      directory = candidate;
      break;
    }
    if (GetLastError() != ERROR_ALREADY_EXISTS) {
      break;
    }
    Sleep(350);
    GetLocalTime(&now);
    result.time_text = FormatTimeText(now);
  }
  if (directory.empty()) {
    result.code = "E_IO";
    result.message = L"无法创建快照目录";
    return finish();
  }
  result.directory = directory;

  std::vector<rdp::r4::BundleFile> bundle;

  const std::wstring screen_path = directory + L"\\screen.png";
  std::wstring screen_error;
  if (CaptureScreenPng(screen_path, &screen_error)) {
    std::string data;
    if (ReadFileBytes(screen_path, &data) && !data.empty()) {
      bundle.push_back({"screen.png", std::move(data)});
    } else {
      screen_error = L"截屏文件读取失败";
    }
  }
  if (!screen_error.empty()) {
    result.missing.push_back("screen.png");
    const std::string note = Utf8FromWide(L"屏幕截图失败: " + screen_error + L"\r\n");
    if (WriteFileBytes(directory + L"\\screen.error.txt", note)) {
      bundle.push_back({"screen.error.txt", note});
    }
  }

  std::wstring report;
  AppendSystemInfo(&report, now);
  AppendNetwork(&report);
  result.processes = AppendProcesses(&report, 200);
  AppendSession(&report, session ? session() : SnapshotSessionState{});
  result.errors = AppendEventErrors(&report, 20);
  std::string report_utf8 = Utf8FromWide(report);
  if (report_utf8.size() > kMaxReportBytes) {
    report_utf8 = TruncateUtf8(std::move(report_utf8), kMaxReportBytes - 32) + "\r\n[已截断]\r\n";
  }
  std::string report_file = "\xEF\xBB\xBF" + report_utf8;  // 便于 Win7 记事本识别
  const std::wstring report_path = directory + L"\\report.txt";
  if (WriteFileBytes(report_path, report_file)) {
    bundle.push_back({"report.txt", std::move(report_file)});
  } else {
    result.missing.push_back("report.txt");
  }

  if (bundle.empty()) {
    result.code = "E_IO";
    result.message = L"快照未生成任何文件";
    return finish();
  }

  std::string bundle_bytes;
  if (!rdp::r4::EncodeBundle(bundle, &bundle_bytes)) {
    result.code = "E_IO";
    result.message = L"快照打包失败";
    return finish();
  }

  const std::wstring bundle_path = directory + L"\\snapshot.rdpkg";
  const std::wstring part_path = bundle_path + L".part";
  if (!WriteFileBytes(part_path, bundle_bytes) ||
      MoveFileExW(part_path.c_str(), bundle_path.c_str(), MOVEFILE_REPLACE_EXISTING) == FALSE) {
    DeleteFileW(part_path.c_str());
    result.code = "E_IO";
    result.message = L"写入快照包失败";
    return finish();
  }

  std::wstring hash_error;
  if (!rdp::crypto::Sha256FileHex(bundle_path, &result.sha256, &hash_error)) {
    result.code = "E_IO";
    result.message = hash_error.empty() ? L"计算快照校验值失败" : hash_error;
    return finish();
  }

  result.size = static_cast<std::uint64_t>(bundle_bytes.size());
  for (const rdp::r4::BundleFile& file : bundle) {
    result.files.push_back({file.name, static_cast<std::uint64_t>(file.data.size())});
  }
  result.bundle_relative = Utf8FromWide(FileNameOf(directory) + L"/snapshot.rdpkg");
  result.ok = true;
  result.code = result.missing.empty() ? "OK" : "E_PARTIAL";
  result.message = result.missing.empty() ? L"快照采集完成" : L"快照部分完成";
  return finish();
}

}  // namespace rdp::server
