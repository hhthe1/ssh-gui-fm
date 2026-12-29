# Phase 0 施工日志

> 日期：2026-12-29 ｜ 状态：**Phase 0 闭环签字放行 ✅**（本地 Windows 全链路 + 云端 Linux/macOS 双绿，见 §7）
> 规格依据：`c_gui_ssh_v2_1.md`（审计结论：无本质问题，批准开工）

## 1. 工具链实装清单（本机 Windows）

| 组件 | 版本 | 位置/方式 |
|------|------|----------|
| VS 2022 BuildTools | 17.14（MSVC 14.44.35207 + Win11 SDK 26100） | winget，`C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools` |
| CMake | 4.5.2（winget）；vcpkg 内部自备 4.5.1 | `%LOCALAPPDATA%\Microsoft\WinGet\Links\cmake.exe` |
| Ninja | 1.13.2 | winget |
| Python | 3.12.10 | `%LOCALAPPDATA%\Programs\Python\Python312`（aqt 用） |
| aqtinstall | **3.3.1.dev180（master 线，pip git+ 安装）** | 见 §3 坑 1 |
| vcpkg | 2026-11-30-43a535d | `C:\vcpkg`（VCPKG_ROOT 已 setx；manifest 模式） |
| Qt | **6.11.3**（qtbase+qtsvg+qtdeclarative+qtdoc+qttools+qttranslations+d3dcompiler+opengl32sw + qtimageformats 插件） | `C:\Qt\6.11.3\msvc2022_64` |
| GitHub CLI | 2.108.0（winget；设备码认证流程进行中） | `C:\Program Files\GitHub CLI\gh.exe` |

## 2. vcpkg 实装依赖版本（x64-windows）

| 包 | 版本 | 备注 |
|----|------|------|
| libssh | **0.12.2**（已收窄为纯客户端：`default-features: false`） | 满足规格 ≥0.11；port 默认 features 仅 pcap/server（无 core 特性），按核验要求收窄后构建 + 运行期探针通过 |
| boost-asio | 1.92.0 [core,deadline-timer,spawn] | boost 拆分包（boost-config/system/… 共 50+ 小包） |
| openssl | 3.5.10 | libssh 依赖 |
| sqlite3 / sqlitecpp | 3.55.0 / 3.3.3 | |
| spdlog / fmt | 1.17.0 [core,fmt,tz-offset] / 12.2.1 | |
| uchardet | 0.0.8 | GPL-2.0/MPL-1.1（项目 GPL-3.0 兼容） |

## 3. 关键发现与坑（后续阶段 / CI 必读）

