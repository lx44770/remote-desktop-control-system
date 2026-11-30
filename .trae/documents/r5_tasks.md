# R5 实施计划（备份上传 + 双屏查看）

> 范围见 `r5_requirements.md`，设计见 `r5_design.md`（已确认 4 项偏差：98 MB 预检、同名 `_1`、聚焦回退整屏、分号编码）。

## 阶段 A：公共层

- [x] 1. 备份归档
  - `common/backup_archive.h/.cpp`：系统关键目录/盘符根拒绝、递归收集（跳过 reparse）、单文件 100 MB / 总量 98 MB / 5000 文件上限、zip store 写入（UTF-8、CRC32、中央目录）、大小估算；
  - `_需求: 1.1/1.2/1.3/3.1/3.2_`

- [x] 2. 显示器信息
  - `common/monitor_info.h/.cpp`：`EnumDisplayMonitors` 枚举、虚拟桌面矩形、`x,y,w,h` 与 `idx,x,y,w,h,primary,device;...` 编解码；
  - `_需求: 4.1_`

- [x] 3. 指令与构建
  - `common/command.*` 注册 `backup_prepare`/`monitor_list`；加入 CMake；
  - `_需求: 1.3/4.1_`

## 阶段 B：服务端

- [x] 4. BackupManager
  - `server/backup.h/.cpp`：清理 24 h 旧 `backup_*`、生成 `.part` → 重命名、SHA256、失败项汇总；
  - `_需求: 1.3/1.4/1.5/3.4_`

- [x] 5. CommandServer 集成
  - `backup_prepare`：worker 执行、`E_ACCEPTED` + 最终回执、`E_BUSY`、审计 `backup`；
  - `monitor_list`：UI 线程即时回执；
  - `_需求: 1.1/1.4/3.3/4.1_`

- [x] 6. 被控状态栏
  - worker 活动显示“备份打包中…”，与快照状态一致；
  - `_需求: 1.4_`

## 阶段 C：主控端

- [x] 7. 工具窗口新增区
  - 高度 780→900；备份目录/保存目录/开始/取消/状态；显示器下拉/刷新/状态；控件 1011–1014、按钮 3011–3014；
  - `_需求: 2.1/4.2/5.2_`

- [x] 8. 备份流程
  - 回执解析 → TransferClient 下载 → SHA 校验 → 保存到用户目录（同名 `_1`）→ 状态/审计展示；
  - `_需求: 2.1–2.5_`

- [x] 9. 显示器列表与聚焦
  - `ViewerHost::SetFocusMonitor`（整屏/聚焦/回退）；窗口尺寸变化恢复；
  - `_需求: 4.2–4.5_`

- [x] 10. CommandClient 扩展
  - `SendBackup(path)`、`SendMonitorList()`；
  - `_需求: 1.3/4.1_`

## 阶段 D：测试与收尾

- [x] 11. 单测
  - zip 解析（中央目录/CRC/UTF-8）、系统目录与根目录拒绝、reparse 跳过、上限、显示器编解码往返；
  - `_需求: 1.1–1.5/4.1_`

- [x] 12. 宿主 e2e
  - `%TEMP%` 中文目录（子目录/空文件）备份 → 回传 → 保存 → 系统解压校验；单显示器列表 1 项；负向 `E_ARG`/`E_NOTFOUND`/`E_BUSY`；
  - `_需求: 1.2/2.2/2.4/4.1_`

- [x] 13. Win7 x64
  - 备份往返与中文文件名；VM 双显示器切换（或回退整屏并记录）；
  - 结论：Win7 全量单测通过；Shell 解压中文名/子目录/空文件通过；宿主机单显示器，双屏枚举为 1，按整屏回退记录；
  - `_需求: 5.1_`

- [x] 14. 兼容与回归
  - 125% DPI、高对比度新增区；x86 构建/单测；R1–R4 抽测；四套单测全绿；
  - `_需求: 5.2/5.3_`

- [x] 15. 文档与收尾
  - README、`operateLog.md`、`docs/r5_acceptance_report.md`；更新本文件；清理临时文件（按用户确认时机）；
  - `_需求: 全部_`
