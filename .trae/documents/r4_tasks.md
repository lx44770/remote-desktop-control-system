# R4 实施计划（VS 远程调试 + 远程 AI 辅助）

> 范围见 `r4_requirements.md`，设计见 `r4_design.md`（已确认 3 项偏差，未提权=启动+警告）。

## 阶段 A：公共层

- [x] 1. R4 协议与 bundle
  - `common/r4_protocol.h/.cpp`：命令名常量、端口校验（1024–65535）、bundle 写/读（magic、count、name/size/data）、摘要格式化；
  - 限制：name ≤128B 且无路径分隔符、单文件 ≤20 MB、总 ≤50 MB、解析失败返回 false。
  - _需求: 1.1/1.2/3.1/3.2_

- [x] 2. 指令注册与错误码
  - `common/command.*`：`debug_prepare/debug_stop/snapshot_prepare` 加入已知指令；
  - 错误码 `E_PARTIAL`；回执带 `cmd_id`。
  - _需求: 1.2/3.5/4.1_

- [x] 3. 公共层单测
  - bundle 往返/空文件/坏 magic/截断/超长 name/路径分隔符；
  - 端口边界；摘要格式化固定文本。
  - _需求: 1.1/3.1_

## 阶段 B：服务端

- [x] 4. DebugHelper
  - 定位顺序：`rdp_tools\msvsmon\msvsmon.exe` → VS2022/2019 安装目录（按进程位数优先）；
  - 读取文件版本；固定参数 `/noauth /anyuser /silent /port`；启动后 500 ms 存活检查；
  - 记录 pid/端口/路径；停止（`TerminateProcess`）；返回 elevated 与 warning。
  - _需求: 1.1/1.2/1.4/2.1_

- [x] 5. Snapshot 采集
  - 截屏：`GetDC(NULL)`+`BitBlt`+GDI+ PNG；失败写 `screen.error.txt` 并计 partial；
  - report.txt：RtlGetVersion/计算机名/用户/运行时长、GetAdaptersAddresses、Toolhelp 进程前 200、共享会话与主控数、Application 事件日志近 24h/20 条（失败降级）；
  - 生成 `snapshot_<ts>\` 与 `snapshot.rdpkg`，清理 24h 前目录。
  - _需求: 3.1/3.5_

- [x] 6. CommandServer 集成
  - `debug_prepare/debug_stop`：参数校验、worker 执行、`cmd_id` 回执、审计 `debug`；
  - `snapshot_prepare`：worker 生成，回执 bundle/size/sha256/files/partial，审计 `snapshot`；
  - 传输占用时 `E_BUSY`；非控制者 `E_PERM`。
  - _需求: 1.2/1.5/2.3/2.4/3.4_

- [x] 7. server_ui 生命周期
  - 提供会话状态（主控数/控制者）给 Snapshot；
  - `ReleaseSharing` 停止 msvsmon；状态栏显示“准备远程调试/采集中”。
  - _需求: 1.4/3.1_

## 阶段 C：主控端

- [x] 8. 工具窗口“运维辅助”区
  - 窗口高度 600→780（DPI 缩放）；端口框、准备/停止、状态标签；采集/打开目录/复制摘要/执行建议动作；控件 1007–1010，按钮 3005–3010。
  - _需求: 1.3/3.2/4.1_

- [x] 9. 远程调试交互
  - 首次 `/noauth` 风险确认；端口校验；回执显示“已就绪 host:port (版本)”，warning 用黄色提示；停止按钮。
  - _需求: 1.3/2.2_

- [x] 10. 快照下载与展示
  - 收到快照回执后用 R3 传输下载 bundle 到 `%TEMP%\rdp_snapshot_<ts>\`，校验 SHA、解包、删除 rdpkg；
  - 显示摘要；“复制摘要”写剪贴板（report.txt 正文）；“打开快照目录”用 ShellExecute。
  - _需求: 3.2/3.3_

- [x] 11. 建议动作确认执行
  - 确认对话框（类型/命令/参数 + AI 建议提示）；白名单走 `shell_run`、工具走 `exec`；
  - 结果追加主控快照目录 `actions.txt`。
  - _需求: 4.1/4.2/4.3/4.4_

- [x] 12. CommandClient 扩展
  - `SendDebugPrepare/SendDebugStop/SendSnapshot`，超时 30 s；回执按 `cmd_id` 归位。
  - _需求: 1.2/3.2_

## 阶段 D：测试与收尾

- [x] 13. 单测补充
  - DebugHelper 路径拼接与位数优先（注入假路径）；快照 partial 行为；actions.txt 追加；摘要/端口/bundle 边界。
  - 补测：新增 `TestDebugStartNotFound`（空目录注入 → `E_NOTFOUND`）；`TestR4HostE2E` 输出位数路径。
  - _需求: 全部_

- [x] 14. 宿主端到端
  - 本机 VS2022 msvsmon 启动/停止；快照采集→下载→解包（screen.png 非空、report.txt 含计算机名）；
  - 建议动作执行并生成 actions.txt；负向：`E_NOTFOUND`/`E_ARG`/`E_PERM`/`E_BUSY`。
  - 补测：停止分享自动结束 msvsmon；x64/x86 进程分别启动对应位数 msvsmon（修复 WOW64 ProgramFiles 重定向）。
  - _需求: 1.1–1.5/3.2/4.3_

- [x] 15. Win7 x64
  - 快照采集/回传/SHA；msvsmon 启动结果与版本兼容记录。
  - 补测：`snapshot code=OK`、`missing` 为空（截图成功）；无 VS → `E_NOTFOUND`。
  - _需求: 5.1_

- [x] 16. 兼容与回归
  - 125% DPI、高对比度新增区域；x86 构建/单测；R1–R3 抽测；四套单测全绿。
  - 补测（2026-11-26）：Win11“夜空”对比度主题 + 125% DPI 下运维辅助区与建议动作对话框通过；修复对话框“工具路径”标签与输入框重叠。
  - _需求: 5.2–5.4_

- [x] 17. 文档与收尾
  - README（R4 能力/限制/环境变量）、`operateLog.md`、`docs/r4_acceptance_report.md`；
  - 更新本文件状态；清理测试临时文件（按用户确认时机）。
  - _需求: 全部_
