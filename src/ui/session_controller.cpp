#include "ui/session_controller.hpp"

#include <QCoreApplication>
#include <QMetaObject>
#include <QPointer>
#include <QString>

#include <fstream>
#include <iterator>
#include <thread>
#include <utility>

#include "core/profile/profile_store.hpp"
#include "core/ssh/ssh_config.hpp"

#include <libssh/sftp.h>

#include <algorithm>

namespace sshfm::ui {

namespace {
constexpr const char* kKeyAutoReconnectEnabled = "auto_reconnect_enabled";
constexpr const char* kKeyAutoReconnectInterval = "auto_reconnect_interval_sec";
} // namespace

AutoReconnectSettings loadAutoReconnectSettings(const core::profile::ProfileStore* store) {
    AutoReconnectSettings s;
    if (store == nullptr) {
        return s;
    }
    std::string err;
    const std::string en = store->getSetting(kKeyAutoReconnectEnabled, err);
    if (!en.empty()) {
        s.enabled = (en != "0" && en != "false" && en != "False");
    }
    const std::string iv = store->getSetting(kKeyAutoReconnectInterval, err);
    if (!iv.empty()) {
        bool ok = false;
        const int parsed = QString::fromStdString(iv).toInt(&ok);
        if (ok) {
            s.intervalSec = std::clamp(parsed, 5, 300);
        }
    }
    return s;
}

bool saveAutoReconnectSettings(core::profile::ProfileStore* store,
                               const AutoReconnectSettings& settings,
                               QString& errorOut) {
    if (store == nullptr) {
        errorOut = QCoreApplication::translate("sshfm::ui", "配置数据库不可用");
        return false;
    }
    const int clamped = std::clamp(settings.intervalSec, 5, 300);
    std::string err;
    if (!store->setSetting(kKeyAutoReconnectEnabled, settings.enabled ? "1" : "0", err).ok) {
        errorOut = QString::fromStdString(err);
        return false;
    }
    if (!store->setSetting(kKeyAutoReconnectInterval, std::to_string(clamped), err).ok) {
        errorOut = QString::fromStdString(err);
        return false;
    }
    return true;
}

using core::sftp::SftpClient;
using core::ssh::ConnectResult;
using core::ssh::SessionThread;
using core::ssh::TaskStatus;

SessionController::SessionController(QObject* parent) : QObject(parent) {}

SessionController::~SessionController() { enterDisconnected(); }

QString SessionController::connectedDescription() const {
    if (state_ != ConnState::Connected || !connectResult_.session) {
        return {};
    }
    // 用户名/主机来自连接参数快照——用 session 选项回读不可靠，存快照更直接：
    return connectedSnapshot_;
}

void SessionController::connectToHost(const ConnectParams& params) {
    if (state_ != ConnState::Disconnected) {
        return;  // 已有会话/在建连：忽略（UI 层先断开再连）
    }
    state_ = ConnState::Connecting;
    const std::uint64_t generation = ++connectGeneration_;
    lastError_.clear();
    lastParams_ = params;
    connectedSnapshot_ = QString::fromStdString(params.username) + QLatin1Char('@') +
                         QString::fromStdString(params.host);
    pendingKeepaliveSec_ = params.keepaliveIntervalSec;
    emit connectionStateChanged();

    core::ssh::ConnectOptions options;
    options.host = params.host;
    options.port = params.port;
    options.username = params.username;
    options.password = params.password;
    options.privateKeyPath = params.privateKeyPath;
    options.hostKeyAlias = params.hostKeyAlias;
    options.connectTimeoutSec = 15;

    // 多层 ProxyJump / HostKeyAlias：新鲜读取 ~/.ssh/config 并递归展开跳板链
    // （已存站点无 sshAlias 时也回退按 alias/profileName 或 (host,port,user,proxyJump) 匹配 HostKeyAlias）
    if (!params.proxyJump.empty() || options.hostKeyAlias.empty()) {
        std::vector<core::ssh::SshConfigHost> cfgHosts;
        const std::string cfgPath = core::ssh::defaultSshConfigPath();
        if (!cfgPath.empty()) {
            std::ifstream in(cfgPath, std::ios::binary);
            if (in) {
                cfgHosts = core::ssh::parseSshConfig(std::string(
                    (std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>()));
            }
        }
        if (options.hostKeyAlias.empty()) {
            // 1) 显式 sshAlias 精确匹配
            if (!params.sshAlias.empty()) {
                for (const auto& h : cfgHosts) {
                    if (h.alias == params.sshAlias && !h.hostKeyAlias.empty()) {
                        options.hostKeyAlias = h.hostKeyAlias;
                        break;
                    }
                }
            }
            // 2) 已存站点名与 SSH Config 别名一致（且 host/port 相符）
            if (options.hostKeyAlias.empty() && !params.profileName.empty()) {
                for (const auto& h : cfgHosts) {
                    if (h.alias == params.profileName && !h.hostKeyAlias.empty() &&
                        h.hostName == params.host && h.port == params.port) {
                        options.hostKeyAlias = h.hostKeyAlias;
                        break;
                    }
                }
            }
            // 3) 按 (host, port, user, proxyJump) 匹配（如站点重命名保存后）
            if (options.hostKeyAlias.empty() && !params.proxyJump.empty()) {
                for (const auto& h : cfgHosts) {
                    if (!h.hostKeyAlias.empty() && h.hostName == params.host &&
                        h.port == params.port && h.proxyJump == params.proxyJump &&
                        (h.user.empty() || h.user == params.username)) {
                        options.hostKeyAlias = h.hostKeyAlias;
                        break;
                    }
                }
            }
        }
        lastParams_.hostKeyAlias = options.hostKeyAlias;
        if (!params.proxyJump.empty()) {
            std::vector<core::ssh::JumpHopSpec> specs;
            std::string resolveErr;
            if (!core::ssh::resolveProxyJumpChain(cfgHosts, params.proxyJump, specs, resolveErr)) {
                lastError_ = QString::fromStdString("ProxyJump 解析失败: " + resolveErr);
                state_ = ConnState::Disconnected;
                emit connectionStateChanged();
                emit sessionError(lastError_);
                return;
            }
            options.proxyJumps.reserve(specs.size());
            for (const auto& s : specs) {
                core::ssh::JumpHop hop;
                hop.host = s.host;
                hop.port = s.port;
                hop.username = s.user;
                hop.privateKeyPath = s.identityFile;
                for (const auto& hs : params.hopSecrets) {
                    if (hs.host == hop.host && hs.port == hop.port &&
                        hs.username == hop.username && !hs.password.empty()) {
                        hop.password = hs.password;
                        break;
                    }
                }
                options.proxyJumps.push_back(std::move(hop));
            }
        }
    }

    auto cancelFlag = std::make_shared<std::atomic_bool>(false);
    connectCancel_ = cancelFlag;
    options.cancel = cancelFlag.get();

    auto capturedPassword = std::make_shared<std::string>(params.password);
    auto capturedHopSecrets = std::make_shared<std::vector<HopSecret>>(params.hopSecrets);
    // 建连在后台线程（TOFU/认证弹窗经 QtAuthBridge 编组回主线程）；
    // 完成结果经 QueuedConnection 回投。分离线程以 QPointer 守卫 controller 生命周期。
    auto future = runConnectInBackground(
        bridge_, options,
        [capturedPassword, capturedHopSecrets](const core::ssh::AuthRequest& req,
                                               const core::ssh::AuthResponse& resp) {
            if (req.kind != core::ssh::AuthKind::Password) {
                return;
            }
            if (req.isJumpHop) {
                const int hopPort = (req.port > 0) ? req.port : 22;
                for (auto& hs : *capturedHopSecrets) {
                    if (hs.username == req.username && hs.host == req.host && hs.port == hopPort) {
                        hs.password = resp.secret;
                        return;
                    }
                }
                capturedHopSecrets->push_back(
                    HopSecret{req.username, req.host, hopPort, resp.secret});
            } else {
                *capturedPassword = resp.secret;
            }
        });
    QPointer<SessionController> self(this);
    // mutable：operator() 默认 const，而 future::get() 是非 const 成员
    std::thread([self, generation, cancelFlag, capturedPassword, capturedHopSecrets,
                 future = std::move(future)]() mutable {
        ConnectResult result = future.get();
        if (self.isNull()) {
            if (result.session) {
                ssh_disconnect(result.session.get());
            }
            return;  // controller 已销毁（应用退出竞态）：结果随线程结束释放
        }
        // ConnectResult 仅可移动，而 invokeMethod 的 functor 须可复制（存入
        // std::function）——经 shared_ptr 包装回投主线程。
        auto resultPtr = std::make_shared<ConnectResult>(std::move(result));
        QMetaObject::invokeMethod(
            self.data(), [self, generation, resultPtr, capturedPassword, capturedHopSecrets] {
                if (self.isNull()) {
                    if (resultPtr->session) {
                        ssh_disconnect(resultPtr->session.get());
                    }
                    return;
                }
                if (generation == self->connectGeneration_ && resultPtr->ok) {
                    if (!capturedPassword->empty()) {
                        self->lastParams_.password = *capturedPassword;
                    }
                    self->lastParams_.hopSecrets = *capturedHopSecrets;
                }
                self->onConnectFinished(generation, std::move(*resultPtr));
            },
            Qt::QueuedConnection);
    }).detach();
}

void SessionController::onConnectFinished(std::uint64_t generation, ConnectResult result) {
    if (generation != connectGeneration_ || state_ != ConnState::Connecting) {
        // 已被用户点击「停止连接」取消或已发起新连接：丢弃过期结果
        if (result.session) {
            ssh_disconnect(result.session.get());
        }
        result.event.reset();
        result.session.reset();
        while (!result.proxyTunnels.empty()) {
            result.proxyTunnels.pop_back();
        }
        return;
    }
    connectCancel_.reset();
    if (!result.ok) {
        lastError_ = QString::fromStdString(result.errorText);
        state_ = ConnState::Disconnected;
        emit connectionStateChanged();
        emit sessionError(lastError_);  // 显式弹窗+日志（T1.5 实机 Bug 修复）
        return;
    }

    connectResult_ = std::move(result);

    SessionThread::Options threadOptions;
    threadOptions.keepaliveIntervalSec = pendingKeepaliveSec_;
    threadOptions.authDispatcher = bridge_.makeDispatcher();  // 运行期再认证（T2.2 用）

    thread_ = std::make_unique<SessionThread>(threadOptions);
    // T1.1：阻塞态完成的会话切入非阻塞统一事件循环
    thread_->adoptBlockingSession(connectResult_.session.get(), connectResult_.event.get());
    if (!thread_->start()) {
        lastError_ = tr("SessionThread 启动失败");
        state_ = ConnState::Disconnected;
        enterDisconnected();  // 清理已接管的会话（P0 顺序）
        emit connectionStateChanged();
        emit sessionError(lastError_);
        return;
    }

    state_ = ConnState::Connected;
    emit connectionStateChanged();

    // T1.3：runBlocking 短事务内创建 SftpClient（两参 sftp_new_channel 序列）；
    // 成功时 createSftpClientAsync 内部经 sftpReady 信号通知（无需额外回调）
    createSftpClientAsync([](TaskStatus) {});
}

bool SessionController::isSessionThreadAlive() const noexcept {
    return thread_ != nullptr && thread_->isRunning();
}

void SessionController::probeConnectionAsync(
    bool deepSftpProbe, std::function<void(bool alive, QString reason)> onDone) {
    if (state_ != ConnState::Connected) {
        return;
    }
    if (thread_ == nullptr || !thread_->isRunning() || !connectResult_.session) {
        onDone(false, tr("会话线程已退出"));
        return;
    }
    if (probeInFlight_) {
        return;
    }
    probeInFlight_ = true;
    const std::uint64_t generation = connectGeneration_;
    auto* self = this;
    thread_->post(
        core::ssh::TaskPriority::Control,
        [self, generation, deepSftpProbe, onDone](core::ssh::SessionContext& ctx) {
            bool alive = true;
            std::string reason;
            if (ctx.session() == nullptr || ssh_is_connected(ctx.session()) == 0) {
                alive = false;
                reason = "ssh_is_connected returned false";
            } else {
                const int rc = ssh_send_ignore(ctx.session(), "");
                if (rc == SSH_ERROR) {
                    alive = false;
                    const char* msg = ssh_get_error(ctx.session());
                    reason = (msg != nullptr && msg[0] != '\0') ? msg : "ssh_send_ignore failed";
                } else if (deepSftpProbe && self->sftpClient_ != nullptr) {
                    (void)ctx.runBlocking([&] {
                        sftp_attributes attr = sftp_stat(self->sftpClient_->get(), ".");
                        if (attr != nullptr) {
                            sftp_attributes_free(attr);
                            return TaskStatus::success();
                        }
                        const int sftpErr = sftp_get_error(self->sftpClient_->get());
                        const bool fatal =
                            (ssh_is_connected(ctx.session()) == 0) ||
                            (ssh_get_error_code(ctx.session()) == SSH_FATAL) ||
                            (sftpErr == SSH_FX_CONNECTION_LOST) ||
                            (sftpErr == SSH_FX_NO_CONNECTION) ||
                            (sftpErr == SSH_FX_EOF);
                        if (fatal) {
                            alive = false;
                            const char* msg = ssh_get_error(ctx.session());
                            reason = (msg != nullptr && msg[0] != '\0')
                                         ? msg
                                         : core::sftp::sftpErrorText(self->sftpClient_->get());
                        }
                        return TaskStatus::success();
                    });
                }
            }
            const QString reasonQ = QString::fromStdString(reason);
            QMetaObject::invokeMethod(
                self,
                [self, generation, alive, reasonQ, onDone] {
                    if (generation != self->connectGeneration_) {
                        return;
                    }
                    self->probeInFlight_ = false;
                    if (self->state_ != ConnState::Connected) {
                        return;
                    }
                    onDone(alive, reasonQ);
                },
                Qt::QueuedConnection);
            return TaskStatus::success();
        });
}

void SessionController::createSftpClientAsync(std::function<void(TaskStatus)> onDone) {
    if (thread_ == nullptr || !connectResult_.session) {
        onDone(TaskStatus::error(0, "session not adopted"));
        return;
    }
    // 所有权经 shared_ptr<unique_ptr<...>> 从循环线程移交主线程（避免跨线程写成员）
    auto holder = std::make_shared<std::unique_ptr<SftpClient>>();
    auto errHolder = std::make_shared<std::string>();
    auto* self = this;
    thread_->post(
        core::ssh::TaskPriority::Control,
        [self, holder, errHolder, onDone](core::ssh::SessionContext& ctx) {
            TaskStatus st = ctx.runBlocking([&] {
                // 不得加 const：SftpCreateResult 仅可移动，const 会使下方
                // std::move(created.sftp) 退化为 const&& → 命中已删除的拷贝构造（C2280）
                core::sftp::SftpCreateResult created = SftpClient::create(ctx.session());
                if (!created.ok) {
                    *errHolder = created.errorText;
                    return TaskStatus::error(0, created.errorText);
                }
                *holder = std::make_unique<SftpClient>(std::move(created.sftp));
                return TaskStatus::success();
            });
            QMetaObject::invokeMethod(
                self, [self, holder, errHolder, st, onDone] {
                    if (st.ok() && holder && *holder) {
                        self->sftpClient_ = std::move(*holder);  // unique_ptr 移动赋值
                        emit self->sftpReady();
                    } else {
                        self->lastError_ = QString::fromStdString(*errHolder);
                        // SFTP 初始化失败同样显式上报（禁止静默：会话在但不可用）
                        emit self->sessionError(self->lastError_);
                    }
                    onDone(st);
                },
                Qt::QueuedConnection);
            return st;
        });
}

void SessionController::disconnectSession() {
    if (state_ == ConnState::Disconnected && thread_ == nullptr) {
        return;  // 幂等
    }
    ++connectGeneration_;  // 若在 Connecting 态：作废在飞建连线程的回调
    if (connectCancel_) {
        connectCancel_->store(true, std::memory_order_release);
        connectCancel_.reset();
    }
    enterDisconnected();
    emit connectionStateChanged();
}

void SessionController::enterDisconnected() {
    // ---- P0 析构红线（T1.3 勘误 1）：顺序不可调换 ----
    // 1. 停止 SessionThread（join；此后无 libssh 调用在飞）
    if (thread_) {
        thread_->stop();
    }
    // 2. sftp_free（连带 sftp channel）——必须先于 ssh_disconnect：
    //    ssh_disconnect 会释放 session 全部 channel，先断开则 sftp_free 悬空（AV 实证）
    sftpClient_.reset();
    // 3. ssh_disconnect（释放全部 channel 并关闭传输）
    if (connectResult_.session) {
        ssh_disconnect(connectResult_.session.get());
    }
    // 4. ssh_event_free（事件环引用 session，须先于 ssh_free）
    connectResult_.event.reset();
    // 5. ssh_free（SshSessionGuard）
    connectResult_.session.reset();
    // 6. 反向拆除多跳转发隧道（末跳 → 首跳；须晚于目标会话释放）
    while (!connectResult_.proxyTunnels.empty()) {
        connectResult_.proxyTunnels.pop_back();
    }
    // 7. 线程对象释放（已 join）
    thread_.reset();

    state_ = ConnState::Disconnected;
    probeInFlight_ = false;
    connectedSnapshot_.clear();
    lastParams_ = {};
}

} // namespace sshfm::ui
