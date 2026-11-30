#include <winsock2.h>
#include <windows.h>
#include <iphlpapi.h>
#include <winver.h>
#include <winternl.h>
#include <ws2ipdef.h>
#include <ws2tcpip.h>

#include "debug_helper.h"

#include "elevation.h"

#include <cstdio>
#include <cstdlib>
#include <vector>

namespace rdp::server {
namespace {

std::wstring GetEnv(const wchar_t* name) {
  wchar_t buffer[1024]{};
  const DWORD length = GetEnvironmentVariableW(name, buffer, 1024);
  if (length == 0 || length >= 1024) {
    return {};
  }
  return std::wstring(buffer, length);
}

std::wstring DirectoryOf(const std::wstring& path) {
  const std::size_t slash = path.find_last_of(L"\\/");
  return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash);
}

bool FileExists(const std::wstring& path) {
  const DWORD attributes = GetFileAttributesW(path.c_str());
  return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

std::wstring ReadFileVersion(const std::wstring& path) {
  DWORD handle = 0;
  const DWORD size = GetFileVersionInfoSizeW(path.c_str(), &handle);
  if (size == 0) {
    return {};
  }
  std::vector<BYTE> data(size);
  if (GetFileVersionInfoW(path.c_str(), 0, size, data.data()) == FALSE) {
    return {};
  }
  VS_FIXEDFILEINFO* info = nullptr;
  UINT info_size = 0;
  if (VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&info), &info_size) == FALSE ||
      info == nullptr || info_size < sizeof(VS_FIXEDFILEINFO)) {
    return {};
  }
  wchar_t buffer[64]{};
  swprintf_s(buffer, L"%u.%u.%u.%u", static_cast<unsigned>(HIWORD(info->dwFileVersionMS)),
             static_cast<unsigned>(LOWORD(info->dwFileVersionMS)),
             static_cast<unsigned>(HIWORD(info->dwFileVersionLS)),
             static_cast<unsigned>(LOWORD(info->dwFileVersionLS)));
  return buffer;
}

int VersionMajor(const std::wstring& version) {
  if (version.empty()) {
    return 0;
  }
  return _wtoi(version.c_str());
}

// 6.1 = Windows 7 / Server 2008 R2
bool IsWindows7Os() {
  using RtlGetVersionFn = LONG(WINAPI*)(PRTL_OSVERSIONINFOW);
  RTL_OSVERSIONINFOW info{};
  info.dwOSVersionInfoSize = sizeof(info);
  const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
  if (ntdll == nullptr) {
    return false;
  }
  const auto fn = reinterpret_cast<RtlGetVersionFn>(GetProcAddress(ntdll, "RtlGetVersion"));
  if (fn == nullptr) {
    return false;
  }
  fn(&info);
  return info.dwMajorVersion == 6 && info.dwMinorVersion == 1;
}

void AddVsCandidates(const std::wstring& root, bool prefer_x64, std::vector<std::wstring>* out) {
  static const wchar_t* kYears[] = {L"2022", L"2019"};
  static const wchar_t* kEditions[] = {L"Community", L"Professional", L"Enterprise", L"Preview"};
  static const wchar_t* kArches[] = {L"x64", L"x86"};
  if (root.empty()) {
    return;
  }
  for (const wchar_t* year : kYears) {
    for (const wchar_t* edition : kEditions) {
      for (int index = 0; index < 2; ++index) {
        const wchar_t* arch = kArches[prefer_x64 ? index : 1 - index];
        out->push_back(root + L"\\Microsoft Visual Studio\\" + year + L"\\" + edition +
                       L"\\Common7\\IDE\\Remote Debugger\\" + arch + L"\\msvsmon.exe");
      }
    }
  }
}

}  // namespace

bool LocateMsvsMon(bool prefer_x64, MsvsMonLocation* location, std::wstring* error) {
  if (location == nullptr) {
    if (error != nullptr) {
      *error = L"内部错误";
    }
    return false;
  }

  std::vector<std::wstring> candidates;
  std::wstring tools = GetEnv(L"RDP_TEST_MSVSMON_DIR");
  if (tools.empty()) {
    wchar_t temp[MAX_PATH]{};
    if (GetTempPathW(MAX_PATH, temp) != 0) {
      tools = std::wstring(temp) + L"rdp_tools\\msvsmon";
    }
  }
  if (!tools.empty()) {
    candidates.push_back(tools + L"\\msvsmon.exe");
  }

  const std::wstring test_root = GetEnv(L"RDP_TEST_VS_ROOT");
  if (!test_root.empty()) {
    AddVsCandidates(test_root, prefer_x64, &candidates);
  } else {
    // WOW64 下 32 位进程的 %ProgramFiles% 会指向 x86 目录，需补充 ProgramW6432
    std::vector<std::wstring> roots;
    const auto add_root = [&roots](const std::wstring& root) {
      if (root.empty()) {
        return;
      }
      for (const std::wstring& existing : roots) {
        if (existing == root) {
          return;
        }
      }
      roots.push_back(root);
    };
    if constexpr (sizeof(void*) == 4) {
      add_root(GetEnv(L"ProgramW6432"));
    }
    add_root(GetEnv(L"ProgramFiles"));
    add_root(GetEnv(L"ProgramFiles(x86)"));
    for (const std::wstring& root : roots) {
      AddVsCandidates(root, prefer_x64, &candidates);
    }
  }

  for (const std::wstring& candidate : candidates) {
    if (!FileExists(candidate)) {
      continue;
    }
    location->exe = candidate;
    location->version = ReadFileVersion(candidate);
    const std::wstring lower = [&] {
      std::wstring text = candidate;
      for (wchar_t& c : text) {
        if (c >= L'A' && c <= L'Z') {
          c = static_cast<wchar_t>(c - L'A' + L'a');
        }
      }
      return text;
    }();
    location->x64 = lower.find(L"\\x64\\") != std::wstring::npos;
    if (error != nullptr) {
      error->clear();
    }
    return true;
  }

  if (error != nullptr) {
    *error = L"未找到 msvsmon.exe：请将 Remote Debugger 目录放到 %TEMP%\\rdp_tools\\msvsmon\\";
  }
  return false;
}

