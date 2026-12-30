#include "ui/tunnel_manager.hpp"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>
#include <QTimer>

#include <spdlog/spdlog.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include <fstream>
#include <iterator>
#include <set>

#include "core/ssh/ssh_config.hpp"
#include "ui/scp_transfer.hpp"

namespace sshfm::ui {

namespace {

constexpr const char* kAliasPrefix = "alias:";

std::vector<core::ssh::SshConfigHost> readDefaultSshConfigHosts() {
    const std::string cfgPath = core::ssh::defaultSshConfigPath();
    if (cfgPath.empty()) {
        return {};
    }
    std::ifstream in(cfgPath, std::ios::binary);
    if (!in) {
        return {};
    }
    return core::ssh::parseSshConfig(
        std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>()));
}

const core::ssh::SshConfigHost* findSshHostByAlias(
    const std::vector<core::ssh::SshConfigHost>& hosts, const std::string& alias) {
    for (const auto& h : hosts) {
        if (h.alias == alias) {
            return &h;
        }
    }
    return nullptr;
}

QString expandLeadingTilde(const QString& path) {
    if (path.startsWith(QStringLiteral("~/")) || path.startsWith(QStringLiteral("~\\"))) {
        const QString home = QStandardPaths::writableLocation(QStandardPaths::HomeLocation);
        if (!home.isEmpty()) {
            return QDir::toNativeSeparators(home + path.mid(1));
        }
    }
    return QDir::toNativeSeparators(path);
}

QString tunnelDisplayLabel(const core::profile::SshTunnel& t) {
    if (!t.name.empty()) {
        return QString::fromStdString(t.name);
    }
    return formatTunnelSpec(t);
}

QString readErrorLogText(const QString& path) {
    if (path.isEmpty()) {
        return {};
    }
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        return {};
    }
    const QByteArray bytes = f.readAll();
    f.close();
    return QString::fromUtf8(bytes).trimmed();
}

void cleanupErrorLog(const QString& path) {
    if (!path.isEmpty()) {
        QFile::remove(path);
    }
}

#ifdef _WIN32
void* assignProcessToKillOnCloseJob(qint64 pid) {
    if (pid <= 0) {
        return nullptr;
    }
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (job == nullptr) {
        return nullptr;
    }
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION info = {};
    info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &info, sizeof(info))) {
        CloseHandle(job);
        return nullptr;
    }
    HANDLE hProc = OpenProcess(PROCESS_SET_QUOTA | PROCESS_TERMINATE, FALSE,
                               static_cast<DWORD>(pid));
    if (hProc == nullptr) {
        CloseHandle(job);
        return nullptr;
    }
    const BOOL ok = AssignProcessToJobObject(job, hProc);
    CloseHandle(hProc);
    if (!ok) {
        CloseHandle(job);
        return nullptr;
    }
    return job;
}

void terminateAndCloseJob(void*& jobHandle) {
    if (jobHandle != nullptr) {
        HANDLE job = static_cast<HANDLE>(jobHandle);
        TerminateJobObject(job, 1);
        CloseHandle(job);
        jobHandle = nullptr;
    }
}

QString tunnelMutexName(const core::profile::SshTunnel& t) {
    const QString bind = QString::fromStdString(t.bindHost.empty() ? "127.0.0.1" : t.bindHost)
                             .trimmed()
                             .toLower();
    const QString spec = t.isReverse
                             ? QStringLiteral("R:%1:%2:%3")
                                   .arg(QString::fromStdString(t.profileName).toLower(), bind)
                                   .arg(t.remotePort)
                             : QStringLiteral("L:%1:%2").arg(bind).arg(t.localPort);
    const QByteArray digest =
        QCryptographicHash::hash(spec.toUtf8(), QCryptographicHash::Sha256).toHex().left(24);
    return QStringLiteral("Local\\ssh-gui-fm-tunnel-%1").arg(QString::fromLatin1(digest));
}

/// 尝试获取跨进程隧道所有权互斥量；若已被其他存活实例占用则返回 nullptr 且 alreadyHeld=true。
void* tryAcquireTunnelMutex(const core::profile::SshTunnel& t, bool& alreadyHeld) {
    alreadyHeld = false;
    const std::wstring name = tunnelMutexName(t).toStdWString();
    HANDLE h = CreateMutexW(nullptr, FALSE, name.c_str());
    if (h == nullptr) {
        return nullptr;
    }
    const DWORD wr = WaitForSingleObject(h, 0);
    if (wr == WAIT_OBJECT_0 || wr == WAIT_ABANDONED) {
        return h;
    }
    CloseHandle(h);
    alreadyHeld = true;
    return nullptr;
}

