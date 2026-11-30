# R3 技术设计（双向文件传输 + 受限远程 shell）

## 1. 目标与现状

在 R2 的 `RDPCTL` 侧信道（`RD2` 分帧 + JSON 指令）上增加两类能力，不修改 Go 中转协议：

| 能力 | 现状 | R3 方案 |
| :-- | :-- | :-- |
| 文件传输 | 仅按 URL 下载到被控 | 主控↔被控分块传输，进度/取消/SHA256/审计 |
| 远程诊断 | 仅 `exec` 执行已下发工具 | 白名单命令 + 输出回传 + 超时/审计 |

约束沿用：仅当前控制者可发指令；UI/COM 固定在 STA 线程；worker 不触碰 COM；文件操作限制在受控目录。

## 2. 总体方案

```
Client（主控，STA）                          Server（被控，STA）
TransferDialog ── TransferClient ──┐        ┌── TransferServer ── worker(磁盘 I/O)
ShellDialog ───── CommandClient ───┤ RDPCTL ├── ShellRunner ────── worker(进程/管道)
                                   └─ 裸帧 RDT1（分块）─┘
```

- 控制消息继续走 `RD2` + JSON；文件数据走新的裸帧 `RDT1`，在同一虚拟通道内按前缀分流。
- 传输状态机、ACK、取消由两端 UI 线程驱动（`PostMessage` 泵），磁盘读写与进程等待在 worker 线程。
- 白名单命令由共享头文件 `common/shell_commands.h` 定义 id/exe/参数，两端编译期一致。

## 3. 传输协议

### 3.1 消息类型

| 消息 | 形态 | 说明 |
| :-- | :-- | :-- |
| `transfer_begin` | JSON 指令 | `args:{dir:"upload"|"download", name/path, size?, sha256?}` |
| `transfer_end` | JSON 指令 | 上传：客户端发；下载：客户端确认收尾 |
| `transfer_cancel` | JSON 指令 | 任一端取消，按 `xfer` 清理 |
| 数据帧 | 裸帧 | `RDT1|<xfer>|<seq>|<total>|<base64>`，单帧一条通道消息 |
| ACK | 裸帧 | `RDT1A|<xfer>|<next_seq>`，每窗口确认一次 |
| 结束帧 | 裸帧 | `RDT1E|<xfer>|<ok>|<code>|<sha256>`（下载方向由服务端发） |

分流规则：通道消息以 `RDT1` 开头 → 传输层；以 `RD2|` 开头 → 现有分帧重组器；其余丢弃并记录。

### 3.2 分块与流控

- `chunk_bytes` 由服务端在 `transfer_begin` 回执中给出：`CHANNEL_FLAGS_LEGACY` 时 **32 KB**，否则 512 B（避免 1 KB 通道上限）。
- 发送窗口 4 块（legacy 下约 128 KB 在途）；收到 `RDT1A` 后继续下一窗口。
- 顺序由通道保证（底层 TCP）；接收端按 `seq` 校验，重复帧丢弃，缺口即中止。
- 单文件 ≤100 MB；单块 10 s、整体 10 min 超时；超时/取消删除 `.part`。
- 上传：服务端写 `%TEMP%\rdp_transfer\<name>.part`，完成校验后重命名。
- 取回：客户端写 `<本地目标>.part`，完成校验后重命名。

### 3.3 状态机

上传：

```
IDLE → BEGIN(校验收据/路径/大小) → E_ACCEPTED{xfer,chunk}
     → 客户端发块/服务端写盘+ACK → END(校验 size/SHA256) → OK / E_HASH
     → 任一端 cancel/超时/断开 → 清理 .part → E_CANCELLED/E_TIMEOUT
```

下载：

```
BEGIN(校验存在/大小/路径) → E_ACCEPTED{xfer,size,sha256,chunk}
→ 服务端读盘发块/客户端写 .part+ACK → RDT1E → 客户端校验并 transfer_end → OK
```

### 3.4 错误码（新增）

| 错误码 | 含义 |
| :-- | :-- |
| `E_NOTFOUND` | 取回文件不存在 |
| `E_TIMEOUT` | 块/整体超时 |
| `E_CANCELLED` | 传输被取消 |
| `E_UNSUPPORTED` | 通道能力不足（非 legacy 且块过大） |
| `E_IO` | 本地读写失败（沿用） |
| `E_TOOBIG` | 超过 100 MB（沿用） |
| `E_PATH` | 路径越界/非法文件名（沿用） |

## 4. 服务端设计

### 4.1 新增组件

- `server/transfer_server.h/.cpp`
  - 处理 `transfer_begin/end/cancel` 与 `RDT1A`；
  - 维护 `xfer_id`、方向、文件句柄、期望 `seq`、窗口计时；
  - 磁盘 I/O 由 worker 队列完成（写块 / 预读块），完成/失败通过 `PostMessage(WM_APP+23)` 回 UI；
  - 与 `CommandServer` 共用“单任务”闸门：传输期间 `download/exec/shell/新传输` 返回 `E_BUSY`。
- `server/shell_runner.h/.cpp`
  - `RunCommand(CommandSpec, timeout, output_cap)`：`CreateProcessW` + 匿名管道 + Job 对象；
  - 输出 16 KB 截断（见 6.3 偏差说明）；超时 `TerminateJobObject`；
  - 输出字节按 `CP_OEMCP` → UTF-16 → UTF-8 转换，JSON 用 base64 承载，避免控制字符。
- `common/shell_commands.h`
  - 6 条白名单：`ipconfig /all`、`tasklist`、`systeminfo`、`whoami /groups`、`netstat -ano`、`ping <host|ip>`；
  - 仅允许命令 id + 受限参数（ping 目标做 IPv4/域名正则校验）。