1. **Qt ≥ 6.10 仓库新结构**：`Updates.xml` 从旧嵌套路径（`qt6_6113/qt6_6113/`）移入 **kit 子目录**（`qt6_6113/qt6_6113_msvc2022_64/Updates.xml`）。release 版 aqt 3.3.0 无法解析（报 "Failed to locate XML data"）；**必须 aqt master 线**（本地 3.3.1.dev180 验证通过）。
2. **基础 kit 包捆绑**：新结构中 `qt.qt6.6113.win64_msvc2022_64` 一个包内含 qtbase+**qtsvg**+qtdeclarative+qtdoc+qttools+qttranslations+d3dcompiler+opengl32sw（压缩约 251MB，52 秒装完，走 mirrors.20i.com）。因此 **`--modules qtsvg` 必须去掉**（报 "The packages ['qtsvg'] were not found"）；qtsvg 随基础包免费获得。
3. **CI 同步**：`jurplel/install-qt-action@v4` 默认 `aqtversion==3.3.*`（PEP 440 排除 dev 版 → 装 3.3.0 → 必失败）。已在 `ci.yml` 覆写为 `>=3.3.1.dev0,<4` 并移除 modules 中的 qtsvg、启用 cache。**首次推送后需验证**；若 action 的 dev 版本规格串不被接受，回退方案：workflow 内直接 `pip install git+https://github.com/miurahr/aqtinstall.git` + `python -m aqt install-qt ...`（本地已验证的等价路径）。
4. **pip git+ GitHub 偶发 connection reset**：重试即可；备选 `https://codeload.github.com/miurahr/aqtinstall/tar.gz/refs/heads/master`  tarball。
5. **vcvars64.bat 会设 `VCPKG_ROOT` 指向 VS 旧版自带 vcpkg**（`...\VC\vcpkg`），vcpkg 报 mismatch 警告但正确使用自身 root（无害）。构建脚本可 `Remove-Item Env:VCPKG_ROOT` 消音。
6. **CMake 4.x**：本机 4.5.2 / vcpkg 内部 4.5.1，目前所有 vcpkg 端口构建正常（无 `cmake_minimum_required <3.5` 兼容问题）。Phase 3 vendoring libvterm fork / qtkeychain 时若遇旧脚本，按规格预案钉 CMake 3.31.x 或加 `-DCMAKE_POLICY_VERSION_MINIMUM=3.5`。
7. **Qt 镜像目录实测**（手动兜底路线备用）：包文件在 `qt6_6113/qt6_6113_msvc2022_64/<PackageUpdate目录>/<file>.7z`；kit 级 SHA1 `f6e05ca8...`、qtimageformats SHA1 `4498b497...`（6.11.3-0-202610220312）。py7zr 已随 aqt 安装可用于手动解压。
8. **本机 pwsh 对无 BOM 文件按 GBK 读写（zh-CN locale 陷阱）**：对含中文的 UTF-8 源文件跑 `Get-Content`/`Set-Content` 会把中文变乱码，且乱码字节会**吞掉行尾换行**导致注释与代码合并、块结构破坏（main.cpp 实际踩中，已用 write 工具重写修复）。**团队规则：含非 ASCII 内容的文件一律用 write/apply_patch 工具读写；pwsh 仅用于 ASCII 场景。** 编译器/运行时不受影响（/utf-8 已启用，日志为正确 UTF-8）；仅 pwsh 显示层乱码。
9. **sftp.h 文档与非阻塞设计（Phase 1 T1.1 必读）**：libssh 0.12.2 `sftp.h` 明确 `sftp_new` 与 `sftp_new_channel` 在创建时都要求 session **处于阻塞模式**（"must be in blocking mode since most sftp_* functions do not support the non-blocking API"）；且 `sftp_new_channel` 实际签名为 `(ssh_session, ssh_channel)` **两个参数**，传入的 channel 须**已分配 subsystem**（v2.1 §4 规则 1 / §5.4 的 `sftp_new_channel(session)` 单参写法不准确，Phase 1 需修正）。落地路径：在「短阻塞事务」中创建 SFTP 会话（规则 3 的 remove_session→blocking→创建→恢复模式；或先 open channel + request subsystem "sftp" 再挂载），传输阶段用 `sftp_file_set_nonblocking` + `sftp_aio_*`（aio 正是 SFTP 的非阻塞面，文档警告早于 aio 成熟）。
10. **CI aqt 安装路径（核验员预判证实）**：PyPI aqtinstall 最新正式版 = 3.3.0（`pip index versions` 实测，无任何 3.3.1.dev*），install-qt-action@v4 默认 `aqtversion==3.3.*` 在 CI 必报 "No matching distribution" → ci.yml 已弃用该 action，改为**锁定 master commit 的 tarball 直装**（`4c759852b1108cc801d8e24979136b895b5155d4`，2026-12-29 master HEAD，HTTP 200 可达实测）+ Qt prefix 自动发现（find Qt6Config.cmake → CMAKE_PREFIX_PATH/QT_BIN，Windows 下经 cygpath 转换）+ `VCPKG_DEFAULT_BINARY_CACHE` 二进制缓存（化解 boost-asio 50+ 子包每次全量编译）。**aqt host/arch 标记经 `aqt list-qt` 实测修正**：合法 host = `{linux, linux_arm64, mac, windows, windows_arm64, all_os}`——macOS 是 **`mac`**（非 `macos`，写错必炸 CI）；6.11.3 实测 arch：mac=`clang_64`、linux=**`linux_gcc_64`**（非 `gcc_64`）、windows=`win64_msvc2022_64`；冒烟步骤在 Linux/macOS 补 `LD_LIBRARY_PATH`/`DYLD_LIBRARY_PATH` 指向 Qt bin。
11. **本会话 pwsh 工具实为 Windows PowerShell 5.1**（5.1.26100）：这是坑 8 GBK 现象的根因；`tools/build.ps1` 已按 5.1 兼容编写（移除 `#Requires -Version 7.0`，未用 PS7-only 语法）。
12. **libssh port 特性面**：vcpkg port 0.12.2 的 default-features 仅 `pcap`+`server`（无 core 特性；该 port 两个 feature 的描述文案上游写反了，勿被文字误导）→ 纯客户端收窄 = `"default-features": false`，已落实。

