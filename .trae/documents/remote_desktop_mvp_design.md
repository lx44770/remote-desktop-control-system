# 远程桌面系统 MVP 技术方案

## 1. 总体架构

```mermaid
flowchart LR
  subgraph C["主控端 Client"]
    V["IRDPSRAPIViewer"] --> L1["本地监听 127.0.0.1:A"]
    L1 --> P1["网络线程 / 双向泵"]
  end
  subgraph R["Go 中转"]
    M["密钥配对表"] --> F["TCP 字节转发"]
  end
  subgraph S["被控端 Server"]
    P2["网络线程 / 双向泵"] --> L2["本地连接 127.0.0.1:B"]
    L2 --> SH["IRDPSRAPISharingSession"]
  end
  P1 <-->|"TCP"| M
  P2 <-->|"TCP"| M
```

关键点：中转只搬字节；RDP 连接在两端各自终结为本地回环 TCP；真正的 RDP/TLS 安全层端到端存在于 Viewer 与 SharingSession 之间。

### 1.1 为什么跨网默认不采用 P2P

- **没有公网地址**：家庭宽带、公司网络、4G/5G 普遍位于 NAT 之后，对方的 `192.168.x.x` 无法路由。
- **NAT 拦截入站**：NAT 只放行“由内向外”发起的连接；被控端监听、主控端连入属于入站，默认被丢弃。
- **端口映射不可行**：需要路由器管理员权限；PE、无管理员、安全软件等受限环境拿不到；把 RDP 动态端口暴露到公网也会放大攻击面。
- **打洞成功率不稳定**：依赖 NAT 类型，对称 NAT / CGNAT 下失败率高；TCP 打洞比 UDP 更复杂，而我们的链路是 TCP。
- **打洞仍需要会合服务器**：双方必须先经服务器交换公网地址与端口，P2P 不等于“无服务器”。
- **地址会变化**：公网 IP 与映射端口会过期或变化，重连要重新协商。

商业远控通常采用“先尝试打洞，失败回中继”。本项目第一版直接选中继，换取确定性与工期；P2P 作为后续扩展，不作为验收前提。

## 2. 技术栈与依赖

| 层 | 选型 | 说明 |
| :-- | :-- | :-- |
| 主控/被控 UI | Win32 原生（对话框 + 通用控件 + `.rc`） | 禁 Qt/MFC/DuiLib |
| 网络（C++） | Winsock2 | `ws2_32` |
| 桌面会话 | COM `IRDPSRAPISharingSession` / `IRDPSRAPIViewer` | `ole32` / `oleaut32` |
| Viewer 宿主 | ActiveX 就地激活（系统 `AtlAxWin` 窗口类） | 备选：手写 OLE 站点；失败则提示不支持 |
| 界面绘制 | GDI+（系统 `gdiplus.dll`） | 客户区渐变、圆角、高光、阴影；初始化失败回退纯色 |
| 中转 | Go 标准库 `net` | 单可执行文件 |
| 构建 | VS2022 解决方案（x86/x64）+ `go build` | `_WIN32_WINNT=0x0601` |

## 2.1 界面视觉规范（淡粉蓝 + 轻量镜面）

### 色板

| 名称 | 色值 | 用途 |
| :-- | :-- | :-- |
| 雾蓝 | `#F2F6FF` | 背景渐变起点 |
| 樱粉 | `#FDF3F9` | 背景渐变终点 |
| 主蓝 | `#8CA8FF` | 主按钮渐变起点、连接中状态 |
| 点缀粉 | `#FFA8C9` | 主按钮渐变终点、强调 |
| 主文字 | `#2C3444` | 标题与正文 |
| 次要文字 | `#6D7A93` | 标签、提示 |
| 描边 | `#DCE4F3` | 输入框、分隔线 |
| 成功 | `#7CC79B` | 已连接状态 |
| 错误 | `#E58A8A` | 错误状态 |
| 未连接 | `#A9B4CA` | 空闲状态 |

### 尺寸与圆角

- 输入框圆角 8 px、高 34 px；按钮全圆角、高 32 px；画面区圆角 10 px。
- 间距按 4 的倍数；阴影用 `rgba(92,112,170,0.18)`，以 3 层低透明度圆角描边模拟柔和投影。
- 主按钮顶部 1 px 白色内高光，营造轻镜面感；不使用真实模糊/毛玻璃。

### 绘制方式

