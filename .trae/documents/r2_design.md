# R2（可运维版）技术设计

## 1. 目标与现状

目标：在 MVP + R1 基础上补齐 A4 侧信道、A5 工具下发、常驻配置、低权先连再提权重连，且不改变现有看屏/键鼠与中转协议。

| 环节         | 现状                            | R2 差距                              |
| :--------- | :---------------------------- | :--------------------------------- |
| 被控端分享      | `SharingSession` 仅处理出席者与控制权事件 | 需创建 `RDPCTL` 虚拟通道、接收指令、回执          |
| 主控端 Viewer | `ViewerHost` 只负责嵌入控件与连接       | 需创建同名通道、事件 sink、发送指令与展示结果          |
| 文件下发       | 无                             | WinHTTP 下载 + SHA256 校验 + 受控执行      |
| 配置         | 每次手工填写                        | INI + DPAPI + 登录自启 + `--autostart` |
| 提权         | 无                             | 本地按钮 + 远程 `elevate` + `runas` 重启接管 |
| 中转         | R1 协议                         | **不变**，R2 全部流量走 RDP 虚拟通道           |

## 2. 总体方案

```
┌──────────── Client（主控，STA）────────────┐        ┌──────────── Server（被控，STA）────────────┐
│ 工具面板 → CommandClient（分帧/JSON）      │        │ CommandServer（分帧/JSON、权限、审计）      │
│        │ IRDPSRAPIViewer 虚拟通道 RDPCTL   │        │ IRDPSRAPISharingSession 虚拟通道 RDPCTL    │
└────────┼───────────────────────────────────┘        └───────────────┼────────────────────────────┘
         └──────────── RDP 数据流（经 Go 中转，不变） ────────────────┘
```

四项能力共用一个侧信道：

* 侧信道只承载白名单 JSON 指令，不传文件本体（文件由被控端按 URL 拉取）。
* 下载/执行在服务端工作线程完成；通道收发与 COM 调用固定在 UI（STA）线程。
* 配置、自启、提权均为进程生命周期能力，不经过中转。

## 3. 侧信道协议

### 3.1 通道建立

| 项       | 取值/做法                                                                                                                    |
| :------ | :----------------------------------------------------------------------------------------------------------------------- |
| 通道名     | `RDPCTL`（6 字符，满足 `CONST_MAX_CHANNEL_NAME_LEN=8`）                                                                         |
| 优先级/标志  | `CHANNEL_PRIORITY_MED`、`CHANNEL_FLAGS_LEGACY`（实测 Win7 x64 与 Win11 必须用 legacy；`0`/`UNCOMPRESSED` 返回 `E_UNEXPECTED`） |
| 服务端创建时机 | `IRDPSRAPISharingSession::Open()` 之后、`CreateInvitation` 之前                                                               |
| 主控端创建时机 | Viewer 控件创建后、`IRDPSRAPIViewer::Connect()` 之前                                                                             |
| 访问授权    | 服务端在 `ON_ATTENDEE_CONNECTED` 中对每位出席者调用 `IRDPSRAPIVirtualChannel::SetAccess(id, CHANNEL_ACCESS_ENUM_SENDRECEIVE)`         |
| 事件      | `_IRDPSessionEvents`，`DISPID_RDPSRAPI_EVENT_ON_VIRTUAL_CHANNEL_DATARECEIVED=314`，参数为 `(pChannel, lAttendeeId, bstrData)` |
| 创建失败    | 服务端记录日志并继续分享；主控端提示“侧信道不可用，仅可看屏”，看屏/键鼠不受影响                                                                                |

### 3.2 分帧（关键约束）

非 legacy 虚拟通道单条消息上限 `CONST_MAX_CHANNEL_MESSAGE_SIZE=1024` 字节；实测两端必须以 `CHANNEL_FLAGS_LEGACY` 创建（legacy 上限 409600 字节）。为兼容两种通道并统一重组逻辑，仍采用 ASCII 文本帧 + base64 载荷，避免 UTF-16/BSTR 转换破坏多字节字符：

```
RD2|<msg_id>|<seq>|<total>|<base64_payload>
```

