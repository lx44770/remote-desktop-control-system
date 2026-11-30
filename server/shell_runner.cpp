#include "shell_runner.h"

#include "common/channel_codec.h"

#include <windows.h>

#include <algorithm>
#include <vector>

namespace rdp::server {
namespace {

std::wstring WideFromCodePage(UINT code_page, const std::string& bytes) {
  if (bytes.empty()) {
    return {};
  }
  const int size = MultiByteToWideChar(code_page, 0, bytes.c_str(),
                                       static_cast<int>(bytes.size()), nullptr, 0);
  if (size <= 0) {
    return {};
  }
  std::wstring wide(static_cast<std::size_t>(size), L'\0');
  MultiByteToWideChar(code_page, 0, bytes.c_str(), static_cast<int>(bytes.size()), wide.data(),
                      size);
  return wide;
}

std::string Utf8FromConsoleBytes(const std::string& bytes) {
  std::wstring wide = WideFromCodePage(CP_OEMCP, bytes);
  if (wide.empty()) {
    wide = WideFromCodePage(CP_ACP, bytes);
  }
  if (wide.empty()) {
    return {};
  }
  const int size = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()),
                                       nullptr, 0, nullptr, nullptr);
  if (size <= 0) {
    return {};
  }
  std::string result(static_cast<std::size_t>(size), '\0');
  WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()), result.data(), size,
                      nullptr, nullptr);
  return result;
}

void DrainPipe(HANDLE pipe, std::size_t cap, std::string* raw, bool* truncated) {
  for (;;) {
    DWORD available = 0;
    if (PeekNamedPipe(pipe, nullptr, 0, nullptr, &available, nullptr) == FALSE || available == 0) {
      return;
    }
    char buffer[4096];
    DWORD read = 0;
    const DWORD want = std::min<DWORD>(available, static_cast<DWORD>(sizeof(buffer)));
    if (ReadFile(pipe, buffer, want, &read, nullptr) == FALSE || read == 0) {
      return;
    }
    if (raw->size() < cap) {
      const std::size_t room = cap - raw->size();
      raw->append(buffer, std::min<std::size_t>(read, room));
    }
    if (raw->size() >= cap) {
      *truncated = true;
    }
  }
}

}  // namespace

ShellResult RunShellCommand(const std::wstring& command_line, std::uint32_t timeout_ms,
                            std::size_t output_cap) {
  ShellResult result;
  const std::uint64_t start = GetTickCount64();

  SECURITY_ATTRIBUTES attributes{};
  attributes.nLength = sizeof(attributes);
  attributes.bInheritHandle = TRUE;
  HANDLE read_pipe = nullptr;
  HANDLE write_pipe = nullptr;
  if (CreatePipe(&read_pipe, &write_pipe, &attributes, 0) == FALSE) {
    result.code = "E_EXEC";
    result.message = "创建管道失败";
    result.elapsed_ms = GetTickCount64() - start;
    return result;
  }
  SetHandleInformation(read_pipe, HANDLE_FLAG_INHERIT, 0);

  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  startup.dwFlags = STARTF_USESTDHANDLES;
  startup.hStdOutput = write_pipe;
  startup.hStdError = write_pipe;
  startup.hStdInput = nullptr;

  std::vector<wchar_t> mutable_line(command_line.begin(), command_line.end());
  mutable_line.push_back(L'\0');

  PROCESS_INFORMATION process{};
  const BOOL created = CreateProcessW(nullptr, mutable_line.data(), nullptr, nullptr, TRUE,
                                      CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process);
  CloseHandle(write_pipe);
  if (created == FALSE) {
    CloseHandle(read_pipe);
    result.code = "E_EXEC";
    result.message = "进程创建失败";
    result.elapsed_ms = GetTickCount64() - start;
    return result;
  }

  HANDLE job = CreateJobObjectW(nullptr, nullptr);
  if (job != nullptr) {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
    AssignProcessToJobObject(job, process.hProcess);
  }

  std::string raw;
  bool truncated = false;
  bool timed_out = false;
  DWORD exit_code = 0;
  for (;;) {
    DrainPipe(read_pipe, output_cap, &raw, &truncated);
    const DWORD wait = WaitForSingleObject(process.hProcess, 100);
    if (wait == WAIT_OBJECT_0) {
      GetExitCodeProcess(process.hProcess, &exit_code);
      DrainPipe(read_pipe, output_cap, &raw, &truncated);
      break;
    }
    if (GetTickCount64() - start >= timeout_ms) {
      if (job != nullptr) {
        TerminateJobObject(job, 1);
      } else {
        TerminateProcess(process.hProcess, 1);
      }
      WaitForSingleObject(process.hProcess, 2000);
      timed_out = true;
      break;
    }
  }

  CloseHandle(read_pipe);
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);
  if (job != nullptr) {
    CloseHandle(job);
  }

  const std::string utf8 = Utf8FromConsoleBytes(raw);
  result.output_b64 = rdp::channel::Base64Encode(utf8);
  result.truncated = truncated;
  result.exit_code = static_cast<int>(exit_code);
  result.elapsed_ms = GetTickCount64() - start;
  result.ok = !timed_out;
  result.code = timed_out ? "E_TIMEOUT" : "OK";
  if (timed_out) {
    result.message = "命令执行超时";
  }
  return result;
}

}  // namespace rdp::server
