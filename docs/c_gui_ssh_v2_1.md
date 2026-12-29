# C++ 原生桌面 GUI SSH 远程文件管理器 — 工程技术规格书 (v2.1)

> **文档受众**：负责具体编码实现的 C++ 核心引擎、GUI 界面、测试与构建子智能体（Sub-Agents）。
> **版本说明**：v2.1 已合入源码级复审结论，完成 **P0 级 `SessionThread` 统一事件循环改造**（彻底解决 `ssh_connector` 隧道与阻塞 SFTP 冲突）、纠正 `-R` 转发 API 语义、将 `qtkeychain` 改为 vendoring 以规避 vcpkg Qt5 冲突，并锁定 Phase 0 工具链与 CI 策略。
> **核心铁律**：本软件为**纯本地运行的原生桌面 GUI 软件**，**严禁要求在目标远程服务器安装任何服务端程序、Agent 或脚本**。所有远程能力必须严格基于标准 SSH-2 协议（SFTP、Exec、TCP Forwarding）实现。

## 1. 项目概述与核心目标

构建跨平台（Windows / macOS / Linux）的**纯原生 C++20 桌面应用**（定位 WinSCP / Transmit / ForkLift 的现代开源替代品，采用 **GPL-3.0** 协议以兼容 `Qt LGPL` 与 `uchardet GPL-2.0`）。

### 核心能力清单

1. **SSH 配置管理**：基于 `libssh` 原生解析读取 `~/.ssh/config`（含 `Include`/通配符），支持分组管理、SQLite 持久化与系统密钥链安全存储凭据。
2. **全能 SSH 连接**：支持密码、公钥（含 Passphrase）、SSH Agent、Keyboard-Interactive（2FA）、多跳跳板机（`ProxyJump`）、以及本地/远程/动态 SOCKS5 隧道（`-L`/`-R`/`-D`）。
3. **原生图形化文件管理**：**主推双栏模式（本地磁盘 ↔ 远程服务器）**，兼顾单栏与多标签页（Tab）；具备完整文件增删改查、图形化权限修改、软链接安全识别、十万级大目录零卡顿浏览、远端搜索。
4. **OS 级拖拽与高速传输**：支持 OS 拖入上传（含文件夹）、双栏内部零临时文件互拖、分阶段实现 OS 拖出下载；支持断点续传、后台队列、令牌桶限速与重名冲突策略。
5. **内置原生文本编辑器**：支持 8KB 二进制预检、编码与换行符（LF/CRLF）无损保留、防并发覆盖 Diff 对比、Sudo 提权保存，以及 **10MB+ 大文件窗口化/分页只读流式查看**。
6. **内置随行终端**：复用当前 SSH 会话与目录，基于内嵌 `libvterm` + 自绘 `QWidget` 提供真跨平台终端。

## 2. 技术栈与依赖规范（源码级复核定型）

| 模块 | 指定库/方案 | 版本/获取方式 | 关键工程约束 |
| :--- | :--- | :--- | :--- |
| **构建系统** | CMake + Ninja + vcpkg (manifest) | CMake >= 3.22（注意 4.x 兼容） | 若 CMake 4.x 与 vendored 旧脚本不兼容，**钉死 CMake `3.31.x`** |
| **GUI 框架** | **Qt 6 (Widgets)** | **锁定主镜像 6.10 / 6.11** (LGPL) | 官方二进制或 `aqtinstall`（6.8 LTS 已入 archive，6.12 需 aqt master）；最小集 `qtbase` + 推荐 `qtsvg`、`qtimageformats` |
| **SSH/SFTP 核心** | `libssh` | >= 0.11.0 (vcpkg) | 严格遵守**单 session 单线程 + 非阻塞统一事件循环**铁律 |
| **隧道/异步网络** | `Boost.Asio` | `boost-asio` (vcpkg) 或 standalone `asio` | 驱动 `-L`/`-R`/`-D`(SOCKS5) 异步 TCP 代理，通过 `ssh_connector` 与会话桥接；不拉入 Qt |
| **敏感凭据存储** | **`qtkeychain`** | **Vendoring `third_party/qtkeychain`** | **禁用 vcpkg port**（master 0.18.0 钉死 Qt5 与外部 Qt6 冲突）；上游默认 Qt6（`BUILD_WITH_QT5=OFF`、C++17、目标 `qt6keychain`、`BUILD_TRANSLATIONS=OFF`）；支持 Win CredMan / macOS Keychain / Linux libsecret |
| **内置终端** | **`libvterm` (neovim fork)** + 自绘 `QWidget` | **Vendoring `third_party/libvterm`** | 锁定 fork commit 内嵌编译（纯 C 带 CMake），三端一致；放弃 `QTermWidget`（无 Windows）与 ConPTY |
| **语法高亮** | `KSyntaxHighlighting` 或 `QScintilla` | 待 Phase 3 定型 | Phase 1 先无高亮；若选 `KSyntaxHighlighting`，需 vendoring 源码（仅依赖 ecm+qtbase，排除 Win ARM64） |
| **本地数据库** | `SQLite3` (`SQLiteCpp`) | vcpkg | 存储分组、历史、书签、持久化传输队列 |
| **编码探测** | `uchardet` | 0.0.8 (vcpkg) | GPL-2.0/MPL-1.1 许可，用于探测远程文本编码 |
| **日志系统** | `spdlog` | >= 1.12 (vcpkg) | 分级日志与轮转 |
| **打包部署** | Qt6 部署 API + CPack + `linuxdeploy` | `qt_generate_deploy_qt_app_script` | 规避 `vcpkg#50563` 插件部署坑；Windows 需打包 VC Runtime |