- 主对话框在 `WM_ERASEBKGND` 中用 GDI+ `LinearGradientBrush` 绘制背景；`WS_CLIPCHILDREN` + 双缓冲防闪烁。
- 按钮使用 `BS_OWNERDRAW`，覆盖 `ODS_SELECTED` / `ODS_FOCUS` / 禁用三种状态。
- 输入框：父窗口自绘圆角容器，内部放无边框 `EDIT`；获得焦点时描边变为主蓝。
- 状态栏：自绘 7 px 圆点 + 文本，按状态映射颜色。
- 画面区：先用渐变占位，Viewer 宿主创建后覆盖；`WM_SIZE` 同步尺寸。
- 标题栏保留系统原生样式，不做 `WM_NCPAINT` 自绘。
- DPI：用 `GetDeviceCaps(LOGPIXELSX)` 计算缩放（兼容 Win7），尺寸统一 `MulDiv`。
- 回退：`GdiplusStartup` 失败时改用 `FillRect` 纯色 `#F7F9FE`，不阻塞主流程。

### 界面约束

- 不依赖 DWM/Aero，PE 环境同样可显示。
- 不改变控件语义：Tab 顺序、焦点框、键盘操作保持可用。
- 正文文字与背景对比度不低于 4.5:1。

### 多场景适配矩阵

| 场景 | 风险 | 处理 |
| :-- | :-- | :-- |
| Win7 Aero 开/关 | 无影响（不依赖 DWM） | 标题栏随系统，客户区自绘 |
| Win7 Basic / 经典主题 | 标题栏样式变化 | 接受系统样式；自绘区不受影响 |
| 高对比度模式 | 固定配色不可读 | 检测 `SPI_GETHIGHCONTRAST`，改用系统颜色，保留焦点框 |
| 微软雅黑缺失（英文版/PE） | 文字回退异常或截断 | 字体回退：微软雅黑 → 宋体 → `DEFAULT_GUI_FONT`，`DEFAULT_CHARSET` |
| 125% / 150% DPI | 控件错位 | 清单声明 `dpiAware=true`；统一 `MulDiv` 缩放 |
| PE 缺 `gdiplus.dll` / `atl.dll` | 静态导入会导致进程启动失败 | 延迟加载 + 动态解析，失败降级 |
| 在远程会话中运行本程序 | 渐变重绘增加带宽/CPU | 背景缓存为位图，仅在尺寸/状态变化时重绘 |
| Win7 Home / Starter | 远程协助/分享组件能力受限 | 实测确认；不满足时明确提示，不崩溃 |
| x86 / x64 | COM 组件位数不匹配 | 双平台编译，使用同位数系统组件 |

### 模块加载策略

- `gdiplus.dll`：链接器 `/DELAYLOAD:gdiplus.dll`；`GdiplusStartup` 失败则切纯色模式。
- `atl.dll`：运行时 `LoadLibrary` + `GetProcAddress(AtlAxWinInit)`；失败则提示「Viewer 宿主不可用」，连接与分享流程其余部分不受影响。
- `ws2_32`、`ole32`、`oleaut32` 为核心系统组件，正常导入。

### 绘制性能

- 背景渐变与阴影缓存为 32 位 DIB，`WM_SIZE` 时重建，状态变化只重绘局部。
- 不在 Viewer 每帧画面上叠加任何自绘效果，避免额外解码/合成开销。

## 3. 配对协议

### 3.1 约定

- 握手阶段为 UTF-8 文本行，以 `\n` 结束，单行不超过 128 字节。
- 配对完成后中转进入纯字节转发，不再解析任何内容。
- `INVITE` / `ACK` 是两端应用层消息，经中转透明转发；中转不感知。
- 票据原文不落盘、不写入常规日志。

### 3.2 消息

| 方向 | 消息 | 说明 |
| :-- | :-- | :-- |
| 被控 → 中转 | `REGISTER <key>\n` | 登记等待配对 |
| 主控 → 中转 | `CONNECT <key>\n` | 请求配对 |
| 中转 → 双方 | `PAIR\n` | 配对成功 |
| 中转 → 请求方 | `ERR <code> <msg>\n` | 失败响应后关闭 |
| 被控 → 主控 | `INVITE <len>\n<len 字节 XML>` | 下发票据 |
| 主控 → 被控 | `ACK\n` | 确认，随后进入纯字节模式 |

