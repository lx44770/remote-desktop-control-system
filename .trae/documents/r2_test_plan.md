# R2（可运维版）验收测试用例

## 1. 环境与前置

| 项 | 配置 |
| :-- | :-- |
| 宿主 | Windows 11，运行 `relay.exe -listen :9000`，主控端 `client.exe`（x64 Release） |
| 被控 | VMware Windows 7 SP1 x64（NAT `192.168.126.129`），`server.exe`（x64 Release）；必要时 WOW64 跑 x86 |
| 网络 | VM → 宿主中转 `192.168.126.1:9000`；下载测试时宿主另起 HTTP 服务（如 `:8080`），临时放行防火墙 |
| 测试文件 | 宿主准备 `tool.bin`（已知 SHA256）与 `r2_marker.exe`（写入 `%TEMP%\rdp_marker_ok.txt` 后退出） |
| 密钥 | 每轮独立，如 `r2a`、`r2b` |
| 前置 | 关闭旧进程；确认 9000/8080 未被占用；记录当前主题与 DPI |
| 判定 | 每项必须给出“通过/失败/阻塞”与证据（截图、日志、进程/注册表查询结果） |

测试顺序：POC → 单元 → 集成 → 兼容 → 安全 → 稳定 → 回归 → 清理。POC 未通过不得进入编码实施。

## 2. POC 门禁用例（必须先做）

| ID | 步骤 | 预期 |
| :-- | :-- | :-- |
| POC-R2-001 | 被控端 `Open()` 后创建 `RDPCTL`，记录 HRESULT；Win7 x64 与宿主各跑一次 | 返回 `S_OK`；日志出现通道已创建 |
| POC-R2-002 | 主控端控件创建后、`Connect` 前创建同名通道并连接 | 看屏正常；两端日志均显示通道已绑定 |
| POC-R2-003 | 主控发送单帧 `RD2|1|0|1|<base64({"v":1,"id":1,"cmd":"ping"})>` | 服务端事件触发，`lAttendeeId` 等于该主控出席者 `get_Id()`，数据完整 |
| POC-R2-004 | 服务端向该 attendee 回一帧 ping 结果 | 主控事件收到并解析成功 |
| POC-R2-005 | 分别发送 800/1000/1100 字节帧 | 800 通过；1000 结果记录；1100 结果记录，据此确认帧长上限 |
| POC-R2-006 | 发送 8 KB `pad` 的 ping（约 21 KB base64，多帧） | 服务端重组成功；回执 `pad_len=8192` |
| POC-R2-007 | 非控制者主控发 ping（被控端未授权控制） | 返回 `E_PERM`，无任何动作；控制者不受影响 |

**门禁**：POC-R2-003/004 任一失败，暂停实施并与用户确认备选路线（legacy 通道或 Relay 文本侧信道）。POC-R2-005 若 1000 字节失败，将帧长下调到 700 并复测。

## 3. 单元测试（并入 `tests.exe`，四套构建全绿）