## 3. 工程目录结构规范

```text
ssh-gui-fm/
├── CMakeLists.txt                  # 根构建配置（Qt6 + vcpkg + third_party + CPack）
├── vcpkg.json                      # 纯非 Qt 依赖清单（libssh, boost-asio, sqlitecpp, spdlog, uchardet）
├── third_party/                    # Vendoring 源码（qtkeychain、neovim/libvterm 锁定 commit；可选 syntax-highlighting）
├── resources/                      # SVG 矢量图标、浅色/深色 QSS、翻译文件
└── src/
    ├── main.cpp                    # 入口：QApplication、高 DPI、spdlog、主窗口
    ├── core/                       # 纯 C++ 业务逻辑层（严禁依赖 Qt Widgets，仅可依赖 QtCore 或 STL）
    │   ├── security/
    │   │   ├── keychain.hpp        # qt6keychain 封装（Win CredMan / macOS Keychain / Linux libsecret）
    │   │   └── known_hosts.hpp     # known_hosts 解析、TOFU (ASK) 与 MITM 告警
    │   ├── ssh/
    │   │   ├── session_thread.hpp  # 每 ssh_session 独占线程 + 统一非阻塞事件循环（核心防并发组件）
    │   │   ├── config_loader.hpp   # 基于 ssh_options_parse_config + 分组/SQLite 合并
    │   │   ├── jump_chain.hpp      # POSIX 原生 ProxyJump / Windows direct-tcpip + 回环 TCP + SSH_OPTIONS_FD
    │   │   ├── sftp_pipeline.hpp   # sftp_new_channel + 非阻塞 sftp_aio 滑动窗口 + sftp_limits 动态块大小
    │   │   ├── exec_prober.hpp     # 探测 exec 权限（du/find/tar/sudo tee + POSIX 单引号转义）
    │   │   ├── tunnel_engine.hpp   # Boost.Asio 线程池 + ssh_connector 桥接（-L/-R/-D SOCKS5）
    │   │   └── pty_channel.hpp     # SSH PTY 通道异步读写封装
    │   ├── fs/
    │   │   ├── transfer_queue.hpp  # 传输任务调度、断点续传、令牌桶限速、冲突策略
    │   │   └── editor_service.hpp  # 8KB 二进制预检、编码/换行符处理、mtime 检测、分页流式读取
    │   └── storage/
    │       └── db.hpp              # SQLite3 数据访问层
    └── ui/                         # Qt 6 GUI 表现层（仅运行在 UI 主线程）
        ├── main_window.hpp         # 多 Tab 会话、菜单/工具/状态栏、系统托盘、关闭保护
        ├── models/
        │   ├── remote_fs_model.hpp # 扁平 QAbstractItemModel（十万级分批插入、保留 raw_name）
        │   └── transfer_model.hpp  # 传输队列模型（200ms 节流刷新）
        ├── widgets/
        │   ├── profile_sidebar.hpp # SSH 配置树形分组、快速连接栏
        │   ├── file_pane.hpp       # 单栏文件视图（面包屑、QTreeView、右键菜单、快捷键）
        │   ├── dual_pane_view.hpp  # 双栏（本地 QFileSystemModel ↔ 远程 RemoteFsModel）主推容器
        │   ├── win_drag_source.hpp # Phase 2 专项：Windows 原生 COM IDataObject 延迟渲染拖出
        │   ├── code_editor_win.hpp # 双模式编辑器（<10MB QPlainTextEdit / >=10MB 窗口化只读流式查看）
        │   ├── tunnel_dock.hpp     # 隧道启停与每秒流量监控面板
        │   ├── transfer_dock.hpp   # 底部传输队列面板
        │   └── terminal_widget.hpp # Phase 3 专项：libvterm + 自绘 QWidget 终端画布
        └── dialogs/
            ├── hostkey_dialog.hpp  # SHA256 指纹 TOFU 确认与红色高危 MITM 警告
            ├── auth_dialog.hpp     # 密码 / Passphrase / 2FA (Keyboard-Interactive) 动态弹窗
            ├── chmod_dialog.hpp    # 图形化权限勾选器（含递归选项）
            └── conflict_dialog.hpp # 文件重名冲突策略弹窗（覆盖/跳过/重命名/更新时覆盖/应用全部）
```

