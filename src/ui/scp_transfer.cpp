#include "ui/scp_transfer.hpp"
#include "ui/terminal_launcher.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>

#include "core/profile/profile_store.hpp"

namespace sshfm::ui {

namespace {

constexpr const char* kKeyTransferMode = "transfer_mode";

QString expandLeadingTildeLocal(const QString& path) {
    if (path.startsWith(QStringLiteral("~/")) || path.startsWith(QStringLiteral("~\\"))) {
        const QString home = QStandardPaths::writableLocation(QStandardPaths::HomeLocation);
        if (!home.isEmpty()) {
            return QDir::toNativeSeparators(home + path.mid(1));
        }
    }
    return QDir::toNativeSeparators(path);
}

} // namespace

QString transferModeKey(TransferMode mode) {
    return (mode == TransferMode::Scp) ? QStringLiteral("scp") : QStringLiteral("sftp");
}

TransferMode transferModeFromKey(const QString& key) {
    return (key.trimmed().toLower() == QLatin1String("scp")) ? TransferMode::Scp
                                                             : TransferMode::Sftp;
}

QString transferModeDisplayName(TransferMode mode) {
    return (mode == TransferMode::Scp)
               ? QCoreApplication::translate("sshfm::ui", "系统 scp.exe（OpenSSH）")
               : QCoreApplication::translate("sshfm::ui", "libssh SFTP（默认，异步滑窗）");
}

TransferMode loadTransferMode(const core::profile::ProfileStore* store) {
    if (store == nullptr) {
        return TransferMode::Sftp;
    }
    std::string err;
    const std::string val = store->getSetting(kKeyTransferMode, err);
    return val.empty() ? TransferMode::Sftp : transferModeFromKey(QString::fromStdString(val));
}

bool saveTransferMode(core::profile::ProfileStore* store,
                      TransferMode mode,
                      QString& errorOut) {
    if (store == nullptr) {
        errorOut = QCoreApplication::translate("sshfm::ui", "配置数据库不可用");
        return false;
    }
    std::string err;
    if (!store->setSetting(kKeyTransferMode, transferModeKey(mode).toStdString(), err).ok) {
        errorOut = QString::fromStdString(err);
        return false;
    }
    return true;
}

QString findScpExecutable() {
    const QString found = QStandardPaths::findExecutable(QStringLiteral("scp.exe"));
    if (!found.isEmpty()) {
        return QDir::toNativeSeparators(found);
    }
#ifdef _WIN32
    const QString sys = QStringLiteral("C:\\Windows\\System32\\OpenSSH\\scp.exe");
    if (QFileInfo::exists(sys)) {
        return sys;
    }
#endif
    return {};
}

QStringList buildScpArguments(const ConnectParams& params,
                              bool isUpload,
                              bool isDirectory,
                              const QString& localPath,
                              const QString& remotePath) {
    QStringList args;
    if (isDirectory) {
        args << QStringLiteral("-r");
    }
    args << QStringLiteral("-o") << QStringLiteral("BatchMode=no");
    args << QStringLiteral("-o") << QStringLiteral("ConnectTimeout=20");
    args << QStringLiteral("-o") << QStringLiteral("ServerAliveInterval=15");
    args << QStringLiteral("-o") << QStringLiteral("ServerAliveCountMax=3");
    args << QStringLiteral("-o") << QStringLiteral("ClearAllForwardings=yes");

    QString target;
    if (!params.sshAlias.empty()) {
        target = QString::fromStdString(params.sshAlias);
    } else {
        if (params.port > 0 && params.port != 22) {
            args << QStringLiteral("-P") << QString::number(params.port);
        }
        if (!params.proxyJump.empty()) {
            args << QStringLiteral("-J") << QString::fromStdString(params.proxyJump);
        }
        if (!params.hostKeyAlias.empty()) {
            args << QStringLiteral("-o")
                 << QStringLiteral("HostKeyAlias=%1")
                        .arg(QString::fromStdString(params.hostKeyAlias));
        }
        if (!params.privateKeyPath.empty()) {
            args << QStringLiteral("-i")
                 << expandLeadingTildeLocal(QString::fromStdString(params.privateKeyPath));
        }
        const QString user = QString::fromStdString(params.username);
        const QString host = QString::fromStdString(params.host);
        target = user.isEmpty() ? host : (user + QLatin1Char('@') + host);
    }

    const QString remoteSpec = target + QLatin1Char(':') + remotePath;
    const QString nativeLocal = QDir::toNativeSeparators(localPath);
    if (isUpload) {
        args << nativeLocal << remoteSpec;
    } else {
        args << remoteSpec << nativeLocal;
    }
    return args;
}

QProcessEnvironment buildScpEnvironment(const ConnectParams& params) {
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    bool hasAnyHopSecret = false;
    QStringList mapEntries;
    auto addMapEntry = [&](const std::string& user, const std::string& host,
                           const std::string& pw) {
        if (host.empty() || pw.empty()) {
            return;
        }
        const std::string key = user.empty() ? host : (user + "@" + host);
        mapEntries << (encodeUtf8Base64(key) + QLatin1Char(':') + encodeUtf8Base64(pw));
    };
    for (const auto& hs : params.hopSecrets) {
        if (!hs.password.empty() && !hs.host.empty()) {
            hasAnyHopSecret = true;
            addMapEntry(hs.username, hs.host, hs.password);
        }
    }
    if (!params.password.empty()) {
        addMapEntry(params.username, params.host, params.password);
        addMapEntry(params.username, params.sshAlias, params.password);
        addMapEntry(params.username, params.hostKeyAlias, params.password);
    }
    if (params.password.empty() && !hasAnyHopSecret) {
        return env;
    }
    const QString askpass = resolveAskpassExecutable();
    if (askpass.isEmpty()) {
        return env;
    }

    if (askpass.endsWith(QLatin1String(".exe"), Qt::CaseInsensitive)) {
        if (hasAnyHopSecret || mapEntries.size() > 1) {
            env.insert(QStringLiteral("SSHFM_ASKPASS_MAP"),
                       mapEntries.join(QLatin1Char(';')));
        } else if (!params.password.empty()) {
            env.insert(QStringLiteral("SSHFM_ASKPASS_PW_B64"),
                       encodeUtf8Base64(params.password));
        }
    } else {
        QJsonObject mapObj;
        for (const auto& hs : params.hopSecrets) {
            if (!hs.password.empty() && !hs.host.empty()) {
                mapObj.insert(QString::fromStdString(hs.username + "@" + hs.host),
                              QString::fromStdString(hs.password));
            }
        }
        if (!params.password.empty()) {
            if (!params.host.empty()) {
                mapObj.insert(QString::fromStdString(params.username + "@" + params.host),
                              QString::fromStdString(params.password));
            }
            if (!params.sshAlias.empty()) {
                mapObj.insert(QString::fromStdString(params.username + "@" + params.sshAlias),
                              QString::fromStdString(params.password));
            }
            if (!params.hostKeyAlias.empty()) {
                mapObj.insert(QString::fromStdString(params.username + "@" + params.hostKeyAlias),
                              QString::fromStdString(params.password));
            }
        }
        if (hasAnyHopSecret) {
            env.insert(QStringLiteral("SSHFM_ASKPASS_MAP"),
                       QString::fromUtf8(QJsonDocument(mapObj).toJson(QJsonDocument::Compact)));
        } else if (!params.password.empty()) {
            env.insert(QStringLiteral("SSHFM_ASKPASS_PW"),
                       QString::fromStdString(params.password));
        }
    }
    env.insert(QStringLiteral("SSH_ASKPASS"), askpass);
    env.insert(QStringLiteral("SSH_ASKPASS_REQUIRE"), QStringLiteral("force"));
    env.insert(QStringLiteral("DISPLAY"), QStringLiteral("sshfm:0"));
    return env;
}

QProcess* startScpTransfer(
    QObject* parent,
    const ConnectParams& params,
    bool isUpload,
    bool isDirectory,
    const QString& localPath,
    const QString& remotePath,
    std::function<void(bool ok, int exitCode, const QString& errorText)> onFinished) {
    const QString scpExe = findScpExecutable();
    if (scpExe.isEmpty()) {
        if (onFinished) {
            onFinished(false, -1,
                       QCoreApplication::translate("sshfm::ui",
                                                   "未找到系统 scp.exe（请确认已安装 Windows OpenSSH 客户端）"));
        }
        return nullptr;
    }

    auto* proc = new QProcess(parent);
    proc->setProcessEnvironment(buildScpEnvironment(params));
    proc->setProcessChannelMode(QProcess::MergedChannels);
    // 关闭标准输入防止 OpenSSH/scp 意外等待交互输入导致永久挂起
    proc->setStandardInputFile(QProcess::nullDevice());

    auto output = std::make_shared<QByteArray>();
    auto finished = std::make_shared<bool>(false);
    QObject::connect(proc, &QProcess::readyReadStandardOutput, proc, [proc, output] {
        const QByteArray chunk = proc->readAllStandardOutput();
        if (chunk.isEmpty()) {
            return;
        }
        output->append(chunk);
        constexpr int kMaxOutput = 64 * 1024;
        if (output->size() > kMaxOutput) {
            output->remove(0, output->size() - kMaxOutput);
        }
    });
    QObject::connect(proc, &QProcess::errorOccurred, proc,
                     [proc, output, finished, onFinished](QProcess::ProcessError err) {
                         if (*finished || err != QProcess::FailedToStart) {
                             return;
                         }
                         *finished = true;
                         const QString msg = QCoreApplication::translate("sshfm::ui", "启动 scp.exe 失败：%1")
                                                 .arg(proc->errorString());
                         if (onFinished) {
                             onFinished(false, -1, msg);
                         }
                         proc->deleteLater();
                     });
    QObject::connect(
        proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), proc,
        [proc, output, finished, onFinished](int exitCode, QProcess::ExitStatus status) {
            if (*finished) {
                return;
            }
            *finished = true;
            output->append(proc->readAllStandardOutput());
            const bool ok = (status == QProcess::NormalExit && exitCode == 0);
            QString errText;
            if (!ok) {
                errText = QString::fromUtf8(*output).trimmed();
                if (errText.isEmpty()) {
                    errText = (status == QProcess::CrashExit)
                                  ? QCoreApplication::translate("sshfm::ui", "scp.exe 被中断或异常退出")
                                  : QCoreApplication::translate("sshfm::ui", "scp.exe 退出码 %1").arg(exitCode);
                }
            }
            if (onFinished) {
                onFinished(ok, exitCode, errText);
            }
            proc->deleteLater();
        });

    const QStringList args = buildScpArguments(params, isUpload, isDirectory, localPath, remotePath);
    proc->start(scpExe, args);
    return proc;
}

} // namespace sshfm::ui
