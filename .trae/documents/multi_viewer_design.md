# 多人同连（R1）技术设计

## 1. 目标与现状

目标：在 1 被控 : 1 主控的既有 MVP 上，支持同一密钥下 N 位主控同时观看（默认 4），并保证同一时刻只有 1 位主控可键鼠操作。

现状与差距：

| 环节 | 现状 | 差距 |
| :-- | :-- | :-- |
| 中转配对 | `waiting map[key]*peer`，一对一；配对后整条连接变成字节管道 | 服务端连接在配对后即被占用，无法再接纳新主控；无主控编号概念 |
| 服务端注册 | `REGISTER` 后等待 `PAIR`（30 s 超时）才有反馈 | 需改为“注册成功即应答”，并长期保持控制连接 |
| 被控端网络 | 单个 worker：注册 → 邀请 → ACK → 自连 RDP → 单泵 | 需改为“1 条控制连接 + 每主控 1 条数据连接” |
| 被控端 RDP | `CreateInvitation(..., MaxViewerCount=1, ...)`；`SetAllowControl` 对全部出席者授权 | 需把邀请上限改为 N；控制权只授予最早在线者 |
| 主控端 | 握手 `CONNECT` 后等待 `PAIR` → 收 `INVITE` → ACK → 单泵 | 基本不变，仅增加容量/超时的错误文案 |
| UI | 状态栏“主控已加入：xxx”/“等待主控连接…” | 需显示在线主控数量与控制权归属 |

## 2. 总体方案

采用“**控制连接 + 每主控一条数据连接（ATTACH）**”模型，不改动 RDP 字节流的透传方式：

```
                ┌────────── 控制连接（REGISTER/READY/VIEWER id）─────────┐
Server ─────────┤                                                        ├──────── Relay
                └─ 数据连接1（ATTACH id1 → 自连本机 RDP 端口）─ 主控A ────┘
                  数据连接2（ATTACH id2 → 自连本机 RDP 端口）─ 主控B
```

- 服务端只注册一次，控制连接常驻，只承载文本行 `VIEWER <id>`。
- 中转为每个新主控分配自增编号，并通知服务端；服务端主动向中转发起 `ATTACH key id` 建立该主控的数据连接。
- 配对成功后，`ATTACH` 连接与主控连接进入纯字节转发，协议与现有 `PAIR`→`INVITE`→`ACK`→泵完全一致，**每位主控各走一遍**。
- 被控端 RDP 侧：同一分享会话的邀请 `MaxViewerCount` 提升为 N；服务端为每位主控各建立一条到本机 RDP 监听端口的自连接。

### 2.1 时序（两位主控）

```mermaid
sequenceDiagram
    participant S as Server
    participant R as Relay
    participant A as Client A
    participant B as Client B
    S->>R: REGISTER key
    R-->>S: READY
    A->>R: CONNECT key
    R-->>S: VIEWER 1
    S->>R: ATTACH key 1
    R-->>S: PAIR
    R-->>A: PAIR
    S->>A: INVITE <xml>（经数据连接）
    A->>S: ACK
    Note over S,A: 建立 RDP 字节泵（主控 A）
    B->>R: CONNECT key
    R-->>S: VIEWER 2
    S->>R: ATTACH key 2
    R-->>S: PAIR
    R-->>B: PAIR
    S->>B: INVITE <xml>
    B->>S: ACK
    Note over S,B: 建立 RDP 字节泵（主控 B）
```

## 3. 协议扩展

握手仍为单行文本（≤128 字节）+ 后续原始字节。新增/变更如下：

| 方向 | 消息 | 说明 |
| :-- | :-- | :-- |
| C→R | `REGISTER <key>` | 不变；行为变更：注册成功后保持连接常驻 |
| R→S | `READY` | **新增**：注册成功应答（替代原先等待 `PAIR` 的隐式成功） |
| C→R | `CONNECT <key>` | 不变；同一 key 允许多个连接 |
| R→S | `VIEWER <id>` | **新增**：通知有新主控等待接入，id 从 1 自增 |
| S→R | `ATTACH <key> <id>` | **新增**：服务端为该主控建立数据连接 |
| R→C/S | `PAIR` | 不变：数据连接与主控连接配对成功 |
| S→C | `INVITE <len>\n<xml>` / C→S `ACK` | 不变：每条数据连接独立走一次 |
| R→C | `ERR 503 SERVER_FULL` | **新增**：容量已满 |
| R→C | `ERR 408 ATTACH_TIMEOUT` | **新增**：服务端未在等待窗口内 `ATTACH` |
| R→C | `ERR 404 NO_VIEWER / NO_SERVER` | 新增细分错误；主控端统一提示“未找到被控端”或“接入超时” |

错误码保持“数字 + 文本”，主控端按错误码映射中文提示。

## 4. 中转（Go）设计

