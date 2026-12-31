# Phase 2 施工日志

> 承接 Phase 1 闭环（见 [phase1-施工日志.md](phase1-施工日志.md)）。
> 架构红线不变：`core/` 零 Qt、每会话独占 `SessionThread`、统一非阻塞事件环、`RemoteFsModel` 仅承载 `Qt6::Core` 与 `rawName` 原始字节保真、`SessionController` 严格落实 P0 逆序释放。

---

## 1. T2.1 左右双栏文件视图与常驻站点侧栏（2026-12-29）

### 1.1 交付清单

| 模块 | 文件 | 说明 |
|---|---|---|
| 书签持久化 | `src/core/profile/profile_store.{hpp,cpp}` | 新增 `RemoteBookmark`、`remote_bookmarks` 表（`CREATE TABLE IF NOT EXISTS`，兼容既有 `profiles.db`）、`addBookmark` / `listBookmarks` / `removeBookmarkById`；删除站点配置时同步清理对应书签。 |
| 常驻站点侧栏 | `src/ui/site_sidebar.{hpp,cpp}` | `QTreeWidget` 分组展示「已保存站点」「常用书签」「SSH Config」；支持双击直连站点/SSH 主机、双击书签跳转远端目录；右键支持连接、编辑、设/取消启动自动连接、删除、刷新；顶栏 `+`/刷新/`«` 折叠按钮。 |
| 本地文件面板 | `src/ui/local_file_panel.{hpp,cpp}` | 路径栏（上一级 / 可编辑回车跳转 / 刷新 / 桌面·下载·主目录快捷按钮）+ `QFileSystemModel` + `LocalDropTreeView`；原生拖出 `file://` URLs，支持拖入自定义 MIME `application/x-sshfm-remote-items` 触发下载到当前本地目录。 |
| 主窗口三栏布局 | `src/ui/main_window.{hpp,cpp}` | `QSplitter` 水平三栏（可折叠站点栏 220px \| 本地面板 440px \| 远端面板 620px，默认窗口 1280×720，`childrenCollapsible=false`）；保留原有 `RemoteFsModel` → `RemoteFsProxyModel` → `QTreeView` 管线与 `SessionController` 生命周期不变。 |
| 双向拖拽与快捷键 | `src/ui/main_window.cpp` | 远端视图升级 `startDrag()`：打包 `rawName` 与 `remotePath` 的 Base64 JSON 负载（无损原始字节）；本地拖入/外部资源管理器拖入统一走 `handleDroppedUrls()`。快捷键：`Ctrl+B` 切换站点栏、`Ctrl+U` 上传（焦点在本地面板且有选中项时直传）、`Ctrl+D` 下载到左栏当前目录、`Ctrl+Shift+D` 弹窗选择保存位置。 |
| 常用书签菜单 | `src/ui/main_window.cpp` | 远端右键菜单新增「加入常用书签...(&K)」及「常用书签」子菜单一键跳转；加入后自动刷新左侧 `SiteSidebar`。 |
| 连接框预选复用 | `src/ui/dialogs/connect_dialog.{hpp,cpp}` | 新增 `selectedProfileName()` / `selectProfile()` / `selectSshHost()`，侧栏右键「编辑...」直接定位到对应配置或主机。 |
| Qt 回归测试 | `tests/qt/test_main_window.cpp` | 新增 `main_window_t21_dual_pane_layout_and_sidebar`（三栏 `QSplitter`、侧栏折叠/展开、双栏拖拽能力标志）与 `main_window_t21_actions_and_bookmarks`（`下载到左栏`/`加入书签` 启用态与书签 CRUD 侧栏同步）。 |
| 构建清单 | `src/ui/CMakeLists.txt` | 注册 `local_file_panel.{hpp,cpp}`、`site_sidebar.{hpp,cpp}`。 |

### 1.2 架构红线核查

- `core/` 零 Qt：`RemoteBookmark` 与 SQLite 持久化完全位于 `src/core/profile/`，未引入任何 Qt 头文件或链接。
- `RemoteFsModel` 未改动：远端拖拽载荷在视图层 `DropTreeView::startDrag()` + `MainWindow::buildSelectedRemoteDragPayload()` 构造，直接读取 `RawNameRole` 并做 Base64 编码，无损保真原始字节名。
- `SessionController` 未改动：侧栏双击直连、自动连接与右键编辑均复用既有 `connectToHost()` / `disconnectSession()` / `connectGeneration_` 取消与 `ProxyTunnel` 逆序释放链路。
- 依赖增量：仅使用既有 `Qt6Core` / `Qt6Gui` / `Qt6Widgets`（`QSplitter`、`QFileSystemModel`、`QTreeWidget`、`QJson*`、`QDrag`、`QDesktopServices`），无需新增 Qt 模块部署。

### 1.3 构建、同步与验证

- **构建**：`powershell -File tools\build.ps1 -NoSmoke` → CMake 自动重配并编译 **`BUILD OK`**，`/W4` **零告警**（含 `ssh-gui-fm.exe` 与 `sshfm-qt-model-tests.exe` 均编译链接成功）。
- **产物同步**：已将最新 `ssh-gui-fm.exe`（`839,680 B`，`2026-12-29 23:56:15`，SHA-256 `82E41162682797F3B6508F187C482A25DE38C32960BD3C541B112AE6C341AB4C`）同步至：
  - `<REPO_ROOT>\dist\ssh-gui-fm.exe`
  - `<RELEASE_DIR>\ssh-gui-fm.exe`
