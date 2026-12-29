// ============================================================================
// Phase 1 T1.6 集成测试 — 真实 sshd 大文件传输全链路（-DSSHFM_IT_TESTS=ON 门控）
//
// 领导指定收官验收项：
//   1. 5 MB+ 大文件上传（本地 → 远程）：SftpDataChannel + uploadFile，经
//      **Normal 队列**任务执行（镜像 postTransferTask 语义——body 不包外层
//      runBlocking，传输层每块短事务 + 块间 yieldToEventLoop）；
//   2. 大文件下载（远程 → 本地第二文件）：与源文件**字节级一致**（全量比较）；
//   3. **SHA-256 一致性**：Windows CNG（bcrypt）计算源文件与下载文件摘要，
//      逐字符一致（零新增依赖——不引 OpenSSL 头/测试专用哈希实现）；
//   4. 分块流式证据：进度回调次数 ≥ 块数下限（5MB / 256KB ≈ 21 块）+
//      bytesTransferred == 文件尺寸；
//   5. 远程 stat 尺寸校验；
//   6. 干净收尾（P0 顺序：stop → sftp_free → ssh_disconnect，§3.3 勘误 1）。
//
// 运行方式与 test_sftp_operations.cpp 相同（见 test_sshd_connect.cpp 头注释）；
// 缺省环境时 SKIP + exit 0。本地临时文件默认放 CWD（§2.5：受限 harness 下
// 子进程仅工作区内路径可写；可经 SSH_GUI_FM_IT_TMP 覆盖）。
// ============================================================================

#include <libssh/libssh.h>

#include <windows.h>
#include <bcrypt.h>
#pragma comment(lib, "bcrypt.lib")

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

#include "core/sftp/sftp_client.hpp"
#include "core/sftp/transfer.hpp"
#include "core/ssh/session_opener.hpp"
#include "core/ssh/session_thread.hpp"

namespace {

using namespace sshfm::core::ssh;
using namespace sshfm::core::sftp;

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

std::string readFileAll(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return {};
    }
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

/// SHA-256（Windows CNG）：成功 → 64 位小写十六进制；失败 → 空串。
std::string sha256Hex(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return {};
    }
    BCRYPT_ALG_HANDLE alg = nullptr;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) {
        return {};
    }
    BCRYPT_HASH_HANDLE hash = nullptr;
    NTSTATUS st = BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0);
    if (st == 0) {
        std::vector<char> buf(256 * 1024);
        while (in.read(buf.data(), static_cast<std::streamsize>(buf.size())) ||
               in.gcount() > 0) {
            st = BCryptHashData(hash, reinterpret_cast<PUCHAR>(buf.data()),
                                static_cast<ULONG>(in.gcount()), 0);
            if (st != 0) {
                break;
            }
        }
    }
    UCHAR digest[32] = {};
    if (st == 0) {
        st = BCryptFinishHash(hash, digest, static_cast<ULONG>(sizeof(digest)), 0);
    }
    if (hash != nullptr) {
        BCryptDestroyHash(hash);
    }
    BCryptCloseAlgorithmProvider(alg, 0);
    if (st != 0) {
        return {};
    }
    static const char kHex[] = "0123456789abcdef";
    std::string hex;
    hex.reserve(64);
    for (UCHAR b : digest) {
        hex += kHex[(b >> 4) & 0xF];
        hex += kHex[b & 0xF];
    }
    return hex;
}

const std::string kRoot = "sshfm_it_transfer";  // 相对路径 → sftp 登录主目录下

} // namespace

