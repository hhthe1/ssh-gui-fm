#include "core/ssh/session_thread.hpp"

#include <algorithm>
#include <chrono>
#include <exception>
#include <vector>

namespace sshfm::core::ssh {

// ----------------------------- KeepaliveTimer -----------------------------

int64_t KeepaliveTimer::defaultNowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

bool KeepaliveTimer::shouldSend(int64_t nowMs) {
    if (!started_) {
        lastSendMs_ = nowMs;  // 首调锚定：避免 steady_clock 大基数首轮即触发
        started_ = true;
        return false;
    }
    if (intervalSec_ <= 0) {
        return false;
    }
    return nowMs - lastSendMs_ >= static_cast<int64_t>(intervalSec_) * 1000;
}

void KeepaliveTimer::markSent(int64_t nowMs) {
    lastSendMs_ = nowMs;
    started_ = true;
}

void KeepaliveTimer::markActivity(int64_t nowMs) {
    lastSendMs_ = nowMs;
    started_ = true;
}

// ============================ LibsshEventLoop ============================

LibsshEventLoop::LibsshEventLoop(ssh_session session, ssh_event event)
    : session_(session), event_(event) {
    if (session_ == nullptr || event_ == nullptr) {
        throw std::invalid_argument("LibsshEventLoop: null session/event");
    }
}

int LibsshEventLoop::dopoll(int timeoutMs) {
    // 规格书 §4：唯一 I/O 驱动点；调用方（SessionThread）已钳制 ≤ 20ms
    return ssh_event_dopoll(event_, timeoutMs);
}

void LibsshEventLoop::beginBlockingTransaction() {
    // 规格书 §4 规则 3 前半：摘出事件环 → 切阻塞态。
    // remove_session 对未挂载的 session 返回 SSH_ERROR，此处容错（幂等语义）。
    (void)ssh_event_remove_session(event_, session_);
    ssh_set_blocking(session_, 1);
}

void LibsshEventLoop::endBlockingTransaction() {
    // 规格书 §4 规则 3 后半：恢复非阻塞 → 挂回事件环。
    ssh_set_blocking(session_, 0);
    (void)ssh_event_add_session(event_, session_);
}

// ============================ SessionContext ============================

SessionContext::SessionContext(SessionThread& owner, IEventLoopBackend& backend,
                               ssh_session session)
    : owner_(owner), backend_(backend), session_(session) {}

TaskStatus SessionContext::runBlocking(const std::function<TaskStatus()>& fn) {
    // 嵌套拒绝：事务期间 session 处于阻塞态且已摘出事件环，重入会破坏恢复顺序
    bool expected = false;
    if (!owner_.inBlockingTransaction_.compare_exchange_strong(expected, true)) {
        return TaskStatus::error(0, "nested blocking transaction refused");
    }

    backend_.beginBlockingTransaction();
    try {
        TaskStatus status = fn();
        backend_.endBlockingTransaction();
        owner_.inBlockingTransaction_.store(false);
        return status;
    } catch (...) {
        // 异常路径同样必须恢复非阻塞并挂回事件环，否则隧道永久停摆
        backend_.endBlockingTransaction();
        owner_.inBlockingTransaction_.store(false);
        throw;
    }
}

void SessionContext::yieldToEventLoop() { owner_.yieldOnce(); }

TaskStatus SessionContext::requestAuth(const AuthRequest& request, AuthResponse& responseOut) {
    return owner_.requestAuthImpl(request, responseOut);
}

// ============================ SessionThread ============================

SessionThread::SessionThread(Options options) : options_(std::move(options)) {
    dopollMs_ = std::clamp(options_.dopollTimeoutMs, 1, kMaxDopollMs);
    keepalive_.setIntervalSec(options_.keepaliveIntervalSec);
}

SessionThread::~SessionThread() { stop(); }

void SessionThread::setBackend(std::unique_ptr<IEventLoopBackend> backend) {
    if (running_.load()) {
        throw std::logic_error("setBackend: must be called before start()");
    }
    backend_ = std::move(backend);
}

void SessionThread::adoptBlockingSession(ssh_session session, ssh_event event) {
    if (running_.load()) {
        throw std::logic_error("adoptBlockingSession: must be called before start()");
    }
    if (session == nullptr || event == nullptr) {
        throw std::invalid_argument("adoptBlockingSession: null session/event");
    }
    // 规格书 §4：建连/认证（阻塞态一次性完成）后切入非阻塞统一事件循环
    // 注意：libssh 的 ssh_set_blocking 返回 void（无失败码可查）
    ssh_set_blocking(session, 0);
    if (ssh_event_add_session(event, session) != SSH_OK) {
        throw std::runtime_error("adoptBlockingSession: ssh_event_add_session failed");
    }
    session_ = session;
    backend_ = std::make_unique<LibsshEventLoop>(session, event);
}

bool SessionThread::start() {
    bool expected = false;
    if (!running_.compare_exchange_strong(expected, true)) {
        return false;  // 已启动
    }
    if (backend_ == nullptr) {
        running_.store(false);
        return false;  // 无后端：拒绝启动
    }
    stopRequested_.store(false);
    thread_ = std::thread([this] { runLoop(); });
    return true;
}

void SessionThread::stop() {
    stopRequested_.store(true);
    queueCv_.notify_all();
    if (thread_.joinable()) {
        thread_.join();
    }
}

bool SessionThread::enqueue(TaskPriority priority, std::function<void()> run,
                            std::function<void(TaskStatus)> discard) {
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        if (stopRequested_.load()) {
            return false;
        }
        QueuedTask task;
        task.priority = priority;
        task.seq = nextSeq_++;
        task.run = std::move(run);
        task.discard = std::move(discard);
        (priority == TaskPriority::Control ? controlQueue_ : normalQueue_).push_back(std::move(task));
    }
    queueCv_.notify_one();
    return true;
}