### 4.2 改动

- `SharingSession`
  - 新增 `SendChannelMessage(raw)`（不套 `RD2` 帧）与 `channel_legacy()`；
  - 回调增加“裸帧”分流：`RDT1` 前缀交给 `TransferServer`，其余走原重组器。
- `CommandServer`
  - 新增指令分发与权限校验；`E_ACCEPTED` 两段回执沿用 R2 模式；
  - 传输 shell 的最终回执统一经 `PostMessage(WM_APP+18)` 回 UI 发送。
- `server_ui`
  - 状态栏显示“传输中 xx%”“执行诊断命令”；
  - 不新增阻塞对话框。

## 5. 主控端设计

### 5.1 新增组件

- `client/transfer_client.h/.cpp`
  - 状态机与窗口泵（`WM_TIMER` 或 `PostMessage` 自驱动），进度/速率/取消回调；
  - 上传：读本地块 → 裸帧发送；下载：收块 → worker 写 `.part`。
- `client/ui_transfer_dialog.*`：上传（`GetOpenFileName`）/取回（远程相对路径 + `GetSaveFileName`）、进度条、状态、取消。
- `client/ui_shell_dialog.*`：命令下拉、ping 目标输入、运行、只读多行输出、退出码/耗时。
- 主控主窗口新增“文件传输”“诊断命令”两个入口（按钮 id 2007/2008），仅在观看且侧信道可用时启用。

### 5.2 交互

- 传输中禁用“下发/运行/诊断/提权”等冲突按钮；取消后恢复。
- 结果区显示“上传完成/取回完成/已取消/E_*”；错误信息中文。
- shell 输出用等宽字体展示，滚动到末尾；超长时显示“输出已截断”。

## 6. 安全、审计与限制

1. 仅当前控制者可发起传输与 shell；非控制者 `E_PERM`。
2. 上传文件名净化（拒绝 `..`、分隔符、盘符、保留名）；取回路径仅允许 `rdp_tools`、`rdp_transfer` 及其子目录，规范化后前缀校验。
3. 不执行任意命令字符串；shell 仅命令 id + 校验参数；不使用 `cmd.exe`/PowerShell；工作目录固定 `%TEMP%`。
4. 审计沿用 `%APPDATA%\RemoteDesktop\audit.log`：记录方向/文件名/大小/结果/耗时；shell 记录命令 id/退出码/耗时；不记录文件内容与完整输出。
5. 传输与命令期间不阻塞看屏/键鼠；所有通道发送在 UI 线程。

### 6.3 设计偏差（需确认）

需求 5 写“输出超过 64 KB 截断”，但 R2 逻辑消息上限为 32 KB（64 帧 × 800 字符）。R3 将 shell 输出上限调整为 **16 KB**（base64 后约 22 KB，含 JSON 字段仍 <32 KB）。如必须 64 KB，需要把逻辑消息上限提升到 64 KB 并同步修改 R2 分帧参数与测试，风险更高。

## 7. 兼容与性能

- 平台：Win7 SP1 x64 / Win11 x64 / x86（WOW64）；UI 仅 Win32。
- 通道：沿用 `CHANNEL_FLAGS_LEGACY`；非 legacy 时自动降为 512 B 块并提示“通道能力受限”。
- 性能目标：局域网 10 MB 上传/取回 ≤60 s；传输期间画面可用。
- 不改变 R1 多人/控制权与 R2 下发/提权行为。

## 8. 测试策略

### 8.1 单元测试

- 传输协议：裸帧编解码、序号/总块数校验、分块计算、窗口与 ACK 状态机（假传输层）。
- 路径：上传文件名净化、取回路径前缀/穿越用例。
- 校验：大小/SHA256 不匹配、取消/超时清理。
- shell：命令 id/参数校验、输出截断、OEM→UTF-8 转换、超时终止（用测试 helper 程序 sleep）。
- 审计：字段存在且不含文件内容。

### 8.2 集成测试

- 宿主 Win11 ↔ 宿主：10 MB 上传/取回、SHA 一致、进度与取消。
- Win7 x64 ↔ 宿主：10 MB 双向、2 条 shell 命令、`E_BUSY`、非控制者 `E_PERM`。
- 负向：101 MB 拒绝、路径穿越拒绝、块超时、断开清理。
- 回归：R1 控制权/容量、R2 下发/提权、四套单测全绿。
- 兼容：Win7 三主题/DPI/高对比度、x86 WOW64。

### 8.3 验收证据

截图（传输进度/结果、shell 输出）、审计日志片段、单测输出、SHA256 对比。

## 9. 风险与备选

| 风险 | 影响 | 备选 |
| :-- | :-- | :-- |
| 虚拟通道吞吐不足 | 10 MB 超 60 s | 提高块到 64 KB/窗口 8；或独立 `RDPXFER` 通道 |
| 大 BSTR 发送失败（非 legacy） | 传输报错 | 服务端下发 `chunk_bytes`，自动降为 512 B |
| UI 线程发送阻塞 | 画面卡顿 | 窗口泵 + 每次 PostMessage 只发一窗 |
| Win7 命令输出编码混乱 | 显示乱码 | OEM→UTF-16→UTF-8 固定转换；必要时回退 ANSI |
| shell 子进程残留 | 资源泄漏 | Job 对象 `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE` |

## 10. 默认决策

1. 上传目录 `%TEMP%\rdp_transfer\`；取回仅 `rdp_tools` / `rdp_transfer`。
2. 单文件 100 MB；单任务；块 32 KB（legacy）/512 B；窗口 4。
3. shell 输出上限 16 KB；命令 6 条；超时 30 s。
4. 取消即清理 `.part`；不做断点续传。
