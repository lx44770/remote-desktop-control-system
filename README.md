# 远程桌面控制系统

基于 Windows 原生远程协助能力（`IRDPSRAPI*`）的远程桌面系统，由 **Client（主控端）**、**Server（被控端）** 与 **Go 中转服务** 三部分组成。主控与被控凭同一密钥在中转上配对，经中转透明转发 RDP 字节流；被控端创建桌面分享会话，主控端观看画面并下发键鼠操作，另附侧信道指令能力。

> 当前状态：**MVP + R1 多人同连 + R2 可运维版 + R3 文件传输/诊断命令 + R4 远程调试/现场快照 + R5 备份上传/双屏查看已完成**——本机三进程验收通过；Win7 x64 虚拟机跨机看屏、鼠标、键盘均通过；Win7 断线重连 P1 已修复并复测；1%/3% 丢包已补测通过；高对比度、96 DPI、Win7 三套主题、远程会话内运行均通过；Win7 x86 为 WOW64 部分覆盖；真实 144 DPI 经确认本阶段跳过。阶段 9（UDP 辅助模块）按入口条件不启动，作为 backlog 保留。R1 支持同一被控端最多 4 位主控同时观看（可配），同一时刻仅最早在线的主控可控。R2 增加 RDP 虚拟通道 `RDPCTL` 侧信道、URL+SHA256 工具下发与受控执行、DPAPI 配置与登录自启、低权先连再提权重连。R3 增加双向文件传输（上传/取回/取消）与 6 条白名单诊断命令。R4 增加一键准备 VS 远程调试（msvsmon）与现场快照（截图 + 系统/网络/进程/会话/错误日志）回传，AI 建议动作仅可映射到白名单命令或已下发工具并需人工确认。R5 增加被控目录备份打包回传（zip store，主控同名自动追加 `_1`）与多显示器列表/聚焦查看。详见 [R4 验收报告](docs/r4_acceptance_report.md)、[R3 验收报告](docs/r3_acceptance_report.md) 与 [历史验收报告](docs/acceptance_report.md)。

## 系统架构

```
Client ── TCP ──► 中转（Go 服务） ◄── TCP ── Server
  IRDPSRAPIViewer          net.Conn 双向拷贝        IRDPSRAPISharingSession
         └──────── 同一条中继管道上的 RDP 字节流 ────────┘
```

| 端 | 职责 |
| :-- | :-- |
| Client | 持密钥 `connect` 中转；本机回环承接 Viewer；显示画面、发送键鼠 |
| Server | 持密钥 `register` 中转；创建桌面分享；发送 invitation；与中转双向中继 |
| 中转（Go） | 按密钥登记被控端；为每个主控分配编号并配对独立数据管道（`ATTACH`），透明转发 TCP 字节，不解析 RDP |

## 功能范围