| ID | 覆盖点 | 断言 |
| :-- | :-- | :-- |
| UT-R2-001 | JSON 解析：对象/字符串/数字/布尔/null | 字段值正确；UTF-8 字符串原样保留 |
| UT-R2-002 | JSON 转义：`\" \\ \/ \b \f \n \r \t \uXXXX` | 解码正确；序列化后可再次解析 |
| UT-R2-003 | JSON 非法：缺引号、尾随垃圾、数组、嵌套>8、超长 | 全部返回失败，不崩溃 |
| UT-R2-004 | JSON 数字边界：0、4294967295、负数、小数 | 按约定接受/拒绝；`id` 仅接受 1..2^32-1 |
| UT-R2-005 | base64 编码/解码 | 空、1/2/3 字节、二进制全 0x00–0xFF 往返一致 |
| UT-R2-006 | 帧编码：1 帧、多帧、空载荷 | 帧数正确；每帧 ≤800 字符；总帧 ≤64 |
| UT-R2-007 | 帧重组：顺序/乱序/重复/缺片/总数不一致 | 完整才返回；其余丢弃；10 s 超时清理 |
| UT-R2-008 | 帧非法：头错误、seq 越界、base64 损坏、超 32 KB | 返回失败，不崩溃 |
| UT-R2-009 | SHA256 已知向量 | `"abc"` → `ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad` |
| UT-R2-010 | SHA256 大文件增量（1 MB 随机字节） | 与一次性计算结果一致 |
| UT-R2-011 | DPAPI 加密/解密往返 | 明文一致；密文不等于明文 |
| UT-R2-012 | 配置保存后文件扫描 | 文件中不出现密钥明文；`key_enc` 可解密回原值 |
| UT-R2-013 | 配置缺失/损坏/字段缺失 | 返回默认值 + 错误提示；不崩溃 |
| UT-R2-014 | 配置路径与目录创建 | `%APPDATA%\RemoteDesktop` 不存在时自动创建 |
| UT-R2-015 | 自启命令行格式化 | 含空格路径加引号；参数为 `--autostart` |
| UT-R2-016 | 工具目录路径校验 | 接受根内相对/绝对路径；拒绝 `..\`、盘符跳转、UNC、ADS |
| UT-R2-017 | 下载文件名清洗 | 保留合法字符；空/超长/保留名得到安全默认名 |
| UT-R2-018 | 指令校验：缺 v/id/cmd/args、未知 cmd、超长 | 分别返回 `E_VERSION/E_ID/E_CMD/E_ARG/E_SIZE` |
| UT-R2-019 | 控制者判定纯函数 | 无授权/无出席者/非最早者 → `E_PERM`；最早者 → 通过 |
| UT-R2-020 | 审计行格式 | 含时间、cmd、result；不含 key/key_enc |
| UT-R2-021 | 409 重试策略 | 仅 `--reconnect` 且 code=409 时重试；次数/间隔符合 500 ms×30 |

## 4. 集成测试（Win7 被控 + 宿主主控）

| ID | 步骤 | 预期 |
| :-- | :-- | :-- |
| IT-R2-001 | 控制者发 `status` | 2 s 内回执；`pid/admin/viewers/allow_control` 与实际一致 |
| IT-R2-002 | 控制者发 `ping` | 2 s 内 `pong`，`server_ms` 合理 |
| IT-R2-003 | 未授权时任意主控发 `ping`；授权后非第一位主控发 `ping` | 均 `E_PERM`；无下载/执行副作用 |
| IT-R2-004 | 控制者 `download` 正确 SHA256 的 `tool.bin` | 回 `E_ACCEPTED` 后 `OK`；文件在 `%TEMP%\rdp_tools\`，大小/哈希一致；未自动启动进程 |
| IT-R2-005 | `download` 错误 SHA256 | 返回 `E_HASH`；目标文件不存在，`.part` 已删除 |
| IT-R2-006 | `download` 返回 404 的 URL | 返回 `E_HTTP`；无残留文件 |
| IT-R2-007 | `download` 经 1 次 302 跳转 | 成功；最终文件正确 |
| IT-R2-008 | `download` 指向 >100 MB 的 URL | 返回 `E_TOOBIG`；`.part` 删除 |
| IT-R2-009 | 连续发两条 `download` | 第二条 `E_BUSY` 或在队列上限内串行；无并发写冲突 |
| IT-R2-010 | `exec` 已下载的 `r2_marker.exe` | 返回 pid；`%TEMP%\rdp_marker_ok.txt` 生成 |
| IT-R2-011 | `exec` 工具目录外路径（如 `C:\Windows\notepad.exe`） | `E_PATH`，不启动 |
| IT-R2-012 | 修改已下载文件后 `exec` | `E_NOTVERIFIED`，不启动 |
| IT-R2-013 | 勾选/取消“登录时自动启动” | Run 项写入/删除；配置 `autostart` 同步；路径带引号 |
| IT-R2-014 | 以 `--autostart` 启动被控端 | 预填配置并自动开始分享；主控可连上看屏 |
| IT-R2-015 | 重启双端 | 中转/密钥预填；密钥显示为解密后的值 |
| IT-R2-016 | 关闭被控端后以 `--reconnect` 启动（无冲突） | 自动分享，注册成功 |
| IT-R2-017 | 本地“以管理员身份重启”并批准 UAC | 新进程高权自动分享；状态栏“管理员”；主控 3 s 内提示断开，手动重连成功 |
| IT-R2-018 | 远程 `elevate` 并批准 UAC | 主控先收 `E_ELEVATING`；随后断开提示；重连成功 |
| IT-R2-019 | 本地/远程提权时拒绝 UAC | 旧进程继续运行，状态栏“已取消提权”；远程收 `E_CANCELLED`；看屏不中断 |
| IT-R2-020 | `--reconnect` 进程在旧进程仍注册时启动 | 15 s 内持续重试；旧进程释放后注册成功（不显示 409 失败） |
| IT-R2-021 | 8 KB `ping pad`（分帧） | 回执 `pad_len=8192`；看屏无卡顿 |
| IT-R2-022 | 下载/执行期间观察画面与键鼠 | 3 分钟内无断线、无明显卡顿；控制权不变 |

## 5. 兼容性用例

| ID | 步骤 | 预期 |
| :-- | :-- | :-- |
| CP-R2-001 | Win7 x64 运行 POC 与 IT-R2-001..004 | 全部通过（R2 最低门槛） |
| CP-R2-002 | Win7 切换 Aero/Basic/经典，打开双端界面 | 新控件无裁切、文字可读；测试后恢复 Aero |
| CP-R2-003 | 125% DPI 与 96 DPI 下启动双端 | 工具面板/提权按钮布局正常；窗口不越界 |
| CP-R2-004 | 高对比度主题 | 工具面板输入框与按钮可读 |
| CP-R2-005 | Win7 下 HTTPS 下载（有可信外网时） | 成功；失败时明确 `E_NET`，不崩溃；无外网则标注阻塞 |
| CP-R2-006 | WinPE 启动 server | 正常启动；侧信道/下载不可用时提示明确，不崩溃 |
| CP-R2-007 | WOW64 运行 x86 双端 | 启动、配对、ping/status 通过；其余项按时间抽测 |

## 6. 安全与负向用例

| ID | 步骤 | 预期 |
| :-- | :-- | :-- |
| SEC-R2-001 | 发送非法 JSON、尾随垃圾、数组 | `E_JSON`；分享不中断 |
| SEC-R2-002 | 发送未知 `cmd`、缺 `id`、`v=2` | `E_CMD/E_ID/E_VERSION`；无副作用 |
| SEC-R2-003 | 发送 40 KB 载荷 | `E_SIZE`；不执行 |
| SEC-R2-004 | `dest` 使用 `..\..\Windows\x.exe`、绝对路径、UNC | 拒绝，返回 `E_ARG`/`E_PATH` |
| SEC-R2-005 | `url` 使用 `file://`、`ftp://`、无 scheme | `E_URL`；不发请求 |
| SEC-R2-006 | 非控制者发 `download/exec/elevate` | `E_PERM`；无文件、无进程、无 UAC |
| SEC-R2-007 | 扫描 `server.ini`、`client.ini`、`audit.log`、日志 | 不含密钥明文；`audit.log` 不含完整 URL 与密钥 |
| SEC-R2-008 | 断开通道后继续发帧/超时后补帧 | 被丢弃；不崩溃；后续重连恢复正常 |
| SEC-R2-009 | 下载完成后等待 10 s | 不自动执行（无新进程） |
| SEC-R2-010 | 已下载文件被替换为同大小不同内容 | `exec` 返回 `E_NOTVERIFIED` |

