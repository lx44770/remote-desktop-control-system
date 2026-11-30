# 操作记录

## 2026-11-23 18:00

- 操作类型：新增
- 影响文件：
  - `common/json.*`、`common/channel_codec.*`、`common/crypto.*`、`common/command.*`、`common/app_config.*`、`common/autostart.*`
  - `server/command_server.*`、`server/downloader.*`、`server/tool_manager.*`、`server/elevation.*`
  - `server/sharing_session.*`、`server/server_controller.*`、`server/server_ui.cpp`
  - `client/command_client.*`、`client/viewer_host.*`、`client/client_controller.cpp`、`client/client_ui.cpp`
  - `CMakeLists.txt`、`tests/common_tests.cpp`、`tests/helper_marker.cpp`
  - `README.md`、`docs/acceptance_report.md`、`docs/r2_acceptance_report.md`
  - `.trae/documents/r2_design.md`、`.trae/documents/r2_test_plan.md`、`.trae/documents/r2_tasks.md`
- 变更摘要：完成 R2 可运维版（RDP 虚拟通道侧信道、工具下载/SHA256/受控执行、DPAPI 配置与登录自启、低权先连再提权重连）。
- 原因：补齐原始需求 A4/A5 及部署运维能力。
- 测试状态：已测试（四套单元测试全绿；本机与 Win7 x64 跨机 status/download/exec/权限/自启/提权取消/409 重试通过；真实 UAC 批准待现场确认）。

## 2026-11-23 20:45

- 操作类型：修改
- 影响文件：
  - `client/client_ui.cpp`、`server/server_ui.cpp`（新增 `RDP_UI_DPI` 布局调试覆盖，范围 96–192）
  - `README.md`（环境变量说明）
  - `.trae/documents/r2_test_plan.md`（10.2 P2 兼容性结果）
  - `docs/r2_acceptance_report.md`（4.4 P2 兼容性结果与阻塞项）
- 变更摘要：完成 P2 兼容性测试：96/120/144 DPI、高对比度、WOW64 x86 通过；Win7 Aero 通过，Basic/经典因控制台锁屏阻塞；PE/HTTPS 维持阻塞。
- 原因：补齐 R2 测试计划中的兼容性用例，并保留可重复的 DPI 布局验证手段。
- 测试状态：已测试（P2 部分项阻塞，已在测试计划与验收报告中记录）。

## 2026-11-24 10:30

- 操作类型：修改
- 影响文件：
  - `.trae/documents/r2_test_plan.md`（CP-R2-002 更新为通过）
  - `docs/r2_acceptance_report.md`（4.4 与阻塞项更新）
- 变更摘要：Win7 客户机解锁后补测 Basic（停止 `uxsms`）与经典（停止 `Themes`）外观：双端窗口完整、文字可读；测试后恢复 `Themes`/`uxsms` 服务与 Aero。
- 原因：完成 P2 兼容性中最后一项可执行用例。
- 测试状态：已测试（仅 PE、外部 HTTPS、真实 UAC 批准仍待现场）。

## 2026-11-24 10:40

- 操作类型：修改
- 影响文件：
  - `client/client_ui.cpp`（状态/下载/执行结果按字段结构区分）
  - `.trae/documents/r2_test_plan.md`、`docs/r2_acceptance_report.md`
- 变更摘要：修复状态诊断回执因包含 `pid` 被误显示为“已启动，pid=…”的问题；补充真实 UAC 批准与外部 HTTPS 下发验证结果。
- 原因：状态回执字段与 exec 回执重叠，原判断顺序导致管理员/主控信息不显示；剩余阻塞项需要闭环。
- 测试状态：已测试（四套单测全绿；UAC 提权重连、HTTPS 下载+SHA256 校验通过）。

## 2026-11-24 11:00

- 操作类型：修改
- 影响文件：
  - `.trae/documents/r2_test_plan.md`、`docs/r2_acceptance_report.md`
  - `README.md`（补充 Win7 防火墙放行说明）
