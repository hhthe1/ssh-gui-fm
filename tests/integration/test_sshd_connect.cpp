// ============================================================================
// Phase 1 T1.2 集成测试 — 真实 sshd 全链路（手动/CI 门控运行，非默认 CTest 门禁）
//
// 实测目标（规格书 §7 T1.2 + phase1 日志 §2.5 验证方案）：
//   1. SessionOpener::connect 对活服务器：建连 → TOFU（首跑写 known_hosts）→
//      公钥认证（ed25519，免口令）→ 返回已认证阻塞态会话；
//   2. 指纹交叉验证：自研 base64 指纹 == ssh-keygen -lf -E sha256 输出；
//   3. adoptBlockingSession 接管活会话 + SessionThread 事件环轮询无异常
//      （dopoll 持续运行 ≥1.5s 后任务仍准时落定）；
//   4. 活会话上的短阻塞事务：runBlocking 内 ssh_channel_open_session 成功
//      （非阻塞态直接 open 会返回 SSH_AGAIN——验证事务切换真实生效）；
//   5. 干净收尾：stop → ssh_disconnect → RAII 释放，无泄漏崩溃。
//
// 运行方式（Windows 本机回环 sshd 已配置：sshd 服务 + administrators_authorized_keys）：
//   set SSH_GUI_FM_IT_HOST=127.0.0.1
//   set SSH_GUI_FM_IT_USER=Administrator
//   set SSH_GUI_FM_IT_KEY=C:\ProgramData\ssh\sshfm_it_key
//   build\tests\sshfm-it-connect.exe
// 缺省环境时打印 SKIP 并 exit 0（可安全挂入任意流水线）。
// ============================================================================

#include <libssh/libssh.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <iterator>
#include <string>
#include <thread>

#include "core/ssh/session_opener.hpp"
#include "core/ssh/session_thread.hpp"