- **基础远控**：远程看桌面、授权后键鼠控制、固定密钥常驻、多人同连（默认 4 位主控同时观看；同一时刻仅最早在线的 1 位主控可键鼠操作，其离开后自动转移）
- **侧信道（R2）**：RDP 虚拟通道 `RDPCTL`，白名单指令 `status/ping/download/exec/elevate`；仅当前控制者可发，非控制者返回 `E_PERM`
- **工具下发（R2）**：被控端按 URL 下载到 `%TEMP%\rdp_tools\`，SHA256 校验后由控制者显式执行；下载不自动运行
- **常驻与提权（R2）**：`%APPDATA%\RemoteDesktop\server.ini`（密钥 DPAPI 加密）、登录自启、`--autostart`/`--reconnect`、本地按钮 + 远程 `elevate` 触发 UAC 提权重连
- **双向文件传输（R3）**：主控“文件传输”窗口上传本地文件到被控 `%TEMP%\rdp_transfer\`，或按相对路径从 `rdp_tools`/`rdp_transfer` 取回；分块传到 ACK 确认、SHA256 校验、进度与取消；单文件 ≤100 MB
- **诊断命令（R3）**：6 条白名单命令（ipconfig /all、tasklist、systeminfo、whoami /groups、netstat -ano、ping）；输出 16 KB 截断、30 s 超时、OEM→UTF-8；仅当前控制者可用
- **VS 远程调试（R4）**：主控一键在被控端定位并启动 `msvsmon.exe`（固定参数 `/noauth /anyuser /silent /port <端口>`，默认 4026），回执显示被控地址、端口与调试器版本；停止分享自动结束调试器
- **现场快照（R4）**：一键采集被控截图（`screen.png`）+ 系统/网络/进程/会话/近 24 h 应用错误报告（`report.txt`），打包回传主控 `%TEMP%\rdp_snapshot_<ts>\`；支持复制摘要到剪贴板、打开快照目录
- **建议动作（R4）**：外部 AI 的建议只能映射到白名单命令或已下发工具，人工确认后执行，结果追加到主控快照目录 `actions.txt`；不执行 AI 返回的原始字符串
- **备份上传（R5）**：主控选择被控端目录（拒绝系统关键目录/盘符根），被控端递归打包为 zip（store，资源管理器可直接解压）并回传；主控选择本机目录保存，同名自动追加 `_1`，SHA256 校验；单文件 ≤100 MB、总量 ≤98 MB、≤5000 文件
- **双屏查看（R5）**：被控端枚举显示器（分辨率/主屏/设备名），主控工具窗口下拉切换；选择单屏时按比例放大并裁剪聚焦，单显示器自动只显示一项；窗口缩放后保持聚焦
- **扩展能力**：远程文件映射、会话录屏（后续迭代）

## 工程约束

- 平台：主控/被控支持 **Windows 7 及以上、32/64 位**；不支持 macOS / Linux 桌面
- 界面：仅 **Win32 原生 API**（窗口、对话框、通用控件、`.rc` 资源），**禁止 Qt / MFC / DuiLib 等 UI 库**
- 依赖：尽量少引入第三方库
- 目标场景：关注差环境（PE、残缺服务、无管理员权限、安全软件干扰），以能启动、能连上为先
- 中转：Go 单可执行文件，满足演示规模并发即可，不追求高并发

## 目录结构

```
common/           # 协议、通用工具（静态库）
client/           # 主控端（C++ / Win32）
server/           # 被控端（C++ / Win32）
relay/            # Go 中转服务
tests/            # 断言式单元测试
build/            # CMake 生成物（不入库）
.trae/documents/  # 需求、技术方案、测试方案、任务拆分
需求说明文档.md    # 原始需求
README.md
```

## 构建环境

| 组件 | 要求 |
| :-- | :-- |
| 编译 | Visual Studio 2022（Desktop development with C++） |
| 构建 | CMake 3.21+ |
| 语言 | C++17（Win32 / COM）、Go 1.21+ |
| 系统 | Windows 7+（编译机可用 Windows 10/11，产物需兼容 Win7） |

运行时依赖均为系统组件：`ws2_32`、`ole32`、`oleaut32`、`crypt32`、`bcrypt`、`winhttp`、`shell32`、`iphlpapi.dll`、`version.dll`、`psapi.dll`（R4 快照/版本读取，系统自带）、`gdiplus.dll`（延迟加载）、`atl.dll`（Viewer 宿主，运行时 `LoadLibrary` 检测；缺失时提示「Viewer 宿主不可用」，不影响其余流程）。

### C++（x64 / x86）

```powershell
cmake -S . -B build/x64 -G "Visual Studio 17 2022" -A x64
cmake --build build/x64 --config Release