密钥约束：`^[A-Za-z0-9_-]{1,64}$`。

### 3.3 时序

```mermaid
sequenceDiagram
  participant S as 被控端
  participant R as 中转
  participant C as 主控端
  S->>R: REGISTER key
  C->>R: CONNECT key
  R-->>S: PAIR
  R-->>C: PAIR
  S->>C: INVITE（票据 XML，经中转转发）
  C->>C: 解析/改写票据，监听 127.0.0.1:A
  C->>C: Viewer::Connect → accept
  C->>S: ACK
  S->>S: 连接 127.0.0.1:B
  C->>S: RDP 字节流（双向）
```

### 3.4 状态机

- 被控：`IDLE → CONNECTING → WAIT_PAIR → PAIRED → INVITE_SENT → PUMPING → CLOSED`
- 主控：`IDLE → CONNECTING → WAIT_PAIR → PAIRED → WAIT_INVITE → LISTEN/VIEWER → PUMPING → CLOSED`

### 3.5 错误码与超时

| 码 | 含义 | 场景 |
| :-- | :-- | :-- |
| 400 | BAD_FORMAT | 密钥非法、消息格式错误 |
| 404 | NO_PEER | 主控等待 10 s 无同密钥被控 |
| 409 | KEY_BUSY | 同密钥已有等待中的被控 |
| 408 | TIMEOUT | INVITE/ACK 超时 |
| 500 | INTERNAL | 内部错误 |

| 参数 | 默认值 |
| :-- | :-- |
| 被控等待配对上限 | 300 s（超时关闭） |
| 主控等待被控上限 | 10 s |
| 等待 INVITE | 20 s |
| 等待 ACK | 20 s |
| Viewer 本地 accept | 10 s |
| 连接中转超时 | 5 s |

## 4. Go 中转设计

- 配置：`-listen :9000`、`-register-hold 300s`、`-connect-wait 10s`、`-buffer 65536`。
- 结构：`map[key]*waitingConn` + `sync.Mutex`；被控注册后挂起等待，主控到达即配对。
- 配对后每对连接起两个 goroutine：`io.CopyBuffer` 双向拷贝；任一侧出错或 EOF，关闭两端并清理表项。
- 所有 `net.TCPConn` 开启 `SetKeepAlive(true)`、`SetNoDelay(true)`。
- 不解析 RDP、不记录业务数据；仅输出连接事件日志（密钥脱敏）。
- 测试：配对成功、无对端超时、重复注册、断连清理、大小包透传。

### 4.1 部署方式

- **前置条件**：一台两端都能访问的主机（云服务器或有公网 IP 的机器），开放一个 TCP 端口（默认 9000）。
- **为什么能跨网**：两端都主动向中转发起出站连接，NAT 会为其建立映射并放行返回流量；中转只接受连接，不要求两端有公网地址或端口映射。
- **步骤**：编译 Go 二进制 → 上传到主机 → `./relay -listen :9000` → 安全组/防火墙放行端口 → 两端填写 `公网IP:9000`。
- **常驻**：Linux 用 systemd，Windows 用 NSSM 或任务计划；配置崩溃重启与日志轮转。
- **端口**：默认 9000；受限网络可改 443/8443，但需避免与现有 Web 服务冲突。
- **带宽**：画面流双向经过中转，带宽是主要瓶颈，建议 ≥ 5 Mbps。参考配置：

| 场景 | CPU / 内存 | 带宽 | 磁盘 |
| :-- | :-- | :-- | :-- |
| 一对一轻量演示 | 1 核 / 1 GB | 5 Mbps | 20 GB |
| 一对一 1080p 稳定 | 2 核 / 2 GB | 5–10 Mbps | 40 GB |
| 多人同连 / 高动态画面 | 2 核 / 4 GB | 10 Mbps+ | 40 GB |

中转只做字节转发，CPU 几乎空闲；内存主要用于连接缓冲。演示并发低，1 核 1 GB 足够。
- **安全**：只开放中转端口，不暴露 3389；RDP TLS 端到端，中转只见密文；握手/票据明文经过中转属于 MVP 已知限制。
- **无公网服务器时**：优先租云主机；家用宽带端口映射需管理员权限、不推荐；frp/ngrok 仅用于临时演示。

## 5. 被控端（Server）设计