bool isTunnelMutexHeldExternally(const core::profile::SshTunnel& t) {
    const std::wstring name = tunnelMutexName(t).toStdWString();
    HANDLE h = OpenMutexW(SYNCHRONIZE, FALSE, name.c_str());
    if (h == nullptr) {
        return false;
    }
    const DWORD wr = WaitForSingleObject(h, 0);
    if (wr == WAIT_OBJECT_0 || wr == WAIT_ABANDONED) {
        ReleaseMutex(h);
        CloseHandle(h);
        return false;
    }
    CloseHandle(h);
    return true;
}

void releaseTunnelMutex(void*& mutexHandle) {
    if (mutexHandle != nullptr) {
        HANDLE h = static_cast<HANDLE>(mutexHandle);
        ReleaseMutex(h);
        CloseHandle(h);
        mutexHandle = nullptr;
    }
}
#endif

} // namespace

QString tunnelStatusDisplayName(TunnelStatus status) {
    switch (status) {
    case TunnelStatus::Stopped:        return QCoreApplication::translate("sshfm::ui::TunnelManager", "已停止");
    case TunnelStatus::Starting:       return QCoreApplication::translate("sshfm::ui::TunnelManager", "启动中");
    case TunnelStatus::Running:        return QCoreApplication::translate("sshfm::ui::TunnelManager", "运行中");
    case TunnelStatus::ManagedByOther: return QCoreApplication::translate("sshfm::ui::TunnelManager", "运行中（其他窗口）");
    case TunnelStatus::Failed:         return QCoreApplication::translate("sshfm::ui::TunnelManager", "失败");
    }
    return QCoreApplication::translate("sshfm::ui::TunnelManager", "已停止");
}

QString formatTunnelSpec(const core::profile::SshTunnel& t) {
    const QString bind = QString::fromStdString(t.bindHost.empty() ? "127.0.0.1" : t.bindHost);
    const QString remote = QString::fromStdString(t.remoteHost.empty() ? "127.0.0.1" : t.remoteHost);
    if (t.isReverse) {
        return QStringLiteral("-R %1:%2:%3:%4")
            .arg(bind)
            .arg(t.remotePort)
            .arg(remote)
            .arg(t.localPort);
    }
    return QStringLiteral("-L %1:%2:%3:%4")
        .arg(bind)
        .arg(t.localPort)
        .arg(remote)
        .arg(t.remotePort);
}

QString findSshExecutableForTunnel() {
    const QString found = QStandardPaths::findExecutable(QStringLiteral("ssh.exe"));
    if (!found.isEmpty()) {
        return QDir::toNativeSeparators(found);
    }
#ifdef _WIN32
    const QString sys = QStringLiteral("C:\\Windows\\System32\\OpenSSH\\ssh.exe");
    if (QFileInfo::exists(sys)) {
        return sys;
    }
#endif
    return {};
}

QStringList buildTunnelArguments(const core::profile::SshTunnel& t,
                                 const ConnectParams& params,
                                 const QString& errorLogPath) {
    QStringList args;
    args << QStringLiteral("-N");
    args << QStringLiteral("-o") << QStringLiteral("ExitOnForwardFailure=yes");
    args << QStringLiteral("-o") << QStringLiteral("ServerAliveInterval=15");
    args << QStringLiteral("-o") << QStringLiteral("ServerAliveCountMax=3");
    args << QStringLiteral("-o") << QStringLiteral("BatchMode=no");
    args << QStringLiteral("-o") << QStringLiteral("ConnectTimeout=20");
    if (!errorLogPath.isEmpty()) {
        args << QStringLiteral("-E") << QDir::toNativeSeparators(errorLogPath);
    }

    const QString bind = QString::fromStdString(t.bindHost.empty() ? "127.0.0.1" : t.bindHost);
    const QString remote = QString::fromStdString(t.remoteHost.empty() ? "127.0.0.1" : t.remoteHost);
    if (t.isReverse) {
        args << QStringLiteral("-R")
             << QStringLiteral("%1:%2:%3:%4").arg(bind).arg(t.remotePort).arg(remote).arg(t.localPort);
    } else {
        args << QStringLiteral("-L")
             << QStringLiteral("%1:%2:%3:%4").arg(bind).arg(t.localPort).arg(remote).arg(t.remotePort);
    }

    if (!params.sshAlias.empty()) {
        args << QString::fromStdString(params.sshAlias);
    } else {
        if (params.port > 0 && params.port != 22) {
            args << QStringLiteral("-p") << QString::number(params.port);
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
                 << expandLeadingTilde(QString::fromStdString(params.privateKeyPath));
        }
        const QString user = QString::fromStdString(params.username);
        const QString host = QString::fromStdString(params.host);
        args << (user.isEmpty() ? host : (user + QLatin1Char('@') + host));
    }
    return args;
}