* `msg_id`：uint32 十进制，一条逻辑消息内不变；回执沿用请求的 `msg_id`。
* `seq`：0 起始；`total`：1..64。
* `base64_payload`：标准 base64（含 `=` 填充），单帧整行 ≤ 800 字符（ASCII），一条通道消息发一帧。
* 逻辑载荷：UTF-8 JSON，≤ 32 KB（`kMaxCommandBytes`）；base64 后约 43.7 KB，55 帧以内，留有 64 帧余量。
* 重组：按 `msg_id` 缓存分片；`total` 不一致则丢弃重建；重复 `seq` 忽略；10 s 未集齐丢弃；超 32 KB 或帧数超限拒绝。
* 两个方向各维护独立重组器（客户端→服务端、服务端→客户端互不干扰）。

### 3.3 JSON 结构与指令

请求：

```json
{"v":1,"id":123,"cmd":"download","args":{"url":"https://host/tool.exe","sha256":"<64位hex>","dest":"tool.exe"}}
```

回执：

```json
{"v":1,"id":123,"ok":true,"code":"OK","message":"下载完成","data":{"path":"C:\\Users\\x\\AppData\\Local\\Temp\\rdp_tools\\tool.exe","size":1024,"sha256":"..."}}
```

约束：`v=1`；`id` 为 1..2^32-1；`cmd` 为枚举；`args` 为对象（`ping/status/elevate` 可省略）；未知字段忽略；不支持的数组结构直接返回 `E_JSON`。

| cmd        | args                                                          | data（成功）                                                                  | 说明                         |
| :--------- | :------------------------------------------------------------ | :------------------------------------------------------------------------ | :------------------------- |
| `status`   | 无                                                             | `app/version/pid/admin/viewers/allow_control/controller/sharing/uptime_s` | UI 线程即时回答                  |
| `ping`     | 可选 `pad`（≤16000 字符，仅诊断分帧）                                     | `pong/server_ms/pad_len`                                                  | 不回显 `pad` 内容               |
| `download` | `url`（http/https，≤2048）、`sha256`（64 hex）、可选 `dest`（工具目录内相对路径） | `path/size/sha256/elapsed_ms`                                             | 工作线程；完成后不自动执行              |
| `exec`     | `path`（工具目录内，≤260）                                            | `pid/path`                                                                | 工作线程；执行前复核 SHA256          |
| `elevate`  | 无                                                             | 无                                                                         | 立即回 `E_ELEVATING`，随后触发提权流程 |

长耗时指令的两段回执：收到 `download/exec` 后先回 `{"ok":true,"code":"E_ACCEPTED","message":"已受理"}`（满足 2 s 内响应），完成后用同一 `id` 发最终结果。`elevate` 同理先回 `E_ELEVATING`；UAC 被拒绝时补发 `E_CANCELLED`。

### 3.4 错误码

| 错误码             | 含义                     |
| :-------------- | :--------------------- |
| `E_JSON`        | JSON 非法/结构不符/含数组       |
| `E_VERSION`     | `v` 不支持                |
| `E_ID`          | `id` 缺失或非法             |
| `E_CMD`         | 未知指令                   |
| `E_ARG`         | 参数缺失/非法                |
| `E_SIZE`        | 载荷超 32 KB 或分帧非法        |
| `E_PERM`        | 非当前控制者或未授权控制           |
| `E_BUSY`        | 已有下载/执行为队列上限           |
| `E_URL`         | URL 非 http/https 或格式错误 |
| `E_NET`         | 网络错误/超时                |
| `E_HTTP`        | HTTP 状态非 200           |
| `E_TOOBIG`      | 文件超过 100 MB            |
| `E_HASH`        | SHA256 不匹配（文件已删除）      |
| `E_IO`          | 本地文件读写失败               |
| `E_PATH`        | 执行路径越出工具目录             |
| `E_NOTVERIFIED` | 文件无校验记录或复核失败           |
| `E_EXEC`        | 进程创建失败                 |
| `E_ELEVATE`     | 提权启动失败                 |
| `E_CANCELLED`   | UAC 被拒绝                |
| `E_ADMIN`       | 已是管理员，无需提权             |
| `E_INTERNAL`    | 其他内部错误                 |

