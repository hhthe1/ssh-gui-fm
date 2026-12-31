# ssh-gui-fm

**简体中文** | [English](README.en.md)

轻量、现代的 **SSH / SFTP 远程文件管理器与代码编辑器**——基于 **C++20 + Qt 6 Widgets + libssh** 原生构建。纯本地运行，无需在远程服务器安装任何 agent。

- **当前版本**：`v0.5.0`
- **当前平台**：Windows 10 / 11 x64（核心层 `src/core` 零 Qt 依赖，保留跨平台演进架构）
- **许可证**：[![License: MITNC-1.1](https://img.shields.io/badge/License-MITNC--1.1-red.svg)](https://github.com/the-shop/mitnc/blob/v1.1/LICENSE) — **MIT + No Capture License (`MITNC-1.1`)**，见 [LICENSE](LICENSE)（允许商用、修改与分发；仅排除符合条款所列行为的 AI 实验室，并保留 EU 2019/790 Art. 4(3) TDM 权利）

## 主要功能

- **连接与安全**
  - 支持多跳 `ProxyJump`（自动递归解析 `~/.ssh/config` 跳板链）
  - 完整支持 OpenSSH `HostKeyAlias`（兼容含下划线别名，解决同内网 IP 误报 `CHANGED`）
  - 严格 `known_hosts` TOFU 校验与 MITM 硬阻断
  - 多级密码分别持久化至 Windows 凭据管理器（SQLite 不存明文），支持启动自动连接与一键停止连接
  - **自动续连**（「文件 → 设置 → 常规」，默认 15 秒）：周期探测连接存活（`SessionThread` 状态、`ssh_is_connected` / `ssh_send_ignore` 及空闲期轻量 `sftp_stat(".")` 双向往返），意外断线后自动重连并恢复当前远端目录；遇主机密钥异常或手动断开立即停止重连
- **文件管理**
  - 左侧可折叠三标签整合栏：`站点管理` / `本地` / `远端`（含滑入/收起动画与内置 HiDPI SVG 矢量图标）
  - 双栏双向拖拽传输、异步 AIO 滑窗并发管道、传输队列进度与失败重试
  - **可选传输引擎**：内置 `libssh SFTP` 异步滑窗（默认）与系统 `scp.exe`（OpenSSH），可在「文件 → 设置 → 常规」中随时切换，自动复用多跳凭据与实时进度
  - **SSH 隧道管理**（「文件 → SSH 隧道...」）：基于已保存配置或 `~/.ssh/config` 创建本地（`-L`）/ 远程（`-R`）端口转发，启动自动创建、失败弹窗提示，支持 Win32 Job Object 整树回收与多开互斥保护
  - **配置导出与导入**（「文件 → 导出配置...」/「导入配置...」）：导出 `.sshfm-backup` JSON 备份包，可选打包站点配置、书签、SSH 隧道、应用设置、Windows 凭据（默认不勾选）、系统 `~/.ssh/config` 与公私钥文件（默认不勾选）；支持基于 Windows 原生 CNG（PBKDF2-HMAC-SHA256 100,000 次 + AES-256-GCM）的可选密码加密与导入冲突跳过/自动 `.bak` 备份
  - **多开并发稳定**：SQLite WAL + 5s `busy_timeout`、隧道跨窗口互斥锁、副实例独立日志文件
  - **GitHub 自动更新**（启动静默检查 /「帮助 → 检查更新...」）：语义化版本对比、带进度下载、可选 SHA-256 校验与自动重启覆盖安装
  - 精简双列视图（名称 80% / 大小 20%），完整元信息悬停显示
  - 远端右键 `zip` 压缩与 `unzip` / `tar` 解压、权限修改（`chmod`）、常用路径书签
  - 本地与远端即时筛选 + 递归检索（远端调用 `find`，本地使用 `QDirIterator`）
  - 退出后自动记住本地目录、左侧标签页及各站点的远端目录
- **内置现代化多标签代码编辑器与图片预览**
  - 右侧面板支持 **VS Code 风格多标签页**同时打开多个本地/远端文件（拖拽排序、中键关闭、右键关闭其他/右侧/全部、`Ctrl+W` / `Ctrl+Tab`、自动去重聚焦、退出逐项确认未保存修改）
  - 每个标签独立维护撤销/重做、光标、滚动、语法高亮与未保存状态（`Ctrl+S` 保存，保留 UTF-8 BOM 与 CRLF/LF 行尾）
  - 自动识别 23 种编程语言/配置格式（C/C++、Java、Python、JS/TS、Go、Rust、C#、Shell、PowerShell、CMake、JSON、YAML、TOML/INI、HTML/XML、CSS/QSS、SQL、Markdown 等）
  - 行号栏、当前行高亮、括号配对高亮、彩虹括号、智能缩进、`Ctrl+F` 查找高亮
  - **全局主题引擎与多语言**（「文件 → 设置 → 主题」）：浅色（One Light）/ 深色（One Dark）/ 自定义全局配色，覆盖整个软件界面；支持编辑窗口与侧边栏背景图及透明度、窗口整体透明度；支持 **简体中文 / English** 内嵌语言包一键切换（保存后重启完整生效）
  - 图片阅览支持 PNG / JPG / GIF / BMP / WebP / ICO / TIFF / SVG，透明棋盘格衬底与缩放控制
- **一键外部终端**
  - 工具栏一键打开外部终端（支持 PowerShell / Windows Terminal / CMD / Tabby / 自定义）
  - 自动连接当前 SSH 会话并 `cd` 至当前远端目录
  - 附带零依赖原生 `sshfm-askpass.exe`（31 KB），通过内存纯 ASCII Base64 环境变量向 OpenSSH 自动填密（支持多级跳板，磁盘零明文）

## 架构概览

```text
src/
  core/       纯 C++20 业务层（零 Qt 依赖）：libssh 会话循环、多跳 ProxyJump、SFTP AIO 管道、远端 exec、SQLite 配置与 Windows 凭据存储
  ui/         Qt 6 Widgets 表现层：主窗口、站点侧栏、本地/远端文件面板、代码编辑器与语法高亮、外部终端启动器
  askpass/    零依赖原生 SSH_ASKPASS 控制台辅助程序（sshfm-askpass.exe）
tests/        core 单元测试、Qt 模型/界面测试与集成测试
docs/         规格文档、调研报告与分阶段施工日志
tools/        Windows 一键构建脚本（build.ps1）
```

## 从源码构建（Windows）

前置：VS 2022 BuildTools（C++ x64 + Windows 11 SDK）、CMake ≥ 3.22、Ninja、vcpkg（`C:\vcpkg`）、Qt 6.11.3（`C:\Qt\6.11.3\msvc2022_64`）。

```powershell
# 一键构建（推荐）
powershell -ExecutionPolicy Bypass -File tools\build.ps1 -NoSmoke

# 打包独立发布目录（保持 build\ 纯净，勿在 build\ 中运行 windeployqt）
New-Item -ItemType Directory -Force dist | Out-Null
Copy-Item build\ssh-gui-fm.exe, build\sshfm-askpass.exe dist\ -Force
C:\Qt\6.11.3\msvc2022_64\bin\windeployqt.exe --release dist\ssh-gui-fm.exe
```

## 运行与发布包

在 GitHub Release 提供两种安装包：
- **安装版（推荐）**：`ssh-gui-fm-v0.5.0-win64-setup.exe`（Inno Setup，支持开始菜单/桌面快捷方式、干净卸载并保留 `%APPDATA%\ssh-gui-fm\` 配置）
- **便携版**：`ssh-gui-fm-v0.5.0-win64.zip` 解压后直接双击 `ssh-gui-fm.exe` 即可运行（请保持 `sshfm-askpass.exe` 与 DLL 文件在同一目录）

## 安全说明

- 所有密码仅存储在系统 Windows Credential Manager，绝不写入数据库或日志文件。
- 外部终端自动填密仅通过一次性进程环境变量传递给 `sshfm-askpass.exe`，并在 `ssh` 退出后立即清除。
- 主机密钥校验遇 `CHANGED` / `OTHER` 无条件阻断连接，防止中间人攻击。
