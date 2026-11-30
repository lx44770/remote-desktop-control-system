# R4 技术设计（VS 远程调试 + 远程 AI 辅助）

> 需求见 `r4_requirements.md`。复用 R2 侧信道（`RDPCTL` + `RD2` JSON）与 R3 传输（`RDT1`）。

## 1. 架构与模块

```
Client（主控）
  tools 窗口新增“运维辅助”区
    ├─ 准备/停止远程调试  → CommandClient
    ├─ 采集现场快照      → CommandClient → 下载 bundle（R3 TransferClient）
    ├─ 复制摘要/打开目录/执行建议动作（确认后走 shell_run / exec）
Server（被控）
  CommandServer（控制器校验、E_BUSY、审计）
    ├─ DebugHelper：定位/启动/停止 msvsmon，记录 pid 与端口
    └─ Snapshot：截屏 + 采集系统信息 + 打包 + 落 rdp_transfer
common/
  r4_protocol.*：命令名/参数校验/快照 bundle 编解码
```

新增文件：

| 文件 | 职责 |
| :-- | :-- |
| `common/r4_protocol.h/.cpp` | 命令名常量、端口校验、bundle 写入/解析、摘要格式化（纯函数，可单测） |
| `server/debug_helper.h/.cpp` | msvsmon 路径探测、启动（固定参数）、停止、版本读取 |
| `server/snapshot.h/.cpp` | 截屏（BitBlt+GDI+ PNG）、系统/网络/进程/会话/事件日志文本、bundle 落盘 |
| `client/r4_view.*` | 工具窗口“运维辅助”子区（控件创建/布局/状态/确认对话框） |

## 2. 协议扩展（`common/command.*`）

新增指令（均仅当前控制者，`E_PERM` 统一在 CommandServer 前置校验）：

| 指令 | 参数 | 成功回执 data |
| :-- | :-- | :-- |
| `debug_prepare` | `port` (1024–65535，缺省 4026) | `host`（被控本机 IPv4）、`port`、`version`、`path`、`elevated`(bool)、`warning`(可空) |
| `debug_stop` | 无 | `stopped`(bool) |
| `snapshot_prepare` | 无 | `bundle`（相对路径 `snapshot_<ts>/snapshot.rdpkg`）、`size`、`sha256`、`files`（数组：name/size）、`partial`（失败项数组，空表示完整） |

错误码：`E_NOTFOUND`（msvsmon 缺失）、`E_ARG`、`E_BUSY`、`E_IO`、`E_PARTIAL`（部分快照失败）、`E_ADMIN`（提权相关）。

回执带 `cmd_id`（与 R3 shell 一致），便于工具窗口按请求归位显示。

### 2.1 msvsmon 定位与启动

查找顺序（`DebugHelper::Locate`，返回 exe 路径 + 版本）：

1. `%TEMP%\rdp_tools\msvsmon\msvsmon.exe`（操作者预置，兼容任意版本）；
2. `%ProgramFiles%\Microsoft Visual Studio\2022\{Community,Professional,Enterprise,Preview}\Common7\IDE\Remote Debugger\{x64|x86}\msvsmon.exe`；
3. `%ProgramFiles(x86)%\Microsoft Visual Studio\2019\...`（同上）；
4. 均无 → `E_NOTFOUND` + 提示“请将 msvsmon 目录放到 %TEMP%\rdp_tools\msvsmon\”。

进程位数：`server.exe` 为 x64 时优先 `x64`，x86 时优先 `x86`；另一个位数作为回退（失败后重试一次）。

启动：`CreateProcessW` 固定命令行 `"<exe>" /noauth /anyuser /silent /port <port>`，不继承句柄，工作目录为 exe 所在目录；记录 pid、端口、路径、启动时间。启动后等待 500 ms 检查进程存活；退出则 `E_EXEC` 并返回退出码。