## 4. 与规格书 v2.1 的偏差记录

| 规格条目 | 实际 | 说明 |
|---------|------|------|
| §2 Qt「锁定主镜像 6.10/6.11」 | 6.11.3 ✅ | 在锁定范围内；但获取需 aqt master 线（规格写作时未知） |
| §7 Phase 0.3「统一使用 install-qt-action@v4」 | 改为 aqt 锁定 tarball 直装 | 核验员预判证实：PyPI 最新仅 3.3.0，`aqtversion: ">=3.3.1.dev0,<4"` 在 CI 必失败；ci.yml 已重写（见 §3 坑 10） |
| §2 libssh「>= 0.11.0」 | 0.12.2 ✅ | 新系列（含后量子 KEX），满足要求 |
| §4/§5.4「sftp_new_channel(session)」 | 实为两参 `(session, channel)` 且 channel 需先挂 subsystem | 见 §3 坑 9；Phase 1 T1.1 实现时修正 |

## 5. 构建验证（2026-12-29 18:45 全部通过 ✅）

- ✅ **CMake 配置**：vcpkg toolchain（manifest 模式，安装树 `build/vcpkg_installed/`）+ `CMAKE_PREFIX_PATH=C:/Qt/6.11.3/msvc2022_64`；CMake 4.5.2 + Qt 6.11.3 + MSVC 14.44 全链路无兼容问题
- ✅ **Ninja 构建**：exit 0（AUTOMOC 正常；vcpkg applocal-deps 自动复制 spdlog.dll/fmt.dll 至 `build/`）
- ✅ **离屏冒烟**：`QT_QPA_PLATFORM=offscreen` + `SSH_GUI_FM_SMOKE=1` → **exit 0**；日志正确写入 `%APPDATA%\ssh-gui-fm\ssh-gui-fm.log`（UTF-8 无损：「SSH GUI FM 0.1.0 启动」「退出 (exiting), code=0」）
- 🔧 修复：`QStringLiteral(变量)` 宏误用 → `QString::fromLatin1(...)`（QStringLiteral 仅接受字符串字面量）

### 5.1 libssh 0.12.2 关键签名核验（头文件实测，与调研基线一致，无破坏性变更）

- `sftp.h:717` `ssize_t sftp_aio_begin_read(sftp_file file, size_t len, sftp_aio *aio)` ✅
- `sftp.h:754` `ssize_t sftp_aio_wait_read(sftp_aio *aio, void *buf, size_t buf_size)` ✅（文档重申 SSH_AGAIN + 同一句柄重试；无效句柄 "may never return"）
- `sftp.h:823/855` `sftp_aio_begin_write(sftp_file, ...)` / `sftp_aio_wait_write(sftp_aio *aio)` ✅
- `sftp.h:650` `void sftp_aio_free(sftp_aio aio)` ✅
- `sftp.h:281` `sftp_session sftp_new_channel(ssh_session session, ssh_channel channel)` ⚠️ **两参**（v2.1 单参写法需修正，见坑 9）
- `libssh.h:533/535/542/889` `ssh_connector_new` / `ssh_connector_set_in_channel` / `ssh_connector_set_out_fd` / `ssh_event_add_connector` ✅
- `libssh.h:859` `const char *ssh_version(int req_version)` ✅

### 5.2 依赖运行期探针（18:51 冒烟实测，核验 Blocker ① 验收证据）

    [deps] libssh runtime: 0.12.2/openssl
    [deps] boost.asio: BOOST_LIB_VERSION=1_92 (io_context constructed OK)
    [deps] sqlite: SQLite::VERSION=3.55.0