- **冒烟验证**：桌面 `<RELEASE_DIR>\ssh-gui-fm.exe`（`SSH_GUI_FM_SMOKE=1`）→ **`exit 0`**。
- **已知环境说明（未改动 ACL）**：`<REPO_ROOT>\` 目录仍带有此前工具留下的 `Mandatory Label\Low Mandatory Level:(OI)(CI)(NW)` 标签，故 `build\` 下 `ctest`（含 `sshfm-qt-model-tests.exe`）仍受 `0xC0000142` 环境拦截；待用户在本机清理 `sshManager\` 目录标签后可一键复跑 `ctest` 验收 T2.1 新增两条 Qt 用例。

### 1.4 实机回归修复：下载后左栏缓存显示 `0 字节`（2026-12-29 深夜）

- **根因**：
  1. `downloadFile()` 以 `std::ios::trunc` 先创建 0 字节文件，Windows 下 `QFileSystemModel` watcher 立即缓存为 `0 字节 / Empty document`，随后快速写完关闭易漏更新；
  2. 原 `LocalFilePanel::refresh()` 对相同路径调用 `setRootPath(currentPath_)` 在 Qt 中为空操作，不会清缓存重新 `stat`；
  3. `MainWindow::startDownloadFile()` / `startDownloadDirectory()` 完成后未自动刷新左栏。
- **修复**：
  - `src/ui/local_file_panel.cpp`：`refresh()` 重建 `QFileSystemModel` 实例并保留排序与列宽（旧模型经 `deleteLater()` 释放），确保强制重新扫描磁盘真实大小与类型；默认收窄 `Type/Size/Date Modified` 列宽（100/85/130）留给文件名。
  - `src/ui/main_window.cpp`：单文件/目录下载成功回调自动调用 `localPanel_->refresh()`。
- **验证与同步**：`tools/build.ps1 -NoSmoke` **`BUILD OK`**（`/W4` 零告警）；已同步最新 `ssh-gui-fm.exe`（`841,216 B`，SHA-256 `7E286A15A09974D67937019161D97DC8CE9D06D01B38291DBF21A12ADAE1E3AC`）至 `dist\` 与 `<RELEASE_DIR>\`；桌面发布版冒烟 **`exit 0`**。

### 1.5 实机回归修复：左右栏语言与大小/日期格式统一（2026-12-30）

- **问题**：左栏 `QFileSystemModel` 默认输出英文表头（`Name/Size/Type/Date Modified`）、英文类型与 IEC 单位（`字节/KiB/MiB`），日期格式 `yyyy/M/d H:mm`，与右栏 `RemoteFsModel` 不一致。
- **修复**（`src/ui/local_file_panel.cpp`）：新增 `LocalizedFileSystemModel` 子类：
  - 表头统一：`名称 / 大小 / 类型 / 修改时间`；
  - 大小统一：目录显示 `-`，文件复用 `RemoteFsModel::formatSize()`（1024 进制，`B / KB / MB / GB / TB`，1 位小数，右对齐）；
  - 类型统一：`文件夹 / 文件 / <EXT> 文件`；
  - 修改时间统一：`yyyy-MM-dd hh:mm`（右对齐）；
  - 列宽修正：大小 `80` / 类型 `90` / 修改时间 `140`（名称自适应拉伸）。
- **验证与同步**：`tools/build.ps1 -NoSmoke` **`BUILD OK`**（`/W4` 零告警）；已同步最新 `ssh-gui-fm.exe`（`843,776 B`，SHA-256 `B9C254B7230C357201665FAE027A910579C6A02897123B084D5347C6E890847C`）至 `dist\` 与 `<RELEASE_DIR>\`；桌面发布版冒烟 **`exit 0`**。

---

## 2. T2.5 高性能异步滑窗传输流水线（2026-12-30）

### 2.1 交付清单

| 模块 | 文件 | 说明 |
|---|---|---|
| AIO 滑窗传输器 | `src/core/sftp/sftp_pipeline.{hpp,cpp}` | 新增 `PipelineOptions`（默认在飞窗口 `12`，钳制 `[1, 64]`；动态块大小 `[32KB, 1MB]`，初始 `256KB`）、`IAioFileChannel` 纯虚接缝、`SftpAioChannel`（封装 `libssh 0.12.2` `sftp_aio_begin_read` / `sftp_aio_wait_read` / `sftp_aio_begin_write` / `sftp_aio_wait_write` / `sftp_aio_free` 与 `sftp_limits`）。 |
| 流水线与同步回退 | `src/core/sftp/sftp_pipeline.cpp` | 实现 `pipelineDownloadFile` / `pipelineUploadFile` / `pipelineDownloadDirectory` / `pipelineUploadDirectory`：复用 `waitAioWithRetry` + `ctx.yieldToEventLoop()` 让 `Control` 队列操作随时插队；内置 `std::map` 乱序完成重排缓冲；取消/错误时在 `sftp_close` 前经 `abortRequest` 释放全部在飞 `sftp_aio` 句柄（下载同步清理本地半成品）；不支持 AIO 时无缝回退至原有 `IFileChannel` 同步传输路径。 |
| 队列重试与信号 | `src/ui/transfer_queue_panel.{hpp,cpp}` | 新增「重试」按钮（仅 `Failed` / `Cancelled` 可见启用）与 `retryRequested(int jobId)` / `jobRemoved(int jobId)` 信号。 |
| 并发受控调度与统计 | `src/ui/main_window.{hpp,cpp}` | 切换上传/下载（含目录）至 `SftpAioChannel` + `pipeline*`（附 `SftpDataChannel` 同步回退）；保存 `TransferJobSpec` 支持失败/取消按原源路径与目标路径重新入队重试；引入 `kMaxConcurrentTransfers = 2` 并发受控调度队列（`排队中` → `传输中` → 终态，断开自动清空）；目录传输完成输出汇总（文件数/目录数/跳过软链数/总字节）并自动刷新目标面板（上传刷远端、下载刷左栏）。 |
| 单元测试 | `tests/core/test_sftp_pipeline.cpp` | 新增 6 用例：滑窗边界（`1/8/16`、0 字节、小于单块、非整块）、乱序回收重排 + `kAioAgain` 重试、上传并发 + 动态块放大与服务端上限钳制、中途取消句柄回收与半成品清理、同步回退、`Control` 任务在 `Normal` 传输等待 `SSH_AGAIN` 期间实时插队。 |
| 构建清单 | `src/core/CMakeLists.txt`、`tests/CMakeLists.txt` | 注册 `sftp/sftp_pipeline.cpp` 与 `core/test_sftp_pipeline.cpp`。 |

### 2.2 架构红线核查

- `core/` 零 Qt：`sftp_pipeline.{hpp,cpp}` 仅依赖 `libssh` 与 STL。
- 统一非阻塞事件循环：异步等待期间复用 `waitAioWithRetry` + `ctx.yieldToEventLoop()`（`dopoll` + Control burst），`Control` 元数据操作可在高延迟传输期间随时插队。
- 同步路径保留：`src/core/sftp/transfer.{hpp,cpp}` 与 `IFileChannel` 完整保留作为兼容回退与单测基线。

### 2.3 构建、同步与验证

- **构建**：`powershell -File tools\build.ps1 -NoSmoke` → CMake 自动重配并编译 **`BUILD OK`**，`/W4` **零告警**（含 `ssh-gui-fm.exe`、`sshfm-core-tests.exe`、`sshfm-qt-model-tests.exe` 全部编译链接成功）。
- **产物同步**：已将最新 `ssh-gui-fm.exe`（`907,264 B`，`2026-12-30 00:08:04`，SHA-256 `E509950C5EB72077692BE9C025F4E05D01E7196BE164E8125748D458B0A6CFA6`）同步至：
  - `<REPO_ROOT>\dist\ssh-gui-fm.exe`
  - `<RELEASE_DIR>\ssh-gui-fm.exe`
- **冒烟验证**：桌面 `<RELEASE_DIR>\ssh-gui-fm.exe`（`SSH_GUI_FM_SMOKE=1`）→ **`exit 0`**。
- **已知环境说明（未改动 ACL）**：`build\` 目录仍继承 `sshManager\` 的 `Low Mandatory Level` 标签，待用户清理标签后即可在 `build\` 一键运行 `ctest` 验证新增的 6 条 T2.5 流水线单测及既有回归用例。

### 2.4 真机修复：`sftp_aio_wait_read failed: ok`（2026-12-30）

- **现象**：经多层跳板连接 `alice` 下载 `diagram.svg`（908.0 KB）失败，队列报错 `失败 sftp_aio_wait_read failed: ok`。
- **根因（核查 libssh 0.12.2 源码 `src/sftp_aio.c` / `src/sftp_common.c` / `src/session.c` 实证）**：
  1. `SftpAioChannel::openRead()` / `openWrite()` 未调用 `sftp_file_set_nonblocking(file_.get())`，导致 `sftp_aio_wait_read/write` 传入 `blocking = !file->nonblocking = true` 给 `sftp_recv_response_msg`，跳过 `ssh_channel_poll` 直接调用 `sftp_read_and_dispatch` → `sftp_packet_read`；
  2. 底层 `ssh_session` 处于非阻塞态，`ssh_channel_read` 在数据未到达或大包 TCP 分片尚未收齐时返回 `SSH_AGAIN`（`< 0`），`sftp_packet_read` 直接中止并丢弃半包返回 `NULL` 且未设置 `sftp_set_error`，导致 `sftp_aio_wait_read` 返回 `SSH_ERROR`、`sftpErrorText` 打印残留的 `SSH_FX_OK`（`"ok"`）；同理 `beginRead` / `beginWrite` 的 `ssh_channel_write` 在非阻塞态下也存在短写/失败风险。
- **修复（[sftp_pipeline.cpp](file:///<REPO_ROOT>/src/core/sftp/sftp_pipeline.cpp)）**：
  1. `SftpAioChannel::openRead()` / `openWrite()` 打开成功后立即调用 `sftp_file_set_nonblocking(file_.get())`；
  2. `pipelineDownloadFile()` / `pipelineUploadFile()` 中将 `beginRead` / `beginWrite` 包裹进 `ctx.runBlocking(...)`，保证请求包在阻塞态完整发出；
  3. 将扫描循环与 `waitAioReadWithRetry` / `waitAioWriteWithRetry` 内的 `pollRead` / `pollWrite` 单次调用包裹进 `ctx.runBlocking(...)`（`yieldToEventLoop()` 保持在事务外）：配合 `file->nonblocking = 1`，无数据时 `ssh_channel_poll(ch, 0)` 立即返回 `SSH_AGAIN` 让出事件环与 `Control` 队列；有分片到达时 `sftp_packet_read` 在阻塞态收齐完整 SFTP 包，避免半包丢弃损坏流；
  4. 新增 `enrichErrorWithSsh()`：当错误以 `": ok"` 结尾时附带 `ssh_get_error(session)` 真实详情，杜绝再次出现无信息报错。
- **验证与同步**：
  - `tools/build.ps1 -NoSmoke` → **`BUILD OK`**（`/W4` 零告警）；
  - 已同步至 `dist\ssh-gui-fm.exe` 与 `<RELEASE_DIR>\ssh-gui-fm.exe`（SHA-256 `07723E5FF418FEBEBECCF3AD589BF31C58DFD6FC0D2B449AB4711FAE09BF9471`）；
  - 桌面发布版冒烟测试 `SSH_GUI_FM_SMOKE=1` → **`exit 0`**。

## 3. 远程右键压缩（调用服务器 `zip` 指令，2026-12-30）

- **新增远程命令执行辅助**（[remote_exec.hpp](file:///<REPO_ROOT>/src/core/ssh/remote_exec.hpp) / [remote_exec.cpp](file:///<REPO_ROOT>/src/core/ssh/remote_exec.cpp)，注册于 [src/core/CMakeLists.txt](file:///<REPO_ROOT>/src/core/CMakeLists.txt)）：
  - `shellQuotePosix()`：POSIX 单引号安全转义（兼容空格、中文 UTF-8、`'`、`$`、`` ` `` 等特殊字符）。
  - `buildRemoteZipCommand()`：生成 `cd -- <workingDir> && zip -r <archiveName> -- <item1> <item2> ...`，对以 `-` 开头的压缩包名自动加 `./` 前缀防选项注入。
  - `runRemoteExec()`：在 `SessionThread` 循环线程上新开 exec channel（RAII `ExecChannelGuard`），建连/发指令/收尾走 `ctx.runBlocking(...)`，轮询 stdout/stderr 期间用非阻塞 `ssh_channel_poll` + `ctx.yieldToEventLoop()` 让出事件环与 `Control` 队列（输出各上限 64 KB）。
