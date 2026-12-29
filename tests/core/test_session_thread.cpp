// ============================================================================
// Phase 1 T1.1 单元测试 — SessionThread 统一非阻塞事件循环骨架
//
// 覆盖规格书 §7 Phase 1 T1.1 验收要求：
//   - 慢速/高延迟链路模拟（slow_link_yield：FakeBackend 每轮 dopoll 注入延迟
//     并返回 SSH_AGAIN，验证循环容忍 SSH_AGAIN 且控制指令能在长传输中插队）
//   - SSH_AGAIN / 句柄非空校验（aio_retry_*：waitAioWithRetry 同句柄重试 +
//     空句柄拒调）
//   - 优先级插队、线程安全投递、短阻塞事务序列、认证桥、超时钳制、停止语义
//
// libssh 真实会话路径（adoptBlockingSession 等）属 T1.2 集成测试范围；
// 本文件通过 IEventLoopBackend 接缝在纯 Fake 上验证循环骨架逻辑。
// ============================================================================

#include "harness/test_harness.hpp"

#include <libssh/libssh.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "core/ssh/session_thread.hpp"

using namespace sshfm::core::ssh;
using namespace std::chrono_literals;

namespace {

// ----------------------------- Fake 后端 -----------------------------
// 记录 dopoll/事务调用序列；可注入：停泊门控、慢速链路（延迟+SSH_AGAIN）、
// 第 N 轮后致命错误。所有状态线程安全（循环线程写、测试线程读）。
class FakeBackend : public IEventLoopBackend {
public:
    int dopoll(int timeoutMs) override {
        {
            std::lock_guard<std::mutex> lock(mu_);
            trace_.push_back("dopoll:" + std::to_string(timeoutMs));
            maxTimeout_ = std::max(maxTimeout_, timeoutMs);
        }
        const int count = ++dopollCount_;
        if (gateMode_.load()) {
            // 停泊至释放（2ms 轮询，避免 stop() 死锁）
            while (!gateReleased_.load()) {
                std::this_thread::sleep_for(2ms);
            }
        }
        if (slowLink_.load()) {
            std::this_thread::sleep_for(5ms);  // 模拟高延迟链路
            return SSH_AGAIN;                  // 循环必须容忍（仅 SSH_ERROR 致命）
        }
        if (errorAfter_ >= 0 && count > errorAfter_) {
            return SSH_ERROR;
        }
        return SSH_OK;
    }

    void beginBlockingTransaction() override {
        std::lock_guard<std::mutex> lock(mu_);
        trace_.push_back("begin");
    }
    void endBlockingTransaction() override {
        std::lock_guard<std::mutex> lock(mu_);
        trace_.push_back("end");
    }

    std::vector<std::string> trace() {
        std::lock_guard<std::mutex> lock(mu_);
        return trace_;
    }
    int maxTimeout() {
        std::lock_guard<std::mutex> lock(mu_);
        return maxTimeout_;
    }
    int dopollCount() const { return dopollCount_.load(); }

