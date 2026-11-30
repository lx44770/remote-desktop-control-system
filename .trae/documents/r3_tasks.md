# R3 实施计划

> 范围：双向文件传输 + 白名单远程 shell。需求见 `r3_requirements.md`，设计见 `r3_design.md`。

## 阶段 A：协议与公共层

- [x] 1. 白名单命令表与参数校验
  - 新增 `common/shell_commands.h`：6 条命令的 id、显示名、exe 完整路径、固定参数；
  - ping 目标 IPv4/域名正则校验；
  - 两端共享，避免字符串漂移。
  - _需求: 5, 6_

- [x] 2. 传输裸帧协议与分块工具
  - 新增 `common/transfer_protocol.h/.cpp`：`RDT1` 数据帧、`RDT1A` ACK、`RDT1E` 结束帧的编码/解析；
  - 分块数计算、块大小（legacy 32 KB / 非 legacy 512 B）、窗口常量；
  - 非法帧/序号越界返回错误。
  - _需求: 1, 2, 3_

- [x] 3. JSON 指令扩展
  - `common/command.h/.cpp`：`transfer_begin/transfer_end/transfer_cancel/shell_run` 的参数解析与回执构造；
  - 新错误码 `E_NOTFOUND/E_TIMEOUT/E_CANCELLED/E_UNSUPPORTED`。
  - _需求: 1, 2, 5_

- [x] 4. 公共层单元测试
  - 裸帧编解码、分块/序号、路径净化、ping 参数、命令查表；
  - 追加到 `tests/common_tests.cpp` 或新文件。
  - _需求: 1, 2, 5, 6_

## 阶段 B：服务端

- [x] 5. SharingSession 裸帧能力
  - 新增 `SendChannelMessage(raw)`、`channel_legacy()`；
  - 通道回调按 `RDT1` / `RD2|` 前缀分流；
  - 不影响现有 `status/ping/download/exec/elevate`。
  - _需求: 1, 2, 3_

- [x] 6. TransferServer 上传/下载状态机
  - `transfer_begin` 校验（权限、单任务、路径、大小、磁盘）→ `E_ACCEPTED{xfer,chunk}`；
  - 上传：worker 写 `.part`，按窗口 ACK；`transfer_end` 校验 size/SHA256 后重命名；
  - 下载：worker 预读，UI 按窗口发送，客户端 ACK 推进；`RDT1E` 结束；
  - 取消/超时/断开清理 `.part`；审计方向/文件名/大小/结果/耗时。
  - _需求: 1, 2, 3, 4_

- [x] 7. ShellRunner 白名单执行
  - `CreateProcessW` + 匿名管道 + Job 对象；固定工作目录 `%TEMP%`；
  - 30 s 超时终止；输出 16 KB 截断；OEM→UTF-8；退出码/耗时；
  - 不使用 cmd/PowerShell，不拼接任意命令行。
  - _需求: 5, 6_

- [x] 8. CommandServer 集成
  - 新指令分发：权限校验、`E_BUSY` 闸门（传输/执行互斥）、两段回执；
  - shell 输出 base64 放入 `data.output`，附 `exit_code/truncated/elapsed_ms`；
  - worker 完成后 `PostMessage(WM_APP+18)` 回 UI 发送。
  - _需求: 3, 4, 5, 6_

- [x] 9. 服务端 UI 状态反馈
  - 状态栏显示“传输中 xx%”“执行诊断命令”；
  - 不弹阻塞对话框；停止分享时中止传输并清理。
  - _需求: 8_

## 阶段 C：主控端

- [x] 10. TransferClient 与窗口泵
  - 上传/下载状态机、块发送/接收、ACK 窗口、进度/速率/取消；
  - 本地 `.part` 写入与完成校验；断开/取消清理。
  - _需求: 1, 2, 3_

- [x] 11. 传输对话框
  - “上传”：`GetOpenFileName` + 进度 + 取消；
  - “取回”：远程相对路径输入 + `GetSaveFileName` + 进度 + 取消；
  - 冲突按钮禁用，结果显示中文。
  - _需求: 7_

- [x] 12. 诊断命令对话框
  - 命令下拉（6 条）、ping 目标输入、运行、只读多行输出、退出码/耗时、截断提示。
  - _需求: 5, 7_

- [x] 13. 主控主窗口入口
  - 新增“文件传输”“诊断命令”按钮（2007/2008），仅观看且侧信道可用时启用；
  - 侧信道不可用时禁用并提示。
  - _需求: 7_

- [x] 14. CommandClient 扩展
  - 新指令超时（begin 10 s、end 15 s、shell 45 s）；
  - 进度/最终回执与取消接口；保持现有串行模型。
  - _需求: 1, 2, 5, 7_

## 阶段 D：测试与验收

> 2026-11-25 完成情况见 `docs/r3_acceptance_report.md`。18 的 Win7 三主题/高对比度沿用 R2 结论（R3 未在被控端新增控件），120 DPI 与 x86 WOW64 已实测；19 的清理待用户确认时机。
>
> 2026-11-25 补测（P1）：Win7 第二条命令（ping）、取回取消、断开清理（中继 detach 立即中止 + 10 s 超时兜底）、传输超时单测、x86 WOW64 双端配对/小文件、非控制者 `E_PERM`、诊断窗口退出码/耗时展示均已完成；详见验收报告第 8 节。
>
> 2026-11-25 补测（P2）：中文文件名、取回边界（空/超限）、侧信道不可用降级（`RDP_NO_CHANNEL`）、被控端状态栏截图、Win7 Aero/Basic/经典、宿主高对比度工具窗口均通过；Win7 高对比度切换卡在系统“请稍候”，沿用 R2 结论。详见验收报告第 9 节。

- [x] 15. 单元测试扩充
  - 传输状态机（假传输层）：成功/取消/SHA 不匹配/超时；
  - ShellRunner：输出截断、OEM 转换、超时终止（测试 helper 程序）；
  - 审计字段校验。
  - _需求: 1, 2, 3, 4, 5, 6_

- [x] 16. 宿主集成测试
  - 10 MB 上传/取回、SHA 一致、进度/取消；
  - 101 MB 拒绝、路径穿越拒绝、`E_BUSY`、断开清理；
  - 6 条命令抽测 2 条 + 超时。
  - _需求: 1, 2, 3, 4, 5, 6_

- [x] 17. Win7 x64 集成测试
  - 10 MB 双向、SHA 一致；
  - 2 条 shell 命令输出正确；
  - 非控制者 `E_PERM`、传输中 `E_BUSY`；
  - 防火墙放行后复测。
  - _需求: 9_

- [x] 18. 兼容与回归
  - Win7 Aero/Basic/经典、96/120 DPI、高对比度；
  - x86 WOW64 启动/配对/传输小文件；
  - R1 多人/控制权/容量、R2 下发/提权回归；四套单测全绿。
  - _需求: 9_

- [x] 19. 文档与收尾
  - 更新 README（R3 能力/限制）、`operateLog.md`、`docs/r3_acceptance_report.md`；
  - 清理测试脚本/临时文件（按用户确认的时机）。
  - _需求: 全部_
