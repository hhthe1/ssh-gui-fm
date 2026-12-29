// ============================================================================
// Phase 1 T1.6 单元测试 — ~/.ssh/config 解析（站点自动导入）
//
// 覆盖：基础块、Key=value 形式、通配 Host 跳过、多别名、注释/空行/未知关键字
// 忽略、Host 块外关键字忽略、Port 非法值容错、~ 展开（环境操纵）、
// defaultSshConfigPath 环境解析。
// ============================================================================

#include "harness/test_harness.hpp"

#ifdef _WIN32
#include <stdlib.h>
#endif

#include <string>
#include <vector>

#include "core/ssh/ssh_config.hpp"

using namespace sshfm::core::ssh;

TEST_CASE(ssh_config_basic_block) {
    const std::vector<SshConfigHost> hosts = parseSshConfig(
        "Host web\n"
        "    HostName example.com\n"
        "    User admin\n"
        "    Port 2222\n");
    TH_CHECK_EQ(hosts.size(), 1u);
    TH_CHECK_EQ(hosts[0].alias, std::string("web"));
    TH_CHECK_EQ(hosts[0].hostName, std::string("example.com"));
    TH_CHECK_EQ(hosts[0].user, std::string("admin"));
    TH_CHECK_EQ(hosts[0].port, 2222);
    TH_CHECK(hosts[0].identityFile.empty());
}

TEST_CASE(ssh_config_defaults_and_equals_form) {
    // 无 HostName → hostName = alias；无 Port → 22；Key=value 形式
    const std::vector<SshConfigHost> hosts = parseSshConfig(
        "Host db\n"
        "    HostName=db.internal\n"
        "    User=ops\n");
    TH_CHECK_EQ(hosts.size(), 1u);
    TH_CHECK_EQ(hosts[0].alias, std::string("db"));
    TH_CHECK_EQ(hosts[0].hostName, std::string("db.internal"));
    TH_CHECK_EQ(hosts[0].port, 22);
    TH_CHECK_EQ(hosts[0].user, std::string("ops"));
}

TEST_CASE(ssh_config_wildcard_skipped_multi_alias) {
    const std::vector<SshConfigHost> hosts = parseSshConfig(
        "Host *.example.com\n"
        "    User nobody\n"
        "Host alpha beta\n"
        "    User shared\n");
    TH_CHECK_EQ(hosts.size(), 2u);  // 通配块跳过；多别名各建一块
    TH_CHECK_EQ(hosts[0].alias, std::string("alpha"));
    TH_CHECK_EQ(hosts[0].user, std::string("shared"));
    TH_CHECK_EQ(hosts[1].alias, std::string("beta"));
    TH_CHECK_EQ(hosts[1].user, std::string("shared"));  // 关键字同步应用
    TH_CHECK_EQ(hosts[1].hostName, std::string("beta"));
}

TEST_CASE(ssh_config_comments_unknown_keywords_and_stray) {
    const std::vector<SshConfigHost> hosts = parseSshConfig(
        "# 注释行\n"
        "\n"
        "   \n"
        "User stray-before-host\n"  // Host 块外：忽略
        "Host h1\n"
        "    ProxyJump gateway\n"       // 已支持：原样记录供展开
        "    ForwardAgent yes\n"        // 忽略
        "    HostKeyAlias alias-x\n"    // 已支持：记录 alias
        "    User real-user\n"
        "    Port not-a-number\n");     // 非法 Port → 保持 22
    TH_CHECK_EQ(hosts.size(), 1u);
    TH_CHECK_EQ(hosts[0].user, std::string("real-user"));
    TH_CHECK_EQ(hosts[0].port, 22);
    TH_CHECK_EQ(hosts[0].proxyJump, std::string("gateway"));
    TH_CHECK_EQ(hosts[0].hostKeyAlias, std::string("alias-x"));
}