- **控制器与界面接线**：
  - [session_controller.hpp](file:///<REPO_ROOT>/src/ui/session_controller.hpp)：新增 `postExecTask()`（投递至 `Normal` 队列，结果经 `Qt::QueuedConnection` 回投主线程）。
  - [main_window.hpp](file:///<REPO_ROOT>/src/ui/main_window.hpp) / [main_window.cpp](file:///<REPO_ROOT>/src/ui/main_window.cpp)：新增 `actZipSelected_`（`压缩为 zip...(&Z)`），挂载到远端右键菜单与「操作」菜单，单选/多选有效条目（剔除 `..`）时启用；弹窗预设压缩包名（自动补 `.zip`、禁止 `/` 与 `\`）；退出码 0 且仍停留在原目录时自动 `refreshCurrent()`，非 0（如退出码 127 未安装 `zip`）记录日志并弹窗提示。
- **单元测试**：新增 [test_remote_exec.cpp](file:///<REPO_ROOT>/tests/core/test_remote_exec.cpp)（覆盖 `shellQuotePosix` 与 `buildRemoteZipCommand` 边界），注册于 [tests/CMakeLists.txt](file:///<REPO_ROOT>/tests/CMakeLists.txt)。
- **构建与同步**：`tools/build.ps1 -NoSmoke` → `BUILD OK`（零 `/W4` 与链接告警）；已同步至 `dist\` 与 `<RELEASE_DIR>\`（SHA-256 `2892452350AF5BDADFBF49904972BBDD9507D08358CC888C3D0A2CFDE98E6FDA`）；冒烟测试 `exit 0`。

## 4. 页面布局重构：左侧整合折叠栏 + 右侧文本编辑/图片阅览栏（2026-12-30）

- **布局重构**（[main_window.hpp](file:///<REPO_ROOT>/src/ui/main_window.hpp) / [main_window.cpp](file:///<REPO_ROOT>/src/ui/main_window.cpp)）：
  - 主分割器改为两栏 `QSplitter`（`440 | 840`）：
    - 左侧整合为可折叠 `QTabWidget`（`leftTabs_`，`Ctrl+B` / 工具栏「浏览侧栏」按钮 / 站点栏 `«` 按钮均可整体收起/展开），内含 3 个标签页：**站点管理** / **本地** / **远端**；连接 `sftpReady` 后自动切至「远端」标签页。
    - 右侧为新增的 `PreviewEditorPanel`。
- **新增右侧文本编辑 / 图片阅览栏**（[preview_editor_panel.hpp](file:///<REPO_ROOT>/src/ui/preview_editor_panel.hpp) / [preview_editor_panel.cpp](file:///<REPO_ROOT>/src/ui/preview_editor_panel.cpp)，注册于 [src/ui/CMakeLists.txt](file:///<REPO_ROOT>/src/ui/CMakeLists.txt)）：
  - **文本编辑模式**：等宽字体 `QPlainTextEdit`，自动换行切换，保留原始 UTF-8 BOM 与 CRLF/LF 行尾，实时 `● 未保存` 提示，支持 `Ctrl+S`（编辑器内局部 `QShortcut` + 主窗口 `actSaveEditor_`）及头部「保存」「重载」「关闭」按钮；切换文件或关闭窗口前检测未保存改动并弹确认框；前 8 KB 含 NUL 字节识别为二进制并拒绝编辑；文本上限 2 MB。
  - **图片阅览模式**：`QScrollArea` + `QLabel`，支持 PNG/JPG/JPEG/GIF/BMP/WebP/ICO/TIF/TIFF/SVG，提供「适应」「100%」「-」「+」缩放控制与像素尺寸展示；图片上限 15 MB。
- **打开与保存接线**：
  - [local_file_panel.hpp](file:///<REPO_ROOT>/src/ui/local_file_panel.hpp) / [local_file_panel.cpp](file:///<REPO_ROOT>/src/ui/local_file_panel.cpp)：双击/Enter 文件发出 `fileActivated`，右键菜单新增「在右侧打开 / 预览」。
  - 远端文件：双击/Enter 非目录条目或右键「打开 / 预览(&V)」触发分块异步读取到内存（256 KB 块 + `yieldToEventLoop` + `previewLoadGen_` 防并发切换覆盖）。
  - 保存：本地文件使用 `QSaveFile` 原子写回并刷新本地面板；远端文件经 `SftpClient::writeFile`（保留原文件权限位）回写并刷新远端目录；同步修复 `saveCurrentEditorFile` 内 `data` 隐藏 `QWidget::data` 的 `/W4` C4458 告警（重命名为 `rawBytes`）。
- **测试更新**：[test_main_window.cpp](file:///<REPO_ROOT>/tests/qt/test_main_window.cpp) 适配两栏 `QSplitter` + 3 标签页折叠栏断言，并新增 `PreviewEditorPanel` 图片/二进制识别、BOM+CRLF 保留、`dirty` 状态与保存动作联动断言。
- **构建与同步**：`tools/build.ps1 -NoSmoke` → `BUILD OK`（零 `/W4` 与链接告警）；已同步至 `dist\` 与 `<RELEASE_DIR>\`（SHA-256 `E796A39DC8E1163A7329CF7FFE6964D5C761A572FDECC646E4D94E16578D3D70`）；桌面发布版冒烟测试 `SSH_GUI_FM_SMOKE=1` → **`exit 0`**。

## 5. 文件列表精简为「名称（80%）+ 大小（20%）」+ 悬停详情提示（2026-12-30）

- **远端文件列表**（[remote_fs_model.cpp](file:///<REPO_ROOT>/src/ui/models/remote_fs_model.cpp) / [main_window.cpp](file:///<REPO_ROOT>/src/ui/main_window.cpp)）：
  - 保留模型 5 列（兼容既有模型单测），视图隐藏 `修改时间`、`权限`、`属主/属组` 三列；
  - `DropTreeView::applyCompactColumns()` 在初始化与 `resizeEvent` 时动态按 **80% / 20%** 分配 `名称` 与 `大小` 列宽；
  - `RemoteFsModel::data()` 新增 `Qt::ToolTipRole`，悬停展示名称、类型/软链接目标、精确字节大小、修改时间、权限（符号 + 八进制）与属主/属组（`..` 行提示「返回上一级目录」）。
- **本地文件列表**（[local_file_panel.cpp](file:///<REPO_ROOT>/src/ui/local_file_panel.cpp)）：
  - 同步隐藏 `类型`、`修改时间` 两列，仅显示 `名称`（80%）与 `大小`（20%），并在 `refresh()` 与 `resizeEvent` 中保持比例；
  - `LocalizedFileSystemModel::data()` 新增 `Qt::ToolTipRole`，悬停展示名称、类型、精确字节大小与修改时间。
- **构建与同步**：`tools/build.ps1 -NoSmoke` → `BUILD OK`（零 `/W4` 与链接告警）；已同步至 `dist\` 与 `<RELEASE_DIR>\`（SHA-256 `3B965E56A4D72CC27226290F3837BBE039C5434C5E29283C3AEC57BE5B9F5571`）；冒烟测试 `exit 0`。

## 6. 一键打开外部终端（自动 SSH）与终端设置（2026-12-30）

- **通用设置持久化**（[profile_store.hpp](file:///<REPO_ROOT>/src/core/profile/profile_store.hpp) / [profile_store.cpp](file:///<REPO_ROOT>/src/core/profile/profile_store.cpp)）：复用 `app_settings` 表新增 `setSetting` / `getSetting`（`setAutoConnectProfile` / `getAutoConnectProfile` 改为委托调用），保存 `terminal_preset`、`terminal_exec_path`、`terminal_args_template`。
- **连接参数快照**（[session_controller.hpp](file:///<REPO_ROOT>/src/ui/session_controller.hpp) / [session_controller.cpp](file:///<REPO_ROOT>/src/ui/session_controller.cpp) / [connect_dialog.cpp](file:///<REPO_ROOT>/src/ui/dialogs/connect_dialog.cpp)）：`ConnectParams` 新增 `sshAlias`，`SessionController` 记录 `lastParams_`（断开时清空）；经 `~/.ssh/config` 别名直连或在连接对话框选中别名时自动填充，打开外部终端优先执行 `ssh <alias>`。
- **外部终端启动器**（[terminal_launcher.hpp](file:///<REPO_ROOT>/src/ui/terminal_launcher.hpp) / [terminal_launcher.cpp](file:///<REPO_ROOT>/src/ui/terminal_launcher.cpp)）：
  - 支持预设：**系统 PowerShell**（默认）、**Windows Terminal (`wt`)**、**命令提示符 (CMD)**、**Tabby**、**自定义终端**；
  - 自动探测系统路径与常见安装目录（Tabby 检查 `PATH` 与 `%LOCALAPPDATA%\Programs\Tabby\Tabby.exe`），也支持自定义路径覆盖与 `{ssh_cmd}` / `{title}` 参数模板；
  - 非别名连接自动拼装 `ssh [-p <port>] [-J <proxyJump>] [-i <key>] <user>@<host>` 并按 PowerShell/CMD 规则转义；经 Win32 `ShellExecuteW` (`SW_SHOWNORMAL`) 弹出独立终端窗口。
- **设置对话框与主界面接线**（[settings_dialog.hpp](file:///<REPO_ROOT>/src/ui/dialogs/settings_dialog.hpp) / [settings_dialog.cpp](file:///<REPO_ROOT>/src/ui/dialogs/settings_dialog.cpp) / [main_window.hpp](file:///<REPO_ROOT>/src/ui/main_window.hpp) / [main_window.cpp](file:///<REPO_ROOT>/src/ui/main_window.cpp)）：
  - 工具栏与「操作」菜单新增「打开终端(&T)」按钮（已连接时启用）；
  - 「文件」菜单新增「设置(&,)...」（`Ctrl+,`），支持选择终端、浏览程序路径、配置参数模板并实时预览启动命令。
- **构建与同步**：`tools/build.ps1 -NoSmoke` → `BUILD OK`（零 `/W4` 与链接告警）；已同步至 `dist\` 与 `<RELEASE_DIR>\`（SHA-256 `FBF108C69B884C9CF0F5A49DF784F58396243276E154C8C6FCE7DF930C10967C`）；冒烟测试 `exit 0`。

### 6.1 修复 Tabby 启动未连接 SSH + 连接后自动 `cd` 到当前远端目录（2026-12-30）

- **Tabby 根因**：`Tabby.exe --help` 实测 `run [command...]` 经 `yargs` 解析并直接把 `command[0]` 作为可执行程序、`command.slice(1)` 作为参数传给 `openTab`。原默认模板 `run -- {ssh_cmd}` 把 `--` 当作命令名，导致 Tabby 只打开窗口而未执行 `ssh`。
- **修复**（[terminal_launcher.hpp](file:///<REPO_ROOT>/src/ui/terminal_launcher.hpp) / [terminal_launcher.cpp](file:///<REPO_ROOT>/src/ui/terminal_launcher.cpp) / [settings_dialog.cpp](file:///<REPO_ROOT>/src/ui/dialogs/settings_dialog.cpp) / [main_window.cpp](file:///<REPO_ROOT>/src/ui/main_window.cpp)）：
  - `PowerShell` 与 `Windows Terminal (wt)` 统一使用 UTF-16LE Base64 `-EncodedCommand` 执行 `& '<ssh.exe>' -t <target> 'cd -- ''<dir>''; exec ${SHELL:-/bin/sh} -l'`，彻底避免中文、空格、单引号与本地 `$SHELL` 提前展开问题。
  - `Tabby` 默认（及自动兼容旧版保存的 `run -- {ssh_cmd}`）改为：`run "<cmd.exe>" /c "<powershell.exe> -NoExit -EncodedCommand <b64>"`，完全避开 `yargs` 对 `-t/-p/-J/-NoExit` 等短/长选项的误解析。
  - `CMD` 改为 `/k ssh -t <target> "cd -- '<dir>'; exec ${SHELL:-/bin/sh} -l"`。
  - `MainWindow::openRemoteTerminal()` 传入 `model_->currentPathRaw()`，连接 SSH 后自动 `cd` 到当前浏览的远端目录并保持交互登录 shell（目录不存在仍可正常进入 shell）。
- **构建与同步**：`tools/build.ps1 -NoSmoke` → `BUILD OK`（零 `/W4` 与链接告警）；已同步至 `dist\` 与 `<RELEASE_DIR>\`（SHA-256 `1A16E8F956494A9F08CE0CA305EF2243F0C101ACC5B43E0D3B0471372D5777A2`）；冒烟测试 `exit 0`。

## 7. 退出后保留已打开的本地/远端文件夹与当前标签页（2026-12-30）

- **持久化范围**（[main_window.hpp](file:///<REPO_ROOT>/src/ui/main_window.hpp) / [main_window.cpp](file:///<REPO_ROOT>/src/ui/main_window.cpp)，复用 `ProfileStore` `app_settings` 表）：
  - **本地目录**（`last_local_dir`）：`closeEvent` 时保存，下次启动 `restoreLocalFolder()` 自动恢复（若目录仍存在）。
  - **左侧浏览栏标签页**（`last_left_tab`）：`closeEvent` 时保存并在启动时恢复。
  - **远端目录**（按站点/别名/主机独立记忆：`last_remote_dir:profile:<name>` / `last_remote_dir:alias:<alias>` / `last_remote_dir:host:<user>@<host>:<port>`）：每次 `navigateTo` 成功加载与 `closeEvent` 时均持久化；下次连接 `onSftpReady()` 时先 `stat` 验证上次目录是否仍为有效目录，有效则直接打开，失效则自动回退到远端主目录（`canonicalize(".")` / `"/"`）。
- **构建与同步**：`tools/build.ps1 -NoSmoke` → `BUILD OK`（零 `/W4` 与链接告警）；已同步至 `dist\` 与 `<RELEASE_DIR>\`（SHA-256 `B1667AD4D024EB8A1164E08F1FF0A69EF39ADB5DB9A193826EDB423C5261FF67`）；冒烟测试 `exit 0`。

## 8. 远端右键解压（unzip / tar）+ 内置高分矢量图标集 + 主题美化与动画（2026-12-30）

- **远端右键解压**（[remote_exec.hpp](file:///<REPO_ROOT>/src/core/ssh/remote_exec.hpp) / [remote_exec.cpp](file:///<REPO_ROOT>/src/core/ssh/remote_exec.cpp) / [main_window.hpp](file:///<REPO_ROOT>/src/ui/main_window.hpp) / [main_window.cpp](file:///<REPO_ROOT>/src/ui/main_window.cpp)）：
  - 支持 `.zip` / `.tar` / `.tar.gz` / `.tgz` / `.tar.bz2` / `.tbz2` / `.tar.xz` / `.txz` / `.tar.zst`；
  - 右键菜单与「操作」菜单新增「解压到...(&X)」，默认解压到以去后缀命名的子目录（输入 `.` 直接解压到当前目录），走 `postExecTask`（`Normal` 队列不阻塞浏览），成功后自动刷新原目录，失败（含退出码 `127`）弹窗提示；
  - [test_remote_exec.cpp](file:///<REPO_ROOT>/tests/core/test_remote_exec.cpp) 补充解压格式判定、默认目录名与命令构造单元测试。
- **内置高分矢量图标集**（[icon_theme.hpp](file:///<REPO_ROOT>/src/ui/icon_theme.hpp) / [icon_theme.cpp](file:///<REPO_ROOT>/src/ui/icon_theme.cpp)，接入 `Qt6::Svg` 于 [CMakeLists.txt](file:///<REPO_ROOT>/CMakeLists.txt) 与 [src/ui/CMakeLists.txt](file:///<REPO_ROOT>/src/ui/CMakeLists.txt)）：
  - 基于 `QSvgRenderer` 渲染 16/20/24/32 px @ 2x DPR 矢量 `QIcon` 并缓存，零外部资源依赖；
  - 全面替换主工具栏、站点侧栏、本地面板、右侧编辑器头部与文件列表中的 Windows 默认 `QStyle` 图标；远端与本地文件列表统一按扩展名着色（代码/图片/压缩包/文本/文件夹/软链接/悬空软链接）。
- **主题美化与动画**（[theme.hpp](file:///<REPO_ROOT>/src/ui/theme.hpp) / [theme.cpp](file:///<REPO_ROOT>/src/ui/theme.cpp) / [main.cpp](file:///<REPO_ROOT>/src/main.cpp) / [main_window.cpp](file:///<REPO_ROOT>/src/ui/main_window.cpp) / [preview_editor_panel.cpp](file:///<REPO_ROOT>/src/ui/preview_editor_panel.cpp)）：
  - 应用现代浅色 `Fusion` + QSS 主题（`#2563EB` 主色、`#F8FAFC` / `#FFFFFF` 层次、圆角按钮/输入框/菜单、蓝色下划线标签页、纤细圆角滚动条与柔和悬停/选中高亮）；
  - 左侧折叠栏打开/收起采用 `QPropertyAnimation`（`OutCubic`，展开 `220ms` / 收起 `200ms`）平滑滑动动画并记忆上次宽度（`offscreen` 测试模式自动跳过以保持断言即时性）；
  - 右侧 `PreviewEditorPanel` 切换空态/文本/图片视图时添加 `160ms` 淡入动画（结束即移除 `QGraphicsOpacityEffect` 保持文字锐利）。
- **构建与同步**：`tools/build.ps1 -NoSmoke` → `BUILD OK`（零 `/W4` 与链接告警）；已同步至 `dist\` 与 `<RELEASE_DIR>\`（SHA-256 `BA4A35288CBA5C697D4B3643A1E6E2315F47BDD98A04D20E3F34EC39AB98B98F`）；冒烟测试 `exit 0`。

## 9. 面包屑栏滑块防重叠 + 文件夹/文本编辑器检索功能（2026-12-30）

- **面包屑栏横向滑块微调**（[main_window.cpp](file:///<REPO_ROOT>/src/ui/main_window.cpp) / [theme.cpp](file:///<REPO_ROOT>/src/ui/theme.cpp)）：
  - `breadcrumbScroll_` 高度由 `32px` 调整为 `44px`，底部留白 `8px`，为 `#BreadcrumbBar QToolButton` 设置紧凑内边距（`2px 5px`），为横向滚动条设置 `6px` 纤细高度与上下留白，彻底消除文字与滑块重叠；
  - `rebuildBreadcrumb()` 后自动滚至最右侧（当前目录）。
- **文件夹检索**：
  - **远端面板**（[main_window.hpp](file:///<REPO_ROOT>/src/ui/main_window.hpp) / [main_window.cpp](file:///<REPO_ROOT>/src/ui/main_window.cpp)）：新增带清除按钮与放大镜矢量图标的 `remoteFilterEdit_`，复用既有 `RemoteFsProxyModel::setFilterText()` 实时大小写不敏感过滤（`..` 行恒保留）。
  - **本地面板**（[local_file_panel.hpp](file:///<REPO_ROOT>/src/ui/local_file_panel.hpp) / [local_file_panel.cpp](file:///<REPO_ROOT>/src/ui/local_file_panel.cpp)）：新增 `filterEdit_`，经 `QFileSystemModel::setNameFilters("*<query>*")` + `setNameFilterDisables(false)` 实时过滤，并在 `refresh()` 重建模型后保持筛选条件。
- **文本编辑器查找栏**（[preview_editor_panel.hpp](file:///<REPO_ROOT>/src/ui/preview_editor_panel.hpp) / [preview_editor_panel.cpp](file:///<REPO_ROOT>/src/ui/preview_editor_panel.cpp) / [icon_theme.cpp](file:///<REPO_ROOT>/src/ui/icon_theme.cpp)）：
  - 新增 `search` / `chevron-up` / `chevron-down` / `close` 矢量图标；
  - 文本模式下头部新增查找按钮并绑定 `Ctrl+F`（`Esc` 关闭），支持实时高亮全部匹配（`#FEF08A`）与当前匹配（`#FDBA74`）、匹配计数（`N / M` / `无匹配`）、区分大小写（`Aa`）、`Enter` 下一个、`Shift+Enter` 上一个（上限 2,000 条防卡顿）。
- **构建与同步**：`tools/build.ps1 -NoSmoke` → `BUILD OK`（补齐 `QLineEdit` 前置声明后，零 `/W4` 与链接告警）；已同步至 `dist\` 与 `<RELEASE_DIR>\`（SHA-256 `7E2A58030BC708AFCE6754281C2F9EA8ED53243FB585CBE8289269570EC533CB`）；冒烟测试 `exit 0`。

### 9.1 文件夹递归检索（远端 `find` + 本地 `QDirIterator`）（2026-12-30）

- **远端 `find` 命令构造**（[remote_exec.hpp](file:///<REPO_ROOT>/src/core/ssh/remote_exec.hpp) / [remote_exec.cpp](file:///<REPO_ROOT>/src/core/ssh/remote_exec.cpp) / [test_remote_exec.cpp](file:///<REPO_ROOT>/tests/core/test_remote_exec.cpp)）：
  - 新增 `buildRemoteFindCommand()`：`cd -- <dir> && find . -maxdepth 8 -iname '*<escaped>*' 2>/dev/null | head -n 300`，对 `\ * ? [ ]` 做 glob 字面量转义并经 `shellQuotePosix` 安全转义。
- **远端 & 本地递归检索面板**（[main_window.hpp](file:///<REPO_ROOT>/src/ui/main_window.hpp) / [main_window.cpp](file:///<REPO_ROOT>/src/ui/main_window.cpp) / [local_file_panel.hpp](file:///<REPO_ROOT>/src/ui/local_file_panel.hpp) / [local_file_panel.cpp](file:///<REPO_ROOT>/src/ui/local_file_panel.cpp)）：
  - 输入关键词时继续即时过滤当前目录；按 `Enter` 或点击「递归」按钮执行递归检索并在检索栏下方展开结果列表（上限 300 条，深度 8 层）；
  - 双击结果项：目录直接跳转进入，文件则跳转到其所在目录并在右侧 `PreviewEditorPanel` 中打开编辑/预览；支持一键关闭与清空时自动收起，远端检索带代次 `remoteSearchGen_` 防止过期回包覆盖。
- **构建与同步**：`tools/build.ps1 -NoSmoke` → `BUILD OK`（零 `/W4` 与链接告警）；已同步至 `dist\` 与 `<RELEASE_DIR>\`（SHA-256 `A3FFBE99472CD1270D6F90D8B74C5E1FFBDECD4EAAE73613D647CAC9F1821981`）；冒烟测试 `exit 0`。

## 10. 修复 `HostKeyAlias` 缺失导致的同内网 IP 误报 `CHANGED`（2026-12-30）

- **现象**：连接 `target_a`（`HostName 192.0.2.2` + `HostKeyAlias target_a`）时弹窗报错 `[hop 4/4 ubuntu@192.0.2.2:22] host key CHANGED - possible MITM, connection blocked`，指纹 `SHA256:<target_a-fingerprint>`。
- **根因**：`ssh-keygen -lf ~/.ssh/known_hosts` 核实该指纹与 `known_hosts` 中的 `target_a` 完全一致；但 `192.0.2.2` 在 `known_hosts` 中记录的是另一台主机的指纹（`7oMAkWoKzpY1N+IQj248zJaKfADUEolyys/8KTYPmbw`）。`session_opener.cpp` 此前未应用 `HostKeyAlias`，直接按真实 IP 校验导致误报。
- **修复**：
  - [session_opener.hpp](file:///<REPO_ROOT>/src/core/ssh/session_opener.hpp) / [session_opener.cpp](file:///<REPO_ROOT>/src/core/ssh/session_opener.cpp)：`ConnectOptions` 新增 `hostKeyAlias`，校验与写入 `known_hosts` 前临时将 `SSH_OPTIONS_HOST`/`PORT` 切为 `(hostKeyAlias, 22)`，完成后立即恢复真实 `(host, port)`（多跳时仅末跳目标应用）。
  - [session_controller.hpp](file:///<REPO_ROOT>/src/ui/session_controller.hpp) / [session_controller.cpp](file:///<REPO_ROOT>/src/ui/session_controller.cpp) / [main_window.cpp](file:///<REPO_ROOT>/src/ui/main_window.cpp)：`ConnectParams` 新增 `hostKeyAlias`，从 `~/.ssh/config` 自动读取并传递（直连侧栏与对话框选中别名均生效）。
- **构建与同步**：`tools/build.ps1 -NoSmoke` → `BUILD OK`（零 `/W4` 与链接告警）；已同步至 `dist\`（SHA-256 `09F6955BD1400A713110C8A4F01723F2FCC0F87CDD09EBF9C1268DD3C2DF61CD`）。桌面 `sshfm-release\ssh-gui-fm.exe` 因进程 PID `26668` 正运行中暂未覆盖，待用户关闭后同步并冒烟验证。

## 11. 密码安全持久化（Windows 凭据管理器）+ 外部终端自动填密（`SSH_ASKPASS`）（2026-12-30）

- **交互密码自动保存与复用**（[qt_auth_bridge.hpp](file:///<REPO_ROOT>/src/ui/qt_auth_bridge.hpp) / [qt_auth_bridge.cpp](file:///<REPO_ROOT>/src/ui/qt_auth_bridge.cpp) / [session_controller.cpp](file:///<REPO_ROOT>/src/ui/session_controller.cpp) / [main_window.hpp](file:///<REPO_ROOT>/src/ui/main_window.hpp) / [main_window.cpp](file:///<REPO_ROOT>/src/ui/main_window.cpp)）：
  - `runConnectInBackground()` 新增可选 `onSecretProvided` 回调，`SessionController` 仅在目标主机密码认证成功后将其存入 `lastParams_.password`；
  - 连接成功进入 `ConnState::Connected` 时经 `WinCredStore` 写入 Windows 凭据管理器（绝不落明文到 SQLite）：键规则为已存配置 `<name>` / SSH 别名 `alias:<alias>` / 手动主机 `host:<user>@<host>:<port>`；
  - 下次通过站点、SSH Config 别名或连接对话框连接时，自动从 `WinCredStore` 读取已保存密码并静默登录。
- **外部终端自动输入密码**（[terminal_launcher.cpp](file:///<REPO_ROOT>/src/ui/terminal_launcher.cpp)）：
  - 利用 Windows OpenSSH 9.5p2 原生 `SSH_ASKPASS` + `SSH_ASKPASS_REQUIRE=force`；
  - 在 `%APPDATA%\ssh-gui-fm\sshfm-askpass.cmd` 生成无密码辅助脚本（仅输出一次性环境变量 `$env:SSHFM_ASKPASS_PW`）；
  - 当当前连接存在密码时，PowerShell / Windows Terminal / Tabby / CMD 统一经 `-EncodedCommand` 在内存中注入 `SSHFM_ASKPASS_PW`、`SSH_ASKPASS`、`SSH_ASKPASS_REQUIRE=force`，并在 `ssh` 退出后立即清除环境变量（磁盘零明文密码）。
- **构建与同步**：`tools/build.ps1 -NoSmoke` → `BUILD OK`（零 `/W4` 与链接告警）；已同步至 `dist\` 与 `<RELEASE_DIR>\`（包含 §10 `HostKeyAlias` 修复，SHA-256 `CC1FA82F188D2B6AC8A2B5A2AC4FF2F8BCFDC084B9F457E44EFDB9E0DA6C69E8`）；桌面发布版冒烟测试 `SSH_GUI_FM_SMOKE=1` → **`exit 0`**。

### 10.1 根治含下划线 `HostKeyAlias`（`target_a` / `target_b`）仍误报 `CHANGED`（2026-12-30）

- **复现**：同步 §10 后重连 `target_a`，日志仍报 `[hop 4/4 ubuntu@192.0.2.2:22] host key CHANGED - possible MITM, connection blocked`。
- **真根因**（核对 libssh `0.12.2` 源码 `options.c` / `config_parser.c` / `misc.c` 实证）：
  - `ssh_options_set(session, SSH_OPTIONS_HOST, "target_a")` 内部调用 `ssh_config_parse_uri()` → `ssh_check_hostname_syntax("target_a")`；
  - `ssh_check_hostname_syntax()` 仅允许 `isalnum(c) || c == '-'`，**拒绝下划线 `_`**；
  - 原先 `(void)ssh_options_set(...)` 静默丢弃了 `-1` 返回值，`session->opts.host` 仍停留在 `192.0.2.2`，导致校验依旧命中了 `192.0.2.2` 的另一台主机密钥。
- **修复**（[session_opener.cpp](file:///<REPO_ROOT>/src/core/ssh/session_opener.cpp)）：
  - 移除临时修改 `SSH_OPTIONS_HOST`/`PORT` 的做法；
  - 新增 `checkKnownHostsByAlias()`：直接逐行读取 `known_hosts` 并调用 libssh 公开 API `ssh_known_hosts_parse_line(aliasLower, line, &entry)`（支持下划线、逗号列表、通配符与 `|1|` 哈希项），再用 `ssh_key_cmp()` / `ssh_key_type()` 与服务器公钥比对；
  - 新增 `appendKnownHostsEntryByAlias()`：TOFU 首次接受时通过 `ssh_session_export_known_hosts_entry()` 生成标准行并替换主机前缀为小写 `hostKeyAlias` 后安全追加（自动补缺失换行，经 `ssh_string_free_char` 释放）。
- **构建与同步**：`tools/build.ps1 -NoSmoke` → `BUILD OK`（零 `/W4` 与链接告警）；已同步至 `dist\` 与 `<RELEASE_DIR>\`（SHA-256 `0FB8BE0AEB5EE57AD4A33D2AFC9F1CC5B962179FB1C3FE92D7CEE0AE32451828`）；桌面发布版冒烟测试 `SSH_GUI_FM_SMOKE=1` → **`exit 0`**。

### 10.2 修复保存为站点配置/自动连接后丢失 `HostKeyAlias`（2026-12-30）

- **现象**：用户通过 SSH Config 别名成功连接 `target_a`（已保存 `last_remote_dir:alias:target_a = /home/ubuntu/pre2`），但将其保存为同名站点配置并设为启动自动连接后，重连再次报 `CHANGED`。
- **根因**：`profiles` 表无 `ssh_alias` / `host_key_alias` 列；`tryAutoConnect()` / `connectToProfile()` / `openConnectDialogWithSelection()` 发起连接时 `sshAlias` 与 `hostKeyAlias` 均为空，`SessionController` 跳过 `~/.ssh/config` 查找，导致再次按真实 IP `192.0.2.2` 校验。
- **修复**：
  - [session_controller.hpp](file:///<REPO_ROOT>/src/ui/session_controller.hpp) / [session_controller.cpp](file:///<REPO_ROOT>/src/ui/session_controller.cpp)：`ConnectParams` 新增 `profileName`；`connectToHost()` 在 `hostKeyAlias` 为空时统一读取 `~/.ssh/config`，依次按 `sshAlias`、`profileName`（且 host/port 相符）以及 `(host, port, user, proxyJump)` 自动匹配 `HostKeyAlias`（不影响 `sshAlias` 与终端/目录持久化键）。
  - [main_window.cpp](file:///<REPO_ROOT>/src/ui/main_window.cpp)：`openConnectDialogWithSelection()` / `connectToProfile()` / `tryAutoConnect()` 全部透传 `profileName`。
- **构建与同步**：`tools/build.ps1 -NoSmoke` → `BUILD OK`（零 `/W4` 与链接告警）；已同步至 `dist\` 与 `<RELEASE_DIR>\`（SHA-256 `98DA9C68A8C9F6E1F881DBF533D3F9975B5F22818475C540E4A4CC24EA187B91`）；桌面发布版冒烟测试 `SSH_GUI_FM_SMOKE=1` → **`exit 0`**。

### 11.1 多级跳板密码分别持久化 + 外部终端多跳 `SSH_ASKPASS`（2026-12-30）

- **核心与控制器**（[session_thread.hpp](file:///<REPO_ROOT>/src/core/ssh/session_thread.hpp) / [session_opener.cpp](file:///<REPO_ROOT>/src/core/ssh/session_opener.cpp) / [session_controller.hpp](file:///<REPO_ROOT>/src/ui/session_controller.hpp) / [session_controller.cpp](file:///<REPO_ROOT>/src/ui/session_controller.cpp)）：
  - `AuthRequest` 新增 `host` / `port` / `isJumpHop`，精确区分各级前置跳板与最终目标主机；
  - `tryPassword()` 在已保存密码失效（如远端改密）时自动回退询问一次用户，并在认证成功后覆盖旧凭据；
  - `ConnectParams` 新增 `std::vector<HopSecret> hopSecrets`；`SessionController` 建连前按 `(username, host, port)` 预填每跳密码，并在回调中将跳板密码与目标密码分别捕获回填。
- **持久化与复用**（[main_window.hpp](file:///<REPO_ROOT>/src/ui/main_window.hpp) / [main_window.cpp](file:///<REPO_ROOT>/src/ui/main_window.cpp)）：
  - 进入 `ConnState::Connected` 时逐跳写入 Windows 凭据管理器（跳板键 `host:<user>@<host>:<port>`，跨站点自动共享复用；目标主机继续使用站点名 / `alias:<alias>` 避免 `192.0.2.2` 多机撞键）；
  - 新增 `loadJumpHopSecrets()` 并在全部 4 条连接入口自动展开 `ProxyJump` 链预加载各级跳板密码；`connectToProfile()` 与 `tryAutoConnect()` 同步支持 `alias:<name>` 凭据回退。
- **外部终端多跳自动填密**（[terminal_launcher.cpp](file:///<REPO_ROOT>/src/ui/terminal_launcher.cpp)）：
  - 存在跳板密码时经内存环境变量 `SSHFM_ASKPASS_MAP` 传入 JSON 映射表（`ssh` 退出即清理，零明文落盘）；
  - `sshfm-askpass.cmd` 通过 `set "SSHFM_PROMPT=%~1"` 避免单引号转义，按非字母数字边界与最长键优先匹配 OpenSSH 提示中的 `user@host` 返回对应密码，并对非 `password` 提示（如 `yes/no`）安全退出不回填；
  - 经合成提示词实测 5/5 通过（`dell@localhost`、`bob@198.51.100.49`、`ubuntu@192.0.2.2`、`192.0.2.20` 防误匹配、`yes/no` 拒绝）。
- **构建与同步**：`tools/build.ps1 -NoSmoke` → `BUILD OK`（补齐 `struct ConnectParams;` 前置声明后，零 `/W4` 与链接告警）；已同步至 `dist\` 与 `<RELEASE_DIR>\`（SHA-256 `CEE617AE0BDE425E0300B269C7B3126E787404F25AB7026811A72A01524478BC`）；桌面发布版冒烟测试 `SSH_GUI_FM_SMOKE=1` → **`exit 0`**。

## 12. 现代化代码编辑器升级（行号 / 多语言语法高亮 / 彩虹括号 / 双主题）（2026-12-30）

- **开源合规说明**：零外部依赖、基于 Qt 6 `QPlainTextEdit` 与 `QSyntaxHighlighter` 从零编写（参考 Qt 官方 CodeEditor 示例模式与 VS Code One Light / One Dark 配色），完全兼容 MIT / BSD / Apache-2.0 等开源协议，无需引入 GPL 依赖或额外 DLL。
- **多语言语法高亮器**（[syntax_highlighter.hpp](file:///<REPO_ROOT>/src/ui/syntax_highlighter.hpp) / [syntax_highlighter.cpp](file:///<REPO_ROOT>/src/ui/syntax_highlighter.cpp)）：
  - 按文件名/扩展名及首行 shebang（`#!`）自动识别 **23 种**语言/格式：C/C++、Java、Python、JS/TS、Go、Rust、C#、Kotlin、Swift、PHP、Ruby、Lua、Shell、PowerShell、CMake、JSON、YAML、TOML/INI、HTML/XML/SVG、CSS/QSS、SQL、Markdown 与纯文本；
  - 跨行状态机处理 `/* */` 块注释、Python 三引号、HTML 注释 `<!-- -->` 与括号嵌套深度；
  - 彩色标注关键字、类型/内置、函数调用、字符串、数字、注释、预处理/装饰器、键值对与标题，并按嵌套层级渲染**彩虹括号** `() [] {}`（自动跳过字符串与注释）。
- **增强型代码编辑器**（[code_editor.hpp](file:///<REPO_ROOT>/src/ui/code_editor.hpp) / [code_editor.cpp](file:///<REPO_ROOT>/src/ui/code_editor.cpp)）：
  - 左侧行号栏（当前行加粗高亮、与滚动同步、右侧细分隔线）；
  - 当前行背景高亮 + 光标相邻括号配对高亮（未闭合标红）；
  - 分层 `ExtraSelection`（查找高亮、括号配对、当前行互不覆盖）；
  - 等宽字体优选 `Cascadia Code → JetBrains Mono → Fira Code → Source Code Pro → Consolas`；
  - 智能回车缩进与 `Tab` / `Shift+Tab` 4 空格块缩进。
- **面板与视觉美化**（[preview_editor_panel.hpp](file:///<REPO_ROOT>/src/ui/preview_editor_panel.hpp) / [preview_editor_panel.cpp](file:///<REPO_ROOT>/src/ui/preview_editor_panel.cpp) / [icon_theme.cpp](file:///<REPO_ROOT>/src/ui/icon_theme.cpp) / [main_window.cpp](file:///<REPO_ROOT>/src/ui/main_window.cpp) / [CMakeLists.txt](file:///<REPO_ROOT>/src/ui/CMakeLists.txt)）：
  - 新增 `sun` / `moon` / `wrap` 高分矢量图标；
  - 现代化头部栏（文件类型图标 + 文件名 + 来源标签 + 未保存时蓝色主按钮「保存」+ 一键切换浅色 One Light / 深色 One Dark 主题并持久化至 `editor_dark_theme`）；
  - VS Code 风格底部状态栏：实时显示 `行/列`、`共 N 行`、`已选字符`、自动识别语言徽标、`UTF-8` / `LF`/`CRLF`、`4 空格`；
  - 美化空状态引导页；图片预览增加透明棋盘格衬底便于查看 SVG / 透明 PNG。
- **构建与同步**：`tools/build.ps1 -NoSmoke` → `BUILD OK`（首次编译即零 `/W4` 与链接告警）；已同步至 `dist\` 与 `<RELEASE_DIR>\`（SHA-256 `FFA1DC2E1AEA8741EE3EE486E1CD864A6E35443937A035BD0EF0DAAA8CD8C7D2`）；桌面发布版冒烟测试 `SSH_GUI_FM_SMOKE=1` → **`exit 0`**。

### 11.2 升级为原生轻量 `sshfm-askpass.exe` + 补齐 `HostKeyAlias`（2026-12-30）

- **排查结论**：日志实证 `openRemoteTerminal()` 已正确携带 `hasTargetPw=true`、`hopSecrets=[bob@198.51.100.49:22(pw)]` 与 `hostKeyAlias='target_a'`；但原先 `sshfm-askpass.cmd` 每次提示都要经 `cmd.exe` 拉起完整的 `powershell.exe` + `ConvertFrom-Json`，链路重且易受终端环境/转义影响，同时 `DISPLAY` 未显式设置。
- **改造**（[src/askpass/main.cpp](file:///<REPO_ROOT>/src/askpass/main.cpp) / [CMakeLists.txt](file:///<REPO_ROOT>/CMakeLists.txt) / [terminal_launcher.cpp](file:///<REPO_ROOT>/src/ui/terminal_launcher.cpp) / [session_controller.cpp](file:///<REPO_ROOT>/src/ui/session_controller.cpp)）：
  - 新增零依赖原生控制台程序 `sshfm-askpass.exe`（仅 **31 KB**，毫秒级启动，二进制模式原样输出 UTF-8 密码）；
  - `SSHFM_ASKPASS_MAP` 改为纯 ASCII 格式 `b64(user@host):b64(secret);...`（单目标回退 `SSHFM_ASKPASS_PW_B64`），彻底消除 PowerShell / `cmd.exe` / 代码页转义隐患；
  - 同步设置 `$env:DISPLAY='sshfm:0'` 与 `$env:SSH_ASKPASS_REQUIRE='force'`（退出后统一清除全部环境变量），并在 `ssh` 参数中补齐 `-o HostKeyAlias=...`；
  - 若 `sshfm-askpass.exe` 不存在则保留旧版 `.cmd` 作为兼容回退。
- **构建与验证**：`tools/build.ps1 -NoSmoke` → `BUILD OK`（零 `/W4` 与链接告警）；已同步 `ssh-gui-fm.exe` 与 `sshfm-askpass.exe` 至 `dist\` 与 `<RELEASE_DIR>\`；`sshfm-askpass.exe` 特殊字符/边界/拒答 `yes/no` 单测及 `OpenSSH_for_Windows_9.5p2` + `ProxyJump` 端到端验证通过；桌面发布版冒烟测试 `SSH_GUI_FM_SMOKE=1` → **`exit 0`**。

### 11.3 根治外部终端 `$env:SSH_ASKPASS` 未加引号被 PowerShell 当作命令执行（2026-12-30）

- **真根因**（脱敏 `launch-diag.log` 与 `askpass-diag.log` 铁证）：
  - `quotePowerShellArg()` 仅在含空格或特殊字符时加单引号；而 `<RELEASE_DIR>\sshfm-askpass.exe` 无空格，生成的脚本为：
    `$env:SSH_ASKPASS=<RELEASE_DIR>\sshfm-askpass.exe; $env:SSH_ASKPASS_REQUIRE='force'; ...`
  - PowerShell 将等号右侧无引号的裸路径直接作为**命令执行**（空参调用 `sshfm-askpass.exe` → `prompt=[]`、`req=[]`、`disp=[]`、`hasMap=1`），把空输出赋给 `$env:SSH_ASKPASS`，导致后续 `ssh.exe` 未拿到 `SSH_ASKPASS` 而退回交互式密码提示！
- **修复**：
  - [terminal_launcher.cpp](file:///<REPO_ROOT>/src/ui/terminal_launcher.cpp)：新增 `quotePowerShellLiteral()`，对 `$env:SSH_ASKPASS=...` 强制单引号包裹（`'` 转义为 `''`）。
  - 同步彻底移除 [terminal_launcher.cpp](file:///<REPO_ROOT>/src/ui/terminal_launcher.cpp) 与 [src/askpass/main.cpp](file:///<REPO_ROOT>/src/askpass/main.cpp) 中的全部临时诊断日志代码，并清理 `%APPDATA%\ssh-gui-fm\askpass-diag.log` 与 `launch-diag.log`。
- **构建与同步**：`tools/build.ps1 -NoSmoke` → `BUILD OK`（零 `/W4` 与链接告警）；已同步至 `dist\` 与 `<RELEASE_DIR>\`（`ssh-gui-fm.exe` SHA-256 `909670E4F2D7EF4C785BBD922440B6D0D4C5E298528A7240AE08652DABABB311`；`sshfm-askpass.exe` SHA-256 `9D93356E3E9215780AD03996DF6D26BD80E1235B3896698FB77DCB9950BC98E2`）；桌面发布版冒烟测试 `SSH_GUI_FM_SMOKE=1` → **`exit 0`**。


## 13. 可选系统 `scp.exe` 传输模式 + VS Code 风格多标签页编辑器（2026-12-30）

> 备份基线：已在发布前创建本地备份分支 `backup/v0.1.0-pre-scp-tabs`（指向 `v0.1.0` 提交 `f3c065a`）。本批改动保留在本地工作区，待用户实机核实后再提交/发布。

### 13.1 可选 `scp.exe` 传输模式（默认仍保留 `libssh SFTP` AIO 滑窗）

- **新增模块**（[scp_transfer.hpp](file:///<REPO_ROOT>/src/ui/scp_transfer.hpp) / [scp_transfer.cpp](file:///<REPO_ROOT>/src/ui/scp_transfer.cpp)，注册于 [src/ui/CMakeLists.txt](file:///<REPO_ROOT>/src/ui/CMakeLists.txt)）：
  - `TransferMode::{Sftp, Scp}`，复用 `ProfileStore` `app_settings` 表键 `transfer_mode`（默认 `"sftp"`，可选 `"scp"`）；
  - `findScpExecutable()` 自动探测 `PATH` 与 `C:\Windows\System32\OpenSSH\scp.exe`；
  - `buildScpArguments()` 支持 `-r`、`-P`、`-J`、`-o HostKeyAlias=...`、`-i`、`-o BatchMode=no`、`-o ConnectTimeout=20`（目录上传目标传远端父目录，避免远端同名目录已存在时双层嵌套）；
  - `buildScpEnvironment()` 复用 `terminal_launcher` 导出的 `resolveAskpassExecutable()` 与 `encodeUtf8Base64()`，通过进程级隔离环境变量注入 `SSHFM_ASKPASS_MAP` / `SSHFM_ASKPASS_PW_B64`、`SSH_ASKPASS`、`SSH_ASKPASS_REQUIRE=force`、`DISPLAY=sshfm:0`（零明文落盘，支持多跳密码）；
  - `startScpTransfer()` 异步拉起 `QProcess`（输出上限 64 KB，处理 `FailedToStart` 与 `finished`），返回进程指针用于取消/断开时终止。
- **设置对话框**（[settings_dialog.hpp](file:///<REPO_ROOT>/src/ui/dialogs/settings_dialog.hpp) / [settings_dialog.cpp](file:///<REPO_ROOT>/src/ui/dialogs/settings_dialog.cpp)）：新增「传输方式」下拉选项（`libssh SFTP（默认，异步滑窗）` / `系统 scp.exe（OpenSSH）`），并实时提示探测到的 `scp.exe` 路径。
- **主窗口接线**（[main_window.hpp](file:///<REPO_ROOT>/src/ui/main_window.hpp) / [main_window.cpp](file:///<REPO_ROOT>/src/ui/main_window.cpp)）：新增 `runScpJob()` 与 `activeScpProcesses_`，在单文件/目录上传下载中按 `transfer_mode` 分流至 SCP，复用既有传输队列、取消、重试与完成后自动刷新远端/本地面板逻辑。

### 13.2 VS Code 风格多标签页编辑器

- **多标签重写**（[preview_editor_panel.hpp](file:///<REPO_ROOT>/src/ui/preview_editor_panel.hpp) / [preview_editor_panel.cpp](file:///<REPO_ROOT>/src/ui/preview_editor_panel.cpp)）：
  - 引入可关闭、可拖动排序的 `EditorTabBar`（`QTabBar`），支持中键关闭与右键菜单（`关闭` / `关闭其他` / `关闭右侧` / `全部关闭`），展示文件类型图标、未保存 `● ` 前缀与 `[本地]` / `[远端]` 路径悬停提示；
  - 每个标签页持有独立的 `QStackedWidget`、`CodeEditor`（独立撤销/重做、光标、滚动、语法高亮、脏状态、BOM/CRLF 保留）与图片视图（独立缩放/适应窗口）；
  - 支持 `Ctrl+S` 保存当前页、`Ctrl+F` 当前页查找、`Ctrl+W` 关闭当前页、`Ctrl+Tab` / `Ctrl+Shift+Tab` 切换标签页；主题切换同步应用至所有已打开标签页与标签栏 QSS；
  - 保留既有单标签兼容接口以兼容 `tests/qt/test_main_window.cpp`。
- **主窗口接线**（[main_window.hpp](file:///<REPO_ROOT>/src/ui/main_window.hpp) / [main_window.cpp](file:///<REPO_ROOT>/src/ui/main_window.cpp)）：
  - 双击/打开本地或远端文件时自动去重聚焦已打开标签或新建标签，异步加载结果按 `tabId` 精确写入对应标签（移除不再使用的 `previewLoadGen_`）；
  - 保存时捕获 `tabId` 并调用 `markTabSaved(tabId)`；关闭主窗口前调用 `confirmDiscardAllIfDirty(this)` 逐项/批量确认未保存改动；
  - 修复 `LocalFilePanel::fileActivated` 连接至带默认参数槽函数的信号槽签名，确保编译通过。

### 13.3 构建、同步与冒烟验证

- **构建**：`powershell -ExecutionPolicy Bypass -File tools\build.ps1 -NoSmoke` → **`BUILD OK`**（**0 `/W4` 告警、0 链接告警**）。
- **产物同步**：已同步至 `dist\` 与 `<RELEASE_DIR>\`：
  - `ssh-gui-fm.exe`：`1,436,160 B`，SHA-256 `8E33063518E148A4B9FE37182722271FC4F92C80BA6027F0103B0CCE6254C0CF`
  - `sshfm-askpass.exe`：`31,744 B`，SHA-256 `9D93356E3E9215780AD03996DF6D26BD80E1235B3896698FB77DCB9950BC98E2`
- **冒烟验证**：桌面 `<RELEASE_DIR>\ssh-gui-fm.exe`（`SSH_GUI_FM_SMOKE=1`）→ **`exit 0`**。

### 13.4 修复 SCP 任务运行期间始终显示「排队中」+ 防挂起与实时进度（2026-12-30）

- **根因**：
  1. `MainWindow::runScpJob()` 启动 `scp.exe` 后未调用 `transferPanel_->setJobState(jobId, Running, "SCP")`，且 `scp.exe` 无内置字节回调，导致任务整个运行期间一直停留在初始状态「排队中」；
  2. `startScpTransfer()` 未关闭子进程 `stdin`（可能被交互提示阻塞），也未加 `-o ServerAliveInterval=15` / `-o ClearAllForwardings=yes`（多跳配置含 `RemoteForward` 时易产生端口转发冲突）；
  3. 缺少 SCP 启动/完成/耗时/退出码日志，且 `MainWindow` 独立维护 `nextTransferJobId_` 而未直接复用 `TransferQueuePanel::addJob()` 返回值。
- **修复**：
  - [main_window.cpp](file:///<REPO_ROOT>/src/ui/main_window.cpp) / [main_window.hpp](file:///<REPO_ROOT>/src/ui/main_window.hpp)：`runScpJob()` 启动即切至「传输中 SCP」，补充脱敏起止/耗时/退出码日志；单文件 SCP 下载挂载 250ms `QTimer`（随进程销毁）轮询本地文件大小以更新实时进度条；4 处上传/下载入口统一直接使用 `transferPanel_->addJob()` 返回的 `jobId` 并移除 `nextTransferJobId_`。
  - [scp_transfer.cpp](file:///<REPO_ROOT>/src/ui/scp_transfer.cpp)：设置 `setStandardInputFile(QProcess::nullDevice())`、追加 `-o ServerAliveInterval=15` / `-o ServerAliveCountMax=3` / `-o ClearAllForwardings=yes`，输出缓存改为保留尾部 64 KB。
  - [transfer_queue_panel.cpp](file:///<REPO_ROOT>/src/ui/transfer_queue_panel.cpp)：`Running` 尚无字节进度时显示忙碌指示动画；`updateProgress()` 自动切回 `[0, 1000]` 进度条并保留「传输中 SCP」标签后缀。
- **验证与同步**：`tools\build.ps1 -NoSmoke` → **`BUILD OK`**（**0 `/W4` 与链接告警**）；已同步至 `dist\` 与 `<RELEASE_DIR>\`（`ssh-gui-fm.exe` `1,443,328 B`，SHA-256 `BAD1B1211779D1548156FABD9549BE5CC0CEFCF66F326C9C33B063C0CF79DC3A`）；冒烟测试 `exit 0`。

## 14. GitHub 自动更新 + 全局主题/背景图/透明度 + SSH 隧道管理（2026-12-30）

> 备份基线仍为本地分支 `backup/v0.1.0-pre-scp-tabs`（`f3c065a`）；本批改动待用户实机核实后再提交/发布。

### 14.1 GitHub Releases 自动更新

- **新增模块**（[auto_updater.hpp](file:///<REPO_ROOT>/src/ui/auto_updater.hpp) / [auto_updater.cpp](file:///<REPO_ROOT>/src/ui/auto_updater.cpp)，引入 `Qt6::Network` 与 `tls/qschannelbackend.dll`）：
  - 启动 2.5s 后静默检查 `https://api.github.com/repos/hhthe1/ssh-gui-fm/releases/latest`（冒烟模式跳过；失败/离线/无更新不打扰用户）；
  - 「帮助 → 检查更新...」支持手动检查并明确反馈结果（含 HTTP 404/403 说明）；
  - 语义化版本对比发现新版本后弹窗展示更新说明，提供「立即下载并安装 / 打开发布页 / 稍后提醒」；
  - 下载 Windows x64 `.zip` 资产带进度条并支持从 Release 正文自动提取/校验 SHA-256；校验通过且确认未保存标签后生成 PowerShell 自更新脚本，在主程序退出后覆盖安装目录并自动重启新版、清理临时目录。

### 14.2 全局主题引擎与设置「主题」页

- **动态全局主题引擎**（[theme.hpp](file:///<REPO_ROOT>/src/ui/theme.hpp) / [theme.cpp](file:///<REPO_ROOT>/src/ui/theme.cpp)）：
  - 新增 `ThemeSettings`（预设 `浅色 / 深色 / 自定义`、主色调、窗口背景、面板表面、文字颜色、编辑窗口背景图与透明度 `0–100%`、侧边栏背景图与透明度 `0–100%`、窗口整体透明度 `40–100%`），持久化于 `app_settings` 表并兼容旧版 `editor_dark_theme`；
  - `applyAppTheme()` 依据主题亮度同步生成全局 `QPalette` 与动态 QSS（覆盖主窗口、菜单、工具栏、标签栏、侧边栏、本地/远端文件列表、表格、对话框、输入框、滑块、进度条、滚动条、状态栏与提示框）。
- **背景图与透明度渲染**：
  - [code_editor.hpp](file:///<REPO_ROOT>/src/ui/code_editor.hpp) / [code_editor.cpp](file:///<REPO_ROOT>/src/ui/code_editor.cpp) 与 [preview_editor_panel.hpp](file:///<REPO_ROOT>/src/ui/preview_editor_panel.hpp) / [preview_editor_panel.cpp](file:///<REPO_ROOT>/src/ui/preview_editor_panel.cpp)：同步应用自定义表面色/文字色/强调色及编辑区 `cover` 背景图与透明度至全部已打开标签页；
  - [site_sidebar.hpp](file:///<REPO_ROOT>/src/ui/site_sidebar.hpp) / [site_sidebar.cpp](file:///<REPO_ROOT>/src/ui/site_sidebar.cpp)、[local_file_panel.hpp](file:///<REPO_ROOT>/src/ui/local_file_panel.hpp) / [local_file_panel.cpp](file:///<REPO_ROOT>/src/ui/local_file_panel.cpp) 与远端 `ThemedBgWidget`：统一绘制侧边栏三页签背景图与透明度，树视图背景透明并保留半透明悬停/选中高亮。
- **设置对话框标签化**（[settings_dialog.hpp](file:///<REPO_ROOT>/src/ui/dialogs/settings_dialog.hpp) / [settings_dialog.cpp](file:///<REPO_ROOT>/src/ui/dialogs/settings_dialog.cpp)）：拆分为「常规」（传输方式 + 外部终端）与「主题」两页，新增「应用」按钮支持即时预览、「恢复默认浅色主题」按钮与取消回滚。

### 14.3 SSH 隧道管理与启动自启

- **持久化**（[profile_store.hpp](file:///<REPO_ROOT>/src/core/profile/profile_store.hpp) / [profile_store.cpp](file:///<REPO_ROOT>/src/core/profile/profile_store.cpp)，保持 `core/` 零 Qt）：新增 `SshTunnel` 与 `ssh_tunnels` 表（`CREATE TABLE IF NOT EXISTS` 兼容既有 `profiles.db`）及增删改查接口。
- **隧道管理器**（[tunnel_manager.hpp](file:///<REPO_ROOT>/src/ui/tunnel_manager.hpp) / [tunnel_manager.cpp](file:///<REPO_ROOT>/src/ui/tunnel_manager.cpp)）：
  - 支持选择已保存连接配置或 `~/.ssh/config` 主机别名创建本地转发（`-L`）或远程转发（`-R`）；
  - 复用 `ssh.exe -N -o ExitOnForwardFailure=yes -o ServerAliveInterval=15 -o ServerAliveCountMax=3` + `buildScpEnvironment()`（`sshfm-askpass.exe` 多跳密码与 `HostKeyAlias`）+ 关闭 `stdin`；
  - 程序启动自动创建全部勾选自启的隧道，若任一创建失败则汇总弹出提醒对话框（含具体原因）；退出时优雅终止所有托管隧道进程。
- **界面入口**（[tunnel_dialog.hpp](file:///<REPO_ROOT>/src/ui/dialogs/tunnel_dialog.hpp) / [tunnel_dialog.cpp](file:///<REPO_ROOT>/src/ui/dialogs/tunnel_dialog.cpp) / [main_window.cpp](file:///<REPO_ROOT>/src/ui/main_window.cpp)）：挂载于「文件 → SSH 隧道...」，支持新建/编辑/删除/启动/停止/启动全部及实时状态与错误查看。

### 14.4 构建、部署与冒烟验证

- **构建**：`tools\build.ps1 -NoSmoke` → **`BUILD OK`**（**0 `/W4` 与链接告警**）。
- **部署与同步**：已同步 `ssh-gui-fm.exe`（`1,632,768 B`，SHA-256 `CAABBFB18B9122106014D37521AFB5F8B37AA5CE4807DE66333A2080C95FC268`）与 `sshfm-askpass.exe`，并在 `dist\` 与 `<RELEASE_DIR>\` 执行 `windeployqt`（`Qt6Network.dll` 与 `tls\qschannelbackend.dll` 均已就绪，`build\` 保持纯净）。
- **冒烟验证**：桌面 `<RELEASE_DIR>\ssh-gui-fm.exe`（`SSH_GUI_FM_SMOKE=1`）→ **`exit 0`**。

### 14.5 修复 SSH 隧道重开退出码 255（Job Object 回收整棵进程树 + `-E` 日志捕获 + 8s 稳定判定）（2026-12-30）

- **根因**：
  1. 经 `ProxyJump` 创建的隧道会派生多层 `ssh.exe -W` 子进程，原 `proc->kill()` 仅终止父进程，容易残留子进程占用连接或远端端口（`-R` + `ExitOnForwardFailure=yes` 触发退出码 `255`）；
  2. 原 `2.5s` 稳定定时器早于多级跳板握手完成即标记「运行中」，导致 `300ms` 后失败时漏弹自动启动失败提示；
  3. 原 `QProcess::MergedChannels` 未能捕获 Windows OpenSSH 的实际报错文本，界面仅显示「退出码 255」。
- **修复**（[tunnel_manager.hpp](file:///<REPO_ROOT>/src/ui/tunnel_manager.hpp) / [tunnel_manager.cpp](file:///<REPO_ROOT>/src/ui/tunnel_manager.cpp) / [tunnel_dialog.cpp](file:///<REPO_ROOT>/src/ui/dialogs/tunnel_dialog.cpp)）：
  - 每个隧道绑定独立 Win32 Job Object（`JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE` + `TerminateJobObject`），停止/退出/异常崩溃均由系统内核一次性清理整棵 `ssh.exe` + `ProxyJump` 进程树；
  - 改用 `QProcess::SeparateChannels` 并为 `ssh.exe` 追加 `-E <tempLog>` 临时错误日志（退出即读取压缩并删除），精准展示真实 OpenSSH 报错（表格单元格增加完整 `tooltip`）；
  - 启动稳定判定窗口由 `2.5s` 调整为 `8s`，覆盖多级跳板握手耗时。
- **验证与同步**：`tools\build.ps1 -NoSmoke` → **`BUILD OK`**（**0 `/W4` 与链接告警**）；已同步至 `dist\` 与 `<RELEASE_DIR>\`（`ssh-gui-fm.exe` `1,636,352 B`，SHA-256 `4AC5AA795FC9FF595C2CE94A7DA3AF7EC06CA28326DF22A9910D2BE7DFEAFE4B`）；冒烟测试 `exit 0`。

### 14.6 多开并发稳定性加固（隧道命名互斥量 + SQLite WAL + 独立日志 + 更新等待）（2026-12-30）

- **背景**：用户定位同时打开两个 `ssh-gui-fm` 实例时，第二个实例自动启动同一条隧道会因端口已被第一个实例占用而报退出码 `255`。
- **加固措施**：
  1. **跨实例隧道互斥锁**（[tunnel_manager.hpp](file:///<REPO_ROOT>/src/ui/tunnel_manager.hpp) / [tunnel_manager.cpp](file:///<REPO_ROOT>/src/ui/tunnel_manager.cpp) / [tunnel_dialog.cpp](file:///<REPO_ROOT>/src/ui/dialogs/tunnel_dialog.cpp)）：按归一化端点（`-L:bind:localPort` 或 `-R:profile:bind:remotePort`）经 SHA-256 构造 Win32 命名互斥量 `Local\ssh-gui-fm-tunnel-<hash>`（支持 `WAIT_ABANDONED` 崩溃接管）；检测到其他存活窗口已托管该隧道时跳过重复启动、不弹错误窗，状态显示「运行中（其他窗口）」并禁用重复启动/误停，且打开对话框或点击「启动全部」时自动刷新外部状态；
  2. **SQLite 并发安全**（[profile_store.cpp](file:///<REPO_ROOT>/src/core/profile/profile_store.cpp)）：启用 `PRAGMA journal_mode=WAL`，并将全部 13 处打开入口统一改为 `openDb()`（`setBusyTimeout(5000)`），避免多开同时读写站点/书签/隧道/主题配置时出现 `database is locked`；
  3. **日志文件隔离**（[main.cpp](file:///<REPO_ROOT>/src/main.cpp)）：经 `Local\ssh-gui-fm-primary-log` 互斥量区分主/副实例，副实例自动写入 `ssh-gui-fm-<pid>.log`，避免 Windows 下 `rotating_file_sink` 轮转文件锁冲突；
  4. **自动更新防文件占用**（[auto_updater.cpp](file:///<REPO_ROOT>/src/ui/auto_updater.cpp)）：PowerShell 自更新脚本额外等待全部 `ssh-gui-fm` 进程退出（上限 60s）后再覆盖安装。
- **验证与同步**：`tools\build.ps1 -NoSmoke` → **`BUILD OK`**（**0 `/W4` 与链接告警**）；已同步至 `dist\` 与 `<RELEASE_DIR>\`（`ssh-gui-fm.exe` `1,642,496 B`，SHA-256 `0A40FC71831B15289A169A42474B815C246C5E45AFAD03E883E8FFB068946A22`）；冒烟测试 `exit 0`。

## 15. 中/英文界面切换（Qt 内嵌翻译）与 Inno Setup 安装包（2026-12-30）

### 15.1 完整英文版与主题页语言切换

- **翻译资源与提取**：
  - 将 `src/ui/` 内全部 81 处硬编码中文 `QStringLiteral` 统一转换为 `tr()` / `QCoreApplication::translate(...)`（保持 `RemoteFsModel` 仅依赖 `Qt6::Core`）；
  - 使用 `lupdate.exe` 提取 523 条源码文案生成 [sshfm_en_US.ts](file:///<REPO_ROOT>/src/ui/i18n/sshfm_en_US.ts)，补全 Qt 运行时真实命名空间上下文（`sshfm::ui::*`），人工校对完成 **523 / 523** 条英译并经 `lrelease.exe` 编译为 [sshfm_en_US.qm](file:///<REPO_ROOT>/src/ui/i18n/sshfm_en_US.qm)（`67,358 B`）；
  - 通过 [sshfm_i18n.qrc](file:///<REPO_ROOT>/src/ui/i18n/sshfm_i18n.qrc) 直接内嵌进可执行文件，无需额外随包分发外部 `.qm` 文件。
- **持久化与切换入口**：
  - [theme.hpp](file:///<REPO_ROOT>/src/ui/theme.hpp) / [theme.cpp](file:///<REPO_ROOT>/src/ui/theme.cpp)：新增 `UiLanguage::{ZhCn, EnUs}`、`loadUiLanguage()`、`applyAppLanguage()`（`app_settings` 键 `ui_language`）；
  - [main.cpp](file:///<REPO_ROOT>/src/main.cpp)：在构造 `MainWindow` 前加载对应语言包，确保菜单/工具栏/标签页/表头/对话框一致生效；
  - [settings_dialog.cpp](file:///<REPO_ROOT>/src/ui/dialogs/settings_dialog.cpp)：在「主题」页新增「界面语言 / Language」下拉（`简体中文` / `English`）；
  - [main_window.cpp](file:///<REPO_ROOT>/src/ui/main_window.cpp)：保存切换语言后提示是否立即重启以完整应用新语言（重启前自动检查未保存标签与关闭托管隧道）。

### 15.2 Inno Setup 安装包（替代需要 OSMF EULA 的 WiX v7）

- 新增 [ssh-gui-fm.iss](file:///<REPO_ROOT>/tools/installer/ssh-gui-fm.iss) 与 [build_installer.ps1](file:///<REPO_ROOT>/tools/build_installer.ps1)（已将 `dist-installer/` 加入 `.gitignore`）：
  - 基于 Inno Setup 6.7.3，自动读取 `kAppVersion`、拒绝打包 `.db`/`.log`/`.pdb`/`.cmd`；
  - 安装至 `Program Files\ssh-gui-fm\`，创建开始菜单快捷方式、卸载入口与可选桌面快捷方式，自动关闭运行中实例，卸载保留 `%APPDATA%\ssh-gui-fm\` 用户数据。

### 15.3 构建、同步与验证

- **应用构建**：`tools\build.ps1 -NoSmoke` → **`BUILD OK`**（**0 `/W4` 与链接告警**）；
- **同步与冒烟**：已同步至 `dist\` 与 `<RELEASE_DIR>\`（`ssh-gui-fm.exe` `1,643,520 B`，SHA-256 `B0C90512EBF881690CE89530ADFD589EFB482CB6798F45F0303D53E16A970DE2`）；冒烟测试 **`exit 0`**；
- **安装包构建**：`tools\build_installer.ps1` → **`ssh-gui-fm-v0.2.0-win64-setup.exe`**（`20,995,773 B`，SHA-256 `B9D152D2DC8CB473A8335D87F732137B5D7DB7261A6B3DAA992D36C2B3758013`）。

### 15.4 修复英文语言包未生效（静态库 `.qrc` 裁剪）

- **根因**：`sshfm_i18n.qrc` 编入静态库 `ssh_gui_fm_ui.lib`，因未显式调用 `Q_INIT_RESOURCE(sshfm_i18n)`，MSVC 链接器裁剪了 `qrc_sshfm_i18n.cpp.obj`，导致 `:/i18n/sshfm_en_US.qm` 加载失败（静默回退中文）。
- **修复**：在 [theme.cpp](file:///<REPO_ROOT>/src/ui/theme.cpp) 新增 `ensureSshfmI18nResource()` 调用 `Q_INIT_RESOURCE(sshfm_i18n)`，并让 `applyAppLanguage()` 返回 `bool` 经 [main.cpp](file:///<REPO_ROOT>/src/main.cpp) 输出 `[i18n] language=... loaded=...` 日志。
- **验证与重打包**：
  - `tools\build.ps1 -NoSmoke` → **`BUILD OK`**（**0 `/W4` 与链接告警**）；
  - 二进制确认包含 UTF-16BE `i18n` 与 `sshfm_en_US` 资源条目；
  - 实测以 `ui_language='en_US'` 启动桌面发布版：`[i18n] language=en_US loaded=true`，冒烟测试 `exit 0`（随后恢复用户原 `zh_CN` 设置）；
  - 已同步 `dist\` 与 `<RELEASE_DIR>\`（`ssh-gui-fm.exe` `1,665,024 B`，SHA-256 `A258E5FAF1E2D6F89DE84AFDDAF62CADAD079811FF2C0D9E213B2C7B9AC5CDCE`）并重打 [ssh-gui-fm-v0.2.0-win64-setup.exe](file:///<REPO_ROOT>/dist-installer/ssh-gui-fm-v0.2.0-win64-setup.exe)（`21,015,758 B`，SHA-256 `A89E067D305BE7174F7130527DCFCAEF5CD918668ED227C9D7141F7A925ACAEC`）。

## 16. 配置导出与导入（含可选加密及系统 `~/.ssh/config` 与公私钥打包）（2026-12-30）

### 16.1 交付清单

- **核心存储扩展**（[profile_store.hpp](file:///<REPO_ROOT>/src/core/profile/profile_store.hpp) / [profile_store.cpp](file:///<REPO_ROOT>/src/core/profile/profile_store.cpp)）：新增 `loadAllSettings()` 导出全部 `app_settings` 键值（保持 `core/` 零 Qt 依赖）。
- **备份与加解密引擎**（[config_backup.hpp](file:///<REPO_ROOT>/src/ui/config_backup.hpp) / [config_backup.cpp](file:///<REPO_ROOT>/src/ui/config_backup.cpp)，链接系统 `bcrypt`）：
  - 备份格式：UTF-8 JSON `.sshfm-backup`（支持明文模式与 **PBKDF2-HMAC-SHA256 (100,000 次) + AES-256-GCM** 认证加密模式，零额外第三方依赖）；
  - 可选内容：站点配置、常用书签、SSH 隧道、应用设置与主题、Windows 凭据管理器密码/跳板秘密（默认不勾选）、系统 `~/.ssh/config`、系统 `~/.ssh/` 公私钥文件（自动扫描密钥对与 `IdentityFile`，排除 `known_hosts`/`authorized_keys`/`config` 等，默认不勾选）；
  - 安全防护：导入/导出校验密钥文件名严防路径穿越；导入 `~/.ssh/*` 冲突时默认跳过，勾选覆盖时默认先自动备份为 `.bak-<yyyyMMdd-HHmmss>`。
- **界面与接线**（[backup_dialog.hpp](file:///<REPO_ROOT>/src/ui/dialogs/backup_dialog.hpp) / [backup_dialog.cpp](file:///<REPO_ROOT>/src/ui/dialogs/backup_dialog.cpp) / [main_window.hpp](file:///<REPO_ROOT>/src/ui/main_window.hpp) / [main_window.cpp](file:///<REPO_ROOT>/src/ui/main_window.cpp)）：
  - 「文件」菜单新增「导出配置...」与「导入配置...」；
  - 导出包含敏感凭据/私钥且未设密码时显式警告并二次确认；
  - 导入后自动刷新侧边栏、即时应用主题，若语言变更则提示一键重启。
- **英文翻译同步**：[sshfm_en_US.ts](file:///<REPO_ROOT>/src/ui/i18n/sshfm_en_US.ts) / [sshfm_en_US.qm](file:///<REPO_ROOT>/src/ui/i18n/sshfm_en_US.qm) 同步新增全部备份文案（总计 **599 / 599** 条完成）。

### 16.2 构建、同步与验证

- **构建**：`tools\build.ps1 -NoSmoke` → **`BUILD OK`**（**0 `/W4` 与链接告警**）。
- **同步与冒烟**：已同步至 `dist\` 与 `<RELEASE_DIR>\`（`ssh-gui-fm.exe` `1,754,112 B`，SHA-256 `2BDD529AA875E1BF0E61585EEB73053DC33ADFF2B4D9221BF861773DF050D09B`）；冒烟测试 `SSH_GUI_FM_SMOKE=1` → **`exit 0`**。
- **发布**：已升版至 `v0.4.0` 并打包便携版 `.zip` 与 Inno Setup 安装包 `.exe`。

## 17. 自动续连（定期存活探测 + 意外断线自动重连）

- **配置持久化（`src/ui/session_controller.{hpp,cpp}`）**：新增 `AutoReconnectSettings`（默认启用，探测间隔 `15` 秒，范围 `5–300` 秒），读写 `app_settings` 键 `auto_reconnect_enabled` / `auto_reconnect_interval_sec`。
- **双层存活探测（`SessionController::probeConnectionAsync`）**：
  - 优先检查底层 `SessionThread::isRunning()`，即时捕获 `dopoll` 遭遇 `SSH_ERROR` 后的线程退出；
  - 在 `Control` 队列检查 `ssh_is_connected()` 与 `ssh_send_ignore()`；空闲时（无传输/加载在飞）额外执行一次轻量 `sftp_stat(".")` 双向往返，仅将传输层/致命错误（`!ssh_is_connected` / `SSH_FATAL` / `SSH_FX_CONNECTION_LOST` / `SSH_FX_NO_CONNECTION` / `SSH_FX_EOF`）判定为断线，避免权限拒绝等服务端应答误触发重连。
- **重连状态机（`src/ui/main_window.{hpp,cpp}`）**：
  - 意外断线后保留当前远端目录与连接参数快照（含运行期捕获的多级跳板凭据），先清理旧会话并在 500ms 后发起首次自动重连，失败则按设定间隔继续重试，重连成功后自动恢复原远端目录；
  - 手动断开 / 点击「停止连接」/ 关闭窗口均明确置位停止重连；自动重连期间遇到网络错误仅更新状态栏与日志（避免弹窗轰炸），遇到 `CHANGED` / `MITM` / 主机密钥异常或用户取消则立即停止自动重连并弹窗告警。
- **设置页与多语言（`src/ui/dialogs/settings_dialog.{hpp,cpp}`、`src/ui/i18n/sshfm_en_US.{ts,qm}`）**：在「文件 → 设置 → 常规」新增「自动续连」开关与秒数输入框（支持「应用」即时生效与取消回滚）；`lrelease` 613 / 613 条全部完成。
- **验证与部署**：`tools\build.ps1 -NoSmoke` → `BUILD_EXIT=0`、`WARN_COUNT=0`；已同步至 `dist\`（`ssh-gui-fm.exe` `1,777,664 B`，SHA-256 `476AAD6205E6742EA7040CBDBECC1B3DF8DC8C54392AEB6F1858B7C76B942935`）；冒烟测试 `SSH_GUI_FM_SMOKE=1` → **`exit 0`**。
- **发布**：已升版至 `v0.5.0` 并打包便携版 `.zip` 与 Inno Setup 安装包 `.exe`。