namespace {

using namespace sshfm::core::ssh;

int g_failures = 0;

#define IT_CHECK(cond)                                                             \
    do {                                                                           \
        if (!(cond)) {                                                             \
            std::cout << "[FAIL] " << __FILE__ << ":" << __LINE__ << " " << #cond  \
                      << '\n';                                                     \
            ++g_failures;                                                          \
        } else {                                                                   \
            std::cout << "[ok] " << #cond << '\n';                                 \
        }                                                                          \
    } while (false)

std::string env(const char* name, const std::string& fallback = {}) {
    const char* v = std::getenv(name);
    return v != nullptr ? std::string(v) : fallback;
}

std::string readFile(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

} // namespace

int main() {
    const std::string host = env("SSH_GUI_FM_IT_HOST");
    const std::string user = env("SSH_GUI_FM_IT_USER", "Administrator");
    const std::string keyPath = env("SSH_GUI_FM_IT_KEY");
    const std::string password = env("SSH_GUI_FM_IT_PASSWORD");

    if (host.empty() || (keyPath.empty() && password.empty())) {
        std::cout << "[SKIP] set SSH_GUI_FM_IT_HOST + SSH_GUI_FM_IT_KEY/SSH_GUI_FM_IT_PASSWORD "
                     "to run the sshd integration test\n";
        return 0;
    }

    std::string knownHosts = env("SSH_GUI_FM_IT_KNOWN_HOSTS");
    if (knownHosts.empty()) {
        const char* temp = std::getenv("TEMP");
        knownHosts = std::string(temp ? temp : ".") + "/sshfm_it_known_hosts";
        // 首跑强制 TOFU：清掉旧记录
        std::remove(knownHosts.c_str());
    }

    std::cout << "== sshd integration: " << user << "@" << host << " key=" << keyPath
              << " known_hosts=" << knownHosts << '\n';

    // ---- 1. 阻塞态连接 + TOFU + 认证 ----
    ConnectOptions options;
    options.host = host;
    options.username = user;
    options.privateKeyPath = keyPath;
    options.password = password;
    options.knownHostsPath = knownHosts;
    options.connectTimeoutSec = 10;

    std::string lastFingerprint;
    SecretProvider getSecret = [&password](const AuthRequest& req) {
        std::cout << "[info] secret requested: kind=" << static_cast<int>(req.kind)
                  << " prompt=" << req.prompt << '\n';
        if (!password.empty()) return AuthResponse{true, password};
        if (req.kind == AuthKind::Passphrase) {
            // 测试密钥应为免口令；若仍被询问口令说明密钥异常
            return AuthResponse{false, {}};
        }
        return AuthResponse{false, {}};
    };
    HostKeyDecider decideHostKey = [&lastFingerprint](const HostKeyInfo& info) {
        lastFingerprint = info.fingerprintSha256;
        std::cout << "[info] host key state=" << static_cast<int>(info.state)
                  << " fingerprint=" << info.fingerprintSha256 << " (auto-accept for IT)\n";
        // TOFU 自动接受仅限本测试（known_hosts 为一次性临时文件）；
        // CHANGED/OTHER 时核心强制忽略此返回值。
        return true;
    };

    ConnectResult result = SessionOpener::connect(options, getSecret, decideHostKey);
    IT_CHECK(result.ok);
    if (!result.ok) {
        std::cout << "[FAIL] connect error: " << result.errorText << '\n';
        return 1;
    }
    IT_CHECK(!result.hostKey.fingerprintSha256.empty());
    std::cout << "[info] connected; fingerprint=" << result.hostKey.fingerprintSha256 << '\n';

    // ---- 2. 指纹交叉验证：ssh-keygen -lf -E sha256 ----
    // 注意：输出文件必须与 known_hosts 同目录（某些受限环境下子进程无法写 TEMP）
    {
        const std::string fpOut = knownHosts + ".fp.txt";
        std::remove(fpOut.c_str());
        const std::string cmd =
            "ssh-keygen -lf \"" + knownHosts + "\" -E sha256 > \"" + fpOut + "\" 2>&1";
        const int sysRc = std::system(cmd.c_str());
        const std::string out = readFile(fpOut);
        std::cout << "[info] ssh-keygen output: " << out << '\n';
        IT_CHECK(sysRc == 0);
        IT_CHECK(out.find(result.hostKey.fingerprintSha256) != std::string::npos);
        std::remove(fpOut.c_str());
    }

    // ---- 3. adoptBlockingSession 接管 + 事件环轮询 ----
    {
        SessionThread st;
        st.adoptBlockingSession(result.session.get(), result.event.get());
        IT_CHECK(st.start());

        // 3a. 事件环运行中：连接状态检查（控制任务准时落定 = 循环在泵）
        auto fConnected = st.post(TaskPriority::Control, [](SessionContext& ctx) {
            const int connected = ssh_is_connected(ctx.session());
            if (connected != 1) {
                return TaskStatus::error(0, "ssh_is_connected=" + std::to_string(connected));
            }
            return TaskStatus::success();
        });
        IT_CHECK(fConnected.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
        IT_CHECK(fConnected.get().ok());

        // 3b. 让事件环空转泵送 ≥1.5s（验证 adopt 后 dopoll 持续无异常）
        std::this_thread::sleep_for(std::chrono::milliseconds(1500));

        // 3c. 活会话上的短阻塞事务：runBlocking 内开 channel
        //     （非阻塞态直接 ssh_channel_open_session 会返回 SSH_AGAIN；
        //       事务内 remove_session→blocking 后必须成功——验证 T1.1 规则 3 真实生效）
        const ssh_session rawSession = result.session.get();
        auto fChannelReal = st.post(TaskPriority::Control, [rawSession](SessionContext& ctx) {
            return ctx.runBlocking([rawSession] {
                ssh_channel channel = ssh_channel_new(rawSession);
                if (channel == nullptr) {
                    return TaskStatus::error(0, "ssh_channel_new failed");
                }
                const int openRc = ssh_channel_open_session(channel);
                ssh_channel_free(channel);
                if (openRc != SSH_OK) {
                    return TaskStatus::error(openRc, "ssh_channel_open_session failed (blocking tx)");
                }
                return TaskStatus::success();
            });
        });
        IT_CHECK(fChannelReal.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
        IT_CHECK(fChannelReal.get().ok());

        // 3d. 事务后事件环仍健康：再次连接状态检查
        auto fStill = st.post(TaskPriority::Control, [](SessionContext& ctx) {
            return ssh_is_connected(ctx.session()) == 1 ? TaskStatus::success()
                                                        : TaskStatus::error(0, "not connected");
        });
        IT_CHECK(fStill.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
        IT_CHECK(fStill.get().ok());

        st.stop();  // join；排队任务 Cancelled 语义不适用于已执行任务
        IT_CHECK(!st.isRunning());

        // ---- 5. 干净收尾 ----
        ssh_disconnect(result.session.get());  // 发送 disconnect 并关闭（void 返回）
        IT_CHECK(ssh_is_connected(result.session.get()) == 0);
        std::cout << "[info] ssh_disconnect done; session closed\n";
    }  // result 析构：ssh_event_free + ssh_free（RAII）

    // ---- 6. T1.5 实机 Bug 修复回归：默认 known_hosts 路径解析 + TOFU 写入 ----
    // knownHostsPath 未显式给出时，connect() 主动解析 USERPROFILE/.ssh/known_hosts
    // 并创建 .ssh 目录（此前依赖 libssh 隐式默认——实机实证不可靠：GUI 进程下
    // TOFU 接受后 update_known_hosts 失败、文件未写入、连接静默中止）。
    // USERPROFILE 指向测试目录（§2.5：避免污染真实用户 profile；受限 harness
    // 下子进程仅工作区内路径可写）。
    {
        const std::string defHome =
            env("SSH_GUI_FM_IT_DEFAULT_KH_HOME", knownHosts + ".defaulthome");
        std::filesystem::remove_all(std::filesystem::path(defHome) / ".ssh");

        const char* savedProfile = std::getenv("USERPROFILE");
        const std::string saved = savedProfile != nullptr ? savedProfile : "";
        _putenv_s("USERPROFILE", defHome.c_str());

        ConnectOptions defOpts;  // knownHostsPath 刻意留空 → 走默认解析路径
        defOpts.host = host;
        defOpts.username = user;
        defOpts.privateKeyPath = keyPath;
        defOpts.password = password;
        defOpts.connectTimeoutSec = 10;

        int decisions = 0;
        HostKeyDecider countAccept = [&decisions](const HostKeyInfo&) {
            ++decisions;
            return true;
        };
        ConnectResult r1 = SessionOpener::connect(defOpts, getSecret, countAccept);
        IT_CHECK(r1.ok);
        if (r1.ok) {
            IT_CHECK(decisions == 1);  // 首跑必触发 TOFU 决策
            const std::string defKh = defHome + "/.ssh/known_hosts";
            IT_CHECK(std::filesystem::exists(defKh));  // .ssh 目录自动创建 + TOFU 写入
            const std::string khContent = readFile(defKh);
            IT_CHECK(khContent.find(host) != std::string::npos);
            // 指纹交叉验证（ssh-keygen；输出文件与 known_hosts 同目录——§2.5）
            const std::string fpOut = defKh + ".fp.txt";
            std::remove(fpOut.c_str());
            const std::string cmd =
                "ssh-keygen -lf \"" + defKh + "\" -E sha256 > \"" + fpOut + "\" 2>&1";
            IT_CHECK(std::system(cmd.c_str()) == 0);
            IT_CHECK(readFile(fpOut).find(r1.hostKey.fingerprintSha256) != std::string::npos);
            std::remove(fpOut.c_str());
            ssh_disconnect(r1.session.get());

            // 次跑：已知主机命中 → decider 不再被调用、state=Ok 直连
            ConnectResult r2 = SessionOpener::connect(defOpts, getSecret, countAccept);
            IT_CHECK(r2.ok);
            IT_CHECK(decisions == 1);  // 无新增 TOFU 弹窗
            IT_CHECK(r2.hostKey.state == HostKeyState::Ok);
            ssh_disconnect(r2.session.get());
        }

        if (!saved.empty()) {
            _putenv_s("USERPROFILE", saved.c_str());  // 还原进程环境
        }
        std::filesystem::remove_all(std::filesystem::path(defHome));  // 清理
    }

    if (g_failures == 0) {
        std::cout << "== INTEGRATION PASS\n";
        return 0;
    }
    std::cout << "== INTEGRATION FAIL (" << g_failures << " checks failed)\n";
    return 1;
}
