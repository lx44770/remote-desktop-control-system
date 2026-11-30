# R2（可运维版）实施计划

> 依据 [R2 技术设计](r2_design.md) 与 [R2 验收测试用例](r2_test_plan.md)。按顺序执行，POC 未通过不得进入编码。

- [x] 1. 虚拟通道 POC（门禁）
  - [x] 1.1 服务端 `SharingSession` 创建 `RDPCTL`，Attendee 加入时 `SetAccess`
  - [x] 1.2 主控端 `ViewerHost` 创建同名通道并订阅 `_IRDPSessionEvents`
  - [x] 1.3 双向单帧收发与 attendee id 校验（Win7 x64 + 宿主）
  - [x] 1.4 800 字符分帧与 8 KB 分片复测（legacy 通道）
  - [x] 1.5 非控制者 `E_PERM` 通道验证
  - _需求: 需求 1.1–1.3、5.1_

- [x] 2. 公共层与单元测试
  - [x] 2.1 `common/json`：最小 JSON（对象/字符串/数字/布尔/null，无数组）
  - [x] 2.2 `common/channel_codec`：base64、`RD2` 分帧、重组器
  - [x] 2.3 `common/crypto`：SHA256（BCrypt）、DPAPI（CryptProtectData）
  - [x] 2.4 `common/command`：请求/回执构造与校验、错误码
  - [x] 2.5 `common/app_config`：INI、配置目录、损坏处理
  - [x] 2.6 `common/autostart`：Run 值格式化/读写
  - [x] 2.7 单元测试 UT-R2-001..021 并入 `tests.exe`
  - _需求: 需求 1.4、2.2、3.2、3.6、5.3_

- [x] 3. 服务端侧信道与指令
  - [x] 3.1 通道帧 → UI 线程 → 分帧重组 → JSON 解析
  - [x] 3.2 控制者校验与 `E_PERM`
  - [x] 3.3 `status` / `ping` 即时回执
  - [x] 3.4 `download` / `exec` 队列、`E_ACCEPTED` 两段回执、`E_BUSY`
  - [x] 3.5 `elevate` 触发与 `E_ELEVATING`
  - _需求: 需求 1.2–1.5、2.4、2.6_

- [x] 4. 下载、校验与执行
  - [x] 4.1 WinHTTP 下载（HTTP/HTTPS、代理、重定向、60 s、100 MB）
  - [x] 4.2 SHA256 校验与失败清理、`.verified.ini`
  - [x] 4.3 工具目录路径白名单、文件名清洗
  - [x] 4.4 `CreateProcessW` 执行与 pid 返回
  - [x] 4.5 审计日志（不含密钥/完整 URL）
  - _需求: 需求 2.1–2.6_

- [x] 5. 主控端工具面板
  - [x] 5.1 `CommandClient`：发送串行、超时、进度/结果分发
  - [x] 5.2 UI：URL/SHA256 输入、下发/运行/诊断/提权按钮、结果文本
  - [x] 5.3 侧信道不可用/断开/提权重启提示
  - [x] 5.4 配置预填与保存（client.ini）
  - _需求: 需求 1.6、2.3、3.5、4.5_

- [x] 6. 常驻与配置
  - [x] 6.1 服务端配置加载/保存、字段预填
  - [x] 6.2 “登录时自动启动”勾选 + HKCU Run
  - [x] 6.3 `--autostart` 自动分享
  - [x] 6.4 配置缺失/损坏/DPAPI 失败提示
  - _需求: 需求 3.1–3.6_

- [x] 7. 提权重连
  - [x] 7.1 本地“以管理员身份重启”按钮与确认
  - [x] 7.2 `ShellExecuteExW(runas, --reconnect)` 提权线程
  - [x] 7.3 成功停分享退出；取消保持低权并提示
  - [x] 7.4 `--reconnect` 自动分享 + 409 重试 500 ms×30
  - [x] 7.5 主控端断开提示与手动重连
  - _需求: 需求 4.1–4.6_

- [x] 8. 构建、验收与回归
  - [x] 8.1 x64/x86 × Debug/Release 构建，四套 `tests.exe` 全绿
  - [x] 8.2 Win7 x64 集成：status、download、exec、两主控 E_PERM、--autostart、远程/本地提权取消
  - [x] 8.3 安全负向：错误 SHA、路径白名单、非控制者、DPAPI 无明文；兼容项见验收报告
  - [x] 8.4 R1 回归：多主控、断线重连、输入门控路径未改动；四套单测全绿
  - [x] 8.5 更新 README、验收报告、任务状态并清理测试环境
  - _说明: 真实 UAC 批准需现场用户点击，已用测试钩子验证流程；HTTPS/PE 见验收报告_
  - _需求: 需求 5.1–5.5_
