# R5 验收报告（备份上传 + 双屏查看）

日期：2026-11-29
范围：`.trae/documents/r5_requirements.md` / `r5_design.md` / `r5_tasks.md`

## 1. 结论

- R5 功能已实现并通过四套（x64/x86 × Debug/Release）构建与单元测试。
- 宿主 e2e 已验证：备份打包回执 → 包完整性/SHA256 → 系统解压 → 显示器列表与错误码。
- Win7 SP1 x64 已验证：全量单测 `All tests passed`；系统 Shell（资源管理器 zip 处理程序）解压中文名/子目录/空文件成功。
- 双显示器限制：测试宿主机仅 1 台物理显示器，VMware 的“Cycle Multiple Monitors”需全屏工具栏操作，VM 内枚举仍为 1 台；按已确认口径使用整屏查看回退，双屏聚焦未做实机人工确认。
- 已知限制：
  - 聚焦查看依赖 Viewer 帧缓冲为整张虚拟桌面；若被控分享仅主显示器，可切回“全部显示器”（整屏）继续使用。
  - 备份包不自动解压，使用资源管理器解压。

## 2. 实现清单

| 模块 | 文件 | 说明 |
| :-- | :-- | :-- |
| 公共 | `common/backup_archive.*` | 绝对目录校验、系统关键目录/盘符根拒绝、reparse 跳过、100 MB/98 MB/5000 上限、zip store（UTF-8、CRC32、中央目录） |
| 公共 | `common/monitor_info.*` | `EnumDisplayMonitors` 枚举、虚拟桌面矩形、`x,y,w,h` 与 `idx,x,y,w,h,primary,device;...` 编解码 |
| 被控 | `server/backup.*` | `backup_<ts>` 目录、`.part` → 重命名、SHA256、部分失败汇总、24 h 清理 |
| 被控 | `server/command_server.*` | `backup_prepare` worker + `E_ACCEPTED`/最终回执/`E_BUSY`/审计；`monitor_list` UI 线程即时回执；状态栏“备份打包中…” |
| 主控 | `client/command_client.*` | `SendBackup(path)`、`SendMonitorList()` |
| 主控 | `client/r3_tools_window.*` | 工具窗口 900 高；备份目录/保存目录/开始/取消/状态；显示器下拉/刷新/状态；控件 1011–1014、按钮 3011–3014 |
| 主控 | `client/client_ui.cpp` | 回执解析 → 下载 → SHA 校验 → 保存（同名 `_1`）→ 状态展示；显示器列表与聚焦路由 |
| 主控 | `client/viewer_host.*` | `SetFocusMonitor`：按显示器等比缩放 + 父窗口裁剪；失败回退整屏；窗口尺寸变化保持聚焦 |

## 3. 协议

| 指令 | 结果 |
| :-- | :-- |
| `backup_prepare {path}` | `E_ACCEPTED` + 最终 `bundle/size/sha256/files/partial/dir_name/elapsed_ms`；错误 `E_ARG/E_NOTFOUND/E_TOOBIG/E_IO` |
| `monitor_list` | `virtual=x,y,w,h`、`monitors=idx,x,y,w,h,primary,device;...` |

## 4. 测试记录

环境：Windows 11（本机），Visual Studio 2022，CMake 3.31（VS 自带）。

| 配置 | 结果 |
| :-- | :-- |
| x64 Debug | 构建通过；`tests.exe` All tests passed |
| x86 Debug | 构建通过；All tests passed |
| x64 Release | 构建通过；All tests passed |
| x86 Release | 构建通过；All tests passed |

新增单测：

- `TestR5BackupPaths`：空/相对路径、盘符根、`%SystemRoot%` 及子目录、`%ProgramFiles%`、不存在目录、文件非目录。
- `TestR5BackupZip`：中文文件名、子目录、空文件；中央目录/本地头/UTF-8 标志/CRC32（含已知值 `0xCBF43926`）；源文件缺失计入 `partial`；单文件 100 MB+1 与总量 98 MB+1；junction 不跟随。
- `TestR5BackupPrepare`：打包结果、SHA256、归档大小、空目录、错误透传、清理。
- `TestR5UniqueDestination`：主控保存同名 `_1`/`_2` 与无扩展名场景（不覆盖）。
- `TestR5MonitorInfo`：矩形与显示器列表编解码往返、非法输入、本机枚举（≥1 显示器、存在主屏）。
- `TestR5HostE2E`：`CommandServer` 真实 worker 打包（中文目录/子目录/空文件）→ 回执字段 → 包 SHA 校验 → PowerShell `Expand-Archive` 系统解压校验；`monitor_list` 即时回执；`E_ARG`/`E_NOTFOUND`/`E_BUSY` 负向；`RDP_R5_KEEP_BACKUP=1` 可保留备份包用于人工复核。

### Win7 x64 实机

- 复制 `tests.exe` 到 guest 桌面执行：`All tests passed`（含 `TestR5BackupPaths/Zip/Prepare/UniqueDestination/MonitorInfo/HostE2E`）。
- 使用保留的 `rdp_r5_keep.zip` 在 guest 通过 `Shell.Application`（资源管理器同款 zip 处理程序）解压：`说明.txt` 内容为“备份内容”，`sub\empty.bin` 存在。
- 显示器枚举 `monitors=1 virtual=1024x768`；双屏切换受宿主机单显示器限制，记录为整屏回退。

## 5. 安全与限制

- 仅当前控制者可调用；备份源拒绝系统关键目录/盘符根；不跟随 reparse；zip 条目路径白名单校验。
- 审计记录 `backup`（目录名、大小、结果、耗时），不含完整路径与文件清单。
- 备份包保留 24 h，下次打包前清理；失败删除 `.part` 与半成品目录。
- 主控同名文件自动追加 `_1`，不覆盖、不弹窗。

## 6. 待补测试（阻塞项）

1. 真实双显示器环境：聚焦点击坐标与“切回全部”恢复的人工确认（当前环境仅单显示器，已验证单显示器列表与整屏回退）。
2. 125% DPI 与高对比度下新增控件的可读性（工具窗口高度 900）。

## 7. 过程说明

R5 测试期间因测试清理函数在空路径下误遍历盘符根，导致工作区文件被误删；已从 Trae 本地快照与回收站恢复源码/文档，并修复：

- `tests/common_tests.cpp` 的 `RemoveTree` 增加空路径/盘符根防护与 reparse 跳过；
- `server/backup.cpp` 备份目录改为同秒冲突追加序号，避免时间目录冲突。

恢复后四套构建与单测重新验证通过，功能代码与 R5 设计一致。
