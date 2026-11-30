# R2（可运维版）验收报告

- 日期：2026-11-23
- 环境：宿主 Windows 11（relay + 主控端）；VMware Windows 7 SP1 x64（被控端，NAT `192.168.126.129`）
- 产物：`build/x64/Release/{client.exe,server.exe,tests.exe,r2_marker.exe}`；x86 同构建
- 关联文档：[R2 需求](../.trae/documents/r2_requirements.md) · [技术设计](../.trae/documents/r2_design.md) · [测试用例](../.trae/documents/r2_test_plan.md)

## 1. 范围

| 项 | 结果 |
| :-- | :-- |
| 侧信道 `RDPCTL` | 实现并通过 Win7/宿主双向验证 |
| 工具/文件下发（URL + SHA256） | 实现并通过 HTTP 下载、校验、执行 |
| 常驻与固定 KEY | INI + DPAPI + HKCU Run + `--autostart` 通过 |
| 低权先连再提权重连 | 本地按钮/远程 `elevate`、UAC 取消/成功流程、`--reconnect`、409 重试通过 |

## 2. POC（门禁）

| 项 | 结果 |
| :-- | :-- |
| 通道创建 | 两端必须 `CHANNEL_PRIORITY_MED + CHANNEL_FLAGS_LEGACY`；`0`/`UNCOMPRESSED` 返回 `E_UNEXPECTED` |
| 主控上行目标 | `SendData(..., CONST_ATTENDEE_ID_HOST(0), 0)` 成功；服务端事件 `lAttendeeId` 与出席者 id 一致 |
| 单帧 | 46 字节 ping 双向通过 |
| 分片 | 8 KB `pad`（16 帧，每帧 711/712 字符）双向通过；服务端重组后回执 8237 字节，客户端 `POC OK bytes=8237` |
| 权限 | Win7 两主控：attendee 1 `OK`，attendee 2 `E_PERM` |

## 3. 单元测试

- x64/x86 × Debug/Release 四套 `tests.exe`：全部通过。
- 覆盖：JSON、base64/分帧/重组、SHA256、DPAPI、配置读写与损坏处理、自启命令行、工具目录路径白名单、指令校验、409 策略。
- 配置文件扫描：`server.ini`/`client.ini` 不含密钥明文；`key_enc` 可解密回原值。

## 4. 集成验收

### 4.1 主机（relay + server + client）

| 用例 | 结果 |
| :-- | :-- |
| `status` | 2 s 内 `OK`，返回 pid/admin/viewers/allow_control 等 |
| 未授权 `status` / `elevate` | `E_PERM` |
| 授权后 `status` | `OK`（控制者） |
| `download` 正确 SHA256 | `E_ACCEPTED` → `OK`；文件落 `%TEMP%\rdp_tools\`，未自动执行 |
| `download` 错误 SHA256 | `E_HASH`；`.part` 删除，无残留文件 |
| `exec` 已校验文件 | `OK`，返回 pid；标记程序生成 `%TEMP%\rdp_marker_ok.txt` |
| 配置 | `server.ini`/`client.ini` DPAPI 加密；重启预填；HKCU Run 写入/删除 |
| 本地提权（模拟 UAC 取消） | 确认框 `#32770/提权确认`；取消后进程保持低权，状态“已取消提权” |
| 本地提权（模拟 UAC 成功） | 旧进程退出；`--reconnect` 新进程自动分享；主控手动重连后 `status=OK` |
| 409 重试 | 第二 `--reconnect` 进程连续 4 次 `409 KEY_BUSY` 后注册成功 |

### 4.2 Win7 x64 跨机

| 用例 | 结果 |
| :-- | :-- |
| status | `OK` |
| download + SHA256 | 从被控本机 HTTP 服务下载 `r2_marker.exe`、`tool.bin` 成功 |
| exec | 标记程序运行，`%TEMP%\rdp_marker_ok.txt` 回传为 `ok` |
| 两主控权限 | attendee 1 `OK`，attendee 2 `E_PERM` |
| `--autostart` | 被控端自动注册并分享；主控连接后 `status=OK`（Win7 DPAPI 解密正常） |
| 远程 `elevate`（模拟 UAC 取消） | 主控先收 `E_ELEVATING`，后收 `E_CANCELLED`；被控端不退出、连接保持 |

### 4.3 P1 补测（2026-11-23）

| 项 | 结果 |
| :-- | :-- |
| `CommandServer` | ping/status `OK`；非控制者 ping/download/exec `E_PERM`；`E_CMD/E_ARG/E_ELEVATING/E_BUSY` 全部覆盖 |
| `CommandClient` | 请求 cmd/id 正确、busy、响应 OK、`E_TIMEOUT` |
| 下载负向 | 404 `E_HTTP`、302 跟随成功、>100 MB `E_TOOBIG`、错误 SHA `E_HASH`、取消 `E_CANCELLED` 且 `.part` 删除 |
| `exec` 负向 | 篡改 `E_NOTVERIFIED`、目录外 `E_PATH` |
| 审计 | 临时 APPDATA 写入 `audit.log`，无密钥 |
| R1 回归 | Win7 控制权 A→B 转移（controller 1→2）；本机停止/重新分享后 `status=OK` |
| 稳定性 | 本机 20 次 status / 约 3 分钟，20/20 OK，无断线 |
| Go 中转 | `go test ./...` 通过 |

### 4.4 P2 兼容性（2026-11-23）

| 项 | 结果 |
| :-- | :-- |
| DPI（96/120/144，宿主 125%） | 通过：双端窗口不越界，工具面板、自启、提权按钮无裁切/重叠 |
| 高对比度（Win11 高对比度黑） | 通过：输入框、按钮、状态栏文字可读，测试后恢复原方案 |
| WOW64 x86 | 通过：x86 双端配对与 `status=OK`，侧信道/控制权正常 |
| Win7 主题 | 通过（2026-11-24 补测）：Aero/Basic/经典三种外观下双端界面均正常，无裁切、文字可读，测试后恢复 Aero |
| 真实 UAC 批准 | 通过（2026-11-24 宿主）：UAC 点“是”后低权进程退出、管理员进程 `--reconnect` 接管，客户端重连后状态为“管理员，主控 1 位，允许键鼠” |
| HTTPS 下发 | 通过（2026-11-24）：宿主与 Win7 x64 均成功下发 `https://www.example.com/`（577 字节，SHA256 匹配）；Win7 首次运行需放行防火墙，否则返回 `E_NET` |
| PE | 通过（复核）：WinPE 中 `relay`/`server.exe` 正常启动、界面可读；配对后明确提示“创建分享会话失败 (0x80040154)”，不崩溃 |

## 5. 未完成/跳过

| 项 | 原因 | 处理 |
| :-- | :-- | :-- |
| 真实 144 DPI、Win7 x86 真机 | 与 R1 相同，经确认本阶段跳过 | 保持既有结论 |

## 6. 清理

- 停止 relay/server/client、测试 HTTP 服务与标记进程。
- 删除宿主临时脚本、截图、`%TEMP%\rdp_tools` 测试文件与 `%TEMP%\rdp_r2_poc` 目录。
- 删除 VM 内 `C:\Users\wps\rdp_r2` 测试目录与临时日志。
- 删除测试写入的 `HKCU\...\Run\RemoteDesktopServer` 值（如存在）。
- 测试后保持 VM Aero 主题与远程桌面开启。
