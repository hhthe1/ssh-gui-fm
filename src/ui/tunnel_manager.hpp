#pragma once

// ============================================================================
// SSH 隧道管理器（TunnelManager）
//
// - 持久化于 ProfileStore ssh_tunnels 表；
// - 支持本地端口转发（-L）与远程端口转发（-R）；
// - 复用系统 ssh.exe + sshfm-askpass.exe（支持多级跳板密码与 HostKeyAlias）；
// - 程序启动时自动创建启用的隧道，失败时汇总错误信息发出通知；
// - 程序退出时优雅终止所有由本程序托管的隧道子进程。
// ============================================================================

#include <QObject>
#include <QPointer>
#include <QProcess>
#include <QString>
#include <QStringList>

#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "core/profile/profile_store.hpp"
#include "ui/session_controller.hpp"

namespace sshfm::ui {

enum class TunnelStatus {
    Stopped,
    Starting,
    Running,
    ManagedByOther,  // 已由另一个 ssh-gui-fm 窗口运行（防多开端口冲突）
    Failed,
};

struct TunnelRuntime {
    TunnelStatus status = TunnelStatus::Stopped;
    QString lastError;
    QPointer<QProcess> process;
    QString errorLogPath;
#ifdef _WIN32
    void* jobHandle = nullptr;    // Win32 Job Object（KILL_ON_JOB_CLOSE 清理整棵 ProxyJump 进程树）
    void* mutexHandle = nullptr;  // Win32 命名互斥量（多开时防重复绑定同一端口）
#endif
};

QString tunnelStatusDisplayName(TunnelStatus status);
QString formatTunnelSpec(const core::profile::SshTunnel& t);
QString findSshExecutableForTunnel();
QStringList buildTunnelArguments(const core::profile::SshTunnel& t,
                                 const ConnectParams& params,
                                 const QString& errorLogPath = QString());

class TunnelManager : public QObject {
    Q_OBJECT
public:
    explicit TunnelManager(core::profile::ProfileStore* store,
                           core::profile::WinCredStore* creds,
                           QObject* parent = nullptr);
    ~TunnelManager() override;

    std::vector<core::profile::SshTunnel> listTunnels() const;
    TunnelStatus statusOf(int tunnelId) const;
    QString lastErrorOf(int tunnelId) const;
    /// 检测某条隧道当前是否正被其他 ssh-gui-fm 实例持有（并刷新本窗口状态）。
    void refreshExternalStates();

    bool startTunnel(int tunnelId, QString& errorOut);
    void stopTunnel(int tunnelId);
    void startAllAutoTunnels();
    void stopAll();

    /// 根据 tunnel.profileName 解析连接参数（含 HostKeyAlias、目标密码与跳板密码）。
    bool resolveConnectParams(const std::string& profileKey,
                              ConnectParams& out,
                              QString& errorOut) const;

signals:
    void statusChanged(int tunnelId);
    void autoStartFailed(const QStringList& failureMessages);

private:
    void recordAutoStartOutcome(int tunnelId, bool ok, const QString& label,
                                const QString& errorText);
    void flushAutoStartSummaryIfDone();
    void populateHopSecrets(ConnectParams& params) const;

    core::profile::ProfileStore* store_ = nullptr;
    core::profile::WinCredStore* creds_ = nullptr;
    std::unordered_map<int, TunnelRuntime> runtimes_;

    // 启动自动创建失败汇总
    std::unordered_set<int> pendingAutoIds_;
    QStringList autoFailures_;
};

} // namespace sshfm::ui
