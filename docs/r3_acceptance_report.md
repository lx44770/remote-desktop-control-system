# R3 验收报告：双向文件传输 + 受限远程 shell

- 验收日期：2026-11-25
- 范围：R3 需求 `r3_requirements.md`、设计 `r3_design.md`、任务 `r3_tasks.md`
- 环境：
  - 宿主：Windows 11 x64（125% DPI），relay/server/client 本地三进程 + Win7 x64 虚拟机跨机
  - 被控 VM：Windows 7 SP1 x64（`192.168.126.129`，NAT；VMnet8 宿主 `192.168.126.1`）
  - 构建：VS2022 + CMake，`/MT` 静态运行库；x64/x86 × Debug/Release 四套

## 1. 结论

R3 功能已完成并通过验收：**双向文件传输（上传/取回/取消/负向校验）** 与 **白名单诊断命令** 在宿主本机与 Win7 x64 跨机均通过；四套单元测试全绿；四套配置构建通过。传输与 shell 共用 `RDPCTL` 侧信道，数据走 `RDT1` 裸帧、控制走 JSON，仅当前控制者可用；传输期间互斥指令返回 `E_BUSY`。

## 2. 实现概览

| 项 | 实现 |
| :-- | :-- |
| 传输帧 | `RDT1\|xfer\|seq\|total\|base64` 数据、`RDT1A\|xfer\|next_seq` ACK、`RDT1E\|xfer\|ok\|code\|sha256` 结束 |
| 控制指令 | `transfer_begin`（dir=upload/download）、`transfer_end`、`transfer_cancel`、`shell_run` |
| 分块 | legacy 通道 32 KB、非 legacy 512 B；窗口 4；单文件 ≤100 MB；块超时 10 s、整体 10 min |
| 上传落盘 | `%TEMP%\rdp_transfer\<name>.part` → 校验 SHA256 → 重命名；失败/取消/超时删除 |
| 取回白名单 | 仅 `%TEMP%\rdp_tools`、`%TEMP%\rdp_transfer` 及其子目录；拒绝绝对路径/UNC/ADS/`.`/`..` |
| shell 白名单 | `common/shell_commands.*` 6 条：ipconfig /all、tasklist、systeminfo、whoami /groups、netstat -ano、ping（目标 IPv4/域名正则）；不经 cmd/PowerShell 拼接 |
| shell 执行 | CreateProcessW + 匿名管道 + Job 对象；30 s 超时 `TerminateJobObject`；输出 16 KB 截断；OEM(936)→UTF-8；结果 base64 放 `data.output`，附 `exit_code/truncated/elapsed_ms` |
| 并发/权限 | 传输进行中 `download/exec/shell_run/新传输` 返回 `E_BUSY`；非当前控制者 `E_PERM` |
| 错误码 | 新增 `E_NOTFOUND/E_TIMEOUT/E_CANCELLED/E_UNSUPPORTED`，沿用 `E_BUSY/E_PATH/E_TOOBIG/E_HASH/E_IO` |
| 主控 UI | 主窗口“文件传输”“诊断命令”（2007/2008）打开统一“文件传输与诊断”窗口：上传/远程路径/取回/进度/取消、命令下拉/目标/运行/只读输出 |

## 3. 宿主本机验收（2026-11-25）

自动化脚本：`%TEMP%\rdp_p2\host_r3_test.ps1`（Win32 消息驱动，真实点击/文件对话框）。

| 用例 | 结果 |
| :-- | :-- |
| 工具窗口创建 | 通过（`RdpToolsWindow` 可见，标题“文件传输与诊断”） |
| 诊断命令 ipconfig /all | 通过（输出 3939 字符，中文正常，状态“命令完成”） |
| 上传 10 MB | 通过（`上传完成`；服务端文件 10,485,760 字节，SHA256 `e5b844cc…3e55d` 与源一致） |
| 传输中运行命令 | 通过（上传 71% 时返回“传输进行中，请稍后”，状态“命令失败”） |
| 取消传输 | 通过（60 MB 文件上传 15% 时点“取消”，显示“已取消传输”；服务端 `.part` 已清理） |
| 取回 10 MB | 通过（指定保存路径落盘，SHA256 与源一致） |
| 不存在文件 | 通过（`E_NOTFOUND：文件不存在`） |
| 路径穿越 | 通过（`..\..\windows\win.ini` → `E_PATH：路径不允许包含 . 或 ..`） |
| 工具窗口 DPI | 通过（125% DPI 下窗口按 DPI 缩放为 775×750，“运行”按钮完整可见；修复前 620×600 固定尺寸会裁切） |

