#pragma once

// ============================================================================
// 系统 scp.exe 传输引擎（与内置 libssh SFTP 并列，可在设置中切换）
//
// 特点：
//   - 通过 QProcess 异步执行系统 scp.exe（零 shell 拼接，中文/空格/特殊字符保真）；
//   - 复用 sshfm-askpass.exe 通过子进程独立环境变量传递多级跳板 Base64 凭据
//     （磁盘零明文，父进程环境不受污染）；
//   - 支持文件与目录（-r）、ProxyJump（-J）、HostKeyAlias 与端口（-P）。
// ============================================================================

#include <QProcess>
#include <QString>
#include <QStringList>

#include <functional>

#include "ui/session_controller.hpp"

namespace sshfm::core::profile {
class ProfileStore;
}

namespace sshfm::ui {

enum class TransferMode {
    Sftp,  // 默认：内置 libssh SFTP（异步 AIO 滑窗管道）
    Scp,   // 可选：调用系统 scp.exe
};

QString transferModeKey(TransferMode mode);
TransferMode transferModeFromKey(const QString& key);
QString transferModeDisplayName(TransferMode mode);

TransferMode loadTransferMode(const core::profile::ProfileStore* store);
bool saveTransferMode(core::profile::ProfileStore* store,
                      TransferMode mode,
                      QString& errorOut);

/// 查找系统 scp.exe 路径；找不到返回空串。
QString findScpExecutable();

/// 构造 scp.exe 参数列表（不含可执行文件本身）。
QStringList buildScpArguments(const ConnectParams& params,
                              bool isUpload,
                              bool isDirectory,
                              const QString& localPath,
                              const QString& remotePath);

/// 构造仅作用于 scp.exe 子进程的环境变量（按需注入 sshfm-askpass.exe 凭据）。
QProcessEnvironment buildScpEnvironment(const ConnectParams& params);

/// 启动异步 scp.exe 传输任务；调用方可通过返回的 QProcess* 触发 kill() 取消。
/// onFinished(ok, exitCode, errorText) 在主线程触发。
QProcess* startScpTransfer(QObject* parent,
                           const ConnectParams& params,
                           bool isUpload,
                           bool isDirectory,
                           const QString& localPath,
                           const QString& remotePath,
                           std::function<void(bool ok, int exitCode, const QString& errorText)> onFinished);

} // namespace sshfm::ui
