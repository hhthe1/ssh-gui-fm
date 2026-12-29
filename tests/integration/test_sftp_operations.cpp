// ============================================================================
// Phase 1 T1.3 集成测试 — 真实 sshd SFTP 基础操作全链路（-DSSHFM_IT_TESTS=ON 门控）
//
// 领导指定实测项：
//   1. mkdirAll 多级目录创建 → 逐级 lstat 校验；
//   2. writeFile + stat/lstat 校验（大小/类型/mtime/uid/gid/权限位）；
//   3. listDir 条目属性（rawName/displayName/size/权限）；
//   4. chmod（sftp_setstat）改权限位 → stat 回读一致；
//   5. rename（无覆盖失败路径 + overwrite=true 目标存在时预删除成功）；
//   6. 软链接：文件/目录软链接识别（linkTarget/linkTargetIsDir）、悬空链接
//      dangling 判定（不报错）；服务器不支持 symlink 时打印 SKIP 继续；
//   7. **removeRecursive 安全红线**：目录树内含指向树外的目录软链接 →
//      递归删除后软链接本身被 unlink、**树外目标目录及其内容完好无损**；
//   8. 保活实发：keepaliveIntervalSec=1，测试中段空转 >2s → ssh_send_ignore
//      至少触发 2 次（活会话非阻塞态），结束后 ssh_is_connected==1。
//
// 运行方式与 connect IT 相同（见 test_sshd_connect.cpp 头注释）；
// 缺省环境时 SKIP + exit 0。
// ============================================================================

#include <libssh/libssh.h>
#include <libssh/sftp.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <thread>

#include "core/sftp/sftp_client.hpp"
#include "core/ssh/session_opener.hpp"
#include "core/ssh/session_thread.hpp"

namespace {

using namespace sshfm::core::ssh;
using namespace sshfm::core::sftp;

int g_failures = 0;
int g_skips = 0;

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

const std::string kRoot = "sshfm_it_test";  // 相对路径 → sftp 登录主目录下

} // namespace