截图：`%TEMP%\rdp_p2\r3_client_main.png`、`r3_tools_window.png`、`r3_after_upload.png`、`r3_tools_result.png`。

> 按用户确认（2026-11-25），验收完成后已清理 `%TEMP%` 下的临时测试脚本、日志、传输文件与截图；`%APPDATA%\RemoteDesktop` 配置保留。上表结果均来自清理前的实测记录。

## 4. Win7 x64 跨机验收（2026-11-25）

拓扑：宿主 relay `:9000`；Win7 被控端 `server.exe`（`C:\rdp_r3\`，Automation via `vmrun runProgramInGuest -interactive`）；宿主主控端 `client.exe` 连接 `127.0.0.1:9000`。

| 用例 | 结果 |
| :-- | :-- |
| Win7 被控端启动并开始共享 | 通过（`srv.log`：allow toggled on、start clicked） |
| 诊断命令 ipconfig /all（Win7） | 通过（输出 1506 字符，主机名 `WPS-PC`，中文正常） |
| 宿主 → Win7 上传 10 MB | 通过（`上传完成`，服务端 SHA 校验通过） |
| 传输中运行命令 | 通过（上传 1% 时 `E_BUSY`） |
| Win7 → 宿主取回 10 MB | 通过（`取回完成`，SHA256 与源一致） |
| 不存在文件 | 通过（`E_NOTFOUND`） |

截图：`%TEMP%\rdp_p2\r3_win7_tools_result.png`、`r3_win7_desktop.png`。

> 清理说明同上：Win7 侧 `C:\rdp_r3` 与客户机临时传输目录已按确认删除，虚拟机保持运行。

> Win7 首次运行 `server.exe` 会弹出 Windows 防火墙提示；本次测试通过中继出站连接完成，未受拦截。正式部署建议安装时为 `server.exe` 添加专用网络放行规则。

## 5. 单元测试与构建矩阵

新增用例（`tests/common_tests.cpp`）：

- `TestTransferUploadFlow`：3 块上传、ACK 收尾、SHA 落盘校验、SHA 不匹配返回 `E_HASH` 且删除文件；
- `TestTransferDownloadFlow`：3 块发送、`RDT1E` 结束帧、`transfer_end` 收尾、文件名/SHA 正确；
- `TestTransferErrors`：路径穿越 `E_PATH`、缺文件 `E_NOTFOUND`、0/超限 `E_TOOBIG`、空传输取消 `E_CANCELLED`、并发 `E_BUSY`、指令占用 `E_BUSY`；
- `TestShellRunner`：echo 成功与退出码、输出截断（cap 4 KB）、`ping -n 20` 超时 `E_TIMEOUT` 且 <8 s 返回。

结果：`build\x64\{Debug,Release}\tests.exe`、`build\x86\{Debug,Release}\tests.exe` 全部 `All tests passed`；四套配置构建通过（修复 x86 下 `std::min(uint64_t, size_t)` 类型推导失败）。

## 6. 兼容与回归

- **DPI**：宿主 125%（120 DPI）实测工具窗口完整；`RDP_UI_DPI` 仍只影响主窗口布局调试。
- **x86 WOW64**：四套构建 + 单测在 x64 宿主 WOW64 下通过（非真实 Win7 x86 系统，沿用 R2 结论）。
- **Win7 三主题/高对比度**：R3 未在被控端新增窗口控件（仅复用既有状态栏文字与自绘按钮）；工具窗口位于主控端，标签/输入框使用系统颜色、按钮沿用 `ui_theme` 自绘，高对比度下保持可读。主题回归沿用 R2 结论，未做重复切换复测。
- **R1/R2 回归**：协议/中继/指令/下载/提权相关单测全部通过；R2 侧信道指令路径未改动语义（仅新增 `shell_run` 分支与 `E_BUSY` 闸门）。

## 7. 已知限制

- 传输为单任务串行，且与 `download/exec/shell_run` 互斥（`E_BUSY`）；不支持断点续传、目录递归、多文件队列。
- 上传/下载在 UI 线程做 32 KB（legacy）分块磁盘读写，100 MB 大文件期间界面可能短暂卡顿。
- 非 legacy 通道块降为 512 B，吞吐明显下降（设计如此）。
- 取回仅限 `rdp_tools`/`rdp_transfer` 两个受控根；其它路径一律拒绝。
- shell 仅 6 条白名单命令，不支持自定义参数；输出 16 KB 截断、30 s 超时。
- 传输取消后对端可能仍收到少量在途块，按 `xfer` 丢弃，不影响后续传输。

## 8. 补测（P1，2026-11-25 22:00）

针对首轮验收缺口补齐并全部通过：

| 用例 | 结果 |
| :-- | :-- |
| Win7 第二条白名单命令 | 通过（`ping 127.0.0.1`，4 次回复 TTL=128，退出码 0，3026 ms；与 ipconfig 合计 2 条） |
| 诊断窗口退出码/耗时 | 通过（宿主/x86/Win7 均显示“命令完成 · 退出码 0 · N ms”） |
| 取回中途取消 | 通过（60 MB 取回 19% 时取消，显示“已取消传输”，本地 `.part` 删除） |
| 传输中断开清理 | 通过：点击“断开”后 5 s 内删除 `.part` 并写 `E_DISCONNECTED` 审计；强杀客户端由 10 s 块超时兜底 |
| 传输超时 | 通过（单测：块超时 → `E_TIMEOUT` 结束帧 + 删除 `.part`） |
| 传输审计字段 | 通过（方向、文件名、大小、结果、`elapsed_ms`） |
| x86 WOW64 | 通过（x86 双端配对；64 KB 上传/取回 SHA256 一致；shell 正常） |
| 非控制者 `E_PERM` | 通过（关闭“允许键鼠控制”后：shell 显示“仅当前控制者可以发送指令”，取回返回 `E_PERM`） |

补测中修复/增强：

- `server/command_server.cpp`：shell 失败回执（含 `E_PERM`）携带 `cmd_id`，主控诊断窗口才能显示失败原因；
- `server/tool_manager.*`：`AppendAudit` 支持 `elapsed_ms`，传输结束记录耗时；
- `server/sharing_session.*`：`TerminateViewer` 返回 attendee id；`server/server_ui.cpp` 在中继 viewer 断开消息中调用 `TransferServer::AbortFor` 立即清理；
- `client/r3_tools_window.*`、`client/client_ui.cpp`：诊断输出区下方显示退出码与耗时；
- `tests/common_tests.cpp`：新增传输超时、审计字段、E_PERM cmd_id、断开中止、传输占用闸门、shell 参数校验用例。

仍为 P2（未补测，风险低）：Win7 三主题/高对比度复测、侧信道不可用提示、101 MB 取回拒绝/空文件/中文文件名、被控端状态栏目视。

## 9. P2 风险项（2026-11-25 22:25）

| 项 | 结果 |
| :-- | :-- |
| 中文文件名 | 通过：上传 64 KB `测试文件.bin`，服务端 SHA256 一致；取回为 `取回文件.bin`，SHA256 一致 |
| 取回边界 | 通过（单测）：空文件 → `E_TOOBIG`；100 MB + 1 稀疏文件 → `E_TOOBIG`（未读 SHA，快速拒绝） |
| 侧信道不可用 | 通过：`RDP_NO_CHANNEL=1` 启动主控，仍可看屏；2003–2008 全部禁用，界面提示“侧信道不可用，仅可看屏” |
| 被控端状态栏 | 通过（截图）：传输中显示“接收传输 30%”，命令执行显示“执行诊断命令…” |
| Win7 Aero | 通过：被控端窗口完整、文字可读 |
| Win7 Basic | 通过：同上（停止 `uxsms`） |
| Win7 经典 | 通过：同上（经计划任务以最高权限停止 `Themes`） |
| 高对比度 | 通过（宿主 + Win7）：宿主工具窗口黑底白/黄字、按钮描边、状态“命令完成 · 退出码 0 · 141 ms”可读；Win7 重新登录后切换正常：黑底白字、输入框白边、按钮/说明/状态栏均清晰，关闭后恢复常规配色 |

> 为支持侧信道降级验证，新增诊断开关 `RDP_NO_CHANNEL=1`（仅主控端，正式环境不设置）。
> Win7 首次高对比度切换卡在“请稍候”，原因是此前停止/恢复 `Themes` 后当前会话的主题引擎进入异常状态（Aero 也无法重新应用）；注销重登后复测通过，记录见 2026-11-26 复测。
> Win7 停止/恢复 `Themes` 后，当前会话的 Aero 组合需要注销重登才会恢复，这是 Win7 自身行为；测试完成后已恢复服务运行状态。

## 10. 结论与后续

R3 验收通过。后续可选项：断点续传/多文件队列、传输限速与后台 I/O、更多白名单诊断命令（需配套参数校验）、Win7 真机 x86 复测。
