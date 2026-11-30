# R5 技术设计（备份上传 + 双屏查看）

> 需求见 `r5_requirements.md`。复用 R2 侧信道（`RDPCTL` + `RD2` JSON）、R3 传输（`RDT1`）、R4 worker 队列与工具窗口。

## 1. 架构与模块

```
Client（主控）
  工具窗口新增“备份上传”“显示器”区
    ├─ 选择保存目录 / 开始备份 → CommandClient(backup_prepare)
    ├─ 备份包下载（TransferClient）→ 校验 SHA → 保存
    └─ 显示器下拉/刷新 → CommandClient(monitor_list) → ViewerHost 聚焦
Server（被控）
  CommandServer（控制器校验、E_BUSY、审计）
    ├─ BackupManager：扫描目录 → zip store → rdp_transfer\backup_<ts>\<name>.rdbak
    └─ monitor_list：EnumDisplayMonitors 返回虚拟桌面与各显示器矩形
common/
  backup_archive.*：系统目录校验、递归收集、zip store 写入
  monitor_info.*：显示器枚举与字符串编解码
```

新增文件：

| 文件 | 职责 |
| :-- | :-- |
| `common/backup_archive.h/.cpp` | 路径校验（系统目录/盘符根拒绝）、递归收集（跳过 reparse）、上限检查、最小 zip（store）写入、大小估算 |
| `common/monitor_info.h/.cpp` | `EnumDisplayMonitors` 枚举 + 编码/解析（虚拟桌面矩形与显示器列表） |
| `server/backup.h/.cpp` | 备份编排：清理 24 h 旧目录、`.part` 写入 → 重命名、SHA256、失败项汇总 |

## 2. 协议扩展

| 指令 | 参数 | 成功回执 data |
| :-- | :-- | :-- |
| `backup_prepare` | `path`（UTF-8 绝对目录） | `bundle`（`backup_<ts>/<name>.rdbak`）、`size`、`sha256`、`files`、`partial`（`;` 分隔失败文件名）、`dir_name`、`elapsed_ms` |
| `monitor_list` | 无 | `virtual`（`x,y,w,h`）、`monitors`（`idx,x,y,w,h,primary,device;...`） |

- 错误码：`E_ARG`（系统目录/根目录/参数非法）、`E_NOTFOUND`、`E_TOOBIG`、`E_IO`；部分文件失败时 `ok=true`、`code=E_PARTIAL`。
- `monitor_list` 轻量，UI 线程直接处理；`backup_prepare` 走 worker（`E_ACCEPTED` + 最终回执）。
- `backup_prepare` 与传输/快照/下载/执行/诊断命令互斥（复用 `transfer_busy_` 与 `processing_`）。
- 回执字段因 JSON 层无数组，使用分号分隔字符串。

## 3. 备份打包

1. **路径校验**（`common/backup_archive`）：
   - 仅接受绝对目录；`GetFullPathNameW` + 去尾斜杠规范化；
   - 拒绝：盘符根（`C:\`）、`%SystemRoot%`、`%ProgramFiles%`、`%ProgramFiles(x86)%`、`%ProgramData%`（含子目录）；
   - 目录必须存在（`E_NOTFOUND`）。
2. **递归收集**：`FindFirstFileW`；跳过 reparse point（`FILE_ATTRIBUTE_REPARSE_POINT`）；相对路径统一 `/`；拒绝包含 `..` 段的相对路径；单文件 >100 MB、累计 >98 MB（预留 zip 头开销）、文件数 >5000 → `E_TOOBIG`。
3. **zip store 写入器**：无压缩（method 0），文件名 UTF-8（通用标志 bit 11），DOS 时间，CRC32；local header + central directory + EOCD；不写目录条目。写入临时 `.part`，完成后重命名。
4. **结果**：`files` 为实际打包数；读取失败的文件追加到 `partial`；全部失败 → `E_IO`；`sha256` 对最终 rdpkg 计算。
5. **清理**：生成前删除 `rdp_transfer\backup_*` 中超过 24 h 的目录（复用 R4 递归删除逻辑）。

## 4. 主控保存

1. 工具窗口“备份上传”区：被控目录输入框（默认 `%USERPROFILE%\Documents`）、`选择保存目录…`、`开始备份`、`取消`、状态标签。
2. 收到 `backup_prepare` 回执后用 `TransferClient::StartDownload` 下载到 `%TEMP%\rdp_backup_<ts>\<name>.rdbak`；校验 SHA256。
3. 保存到用户目录：同名文件自动追加 `_1` 后缀（不覆盖、不弹窗），状态显示最终路径；失败删除临时文件并提示。
4. 复用 `backup_pending` 状态（与 `snapshot_pending` 互斥），TransferClient 完成回调分流处理。
5. 不自动解压；提示“可用资源管理器解压”。

## 5. 双屏

1. **枚举**（被控端）：`EnumDisplayMonitors` + `GetMonitorInfoW`，输出顺序按枚举序；`virtual` 取 `SM_XVIRTUALSCREEN/SM_YVIRTUALSCREEN/SM_CXVIRTUALSCREEN/SM_CYVIRTUALSCREEN`；设备名去掉 `\\.\` 前缀。
2. **主控 UI**：工具窗口新增“显示器：”下拉 + `刷新` + 状态；切换选择时调用 `ViewerHost::SetFocusMonitor`。
3. **ViewerHost::SetFocusMonitor(host, virtualDesktop, monitor)**：
   - 整屏：`scale = min(hostW/vdW, hostH/vdH)`；
   - 聚焦：`scale = min(hostW/monW, hostH/monH)`；控件尺寸 = `vdW*scale × vdH*scale`，位置 = `host.left - mon.left*scale, host.top - mon.top*scale`（相对父客户区）；
   - 父窗口裁剪子窗口，仅显示目标显示器；键鼠坐标由 ActiveX 按控件客户区映射，裁剪后点击位置仍对应目标显示器。
   - 回退：若控件缩放/偏移无效或分享帧缓冲仅主显示器，则恢复整屏缩放并在状态栏提示“当前为整屏查看（聚焦能力受限）”。
4. **恢复**：窗口尺寸变化、断开、切换回“全部”时调用 `SetBounds` 恢复整屏。

## 6. UI 布局与控件

工具窗口高度 780 → 900（DPI 缩放），新增两行：

```
备份上传
 [被控目录..................] [选择保存目录…] [开始备份] [取消]
 状态：空闲 / 打包中 / 回传中 / 已保存到 C:\...
