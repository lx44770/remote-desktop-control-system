# 多人同连（R1）实施计划

> 依据：multi_viewer_requirements.md / multi_viewer_test_plan.md / multi_viewer_design.md
> 流程：先写失败测试 → 最小实现 → 回归；每阶段完成后跑对应测试。

- [ ] 1. 协议与公共层
  - [ ] 1.1 `common/protocol`：新增 `READY`、`ATTACH <key> <id>`、`MakeAttach`、`Message.viewer_id`
  - [ ] 1.2 `common/relay_session`：`RegisterServer`（等 `READY`）、`Attach`（等 `PAIR`）、`ReadLineIfAny`、`last_error_code`
  - [ ] 1.3 `common/config`：`kMaxViewers=4`、`kControlPollMs=1000`
  - [ ] 1.4 C++ 单元测试：UT-R1-020..024
  - _需求: 需求 1/4_

- [ ] 2. 中转 1:N（Go）
  - [ ] 2.1 数据结构：`servers map[key]*serverHub`、`pending map[key][]*peer`、`assigned`、`active`、`nextID`
  - [ ] 2.2 `REGISTER` 回 `READY` 并常驻；`CONNECT` 分配编号并推送 `VIEWER`；`ATTACH` 配对
  - [ ] 2.3 容量 `-max-viewers`（默认 4，1..16）与错误码 503/408/404
  - [ ] 2.4 控制连接断开清理、主控离开隔离、超时清理
  - [ ] 2.5 Go 单元测试：UT-R1-001..013（改造既有用例并新增）
  - _需求: 需求 1/3/4/5_

- [ ] 3. 被控端多会话
  - [ ] 3.1 `ServerController`：控制 worker（读 `VIEWER` 行）+ 每主控会话 worker（`ATTACH`→邀请→ACK→自连 RDP→泵）
  - [ ] 3.2 `Shared`：`pumps` 表、停止时统一回收、在线数统计
  - [ ] 3.3 邀请上限 `kMaxViewers`；邀请由 UI 一次创建、多会话共用
  - _需求: 需求 1/3_

- [ ] 4. 控制权仲裁与 UI
  - [ ] 4.1 `SharingSession`：`UpdateControlLevels`（首位出席者可控）、`attendee_count()`、`has_controller()`
  - [ ] 4.2 出席者加入/离开/权限请求触发重算；取消授权全部降级
  - [ ] 4.3 状态栏：`已连接 N 位主控，控制权：第 1 位主控 / 仅观看`；说明面板补一行
  - _需求: 需求 2_

- [ ] 5. 主控端
  - [ ] 5.1 错误码映射：503 SERVER_FULL / 408 ATTACH_TIMEOUT / 404 NO_PEER
  - _需求: 需求 4_

- [ ] 6. 测试与验收
  - [ ] 6.1 四套 C++ 单测 + Go 单测全绿
  - [ ] 6.2 本机多进程集成：IT-R1-001..012
  - [ ] 6.3 跨机 Win7 与兼容回归：IT-R1-020..021、CP-R1-001..003
  - [ ] 6.4 稳定性与负向：ST-R1-001..003、SEC-R1-001..005
  - _需求: 全部_

- [ ] 7. 文档与收尾
  - [ ] 7.1 更新 README（支持多主控、参数、限制）
  - [ ] 7.2 验收记录写入 docs/acceptance_report.md（新增 R1 章节）
  - [ ] 7.3 清理测试环境与临时文件
  - _需求: 全部_