std::wstring LocalIPv4Address() {
  ULONG size = 16 * 1024;
  std::vector<BYTE> buffer(size);
  const ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
  bool ready = false;
  for (int attempt = 0; attempt < 3; ++attempt) {
    const ULONG result = GetAdaptersAddresses(AF_INET, flags, nullptr,
                                              reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data()),
                                              &size);
    if (result == NO_ERROR) {
      ready = true;
      break;
    }
    if (result != ERROR_BUFFER_OVERFLOW) {
      return {};
    }
    buffer.resize(size);
  }
  if (!ready) {
    return {};
  }

  const auto* adapter = reinterpret_cast<const IP_ADAPTER_ADDRESSES*>(buffer.data());
  for (; adapter != nullptr; adapter = adapter->Next) {
    if (adapter->OperStatus != IfOperStatusUp ||
        adapter->IfType == IF_TYPE_SOFTWARE_LOOPBACK) {
      continue;
    }
    for (const IP_ADAPTER_UNICAST_ADDRESS* unicast = adapter->FirstUnicastAddress; unicast != nullptr;
         unicast = unicast->Next) {
      const auto* address = unicast->Address.lpSockaddr;
      if (address == nullptr || address->sa_family != AF_INET) {
        continue;
      }
      wchar_t text[64]{};
      const auto* ipv4 = reinterpret_cast<const sockaddr_in*>(address);
      if (InetNtopW(AF_INET, &ipv4->sin_addr, text, 64) != nullptr) {
        return text;
      }
    }
  }
  return {};
}

DebugLaunchResult StartMsvsMon(std::uint16_t port) {
  DebugLaunchResult result;
  const ULONGLONG started = GetTickCount64();
  auto finish = [&result, started]() {
    result.elapsed_ms = GetTickCount64() - started;
    return result;
  };

  MsvsMonLocation location;
  std::wstring error;
  if (!LocateMsvsMon(sizeof(void*) == 8, &location, &error)) {
    result.code = "E_NOTFOUND";
    result.message = error;
    return finish();
  }
  const std::wstring combo_hint =
      (IsWindows7Os() && VersionMajor(location.version) >= 17)
          ? L"；VS2022 远程调试器可能不支持 Win7 目标，建议使用 VS2019 版 Remote Debugger"
          : std::wstring();
  result.version = location.version;
  result.path = location.exe;

  const std::wstring workdir = DirectoryOf(location.exe);
  std::wstring command = L"\"" + location.exe + L"\" /noauth /anyuser /silent /port " +
                         std::to_wstring(port);
  std::vector<wchar_t> command_line(command.begin(), command.end());
  command_line.push_back(L'\0');

  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process{};
  if (CreateProcessW(location.exe.c_str(), command_line.data(), nullptr, nullptr, FALSE, 0,
                     nullptr, workdir.empty() ? nullptr : workdir.c_str(), &startup,
                     &process) == FALSE) {
    wchar_t buffer[320]{};
    swprintf_s(buffer, L"启动 msvsmon 失败 (0x%08lX)%s", static_cast<unsigned long>(GetLastError()),
               combo_hint.c_str());
    result.code = "E_EXEC";
    result.message = buffer;
    return finish();
  }
  CloseHandle(process.hThread);

  const DWORD wait = WaitForSingleObject(process.hProcess, 500);
  if (wait == WAIT_OBJECT_0) {
    DWORD exit_code = 0;
    GetExitCodeProcess(process.hProcess, &exit_code);
    CloseHandle(process.hProcess);
    wchar_t buffer[256]{};
    swprintf_s(buffer, L"msvsmon 启动后立即退出（代码 %lu）%s",
               static_cast<unsigned long>(exit_code), combo_hint.c_str());
    result.code = "E_EXEC";
    result.message = buffer;
    return finish();
  }
  CloseHandle(process.hProcess);

  result.ok = true;
  result.code = "OK";
  result.message = L"VS 远程调试已就绪";
  result.pid = process.dwProcessId;
  result.port = port;
  result.version = location.version;
  result.path = location.exe;
  result.host = LocalIPv4Address();
  result.elevated = IsProcessElevated();
  if (!result.elevated) {
    result.warning = L"未提权：首次监听可能触发被控端防火墙提示，请在共享画面中允许";
  }
  if (!combo_hint.empty()) {
    if (!result.warning.empty()) {
      result.warning += L"；";
    }
    result.warning += combo_hint.substr(1);  // 去掉开头的“；”
  }
  return finish();
}

bool StopMsvsMon(std::uint32_t pid) {
  if (pid == 0) {
    return true;
  }
  HANDLE process = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid);
  if (process == nullptr) {
    return GetLastError() == ERROR_INVALID_PARAMETER;
  }
  const BOOL terminated = TerminateProcess(process, 0);
  if (terminated != FALSE) {
    WaitForSingleObject(process, 3000);
  }
  CloseHandle(process);
  return terminated != FALSE;
}

bool IsProcessAlive(std::uint32_t pid) {
  if (pid == 0) {
    return false;
  }
  HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, pid);
  if (process == nullptr) {
    return false;
  }
  const DWORD wait = WaitForSingleObject(process, 0);
  CloseHandle(process);
  return wait == WAIT_TIMEOUT;
}

}  // namespace rdp::server