## 7. 稳定性用例

| ID | 步骤 | 预期 |
| :-- | :-- | :-- |
| ST-R2-001 | 看屏 + 控制下每 10 s 发一次 `ping`，持续 3 分钟 | 无断线；ping 成功率 100%；画面正常 |
| ST-R2-002 | 连续 20 条 `status/ping` + 3 次下载 + 3 次执行 | 队列不堵塞；无崩溃；句柄/内存无明显增长 |
| ST-R2-003 | 下载过程中停止分享/断开主控 | 下载中止，`.part` 删除；进程不崩溃；重新分享后通道可用 |
| ST-R2-004 | 提权批准后立即重连；重复两次 | 每次均能注册并恢复看屏/指令 |

## 8. 回归用例

| ID | 步骤 | 预期 |
| :-- | :-- | :-- |
| RG-R2-001 | 构建 x64/x86 × Debug/Release，运行四套 `tests.exe` | 全绿（含 R1 与 R2 用例） |
| RG-R2-002 | `go test ./...` | 全绿（relay 未改动） |
| RG-R2-003 | R1 双主控看屏、控制权仲裁/转移、容量拒绝 | 与 R1 验收结果一致 |
| RG-R2-004 | 本机三进程连接、断开、重连 | 通过 |
| RG-R2-005 | Win7 停止后重新分享、断线重连 | 通过；配置/通道不引入新时序问题 |