### 3.5 权限模型

* 仅“当前控制者”可发指令：`SharingSession::controller_attendee_id()` 返回 `allow_control_ && !attendees_.empty()` 时最早出席者的 `get_Id()`，否则 -1。
* 事件到达时用 `lAttendeeId` 与上述 id 比较；不等返回 `E_PERM`，且不执行任何动作。
* `E_PERM` 回执仍发给发送者（服务端已对每位出席者 `SetAccess`），便于主控端看到明确提示。
* 指令解析/校验在 UI 线程完成；`download/exec` 投递工作线程；`elevate` 投递提权线程。

## 4. 服务端设计

### 4.1 SharingSession 扩展

新增：

```cpp
using ChannelDataCallback = std::function<void(long attendee_id, const std::string& frame)>;
void SetChannelDataCallback(ChannelDataCallback callback);
bool SendChannelData(long attendee_id, const std::string& payload, std::wstring* error);
long controller_attendee_id() const;  // 无控制者返回 -1
bool has_side_channel() const;
```

* `Open()`：`session_->Open()` 后取 `get_VirtualChannelManager()`，`CreateVirtualChannel(L"RDPCTL", CHANNEL_PRIORITY_MED, 0, &channel_)`；失败仅记录，不阻断分享。
* `HandleEvent` 的 `ON_ATTENDEE_CONNECTED` 分支追加 `channel_->SetAccess(id, SENDRECEIVE)`（忽略失败并记录）。
* 事件 sink 的 `Invoke`：`disp_id==314` 时提取 `lAttendeeId` 与 `bstrData`（UTF-8/ASCII），单独回调，不进入 `HandleEvent`（通道事件没有 `IRDPSRAPIAttendee` 对象）。
* `SendChannelData`：按 3.2 分帧，逐帧 `SysAllocString` + `SendData(bstr, attendee_id, 0)`，任一步失败返回错误。
* `Close()`：释放 `channel_`，清空回调。

### 4.2 CommandServer（新增 `server/command_server.*`）

职责：在 UI 线程完成通道协议、权限与轻量指令；把重活交给一个工作线程。

```
通道事件(UI) → 分帧重组 → JSON 解析/校验 → 控制者校验
   ├─ status/ping → 立即 SendChannelData 回执
   ├─ download/exec → 回 E_ACCEPTED → 入队 → worker 执行 → PostMessage(WM_APP+18) → UI SendChannelData
   └─ elevate → 回 E_ELEVATING → PostMessage(WM_APP+19)（UI 启动提权线程）
```

* 消息号：`kServerCommandReplyMessage=WM_APP+18`（`lparam` 为堆上 `Reply*`：`msg_id/attendee_id/json`，UI 发送后 delete）；`kServerCommandReplyMessage` 同样承载 `E_CANCELLED` 补发。
* 队列：容量 4，串行执行；已有任务时新任务入队，队满返回 `E_BUSY`。
* 工作线程只做 WinHTTP/BCrypt/CreateProcess/文件操作与审计，不触碰任何 COM 接口。
* 停止分享时置停止标志、关闭队列并 join；未完成任务回 `E_INTERNAL` 或直接丢弃（连接已断）。

### 4.3 服务端 UI

* 新增控件：`kAutostartId=1502`（“登录时自动启动”自绘复选框）、`kElevateButtonId=2003`（“以管理员身份重启”）。
* 窗口默认 640×620（原 580），16 px 行距；按钮行三枚：开始 / 停止 / 以管理员身份重启。
* 状态栏追加权限标识：`· 管理员` / `· 标准用户`；已提权时提权按钮禁用并显示“当前已是管理员”。
* 说明面板追加：`· 侧信道：RDPCTL（仅当前控制者可发指令）`。
* 启动流程：加载配置 → 预填 → 同步自启勾选 → `--autostart/--reconnect` 时自动 `OnStart`。

## 5. 主控端设计

### 5.1 ViewerHost 扩展