cmake -S . -B build/x86 -G "Visual Studio 17 2022" -A Win32
cmake --build build/x86 --config Release
```

产物位于 `build/<平台>/Release/`（`client.exe`、`server.exe`、`tests.exe`，以及仅用于验收的 `r2_marker.exe`）。

### 单元测试

```powershell
.\build\x64\Release\tests.exe
```

### Go 中转

```powershell
cd relay
go build -o ..\build\relay.exe .
..\build\relay.exe -listen :9000
```

参数：`-listen`（默认 `:9000`）、`-max-viewers`（同一被控端同时在线主控上限，默认 4，范围 1..16）、`-connect-wait`（主控等待分配/接入时长，默认 10 秒）、`-buffer`（转发缓冲，默认 65536）、`-register-hold`（保留参数，默认 0 表示被控注册后常驻）。

### 可选环境变量

- `RDP_PUMP_BUFFER`：本地数据泵缓冲区（4 KB–1 MB，默认 64 KB），两端通用；非法值回退默认。
- `RDP_DIAG_LOG`：设为 `1` 时把诊断日志写入 `%TEMP%\rdp_r2_poc\`（默认关闭，仅排障用）。
- `RDP_UI_DPI`：强制 UI 布局 DPI（96–192，如 96/120/144），用于多 DPI 布局验证；不设置时跟随系统。
- `RDP_NO_CHANNEL`：仅主控端；设为 `1` 时跳过 `RDPCTL` 虚拟通道，用于验证“侧信道不可用、仅可看屏”的降级路径（默认关闭）。

## 已知限制与安全说明

- **多人同连（一被控对多主控）**：默认上限 4 位，由中转 `-max-viewers` 强制执行；满员时新主控提示“被控端观看人数已满”。被控端默认对全部主控仅观看；勾选“允许键鼠控制”后仅最早在线的 1 位主控可控，其断开后自动转移给下一位，取消勾选 1 s 内全部降为观看。主控端不显示“自己是否持有控制权”（控制权归属以被控端状态栏为准）。
- **中转运行平台**：relay 用 Go 1.21+ 构建，要求 Windows 10 / Server 2016 及以上；主控/被控仍支持 Win7 SP1。若需 Win7 中转，需改用 Go 1.20 及以下工具链自行构建。
- **中转信任模型**：`REGISTER`/`CONNECT` 与邀请票据经中转明文传输，无 TLS、无账号体系；持有密钥即可配对。RDP 数据流本身由 Windows RDP 做端到端加密，中转只搬运密文字节，但中转可见密钥、连接时间与流量元数据。请将中转部署在可信网络，或在外层加 TLS/白名单/访问控制，不要无防护直接暴露公网。
- **票据与日志**：邀请票据不落盘；客户端/服务端日志不记录票据原文。
- **键盘与丢包**：键盘已在 Win7 x64 虚拟机跨机验证通过；1%/3% 丢包下（实测 1.04%/2.92%）连接、看屏、键鼠与 3 分钟稳定性均通过，详见 [弱网测试报告](docs/weak_network_report.md)。
- **Win7 断线重连与重复分享**：主控断开后被控端保留分享会话、仅重新注册中转并复用邀请，主控可手动重连，无需重启被控进程；显式“停止”后再“开始分享”也会在同一进程重新创建会话（两者均已在 Win7 x64 复测通过）。断开后重新注册的等待窗口为 30 s，超时后点一次“开始分享”即可恢复等待。
- **配对时序**：被控端点“开始分享”后需在 15 s 内完成主控连接，否则中转登记过期；主控 `CONNECT` 等待窗口为 10 s。超时后重开一次“开始分享”即可。
- **弱网指标**：临时代理矩阵下基线首帧 4.0–4.9 s，150 ms RTT 视觉回显约 675 ms，弱网首帧/回显未达标；详见 [弱网测试报告](docs/weak_network_report.md)。
- **兼容性**：Win7 x64 已验证看屏与键鼠；R1 双主控在 Win7 x64 下完成看屏、控制权仲裁/转移与容量拒绝，并用跨机点击计数验证输入门控（仅最早在线者可注入，其余主控点击被拦截）；高对比度、96 DPI、Aero / Basic / 经典三套主题、远程会话（mstsc）内运行均通过（高对比度下输入框改用系统窗口色）；Windows PE 已用官方 ADK 构建的 WinPE ISO 验证：可启动、界面完整可读，配对后明确提示“创建分享会话失败 (0x80040154)”；Win7 x86 为 WOW64 部分覆盖（x86 双端启动、配对、看屏通过，非真正 Win7 x86 系统；经确认本阶段不做真机复测）；真实 144 DPI 经确认本阶段不做复测；`atl.dll` 缺失时主控会提示 Viewer 宿主不可用且不崩溃。
- **R2 侧信道与工具下发**：虚拟通道使用 `CHANNEL_FLAGS_LEGACY`（Win7/Win11 实测必须；普通标志返回 `E_UNEXPECTED`）；逻辑指令 ≤32 KB，按 `RD2|<id>|<seq>|<total>|<base64>` 分帧，单帧 ≤800 字符。仅当前控制者可发指令；非控制者返回 `E_PERM`。
- **R2 配置与提权**：配置位于 `%APPDATA%\RemoteDesktop\`，密钥仅 DPAPI 密文（当前用户），不做明文回退；登录自启写 `HKCU\...\Run`。提权使用 `runas`，UAC 必须由现场用户确认；若使用其他管理员账户，`%APPDATA%` 不同，配置需重填。提权后主控需手动重连（本迭代不做自动重连）。
- **R2 下载安全**：文件仅落在 `%TEMP%\rdp_tools\`，单文件 ≤100 MB，下载超时 60 s；执行前复核 SHA256；下载完成不自动执行。审计日志 `%APPDATA%\RemoteDesktop\audit.log` 不记录密钥与完整 URL。
- **R3 文件传输**：单任务串行，且与 `download/exec/shell_run` 互斥（`E_BUSY`）；不支持断点续传/目录递归/多文件队列。上传落 `%TEMP%\rdp_transfer\`，取回仅限 `rdp_tools`/`rdp_transfer` 两个受控根（拒绝绝对路径、UNC、`..`）。legacy 通道块 32 KB、非 legacy 512 B；块超时 10 s、整体 10 min；UI 线程分块读写，大文件期间界面可能短暂卡顿。
- **R3 诊断命令**：仅 6 条白名单命令，不支持自定义参数；输出 16 KB 截断、30 s 超时（Job 对象终止）。非当前控制者返回 `E_PERM`。
- **R4 VS 远程调试**：不随包分发 `msvsmon`；查找顺序 `%TEMP%\rdp_tools\msvsmon\msvsmon.exe` → VS2022/2019 安装目录（按进程位数优先，另一位数回退）；固定参数 `/noauth /anyuser /silent /port`，仅接受 1024–65535 端口；`/noauth` 允许同网段访问调试端口，首次使用需在工具窗口确认风险；未提权时仍启动并提示防火墙放行；停止分享自动结束调试器，不做开机自启。VS2022 调试器对 Win7 目标的兼容性以实测为准（不支持时返回明确错误/版本信息）。
- **R4 现场快照**：`screen.png` + `report.txt`（≤64 KB）打包为 `snapshot.rdpkg`；单文件 ≤20 MB、总量 ≤50 MB；锁屏/安全桌面截屏失败时写 `screen.error.txt` 并返回 `E_PARTIAL`，事件日志不可读时降级为“事件日志不可用”；快照目录保留 24 小时自动清理；采集期间与传输互斥（`E_BUSY`）。
- **R4 建议动作**：不内置 AI、不自动执行；仅白名单命令与 `%TEMP%\rdp_tools` 内已校验工具；`actions.txt` 记录在主控快照目录；回执中的 `files`/`partial` 因 JSON 层不支持数组，使用 `;` 分隔字符串。
- **Win7 防火墙**：Win7 首次运行被控端时 Windows 防火墙会弹窗询问，未放行时中转/下载等网络操作会失败并提示 `E_NET`；需在提示中选择“允许访问”，或预先为 `server.exe` 添加入站/出站放行规则。远程调试端口（默认 4026）同样可能被防火墙拦截，需现场允许。
- **功能范围**：远程文件映射、双屏、录屏、备份等能力仍不在本版本；不内置 AI 模型，不自动执行建议动作。

## 相关文档

- [需求说明文档.md](需求说明文档.md)：项目背景、架构、功能与验收点
- [R4 验收报告](docs/r4_acceptance_report.md)：VS 远程调试、现场快照、建议动作、宿主/Win7、单测与构建矩阵结果
- [R3 验收报告](docs/r3_acceptance_report.md)：文件传输、诊断命令、宿主/Win7 跨机、单测与构建矩阵结果
- [本机验收报告](docs/acceptance_report.md)：阶段 8 验收结果、已知限制与跨机验收步骤
- [R2 验收报告](docs/r2_acceptance_report.md)：侧信道、下发/执行、配置/自启、提权的验收结果与未完成项
- [弱网测试报告](docs/weak_network_report.md)：延迟/带宽矩阵、结论与环境限制
- R1 多人同连：[需求](.trae/documents/multi_viewer_requirements.md) · [技术设计](.trae/documents/multi_viewer_design.md) · [验收测试用例](.trae/documents/multi_viewer_test_plan.md)
- R2 可运维版：[需求](.trae/documents/r2_requirements.md) · [技术设计](.trae/documents/r2_design.md) · [验收测试用例](.trae/documents/r2_test_plan.md) · [任务清单](.trae/documents/r2_tasks.md)
- R3 文件传输/诊断命令：[需求](.trae/documents/r3_requirements.md) · [技术设计](.trae/documents/r3_design.md) · [任务清单](.trae/documents/r3_tasks.md)
- R4 远程调试/现场快照：[需求](.trae/documents/r4_requirements.md) · [技术设计](.trae/documents/r4_design.md) · [任务清单](.trae/documents/r4_tasks.md)
- `.trae/documents/`：需求定稿、技术方案、测试方案、任务拆分

## 合规声明

本项目仅用于授权的远程协助与自有设备管理。基于竞品逆向分析（REA）所得仅作思路参考，禁止搬用受保护代码或资源。