TunnelManager::TunnelManager(core::profile::ProfileStore* store,
                             core::profile::WinCredStore* creds,
                             QObject* parent)
    : QObject(parent), store_(store), creds_(creds) {}

TunnelManager::~TunnelManager() {
    stopAll();
}

std::vector<core::profile::SshTunnel> TunnelManager::listTunnels() const {
    std::vector<core::profile::SshTunnel> out;
    if (store_ == nullptr) {
        return out;
    }
    std::string err;
    (void)store_->loadAllTunnels(out, err);
    return out;
}

TunnelStatus TunnelManager::statusOf(int tunnelId) const {
    const auto it = runtimes_.find(tunnelId);
    return (it == runtimes_.end()) ? TunnelStatus::Stopped : it->second.status;
}

QString TunnelManager::lastErrorOf(int tunnelId) const {
    const auto it = runtimes_.find(tunnelId);
    return (it == runtimes_.end()) ? QString() : it->second.lastError;
}

void TunnelManager::refreshExternalStates() {
#ifdef _WIN32
    for (const auto& t : listTunnels()) {
        auto& rt = runtimes_[t.id];
        if (rt.process != nullptr) {
            continue;  // 本窗口托管中
        }
        const bool held = isTunnelMutexHeldExternally(t);
        if (held && rt.status != TunnelStatus::ManagedByOther) {
            rt.status = TunnelStatus::ManagedByOther;
            rt.lastError = tr("已由其他 ssh-gui-fm 窗口运行（避免重复占用端口）");
            emit statusChanged(t.id);
        } else if (!held && rt.status == TunnelStatus::ManagedByOther) {
            rt.status = TunnelStatus::Stopped;
            rt.lastError.clear();
            emit statusChanged(t.id);
        }
    }
#endif
}

void TunnelManager::populateHopSecrets(ConnectParams& params) const {
    if (creds_ == nullptr || params.proxyJump.empty()) {
        return;
    }
    const auto sshHosts = readDefaultSshConfigHosts();
    std::vector<core::ssh::JumpHopSpec> hops;
    std::string chainErr;
    if (!core::ssh::resolveProxyJumpChain(sshHosts, params.proxyJump, hops, chainErr)) {
        return;
    }
    std::set<std::string> seen;
    for (const auto& hop : hops) {
        if (hop.host.empty()) {
            continue;
        }
        const int hopPort = (hop.port > 0) ? hop.port : 22;
        const std::string key = "host:" + hop.user + "@" + hop.host + ":" + std::to_string(hopPort);
        if (!seen.insert(key).second) {
            continue;
        }
        std::string secret;
        std::string credErr;
        if (creds_->readSecret(key, secret, credErr) && !secret.empty()) {
            HopSecret hs;
            hs.username = hop.user;
            hs.host = hop.host;
            hs.port = hopPort;
            hs.password = secret;
            params.hopSecrets.push_back(std::move(hs));
        }
    }
}

