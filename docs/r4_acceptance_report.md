# R4 验收报告：VS 远程调试 + 现场快照 / 建议动作

- 验收日期：2026-11-26
- 范围：R4 需求 `r4_requirements.md`、设计 `r4_design.md`、任务 `r4_tasks.md`
- 环境：
  - 宿主：Windows 11 x64（125% DPI），relay/server/client 本地三进程 + Win7 x64 虚拟机跨机
  - 被控 VM：Windows 7 SP1 x64（`192.168.126.129`，NAT；VMnet8 宿主 `192.168.126.1`）
  - 构建：VS2022 + CMake，`/MT` 静态运行库；x64/x86 × Debug/Release 四套

## 1. 结论

R4 功能已完成并通过验收：**一键准备/停止 VS 远程调试（msvsmon）**、**现场快照采集与回传**、**建议动作人工确认执行**在宿主本机完成协议级与 UI 级端到端验证；Win7 x64 完成全量单元/集成测试；四套配置构建与单测全绿。新增能力复用 R2 侧信道（`RDPCTL` + `RD2` JSON）与 R3 传输（`RDT1`），仅当前控制者可用，快照与传输互斥。

## 2. 实现概览

| 项 | 实现 |
| :-- | :-- |
| 协议 | `common/r4_protocol.*`：命令名、端口校验（1024–65535，缺省 4026）、`RDPSNAP1` bundle 编解码、摘要格式化、`;` 分隔名称列表 |
| 指令 | `debug_prepare {port}`、`debug_stop`、`snapshot_prepare`；仅当前控制者，传输占用时 `E_BUSY` |
| msvsmon 定位 | `%TEMP%\rdp_tools\msvsmon\msvsmon.exe` → `%ProgramFiles%\Microsoft Visual Studio\{2022,2019}\<版本>\Common7\IDE\Remote Debugger\{x64,x86}\msvsmon.exe`，按进程位数优先、另一位数回退 |
| msvsmon 启动 | `CreateProcessW` 固定参数 `/noauth /anyuser /silent /port <端口>`；500 ms 存活检查；记录 pid/端口/版本/路径；停止分享时 `TerminateProcess`；Win7 + VS2022 版本组合给出兼容性提示 |
| 快照 | `%TEMP%\rdp_transfer\snapshot_<ts>\`：`screen.png`（GetDC+BitBlt+GDI+ PNG）、`report.txt`（UTF-8 BOM，≤64 KB：系统/网络/进程前 200/共享会话/近 24 h 应用错误）、`snapshot.rdpkg`（`RDPSNAP1`） |
| 快照限制 | 单文件 ≤20 MB、总量 ≤50 MB、名称白名单（`screen.png`/`report.txt`/`screen.error.txt`）；截屏失败写 `screen.error.txt` 并返回 `E_PARTIAL`（ok=true，附 bundle） |
| 快照回传 | 主控用 R3 `transfer_begin` 下载 `snapshot_<ts>/snapshot.rdpkg` 到 `%TEMP%\rdp_snapshot_<ts>\`，校验 SHA256 后解包并删除 rdpkg |
| 主控 UI | 工具窗口高度 600→780（DPI 缩放），新增“运维辅助”：端口/准备/停止/状态、采集/打开目录/复制摘要/执行建议动作（按钮 3005–3010，控件 1007–1009） |
| 建议动作 | 自定义对话框（白名单命令 / 已下发工具 + AI 建议提示），确认后走 `shell_run` / `exec`；结果追加主控快照目录 `actions.txt` |

> 实现偏差（同设计 §9）：未提权仍启动 msvsmon 并在回执带 `warning`；`actions.txt` 写主控本地快照目录；bundle 单文件回传。因 JSON 层不支持数组，回执 `files`/`partial` 使用 `;` 分隔字符串。

## 3. 宿主本机验收（2026-11-26）

### 3.1 协议级端到端（`tests.exe` 内 `TestR4HostE2E`）

| 用例 | 结果 |
| :-- | :-- |
| `debug_prepare` 非法端口 70000 | 通过（`E_ARG`） |
| 非当前控制者发起 | 通过（`E_PERM`） |
| 本机 msvsmon 定位并启动 | 通过（端口 4099；版本 `17.14.20325.5805`；返回 host/pid/elevated） |
| `debug_stop` | 通过（`stopped=true`，进程在 4 s 内退出） |
| 传输占用时 R4 指令 | 通过（`debug_prepare`/`snapshot_prepare` 均 `E_BUSY`） |
| `snapshot_prepare` | 通过（`OK`；bundle 存在、SHA256 与回执一致、可解析出 `report.txt` 与 `screen.png`，报告含共享会话段） |
| msvsmon 位数匹配 | 通过（x64 进程启动 `...\Remote Debugger\x64\msvsmon.exe`；x86 进程启动 `...\Remote Debugger\x86\msvsmon.exe`，版本均为 `17.14.20325.5805`） |
| msvsmon 缺失 | 通过（`RDP_TEST_MSVSMON_DIR`/`RDP_TEST_VS_ROOT` 指向空目录 → `E_NOTFOUND`，提示放置 `rdp_tools\msvsmon`） |

### 3.2 UI 端到端（Win32 消息驱动，`build\x64\Release` 三进程）

| 用例 | 结果 |
| :-- | :-- |
| 工具窗口“运维辅助” | 通过（窗口 620×780 逻辑像素；125% DPI 下物理约 775×975） |
| 首次准备远程调试 | 通过（弹出 `/noauth` 风险确认，确认后启动） |
| 调试就绪回执 | 通过（`远程调试：已就绪 192.168.18.1:4026 (17.14.20325.5805)`；未提权黄色提示“首次监听可能触发防火墙…”，与设计偏差 1 一致） |
| 停止远程调试 | 通过（状态“远程调试：已停止”） |
| 采集现场快照 | 通过（摘要 `快照 2026-11-26 21:14:13 \| LAPTOP-473A6RUR \| 进程 360 \| 错误 2`；目录 `%TEMP%\rdp_snapshot_20261126_211413`） |
| 快照文件 | 通过（`report.txt`、`screen.png` 存在；`screen.png` 485,066 字节，SHA 校验通过、rdpkg 已删除） |
| 复制摘要 | 通过（剪贴板包含“远程桌面现场快照”正文） |
| 执行建议动作 | 通过（动作对话框 → 白名单 `ipconfig /all`；`actions.txt` 记录时间/类型/命令/结果/退出码 0/输出前 1 KB） |
| 停止分享自动结束调试器 | 通过（msvsmon 就绪后被控端点“停止”，1 s 内 `msvsmon.exe` 进程全部退出；需求 1.4） |

> 自动化脚本与测试快照目录（`%TEMP%\rdp_snapshot_20261126_211413`、`%TEMP%\rdp_transfer\snapshot_20261126_211413`）已按用户确认清理。

## 4. Win7 x64 跨机验收（2026-11-26）

方式：宿主用 `vmrun copyFileFromHostToGuest` 将最新 `build\x64\Release\tests.exe`（含 `snapshot code`/`debug code` 诊断输出）复制到 Win7 桌面，用户登录后双击运行，退出码 `0`，全量 `All tests passed`（含 `TestR4PortValidation`、`TestR4Bundle`、`TestR4SnapshotSummary`、`TestR4NameList`、`TestDebugLocate`、`TestDebugStartNotFound`、`TestSnapshotCapture`、`TestR4HostE2E`）。

| 用例 | 结果 |
| :-- | :-- |
| 现场快照采集 | 通过（`snapshot code=OK`、`missing` 为空、`size=106319`；bundle 可解析，`report.txt` 含系统/进程/共享会话段） |
| 快照截图 | 通过（无缺失项，说明 `screen.png` 在 Win7 会话内采集成功） |
| 快照 SHA / 回传文件 | 通过（`TestR4HostE2E`：读取 `snapshot_<ts>/snapshot.rdpkg`，SHA256 与回执一致） |
| msvsmon | Win7 未安装 Visual Studio 时 `debug_prepare` 返回 `E_NOTFOUND` 并提示放置 `%TEMP%\rdp_tools\msvsmon\` |
| VS2022 + Win7 组合提示 | 通过（将宿主 VS2022 x64 `msvsmon.exe` 预置到 `%TEMP%\rdp_tools\msvsmon\`）→ `E_EXEC`，消息含“VS2022 远程调试器可能不支持 Win7 目标，建议使用 VS2019 版 Remote Debugger”，并回填 `version=17.14.20325.5805` 与调试器路径；`0x36B1` 为单文件缺少 SxS 依赖，提示逻辑已满足需求 5.1 |
| 清理 | 通过（桌面测试文件与客户机临时日志已删除，虚拟机已关机） |

> Win7 截图成功与否取决于会话是否锁屏；本次已断言 `snapshot code=OK` 且 `missing` 为空，即截图成功。

## 5. 单元测试与构建矩阵

新增用例（`tests/common_tests.cpp`）：

- `TestR4PortValidation`：1024/4026/65535 有效；0/1023/65536/非数字/小数无效；缺省 4026；
- `TestR4Bundle`：两文件往返、空文件、白名单外名称、路径分隔符、重复名称、单文件超限、坏 magic、截断、尾随数据、超长名称、声明大小超限；
- `TestR4SnapshotSummary` / `TestR4NameList`：摘要与名称列表固定文本；
- `TestDebugLocate`：`RDP_TEST_MSVSMON_DIR`/`RDP_TEST_VS_ROOT` 注入，工具目录优先、VS 目录按位数优先、全部缺失时提示；
- `TestDebugStartNotFound`：注入空目录后 `StartMsvsMon` 返回 `E_NOTFOUND` 且提示 `rdp_tools` 放置路径；
- `TestSnapshotCapture`：真实采集并校验 bundle/报告，打印 `snapshot code/size/missing`；
- `TestR4HostE2E`：真实 msvsmon 启停、快照 SHA、`E_ARG`/`E_PERM`/`E_BUSY`，打印 `debug code/version/path` 以验证位数选择。

结果：`build\x64\{Debug,Release}\tests.exe`、`build\x86\{Debug,Release}\tests.exe` 全部 `All tests passed`；四套配置构建通过。
补测发现并修复：WOW64 下 32 位进程的 `%ProgramFiles%` 指向 x86 目录，导致 x86 被控端找不到安装在 `C:\Program Files` 的 VS2022 调试器；现已补充 `ProgramW6432` 搜索根，修复后 x86 进程正确启动 `...\Remote Debugger\x86\msvsmon.exe`（x64 仍为 x64）。同时补齐 Win7 + VS2022 组合提示：启动失败/启动后立即退出/成功 warning 三个分支均附加兼容性提示，失败回执也回填 `version`/`path`。

## 6. 兼容与回归

- R1/R2/R3 全量单测在四套配置下保持通过（含侧信道、传输、shell、多人规则）。
- 125% DPI：工具窗口按 `ScaleForDpi` 布局，新增区在 780 高度内完整可见；DPI 感知截图实测工具窗口 775×975、建议动作对话框 800×400 物理像素，无裁切。
- 高对比度（2026-11-26 补测，Windows 11“夜空”对比度主题，真实系统 HC：`COLOR_WINDOW` 黑 / `COLOR_WINDOWTEXT` 白）：
  - 工具窗口“运维辅助”区全部控件为黑底白字/黄字按钮/黄边输入框，端口框、准备/停止、两个状态标签、采集/打开目录/复制摘要/执行建议动作均完整可读；
  - “执行建议动作”对话框提示文字、类型/命令下拉、目标与工具路径输入框、执行/取消按钮完整可读；
  - 补测发现并修复一处布局缺陷：对话框“工具路径”标签使用固定 y 并与输入框重叠；已改为随布局定位，并将对话框高度 300→320（修复后 HC 截图复核通过）；
  - 测试后已将对比度主题恢复为“无”（`COLOR_WINDOW` 白 / `COLOR_WINDOWTEXT` 黑），系统配色复原。
  - 说明：Windows 11 下仅调用 `SystemParametersInfo(SPI_SETHIGHCONTRAST)`/改注册表不会触发实际主题换肤，需经“设置 → 辅助功能 → 对比度主题”应用；本次用 UI 自动化完成切换与还原。
- x86（WOW64）：四套单测通过；x64 进程启动 x64 msvsmon、x86 进程启动 x86 msvsmon 均已实测（修复 WOW64 `%ProgramFiles%` 重定向后）。

## 7. 已知限制

- 不内置 AI；建议动作只允许白名单命令与 `%TEMP%\rdp_tools` 内已校验工具，且必须人工确认；不执行 AI 原始字符串。
- `%TEMP%\rdp_tools\msvsmon\` 需操作者预置（或本机已安装 VS）；`/noauth` 允许同网段访问调试端口，首次使用需确认；停止分享自动结束调试器。
- 快照单文件 ≤20 MB、总量 ≤50 MB、报告 ≤64 KB；锁屏时无截图（`E_PARTIAL` + `screen.error.txt`）；快照目录保留 24 h 自动清理。
- 快照采集期间与传输互斥（`E_BUSY`）；事件日志不可读时报告降级为“事件日志不可用”。