* `Create()` 内取得 Viewer 后：`get_VirtualChannelManager()` → 依次尝试 `CHANNEL_FLAGS_LEGACY`、`0`、`UNCOMPRESSED`、`DYNAMIC` 创建 `RDPCTL`；失败置 `channel_ready_=false`。
* 事件 sink：Viewer 控件 QI `IConnectionPointContainer` → `FindConnectionPoint(__uuidof(_IRDPSessionEvents))` → `Advise`；`Invoke(314)` 提取 `lAttendeeId/bstrData`，回调 `OnChannelFrame(std::string)`。`Disconnect()` 时 `Unadvise`。
* `SendChannelFrames(const std::vector<std::string>& frames, std::wstring* error)`：逐帧 `SendData(SysAllocString(frame), CONST_ATTENDEE_ID_HOST(0), 0)`；失败再试 `EVERYONE(-1)`。
* 通道创建失败不影响 `Connect` 与看屏。

### 5.2 CommandClient（新增 `client/command_client.*`）

* 维护 `next_msg_id_`、分帧重组器、待处理表；回调给 UI：`on_progress(id, code, message)` / `on_result(id, ok, code, message, data)` / `on_channel_error(text)`。
* 发送 API：`Ping/Status/Download/Exec/Elevate`；`download/exec/status` 串行（一次一条），`elevate` 不阻塞其他工具。
* 超时：`status/ping` 5 s；`download` 90 s（服务端 60 s + 余量）；`exec` 15 s；`elevate` 不设硬超时（等待断开或 `E_CANCELLED`）。
* 收到 `E_ACCEPTED/E_ELEVATING` 视为进度，保持 pending；收到同 `id` 的最终结果后结束。

### 5.3 主控端 UI

* 窗口默认 900×880（原 720），在按钮行下方新增工具面板（三行紧凑布局，总高约 140 px）：
  1. `URL` 标签 + 输入框 + “下发文件”按钮；
  2. `SHA256` 标签 + 输入框 + “运行已下发”按钮；
  3. “状态诊断”按钮 + “请求提权”按钮 + 结果文本（单行，成功绿/失败红）。
* 新控件 ID：`1003` URL、`1004` SHA256、`2003` 下发、`2004` 运行、`2005` 诊断、`2006` 提权。
* 仅 `kViewing` 且 `channel_ready` 时启用工具；侧信道不可用时面板禁用并显示原因。
* 断开提示区分：若已发送 `elevate`，显示“被控端已提权重启，请点击“连接”重连”；否则沿用“被控端已断开”。
* 连接成功/失败沿用现有状态机；工具结果不改变主状态栏颜色（避免误导链路状态）。

### 5.4 主控端配置

* 启动时读 `%APPDATA%\RemoteDesktop\client.ini` 预填中转地址与密钥。
* 点击“连接”且本地校验通过后保存（DPAPI 加密密钥）；保存失败提示但不阻断连接。

## 6. 下载、校验与执行

### 6.1 下载

