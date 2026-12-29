#pragma once

// ============================================================================
// Phase 1 T1.2 — QtAuthBridge：AuthDispatcher 的 Qt 侧编组
//
// core/ 零 Qt：SessionOpener/SessionThread 只认识 std::function + AuthPromise。
// 本桥负责把「会话/连接工作线程上的认证请求」经 QueuedConnection 编组到 UI 主
// 线程，弹模态（auth_dialog / hostkey_dialog），再把结果回填 AuthPromise。
//
// 生命周期契约：bridge 必须存活于所有使用它的会话/连接线程之后
// （先 stop/join SessionThread、等 connect future 落定，再销毁 bridge）。
// ============================================================================

#include <QObject>

#include <functional>
#include <future>
#include <memory>

#include "core/ssh/session_opener.hpp"
#include "core/ssh/session_thread.hpp"

namespace sshfm::ui {

class QtAuthBridge : public QObject {
    Q_OBJECT
public:
    explicit QtAuthBridge(QObject* parent = nullptr);

    /// 生成 core 可用的认证分发器（SessionThread::Options::authDispatcher /
    /// SessionOpener 的 SecretProvider/HostKeyDecider 底层同源）。
    /// 可在任意线程调用；内部经 QueuedConnection 编组到本对象线程（UI 主线程）。
    core::ssh::AuthDispatcher makeDispatcher();

    /// 同步请求（在连接/会话工作线程调用）：编组到主线程弹模态并阻塞等待结果。
    /// 在主线程调用时自动降级为直接弹窗（不会死锁）。
    core::ssh::AuthResponse requestSync(const core::ssh::AuthRequest& request);

private:
    // 主线程执行：按 AuthKind 路由到对应模态并回填 promise
    void handleRequest(const core::ssh::AuthRequest& request,
                       std::shared_ptr<core::ssh::AuthPromise> promise);
    core::ssh::AuthResponse showDialog(const core::ssh::AuthRequest& request);
};

// 在后台线程运行 core::SessionOpener::connect（对话框经 bridge 弹在主线程）。
// 返回的 future 在连接流程落定后就绪；析构该 future 会等待线程结束（join 语义）。
std::future<core::ssh::ConnectResult> runConnectInBackground(
    QtAuthBridge& bridge,
    const core::ssh::ConnectOptions& options,
    std::function<void(const core::ssh::AuthRequest&, const core::ssh::AuthResponse&)>
        onSecretProvided = {});

// HostKeyInfo → AuthRequest 映射（CHANGED/OTHER → HostKeyChanged 红色展示路径）
core::ssh::AuthRequest hostKeyInfoToAuthRequest(const core::ssh::HostKeyInfo& info);

} // namespace sshfm::ui