- 变更摘要：Win7 x64 外部 HTTPS 下发通过（577 字节，SHA256 匹配）；WinPE 复核 `relay`/`server.exe` 正常启动、配对后提示 `0x80040154` 不崩溃；剩余阻塞项清零。
- 原因：完成 P2 剩余环境验证，并记录 Win7 防火墙会拦截未放行程序的网络访问（首次运行需允许）。
- 测试状态：已测试（宿主与 Win7 双环境 HTTPS、PE 启动、UAC 批准均通过）。

## 2026-11-25 21:20

- 操作类型：新增
- 影响文件：
  - `common/shell_commands.*`、`common/transfer_protocol.*`、`common/command.*`
  - `server/shell_runner.*`、`server/transfer_server.*`、`server/command_server.*`、`server/sharing_session.*`、`server/tool_manager.*`、`server/server_ui.cpp`
  - `client/transfer_client.*`、`client/r3_tools_window.*`、`client/command_client.*`、`client/client_ui.cpp`、`client/viewer_host.*`
  - `CMakeLists.txt`、`tests/common_tests.cpp`
  - `README.md`、`docs/r3_acceptance_report.md`、`.trae/documents/r3_tasks.md`
- 变更摘要：完成 R3 双向文件传输与 6 条白名单诊断命令；统一“文件传输与诊断”窗口（2007/2008 入口）；传输与 download/exec/shell 互斥，新增 `E_NOTFOUND/E_TIMEOUT/E_CANCELLED/E_UNSUPPORTED`；修复高 DPI 下工具窗口右侧按钮裁切（窗口按系统 DPI 缩放）与 shell 执行中状态误显示“命令完成”。
- 原因：补齐 R3 需求（上传/取回/取消、受限 shell），并保证 125% DPI 与 Win7 跨机可用。
- 测试状态：已测试（四套单测全绿；宿主 10 MB 双向 + SHA、取消、E_BUSY、E_NOTFOUND、E_PATH 通过；Win7 x64 跨机 10 MB 双向 + shell + E_BUSY 通过；x64/x86 Debug/Release 构建通过）。

## 2026-11-25 22:10

- 操作类型：修改
- 影响文件：
  - `server/command_server.cpp`（shell 失败回执含 `E_PERM` 也携带 `cmd_id`）
  - `server/tool_manager.*`（`AppendAudit` 增加 `elapsed_ms`）
  - `server/sharing_session.*`、`server/server_ui.cpp`（中继 viewer 断开时 `TerminateViewer` 返回 attendee id 并立即 `AbortFor` 传输）
  - `client/r3_tools_window.*`、`client/client_ui.cpp`（诊断窗口显示退出码/耗时）
  - `tests/common_tests.cpp`（传输超时、审计字段、E_PERM cmd_id、断开中止、传输占用闸门、shell 参数校验）
  - `docs/r3_acceptance_report.md`、`.trae/documents/r3_tasks.md`
- 变更摘要：补齐 R3 首轮验收缺口（P1）：Win7 第二条命令、取回取消、断开清理、传输超时、x86 WOW64 双端、非控制者 E_PERM、退出码/耗时展示；审计补耗时字段。
- 原因：验收条款逐条对照发现覆盖不足，补齐硬性验收项与断开清理时效。
- 测试状态：已测试（宿主 P1 全通过、x86 WOW64 全通过、Win7 ipconfig+ping 通过；四套单测全绿）。

## 2026-11-25 22:30

- 操作类型：修改
- 影响文件：
  - `client/viewer_host.cpp`（新增诊断开关 `RDP_NO_CHANNEL=1`，用于验证侧信道不可用降级）
  - `tests/common_tests.cpp`（中文文件名上传/取回、空文件与 100 MB+1 取回拒绝）
  - `docs/r3_acceptance_report.md`、`README.md`、`.trae/documents/r3_tasks.md`
- 变更摘要：完成 R3 P2 风险项：中文文件名端到端、取回边界、侧信道不可用降级、被控端状态栏截图、Win7 Aero/Basic/经典三主题、宿主高对比度工具窗口。
- 原因：验收报告中保留的 P2 覆盖缺口需要闭环。
- 测试状态：已测试（四套单测全绿；宿主 P2 用例通过；Win7 三主题截图通过；Win7 高对比度切换卡在系统“请稍候”，改用宿主验证）。