* 目录：`%TEMP%\rdp_tools\`；`dest` 为相对路径时允许子目录，绝对路径/盘符/UNC/`..` 一律拒绝。
* 默认文件名取自 URL 路径最后一段；仅保留字母、数字、`.`、`_`、`-`，其余替换为 `_`，限 64 字符；保留名（CON/NUL 等）加前缀 `_`。
* WinHTTP 同步 API（工作线程）：
  * `WinHttpOpen(..., WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, ...)` 继承系统代理；
  * `WinHttpCrackUrl` 解析，`http/https`；HTTPS 加 `WINHTTP_FLAG_SECURE`；
  * 超时：连接/发送 15 s、接收 15 s/次，整体 60 s 由循环计时强制中止；
  * 默认重定向策略（最多 5 次）；HTTPS→HTTP 由系统策略处理，失败即报错；
  * 仅接受 HTTP 200；边读边写 `.part` 临时文件，超过 100 MB 立即中止；
  * Win7 上尝试开启 TLS 1.0/1.1/1.2（`WINHTTP_OPTION_SECURE_PROTOCOLS`），失败不阻断。
* 失败时删除 `.part`；成功后 `MoveFileExW(MOVEFILE_REPLACE_EXISTING)` 改名为目标文件。

### 6.2 SHA256 与校验记录

* BCrypt 增量计算：`BCryptOpenAlgorithmProvider(BCRYPT_SHA256_ALGORITHM)` → `BCryptCreateHash` → 每块 `BCryptHashData` → `BCryptFinishHash`；输出小写 hex。
* 与指令 `sha256` 不区分大小写比较；不匹配删除文件并返回 `E_HASH`。
* 校验通过后写入 `%TEMP%\rdp_tools\.verified.ini`：`[files]` 段，键为相对路径，值为 sha256。

### 6.3 执行

* `exec` 先解析路径：绝对路径或相对路径均按工具根目录规范化（`GetFullPathNameW`），要求以工具根目录 + `\` 为前缀，否则 `E_PATH`。
* 查 `.verified.ini` 记录 → 重新计算文件 SHA256 → 与记录比对，失败 `E_NOTVERIFIED`。
* `CreateProcessW(path, NULL, ..., CREATE_NEW_PROCESS_GROUP, ...)`；工作目录为文件所在目录；不等待、不捕获输出；返回 pid。
* 不提供参数、不经过 `cmd.exe`、不做 shell 展开。

### 6.4 审计

* 文件：`%APPDATA%\RemoteDesktop\audit.log`（UTF-8，追加）。
* 每行：`YYYY-MM-DD HH:MM:SS | cmd | result | file=<相对路径> size=<n> pid=<n>`。
* 不记录密钥、DPAPI 密文、完整 URL（仅文件名）；写失败仅 `OutputDebugString`，不影响指令结果。

## 7. 配置、DPAPI 与登录自启

### 7.1 配置文件

`%APPDATA%\RemoteDesktop\server.ini`：

```ini
[relay]
address=192.168.126.1:9000
[security]
key_enc=<base64(DPAPI blob)>
[options]
allow_control=1
autostart=1
```

`client.ini` 仅含 `[relay] address` 与 `[security] key_enc`。目录不存在时创建；INI 用 `WritePrivateProfileStringW`/`GetPrivateProfileStringW`。

### 7.2 密钥保护

* `CryptProtectData`/`CryptUnprotectData`，`CRYPTPROTECT_UI_FORBIDDEN`，附加熵 `RemoteDesktopR2`，范围当前用户。
* 密文 base64 后写入 `key_enc`；**不提供明文回退**。
* 加密失败：不写入该字段，提示“无法加密保存密钥”；解密失败：密钥留空并提示“配置损坏，请重新输入”。
* 日志与审计不出现密钥或密文。

### 7.3 自启

* 注册表值：`HKCU\Software\Microsoft\Windows\CurrentVersion\Run`，名称 `RemoteDesktopServer`，数据 `"<exe 完整路径>" --autostart`（路径带引号）。
* 勾选：写值 + 保存 `autostart=1`；取消：删除值 + 保存 `autostart=0`；写失败回滚勾选并提示。
* 启动时以注册表实际状态为准同步复选框。

### 7.4 启动参数

* `--autostart`：创建窗口后加载配置，字段完整则自动开始分享；配置缺失/损坏则停在界面并提示。
* `--reconnect`：提权后的新进程使用；等同 `--autostart`，并对 `409 KEY_BUSY` 最多重试 15 s（每 500 ms）。

## 8. 提权流程

### 8.1 触发

* 本地按钮：非管理员时可用；点击弹一次确认框“将断开当前连接并以管理员身份重启，是否继续？”。
* 远程 `elevate`：校验控制者 → 回 `E_ELEVATING` → 直接触发（现场 UAC 即确认步骤，不再额外弹框）。
* 已是管理员：本地按钮禁用；远程返回 `E_ADMIN`。

### 8.2 时序（UAC 批准）

```mermaid
sequenceDiagram
    participant C as Client
    participant S as Server(低权)
    participant U as UAC
    participant N as Server(高权, --reconnect)
    C->>S: RDPCTL elevate
    S-->>C: E_ELEVATING
    S->>U: ShellExecuteExW(runas, own exe, --reconnect)
    U-->>S: 用户批准，返回进程句柄
    N->>N: 加载配置，自动开始分享
    S->>S: 停止分享/释放中转登记，退出进程
    N->>N: 注册 409 时每 500ms 重试（≤15s）
    C->>C: 数据泵断开（3s 内提示提权重启）
    C->>N: 用户手动“连接”
