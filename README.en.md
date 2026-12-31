# ssh-gui-fm

[简体中文](README.md) | **English**

A lightweight, modern **SSH / SFTP remote file manager and code editor**, built natively with **C++20 + Qt 6 Widgets + libssh**. Runs purely locally—no remote agent required.

- **Current Version**: `v0.5.0`
- **Platform**: Windows 10 / 11 x64 (`src/core` has zero Qt dependency for future cross-platform portability)
- **License**: [![License: MITNC-1.1](https://img.shields.io/badge/License-MITNC--1.1-red.svg)](https://github.com/the-shop/mitnc/blob/v1.1/LICENSE) — **MIT + No Capture License (`MITNC-1.1`)**, see [LICENSE](LICENSE) (commercial use, modification, and distribution allowed; excludes only AI labs meeting the capture criteria and reserves EU 2019/790 Art. 4(3) TDM rights)

## Key Features

- **Connection & Security**
  - Multi-hop `ProxyJump` support (recursively expands `~/.ssh/config` jump chains)
  - Full OpenSSH `HostKeyAlias` support (including aliases with underscores, avoiding false `CHANGED` alerts on shared internal IPs)
  - Strict `known_hosts` TOFU verification and unconditional MITM blocking
  - Per-hop password persistence in Windows Credential Manager (never stored in plaintext SQLite), auto-connect on startup, and one-click cancel connection
  - **Auto-Reconnect** (**File → Settings → General**, default 15 s): periodically probes connection liveness (`SessionThread` status, `ssh_is_connected` / `ssh_send_ignore`, and lightweight idle `sftp_stat(".")` round-trip), automatically reconnects on unexpected drops, and restores the current remote folder; immediately halts on manual disconnect or host key/MITM warnings
- **File Management**
  - Collapsible 3-tab left browser sidebar: `Sites` / `Local` / `Remote` (smooth slide animations + built-in HiDPI SVG icons)
  - Bidirectional drag-and-drop transfers, async SFTP AIO sliding-window pipeline, transfer queue progress, cancel, and retry
  - **Selectable Transfer Engine**: built-in `libssh SFTP` async pipeline (default) or system `scp.exe` (OpenSSH), switchable under **File → Settings → General**, reusing multi-hop credentials with live download progress
  - **SSH Tunnel Manager** (**File → SSH Tunnels...**): create local (`-L`) and remote (`-R`) port forwards from saved profiles or `~/.ssh/config`, auto-start on launch with failure alerts, full `ProxyJump` process-tree cleanup via Win32 Job Objects, and cross-window mutex protection
  - **Config Export & Import** (**File → Export Config...** / **Import Config...**): export a `.sshfm-backup` JSON archive with selectable profiles, bookmarks, SSH tunnels, app settings, Windows Credential Manager secrets (unchecked by default), system `~/.ssh/config`, and SSH key files (unchecked by default); supports optional password encryption via Windows CNG (PBKDF2-HMAC-SHA256 100,000 iterations + AES-256-GCM) and safe conflict handling (skip or overwrite with `.bak` backup)
  - **Multi-Instance Stability**: SQLite WAL mode with 5s `busy_timeout`, per-endpoint tunnel mutexes (`Running (other window)`), and per-PID secondary log files
  - **GitHub Auto-Updater** (silent check on launch / **Help → Check for Updates...**): semantic version comparison, progress bar download, SHA-256 verification, and in-place restart upgrade
  - Compact 2-column view (Name 80% / Size 20%) with full metadata tooltips on hover
  - Remote right-click `zip` compression and `unzip` / `tar` extraction, `chmod` permissions dialog, and remote path bookmarks
  - Instant filtering + recursive search for both local (`QDirIterator`) and remote (`find`) directories
  - Remembers last opened local folder, left tab, and per-site remote directory across restarts
- **Multi-Tab Code Editor & Image Preview**
  - **VS Code-style multi-tab editor** for simultaneous local/remote editing (drag reorder, middle-click close, right-click Close Others / Right / All, `Ctrl+W` / `Ctrl+Tab`, deduplicate open files, dirty confirmation on exit)
  - Independent undo/redo, cursor, scroll, syntax highlighting, and unsaved state per tab (`Ctrl+S` save, preserving UTF-8 BOM and CRLF/LF line endings)
  - Automatic language detection for 23 languages/formats (C/C++, Java, Python, JS/TS, Go, Rust, C#, Shell, PowerShell, CMake, JSON, YAML, TOML/INI, HTML/XML, CSS/QSS, SQL, Markdown, etc.)
  - Line number gutter, current-line highlight, bracket matching, rainbow brackets, smart indentation, and `Ctrl+F` find bar
  - **Global Theme Engine & i18n** (**File → Settings → Theme**): Light (One Light) / Dark (One Dark) / Custom palettes applied across the entire app; separate background images and opacity sliders for editor and sidebar, overall window opacity, and embedded **简体中文 / English** switcher (prompts to restart for full UI reload)
  - Image preview for PNG / JPG / GIF / BMP / WebP / ICO / TIFF / SVG with checkerboard transparency background and zoom controls
- **One-Click External Terminal**
  - Launch PowerShell, Windows Terminal (`wt`), CMD, Tabby, or any custom terminal from the toolbar
  - Automatically connects to the active SSH session and `cd`s into the current remote directory
  - Ships with zero-dependency native `sshfm-askpass.exe` (31 KB) passing credentials solely via in-memory Base64 environment variables (multi-hop supported, zero plaintext on disk)

## Architecture

```text
src/
  core/       Pure C++20 core (zero Qt): libssh session loop, multi-hop ProxyJump, SFTP AIO pipeline, remote exec, SQLite store & WinCredStore
  ui/         Qt 6 Widgets layer: MainWindow, SiteSidebar, Local/Remote panels, CodeEditor & syntax highlighter, terminal launcher, tunnels, auto-updater, embedded i18n
  askpass/    Zero-dependency native SSH_ASKPASS console helper (sshfm-askpass.exe)
tests/        Core unit tests, Qt model/UI tests, and integration tests
docs/         Specifications, notes, and phase build logs
tools/        Windows build script (build.ps1) & Inno Setup installer script (build_installer.ps1)
```

## Building from Source (Windows)

Prerequisites: VS 2022 BuildTools (C++ x64 + Windows 11 SDK), CMake ≥ 3.22, Ninja, vcpkg (`C:\vcpkg`), Qt 6.11.3 (`C:\Qt\6.11.3\msvc2022_64`).

```powershell
# Build (recommended)
powershell -ExecutionPolicy Bypass -File tools\build.ps1 -NoSmoke

# Deploy standalone folder (keep build\ clean; never run windeployqt inside build\)
New-Item -ItemType Directory -Force dist | Out-Null
Copy-Item build\ssh-gui-fm.exe, build\sshfm-askpass.exe dist\ -Force
C:\Qt\6.11.3\msvc2022_64\bin\windeployqt.exe --release dist\ssh-gui-fm.exe

# Optional: build Inno Setup installer
powershell -ExecutionPolicy Bypass -File tools\build_installer.ps1
```

## Downloads & Installation

Two packages are published on [GitHub Releases](https://github.com/hhthe1/ssh-gui-fm/releases):
- **Installer (recommended)**: `ssh-gui-fm-v0.5.0-win64-setup.exe` (Inno Setup; Start Menu / optional desktop shortcut, clean uninstall preserving `%APPDATA%\ssh-gui-fm\`)
- **Portable**: `ssh-gui-fm-v0.5.0-win64.zip` — extract and run `ssh-gui-fm.exe` (keep `sshfm-askpass.exe` and all DLLs in the same folder)

## Security Notes

- Passwords and passphrases are stored exclusively in Windows Credential Manager—never in SQLite or logs.
- External terminal auto-login passes secrets only via short-lived process environment variables to `sshfm-askpass.exe` and clears them immediately when `ssh` exits.
- Host key mismatches (`CHANGED` / `OTHER`) unconditionally abort the connection to prevent MITM attacks.