1. UI：对话框含「中转地址」「密钥」「开始/停止」「允许键鼠控制」与状态栏。
2. COM 在 UI 线程以 STA 初始化；`CoCreateInstance(CLSID_RDPSession)` 获取 `IRDPSRAPISharingSession`。
3. 网络线程：连接中转 → `REGISTER` → 等 `PAIR` → 等 `ACK`；通过 `PostMessage` 通知 UI。
4. 收到 `PAIR` 后（UI 线程）：`Open()` → `Invitations->CreateInvitation` → 取 `ConnectionString` → 解析自身票据的 `L@P` 作为本地 RDP 端口 B。
5. 发送 `INVITE`；收到 `ACK` 后，网络线程 `connect 127.0.0.1:B`，启动双向泵。
6. 事件：实现 `_IRDPSessionEvents`，处理出席者加入/断开；按「允许键鼠控制」设置 `put_ControlLevel`。
7. 停止：停泵 → 关闭 socket → 撤销邀请 → `Close()` 分享会话 → 反初始化 COM。
8. 失败路径：COM 创建失败、`Open` 失败、端口被占用均提示中文原因与错误码。

> 为什么必须自连本机端口：`IRDPSRAPISharingSession` 只以 TCP 监听方式工作，没有「接管已有 socket」或「直接喂字节」的接口。自连 `127.0.0.1:B` 相当于给它造一个本地 RDP 客户端，再把这条连接与中转连接对接。否则只能把 RDP 监听口暴露给中转或公网，需要端口映射，且放大攻击面。

## 6. 主控端（Client）设计

### 6.1 票据解析与改写

1. 收 `INVITE`，按长度读取完整 XML。
2. 扫描首个 `<L ...>`，提取 `P`、`N` 属性；失败则保留原文并报错。
3. 删除其余 `<L ...>` 节点，移除 `U` 属性（强制 TCP）。
4. 创建 `127.0.0.1:0` 监听，`getsockname` 得到端口 A。
5. 将 `N` 改为 `127.0.0.1`、`P` 改为 A；`A@KH`、`A@KH2`、`A@ID`、`T@SID` 原样保留。
6. 先监听、后 `Viewer::Connect(改写票据, 主控名, 空密码)`，顺序不可反。

### 6.2 Viewer 宿主

- `IRDPSRAPIViewer` 是 ActiveX 控件，必须在窗口内就地激活。
- 首选系统 `atl.dll` 的 `AtlAxWin` 窗口类创建子窗口并 `QueryControl` 获取接口；失败时回退手写 OLE 站点或提示「当前系统不支持 Viewer 宿主」。
- `WM_SIZE` 时同步子窗口尺寸；`put_SmartSizing` 适配缩放。

### 6.3 连接与泵

- `Viewer::Connect` 返回后，网络线程在端口 A 上 `accept`（10 s 超时）。
- 成功则发送 `ACK`，启动两个泵线程：本地 Viewer socket ↔ 中转 socket。
- 断开：先停泵，再 `Viewer::Disconnect`，最后关 socket。

## 7. 线程模型

| 线程 | 职责 |
| :-- | :-- |
| UI 主线程（STA） | 对话框消息循环、COM 对象创建/调用、事件接收 |
| 网络线程（每端 1 个） | 连接中转、握手、等待 INVITE/ACK、accept 本地连接 |
| 泵线程（每端 2 个） | 两个方向各一线程，阻塞 `recv`/`send` |
| 中转 goroutine | 每对连接 2 个，`io.CopyBuffer` |

UI 与网络线程只通过 `PostMessage` 与共享状态（加锁）交互，禁止跨线程直接调用 COM。

## 8. 模块划分（最小框架）

```
common/    protocol.h/.cpp   net_util.h/.cpp   invitation.h/.cpp   log.h/.cpp   ui_theme.h/.cpp
client/    client_main.cpp   client_ui.cpp     viewer_host.cpp     loopback.cpp
server/    server_main.cpp   server_ui.cpp     sharing.cpp         loopback.cpp
relay/     main.go           session.go
tests/     protocol_tests.cpp  invitation_tests.cpp（断言，不引第三方框架）
docs/      弱网测试记录、差环境记录
```

## 9. 配置项

| 配置 | 位置 | 默认 |
| :-- | :-- | :-- |
| 中转监听地址 | 启动参数 `-listen` | `:9000` |
| 缓冲大小 | 参数/常量 | 65536 |
| `TCP_NODELAY` | 代码固定开启 | 开 |
| 连接/握手/邀请超时 | `common/config.h` | 见 3.5 |
| 中转地址、密钥 | UI 输入，不落盘 | 空 |