显示器
 [显示器 1 · 1920×1080 · 主屏 ▼] [刷新]   状态：1 个显示器
```

- 控件：1011 备份目录编辑框、1012 备份状态、1013 显示器下拉、1014 显示器状态；
- 按钮：3011 选择保存目录、3012 开始备份、3013 取消备份、3014 刷新显示器；
- 忙碌时禁用冲突按钮；高对比度/DPI 沿用现有控件与自绘按钮。

## 7. 线程与状态

- `backup_prepare` 在 CommandServer worker 执行；`CurrentActivity` 显示“备份打包中…”，被控状态栏同步。
- 主控下载复用 TransferClient（单任务串行），与快照下载共用 pending 分流。
- `monitor_list` 在 UI 线程即时回执（无阻塞）。

## 8. 安全

- 仅当前控制者；备份源限制（系统关键目录/盘符根拒绝）；不跟随 reparse；相对路径拒绝越界。
- 审计：`backup`（目录名、文件数、大小、结果、耗时），不记录完整路径与文件名清单；`monitor_list` 不审计。
- 主控保存目标由用户选择；同名不覆盖；zip 内路径白名单校验（禁止绝对路径/`..`/盘符/ADS）。
- 备份包保留 24 h，失败/取消删除 `.part` 与半成品目录。

## 9. 测试策略

- 单测：系统目录/盘符根拒绝；reparse 跳过（创建 junction）；上限（100 MB+1、5001 文件）；zip store 由自写解析器校验（中央目录、CRC、UTF-8 文件名），并用系统解压抽测；显示器编码/解析往返。
- 宿主 e2e：`%TEMP%` 测试目录（含中文名、子目录、空文件）→ 打包 → 回传 → 保存并解压；单显示器列表 1 项。
- Win7 x64：目录备份/回传/保存；VM 配置双显示器后列表 2 项并切换（或回退整屏）。
- 兼容：125% DPI、高对比度新增区、x86 四套单测；R1–R4 回归。

## 10. 风险与对策

| 风险 | 对策 |
| :-- | :-- |
| 手写 zip 兼容性 | store 模式 + 系统资源管理器解压验证 + 单测解析 |
| 大目录扫描慢 | 上限 5000 文件/98 MB；worker 执行；状态提示 |
| 文件被占用/权限不足 | 跳过并计入 `partial`；全部失败 `E_IO` |
| Viewer 聚焦不可行 | 已确认回退“整屏缩放 + 提示” |
| 备份与传输/快照并发 | 复用 `E_BUSY` 互斥 |
| 中文文件名乱码 | zip UTF-8 标志；路径统一 `/` |

## 11. 设计偏差（需确认）

1. 备份包上限按已确认 100 MB/5000 文件；因 zip 头开销，总量预检按 98 MB。
2. 双屏聚焦若底层不支持，按已确认口径回退为整屏缩放并提示。
3. 主控同名文件自动追加 `_1` 而非弹窗覆盖确认（减少交互）。
4. `monitor_list` 用分号字符串编码（JSON 层无数组）。
