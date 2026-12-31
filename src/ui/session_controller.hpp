#pragma once

// ============================================================================
// Phase 1 T1.5 — SessionController：连接流程与生命周期编排
//
// 职责（领导 T1.5 指令）：
//   1. 异步建连：QtAuthBridge::runConnectInBackground（TOFU/认证弹窗经桥弹主线程）
//      → SessionThread::adoptBlockingSession 接管 → runBlocking 短事务内创建
//      SftpClient（T1.3 两参 sftp_new_channel 创建序列）；
//   2. **P0 析构红线（T1.3 勘误 1）**：断开/销毁严格按
//      「停止 SessionThread → sftp_free → ssh_disconnect → ssh_free」顺序，
//      其间先 ssh_event_free（事件环引用 session，须先于 ssh_free）；
//   3. QtAuthBridge 生命周期长于所有工作线程（声明在首位 → 最后析构；
//      分离的建连工作线程以 QPointer 守卫回投主线程）；
//   4. 异步 SFTP 操作桥：postSftpTask —— body 在循环线程 runBlocking 短事务
//      内执行，结果经 QueuedConnection 回投主线程。
// ============================================================================

#include <QObject>

#include <QMetaObject>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "core/sftp/sftp_client.hpp"
#include "core/ssh/remote_exec.hpp"
#include "core/ssh/session_opener.hpp"
#include "core/ssh/session_thread.hpp"
#include "ui/qt_auth_bridge.hpp"

namespace sshfm::core::profile {
class ProfileStore;
}

namespace sshfm::ui {

/// 自动续连配置（持久化至 app_settings）
struct AutoReconnectSettings {
    bool enabled = true;
    int intervalSec = 15;  // [5, 300] 秒
};

AutoReconnectSettings loadAutoReconnectSettings(const core::profile::ProfileStore* store);
bool saveAutoReconnectSettings(core::profile::ProfileStore* store,
                               const AutoReconnectSettings& settings,
                               QString& errorOut);

enum class ConnState { Disconnected, Connecting, Connected };

/// 跳板机密码凭据（多级 ProxyJump 时与目标主机密码分别保存与复用）
struct HopSecret {
    std::string username;
    std::string host;
    int port = 22;
    std::string password;
};

/// 连接对话框产出（connect_dialog.hpp 填充）
struct ConnectParams {
    std::string host;
    int port = 22;
    std::string username;
    std::string password;        // 目标主机密码认证
    std::vector<HopSecret> hopSecrets; // 各级跳板机已保存/已捕获的密码
    std::string privateKeyPath;  // 私钥认证（口令缺失时经桥询问一次，T1.2 语义）
    int keepaliveIntervalSec = 30;  // 0 = 关闭（T1.3 保活）
    std::string proxyJump;          // 可选：ProxyJump 跳板表达式（逗号分隔，可引用 ~/.ssh/config 别名）
    std::string sshAlias;           // 可选：~/.ssh/config 别名（打开外部终端时优先 `ssh <alias>`）
    std::string hostKeyAlias;       // 可选：OpenSSH HostKeyAlias（known_hosts 校验别名）
    std::string profileName;        // 可选：已存站点名（用于在 ~/.ssh/config 精确匹配 HostKeyAlias）
};

class SessionController : public QObject {
    Q_OBJECT
public:
    /// 无结果载荷任务的占位类型
    struct Unit {};

    explicit SessionController(QObject* parent = nullptr);
    ~SessionController() override;  // P0 析构红线：enterDisconnected()

    SessionController(const SessionController&) = delete;
    SessionController& operator=(const SessionController&) = delete;

    ConnState state() const noexcept { return state_; }
    /// Connected 时为 "user@host"
    QString connectedDescription() const;
    /// 当前（或最近一次）连接参数快照（外部终端启动 SSH 用）
    const ConnectParams& connectedParams() const noexcept { return lastParams_; }
    QString lastError() const { return lastError_; }