### 4.1 数据结构

```go
type Relay struct {
    cfg     Config
    mu      sync.Mutex
    servers map[string]*serverHub   // key -> 控制连接
    pending map[string][]*peer      // key -> 先到、服务端未注册的主控
}

type serverHub struct {
    key      string
    conn     net.Conn
    reader   *bufio.Reader
    writeMu  sync.Mutex
    assigned map[uint32]*peer       // 已分配、等待 ATTACH 的主控
    active   int                    // 已配对在线的数据管道数
    nextID   uint32
    maxView  int
}
```

### 4.2 处理流程

1. **REGISTER**：加锁检查 key 是否已存在（存在 → `409 KEY_BUSY`）；创建 `serverHub`，回 `READY`；把该 key 下 `pending` 的主控逐个分配编号并发送 `VIEWER id`；启动控制连接读循环。
2. **CONNECT**：
   - 无 server：进入 `pending[key]`，最多等待 `-connect-wait`（默认 10 s），期间服务端注册即被分配编号；超时 → `ERR 404 NO_PEER`。
   - 有 server 且 `len(assigned)+active >= maxView`：`ERR 503 SERVER_FULL`。
   - 有 server 且有余量：分配编号、发送 `VIEWER id`、加入 `assigned`，等待 `PAIR` 最多 `-connect-wait`；超时 → 移除并回 `ERR 408 ATTACH_TIMEOUT`。
3. **ATTACH key id**：校验 key 对应 hub 存在、`assigned[id]` 存在且未被取走；取出后与 `ATTACH` 连接配对（双方 `PAIR`），`active++`，进入双向拷贝；管道结束 `active--`。
4. **控制连接读循环**：只读不解析业务数据；连接关闭/出错时，关闭该 hub 下所有 `assigned` 与在线管道，清理 `servers[key]`。
5. **容量计算**：`assigned + active`；同一编号只允许一次 `ATTACH`。

并发要点：hub 内状态用 `Relay.mu` 或 hub 自带锁保护；发送 `VIEWER` 使用 `writeMu` + 5 s 写超时，失败则视为该主控被拒并清理。

### 4.3 参数

| 参数 | 默认 | 说明 |
| :-- | :-- | :-- |
| `-listen` | `:9000` | 不变 |
| `-connect-wait` | 10 s | 主控等待分配/接入的窗口 |
| `-buffer` | 64 KB | 不变 |
| `-max-viewers` | 4 | 新增，范围 1..16；超出按 4 或 16 截断 |
| `-register-hold` | 0（不限制） | 语义调整：服务端控制连接常驻；仅调试时可设非 0 |

## 5. 被控端（C++）设计

### 5.1 线程模型

- **控制 worker**：`Connect` → `RegisterServer`（等 `READY`）→ 通知 UI“已注册/等待主控” → 循环 `ReadLineIfAny(1000ms)` 读取 `VIEWER id`；每收到一个 id，`std::thread(RunViewerSession, shared, id).detach()`。
- **主控会话 worker（每个主控一个）**：
  1. 新建 `RelaySession`，`Attach(key, id)` 等待 `PAIR`；
  2. 等待 UI 提供的邀请（`Shared::invitation_ready`，条件变量，20 s）；
  3. 发送 `INVITE`，等待 `ACK`；
  4. 自连本机 RDP 监听端点（`local_address:local_port`）；
  5. 创建 `Pump` 并登记到 `Shared::pumps[id]`，通知 UI 在线数变化；
  6. 泵结束或停止时移除登记。
- **Stop()**：置 `stopping`、`shutdown` 控制 socket、停止并回收所有 `pumps`；worker 线程通过 `stopping` 与句柄比对退出。

`Shared` 新增字段：

```cpp
std::map<uint32_t, std::shared_ptr<rdp::net::Pump>> pumps;  // 受 mutex 保护
std::wstring invitation;  // 已存在，所有主控共用
```

### 5.2 邀请与 RDP 多观看者

- `SharingSession::Open` 中 `CreateInvitation(..., kMaxViewers, ...)`，`kMaxViewers` 定义于 `common/config.h`（默认 4）。邀请上限需 ≥ 中转 `-max-viewers`，否则超出部分会在 RDP 连接阶段失败且提示不明确。
- 所有主控复用同一邀请票据；服务端为每条数据连接单独自连本机 RDP 监听端口，由 RDPSession 生成独立出席者。

### 5.3 控制权仲裁

在 `SharingSession` 内实现，不依赖中转编号：

- 维护 `attendees_`（按加入顺序）。
- 新增 `UpdateControlLevels()`：
  - `allow_control_ == false`：全部 `CTRL_LEVEL_VIEW`；
  - `allow_control_ == true`：`attendees_[0]` 为 `CTRL_LEVEL_INTERACTIVE`，其余 `VIEW`。