## 9. 清理清单

- 停止 relay、双端、HTTP 测试服务与 marker 进程。
- 删除临时防火墙规则（如 `R2 HTTP Test`）。
- 删除宿主与 VM 的测试脚本、截图、`%TEMP%` 测试文件与 `rdp_tools` 测试目录。
- 删除测试用 Run 项（若未恢复原状态）。
- 恢复 VM 主题（Aero）、DPI 与远程桌面设置。
- 关闭测试期间打开的记事本/资源管理器窗口。

## 10. 执行结果（2026-11-23）

| 类别 | 结果 |
| :-- | :-- |
| POC-R2-001..007 | 通过（Win7 x64 + Win11）：`CHANNEL_FLAGS_LEGACY` 创建成功；主控 `SendData` 目标 `CONST_ATTENDEE_ID_HOST(0)`；服务端 `lAttendeeId=1`；46 字节单帧与 8 KB 分片（16 帧）双向通过，服务端重组回执 8237 字节 |
| UT-R2-001..021 | 通过：x64/x86 × Debug/Release 四套 `tests.exe` 全绿 |
| IT-R2-001..010（主机） | 通过：status、download 正确/错误 SHA、exec、HTTP 404、路径与校验记录；下载不自动执行；工具目录与 `.verified.ini` 正确 |
| IT-R2-003（权限） | 通过：Win7 两主控，attendee 1 `OK`、attendee 2 `E_PERM`；主机未授权时 `E_PERM`，授权后 `OK` |
| IT-R2-013..016（配置/自启） | 通过：`server.ini/client.ini` DPAPI 加密、无明文密钥；HKCU Run 写入/删除；Win7 `--autostart` 自动分享并被主控连接 |
| IT-R2-017..020（提权/409） | 通过（流程）：测试钩子模拟 UAC 取消/成功；取消保持低权并回 `E_CANCELLED`；成功退出旧进程；`--reconnect` 自动分享；409 重试 4 次后注册成功 |
| IT-R2-021（大指令） | 通过：Win7 8 KB `ping pad` 分帧 |
| 回归 | R1 双主控、输入门控、断线重连未改动；四套单测全绿 |
| 阻塞/待现场 | 真实 UAC 批准（需现场用户点击）、Win7 外部 HTTPS 下载（无稳定外网/证书环境时标注阻塞）、PE 侧信道（PE 无 RDPSession，按既有提示） |

### 10.1 P1 补测（2026-11-23）