    /// 异步建连（含 TOFU/认证弹窗）。重复调用（非 Disconnected 态）被忽略。
    void connectToHost(const ConnectParams& params);

    /// 断开当前会话或取消正在进行的建连（P0 顺序清理；幂等）。
    void disconnectSession();

    bool isSftpReady() const noexcept { return sftpClient_ != nullptr; }

    /// 底层 SessionThread 是否仍在运行（dopoll 遭遇 SSH_ERROR 后会退出循环）
    bool isSessionThreadAlive() const noexcept;

    /// 异步探测连接是否仍然存活（主线程调用，onDone 经 QueuedConnection 回投主线程）。
    /// deepSftpProbe=true 时在循环线程额外执行一次轻量 sftp_stat(".") 双向往返，
    /// 以识别 NAT 断链 / 远端重启等 TCP 半开僵死连接。
    void probeConnectionAsync(bool deepSftpProbe,
                              std::function<void(bool alive, QString reason)> onDone);

    /// 创建 SftpClient（runBlocking 短事务内 T1.3 创建序列）；onDone 回投主线程。
    /// 仅在 Connected 态内部使用（建连完成回调里）。
    void createSftpClientAsync(std::function<void(core::ssh::TaskStatus)> onDone);

    /// 异步 SFTP 操作：body 在循环线程 runBlocking 短事务内执行（sftp_* 要求
    /// 阻塞态 + Control 任务串行），ResultT 为结果载荷（无载荷用 Unit）；
    /// onDone 经 QueuedConnection 回投主线程。**所有文件操作路径参数必须在
    /// 调用方经 model.joinCurrentPath(RawNameRole) 构造后捕获进 body（红线）。**
    /// 显式模板实参调用：postSftpTask<std::vector<...>>(body, onDone)。
    template <typename ResultT>
    void postSftpTask(std::function<core::ssh::TaskStatus(core::sftp::SftpClient&, ResultT&)> body,
                      std::function<void(core::ssh::TaskStatus, ResultT)> onDone) {
        if (state_ != ConnState::Connected || thread_ == nullptr || sftpClient_ == nullptr) {
            onDone(core::ssh::TaskStatus::error(0, "not connected"), ResultT{});
            return;
        }
        auto result = std::make_shared<ResultT>();
        auto* self = this;
        thread_->post(
            core::ssh::TaskPriority::Control,
            [self, body, result, onDone](core::ssh::SessionContext& ctx) {
                core::ssh::TaskStatus st;
                if (self->sftpClient_ == nullptr) {
                    st = core::ssh::TaskStatus::error(0, "sftp session gone");
                } else {
                    st = ctx.runBlocking([&] { return body(*self->sftpClient_, *result); });
                }
                // 结果回投主线程（controller 存活于所有工作线程 → 排队调用安全；
                // controller 析构时 Qt 自动丢弃其排队事件）
                QMetaObject::invokeMethod(
                    self, [st, result, onDone] { onDone(st, *result); }, Qt::QueuedConnection);
                return st;
            });
    }

    /// 便捷重载：无结果载荷
    void postSftpTask(std::function<core::ssh::TaskStatus(core::sftp::SftpClient&)> body,
                      std::function<void(core::ssh::TaskStatus)> onDone) {
        postSftpTask<Unit>(
            [body](core::sftp::SftpClient& c, Unit&) { return body(c); },
            [onDone](core::ssh::TaskStatus st, Unit) { onDone(st); });
    }

