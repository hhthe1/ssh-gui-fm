#pragma once

// ============================================================================
// Phase 1 T1.1 — SessionThread：每 ssh_session 独占一条线程 + 统一非阻塞事件循环
//
// 规格依据：c_gui_ssh_v2_1.md §4（P0 级架构红线）+ docs/phase0-施工日志.md §7。
// 本骨架为全项目核心可复用组件，**禁止任何绕过它的 libssh 调用**。
//
// 铁律（libssh 官方 Chapter 8 / 规格书 §4）：
//   1. 同一 ssh_session 及其所有 channel/sftp 严禁多线程并发访问
//      → 本组件保证所有 libssh 调用只发生在 SessionThread 唯一的循环线程上
//        （或 runBlocking 短阻塞事务内，此时 session 已从事件环摘除）。
//   2. 严禁"阻塞式任务队列"：ssh_connector 的数据泵送只在 ssh_event_dopoll
//      时触发，循环必须尽快回到 dopoll（每轮 dopoll 超时硬上限 20ms）。
//   3. 必须阻塞的控制指令（readdir/stat 等）走短事务：
//      remove_session → ssh_set_blocking(1) → 执行 → ssh_set_blocking(0) → add_session。
//
// core/ 零 Qt 护栏：本文件只依赖 libssh + STL（CMake 隔离护栏强制，见
// src/core/CMakeLists.txt）。UI 侧（Qt）只通过 AuthDispatcher / future 交互。
// ============================================================================

#include <libssh/libssh.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

namespace sshfm::core::ssh {

// ============================== 任务结果 ==============================

struct TaskStatus {
    enum class Code { Ok, Error, Cancelled, Timeout };

    Code code = Code::Ok;
    int sshErrorCode = 0;    // libssh 返回码（SSH_OK/SSH_ERROR/SSH_AGAIN；0.12.2 详细错误为负 errno）
    std::string message;     // 人类可读说明（日志/UI 展示用）

    static TaskStatus success() { return {}; }
    static TaskStatus error(int rc, std::string msg) {
        return {Code::Error, rc, std::move(msg)};
    }
    static TaskStatus cancelled() { return {Code::Cancelled, 0, "cancelled"}; }
    static TaskStatus timeout() { return {Code::Timeout, 0, "timeout"}; }

    bool ok() const { return code == Code::Ok; }
};

// 任务优先级：控制指令可插队。每轮循环先排干全部 Control（FIFO），
// 至多再执行 1 个 Normal——保证循环尽快回到 dopoll，隧道/SFTP 泵送不被饿死。
enum class TaskPriority { Control = 0, Normal = 1 };

// ============================ 认证交互桥 ============================
// 后台遇到未知 HostKey / 密码 / Passphrase / 2FA 时：会话线程创建一次性
// AuthPromise 交给 AuthDispatcher（UI 层负责经 Qt::QueuedConnection 编组到
// 主线程弹模态框），会话线程在 promise/future 上挂起等待唤醒（规格书 §4）。
// core/ 不感知 Qt：Dispatcher 的编组实现属于 ui/ 层（T1.2 接线）。

enum class AuthKind { Password, Passphrase, KeyboardInteractive, HostKeyUnknown, HostKeyChanged };

struct AuthRequest {
    AuthKind kind = AuthKind::Password;
    std::string prompt;       // 提示文本（如 keyboard-interactive 的服务端指令）
    std::string username;     // 用户名提示
    std::string host;         // 目标主机（跳板与目标机分别保存凭据时精确区分）
    int port = 0;             // 目标端口（0 = 未指定）
    bool isJumpHop = false;   // true = ProxyJump 前置跳板，false = 最终目标主机
    std::string fingerprint;  // SHA256 指纹（HostKeyUnknown / HostKeyChanged 时展示）
    bool secretEcho = true;   // false = 密码/口令类（UI 应掩码输入）
};

struct AuthResponse {
    bool approved = false;    // false = 用户取消 → 任务方应中止后续流程
    std::string secret;       // 密码 / Passphrase / OTP
};

// 一次性 promise（线程安全；重复 fulfill 忽略）。会话线程创建，UI 线程 fulfill。
class AuthPromise {
public:
    AuthPromise() : impl_(std::make_shared<Impl>()) {
        impl_->future = impl_->promise.get_future();
    }