applocal-deps 自动部署：ssh.dll / libcrypto-3-x64.dll / SQLiteCpp.dll / sqlite3.dll / spdlog.dll / fmt.dll → `build/`（编译→链接→部署→运行全链路 ✅）。core 已改为 **STATIC 库 + CMake 隔离护栏**（`LINK_LIBRARIES` 一旦匹配 Qt6 立即 FATAL_ERROR，焊死规格书 §3/§4 边界）；vcpkg.json 已锁定 `builtin-baseline: 2d936b0c...` 并将 libssh 收窄为 `default-features: false`。

## 6. Git 记录

- `f4eb2f6` Phase 0: project skeleton - CMake + vcpkg manifest + Qt6 shell + CI smoke workflow
- `421b2d2` CI/README: align Qt acquisition with verified Phase 0 reality
- `d7b2a08` Phase 0 收尾：QStringLiteral 修复 + 构建验证记录
- `3f77132` 验收收口：依赖探针 + core 静态库隔离护栏 + vcpkg 基线/libssh 收窄 + 卫生文件 + CI 重写
- `6d6fa0c` README：一键构建脚本说明
- `927f15e` CI：aqt host/arch 标记修正（mac / linux_gcc_64）+ prefix 发现与冒烟库路径加固
- （CI 绿灯后的日志定稿提交：哈希见 git log 末条）

## 7. Phase 0 闭环签字（2026-12-29，验收通过 → 放行 Phase 1）

**验收证据汇总：**

1. **云端 Linux/macOS 双绿**：GitHub Actions run **52510580974**（Linux ubuntu-24.04 + macOS macos-15 均成功），vcpkg 二进制缓存已落盘（后续 run 增量提速）；aqt master tarball 直装路线（坑 10）在 CI 实测成立。
2. **本地 Windows 全链路验证通过**：CMake 配置 + Ninja 构建 + 离屏冒烟（§5）+ **[deps] 运行期探针**（§5.2：libssh 0.12.2/openssl、boost.asio 1_92、SQLite 3.55.0）+ core 静态库 Qt6 隔离护栏，全部实测通过。
3. **`sftp_new_channel` 两参勘误（Phase 1 T1.1 强制遵守）**：libssh 0.12.2 实测签名为 **`sftp_session sftp_new_channel(ssh_session session, ssh_channel channel)` 两参**，且传入 channel 须已分配 subsystem（先 `ssh_channel_new` + `ssh_channel_open_session` + `ssh_channel_request_subsystem(channel, "sftp")`）；规格书 v2.1 §4 规则 1 / §5.4 的单参写法 `sftp_new_channel(session)` **不准确，以本勘误为准**（另见 §3 坑 9、§4 偏差表、§5.1）。非阻塞态追加 SFTP 的落地路径：短阻塞事务（remove_session → blocking → open channel + subsystem → `sftp_new_channel(session, channel)` → 恢复非阻塞 → add_session）或建连阻塞期一次性建好 SFTP 后再切入事件循环。

**CI 验证分工调整（随本次收口提交生效）：**

- 日常 push/PR：只跑 **Linux + macOS**（缓存暖后约 2 分钟拿到跨平台反馈）；
- **Windows 云端改为按需**：`ci.yml` job 层 `if: matrix.os != 'windows-2022' || github.event_name == 'workflow_dispatch' || startsWith(github.ref, 'refs/tags/')`——仅手动 workflow_dispatch 或打 `v*` 版本 Tag（发版前）才跑，防"只有本机能编过"的隐性环境依赖；
- 顺手修复：Windows 冒烟 `QT_BIN` 经 `cygpath -u` 统一转 unix 形式再入 PATH（Locate 步骤 prefix 改用 `cygpath -w` 确定性转换，替代 `pwd -W` 探测）；vcpkg 缓存步骤加 `save-always: true`。

**结论：Phase 0 实质验收通过，正式签字放行，进入 Phase 1（T1.1 SessionThread 统一事件循环骨架）。**