bool TunnelManager::resolveConnectParams(const std::string& profileKey,
                                         ConnectParams& out,
                                         QString& errorOut) const {
    out = ConnectParams{};
    const auto sshHosts = readDefaultSshConfigHosts();

    if (profileKey.rfind(kAliasPrefix, 0) == 0) {
        const std::string alias = profileKey.substr(std::char_traits<char>::length(kAliasPrefix));
        const auto* h = findSshHostByAlias(sshHosts, alias);
        if (h == nullptr) {
            errorOut = tr("未在 ~/.ssh/config 中找到主机别名：%1")
                           .arg(QString::fromStdString(alias));
            return false;
        }
        out.sshAlias = h->alias;
        out.host = h->hostName;
        out.port = h->port > 0 ? h->port : 22;
        out.username = h->user;
        out.privateKeyPath = h->identityFile;
        out.proxyJump = h->proxyJump;
        out.hostKeyAlias = h->hostKeyAlias;
        if (creds_ != nullptr) {
            std::string pw;
            std::string err;
            if (creds_->readSecret(profileKey, pw, err)) {
                out.password = pw;
            }
        }
        populateHopSecrets(out);
        return true;
    }

    if (store_ == nullptr) {
        errorOut = tr("配置数据库不可用");
        return false;
    }
    core::profile::Profile p;
    std::string err;
    if (!store_->findByName(profileKey, p, err)) {
        errorOut = tr("未找到已保存的连接配置：%1").arg(QString::fromStdString(profileKey));
        return false;
    }
    out.profileName = p.name;
    out.host = p.host;
    out.port = p.port > 0 ? p.port : 22;
    out.username = p.username;
    out.proxyJump = p.proxyJump;
    if (p.authMethod == core::profile::AuthMethod::PrivateKey) {
        out.privateKeyPath = p.privateKeyPath;
    }
    // 尝试匹配 ~/.ssh/config 中的 HostKeyAlias
    if (const auto* byName = findSshHostByAlias(sshHosts, p.name);
        byName != nullptr && !byName->hostKeyAlias.empty() && byName->hostName == p.host) {
        out.hostKeyAlias = byName->hostKeyAlias;
    } else {
        for (const auto& h : sshHosts) {
            if (!h.hostKeyAlias.empty() && h.hostName == p.host &&
                (h.port <= 0 ? 22 : h.port) == out.port && h.user == p.username &&
                h.proxyJump == p.proxyJump) {
                out.hostKeyAlias = h.hostKeyAlias;
                break;
            }
        }
    }
    if (creds_ != nullptr) {
        std::string pw;
        std::string credErr;
        if (creds_->readSecret(p.name, pw, credErr) && !pw.empty()) {
            out.password = pw;
        } else if (creds_->readSecret(std::string(kAliasPrefix) + p.name, pw, credErr) &&
                   !pw.empty()) {
            out.password = pw;
        }
    }
    populateHopSecrets(out);
    return true;
}