MVP 不引入配置文件；后续常驻需求再补。

## 10. 错误处理与日志

- 日志分级：INFO / WARN / ERROR；默认输出到 `OutputDebugString`，可选文件。
- 票据内容默认不记录；仅调试开关打开时输出到调试器，且截断。
- 常见错误与提示：

| 场景 | 提示 |
| :-- | :-- |
| 票据解析失败 | 票据解析失败，请确认被控端系统版本 |
| COM 创建失败 | 系统组件不可用（RdpEncom 缺失或 RDP 服务异常） |
| 本地 listen 失败 | 端口占用或权限不足 |
| 连接中转失败 | 无法连接中转，请检查地址与网络 |
| 握手超时 | 等待对端超时，请确认密钥一致 |

## 11. 安全与信任模型

- 密钥仅用于中转配对，不持久化；票据仅保存在内存。
- **MVP 信任中转**：票据明文经过中转；RDP 媒体层 TLS 端到端，但中转仍可凭票据加入会话。此项作为已知限制写入交付说明。
- 分享会话的 RDP 监听口可能绑定全部网卡；生产环境建议用防火墙限制，仅允许本机回环使用。
- 后续增强：握手层加 TLS、票据密码带外分发、密钥轮换。

## 12. 弱网策略与测试方案

1. 优先做低成本优化：`TCP_NODELAY`、可调缓冲区、keepalive、断线重连、状态与降级提示。
2. 测试工具：Windows 用 `clumsy` 注入丢包/延迟/限速；虚拟机场景可用路由端 `tc`。
3. 矩阵与阈值见需求 R6；每轮记录建连率、首帧、输入回显、帧率、卡顿次数/时长。
4. 结论判定：
   - 达标 → 维持 TCP-only，不引入 UDP。
   - 不达标且验收要求 UDP → 进入第 15 节 Backlog。

## 13. 构建与兼容

- VS2022 解决方案含 `common`、`server`、`client`、`tests` 四个工程，配置 x86 与 x64。
- 链接系统库：`ws2_32`、`ole32`、`oleaut32`、`gdiplus`。
- 预处理器：`_WIN32_WINNT=0x0601`、`WINVER=0x0601`；建议 `/MT` 静态运行库，减少 Win7 部署依赖。
- Go：`go build -o relay.exe .`，仅标准库。
- Win7 兼容验证：编译产物在 Win7 SP1 x86/x64 各跑一次最小链路。

## 14. 风险与备选

| 风险 | 影响 | 应对 |
| :-- | :-- | :-- |
| ActiveX 宿主在 Win7 上失败 | 主控无法显示 | 回退手写 OLE 站点；仍失败则明确提示并记录 |
| invitation XML 版本差异 | 解析失败 | 打印原文对照；按元素名宽松解析 |
| 分享会话需要管理员/服务可用 | 被控无法 Open | 提示提权；差环境记录限制 |
| 防火墙拦截 RDP 监听口 | 握手失败 | 回环仅本机；提示检查防火墙 |
| TCP 弱网卡顿 | 体验差 | 降质提示；按 R6 门槛评估 UDP |
| 中转可凭票据加入会话 | 安全限制 | 写入已知限制；后续 TLS/密码带外 |
| GDI+ 初始化失败 | 视觉回退纯色 | 启动时检测，失败即降级，不阻塞主流程 |
| 高 DPI 下控件错位 | 布局混乱 | 统一 `MulDiv` 缩放，96/120/144 DPI 各验证一次 |
| Win7 字体/高对比度缺失 | 界面不可读 | 系统字体回退 + 高对比度系统配色 |
| PE 缺 `gdiplus` / `atl` | 进程无法启动 | 延迟/动态加载，失败降级 |

## 15. UDP 扩展预留（Backlog）

- 不进入 MVP 主链路，不提前抽象传输层接口（避免过度设计）。
- 启动条件：R6 指标不达标，且验收明确要求 UDP 能力。
- 形态：独立模块（建议 Go 侧 `relay/udp` 或独立 `udp_lab/`），实现客户端/服务端、解析转发、超时/重试/缓冲区配置、统一接口、单测与弱网对比数据。
- 明确不做：RDP 媒体 UDP 旁路（票据无 UDP 端点，回环后不可达）。
