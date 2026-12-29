#include "ui/qt_auth_bridge.hpp"

#include <QMetaObject>
#include <QThread>

#include <utility>

#include "ui/dialogs/auth_dialog.hpp"
#include "ui/dialogs/hostkey_dialog.hpp"

namespace sshfm::ui {

using core::ssh::AuthKind;
using core::ssh::AuthPromise;
using core::ssh::AuthRequest;
using core::ssh::AuthResponse;
using core::ssh::ConnectOptions;
using core::ssh::ConnectResult;
using core::ssh::HostKeyInfo;
using core::ssh::HostKeyState;
using core::ssh::SessionOpener;

QtAuthBridge::QtAuthBridge(QObject* parent) : QObject(parent) {}

core::ssh::AuthDispatcher QtAuthBridge::makeDispatcher() {
    // 生命周期契约见头文件：bridge 须存活于所有使用它的线程之后。
    return [this](const AuthRequest& request, std::shared_ptr<AuthPromise> promise) {
        // 会话/连接工作线程 → 编组到 bridge 所在线程（UI 主线程）执行弹窗
        QMetaObject::invokeMethod(
            this, [this, request, promise] { handleRequest(request, promise); },
            Qt::QueuedConnection);
    };
}

AuthResponse QtAuthBridge::requestSync(const AuthRequest& request) {
    if (QThread::currentThread() == thread()) {
        return showDialog(request);  // 已在主线程：直接弹窗（防死锁降级）
    }
    auto promise = std::make_shared<AuthPromise>();
    QMetaObject::invokeMethod(
        this, [this, request, promise] { handleRequest(request, promise); },
        Qt::QueuedConnection);
    // 对话框关闭必然 fulfill（接受/拒绝/关闭三条路径），无限等待安全
    (void)promise->waitSettled(-1);
    return promise->response();
}

void QtAuthBridge::handleRequest(const AuthRequest& request, std::shared_ptr<AuthPromise> promise) {
    if (!promise) {
        return;
    }
    promise->fulfill(showDialog(request));
}

AuthResponse QtAuthBridge::showDialog(const AuthRequest& request) {
    switch (request.kind) {
    case AuthKind::HostKeyUnknown: {
        HostKeyInfo info;
        info.state = HostKeyState::Unknown;
        info.fingerprintSha256 = request.fingerprint;
        return AuthResponse{HostKeyDialog::confirmUnknownHostKey(nullptr, info), {}};
    }
    case AuthKind::HostKeyChanged: {
        // 红色高危展示；核心层无条件中止，此处应答值被忽略
        HostKeyInfo info;
        info.state = HostKeyState::Changed;
        info.fingerprintSha256 = request.fingerprint;
        HostKeyDialog::warnHostKeyMismatch(nullptr, info);
        return AuthResponse{false, {}};
    }
    case AuthKind::Password:
    case AuthKind::Passphrase:
    case AuthKind::KeyboardInteractive:
    default:
        return AuthDialog::ask(nullptr, request);
    }
}

core::ssh::AuthRequest hostKeyInfoToAuthRequest(const HostKeyInfo& info) {
    AuthRequest request;
    request.kind = (info.state == HostKeyState::Unknown || info.state == HostKeyState::NotFound)
                       ? AuthKind::HostKeyUnknown
                       : AuthKind::HostKeyChanged;  // Changed/Other → 红色阻断展示
    request.fingerprint = info.fingerprintSha256;
    request.secretEcho = true;
    return request;
}

std::future<ConnectResult> runConnectInBackground(
    QtAuthBridge& bridge,
    const ConnectOptions& options,
    std::function<void(const AuthRequest&, const AuthResponse&)> onSecretProvided) {
    // SecretProvider / HostKeyDecider 在连接线程同步调用 → 经 bridge 编组回主线程
    core::ssh::SecretProvider getSecret = [&bridge, onSecretProvided](const AuthRequest& request) {
        const AuthResponse resp = bridge.requestSync(request);
        if (onSecretProvided && resp.approved && !resp.secret.empty()) {
            onSecretProvided(request, resp);
        }
        return resp;
    };
    core::ssh::HostKeyDecider decideHostKey = [&bridge](const HostKeyInfo& info) {
        const AuthResponse response = bridge.requestSync(hostKeyInfoToAuthRequest(info));
        return response.approved;  // CHANGED/OTHER 时核心强制忽略此值
    };
    return std::async(std::launch::async,
                      [options, getSecret, decideHostKey] {
                          return SessionOpener::connect(options, getSecret, decideHostKey);
                      });
}

} // namespace sshfm::ui