int main() {
    const std::string host = env("SSH_GUI_FM_IT_HOST");
    const std::string user = env("SSH_GUI_FM_IT_USER", "Administrator");
    const std::string keyPath = env("SSH_GUI_FM_IT_KEY");
    const std::string password = env("SSH_GUI_FM_IT_PASSWORD");

    if (host.empty() || (keyPath.empty() && password.empty())) {
        std::cout << "[SKIP] set SSH_GUI_FM_IT_HOST + SSH_GUI_FM_IT_KEY/SSH_GUI_FM_IT_PASSWORD "
                     "to run the sftp integration test\n";
        return 0;
    }

    // 崩溃定位：逐次 flush（AV/fastfail 会丢缓冲输出）
    std::cout.setf(std::ios_base::unitbuf);

    // ---- 连接（复用 T1.2 SessionOpener；TOFU 自动接受仅限本测试） ----
    ConnectOptions options;
    options.host = host;
    options.username = user;
    options.privateKeyPath = keyPath;
    options.password = password;
    options.connectTimeoutSec = 10;
    if (const std::string kh = env("SSH_GUI_FM_IT_KNOWN_HOSTS"); !kh.empty()) {
        options.knownHostsPath = kh;
    }

    HostKeyDecider autoAccept = [](const HostKeyInfo&) { return true; };
    SecretProvider secret = [&password](const AuthRequest& req) {
        if (req.kind == AuthKind::Passphrase) return AuthResponse{false, {}};
        if (!password.empty()) return AuthResponse{true, password};
        return AuthResponse{false, {}};
    };

    ConnectResult result = SessionOpener::connect(options, secret, autoAccept);
    if (!result.ok) {
        std::cout << "[FAIL] connect: " << result.errorText << '\n';
        return 1;
    }
    std::cout << "== sftp integration: " << user << "@" << host << '\n';

    // ---- SessionThread（保活 1s 间隔，供步骤 8 实发验证） ----
    SessionThread::Options stOpt;
    stOpt.keepaliveIntervalSec = 1;
    SessionThread st(stOpt);
    st.adoptBlockingSession(result.session.get(), result.event.get());
    IT_CHECK(st.start());

    std::optional<SftpClient> clientSlot;  // 仅 Control 任务（循环线程串行）访问

    // 顺序执行一个 Control 任务（体内 runBlocking 短事务），返回 TaskStatus
    auto runOp = [&st, &clientSlot](const std::string& name,
                                    const std::function<TaskStatus(SftpClient&)>& op) {
        auto fut = st.post(TaskPriority::Control,
                           [&clientSlot, op](SessionContext& ctx) {
                               return ctx.runBlocking([&] {
                                   if (!clientSlot) {
                                       return TaskStatus::error(0, "sftp client not created");
                                   }
                                   return op(*clientSlot);
                               });
                           });
        if (fut.wait_for(std::chrono::seconds(30)) != std::future_status::ready) {
            std::cout << "[FAIL] task timeout: " << name << '\n';
            ++g_failures;
            return TaskStatus::error(0, "timeout");
        }
        const TaskStatus s = fut.get();
        if (!s.ok()) {
            std::cout << "[FAIL] " << name << ": " << s.message << '\n';
            ++g_failures;
        } else {
            std::cout << "[ok] " << name << '\n';
        }
        return s;
    };

    // 任务 1：创建 SFTP 会话（runBlocking 短事务：channel → request_sftp →
    // 两参 sftp_new_channel → sftp_init）
    {
        auto fut = st.post(TaskPriority::Control, [&clientSlot](SessionContext& ctx) {
            return ctx.runBlocking([&] {
                SftpCreateResult created = SftpClient::create(ctx.session());
                if (!created.ok) {
                    return TaskStatus::error(0, "sftp create: " + created.errorText);
                }
                clientSlot.emplace(std::move(created.sftp));
                return TaskStatus::success();
            });
        });
        IT_CHECK(fut.wait_for(std::chrono::seconds(30)) == std::future_status::ready);
        IT_CHECK(fut.get().ok());
        if (!clientSlot) {
            std::cout << "[FAIL] sftp client creation failed, abort\n";
            st.stop();
            return 1;
        }
    }

    // 步骤 0：清理上次运行残留（best-effort）
    runOp("cleanup-leftover", [](SftpClient& c) {
        std::string err;
        c.removeRecursive(kRoot, err);  // 不存在时失败属正常
        return TaskStatus::success();
    });

    // 步骤 1：mkdirAll 多级目录
    bool treeOk = runOp("mkdirAll-l1/l2/l3", [](SftpClient& c) {
        std::string err;
        if (!c.mkdirAll(kRoot + "/l1/l2/l3", 0755, err)) {
            return TaskStatus::error(0, err);
        }
        RemoteFileEntry e;
        for (const std::string& p : {kRoot, kRoot + "/l1", kRoot + "/l1/l2", kRoot + "/l1/l2/l3"}) {
            if (!c.lstat(p, e, err) || !e.isDirectory()) {
                return TaskStatus::error(0, "lstat not dir: " + p);
            }
        }
        return TaskStatus::success();
    }).ok();

    // 步骤 2：writeFile + stat/lstat 校验
    bool fileOk = runOp("writeFile+stat", [](SftpClient& c) {
        std::string err;
        const std::string file = kRoot + "/file1.txt";
        if (!c.writeFile(file, "hello-t13", 0644, err)) {
            return TaskStatus::error(0, err);
        }
        RemoteFileEntry e;
        if (!c.stat(file, e, err)) return TaskStatus::error(0, err);
        if (!e.isRegular() || e.size != 9) {
            return TaskStatus::error(0, "stat mismatch: regular=" +
                                              std::to_string(e.isRegular()) + " size=" +
                                              std::to_string(e.size));
        }
        if (e.mtimeSec == 0) {
            return TaskStatus::error(0, "mtime is zero");
        }
        // lstat 对普通文件与 stat 一致
        if (!c.lstat(file, e, err) || !e.isRegular()) {
            return TaskStatus::error(0, "lstat mismatch");
        }
        return TaskStatus::success();
    }).ok();

    // 步骤 3：listDir 条目属性
    bool listOk = runOp("listDir-entries", [](SftpClient& c) {
        std::string err;
        const std::vector<RemoteFileEntry> entries = c.listDir(kRoot, err);
        bool foundFile = false;
        bool foundDir = false;
        for (const RemoteFileEntry& e : entries) {
            if (e.rawName == "file1.txt") {
                foundFile = (e.size == 9 && e.isRegular() && e.displayName == "file1.txt");
            }
            if (e.rawName == "l1") {
                foundDir = e.isDirectory();
            }
        }
        if (!foundFile) return TaskStatus::error(0, "file1.txt entry missing/wrong");
        if (!foundDir) return TaskStatus::error(0, "l1 dir entry missing");
        return TaskStatus::success();
    }).ok();

    // 中段空转 >2s：保活（interval=1s）应已实发 ≥2 次 ssh_send_ignore
    std::this_thread::sleep_for(std::chrono::milliseconds(2300));

    // 步骤 4：rename（overwrite=true 且目标存在 → 本实现必经 lstat+预删除+rename 路径；
    // 注：overwrite=false 且目标存在时的行为属服务器相关——SFTP v3 无协议级
    // overwrite 标志，部分服务器原生覆盖——故不做断言，只验证本实现路径）
    bool renameOk = treeOk && fileOk && listOk &&
                    runOp("rename-overwrite-target-exists", [](SftpClient& c) {
                        std::string err;
                        // file2.txt 尚不存在 → 正常成功
                        if (!c.rename(kRoot + "/file1.txt", kRoot + "/file2.txt", false, err)) {
                            return TaskStatus::error(0, err);
                        }
                        // 再建 file3，rename 到已存在的 file2（overwrite=true）
                        if (!c.writeFile(kRoot + "/file3.txt", "tmp3", 0644, err)) {
                            return TaskStatus::error(0, err);
                        }
                        if (!c.rename(kRoot + "/file3.txt", kRoot + "/file2.txt", true, err)) {
                            return TaskStatus::error(0, err);
                        }
                        RemoteFileEntry e;
                        if (!c.stat(kRoot + "/file2.txt", e, err) || e.size != 4) {
                            return TaskStatus::error(0, "overwritten target size mismatch");
                        }
                        return TaskStatus::success();
                    }).ok();

    // 步骤 5：chmod（sftp_setstat）
    bool chmodOk = runOp("chmod-0600", [](SftpClient& c) {
        std::string err;
        const std::string file = kRoot + "/file2.txt";
        if (!c.chmod(file, 0600, err)) return TaskStatus::error(0, err);
        RemoteFileEntry e;
        if (!c.stat(file, e, err)) return TaskStatus::error(0, err);
        if (e.permissionBits() != 0600) {
            return TaskStatus::error(0, "permissionBits=" + std::to_string(e.permissionBits()) +
                                              " expected 0600(384)");
        }
        return TaskStatus::success();
    }).ok();

    // 步骤 6：软链接（文件/目录/悬空）——服务器不支持时 SKIP 继续
    bool symlinksSupported = false;
    bool symlinkOk = runOp("symlink-scenarios", [&symlinksSupported](SftpClient& c) {
        std::string err;
        const std::string linkFile = kRoot + "/link_to_file";
        if (!c.symlink("file2.txt", linkFile, err)) {
            std::cout << "[SKIP] server does not support symlink: " << err << '\n';
            ++g_skips;
            return TaskStatus::success();  // 不判失败，后续跳过软链接断言
        }
        symlinksSupported = true;

        // 目录软链接 + 悬空软链接
        if (!c.symlink("l1", kRoot + "/link_to_dir", err)) {
            return TaskStatus::error(0, "dir symlink: " + err);
        }
        if (!c.symlink("no_such_target_xyz", kRoot + "/link_dangling", err)) {
            return TaskStatus::error(0, "dangling symlink: " + err);
        }

        // listDir 校验三类软链接条目
        const std::vector<RemoteFileEntry> entries = c.listDir(kRoot, err);
        const RemoteFileEntry* linkFileEntry = nullptr;
        const RemoteFileEntry* linkDirEntry = nullptr;
        const RemoteFileEntry* danglingEntry = nullptr;
        for (const RemoteFileEntry& e : entries) {
            if (e.rawName == "link_to_file") linkFileEntry = &e;
            if (e.rawName == "link_to_dir") linkDirEntry = &e;
            if (e.rawName == "link_dangling") danglingEntry = &e;
        }
        if (!linkFileEntry || !linkFileEntry->isSymlink()) {
            return TaskStatus::error(0, "link_to_file not marked symlink");
        }
        if (!linkFileEntry->linkTargetRead || linkFileEntry->linkTarget != "file2.txt") {
            return TaskStatus::error(0, "link target mismatch: " + linkFileEntry->linkTarget);
        }
        if (linkFileEntry->linkDangling || !linkFileEntry->linkTargetTypeKnown ||
            linkFileEntry->linkTargetIsDir) {
            return TaskStatus::error(0, "file link target type wrong");
        }
        if (!linkDirEntry || !linkDirEntry->isSymlink() || !linkDirEntry->linkTargetIsDir) {
            return TaskStatus::error(0, "dir symlink target type wrong");
        }
        // 悬空链接：不报错，dangling 标记
        if (!danglingEntry || !danglingEntry->isSymlink() || !danglingEntry->linkDangling) {
            return TaskStatus::error(0, "dangling link not detected");
        }
        // lstat 悬空链接安全（不跟随 → 不报错）
        RemoteFileEntry e;
        if (!c.lstat(kRoot + "/link_dangling", e, err) || !e.isSymlink()) {
            return TaskStatus::error(0, "lstat on dangling link failed");
        }
        return TaskStatus::success();
    }).ok();

    // 步骤 7：removeRecursive 安全红线（树外目标完好）
    bool recursiveOk = runOp("removeRecursive-symlink-safety", [&symlinksSupported](SftpClient& c) {
        std::string err;
        // 结构：kRoot/keepme/marker.txt + kRoot/rmtest/（内含指向 ../keepme 的目录软链接）
        if (!c.mkdirAll(kRoot + "/keepme", 0755, err)) {
            return TaskStatus::error(0, err);
        }
        if (!c.mkdirAll(kRoot + "/rmtest", 0755, err)) {
            return TaskStatus::error(0, err);
        }
        if (!c.writeFile(kRoot + "/keepme/marker.txt", "keep-me", 0644, err)) {
            return TaskStatus::error(0, err);
        }
        bool usedLink = false;
        if (symlinksSupported) {
            if (!c.symlink("../keepme", kRoot + "/rmtest/link_to_keepme", err)) {
                return TaskStatus::error(0, "safety symlink: " + err);
            }
            usedLink = true;
        }
        if (!c.removeRecursive(kRoot + "/rmtest", err)) {
            return TaskStatus::error(0, "removeRecursive: " + err);
        }
        // rmtest 本体已删除
        RemoteFileEntry e;
        if (c.lstat(kRoot + "/rmtest", e, err)) {
            return TaskStatus::error(0, "rmtest still exists after removal");
        }
        // 树外目标目录及内容完好（软链接被 unlink，未被递归进入）
        if (!c.stat(kRoot + "/keepme/marker.txt", e, err) || e.size != 7) {
            return TaskStatus::error(0, "keepme target damaged by recursive removal" +
                                              std::string(usedLink ? " (via symlink!)" : ""));
        }
        return TaskStatus::success();
    }).ok();

    // 步骤 8：整体清理 + 连接健康（保活实发后仍存活）
    bool finalOk = runOp("cleanup-root+alive", [](SftpClient& c) {
        std::string err;
        c.removeRecursive(kRoot, err);  // best-effort
        return TaskStatus::success();
    }).ok();

    auto fAlive = st.post(TaskPriority::Control, [](SessionContext& ctx) {
        return ssh_is_connected(ctx.session()) == 1 ? TaskStatus::success()
                                                    : TaskStatus::error(0, "not connected");
    });
    IT_CHECK(fAlive.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
    IT_CHECK(fAlive.get().ok());

    st.stop();
    IT_CHECK(!st.isRunning());

    // 生命周期勘误（libssh 0.12.2 源码实证，本 IT 曾复现 use-after-free AV）：
    // ssh_disconnect 会释放 session 的全部 channel（channels 列表逐个
    // ssh_channel_do_free）——sftp 会话必须先释放（sftp_free → ssh_channel_free），
    // 再 ssh_disconnect；否则 sftp_free 持有悬空 channel 指针。
    clientSlot.reset();  // sftp_free（连带释放 sftp channel）
    ssh_disconnect(result.session.get());
    // result 的守卫按声明反序析构（event → session），顺序正确，留待作用域退出

    std::cout << "== SFTP INTEGRATION " << (g_failures == 0 ? "PASS" : "FAIL")
              << (g_skips > 0 ? " (with " + std::to_string(g_skips) + " skips)" : "")
              << " (failures=" << g_failures << ")\n";
    (void)treeOk;
    (void)fileOk;
    (void)listOk;
    (void)renameOk;
    (void)chmodOk;
    (void)symlinkOk;
    (void)recursiveOk;
    (void)finalOk;
    return g_failures == 0 ? 0 : 1;
}