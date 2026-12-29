# Phase 0 施工日志

> 日期：2026-12-29 ｜ 状态：工具链与骨架完成，构建验证进行中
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

## 2. vcpkg 实装依赖版本（x64-windows）

| 包 | 版本 | 备注 |
|----|------|------|
| libssh | **0.12.2** [core,pcap,server] | 满足规格 ≥0.11；默认 features 含 pcap/server（构建结果待确认，pcap 若失败则在 vcpkg.json 收窄 features） |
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

## 4. 与规格书 v2.1 的偏差记录

| 规格条目 | 实际 | 说明 |
|---------|------|------|
| §2 Qt「锁定主镜像 6.10/6.11」 | 6.11.3 ✅ | 在锁定范围内；但获取需 aqt master 线（规格写作时未知） |
| §7 Phase 0.3「统一使用 install-qt-action@v4」 | 保留使用 ✅ | 但必须覆写 aqtversion/modules（见 §3 坑 3），已落实 |
| §2 libssh「>= 0.11.0」 | 0.12.2 ✅ | 新系列（含后量子 KEX），满足要求 |

## 5. 构建验证（2026-12-29 18:45 全部通过 ✅）

- ✅ **CMake 配置**：vcpkg toolchain（manifest 模式，安装树 `build/vcpkg_installed/`）+ `CMAKE_PREFIX_PATH=C:/Qt/6.11.3/msvc2022_64`；CMake 4.5.2 + Qt 6.11.3 + MSVC 14.44 全链路无兼容问题
- ✅ **Ninja 构建**：exit 0（AUTOMOC 正常；vcpkg applocal-deps 自动复制 spdlog.dll/fmt.dll 至 `build/`）
- ✅ **离屏冒烟**：`QT_QPA_PLATFORM=offscreen` + `SSH_GUI_FM_SMOKE=1` → **exit 0**；日志正确写入 `%APPDATA%\ssh-gui-fm\ssh-gui-fm.log`（UTF-8 无损：「SSH GUI FM 0.1.0 启动」「退出 (exiting), code=0」）
- 🔧 修复：`QStringLiteral(变量)` 宏误用 → `QString::fromLatin1(...)`（QStringLiteral 仅接受字符串字面量）

## 6. Git 记录

- `f4eb2f6` Phase 0: project skeleton - CMake + vcpkg manifest + Qt6 shell + CI smoke workflow
- `421b2d2` CI/README: align Qt acquisition with verified Phase 0 reality
- Phase 0 收尾提交（修复 QStringLiteral 误用 + 本验证记录；哈希见 git log）