## 2026-11-26 20:00

- 操作类型：修改
- 影响文件：
  - `docs/r3_acceptance_report.md`、`.trae/documents/r3_tasks.md`
- 变更摘要：Win7 高对比度复测通过。重新登录后（此前停/起 `Themes` 导致会话主题引擎异常）高对比度切换正常：黑底白字、输入框白边、按钮与说明文字可读；关闭后恢复常规配色。此前“沿用 R2 结论”的记录已更新。
- 原因：用户要求重新执行 Win7 侧高对比度测试。
- 测试状态：已测试（Win7 SP1 x64 截图验证；关闭高对比度后恢复；测试目录与临时脚本已清理）。

## 2026-11-26 21:30

- 操作类型：新增
- 影响文件：
  - `common/r4_protocol.h/.cpp`（新增：端口校验、`RDPSNAP1` bundle 编解码、摘要/名称列表格式化）
  - `common/command.cpp`（注册 `debug_prepare`/`debug_stop`/`snapshot_prepare`）
  - `server/debug_helper.h/.cpp`、`server/snapshot.h/.cpp`（新增：msvsmon 定位/启停、现场快照采集与打包）
  - `server/command_server.h/.cpp`、`server/server_ui.cpp`（R4 指令、worker 任务、状态栏、停止分享清理调试器）
  - `client/command_client.h/.cpp`、`client/r3_tools_window.h/.cpp`、`client/client_ui.cpp`（运维辅助区、调试交互、快照下载解包、剪贴板、建议动作对话框与 actions.txt）
  - `CMakeLists.txt`、`tests/common_tests.cpp`、`README.md`、`docs/r4_acceptance_report.md`
  - `.trae/documents/r4_tasks.md`
- 变更摘要：完成 R4：一键准备/停止 VS 远程调试（固定参数 msvsmon）、现场快照（截图 + 系统/网络/进程/会话/错误日志）打包回传与 SHA 校验、建议动作人工确认执行并记录 `actions.txt`。
- 原因：补齐原始需求 B0（VS 远程调试 + 远程 AI 辅助）的可部署、可审计实现。
- 测试状态：已测试（四套单元测试全绿；宿主真实 msvsmon 启停、快照回传 SHA、UI 端到端含建议动作通过；Win7 x64 全量单测通过；四套配置构建通过）。

## 2026-11-26 21:45

- 操作类型：修改
- 影响文件：
  - `client/r3_tools_window.cpp`（修复“执行建议动作”对话框“工具路径”标签固定坐标导致与输入框重叠；对话框高度 300→320）
  - `docs/r4_acceptance_report.md`（高对比度补测结果）
  - `.trae/documents/r4_tasks.md`（任务 16 补测结论）
- 变更摘要：补测高对比度场景（Windows 11“夜空”对比度主题 + 125% DPI）：运维辅助区与建议动作对话框黑底白字/黄字按钮/黄边输入框，全部控件完整可读；修复对话框标签重叠缺陷。
- 原因：用户要求补测高对比度，R4 验收报告此前保留“未重复切换高对比度”的覆盖缺口。
- 测试状态：已测试（真实系统 HC 下 DPI 感知截图复核；四套构建/单测全绿；对比度主题已恢复为“无”）。

## 2026-11-26 22:10

- 操作类型：修改
- 影响文件：
  - `server/debug_helper.cpp`（WOW64 下补充 `ProgramW6432` 搜索根，修复 x86 被控端找不到 64 位 Program Files 内 VS 调试器）
  - `tests/common_tests.cpp`（新增 `TestDebugStartNotFound`；`TestR4HostE2E` 输出 `debug code/version/path`）
  - `docs/r4_acceptance_report.md`、`.trae/documents/r4_tasks.md`
- 变更摘要：补齐 R4 剩余测试项：x86（WOW64）被控端启动 x86 msvsmon、msvsmon 缺失 `E_NOTFOUND` 负向、停止分享自动结束 msvsmon（需求 1.4）、Win7 快照截图确认（`snapshot code=OK`、无缺失项）。
- 原因：继续执行 R4 阶段剩余测试项，闭环验收报告中的覆盖缺口。
- 测试状态：已测试（x64/x86 分别启动对应位数 msvsmon；停止分享后 1 s 内进程退出；Win7 全量单测通过且截图成功；四套构建/单测全绿、无新增警告）。