防火墙/提权：不做 `netsh` 修改。未提权时仍启动，回执 `elevated=false` 且 `warning="未提权：首次监听可能触发被控端防火墙提示，请在共享画面中允许"`；`elevated=true` 时不带 warning。若需求 1.5 的“未放行返回 E_ADMIN”与实测冲突，以“启动成功 + warning”为准（见 §9 偏差）。

停止：`debug_stop` 与停止分享时 `TerminateProcess(pid)`；被控端不注册自启/服务。

### 2.2 现场快照

生成目录：`%TEMP%\rdp_transfer\snapshot_<yyyyMMdd_HHmmss>\`，内含：

- `screen.png`：`GetDC(NULL)` + `BitBlt`（CAPTUREBLT）+ GDI+ PNG 编码；失败（锁屏/会话断开）→ 写入 `screen.error.txt` 并计入 partial；
- `report.txt`（UTF-8，≤64 KB）：
  - 系统：`RtlGetVersion` 版本号、计算机名、当前用户、系统运行时长（`GetTickCount64`）；
  - 网络：`GetAdaptersAddresses` 输出 IPv4/IPv6、网关、DNS（每适配器 3 行）；
  - 进程：Toolhelp32 前 200 条（名称/PID/工作集），按内存降序；
  - 会话：共享会话状态、主控数量、当前控制者（由 server_ui 提供的状态回调）；
  - 最近错误：`Application` 事件日志，Level=Error，近 24 h，最多 20 条（来源/时间/EventID/前 200 字符）；读取失败写入“事件日志不可用”。
- `snapshot.rdpkg`：bundle（见 §3），供主控下载。

清理：生成前删除 `rdp_transfer\snapshot_*` 中超过 24 h 的目录。

执行位置：CommandServer worker 线程（与 download/exec/shell 同队列，天然串行）；期间 `TransferServer` 的 `command_busy` 为 true，新的传输返回 `E_BUSY`。

### 2.3 快照回传

1. 主控收到 `snapshot_prepare` OK 后，用 R3 `transfer_begin`（dir=download，path=`snapshot_<ts>/snapshot.rdpkg`）下载到 `%TEMP%\rdp_snapshot_<ts>\snapshot.rdpkg`；
2. 下载完成校验 SHA256，解包为 `screen.png`/`report.txt`，删除 rdpkg；
3. 主控显示摘要：时间、计算机名、进程数、错误数、缺失项；失败时保留已有文件并提示 `E_PARTIAL`。

### 2.4 建议动作确认执行

- 工具窗口“执行建议动作”打开确认对话框：动作类型（白名单命令 / 已验证工具）、命令或文件、参数；正文提示“该动作可能来自外部 AI 建议，请确认后执行”。
- 白名单命令复用 `shell_run`；工具复用 `exec`（仅 `%TEMP%\rdp_tools` 内且已校验 SHA 的文件）。
- 执行结果追加到主控快照目录 `actions.txt`（时间、类型、命令、结果码、退出码、输出前 1 KB）。需求 4.3 的“快照目录”按主控本地目录实现（便于与快照一起交给 AI），见 §9 偏差。

## 3. 快照 bundle 格式（`common/r4_protocol`）

```
magic   "RDPSNAP1\n"           9 字节
count   u32 LE
repeat count:
  name_len u32 LE
  name     UTF-8（仅文件名，禁止路径分隔符）
  size     u64 LE
  data     size 字节
```

限制：name ≤ 128 字节；单文件 ≤ 20 MB；总大小 ≤ 50 MB；解析失败返回 false（不抛异常）。写入使用临时文件 `.part`，完成后重命名。

## 4. 主控 UI（`client/r4_view.*`）

工具窗口高度 600 → 780（DPI 缩放），新增“运维辅助”分组：

```
运维辅助
 [端口 4026] [准备远程调试] [停止]   状态：未启动 / 已就绪 192.168.1.5:4026 (17.0.1234)
 [采集现场快照] [打开快照目录] [复制摘要] [执行建议动作]   状态：最近快照摘要