| 项 | 结果 |
| :-- | :-- |
| 正式 `ping` / `CommandServer` | 新增单元测试：ping/status `OK`、非控制者 ping/download/exec `E_PERM`、未知命令 `E_CMD`、非法参数 `E_ARG`、`E_ELEVATING`、队列第 5 条 `E_BUSY` |
| `CommandClient` | 请求 `cmd/id` 正确、串行 busy、响应 `OK`、超时 `E_TIMEOUT` |
| HTTP 负向 | 404 `E_HTTP`、302 跟随成功、`Content-Length>100MB` `E_TOOBIG`、错误 SHA `E_HASH`、下载取消 `E_CANCELLED` 且 `.part` 删除 |
| `exec` 负向 | 篡改文件 `E_NOTVERIFIED`、工具目录外 `E_PATH` |
| 审计 | 临时 `APPDATA` 写入 `audit.log`，含时间/cmd/result/文件/大小，无密钥 |
| R1 控制权转移 | Win7：attendee 1 `controller=1`；attendee 2 状态 `E_PERM`；A 断开后 attendee 2 `controller=2` |
| R1 停止/重新分享 | 本机：停止后重新“开始分享”，主控重连后 `status=OK` |
| 稳定性 | 本机 20 次 `status`、约 3 分钟，20/20 `OK`，无断线 |
| Go 中转 | `go test ./...` 通过（含配对/容量用例） |
| 仍待 | 真实 UAC 批准、外部 HTTPS、PE |

### 10.2 P2 兼容性（2026-11-23）

| 用例 | 结果 |
| :-- | :-- |
| CP-R2-003 DPI | 通过（宿主 Win11，系统 125%；`RDP_UI_DPI=96/120/144`）：主控 900×880 / 1125×1033 / 1350×1033，被控 640×620 / 800×775 / 960×930；工具面板三行、URL/SHA 输入框、下发/运行/诊断/提权按钮完整，无裁切、无重叠；窗口经 `FitWindowToWorkArea` 不越界。注：首轮截图缺失按钮是 PowerShell 进程非 DPI 感知导致 `PrintWindow` 只截到左上角 734×742，改用 `SetProcessDpiAwarenessContext(PER_MONITOR_AWARE_V2)` 后完整。 |
| CP-R2-004 高对比度 | 通过（宿主 Win11 高对比度黑）：背景黑、文字白、输入框/按钮白色描边，工具面板、自启复选框、提权按钮、状态栏均清晰可读；测试后恢复原方案（HIGHCONTRAST flags 126）。 |
| CP-R2-007 WOW64 | 通过（宿主 Win11 WOW64）：x86 `server.exe` + x86 `client.exe` 经 relay 配对，约 2.0 s 进入观看；服务端 `request cmd=status attendee=1 controller=1`，客户端回执 `ok=1 code=OK`；侧信道与控制权正常。 |
| CP-R2-002 Win7 主题 | 通过（Win7 SP1 x64）：Aero、Basic（停止 `uxsms`）、经典（停止 `Themes`）三种外观下双端窗口均完整显示，工具面板/自启/提权按钮无裁切、文字可读；测试后已恢复 `Themes`/`uxsms` 服务（Aero）。Basic/经典于 2026-11-24 客户机解锁后补测。 |
| CP-R2-006 PE | 通过（沿用既有 ADK WinPE 验证结论并复核）：WinPE 可启动，`relay` 与 `server.exe` 正常运行、界面完整可读；PE 无 RDPSession，配对后提示“创建分享会话失败 (0x80040154)”，不崩溃。 |
| CP-R2-005 HTTPS | 通过（2026-11-24）：宿主与 Win7 x64 均成功下发 `https://www.example.com/`（`download.bin` 577 字节，SHA256 匹配）。Win7 首次运行被控端需在防火墙提示中放行，否则网络操作返回 `E_NET`。 |
| 真实 UAC 批准 | 通过（2026-11-24 宿主 Win11）：请求提权后 UAC 点击“是”，低权服务端退出，管理员进程以 `--reconnect` 接管并恢复分享；客户端重连后状态诊断为“管理员，主控 1 位，允许键鼠”。同时修复状态回执因含 `pid` 被误显示为“已启动，pid=…”的问题。 |

## 11. 通过标准

1. POC 全部通过，或经用户确认采用备选路线。
2. 单元测试四套全绿；集成 IT-R2-001..022 全部通过（CP-R2-005 无外网可标注阻塞）。
3. 安全用例无越权、无明文密钥、无路径逃逸。
4. 稳定性 3 分钟无断线；R1 回归不回退。
5. 验收证据与清理结果写入 `docs/acceptance_report.md` 与 `README.md`。