## 4. 线程模型与架构红线（P0 级强制规范）

**铁律（libssh 官方 Chapter 8）**：不同 `ssh_session` 可跨线程并行；**同一个 `ssh_session` 及其所有 `ssh_channel` / `sftp_session` 严禁多线程并发访问**。同时，由于 `ssh_connector` 的数据泵送仅在 `ssh_event_dopoll` 时触发，**`SessionThread` 严禁采用“阻塞式任务队列”**，否则 SFTP 阻塞期间所有隧道将完全停摆。

```text
┌─ UI 主线程 (Qt Main Thread) ────────────────────────────────────────┐
│ 界面渲染 / 用户输入 / Model 更新 (Qt::QueuedConnection)              │
│ 模态弹窗 (HostKey / 2FA / Passphrase)                               │
│ *严禁* 调用任何 libssh 函数、阻塞网络或大文件同步磁盘 I/O            │
└──────────────────────────▲──────────────────────────────────────────┘
                           │ std::promise / std::future 挂起唤醒
┌─ 会话线程 ×N (SessionThread：每 ssh_session 独占一条线程) ───────────┐
│ 统一非阻塞事件循环 (ssh_set_blocking(session, 0) + ssh_event)：      │
│   1. ssh_event_dopoll(event, 20) 唯一 I/O 驱动点（泵隧道+SFTP包）    │
│   2. 高优先级控制指令 burst（非阻塞步骤或短时切换阻塞模式）          │
│   3. 非阻塞 sftp_aio 滑动窗口泵（SSH_AGAIN 立即让出）                │
│ 保活：libssh 原生 SSH_OPTIONS_SERVER_ALIVE_INTERVAL                  │
└──────────────────────────▲──────────────────────────────────────────┘
                           │ libssh ssh_connector (自动泵 channel ↔ fd)
┌─ 隧道 I/O 线程池 (Boost.Asio io_context ×M) ─────────────────────────┐
│ -L acceptor / -R 本地目标连接 / -D SOCKS5 (RFC 1928) / 流量统计      │
│ *严禁* 直接触碰任何 libssh 对象，仅通过 socket fd 与 connector 交互  │
└──────────────────────────────────────────────────────────────────────┘
```

### `SessionThread` 统一事件循环骨架（Phase 1 T1.1 核心组件，全项目禁止绕过）

```cpp
ssh_set_blocking(session, 0);
ssh_event event = ssh_event_new();
ssh_event_add_session(event, session);

// 每条隧道: ssh_connector_new(session) -> set_in_channel / set_out_fd -> ssh_event_add_connector(event, conn)
// SFTP 会话: 必须使用 sftp_new_channel(session)（因为 sftp_new 会显式拒绝非阻塞 session）
// 传输文件: 必须调用 sftp_file_set_nonblocking(file)

while (running) {
    ssh_event_dopoll(event, 20);  // 唯一 I/O 驱动点：泵隧道流量 + SFTP 收发包
    run_control_burst();          // 执行高优先级控制指令
    pump_sftp_aio();              // begin_* 填满窗口；wait_* 返回 SSH_AGAIN 时立即 continue 让出，下次用同一 aio 句柄重试
}
```