```

- 按钮 3005–3009，控件 1007–1010；忙碌时禁用冲突按钮；
- 首次“准备远程调试”弹出风险确认（/noauth）；
- 快照下载期间显示“正在回传快照 x%”，可取消；
- 主窗口按钮保持 2007/2008 不变（工具窗口统一入口）。

## 5. 线程与状态

- `DebugHelper` 与 `Snapshot` 只在 CommandServer worker 线程调用；结果经 `PostMessage(WM_APP+18)` 回 UI 发送。
- msvsmon 的 pid 由 server_ui 持有；`ReleaseSharing` 时停止。
- 快照生成期间不阻塞 UI；截屏使用独立 DC，失败不影响看屏。

## 6. 安全

- 仅当前控制者；`/noauth` 首次确认；端口范围校验；命令参数固定。
- 快照文本不含密钥、票据、完整 URL；进程列表仅名称/PID/内存；bundle 名称白名单（`screen.png`/`report.txt`/`screen.error.txt`）。
- 审计：`debug`（start/stop，端口、结果、耗时）、`snapshot`（文件数、大小、结果）。

## 7. 测试策略

**单元测试（`tests/common_tests.cpp`）**

- `TestR4Bundle`：两文件往返、空文件、非法 magic、截断数据、超长 name、路径分隔符拒绝；
- `TestR4PortValidation`：1023/65535/65536/非数字；
- `TestR4ReportFormat`：摘要格式化（给定假数据 → 固定文本）；
- `TestDebugLocate`：路径拼接顺序（用环境变量注入假路径）。

**宿主端到端**

- 被控 = 宿主：确认本机 VS2022 msvsmon 被找到并启动（`debug_prepare` 回执含版本），`debug_stop` 后进程消失；
- 快照：点击采集 → 下载 → 校验 bundle 解包出 `screen.png`（非空）与 `report.txt`（含计算机名）；对白名单命令执行一次“建议动作”，检查 `actions.txt`；
- 负向：无 msvsmon 环境（改名目录）→ `E_NOTFOUND`；端口 70000 → `E_ARG`；非控制者 → `E_PERM`；快照期间发起传输 → `E_BUSY`。

**Win7 x64**

- 快照采集/回传/SHA；msvsmon 若版本不支持则记录 `E_NOTFOUND`/启动失败并标注（需求 5.1 的“不支持的组合”提示）。

**兼容/回归**

- 125% DPI 与高对比度下新增区域可读；x86 构建/单测；R1–R3 回归脚本抽测；四套单测全绿。

## 8. 风险与对策

| 风险 | 对策 |
| :-- | :-- |
| VS2022 msvsmon 不支持 Win7 目标 | 回执给出组合提示；Win7 以快照为主，调试在 Win11 验收 |
| `/noauth` 暴露调试端口 | 首次风险确认、仅控制者、停止分享即停止、审计记录 |
| 锁屏/安全桌面截屏失败 | `screen.error.txt` + `E_PARTIAL`，其余报告照常 |
| 事件日志读取被拒 | 报告写“事件日志不可用”，不计为整体失败 |
| 快照体积过大 | 单文件 20 MB、总 50 MB；超出返回 `E_TOOBIG` |
| 传输期间快照互斥 | 复用 `command_busy` 闸门，返回 `E_BUSY` |

## 9. 设计偏差（需确认）

1. **需求 1.5**：未提权时不直接返回 `E_ADMIN`，而是启动 msvsmon 并在回执带 `warning`；仅当进程启动失败时返回 `E_EXEC`。理由：首次监听通常由系统防火墙弹窗现场允许，直接拒绝会让常见场景不可用。
2. **需求 4.3**：`actions.txt` 写入**主控本地**快照目录，而非被控端，便于与快照一起交给 AI。
3. **需求 3.2**：被控侧以 `snapshot.rdpkg` 单文件回传（内部含 `screen.png`/`report.txt`），主控解包后落同名文件；避免多文件传输队列。