bool TunnelManager::startTunnel(int tunnelId, QString& errorOut) {
    const auto all = listTunnels();
    const core::profile::SshTunnel* found = nullptr;
    for (const auto& t : all) {
        if (t.id == tunnelId) {
            found = &t;
            break;
        }
    }
    if (found == nullptr) {
        errorOut = tr("隧道配置不存在（id=%1）").arg(tunnelId);
        return false;
    }
    const core::profile::SshTunnel tunnel = *found;
    const QString label = tunnelDisplayLabel(tunnel);

    stopTunnel(tunnelId);

#ifdef _WIN32
    bool alreadyHeld = false;
    void* mutexHandle = tryAcquireTunnelMutex(tunnel, alreadyHeld);
    if (alreadyHeld) {
        TunnelRuntime rt;
        rt.status = TunnelStatus::ManagedByOther;
        rt.lastError = tr("已由其他 ssh-gui-fm 窗口运行（避免重复占用端口）");
        runtimes_[tunnelId] = rt;
        spdlog::info("[tunnel] 跳过重复启动 id={} name={}（其他实例已托管）", tunnelId,
                     label.toStdString());
        emit statusChanged(tunnelId);
        // 多开下属正常复用，不弹出自动启动失败提示
        recordAutoStartOutcome(tunnelId, true, label, QString());
        errorOut = tr("该隧道已由其他 ssh-gui-fm 窗口运行中，无需重复启动。");
        return false;
    }
#endif

    const QString sshExe = findSshExecutableForTunnel();
    if (sshExe.isEmpty()) {
#ifdef _WIN32
        releaseTunnelMutex(mutexHandle);
#endif
        errorOut = tr("未找到系统 ssh.exe（请确认已安装 Windows OpenSSH 客户端）");
        runtimes_[tunnelId] = TunnelRuntime{TunnelStatus::Failed, errorOut, nullptr};
        emit statusChanged(tunnelId);
        recordAutoStartOutcome(tunnelId, false, label, errorOut);
        return false;
    }

    ConnectParams params;
    if (!resolveConnectParams(tunnel.profileName, params, errorOut)) {
#ifdef _WIN32
        releaseTunnelMutex(mutexHandle);
#endif
        runtimes_[tunnelId] = TunnelRuntime{TunnelStatus::Failed, errorOut, nullptr};
        emit statusChanged(tunnelId);
        recordAutoStartOutcome(tunnelId, false, label, errorOut);
        return false;
    }

    const QString tempDir = QStandardPaths::writableLocation(QStandardPaths::TempLocation);
    const QString errLogPath = QDir(tempDir).filePath(
        QStringLiteral("sshfm-tunnel-%1-%2.log")
            .arg(QCoreApplication::applicationPid())
            .arg(tunnelId));
    cleanupErrorLog(errLogPath);

    auto* proc = new QProcess(this);
    proc->setProcessEnvironment(buildScpEnvironment(params));
    proc->setProcessChannelMode(QProcess::SeparateChannels);
    proc->setStandardInputFile(QProcess::nullDevice());

    auto output = std::make_shared<QByteArray>();
    auto settled = std::make_shared<bool>(false);

    TunnelRuntime rt;
    rt.status = TunnelStatus::Starting;
    rt.process = proc;
    rt.errorLogPath = errLogPath;
#ifdef _WIN32
    rt.mutexHandle = mutexHandle;
#endif
    runtimes_[tunnelId] = rt;
    emit statusChanged(tunnelId);

    auto appendOutput = [output](const QByteArray& chunk) {
        if (!chunk.isEmpty()) {
            output->append(chunk);
            if (output->size() > 16 * 1024) {
                output->remove(0, output->size() - 16 * 1024);
            }
        }
    };
    connect(proc, &QProcess::readyReadStandardError, proc, [proc, appendOutput] {
        appendOutput(proc->readAllStandardError());
    });
    connect(proc, &QProcess::readyReadStandardOutput, proc, [proc, appendOutput] {
        appendOutput(proc->readAllStandardOutput());
    });

    connect(proc, &QProcess::errorOccurred, this,
            [this, tunnelId, label, proc, settled, errLogPath](QProcess::ProcessError err) {
                if (*settled || err != QProcess::FailedToStart) {
                    return;
                }
                *settled = true;
                const QString msg = tr("启动 ssh.exe 失败：%1").arg(proc->errorString());
                auto& cur = runtimes_[tunnelId];
                if (cur.process == proc) {
#ifdef _WIN32
                    terminateAndCloseJob(cur.jobHandle);
                    releaseTunnelMutex(cur.mutexHandle);
#endif
                    cur.status = TunnelStatus::Failed;
                    cur.lastError = msg;
                    cur.process = nullptr;
                }
                cleanupErrorLog(errLogPath);
                spdlog::error("[tunnel] 启动失败 id={} name={} err={}", tunnelId,
                              label.toStdString(), msg.toStdString());
                emit statusChanged(tunnelId);
                recordAutoStartOutcome(tunnelId, false, label, msg);
                proc->deleteLater();
            });

    connect(proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [this, tunnelId, label, proc, output, settled, errLogPath](
                int exitCode, QProcess::ExitStatus status) {
                const bool wasUserStopped =
                    (runtimes_.count(tunnelId) && runtimes_[tunnelId].process != proc);
                output->append(proc->readAllStandardError());
                output->append(proc->readAllStandardOutput());
                const QString fileLog = readErrorLogText(errLogPath);
                cleanupErrorLog(errLogPath);
                const bool okExit = (status == QProcess::NormalExit && exitCode == 0);
                if (!wasUserStopped) {
                    auto& cur = runtimes_[tunnelId];
#ifdef _WIN32
                    terminateAndCloseJob(cur.jobHandle);
                    releaseTunnelMutex(cur.mutexHandle);
#endif
                    if (okExit) {
                        cur.status = TunnelStatus::Stopped;
                        cur.lastError.clear();
                    } else {
                        QString msg = fileLog.isEmpty()
                                          ? QString::fromUtf8(*output).trimmed()
                                          : fileLog;
                        if (msg.isEmpty()) {
                            msg = tr("ssh.exe 异常退出（退出码 %1）").arg(exitCode);
                        } else {
                            // 将多行 OpenSSH 错误压成简洁可读文本
                            msg.replace(QLatin1String("\r\n"), QStringLiteral(" | "));
                            msg.replace(QLatin1Char('\n'), QStringLiteral(" | "));
                        }
                        cur.status = TunnelStatus::Failed;
                        cur.lastError = msg;
                        spdlog::error("[tunnel] 隧道失败 id={} name={} exit={} err={}",
                                      tunnelId, label.toStdString(), exitCode, msg.toStdString());
                        if (!*settled) {
                            recordAutoStartOutcome(tunnelId, false, label, msg);
                        }
                    }
                    cur.process = nullptr;
                    emit statusChanged(tunnelId);
                }
                *settled = true;
                proc->deleteLater();
            });

    // 等待多级跳板握手与转发绑定稳定（8 秒内未异常退出才判定「运行中」）
    QTimer::singleShot(8000, proc, [this, tunnelId, label, proc, settled] {
        if (*settled) {
            return;
        }
        const auto it = runtimes_.find(tunnelId);
        if (it != runtimes_.end() && it->second.process == proc &&
            proc->state() == QProcess::Running) {
            *settled = true;
            it->second.status = TunnelStatus::Running;
            it->second.lastError.clear();
            spdlog::info("[tunnel] 隧道运行中 id={} name={}", tunnelId, label.toStdString());
            emit statusChanged(tunnelId);
            recordAutoStartOutcome(tunnelId, true, label, QString());
        }
    });

    const QStringList args = buildTunnelArguments(tunnel, params, errLogPath);
    spdlog::info("[tunnel] 启动隧道 id={} name={} spec={}", tunnelId, label.toStdString(),
                 formatTunnelSpec(tunnel).toStdString());
    proc->start(sshExe, args);
#ifdef _WIN32
    if (proc->processId() > 0) {
        runtimes_[tunnelId].jobHandle = assignProcessToKillOnCloseJob(proc->processId());
    }
#endif
    return true;
}