## 2026-11-26 22:20

- 操作类型：修改
- 影响文件：
  - `server/debug_helper.cpp`（启动失败分支附加 VS2022+Win7 组合提示；失败回执回填 `version`/`path`）
  - `tests/common_tests.cpp`（`TestR4HostE2E` 输出 `message`/`warning`）
  - `docs/r4_acceptance_report.md`、`.trae/documents/r4_tasks.md`
- 变更摘要：在 Win7 预置 VS2022 `msvsmon.exe` 验证“不支持的组合”提示：`debug_prepare` 返回 `E_EXEC` 并明确提示建议使用 VS2019 版 Remote Debugger，回执含版本与路径。
- 原因：闭环 R4 需求 5.1 最后一处未实测的组合提示。
- 测试状态：已测试（Win7 实测提示文本与版本/路径；四套构建/单测全绿）。

## 2026-11-26 22:25

- 操作类型：新增
- 影响文件：
  - `common/backup_archive.*`（目录校验、递归收集、reparse 跳过、zip store 写入、上限）
  - `common/monitor_info.*`（显示器枚举与字符串编解码）
  - `common/command.cpp`、`CMakeLists.txt`（注册 `backup_prepare`/`monitor_list`）
  - `server/backup.*`、`server/command_server.*`（打包编排、worker、`E_BUSY`、审计、状态栏）
  - `client/r3_tools_window.*`、`client/client_ui.cpp`、`client/command_client.*`、`client/viewer_host.*`
  - `tests/common_tests.cpp`（R5 单测与宿主 e2e）
  - `.trae/documents/r5_*`、`README.md`
- 变更摘要：完成 R5：被控目录备份打包（zip store）回传与主控保存（同名 `_1`、SHA256），多显示器列表与聚焦查看（失败回退整屏）。
- 原因：补齐原始需求 B1（备份上传）与 B2（双屏）。
- 测试状态：已测试（四套构建/单测全绿；宿主 e2e 含系统解压校验；Win7 实机待补）。

## 2026-11-29 09:20

- 操作类型：修改（恢复与缺陷修复）
- 影响文件：
  - `tests/common_tests.cpp`（`RemoveTree` 增加空路径/盘符根防护与 reparse 跳过）
  - `server/backup.cpp`（备份目录同秒冲突改为追加序号，去除 Sleep 重试）
- 变更摘要：恢复工作区（从 Trae 本地快照与回收站恢复源码/文档），并修复测试清理函数在路径为空时误遍历盘符根、以及同一秒内多次备份目录冲突的问题。
- 原因：R5 测试在空目录备份失败时触发 `RemoveTree("")`，导致工作区文件被误删；已通过快照恢复并补充防护，避免再次发生。
- 测试状态：已测试（四套构建通过；x64/x86 Debug/Release 单测全绿，含 R5 备份与显示器用例）。

## 2026-11-29 10:10

- 操作类型：修改
- 影响文件：
  - `common/backup_archive.*`（新增 `UniqueDestinationPath`，同名 `_1`/`_2` 逻辑下沉公共层）
  - `client/client_ui.cpp`（改用公共保存路径实现）
  - `tests/common_tests.cpp`（新增 `TestR5UniqueDestination`；`TestR5MonitorInfo` 输出显示器数量；`RDP_R5_KEEP_BACKUP=1` 保留备份包）
  - `docs/r5_acceptance_report.md`、`.trae/documents/r5_tasks.md`
- 变更摘要：补齐 R5 Win7 实机验证（全量单测、Shell 资源管理器同款解压）与同名保存单测；记录宿主机单显示器导致双屏聚焦回退整屏。
- 原因：完成 R5 阶段 D 剩余测试项，并让“同名不覆盖”可被单测覆盖。
- 测试状态：已测试（四套构建/单测全绿；Win7 x64 All tests passed；Win7 Shell 解压中文名/子目录/空文件通过）。





