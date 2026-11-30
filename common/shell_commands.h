#pragma once

#include <string>
#include <vector>

namespace rdp::shell {

// 白名单命令：两端共享同一张表，避免命令字符串漂移。
struct CommandSpec {
  int id = 0;
  const wchar_t* name = L"";
  const wchar_t* exe = L"";
  const wchar_t* args = L"";
  bool needs_target = false;
};

const std::vector<CommandSpec>& Commands();
const CommandSpec* Find(int id);

// 仅允许 IPv4/域名形态的单个目标；拒绝空格、引号、重定向等注入字符
bool IsValidTarget(const std::wstring& target);

// 生成完整命令行（含系统目录）；失败返回空串
std::wstring BuildCommandLine(const CommandSpec& spec, const std::wstring& target,
                              std::wstring* error);

}  // namespace rdp::shell