void TunnelManager::stopTunnel(int tunnelId) {
    pendingAutoIds_.erase(tunnelId);
    const auto it = runtimes_.find(tunnelId);
    if (it == runtimes_.end()) {
        return;
    }
    QPointer<QProcess> proc = it->second.process;
    const QString errLogPath = it->second.errorLogPath;
    it->second.process = nullptr;
    it->second.errorLogPath.clear();
    it->second.status = TunnelStatus::Stopped;
    it->second.lastError.clear();
#ifdef _WIN32
    terminateAndCloseJob(it->second.jobHandle);
    releaseTunnelMutex(it->second.mutexHandle);
#endif
    if (proc && proc->state() != QProcess::NotRunning) {
        proc->kill();
        proc->waitForFinished(1500);
    }
    cleanupErrorLog(errLogPath);
    emit statusChanged(tunnelId);
}

void TunnelManager::startAllAutoTunnels() {
    pendingAutoIds_.clear();
    autoFailures_.clear();
    const auto all = listTunnels();
    std::vector<core::profile::SshTunnel> toStart;
    for (const auto& t : all) {
        if (t.autoStart) {
            toStart.push_back(t);
            pendingAutoIds_.insert(t.id);
        }
    }
    for (const auto& t : toStart) {
        QString err;
        (void)startTunnel(t.id, err);
    }
}

void TunnelManager::stopAll() {
    std::vector<int> ids;
    ids.reserve(runtimes_.size());
    for (const auto& kv : runtimes_) {
        ids.push_back(kv.first);
    }
    for (int id : ids) {
        stopTunnel(id);
    }
}

void TunnelManager::recordAutoStartOutcome(int tunnelId, bool ok, const QString& label,
                                           const QString& errorText) {
    if (pendingAutoIds_.erase(tunnelId) == 0) {
        return;
    }
    if (!ok) {
        autoFailures_ << QStringLiteral("• %1：%2").arg(label, errorText);
    }
    flushAutoStartSummaryIfDone();
}

void TunnelManager::flushAutoStartSummaryIfDone() {
    if (!pendingAutoIds_.empty() || autoFailures_.isEmpty()) {
        return;
    }
    const QStringList copy = autoFailures_;
    autoFailures_.clear();
    emit autoStartFailed(copy);
}

} // namespace sshfm::ui
