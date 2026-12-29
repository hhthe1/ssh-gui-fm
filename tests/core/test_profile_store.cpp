// ============================================================================
// Phase 1 T1.6 单元测试 — ProfileStore（SQLite CRUD/upsert）+ WinCredStore
// （Windows Credential Manager 往返）。
//
// WinCred 测试写真实凭据存储：目标名带进程 pid 唯一化，用例内必然清理
// （末尾 deleteSecret 幂等兜底）。ProfileStore 用工作区内临时 db 文件。
// ============================================================================

#include "harness/test_harness.hpp"

#ifdef _WIN32
#include <windows.h>
#endif

#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

#include "core/profile/profile_store.hpp"

using namespace sshfm::core::profile;

namespace {

const std::filesystem::path kTmpBase = std::filesystem::current_path();

std::string uniqueTestName(const char* prefix) {
#ifdef _WIN32
    return std::string(prefix) +
           "-pid" + std::to_string(static_cast<long>(::GetCurrentProcessId()));
#else
    return std::string(prefix) + "-ut";
#endif
}

} // namespace

// ------------------------------ ProfileStore ------------------------------

TEST_CASE(profile_store_sqlite_crud) {
    const std::string dbPath = (kTmpBase / "test-profiles-tmp.db").string();
    std::filesystem::remove(dbPath);

    ProfileStore store(dbPath);
    std::string err;
    TH_CHECK(store.init(err).ok);

    // 插入两条
    Profile alpha;
    alpha.name = "alpha";
    alpha.host = "192.168.1.10";
    alpha.port = 2222;
    alpha.username = "ubuntu";
    alpha.authMethod = AuthMethod::PrivateKey;
    alpha.privateKeyPath = "~/.ssh/id_test";
    alpha.keepaliveIntervalSec = 45;
    auto r1 = store.save(alpha, err);
    TH_CHECK(r1.ok);
    TH_CHECK(alpha.id > 0);  // 回填 id

    Profile beta;
    beta.name = "beta";
    beta.host = "example.com";
    beta.username = "admin";
    beta.authMethod = AuthMethod::Password;
    auto r2 = store.save(beta, err);
    TH_CHECK(r2.ok);

    // loadAll：两条、id 升序、字段往返
    std::vector<Profile> all;
    TH_CHECK(store.loadAll(all, err));
    TH_CHECK_EQ(all.size(), 2u);
    TH_CHECK_EQ(all[0].name, std::string("alpha"));
    TH_CHECK_EQ(all[1].name, std::string("beta"));
    TH_CHECK(all[0].id < all[1].id);
    TH_CHECK_EQ(all[0].port, 2222);
    TH_CHECK_EQ(all[0].username, std::string("ubuntu"));
    TH_CHECK(all[0].authMethod == AuthMethod::PrivateKey);
    TH_CHECK_EQ(all[0].privateKeyPath, std::string("~/.ssh/id_test"));
    TH_CHECK_EQ(all[0].keepaliveIntervalSec, 45);
    TH_CHECK_EQ(all[1].port, 22);  // 默认值

    // findByName
    Profile found;
    TH_CHECK(store.findByName("beta", found, err));
    TH_CHECK_EQ(found.host, std::string("example.com"));
    TH_CHECK(!store.findByName("gamma", found, err));  // 不存在

    // upsert：同名再存 → 更新而非新增
    alpha.host = "10.0.0.1";
    alpha.port = 22;
    const int alphaId = alpha.id;
    TH_CHECK(store.save(alpha, err).ok);
    TH_CHECK_EQ(alpha.id, alphaId);  // id 不变
    std::vector<Profile> all2;
    TH_CHECK(store.loadAll(all2, err));
    TH_CHECK_EQ(all2.size(), 2u);
    TH_CHECK_EQ(all2[0].host, std::string("10.0.0.1"));

    // 删除
    TH_CHECK(store.removeByName("beta", err).ok);
    TH_CHECK(!store.removeByName("beta", err).ok);  // 再删 → not found
    TH_CHECK(store.loadAll(all2, err));
    TH_CHECK_EQ(all2.size(), 1u);

    // 空名称拒绝
    Profile empty;
    empty.name = "";
    TH_CHECK(!store.save(empty, err).ok);

    std::filesystem::remove(dbPath);
}

// ------------------------------ WinCredStore ------------------------------

TEST_CASE(wincred_secret_roundtrip) {
    WinCredStore creds;
    std::string err;
    const std::string name = uniqueTestName("sshfm-it");  // pid 唯一化
    const std::string secret = "s3cr3t-口令-测试-42";

    // 不存在 → hasSecret false（非错误）
    TH_CHECK(!creds.hasSecret(name, err));
    std::string out;
    TH_CHECK(!creds.readSecret(name, out, err));
    TH_CHECK(err.empty());  // NOT_FOUND 不算错误

    // 写入 → 读回一致
    const auto wr = creds.writeSecret(name, secret, err);
    if (!wr.ok) {
        std::printf("[diag] writeSecret failed: %s\n", err.c_str());
    }
    TH_CHECK(wr.ok);
    TH_CHECK(creds.hasSecret(name, err));
    TH_CHECK(creds.readSecret(name, out, err));
    TH_CHECK_EQ(out, secret);  // UTF-8 字节往返保真（含中文）

    // 覆盖写
    TH_CHECK(creds.writeSecret(name, "second", err).ok);
    TH_CHECK(creds.readSecret(name, out, err));
    TH_CHECK_EQ(out, std::string("second"));

    // 空秘密 = 幂等删除
    TH_CHECK(creds.writeSecret(name, "", err).ok);
    TH_CHECK(!creds.hasSecret(name, err));

    // 删除幂等
    TH_CHECK(creds.deleteSecret(name, err).ok);
    TH_CHECK(creds.deleteSecret(name, err).ok);  // 再删 → 仍 ok

    // 兜底清理（异常路径也不残留）
    (void)creds.deleteSecret(name, err);
}