    // UI 线程调用：提交结果（仅第一次调用生效）
    void fulfill(AuthResponse response) {
        bool expected = false;
        if (impl_->settled.compare_exchange_strong(expected, true)) {
            impl_->promise.set_value(std::move(response));
        }
    }

    // 会话线程调用：等待落定。timeoutMs < 0 → 无限等待；返回 false 表示超时
    // （超时后 UI 若再 fulfill 不会崩溃：settled 原子保护 + shared_ptr 生命周期）。
    bool waitSettled(long long timeoutMs) const {
        if (timeoutMs < 0) {
            impl_->future.wait();
            return true;
        }
        return impl_->future.wait_for(std::chrono::milliseconds(timeoutMs)) ==
               std::future_status::ready;
    }

    // 读取结果（仅在 waitSettled 返回 true 后调用一次）
    AuthResponse response() const { return impl_->future.get(); }

private:
    struct Impl {
        std::promise<AuthResponse> promise;
        std::future<AuthResponse> future;
        std::atomic_bool settled{false};
    };
    std::shared_ptr<Impl> impl_;
};

// 认证分发器：在**会话线程**上被调用；实现方负责把请求编组到 UI 线程
// （空 = 无 UI 桥，requestAuth 直接返回 Timeout）。
using AuthDispatcher = std::function<void(const AuthRequest&, std::shared_ptr<AuthPromise>)>;

// ========================= 事件循环后端（测试接缝） =========================
// 生产实现 LibsshEventLoop 包装 ssh_event/ssh_session；单元测试注入 Fake
// 模拟慢速/高延迟链路、记录调用序列（规格书 §7：T1.1 必须附单元测试）。

class IEventLoopBackend {
public:
    virtual ~IEventLoopBackend() = default;

    // 驱动一轮 I/O。timeoutMs 已由 SessionThread 钳制到 [1, kMaxDopollMs]。
    // 返回值语义同 ssh_event_dopoll：SSH_OK（含超时）/ SSH_AGAIN / SSH_ERROR（致命）。
    // 循环只把 SSH_ERROR 当致命错误；SSH_AGAIN 容忍并继续。
    virtual int dopoll(int timeoutMs) = 0;

    // 短阻塞事务开始（规格书 §4 规则 3）：ssh_event_remove_session → ssh_set_blocking(1)
    virtual void beginBlockingTransaction() = 0;

    // 短阻塞事务结束：ssh_set_blocking(0) → ssh_event_add_session
    virtual void endBlockingTransaction() = 0;
};

// 生产后端：包装已完成建连/认证（阻塞态）的 ssh_session + ssh_event。零 Qt。
class LibsshEventLoop final : public IEventLoopBackend {
public:
    LibsshEventLoop(ssh_session session, ssh_event event);

    int dopoll(int timeoutMs) override;
    void beginBlockingTransaction() override;
    void endBlockingTransaction() override;

    ssh_session session() const noexcept { return session_; }
    ssh_event event() const noexcept { return event_; }

private:
    ssh_session session_;
    ssh_event event_;
};

// ============================== 任务上下文 ==============================

class SessionThread;

// 任务访问 session/backend 的唯一句柄（仅在循环线程、任务执行期间有效）。
class SessionContext {
public:
    SessionContext(SessionThread& owner, IEventLoopBackend& backend, ssh_session session);

    ssh_session session() const noexcept { return session_; }
    IEventLoopBackend& backend() noexcept { return backend_; }

    // 短阻塞事务（规格书 §4 规则 3）：必须阻塞的控制指令（readdir/stat/mkdir…）
    // 的安全切换执行点。嵌套调用被拒绝（返回 Error）；fn 抛出异常时仍保证
    // 恢复非阻塞并重新挂回事件环（RAII），异常转译为 TaskStatus::Error。
    // fn 应当短小；长操作请切块并周期性调用 yieldToEventLoop()。
    TaskStatus runBlocking(const std::function<TaskStatus()>& fn);

    // 让出一拍事件循环（dopoll + 控制 burst，不执行 Normal 任务避免递归）：
    // 长任务（传输循环等）必须周期性调用，防止隧道/SFTP 泵送停摆。
    // T2.5 sftp_pipeline 的 aio 泵（begin×N 填窗口 / wait SSH_AGAIN 让出）基于此。
    void yieldToEventLoop();