    // ---- T1.6 传输任务（Normal 队列）----
    /// 领导 T1.6 红线：传输任务提交至 **Normal 队列**——传输循环块间
    /// yieldToEventLoop（dopoll + 仅控制 burst），高频 Control 操作（刷新/改名/
    /// 删除）在传输期间仍可插队。body 在循环线程执行（**不**整体包裹 runBlocking
    /// ——传输层（core::sftp::transfer）自行做每块短事务 + 让出）；onDone 经
    /// QueuedConnection 回投主线程。body 签名：TaskStatus(SftpClient&, SessionContext&)。
    template <typename BodyFn>
    void postTransferTask(BodyFn&& body, std::function<void(core::ssh::TaskStatus)> onDone) {
        if (state_ != ConnState::Connected || thread_ == nullptr || sftpClient_ == nullptr) {
            onDone(core::ssh::TaskStatus::error(0, "not connected"));
            return;
        }
        auto* self = this;
        auto* client = sftpClient_.get();  // pointee 稳定至 enterDisconnected（join 后 reset）
        thread_->post(
            core::ssh::TaskPriority::Normal,
            [self, client, body = std::forward<BodyFn>(body),
             onDone](core::ssh::SessionContext& ctx) -> core::ssh::TaskStatus {
                const core::ssh::TaskStatus st = body(*client, ctx);
                QMetaObject::invokeMethod(self, [st, onDone] { onDone(st); },
                                          Qt::QueuedConnection);
                return st;
            });
    }

    /// 异步执行远程命令（Normal 队列 + 非阻塞轮询让出 dopoll/Control burst）。
    /// onDone 经 QueuedConnection 回投主线程。
    void postExecTask(std::string command,
                      std::function<void(core::ssh::RemoteExecResult)> onDone,
                      std::shared_ptr<std::atomic_bool> cancel = nullptr) {
        if (state_ != ConnState::Connected || thread_ == nullptr) {
            core::ssh::RemoteExecResult res;
            res.errorText = "not connected";
            onDone(std::move(res));
            return;
        }
        auto* self = this;
        thread_->post(
            core::ssh::TaskPriority::Normal,
            [self, cmd = std::move(command), cancel,
             onDone](core::ssh::SessionContext& ctx) -> core::ssh::TaskStatus {
                core::ssh::RemoteExecResult res =
                    core::ssh::runRemoteExec(ctx, cmd, cancel.get());
                QMetaObject::invokeMethod(
                    self, [res, onDone] { onDone(res); }, Qt::QueuedConnection);
                if (res.cancelled) {
                    return core::ssh::TaskStatus::cancelled();
                }
                if (!res.ok) {
                    return core::ssh::TaskStatus::error(0, res.errorText);
                }
                return core::ssh::TaskStatus::success();
            });
    }

signals:
    void connectionStateChanged();
    void sftpReady();
    /// 连接/认证/SFTP 初始化失败的显式错误（T1.5 实机 Bug 修复：禁止仅写状态栏
    /// ——Disconnected 分支会把状态栏覆盖为「未连接」，错误必须弹窗+日志双通道）。
    /// MainWindow 接：spdlog::error + QMessageBox::warning。
    void sessionError(QString message);

private:
    void onConnectFinished(std::uint64_t generation, core::ssh::ConnectResult result);
    /// P0 顺序：stop SessionThread → sftp_free → ssh_disconnect → event_free → ssh_free
    void enterDisconnected();

    // 成员声明顺序 = 析构顺序（逆序）：bridge_ 最先声明 → **最后析构**，
    // 保证 QtAuthBridge 生命周期长于所有工作线程（红线）。
    QtAuthBridge bridge_;
    std::unique_ptr<core::ssh::SessionThread> thread_;
    std::unique_ptr<core::sftp::SftpClient> sftpClient_;
    core::ssh::ConnectResult connectResult_;

    ConnState state_ = ConnState::Disconnected;
    std::uint64_t connectGeneration_ = 0;  // 递增代次：取消/重连后丢弃过期建连线程结果
    std::shared_ptr<std::atomic_bool> connectCancel_;  // 在飞建连的跳间取消标志
    QString lastError_;
    QString connectedSnapshot_;  // "user@host"（连接参数快照）
    ConnectParams lastParams_;
    int pendingKeepaliveSec_ = 30;
    bool probeInFlight_ = false;
};

} // namespace sshfm::ui
