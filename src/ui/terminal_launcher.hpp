#pragma once

// ============================================================================
// 外部终端启动器（PowerShell / Windows Terminal / CMD / Tabby / 自定义）
//
// 配置持久化在 ProfileStore 的 app_settings 表：
//   - terminal_preset: "powershell" | "wt" | "cmd" | "tabby" | "custom"
//   - terminal_exec_path: 可选自定义可执行文件路径覆盖（空 = 自动探测）
//   - terminal_args_template: 可选参数模板（支持 {ssh_cmd} / {title} 占位符）
// ============================================================================

#include <QString>

#include "ui/session_controller.hpp"

namespace sshfm::core::profile {
class ProfileStore;
}

namespace sshfm::ui {

enum class TerminalPreset {
    PowerShell,
    WindowsTerminal,
    Cmd,
    Tabby,
    Custom,
};

struct TerminalSettings {
    TerminalPreset preset = TerminalPreset::PowerShell;
    QString customExecutable;
    QString argsTemplate;
};

QString terminalPresetKey(TerminalPreset preset);
TerminalPreset terminalPresetFromKey(const QString& key);
QString terminalPresetDisplayName(TerminalPreset preset);

TerminalSettings loadTerminalSettings(const core::profile::ProfileStore* store);
bool saveTerminalSettings(core::profile::ProfileStore* store,
                          const TerminalSettings& settings,
                          QString& errorOut);

/// 构造可读的系统 ssh 命令行（优先使用 ~/.ssh/config 别名 `ssh <alias>`，否则拼装
/// `-p` / `-J` / `-i` / `user@host`）；remoteDir 非空时附加 `-t` 并自动 `cd` 到该目录。
QString buildSshCommand(const ConnectParams& params,
                        const QString& remoteDir,
                        bool forPowerShell);

/// 自动探测或解析终端可执行文件路径；找不到时返回空串。
QString resolveTerminalExecutable(const TerminalSettings& settings);

/// 构造终端启动参数（供设置对话框预览与实际启动共用）。
QString buildTerminalArguments(const TerminalSettings& settings,
                               const ConnectParams& params,
                               const QString& remoteDir,
                               const QString& windowTitle);

/// 查找或生成 SSH_ASKPASS 辅助程序（优先同目录 sshfm-askpass.exe）。
QString resolveAskpassExecutable();

/// 将 UTF-8 字符串编码为纯 ASCII Base64。
QString encodeUtf8Base64(const std::string& text);

/// 启动外部终端并自动执行 SSH 连接远端（remoteDir 非空时自动 cd 到该目录）。
bool launchExternalTerminal(const TerminalSettings& settings,
                            const ConnectParams& params,
                            const QString& remoteDir,
                            QString& errorOut);

} // namespace sshfm::ui