std::function<void()> SessionThread::dequeueFront(TaskPriority priority) {
    std::lock_guard<std::mutex> lock(queueMutex_);
    auto& queue = (priority == TaskPriority::Control) ? controlQueue_ : normalQueue_;
    if (queue.empty()) {
        return nullptr;
    }
    auto run = std::move(queue.front().run);
    queue.pop_front();
    return run;
}

void SessionThread::runControlBurst() {
    // 控制 burst：排干全部 Control（FIFO），保证控制指令插队（规格书 §4）
    for (;;) {
        auto run = dequeueFront(TaskPriority::Control);
        if (!run) {
            break;
        }
        run();
    }
}

void SessionThread::runOneSlice() {
    runControlBurst();
    // 每轮至多 1 个 Normal：把循环时间片让回 dopoll，避免批量任务饿死隧道泵送
    if (auto run = dequeueFront(TaskPriority::Normal)) {
        run();
    }
}

void SessionThread::drainPending(TaskStatus status) {
    for (;;) {
        QueuedTask task;
        {
            std::lock_guard<std::mutex> lock(queueMutex_);
            if (controlQueue_.empty() && normalQueue_.empty()) {
                break;
            }
            if (!controlQueue_.empty()) {
                task = std::move(controlQueue_.front());
                controlQueue_.pop_front();
            } else {
                task = std::move(normalQueue_.front());
                normalQueue_.pop_front();
            }
        }
        if (task.discard) {
            task.discard(status);
        }
    }
}

TaskStatus SessionThread::runUserTask(const std::function<TaskStatus(SessionContext&)>& fn) {
    SessionContext ctx(*this, *backend_, session_);
    try {
        return fn(ctx);
    } catch (const std::exception& e) {
        return TaskStatus::error(0, e.what());
    } catch (...) {
        return TaskStatus::error(0, "unknown exception in session task");
    }
}

void SessionThread::yieldOnce() {
    // 防递归：控制任务/嵌套 yield 不再下钻（主循环下一轮自然会驱动）
    bool expected = false;
    if (!yielding_.compare_exchange_strong(expected, true)) {
        return;
    }
    if (backend_) {
        (void)backend_->dopoll(dopollMs_);  // 致命错误留给主循环下一轮检测
        runControlBurst();                  // 只跑控制 burst，不执行 Normal（避免递归任务）
    }
    yielding_.store(false);
}

void SessionThread::maybeSendKeepalive() {
    // T1.3 空闲保活：周期 ssh_send_ignore（0.12.2 无流量计数器，退化周期发送；
    // 见 KeepaliveTimer 注释）。仅在循环线程执行（libssh 单线程铁律）。
    if (options_.keepaliveIntervalSec <= 0 || session_ == nullptr || backend_ == nullptr) {
        return;
    }
    const int64_t now = keepalive_.now();
    if (!keepalive_.shouldSend(now)) {
        return;
    }
    const int rc = ssh_send_ignore(session_, "");
    if (rc == SSH_AGAIN) {
        return;  // 发送缓冲满：不推进时钟，下一轮重试
    }
    // SSH_OK / SSH_ERROR：推进时钟避免紧循环重试（session 死亡由 dopoll 致命检测兜底）
    keepalive_.markSent(now);
}

TaskStatus SessionThread::requestAuthImpl(const AuthRequest& request, AuthResponse& responseOut) {
    if (!options_.authDispatcher) {
        return TaskStatus::timeout();  // 无 UI 桥：立即超时（调用方可降级处理）
    }
    auto promise = std::make_shared<AuthPromise>();
    options_.authDispatcher(request, promise);  // 会话线程调用；UI 侧负责编组
    if (!promise->waitSettled(options_.authTimeoutMs)) {
        return TaskStatus::timeout();
    }
    responseOut = promise->response();
    return TaskStatus::success();
}

void SessionThread::runLoop() {
    while (!stopRequested_.load(std::memory_order_relaxed)) {
        int rc = backend_->dopoll(dopollMs_);
        if (rc == SSH_ERROR) {
            // 致命错误（session 死亡等）：剩余任务以 Error 落定并退出循环
            drainPending(TaskStatus::error(rc, "ssh_event_dopoll fatal error"));
            break;
        }
        runOneSlice();
        maybeSendKeepalive();
    }
    // 正常停止路径：未执行任务全部 Cancelled（已出队执行的任务不受影响）
    drainPending(TaskStatus::cancelled());
    running_.store(false, std::memory_order_release);
}

} // namespace sshfm::core::ssh