```

### 8.3 实现要点

* `ShellExecuteExW` 在独立提权线程执行，`SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC`，`lpVerb=L"runas"`，`lpFile=自身 exe`，`lpParameters=L"--reconnect"`，`lpDirectory=exe 目录`；结果通过 `PostMessage` 回 UI。
* 成功：UI 线程 `controller->Stop()` → `ReleaseSharing()` → `PostQuitMessage`。
* `ERROR_CANCELLED(1223)`：不停止、不退出，状态栏“已取消提权”；远程场景补发 `E_CANCELLED`。
* 其他错误：状态栏“提权失败 (code)”，远程补发 `E_ELEVATE`。
* **顺序保证**：先拿到 UAC 批准与新进程创建成功，旧进程才停止，因此 UAC 拒绝时旧进程完全不受影响。
* 409 重试：`--reconnect` 模式下 `RegisterServer` 返回 409 时重连重试；其他模式仍即时提示“密钥已被其他被控端占用”。

## 9. 公共层与构建改动

| 文件                             | 改动                                                  |
| :----------------------------- | :-------------------------------------------------- |
| `common/json.h/.cpp`           | 新增：最小 JSON（对象/字符串/数字/布尔/null），深度≤8，不支持数组            |
| `common/channel_codec.h/.cpp`  | 新增：base64 编解码、帧编码、帧重组器                              |
| `common/crypto.h/.cpp`         | 新增：SHA256（BCrypt）、DPAPI 加密/解密                       |
| `common/app_config.h/.cpp`     | 新增：INI 路径、读写 server/client 配置、配置损坏处理                |
| `common/autostart.h/.cpp`      | 新增：Run 项读写、命令行引用格式化                                 |
| `server/command_server.h/.cpp` | 新增：通道协议、权限、队列、ping/status                           |
| `server/downloader.h/.cpp`     | 新增：WinHTTP 下载、限速/限额、SHA256、`.verified.ini`          |
| `server/elevation.h/.cpp`      | 新增：提权线程与 `ShellExecuteExW`                          |
| `server/sharing_session.*`     | 虚拟通道、SetAccess、通道回调、分帧发送                            |
| `server/server_ui.cpp`         | 自启勾选、提权按钮、管理员标识、配置加载/保存、`--autostart`               |
| `client/viewer_host.*`         | 通道创建、Viewer 事件 sink、发送帧                             |
| `client/command_client.h/.cpp` | 新增：命令串行、超时、结果分发                                     |
| `client/client_ui.cpp`         | 工具面板、结果展示、断开提示、配置预填/保存                              |
| `CMakeLists.txt`               | 加入新源文件；链接 `winhttp bcrypt crypt32 advapi32 shell32` |
| `tests/common_tests.cpp`       | 新增 R2 单元测试（见测试用例）                                   |

## 10. 兼容性

* Win7 SP1 x64/WOW64 与 Win10/11：通道 API 自 Vista 起可用；R2 实施第一步必须在 Win7 完成 POC（见测试计划）。
* Win7 HTTPS：依赖系统 WinHTTP/TLS 能力；开启 TLS1.2 选项，若失败提示 `E_NET`，不影响 HTTP。
* PE：无 RDPSession，侧信道与下载均不可用；程序仍应正常启动并给出既有明确提示。
* 主题/DPI/高对比度：新控件沿用 `ui_theme` 自绘；主控窗口增高后仍需通过 `FitWindowToWorkArea` 与小屏钳制。
* 中转协议不变，R1 多人同连与既有错误码不受影响。

## 11. 安全与限制

* 指令白名单，无 shell、无脚本解释器、无文件上传。
* 仅控制者可发；非控制者 `E_PERM` 且零副作用。
* 文件仅落在 `%TEMP%\rdp_tools\`；执行前二次哈希校验；下载不自动执行。
* 大小限制：指令 32 KB、文件 100 MB、并发下载 1、队列 4。
* 密钥仅 DPAPI 密文落盘；日志/审计不含密钥与密文。
* 残留风险：控制者有权执行任意已下发二进制（设计如此）；DPAPI 只保护同用户；URL 内容可信度由控制者负责；UAC 由现场用户判断。

## 12. 风险与待验证项

| #    | 风险                                        | 影响                   | 应对/门禁                                                                                                            |
| :--- | :---------------------------------------- | :------------------- | :--------------------------------------------------------------------------------------------------------------- |
| 12.1 | Viewer 侧 `SendData` 的 `lAttendeeId` 语义 | 主控无法发指令 | 已实测 `CONST_ATTENDEE_ID_HOST(0)` 可送达服务端；实现按 0 → -1 回退 |
| 12.2 | 通道创建标志与消息上限 | 侧信道不可用 | 已实测两端必须 `CHANNEL_FLAGS_LEGACY`；800 字符分帧在 Win7/Win11 双向 8 KB 通过 |
| 12.3 | `SetAccess` 是否影响上行 | 主控发送被拒 | 已实测：服务端每位出席者 `SENDRECEIVE` 后上行正常 |
| 12.4 | Win7 TLS1.2 支持差异                          | HTTPS 下载失败           | 明确错误码；文档标注需系统更新；不静默降级到 HTTP                                                                                      |
| 12.5 | 提权新进程注册早于旧进程释放                            | `409 KEY_BUSY`       | `--reconnect` 15 s 重试；旧进程在批准后立即停止                                                                                |
| 12.6 | 提权使用不同管理员账户                               | `%APPDATA%` 不同，配置读不到 | 高权进程显示配置缺失提示，允许手工重填；文档标注                                                                                         |
| 12.7 | WinHTTP 代理/证书环境                           | 下载失败                 | 继承系统代理；错误码区分网络/HTTP；测试覆盖 404 与超时                                                                                 |
| 12.8 | 主控窗口增高在小屏/高 DPI 下拥挤                       | 工具面板遮挡               | `FitWindowToWorkArea` + 最小尺寸 + 125%/150% 目视回归                                                                    |
| 12.9 | 事件线程非 UI 线程（部分系统）                         | COM 跨线程调用            | 事件中只拷贝数据并 `PostMessage` 到 UI 线程，所有 `SendData` 只在 UI 线程调用                                                         |

## 13. 测试策略映射

* POC：`POC-R2-001..006`（Win7 通道、双向、帧长、分片）。
* 单元：`UT-R2-001..0xx`（JSON、分帧、SHA256/DPAPI、配置、路径、权限、审计）。
* 集成：`IT-R2-001..020`（指令、权限、下载、执行、自启、提权、409）。
* 兼容/安全/稳定/回归：`CP/SEC/ST/RG-R2-*`。
* 详细步骤见 [R2 验收测试用例](r2_test_plan.md)。

### 12.10 POC 结论（2026-11-23）

- Win7 x64 被控 + 宿主主控：`RDPCTL` 以 `CHANNEL_PRIORITY_MED + CHANNEL_FLAGS_LEGACY` 创建成功；主控 `SendData` 目标取 `CONST_ATTENDEE_ID_HOST(0)`；服务端事件 `lAttendeeId=1` 与出席者 id 一致。
- 单帧 46 字节与 8 KB `ping pad` 分帧（16 帧）双向通过；服务端重组后回执 8237 字节，客户端收到 `POC OK`。
- `SetAccess(id, SENDRECEIVE)` 返回 `S_OK`；非控制者后续由 `CommandServer` 返回 `E_PERM`。
- 因此不再需要 legacy/Relay 备选路线；实施按本设计继续。

## 14. 实施顺序

1. **POC 门禁**：Win7 被控 + 宿主主控，完成通道创建、双向收发、attendee id、800 字节帧与 8 KB 分片验证；失败则暂停并确认备选路线。
2. 公共层：JSON、分帧、SHA256/DPAPI、配置、自启 + 单元测试。
3. 服务端：SharingSession 通道、CommandServer、权限与 ping/status。
4. 下载/执行/审计 + 单元测试。
5. 主控端：Viewer 事件 sink、CommandClient、工具面板。
6. 配置与自启接入双端 UI、`--autostart`。
7. 提权 + 409 重试 + 断开提示。
8. 跨机验收、回归、文档与清理。
