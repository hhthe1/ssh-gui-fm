// ============================================================================
// Phase 1 T1.2 单元测试 — SessionOpener（连接流程纯逻辑 + 离线路径）
//
// 覆盖：base64/指纹（含已知 SHA256("abc") 向量）、TOFU 判定矩阵（含 CHANGED/OTHER
// 硬阻断）、known_hosts 状态映射、选项应用（离线读回）、RAII 句柄移动语义、
// connect() 错误路径（空 host / 拒连端口）。真实 sshd 全链路见
// tests/integration/test_sshd_connect.cpp（SSHFM_IT_TESTS 门控）。
// ============================================================================

#include "harness/test_harness.hpp"

#include <libssh/libssh.h>

#include <array>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <thread>

#include "core/ssh/session_opener.hpp"
#include "core/ssh/ssh_handles.hpp"

using namespace sshfm::core::ssh;

namespace {

// SHA256("abc") 摘要（ba7816bf...f20015ad），OpenSSH 指纹惯例基准向量
const std::array<unsigned char, 32> kSha256Abc = {
    0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea,
    0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22, 0x23,
    0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c,
    0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad};

// ------------------------------ base64 / 指纹 ------------------------------

TEST_CASE(base64_no_padding_vectors) {
    TH_CHECK_EQ(base64EncodeNoPadding(nullptr, 0), std::string(""));
    TH_CHECK_EQ(base64EncodeNoPadding(reinterpret_cast<const unsigned char*>(""), 0),
                std::string(""));

    // 32 字节全零 → 43 个 'A'（32 = 3*10 + 2 → 40 + 3 字符，无填充）
    const std::array<unsigned char, 32> zeros{};
    const std::string z = base64EncodeNoPadding(zeros.data(), zeros.size());
    TH_CHECK_EQ(z.size(), std::size_t{43});
    TH_CHECK((z.find_first_not_of('A') == std::string::npos));

    // 1 字节 0xFF → "/w"（2 bits 余数补零，无 '='）
    const unsigned char one = 0xFF;
    TH_CHECK_EQ(base64EncodeNoPadding(&one, 1), std::string("/w"));

    // 2 字节全零 → "AAA"
    const std::array<unsigned char, 2> twoZeros{0x00, 0x00};
    TH_CHECK_EQ(base64EncodeNoPadding(twoZeros.data(), twoZeros.size()), std::string("AAA"));
}

TEST_CASE(fingerprint_sha256_known_vector) {
    const std::string fp = fingerprintSha256(kSha256Abc.data(), kSha256Abc.size());
    // .NET Convert.ToBase64String(SHA256("abc")) 去填充交叉验证（开发期计算）
    TH_CHECK_EQ(fp, std::string("SHA256:ungWv48Bz+pBQUDeXa4iI7ADYaOWF3qctBD/YfIAFa0"));

    TH_CHECK_EQ(fingerprintSha256(nullptr, 0), std::string(""));
    TH_CHECK_EQ(fingerprintSha256(kSha256Abc.data(), 0), std::string(""));
}

// ------------------------------ TOFU 判定矩阵 ------------------------------

TEST_CASE(evaluate_host_key_matrix) {
    TH_CHECK(evaluateHostKey(HostKeyState::Ok, false) == HostKeyDecision::Proceed);
    TH_CHECK(evaluateHostKey(HostKeyState::Ok, true) == HostKeyDecision::Proceed);

    TH_CHECK(evaluateHostKey(HostKeyState::Unknown, true) == HostKeyDecision::Proceed);
    TH_CHECK(evaluateHostKey(HostKeyState::Unknown, false) == HostKeyDecision::Abort);
    TH_CHECK(evaluateHostKey(HostKeyState::NotFound, true) == HostKeyDecision::Proceed);
    TH_CHECK(evaluateHostKey(HostKeyState::NotFound, false) == HostKeyDecision::Abort);

    // 防 MITM 硬阻断：CHANGED/OTHER 无论用户是否"接受"一律中止
    TH_CHECK(evaluateHostKey(HostKeyState::Changed, true) == HostKeyDecision::Abort);
    TH_CHECK(evaluateHostKey(HostKeyState::Changed, false) == HostKeyDecision::Abort);
    TH_CHECK(evaluateHostKey(HostKeyState::Other, true) == HostKeyDecision::Abort);
    TH_CHECK(evaluateHostKey(HostKeyState::Other, false) == HostKeyDecision::Abort);

    TH_CHECK(evaluateHostKey(HostKeyState::Error, true) == HostKeyDecision::Abort);
}

TEST_CASE(map_known_hosts_state) {
    TH_CHECK(mapKnownHostsState(SSH_KNOWN_HOSTS_OK) == HostKeyState::Ok);
    TH_CHECK(mapKnownHostsState(SSH_KNOWN_HOSTS_UNKNOWN) == HostKeyState::Unknown);
    TH_CHECK(mapKnownHostsState(SSH_KNOWN_HOSTS_NOT_FOUND) == HostKeyState::NotFound);
    TH_CHECK(mapKnownHostsState(SSH_KNOWN_HOSTS_CHANGED) == HostKeyState::Changed);
    TH_CHECK(mapKnownHostsState(SSH_KNOWN_HOSTS_OTHER) == HostKeyState::Other);
    TH_CHECK(mapKnownHostsState(SSH_KNOWN_HOSTS_ERROR) == HostKeyState::Error);
    TH_CHECK(mapKnownHostsState(12345) == HostKeyState::Error);  // 未知值兜底
}

// ------------------------------ 选项应用（离线） ------------------------------

TEST_CASE(apply_connect_options_offline) {
    ssh_session session = ssh_new();
    TH_REQUIRE(session != nullptr);

    ConnectOptions options;
    options.host = "example.test";
    options.port = 2222;
    options.username = "bob";
    options.knownHostsPath = "C:/temp/it-known_hosts";
    options.connectTimeoutSec = 7;

    std::string err;
    TH_CHECK(applyConnectOptions(session, options, err));

    // 读回验证（ssh_options_get 分配串在测试进程内泄漏可接受，进程即退）
    char* hostOut = nullptr;
    TH_CHECK(ssh_options_get(session, SSH_OPTIONS_HOST, &hostOut) == SSH_OK);
    TH_CHECK(hostOut != nullptr);
    TH_CHECK_EQ(std::string(hostOut), std::string("example.test"));

    char* userOut = nullptr;
    TH_CHECK(ssh_options_get(session, SSH_OPTIONS_USER, &userOut) == SSH_OK);
    TH_CHECK_EQ(std::string(userOut), std::string("bob"));

    unsigned int portOut = 0;
    TH_CHECK(ssh_options_get_port(session, &portOut) == SSH_OK);
    TH_CHECK_EQ(portOut, 2222u);

    ssh_free(session);

    // 错误路径：空 host / null session
    ConnectOptions emptyHost;
    std::string err2;
    TH_CHECK(!applyConnectOptions(session, emptyHost, err2));  // null session
    ssh_session s2 = ssh_new();
    TH_REQUIRE(s2 != nullptr);
    TH_CHECK(!applyConnectOptions(s2, emptyHost, err2));
    TH_CHECK(!err2.empty());
    ssh_free(s2);
}

// ------------------------------ RAII 句柄 ------------------------------

TEST_CASE(ssh_guards_move_and_release) {
    {
        SshSessionGuard g(ssh_new());
        TH_CHECK(static_cast<bool>(g));
        TH_CHECK(g.get() != nullptr);
        SshSessionGuard moved(std::move(g));
        TH_CHECK(!static_cast<bool>(g));  // 源置空
        TH_CHECK(static_cast<bool>(moved));
        const ssh_session raw = moved.release();
        TH_CHECK(!static_cast<bool>(moved));
        TH_CHECK(raw != nullptr);
        ssh_free(raw);  // 手动释放（release 后责任移交）
    }
    {
        SshEventGuard e(ssh_event_new());
        TH_CHECK(static_cast<bool>(e));
        SshEventGuard moved(std::move(e));
        TH_CHECK(!static_cast<bool>(e));
        moved.reset();  // 析构前显式释放，验证 nullptr 安全
        TH_CHECK(!static_cast<bool>(moved));
        moved.reset();  // 幂等
    }
}

// ------------------------------ connect() 错误路径（无服务器） ------------------------------

TEST_CASE(connect_rejects_empty_host_and_refused_port) {
    // 空 host：选项校验即失败（不触网）
    {
        ConnectOptions options;  // host 为空
        ConnectResult r = SessionOpener::connect(options, nullptr, nullptr);
        TH_CHECK(!r.ok);
        TH_CHECK(!r.errorText.empty());
        TH_CHECK(!static_cast<bool>(r.session));
        TH_CHECK(!static_cast<bool>(r.event));
    }
    // 本地拒连端口（127.0.0.1:1）：connect 失败路径干净返回
    {
        ConnectOptions options;
        options.host = "127.0.0.1";
        options.port = 1;
        options.connectTimeoutSec = 2;
        const auto t0 = std::chrono::steady_clock::now();
        ConnectResult r = SessionOpener::connect(options, nullptr, nullptr);
        const auto elapsed = std::chrono::steady_clock::now() - t0;
        TH_CHECK(!r.ok);
        TH_CHECK(!r.errorText.empty());  // 含 connect failed 文本
        TH_CHECK(!static_cast<bool>(r.session));
        TH_CHECK(!static_cast<bool>(r.event));
        TH_CHECK(elapsed < std::chrono::seconds(10));  // 拒连应当快速失败
    }
}

// ------------------------------ known_hosts 显式路径（T1.5 实机 Bug 修复） ------------------------------

TEST_CASE(default_known_hosts_path_resolution) {
#ifdef _WIN32
    // 环境变量保存/恢复（同进程其他用例依赖真实环境）；MSVC getenv 弃用 → _dupenv_s
    auto readEnv = [](const char* name) -> std::string {
        char* buf = nullptr;
        size_t n = 0;
        if (_dupenv_s(&buf, &n, name) != 0 || buf == nullptr) {
            return {};
        }
        std::string s(buf);
        std::free(buf);
        return s;
    };
    const std::string savedStr = readEnv("USERPROFILE");

    _putenv_s("USERPROFILE", R"(C:\Users\probe)");
    TH_CHECK_EQ(defaultKnownHostsPath(), std::string(R"(C:\Users\probe/.ssh/known_hosts)"));

    _putenv_s("USERPROFILE", R"(C:\Users\probe\\)");  // 尾部分隔符归一化
    TH_CHECK_EQ(defaultKnownHostsPath(), std::string(R"(C:\Users\probe/.ssh/known_hosts)"));

    _putenv_s("USERPROFILE", "");  // MSVC：空值 = 移除变量
    TH_CHECK_EQ(defaultKnownHostsPath(), std::string(""));

    if (!savedStr.empty()) {
        _putenv_s("USERPROFILE", savedStr.c_str());
    }
#else
    const char* saved = std::getenv("HOME");
    const std::string savedStr = (saved != nullptr) ? saved : "";
    ::setenv("HOME", "/home/probe", 1);
    TH_CHECK_EQ(defaultKnownHostsPath(), std::string("/home/probe/.ssh/known_hosts"));
    ::unsetenv("HOME");
    TH_CHECK_EQ(defaultKnownHostsPath(), std::string(""));  // USERPROFILE 回退亦空
    if (!savedStr.empty()) {
        ::setenv("HOME", savedStr.c_str(), 1);
    }
#endif
}

TEST_CASE(ensure_parent_directory_created) {
    // 相对测试 cwd（ctest 工作目录 = build 目录，可写）
    const std::string probe = "probe-kh-tmp/.ssh/known_hosts";
    std::string err;
    TH_CHECK(ensureParentDirectoryExists(probe, err));
    std::error_code ec;
    TH_CHECK(std::filesystem::is_directory(std::filesystem::path("probe-kh-tmp/.ssh")));
    TH_CHECK(ensureParentDirectoryExists(probe, err));  // 幂等：已存在不报错

    // 错误路径：纯文件名无父目录 → false + 非空错误文本
    std::string err2;
    TH_CHECK(!ensureParentDirectoryExists("known_hosts", err2));
    TH_CHECK(!err2.empty());

    std::filesystem::remove_all("probe-kh-tmp", ec);  // 清理
}

} // namespace