* **三条强制规则**：
  1. **SFTP 创建**：非阻塞 session 上必须使用 `sftp_new_channel(session)` 创建 SFTP 会话（`sftp_new` 会直接报错）。
  2. **非阻塞让出与句柄安全**：传输文件必须设 `sftp_file_set_nonblocking(file)`；`sftp_aio_wait_*` 返回 `SSH_AGAIN` 时让出 `dopoll`，**下次必须使用同一 aio 句柄重试**；其余返回路径会释放句柄并置 `NULL`。封装层必须强制校验句柄非空（避免无效句柄导致 `wait_*` 永不返回）。
  3. **必须阻塞的控制指令**（如 `sftp_readdir` / `sftp_stat`）：按 `ssh_event_remove_session(event, session)` → 临时 `ssh_set_blocking(session, 1)` → 执行 → 恢复 `ssh_set_blocking(session, 0)` → `ssh_event_add_session(event, session)` 的短事务模式执行。
* **跨线程交互弹窗**：后台遇到未知 HostKey 或 2FA 时，通过 `std::promise<AuthResult>` 发信号让 UI 弹出模态框，后台在 `future.get()` 上挂起等待唤醒。

## 5. C++ 核心引擎模块设计规范

### 5.1 SSH Config 加载 (`config_loader.hpp`)

* **基线解析**：直接调用 `libssh` 原生 `ssh_options_parse_config` + `SSH_OPTIONS_PROCESS_CONFIG` 读取 `~/.ssh/config`（天然支持 `Include` 与通配符）。
* **应用层管理**：自研部分仅负责 UI 分组管理、自定义元数据与 SQLite 持久化；绝不直接覆写用户原有 `~/.ssh/config`。

### 5.2 认证矩阵、指纹校验与多跳跳板机 (`known_hosts.hpp`, `jump_chain.hpp`)

* **主机指纹校验（已逐行核验）**：
  * 启用 `SSH_OPTIONS_KNOWNHOSTS` 与 `SSH_OPTIONS_STRICTHOSTKEYCHECK`（设为 `ASK` 实现 TOFU；此模式下 `ssh_connect` 对未知主机返回 `SSH_OK`）。
  * 连接后调用 `ssh_get_server_publickey` → `ssh_get_publickey_hash(SSH_PUBLICKEY_HASH_SHA256)` + `ssh_get_fingerprint_hash()` 生成指纹，再由 `ssh_session_is_known_server` 分支判断。
  * `SSH_KNOWN_HOSTS_UNKNOWN` 弹窗确认后调用 `ssh_session_update_known_hosts`；`SSH_KNOWN_HOSTS_CHANGED` / `OTHER` 强制阻断并弹出红色高危 MITM 警告。
* **认证顺序**：
  1. 系统 SSH Agent（**Windows 命名管道 `\\.\pipe\openssh-ssh-agent` / Pageant 需在 Phase 2 早期做前置 Spike 实测**，若不支持则优雅回退）。
  2. 公钥认证（支持 Passphrase 弹窗与 `qt6keychain` 记忆）。
  3. `Keyboard-Interactive`（动态透传服务端 2FA/OTP 提示）。
  4. 密码认证（支持从系统密钥链读取）。
* **多跳跳板机（`ProxyJump` 平台分流）**：
  * **POSIX (macOS/Linux)**：优先使用 `libssh` 原生 `SSH_OPTIONS_PROXYJUMP`。
  * **Windows**（`libssh` Windows 构建禁用了依赖 fork/exec 的 `PROXYJUMP`/`PROXYCOMMAND`）：在跳板机 `ssh_session` 上打开 `direct-tcpip` 通道指向下一跳 -> 通过**本地回环 TCP socket pair**（`127.0.0.1:0`）泵送数据 -> 通过 `SSH_OPTIONS_FD` 注入下一跳 `ssh_session`。
  * **关键红线**：使用 `SSH_OPTIONS_FD` 时**必须同时设置 `SSH_OPTIONS_HOST`**（`known_hosts` 查找键），且自 `libssh` 0.10 起**调用方必须自行关闭注入的 fd**。
* **断线保活**：使用原生 `SSH_OPTIONS_SERVER_ALIVE_INTERVAL`（如 30s）与 `SSH_OPTIONS_SERVER_ALIVE_COUNT_MAX`。