int main() {
    const std::string host = env("SSH_GUI_FM_IT_HOST");
    const std::string user = env("SSH_GUI_FM_IT_USER", "Administrator");
    const std::string keyPath = env("SSH_GUI_FM_IT_KEY");
    const std::string password = env("SSH_GUI_FM_IT_PASSWORD");

    if (host.empty() || (keyPath.empty() && password.empty())) {
        std::cout << "[SKIP] set SSH_GUI_FM_IT_HOST + SSH_GUI_FM_IT_KEY/SSH_GUI_FM_IT_PASSWORD "
                     "to run the sftp transfer integration test\n";
        return 0;
    }

    // 崩溃/挂起定位：逐次 flush（§3.4 经验）
    std::cout.setf(std::ios_base::unitbuf);

    // ---- 本地临时目录（§2.5：默认 CWD——受限 harness 下仅工作区内可写）----
    std::string tmpRoot = env("SSH_GUI_FM_IT_TMP");
    if (tmpRoot.empty()) {
        std::error_code ec;
        tmpRoot = std::filesystem::current_path(ec).string();
        if (ec || tmpRoot.empty()) {
            tmpRoot = ".";
        }
    }
    const std::string localSrc = (std::filesystem::path(tmpRoot) / "sshfm_it_big.bin").string();
    const std::string localDst =
        (std::filesystem::path(tmpRoot) / "sshfm_it_big_downloaded.bin").string();

    // ---- 1. 生成 5 MB+ 确定性内容源文件（非整块对齐 → 覆盖尾块部分读取路径）----
    constexpr std::uint64_t kBigSize = 5ULL * 1024ULL * 1024ULL + 12345ULL;
    {
        std::ofstream out(localSrc, std::ios::binary | std::ios::trunc);
        std::vector<char> buf(64 * 1024);
        std::uint64_t i = 0;
        while (i < kBigSize) {
            const std::size_t n = static_cast<std::size_t>(
                std::min<std::uint64_t>(buf.size(), kBigSize - i));
            for (std::size_t j = 0; j < n; ++j) {
                buf[j] = static_cast<char>(((i + j) * 31ULL + 7ULL) & 0xFFULL);
            }
            out.write(buf.data(), static_cast<std::streamsize>(n));
            i += n;
        }
    }
    const std::string srcSha = sha256Hex(localSrc);
    IT_CHECK(!srcSha.empty());
    IT_CHECK(std::filesystem::file_size(localSrc) == kBigSize);
    std::cout << "== transfer integration: " << user << "@" << host
              << " big=" << kBigSize << " bytes sha256=" << srcSha << '\n';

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

    SessionThread st;
    st.adoptBlockingSession(result.session.get(), result.event.get());
    IT_CHECK(st.start());

    std::optional<SftpClient> clientSlot;  // 仅循环线程访问（Control/Normal 任务串行）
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

    // 清理上次运行残留（best-effort）
    {
        auto fut = st.post(TaskPriority::Control, [&clientSlot](SessionContext& ctx) {
            return ctx.runBlocking([&] {
                std::string err;
                clientSlot->removeRecursive(kRoot, err);
                return TaskStatus::success();
            });
        });
        (void)fut.wait_for(std::chrono::seconds(30));
        (void)fut.get();
    }

    // 预创建远程目标目录：sftp_open(WRITE|CREAT|TRUNC) 要求父目录已存在，
    // 否则返回 "no such file"（首跑实证）。
    {
        auto fut = st.post(TaskPriority::Control, [&clientSlot](SessionContext& ctx) {
            return ctx.runBlocking([&] {
                std::string err;
                if (!clientSlot->mkdirAll(kRoot, 0755, err)) {
                    return TaskStatus::error(0, "mkdirAll " + kRoot + ": " + err);
                }
                return TaskStatus::success();
            });
        });
        IT_CHECK(fut.wait_for(std::chrono::seconds(30)) == std::future_status::ready);
        IT_CHECK(fut.get().ok());
    }

    // ---- 2. 上传（Normal 队列——T1.6 红线：传输不占 Control 槽；body 不包外层
    //         runBlocking——传输层每块短事务 + 块间 yield）----
    const std::string remoteBig = kRoot + "/big_upload.bin";
    std::atomic<int> progressCalls{0};
    TransferResult upResult;
    {
        auto fut = st.post(
            TaskPriority::Normal,
            [&clientSlot, &localSrc, &remoteBig, &progressCalls, &upResult](
                SessionContext& ctx) -> TaskStatus {
                SftpDataChannel channel(*clientSlot);
                TransferOptions opts;
                opts.onProgress = [&progressCalls](std::uint64_t, std::uint64_t) {
                    ++progressCalls;
                };
                upResult = uploadFile(ctx, channel, localSrc, remoteBig, opts);
                if (!upResult.ok && !upResult.cancelled) {
                    std::cout << "[info] upload error: " << upResult.errorText << '\n';
                }
                return upResult.ok ? TaskStatus::success()
                                   : TaskStatus::error(0, upResult.errorText);
            });
        IT_CHECK(fut.wait_for(std::chrono::seconds(180)) == std::future_status::ready);
        IT_CHECK(fut.get().ok());
    }
    IT_CHECK(upResult.ok);
    IT_CHECK(upResult.bytesTransferred == kBigSize);
    IT_CHECK(progressCalls.load() >= 20);  // 5MB / 256KB ≈ 21 块 → 分块流式证据
    std::cout << "[info] upload done: bytes=" << upResult.bytesTransferred
              << " progressCalls=" << progressCalls.load() << '\n';

    // ---- 3. 远程尺寸校验（stat 回读）----
    {
        auto fut = st.post(TaskPriority::Control,
                           [&clientSlot, &remoteBig](SessionContext& ctx) {
                               return ctx.runBlocking([&] {
                                   RemoteFileEntry e;
                                   std::string err;
                                   if (!clientSlot->stat(remoteBig, e, err)) {
                                       return TaskStatus::error(0, err);
                                   }
                                   return e.size == kBigSize
                                              ? TaskStatus::success()
                                              : TaskStatus::error(
                                                    0, "size=" + std::to_string(e.size));
                               });
                           });
        IT_CHECK(fut.wait_for(std::chrono::seconds(30)) == std::future_status::ready);
        IT_CHECK(fut.get().ok());
    }

    // ---- 4. 下载（Normal 队列）----
    std::remove(localDst.c_str());  // 确保全新写入（防旧文件造成假阳性）
    std::atomic<int> downProgress{0};
    TransferResult downResult;
    {
        auto fut = st.post(
            TaskPriority::Normal,
            [&clientSlot, &remoteBig, &localDst, &downProgress, &downResult](
                SessionContext& ctx) -> TaskStatus {
                SftpDataChannel channel(*clientSlot);
                TransferOptions opts;
                opts.onProgress = [&downProgress](std::uint64_t, std::uint64_t) {
                    ++downProgress;
                };
                downResult = downloadFile(ctx, channel, remoteBig, localDst, opts);
                if (!downResult.ok && !downResult.cancelled) {
                    std::cout << "[info] download error: " << downResult.errorText << '\n';
                }
                return downResult.ok ? TaskStatus::success()
                                     : TaskStatus::error(0, downResult.errorText);
            });
        IT_CHECK(fut.wait_for(std::chrono::seconds(180)) == std::future_status::ready);
        IT_CHECK(fut.get().ok());
    }
    IT_CHECK(downResult.ok);
    IT_CHECK(downResult.bytesTransferred == kBigSize);
    std::cout << "[info] download done: bytes=" << downResult.bytesTransferred
              << " progressCalls=" << downProgress.load() << '\n';

    // ---- 5. 字节级 + SHA-256 一致性 ----
    const std::string srcBytes = readFileAll(localSrc);
    const std::string dstBytes = readFileAll(localDst);
    IT_CHECK(srcBytes.size() == kBigSize);
    IT_CHECK(dstBytes.size() == kBigSize);
    IT_CHECK(srcBytes == dstBytes);  // 全量字节一致
    const std::string dstSha = sha256Hex(localDst);
    IT_CHECK(!dstSha.empty());
    IT_CHECK(dstSha == srcSha);
    std::cout << "[info] sha256(source)=" << srcSha << "\n[info] sha256(downloaded)=" << dstSha
              << '\n';

    // ---- 6. 清理（远程 + 本地）----
    {
        auto fut = st.post(TaskPriority::Control, [&clientSlot](SessionContext& ctx) {
            return ctx.runBlocking([&] {
                std::string err;
                clientSlot->removeRecursive(kRoot, err);  // best-effort
                return TaskStatus::success();
            });
        });
        (void)fut.wait_for(std::chrono::seconds(60));
        (void)fut.get();
    }
    std::remove(localSrc.c_str());
    std::remove(localDst.c_str());

    st.stop();
    IT_CHECK(!st.isRunning());

    // P0 收尾顺序（§3.3 勘误 1）：sftp_free（连带 channel）→ ssh_disconnect
    clientSlot.reset();
    ssh_disconnect(result.session.get());

    std::cout << "== TRANSFER INTEGRATION " << (g_failures == 0 ? "PASS" : "FAIL")
              << " (failures=" << g_failures << ")\n";
    return g_failures == 0 ? 0 : 1;
}