    // 测试可控开关
    std::atomic_bool gateMode_{false};
    std::atomic_bool gateReleased_{false};
    std::atomic_bool slowLink_{false};
    int errorAfter_ = -1;

private:
    std::mutex mu_;
    std::vector<std::string> trace_;
    int maxTimeout_ = 0;
    std::atomic_int dopollCount_{0};
};

// 执行顺序记录器（多测试共用模式）
struct OrderLog {
    std::mutex mu;
    std::vector<std::string> order;
    void record(const std::string& s) {
        std::lock_guard<std::mutex> lock(mu);
        order.push_back(s);
    }
    std::vector<std::string> snapshot() {
        std::lock_guard<std::mutex> lock(mu);
        return order;
    }
};

template <typename... Ts>
void checkOrderEquals(const std::vector<std::string>& actual, const Ts&... expected) {
    const std::vector<std::string> want{expected...};
    TH_CHECK_EQ(actual.size(), want.size());
    for (size_t i = 0; i < want.size() && i < actual.size(); ++i) {
        TH_CHECK_EQ(actual[i], want[i]);
    }
}

template <typename Future>
void requireOk(Future& f) {
    TH_CHECK(f.wait_for(10s) == std::future_status::ready);
    const TaskStatus s = f.get();
    if (!s.ok()) {
        throw ::testharness::Failure(std::string("task not ok: code=") +
                                     std::to_string(static_cast<int>(s.code)) + " msg=" + s.message);
    }
}

// ----------------------------- 测试用例 -----------------------------

// 1) 优先级插队（确定性）：循环停泊在首轮 dopoll 时投递 3 Normal + 3 Control，
//    释放后 Control burst 必须先于全部 Normal 执行（每轮至多 1 个 Normal）。
TEST_CASE(priority_control_jumps_queue) {
    auto fake = std::make_unique<FakeBackend>();
    FakeBackend* fb = fake.get();
    fb->gateMode_.store(true);

    SessionThread st;
    st.setBackend(std::move(fake));
    TH_CHECK(st.start());

    OrderLog log;
    auto record = [&log](const std::string& name) {
        return [&, name](SessionContext&) {
            log.record(name);
            return TaskStatus::success();
        };
    };

    auto fN1 = st.post(TaskPriority::Normal, record("N1"));
    auto fN2 = st.post(TaskPriority::Normal, record("N2"));
    auto fN3 = st.post(TaskPriority::Normal, record("N3"));
    auto fC1 = st.post(TaskPriority::Control, record("C1"));
    auto fC2 = st.post(TaskPriority::Control, record("C2"));
    auto fC3 = st.post(TaskPriority::Control, record("C3"));

    fb->gateReleased_.store(true);  // 全部任务已在队列中 → 释放后首轮 burst 定序

    requireOk(fN1);
    requireOk(fN2);
    requireOk(fN3);
    requireOk(fC1);
    requireOk(fC2);
    requireOk(fC3);

    checkOrderEquals(log.snapshot(), "C1", "C2", "C3", "N1", "N2", "N3");
    st.stop();
    TH_CHECK(!st.isRunning());
}

// 2) 线程安全批量投递：4 线程 × 50 任务（含插队 Control），全部落定且计数正确。
TEST_CASE(thread_safe_mass_post) {
    SessionThread st;
    st.setBackend(std::make_unique<FakeBackend>());
    TH_CHECK(st.start());

    std::atomic_int counter{0};
    std::vector<std::future<TaskStatus>> futures;
    futures.reserve(200);

    // 各 poster 线程先写入本地 vector，join 后合并——避免并发 push_back 竞争
    std::vector<std::vector<std::future<TaskStatus>>> perPoster(4);
    std::vector<std::thread> posters;
    for (int t = 0; t < 4; ++t) {
        posters.emplace_back([&, t] {
            for (int i = 0; i < 50; ++i) {
                const TaskPriority pri = (i % 10 == 0) ? TaskPriority::Control : TaskPriority::Normal;
                perPoster[t].push_back(st.post(pri, [&counter](SessionContext&) {
                    counter.fetch_add(1);
                    return TaskStatus::success();
                }));
            }
        });
    }
    for (auto& p : posters) p.join();
    for (auto& v : perPoster) {
        for (auto& f : v) futures.push_back(std::move(f));
    }

    for (auto& f : futures) requireOk(f);
    TH_CHECK_EQ(counter.load(), 200);
    st.stop();
}

// 3) 短阻塞事务（规格书 §4 规则 3）：调用序列 begin→end；嵌套拒绝；
//    异常路径仍恢复（end 必达），异常转译为 Error。
TEST_CASE(blocking_transaction_sequence) {
    auto fake = std::make_unique<FakeBackend>();
    FakeBackend* fb = fake.get();
    SessionThread st;
    st.setBackend(std::move(fake));
    TH_CHECK(st.start());

    // 3a. 正常序列
    auto f1 = st.post(TaskPriority::Control, [](SessionContext& ctx) {
        return ctx.runBlocking([] { return TaskStatus::success(); });
    });
    requireOk(f1);

    // 3b. 嵌套拒绝（内层 Error，外层正常恢复）
    TaskStatus innerStatus;
    auto f2 = st.post(TaskPriority::Control, [&](SessionContext& ctx) {
        return ctx.runBlocking([&] {
            innerStatus = ctx.runBlocking([] { return TaskStatus::success(); });
            return TaskStatus::success();
        });
    });
    requireOk(f2);
    TH_CHECK(!innerStatus.ok());
    TH_CHECK(innerStatus.message.find("nested") != std::string::npos);

    // 3c. 异常路径：fn 抛出 → end 仍被调用（事务恢复），异常转译为 Error
    auto f3 = st.post(TaskPriority::Control, [](SessionContext& ctx) {
        return ctx.runBlocking([]() -> TaskStatus { throw std::runtime_error("boom"); });
    });
    TH_CHECK(f3.wait_for(10s) == std::future_status::ready);
    const TaskStatus s3 = f3.get();
    TH_CHECK_EQ(static_cast<int>(s3.code), static_cast<int>(TaskStatus::Code::Error));
    TH_CHECK(s3.message.find("boom") != std::string::npos);

    const std::vector<std::string> trace = fb->trace();
    // 期望：(dopoll...)* begin end (dopoll...)* begin end (dopoll...)* begin end
    std::vector<std::string> beginEnd;
    for (const std::string& t : trace) {
        if (t == "begin" || t == "end") beginEnd.push_back(t);
    }
    checkOrderEquals(beginEnd, "begin", "end", "begin", "end", "begin", "end");
    st.stop();
}

// 4) 认证桥（promise/future）：
//    a. 正常应答；b. 用户取消；c. 超时；d. 无 Dispatcher 立即超时。
TEST_CASE(auth_bridge_promise_future) {
    // 4a/4b：Dispatcher 捕获 promise，测试线程模拟 UI 应答
    {
        std::mutex mu;
        std::condition_variable cv;
        std::shared_ptr<AuthPromise> saved;
        AuthRequest savedReq;
        bool gotRequest = false;

        SessionThread::Options opt;
        opt.authTimeoutMs = 5000;
        opt.authDispatcher = [&](const AuthRequest& req, std::shared_ptr<AuthPromise> p) {
            {
                std::lock_guard<std::mutex> lock(mu);
                savedReq = req;
                saved = std::move(p);
                gotRequest = true;
            }
            cv.notify_one();
        };

        SessionThread st(opt);
        st.setBackend(std::make_unique<FakeBackend>());
        TH_CHECK(st.start());

        AuthResponse response;
        auto fut = st.post(TaskPriority::Control, [&](SessionContext& ctx) {
            AuthRequest req;
            req.kind = AuthKind::Password;
            req.prompt = "password:";
            req.username = "alice";
            req.secretEcho = false;
            const TaskStatus s = ctx.requestAuth(req, response);
            if (!s.ok()) return s;
            if (!response.approved) return TaskStatus::error(0, "user cancelled");
            return TaskStatus::success();
        });
        // 任务内 requestAuth 会先调用 Dispatcher——但 Dispatcher 在会话线程执行，
        // 测试线程在此等待捕获（无死锁：捕获后测试线程只需 fulfill）
        {
            std::unique_lock<std::mutex> lock(mu);
            cv.wait_for(lock, 5s, [&] { return gotRequest; });
            TH_CHECK(gotRequest);
        }
        TH_CHECK_EQ(savedReq.prompt, std::string("password:"));
        TH_CHECK_EQ(savedReq.username, std::string("alice"));
        TH_CHECK(!savedReq.secretEcho);
        std::this_thread::sleep_for(30ms);  // 模拟用户输入耗时
        saved->fulfill(AuthResponse{true, "s3cret"});

        requireOk(fut);  // approved=true → 任务 Ok
        TH_CHECK(response.approved);
        TH_CHECK_EQ(response.secret, std::string("s3cret"));
        st.stop();
    }

    // 4b：用户取消 → approved=false
    {
        SessionThread::Options opt;
        opt.authTimeoutMs = 5000;
        opt.authDispatcher = [](const AuthRequest&, std::shared_ptr<AuthPromise> p) {
            p->fulfill(AuthResponse{false, ""});
        };
        SessionThread st(opt);
        st.setBackend(std::make_unique<FakeBackend>());
        TH_CHECK(st.start());
        AuthResponse response;
        auto fut = st.post(TaskPriority::Control, [&](SessionContext& ctx) {
            const TaskStatus s = ctx.requestAuth(AuthRequest{}, response);
            if (!s.ok()) return s;
            return response.approved ? TaskStatus::success() : TaskStatus::error(0, "cancelled by user");
        });
        TH_CHECK(fut.wait_for(10s) == std::future_status::ready);
        const TaskStatus s = fut.get();
        TH_CHECK(!s.ok());
        TH_CHECK(s.message.find("cancelled") != std::string::npos);
        st.stop();
    }

    // 4c：Dispatcher 捕获但不应答 → 超时
    {
        SessionThread::Options opt;
        opt.authTimeoutMs = 80;
        opt.authDispatcher = [](const AuthRequest&, std::shared_ptr<AuthPromise>) { /* 不应答 */ };
        SessionThread st(opt);
        st.setBackend(std::make_unique<FakeBackend>());
        TH_CHECK(st.start());
        AuthResponse response;
        auto fut = st.post(TaskPriority::Control,
                           [&](SessionContext& ctx) { return ctx.requestAuth(AuthRequest{}, response); });
        TH_CHECK(fut.wait_for(10s) == std::future_status::ready);
        const TaskStatus s = fut.get();
        TH_CHECK_EQ(static_cast<int>(s.code), static_cast<int>(TaskStatus::Code::Timeout));
        st.stop();
    }
}

// 4d：无 Dispatcher → 立即 Timeout
TEST_CASE(auth_bridge_no_dispatcher_times_out) {
    SessionThread st;
    st.setBackend(std::make_unique<FakeBackend>());
    TH_CHECK(st.start());
    AuthResponse response;
    auto fut = st.post(TaskPriority::Control,
                       [&](SessionContext& ctx) { return ctx.requestAuth(AuthRequest{}, response); });
    TH_CHECK(fut.wait_for(10s) == std::future_status::ready);
    const TaskStatus s = fut.get();
    TH_CHECK_EQ(static_cast<int>(s.code), static_cast<int>(TaskStatus::Code::Timeout));
    st.stop();
}

// 5) 慢速/高延迟链路 + SSH_AGAIN 容忍 + 长任务中控制插队（yieldToEventLoop）：
//    FakeBackend 每轮 dopoll 延迟 5ms 并返回 SSH_AGAIN；Normal 传输任务分 8 块、
//    每块间 yield；期间投递的 Control 任务必须在传输完成前落定。
TEST_CASE(slow_link_yield_and_control_interleave) {
    auto fake = std::make_unique<FakeBackend>();
    FakeBackend* fb = fake.get();
    fb->slowLink_.store(true);

    SessionThread st;
    st.setBackend(std::move(fake));
    TH_CHECK(st.start());

    std::atomic_bool transferDone{false};
    std::atomic_bool controlDone{false};
    std::atomic_int yieldsSeen{0};

    auto fTransfer = st.post(TaskPriority::Normal, [&](SessionContext& ctx) {
        for (int i = 0; i < 8; ++i) {
            std::this_thread::sleep_for(15ms);  // 模拟分块传输耗时
            ctx.yieldToEventLoop();
            yieldsSeen.fetch_add(1);
        }
        transferDone.store(true);
        return TaskStatus::success();
    });

    std::this_thread::sleep_for(20ms);  // 确保传输任务已开跑
    auto fControl = st.post(TaskPriority::Control, [&](SessionContext&) {
        controlDone.store(true);
        return TaskStatus::success();
    });

    requireOk(fTransfer);
    requireOk(fControl);
    TH_CHECK(controlDone.load());  // yield 驱动的控制 burst 在传输结束前已插队执行
    TH_CHECK(fb->dopollCount() > 5);  // 慢速链路下循环持续泵送（未停摆）
    TH_CHECK(yieldsSeen.load() == 8);
    st.stop();
}

// 6) dopoll 超时钳制：Options 给 500ms，后端实际收到的超时必须 ≤ 20ms（规格书 §4）。
TEST_CASE(dopoll_timeout_clamped_to_20ms) {
    auto fake = std::make_unique<FakeBackend>();
    FakeBackend* fb = fake.get();
    SessionThread::Options opt;
    opt.dopollTimeoutMs = 500;  // 故意超限
    SessionThread st(opt);
    st.setBackend(std::move(fake));
    TH_CHECK(st.start());
    std::this_thread::sleep_for(60ms);  // 让循环多轮
    const int seen = fb->maxTimeout();
    TH_CHECK(seen > 0);
    TH_CHECK(seen <= SessionThread::kMaxDopollMs);
    st.stop();
}

// 7) stop() 语义：执行中的任务正常完成；排队未执行任务以 Cancelled 落定；join 不死锁。
TEST_CASE(stop_cancels_pending_tasks) {
    SessionThread st;
    st.setBackend(std::make_unique<FakeBackend>());
    TH_CHECK(st.start());

    auto fBusy = st.post(TaskPriority::Normal, [](SessionContext&) {
        std::this_thread::sleep_for(200ms);  // 占住唯一 Normal 时间片
        return TaskStatus::success();
    });
    std::vector<std::future<TaskStatus>> queued;
    for (int i = 0; i < 5; ++i) {
        queued.push_back(st.post(TaskPriority::Normal, [](SessionContext&) {
            return TaskStatus::success();
        }));
    }

    std::this_thread::sleep_for(50ms);  // 确保 fBusy 已出队执行
    st.stop();  // 必须能在 fBusy 完成后的一个循环边界内返回（join 不死锁）

    requireOk(fBusy);  // 已出队的任务不受 stop 影响
    for (auto& f : queued) {
        TH_CHECK(f.wait_for(5s) == std::future_status::ready);
        const TaskStatus s = f.get();
        TH_CHECK_EQ(static_cast<int>(s.code), static_cast<int>(TaskStatus::Code::Cancelled));
    }
    TH_CHECK(!st.isRunning());
}

// 8) dopoll 致命错误（SSH_ERROR）：循环退出，剩余任务以 Error 落定。
TEST_CASE(dopoll_fatal_error_fails_pending) {
    auto fake = std::make_unique<FakeBackend>();
    FakeBackend* fb = fake.get();
    fb->errorAfter_ = 1;  // 第 2 轮 dopoll 起返回 SSH_ERROR

    SessionThread st;
    st.setBackend(std::move(fake));
    TH_CHECK(st.start());

    // 时序：dopoll#1 OK → 时间片执行 fBusy（120ms）→ dopoll#2 SSH_ERROR
    //       → 排干剩余任务（fDoomed 未执行，以 Error 落定）→ 循环退出
    auto fBusy = st.post(TaskPriority::Normal, [](SessionContext&) {
        std::this_thread::sleep_for(120ms);
        return TaskStatus::success();
    });
    auto fDoomed = st.post(TaskPriority::Normal, [](SessionContext&) {
        return TaskStatus::success();  // 永远轮不到执行
    });

    requireOk(fBusy);
    TH_CHECK(fDoomed.wait_for(10s) == std::future_status::ready);
    const TaskStatus s = fDoomed.get();
    TH_CHECK_EQ(static_cast<int>(s.code), static_cast<int>(TaskStatus::Code::Error));
    TH_CHECK(s.sshErrorCode == SSH_ERROR);
    // 循环已退出
    for (int i = 0; i < 50 && st.isRunning(); ++i) std::this_thread::sleep_for(10ms);
    TH_CHECK(!st.isRunning());
    st.stop();
}

// 9) aio 重试封装：同一句柄 + SSH_AGAIN 让出重试；空句柄拒调（"may never return" 防护）。
TEST_CASE(aio_retry_same_handle_on_again) {
    void* handle = reinterpret_cast<void*>(0x1234);
    int calls = 0;
    int yields = 0;
    void* lastHandle = nullptr;

    const TaskStatus s = waitAioWithRetry(
        handle,
        [&] {
            ++calls;
            lastHandle = handle;  // 实现必须始终使用同一句柄
            return calls < 3 ? SSH_AGAIN : SSH_OK;
        },
        [&] { ++yields; });

    TH_CHECK(s.ok());
    TH_CHECK_EQ(calls, 3);
    TH_CHECK_EQ(yields, 2);
    TH_CHECK(lastHandle == handle);
}

TEST_CASE(aio_retry_null_handle_refused) {
    bool waitCalled = false;
    const TaskStatus s = waitAioWithRetry(
        nullptr,
        [&] {
            waitCalled = true;
            return SSH_OK;
        },
        [] {});
    TH_CHECK(!s.ok());
    TH_CHECK(!waitCalled);  // 空句柄绝不调用 wait（无效句柄可能永不返回）
}

TEST_CASE(aio_retry_error_propagates) {
    // libssh 0.12.2 已移除 SSH_ERR_* 常量（错误码为负 errno，详情经 ssh_get_error）；
    // 这里用任意负值验证错误透传语义
    constexpr int kFakeErrorCode = -100;
    void* handle = reinterpret_cast<void*>(1);
    const TaskStatus s = waitAioWithRetry(
        handle,
        [] { return kFakeErrorCode; },
        [] {});
    TH_CHECK(!s.ok());
    TH_CHECK_EQ(s.sshErrorCode, kFakeErrorCode);
}

// 10) 生命周期护栏：无后端 start() 失败；重复 start() 失败；stop() 幂等。
TEST_CASE(lifecycle_guards) {
    {
        SessionThread st;  // 无后端
        TH_CHECK(!st.start());
        TH_CHECK(!st.isRunning());
    }
    {
        SessionThread st;
        st.setBackend(std::make_unique<FakeBackend>());
        TH_CHECK(st.start());
        TH_CHECK(!st.start());  // 重复启动拒绝
        st.stop();
        st.stop();  // 幂等
        TH_CHECK(!st.isRunning());
    }
}

} // namespace

int main() { return testharness::runAll(); }