### 5.3 隧道引擎 (`tunnel_engine.hpp`)

基于 `Boost.Asio` 线程池 + `libssh` `ssh_connector`（Asio 线程绝不触碰 `libssh` 对象）：

* **Local (`-L`)**：`asio::ip::tcp::acceptor` 监听本地端口 -> 调用 **`ssh_channel_open_forward`**（`direct-tcpip`）打开远端目标通道 -> `ssh_connector` 双向泵送。
* **Remote (`-R`)**：调用 `ssh_channel_listen_forward(session, addr, port, &bound_port)` 注册远端监听 -> 远端客户端连入时，**优先通过 0.11+ 事件驱动回调 `channel_open_request_forwarded_tcpip_function` 接收 channel**（注：`ssh_channel_open_forward_port` 语义为阻塞式“接受” `forwarded-tcpip` channel，等价于 `ssh_channel_accept`，并非主动打开） -> `asio` 发起连接到 `-R` 指定的**本地目标端口** -> `ssh_connector` 桥接 channel ↔ asio socket -> 拆除时调用 `ssh_channel_cancel_forward`。
* **Dynamic (`-D` / SOCKS5)**：实现 RFC 1928 SOCKS5 握手（No-Auth，支持 IPv4/IPv6/Domain `CONNECT`）-> `ssh_channel_open_forward` -> `ssh_connector` 转发。
* **监控与自愈**：每秒统计各隧道 `bytes_in`/`bytes_out`/`active_connections`；断线重连后自动重建开启中的隧道。

### 5.4 SFTP 异步流水线 (`sftp_pipeline.hpp`)

* **非阻塞流水线模式**：通过 `sftp_new_channel(session)` 创建会话，对每个传输文件调用 `sftp_file_set_nonblocking(file)`。在 `SessionThread` 事件循环的 `pump_sftp_aio()` 中：连续调用 `sftp_aio_begin_read/write` 填满滑动窗口 -> 轮转调用 `sftp_aio_wait_read/write`，若返回 `SSH_AGAIN` 则立即让出给 `ssh_event_dopoll` 并在下一轮用**同一 aio 句柄**重试；完成后回收并补充新块。封装层必须对 aio 句柄做非空校验。
* **动态块大小**：严禁硬编码 64KB。启动传输前探测 `sftp_limits()->max_read_length` / `max_write_length`，取 `min(64KB, server_limit)`；在途窗口默认 32~64，以实测基准调优。

### 5.5 Hybrid `exec` 能力探测 (`exec_prober.hpp`)

会话建立后静默探测 `exec` 通道权限：

* **支持 `exec` 时**：`du -sb`/`du -sk` 算目录大小、`find` 远端搜索、`tar -czf -` 流式打包拉取小文件目录、`sudo -S tee <path> > /dev/null` 提权保存。
* **不支持 `exec` 时**：自动降级为纯 SFTP 递归实现。
* **命令注入红线**：所有传入 `exec` 的路径参数**必须**经过 POSIX Shell 单引号转义函数（将 `'` 替换为 `'\''`，首尾包裹 `'`）。

### 5.6 传输队列与断点续传 (`transfer_queue.hpp`)

* 支持排队、暂停、基于 SFTP `offset` 断点续传、取消、令牌桶限速。
* 冲突策略：`OVERWRITE` | `SKIP` | `RENAME` | `OVERWRITE_IF_NEWER`（支持“应用到全部”）。
* SQLite 持久化未完成任务，崩溃重启后可一键续传；每 200ms 节流向 UI 发射一次进度信号。

### 5.7 在线编辑器服务 (`editor_service.hpp` & `code_editor_win.hpp`)

1. **打开预检**：先 `sftp_stat` 检查大小，再拉取前 8KB 检测 `\0` 与非打印字符比例判断是否为二进制（图片直接弹窗预览，其他提示十六进制只读或下载）。
2. **双模式加载**：
   * **可编辑模式（< 10MB）**：全量加载进 `QPlainTextEdit`，支持编码探测（`uchardet`）、LF/CRLF 无损保留、语法高亮（Phase 3）。
   * **大文件只读流式模式（>= 10MB）**：严禁一次性 `setPlainText`！切入**窗口化/分页加载视图**（关闭高亮与行号，建立行偏移索引 + 视口窗口按需拉取，日志模式配合 `setMaximumBlockCount` 与 `tail -f` 追踪）。