    // 认证桥（见 AuthPromise）：会话线程调用，挂起等待 UI 应答。
    // 成功时 status.ok() 且 responseOut 被填充；用户取消 → Ok + approved=false；
    // 无 Dispatcher 或等待超时 → Timeout。
    TaskStatus requestAuth(const AuthRequest& request, AuthResponse& responseOut);

private:
    SessionThread& owner_;
    IEventLoopBackend& backend_;
    ssh_session session_;
};

// ========================= 非阻塞 aio 重试封装 =========================
// 规格书 §4 规则 2：sftp_aio_wait_* 返回 SSH_AGAIN 时让出 dopoll，
// **下次必须使用同一 aio 句柄重试**；无效（空）句柄 "may never return"，
// 封装层强制非空校验。sftp_pipeline（T2.5）复用本模板。
//
//   handle  — aio/sftp 句柄（空 → 立即 Error，绝不调用 waitFn）
//   waitFn  — 返回 libssh 返回码的等待调用（内部使用同一句柄）
//   yieldFn — SSH_AGAIN 时的让出回调（SessionContext::yieldToEventLoop）
template <typename WaitFn, typename YieldFn>
TaskStatus waitAioWithRetry(void* handle, WaitFn&& waitFn, YieldFn&& yieldFn) {
    if (handle == nullptr) {
        return TaskStatus::error(0, "null aio/sftp handle (refusing to call wait: may never return)");
    }
    for (;;) {
        const int rc = waitFn();
        if (rc == SSH_OK) {
            return TaskStatus::success();
        }
        if (rc == SSH_AGAIN) {
            yieldFn();  // 让出给 dopoll；下一轮用同一句柄重试
            continue;
        }
        return TaskStatus::error(rc, "aio wait failed");
    }
}

// ============================== SessionThread ==============================

// --------------------------- 空闲保活计时（T1.3） ---------------------------
// 纯逻辑、时钟可注入（单测「保活触发时机」）。
// 勘误背景：libssh 0.12.2 无 SSH_OPTIONS_SERVER_ALIVE_* 选项（规格书 §5.2 保活
// 条款失效），也不暴露流量计数器 → 「N 秒无包收发」无法精确检测，退化为
// **周期发送** ssh_send_ignore（默认 30s）。目的不变：防网关空闲掐断。
// markActivity 预留给未来真实流量信号接入（接入后语义升级为真·空闲检测）。
class KeepaliveTimer {
public:
    using NowMs = std::function<int64_t()>;

    KeepaliveTimer() = default;
    explicit KeepaliveTimer(int intervalSec) : intervalSec_(intervalSec) {}

    void setIntervalSec(int sec) { intervalSec_ = sec; }
    int intervalSec() const { return intervalSec_; }

    static int64_t defaultNowMs();
    int64_t now() const { return nowFn_ ? nowFn_() : defaultNowMs(); }

    /// 首次调用锚定时钟并返回 false（避免 steady_clock 大基数导致首轮即触发）。
    /// intervalSec <= 0 → 恒 false（保活关闭）。非 const：首调惰性锚定。
    bool shouldSend(int64_t nowMs);

    void markSent(int64_t nowMs);
    /// 预留：真实流量信号接入时重置计时（当前未接线，见类注释勘误）
    void markActivity(int64_t nowMs);

private:
    int intervalSec_ = 30;
    int64_t lastSendMs_ = 0;
    bool started_ = false;
    NowMs nowFn_;
};

class SessionThread {
public:
    struct Options {
        int dopollTimeoutMs = 20;         // 每轮 dopoll 超时；钳制到 [1, kMaxDopollMs]
        long long authTimeoutMs = -1;     // 认证等待超时；-1 = 无限
        AuthDispatcher authDispatcher;    // 空 = 无 UI 桥
        // 空闲保活（T1.3）：周期 ssh_send_ignore 间隔秒数；0 = 关闭。
        // 注：0.12.2 无流量计数器，「无包收发」退化为周期发送（见 KeepaliveTimer 注释）
        int keepaliveIntervalSec = 30;
    };

    static constexpr int kMaxDopollMs = 20;  // 规格书 §4：dopoll(event, ≤20ms)