TEST_CASE(ssh_config_identity_tilde_expansion) {
#ifdef _WIN32
    char* saved = nullptr;
    size_t savedLen = 0;
    _dupenv_s(&saved, &savedLen, "USERPROFILE");
    const std::string savedStr = saved ? saved : "";
    std::free(saved);
    _putenv_s("USERPROFILE", R"(C:\Users\probe)");

    const std::vector<SshConfigHost> hosts = parseSshConfig(
        "Host t\n"
        "    IdentityFile ~/.ssh/id_ed25519\n");
    TH_CHECK_EQ(hosts.size(), 1u);
    TH_CHECK_EQ(hosts[0].identityFile, std::string(R"(C:\Users\probe/.ssh/id_ed25519)"));

    if (!savedStr.empty()) {
        _putenv_s("USERPROFILE", savedStr.c_str());
    }
#else
    const std::vector<SshConfigHost> hosts = parseSshConfig(
        "Host t\n"
        "    IdentityFile ~/.ssh/id_ed25519\n");
    TH_CHECK_EQ(hosts.size(), 1u);
    TH_CHECK(hosts[0].identityFile.find("/.ssh/id_ed25519") != std::string::npos);
#endif
}

TEST_CASE(ssh_config_default_path_resolution) {
#ifdef _WIN32
    char* saved = nullptr;
    size_t savedLen = 0;
    _dupenv_s(&saved, &savedLen, "USERPROFILE");
    const std::string savedStr = saved ? saved : "";
    std::free(saved);

    _putenv_s("USERPROFILE", R"(C:\Users\probe\)");  // 尾部分隔符归一化
    TH_CHECK_EQ(defaultSshConfigPath(), std::string(R"(C:\Users\probe/.ssh/config)"));

    _putenv_s("USERPROFILE", "");  // MSVC：空值 = 移除
    TH_CHECK_EQ(defaultSshConfigPath(), std::string(""));

    if (!savedStr.empty()) {
        _putenv_s("USERPROFILE", savedStr.c_str());
    }
#else
    ::setenv("HOME", "/home/probe", 1);
    TH_CHECK_EQ(defaultSshConfigPath(), std::string("/home/probe/.ssh/config"));
    ::unsetenv("HOME");
#endif
}

TEST_CASE(ssh_config_proxyjump_recursive_resolution) {
    const std::vector<SshConfigHost> hosts = parseSshConfig(
        "Host bastion\n"
        "    HostName 203.0.113.10\n"
        "    Port 16891\n"
        "    User root\n"
        "    IdentityFile /keys/id_ed25519\n"
        "Host jump-host\n"
        "    HostName localhost\n"
        "    Port 16893\n"
        "    User jump\n"
        "    ProxyJump bastion\n"
        "Host target-a\n"
        "    HostName 198.51.100.55\n"
        "    ProxyJump jump-host\n"
        "    User alice\n"
        "Host target_b\n"
        "    HostName 192.0.2.2\n"
        "    ProxyJump jump-host,bob@198.51.100.49\n"
        "    User ubuntu\n"
        "    HostKeyAlias target_b\n");

    std::vector<JumpHopSpec> chainA;
    std::string err;
    TH_CHECK(resolveProxyJumpChain(hosts, "jump-host", chainA, err));
    TH_CHECK_EQ(chainA.size(), 2u);
    TH_CHECK_EQ(chainA[0].host, std::string("203.0.113.10"));
    TH_CHECK_EQ(chainA[0].port, 16891);
    TH_CHECK_EQ(chainA[0].user, std::string("root"));
    TH_CHECK_EQ(chainA[0].identityFile, std::string("/keys/id_ed25519"));
    TH_CHECK_EQ(chainA[1].host, std::string("localhost"));
    TH_CHECK_EQ(chainA[1].port, 16893);
    TH_CHECK_EQ(chainA[1].user, std::string("jump"));

    std::vector<JumpHopSpec> chainB;
    TH_CHECK(resolveProxyJumpChain(hosts, "jump-host,bob@198.51.100.49", chainB, err));
    TH_CHECK_EQ(chainB.size(), 3u);
    TH_CHECK_EQ(chainB[2].host, std::string("198.51.100.49"));
    TH_CHECK_EQ(chainB[2].port, 22);
    TH_CHECK_EQ(chainB[2].user, std::string("bob"));
}

TEST_CASE(ssh_config_proxyjump_cycle_rejected) {
    const std::vector<SshConfigHost> hosts = parseSshConfig(
        "Host a\n"
        "    ProxyJump b\n"
        "Host b\n"
        "    ProxyJump a\n");
    std::vector<JumpHopSpec> chain;
    std::string err;
    TH_CHECK(!resolveProxyJumpChain(hosts, "a", chain, err));
    TH_CHECK(err.find("cyclic") != std::string::npos);
}