3. **防覆盖与安全保存**：打开时记录 `mtime` 与 `size`，保存前再次 `stat`，若远端变更则弹出 Diff 对比；写入优先同目录 `.filename.sshfm.tmp`（保留原 `chmod` 权限）后 `rename`，目录无写权限时回退原地覆写。

## 6. 原生 GUI 与分平台拖拽策略

### 6.1 拖拽下载策略矩阵

| 交互场景 | MVP（Phase 1 / Phase 2 初） | 目标形态（Phase 2 末） |
| :--- | :--- | :--- |
| **双栏内部互拖（主推）** | **全平台零临时文件**（本地 `QFileSystemModel` ↔ 远程 `RemoteFsModel`），支持任意大小文件夹与断点续传 | 同左 |
| **OS 拖入软件上传** | 全平台标准 `dragEnterEvent` / `dropEvent` 解析 `QMimeData::urls()` 投入传输队列 | 同左 |
| **Windows 拖出到桌面** | 临时文件预拉取 + `QMimeData::setUrls`（降级方案） | **Phase 2 专项**：绕过 `QDrag`，原生 COM 实现 `IDataObject`（`CFSTR_FILEDESCRIPTORW` + `CFSTR_FILECONTENTS` + `IStream`）+ `DoDragDrop` 延迟渲染 |
| **macOS 拖出到桌面** | 临时缓存 + URL / 右键“下载到...” | 同左（放弃 `NSFilePromiseProvider` 桥接，规避死锁风险） |
| **Linux 拖出到桌面** | 小文件临时缓存 + `text/uri-list`；大文件/文件夹右键下载 | 同左（受限于 XDND/Wayland 协议） |

### 6.2 视图与交互避坑细节

* **Windows 拖拽生命周期红线**：`QDrag::exec` 与 `DoDragDrop` 在 Windows 上会开启嵌套消息循环，可能导致拖拽中触发 Qt 对象销毁而 `qFatal`。**起拖操作必须通过 `QMetaObject::invokeMethod(..., Qt::QueuedConnection)` 异步触发**，并在拖拽期间保护模型生命周期。
* **十万级大目录**：使用扁平 `QAbstractItemModel` + 连续 `std::vector` 存储 + `beginInsertRows` 分批插入 + `QTreeView::setUniformRowHeights(true)`；严禁使用 `QStandardItemModel` 或全量 `beginResetModel`。
* **非法 UTF-8 文件名**：`RemoteFsModel` 必须保留原始 `std::string raw_name` 用于所有 SFTP 请求，仅在展示层容错转码。
* **软链接安全**：区分 `stat` 与 `lstat`；删除软链接仅调用 `sftp_unlink`，绝不递归删除指向的目标目录。

## 7. 子智能体分阶段执行清单（v2.1 Roadmap）

### Phase 0：空白环境初始化、工程骨架与 CI

1. **Windows 工具链安装（winget 稳妥版）**：
   ```powershell
   # 1) VS 2022 Build Tools + VCTools + Windows 11 SDK
   winget install -e --id Microsoft.VisualStudio.2022.BuildTools --accept-package-agreements --override "--add Microsoft.VisualStudio.Workload.VCTools --includeRecommended --add Microsoft.VisualStudio.Component.Windows11SDK.26100 --quiet --wait --norestart"

   # 2) CMake + Ninja（若 CMake 4.x 与 vendored 旧脚本不兼容，改用 --version 3.31.8）
   winget install -e --id Kitware.CMake Ninja-build.Ninja

   # 3) vcpkg (manifest 模式)
   git clone https://github.com/microsoft/vcpkg C:\vcpkg
   C:\vcpkg\bootstrap-vcpkg.bat

   # 4) Qt 6（锁定主镜像现存稳定版 6.10 或 6.11，避免 6.8 archive 与 6.12 aqt master 依赖）
   #    aqt install-qt windows desktop 6.10.x win64_msvc2022_64 --modules qtsvg qtimageformats
   ```
2. **仓库骨架**：建立根 `CMakeLists.txt`、`vcpkg.json`（纯非 Qt 依赖）、`third_party/` 目录、以及 `src/core` 与 `src/ui` 分层，接入 `spdlog`。
3. **CI 冒烟**：配置 GitHub Actions 三平台构建，统一使用 **`jurplel/install-qt-action@v4`**（显式锁定 Qt 6.10/6.11；Ubuntu **弃用** `apt` 的 `qt6-base-dev` 因其仅 6.4.2；macOS 显式钉 `arm64`/`x64` runner 标签）。