    explicit SessionThread(Options options = {});
    ~SessionThread();  // 等价 stop()：请求停止 → 排干剩余任务（Cancelled）→ join

    SessionThread(const SessionThread&) = delete;
    SessionThread& operator=(const SessionThread&) = delete;

    // ---- 装配（必须在 start() 之前，属主线程调用）----

    // 注入自定义事件循环后端（单元测试用；所有权移交）。
    void setBackend(std::unique_ptr<IEventLoopBackend> backend);

    // 接管一条已在**阻塞态**完成建连/认证/SFTP 初始化的会话，切入非阻塞事件循环：
    //   ssh_set_blocking(session, 0) → ssh_event_add_session → LibsshEventLoop。
    // 如需在非阻塞态**中途**追加 SFTP：走 runBlocking 短事务，内部用两参
    // sftp_new_channel(session, channel)（libssh 0.12.2 实测签名；channel 须先
    // open_session + request_subsystem("sftp")）——见 phase0 施工日志 §3 坑 9 / §7 勘误。
    // 失败抛出 std::runtime_error。
    void adoptBlockingSession(ssh_session session, ssh_event event);

    // ---- 生命周期 ----

    bool start();  // 启动循环线程；后端缺失或已启动 → false
    void stop();   // 幂等：请求停止 → 未执行任务以 Cancelled 落定 → join

    bool isRunning() const noexcept { return running_.load(std::memory_order_acquire); }

    // ---- 任务投递（线程安全，任意线程可调用）----

    // 任务在循环线程执行，经 SessionContext 访问 session（禁止绕过）。
    // 返回的 future 在任务落定（完成/取消/致命错误）时就绪。
    template <typename TaskFn>
    auto post(TaskPriority priority, TaskFn&& task) -> std::future<TaskStatus> {
        auto promise = std::make_shared<std::promise<TaskStatus>>();
        auto future = promise->get_future();
        auto wrapped = [this, fn = std::forward<TaskFn>(task), promise]() {
            promise->set_value(this->runUserTask(fn));
        };
        auto discard = [promise](TaskStatus status) { promise->set_value(std::move(status)); };
        if (!enqueue(priority, std::move(wrapped), std::move(discard))) {
            discard(TaskStatus::cancelled());  // 已停止：立即落定
        }
        return future;
    }

private:
    struct QueuedTask {
        TaskPriority priority;
        std::uint64_t seq;                 // 同优先级 FIFO 序号
        std::function<void()> run;
        std::function<void(TaskStatus)> discard;  // 未执行即被排干时的落定路径
    };

    // 循环线程：构造 SessionContext 并执行用户任务（异常转译为 Error）
    TaskStatus runUserTask(const std::function<TaskStatus(SessionContext&)>& fn);

    bool enqueue(TaskPriority priority, std::function<void()> run,
                 std::function<void(TaskStatus)> discard);
    std::function<void()> dequeueFront(TaskPriority priority);
    void runControlBurst();       // 排干全部 Control（FIFO）
    void runOneSlice();           // 控制 burst + 至多 1 个 Normal
    void maybeSendKeepalive();    // 周期保活（T1.3；session 为空/关闭时跳过）
    void drainPending(TaskStatus status);  // 排干两队列并以 status 落定
    void runLoop();
    void yieldOnce();             // yieldToEventLoop 的实现（防递归）

    TaskStatus requestAuthImpl(const AuthRequest& request, AuthResponse& responseOut);

    Options options_;
    int dopollMs_ = kMaxDopollMs;  // 钳制后的 dopoll 超时

    std::unique_ptr<IEventLoopBackend> backend_;
    ssh_session session_ = nullptr;

    std::thread thread_;
    std::atomic_bool running_{false};
    std::atomic_bool stopRequested_{false};
    std::atomic_bool inBlockingTransaction_{false};
    std::atomic_bool yielding_{false};

    std::mutex queueMutex_;
    std::condition_variable queueCv_;
    std::deque<QueuedTask> controlQueue_;
    std::deque<QueuedTask> normalQueue_;
    std::uint64_t nextSeq_ = 0;
    KeepaliveTimer keepalive_;

    friend class SessionContext;
};

} // namespace sshfm::core::ssh