- 触发点：出席者加入、出席者断开、`SetAllowControl`、控制权变更请求（`ON_CTRLLEVEL_CHANGE_REQUEST` 只允许最早出席者获批，其余强制回 `VIEW`）。
- 新增只读接口：`int attendee_count()`、`bool has_controller()`；事件回调沿用 `kAttendeeConnected / kAttendeeDisconnected / kControlLevelChanged`。

### 5.4 UI 状态

- 空闲/等待：`等待主控连接…`
- 有主控：`已连接 N 位主控`；若授权开启则追加 `，控制权：第 1 位主控`，否则 `，仅观看`。
- 事件来源：SharingSession 回调 + `attendee_count()`；不新增 UI 线程以外的 COM 调用。
- 说明面板新增一行：`· 支持多位主控同时观看，同一时刻仅一位可控`。

## 6. 主控端（C++）设计

- 握手与看屏流程不变；每位主控独立进程实例即可。
- 错误提示映射（`client_controller.cpp`）：
  - `503 SERVER_FULL` → “被控端观看人数已满”
  - `408 ATTACH_TIMEOUT` → “被控端未完成接入，请重试”
  - `404 NO_PEER/NO_SERVER` → 维持“未找到被控端”
- `RelaySession` 增加 `int last_error_code() const`，避免解析错误文本字符串。
- 控制权归属不在主控端显示（范围外）；输入是否生效由被控端 RDP 权限决定。

## 7. 公共层改动

| 文件 | 改动 |
| :-- | :-- |
| `common/protocol.h/.cpp` | 新增 `MessageType::kReady`、`MakeAttach(key,id)`；`Message` 增加 `viewer_id`；`ParseLine` 支持 `READY` 与 `ATTACH` |
| `common/relay_session.h/.cpp` | 新增 `RegisterServer`（等 `READY`）、`Attach`（等 `PAIR`）、`ReadLineIfAny`（带超时标志）、`last_error_code` |
| `common/config.h` | 新增 `kMaxViewers = 4`、`kControlPollMs = 1000` |

## 8. 安全与限制

- `ATTACH` 必须携带与 `REGISTER` 相同密钥；编号由中转分配且一次性使用，防重复占用。
- 容量上限由中转强制执行，防止连接洪泛；服务端邀请上限与中转一致。
- 沿用明文密钥与邀请票据的信任模型（与 MVP 相同）；日志不记录密钥与票据。
- 已知限制：`RemoteName` 在自连模式下对所有主控相同，UI 用“第 N 位主控”标识；主控端不显示自己是否持有控制权。

## 9. 兼容性

- Win7 SP1 x64/x86（WOW64）、Win10/11 与 MVP 基线一致；Go 中转单文件部署不变。
- 协议变更仅涉及服务端与中转（`READY`/`VIEWER`/`ATTACH`），主控端握手不变；三端需同版本发布（新旧中转不互通）。
- 主题、DPI、高对比度、远程会话、PE 行为不受影响（回归项见测试计划 CP-R1）。

## 10. 风险与待验证项

| 风险 | 影响 | 应对 |
| :-- | :-- | :-- |
| RDPSession 同一邀请是否支持多观看者（`MaxViewerCount>1`） | 功能不可用 | 实施第一步做 POC：本机 2 主控接入验证；失败则改为“每主控单独 `CreateInvitation`”的备选方案 |
| 控制权与出席者顺序不一致 | 控制权给错人 | 以 `attendees_` 加入顺序为准；不依赖 viewer id；集成测试覆盖转移 |
| 服务端多线程与 STA COM 混用 | 崩溃/卡死 | COM 仅在 UI 线程操作；worker 只做 socket 与 Pump |
| 控制连接写阻塞 | 新主控加入卡住 | 5 s 写超时 + 失败清理；控制连接断开时回收全部会话 |
| 中转容量与半开连接 | 名额泄漏 | 等待与在线都计入配额；超时/断开统一清理 |

## 11. 测试策略映射

- 单元：Go 中转多主控状态机（UT-R1-001..013）、C++ 协议与 RelaySession（UT-R1-020..024）。
- 集成：本机双主控（IT-R1-001..012）、跨机与兼容（IT-R1-020..021、CP-R1-001..003）、稳定性（ST-R1-001..003）、负向（SEC-R1-001..005）。
- 详细步骤见 [多人同连验收测试用例](multi_viewer_test_plan.md)。

## 12. 实施顺序（供任务拆分）

1. 协议与公共层（`READY`/`ATTACH`/`ReadLineIfAny` + 单测）。
2. 中转 1:N 状态机 + Go 单测。
3. 服务端控制 worker 与主控会话 worker + 邀请上限。
4. 控制权仲裁与 UI 状态。
5. 主控端错误文案。
6. 本机集成 → 跨机 Win7 → 稳定性 → 文档与验收记录。