### Phase 1：最小可用闭环（MVP）

1. **T1.1 会话统一事件循环（核心）**：实现 `SessionThread`（非阻塞 `ssh_event_dopoll` + 短事务阻塞控制 + 非阻塞 `sftp_aio` 泵 + `promise/future` 弹窗桥接），**必须附带单元测试（含慢速/高延迟链路模拟与 `SSH_AGAIN` / 句柄非空校验）**。
2. **单跳连接与安全**：密码/公钥认证；`known_hosts` TOFU 确认（`STRICTHOSTKEYCHECK=ASK` + `ssh_get_server_publickey`）+ 红色 MITM 阻断弹窗。
3. **SFTP 与模型**：基础 `list`/`stat`/`mkdir`/`rename`/`delete`/`chmod`；扁平 `RemoteFsModel`（分批插入 + `raw_name` 保留）。
4. **基础 GUI**：单栏文件视图、面包屑、基础配置侧栏、右键菜单与快捷键；OS 拖入上传 + 右键下载。
5. **基础编辑器**：`QPlainTextEdit` 打开/编辑/保存 + 8KB 二进制预检 + 大文件（>=10MB）拦截提示 + `mtime` 冲突检测雏形。
* **验收标准**：原生窗口连上 Linux 服务器，流畅浏览目录、拖入上传、双击编辑保存文本文件，全程 UI 无卡顿，无跨线程调用 `libssh`。

### Phase 2：高级 SSH、双栏视图、异步流水线与原生拖出

1. **配置与高级认证**：`ssh_options_parse_config` 导入 + 分组/SQLite；`Keyboard-Interactive` (2FA) 弹窗；**前置 Spike 实测 Windows SSH Agent（命名管道/Pageant）**。
2. **多跳与隧道**：`jump_chain`（POSIX 原生 / Windows `direct-tcpip` + 回环 TCP + `SSH_OPTIONS_FD`）；`tunnel_engine`（`Boost.Asio` + `ssh_connector` 实现 `-L`/`-R`/`-D` SOCKS5，`-R` 优先事件驱动回调）+ `tunnel_dock` 监控与断线自愈。
3. **SFTP 性能升级**：完善非阻塞 `sftp_pipeline`（`sftp_new_channel` + `sftp_file_set_nonblocking` + `sftp_limits` 动态块大小）并建立实测基准。
4. **双栏与传输队列**：上线**双栏模式（本地 ↔ 远程）**、`transfer_dock`（暂停/断点续传/令牌桶限速/冲突策略/SQLite 崩溃恢复）。
5. **Windows 拖出专项**：实现 `win_drag_source.hpp`（原生 COM `IDataObject` 延迟渲染 + queued 起拖保护）；Linux/macOS 保持降级策略。
* **验收标准**：读取 `~/.ssh/config` 经跳板机+2FA 连接内网机，开启 SOCKS5 隧道，双栏或 Windows 拖出桌面高速传输文件夹并支持暂停续传，且传输期间隧道无停摆。

### Phase 3：极致打磨、随行终端与跨平台打包

1. **凭据与 Exec 增强**：Vendoring `third_party/qtkeychain`（`qt6keychain`，`BUILD_TRANSLATIONS=OFF`）；实现 `exec_prober`（`du`/`find`/`tar`/`sudo tee` + POSIX 单引号转义 + 无 exec 自动降级）。
2. **编辑器终极版**：接入 `uchardet` + LF/CRLF 无损 + 语法高亮（`KSyntaxHighlighting` vendoring 或 `QScintilla`）+ Diff 对比 + 原子保存 + **10MB+ 大文件窗口化流式只读查看器（含 `tail -f`）**。
3. **随行终端**：Vendoring `third_party/libvterm`（neovim fork 锁定 commit）+ 自绘 `QWidget` 渲染器 + `pty_channel` 复用当前会话与目录。
4. **打包发布**：深/浅主题、SVG 高 DPI、系统托盘与关闭保护；基于 `qt_generate_deploy_qt_app_script` + CPack（NSIS/DMG）+ `linuxdeploy`（AppImage）配置 GitHub Actions 自动化发布。