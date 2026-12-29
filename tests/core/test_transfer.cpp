// ============================================================================
// Phase 1 T1.6 单元测试 — 分块传输（进度/取消/分块边界/目录递归/软链接红线）
//
// 接缝策略（IEventLoopBackend 模式，T1.1）：FakeChannel 提供内存远程数据 +
// 真实临时本地文件；SessionThread + FakeBackend（不启线程——runBlocking/yield
// 在测试线程单线程语义下安全：事务 CAS + 假后端空操作 + 空队列控制 burst）。
// 真实 sshd 大文件一致性见 tests/integration（SSHFM_IT_TESTS 门控）。
// ============================================================================

#include "harness/test_harness.hpp"

#include <libssh/sftp.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "core/sftp/transfer.hpp"
#include "core/ssh/session_thread.hpp"

using namespace sshfm::core::sftp;
using sshfm::core::ssh::IEventLoopBackend;
using sshfm::core::ssh::SessionContext;
using sshfm::core::ssh::SessionThread;
using sshfm::core::ssh::TaskStatus;

namespace {

// ------------------------------ Fake 后端/通道 ------------------------------

class FakeBackend : public IEventLoopBackend {
public:
    int dopoll(int) override { return SSH_OK; }
    void beginBlockingTransaction() override {}
    void endBlockingTransaction() override {}
};

/// 内存远程文件系统 + 读写调用计数/失败注入。
class FakeChannel : public IFileChannel {
public:
    std::map<std::string, std::string> files;  // path → 内容
    int readCalls = 0;
    int writeCalls = 0;
    std::size_t maxReadCount = 0;
    std::size_t maxWriteCount = 0;
    int failReadAtCall = -1;  // 第 N 次 readChunk（0 基）返回 -1

    bool openRead(const std::string& remotePath, std::string& errorText) override {
        const auto it = files.find(remotePath);
        if (it == files.end()) {
            errorText = "fake: no such file " + remotePath;
            return false;
        }
        readData_ = it->second;
        readPos_ = 0;
        open_ = true;
        return true;
    }

    bool openWrite(const std::string& remotePath, std::uint32_t,
                   std::string& errorText) override {
        (void)errorText;
        files[remotePath].clear();  // CREAT|TRUNC 语义
        writePath_ = remotePath;
        open_ = true;
        return true;
    }

    std::int64_t readChunk(void* buf, std::size_t count, std::string& errorText) override {
        ++readCalls;
        maxReadCount = std::max(maxReadCount, count);
        if (failReadAtCall == readCalls - 1) {
            errorText = "fake: injected read failure";
            return -1;
        }
        const std::size_t remain = readData_.size() - readPos_;
        const std::size_t n = std::min(count, remain);
        std::memcpy(buf, readData_.data() + readPos_, n);
        readPos_ += n;
        return static_cast<std::int64_t>(n);
    }

    std::int64_t writeChunk(const void* buf, std::size_t count,
                            std::string& errorText) override {
        (void)errorText;
        ++writeCalls;
        maxWriteCount = std::max(maxWriteCount, count);
        const char* p = static_cast<const char*>(buf);
        files[writePath_].append(p, count);
        return static_cast<std::int64_t>(count);
    }

    bool closeChannel(std::string&) override {
        open_ = false;
        return true;
    }

    std::uint64_t remoteSize(const std::string& remotePath, std::string& errorText) override {
        const auto it = files.find(remotePath);
        if (it == files.end()) {
            errorText = "fake: no such file " + remotePath;
            return 0;
        }
        return it->second.size();
    }

private:
    std::string readData_;
    std::size_t readPos_ = 0;
    std::string writePath_;
    bool open_ = false;
};

// ------------------------------ 测试夹具 ------------------------------

/// thread 持有 backend 所有权；ctx 引用 backend（不启线程：runBlocking/yield
/// 在测试线程单线程语义下安全）。
struct Fix {
    std::unique_ptr<SessionThread> thread;
    FakeBackend* backend = nullptr;
    SessionContext* ctx = nullptr;

    Fix() {
        thread = std::make_unique<SessionThread>();
        backend = new FakeBackend();
        thread->setBackend(std::unique_ptr<IEventLoopBackend>(backend));
        ctx = new SessionContext(*thread, *backend, nullptr);
    }
    ~Fix() {
        delete ctx;  // thread 析构前（成员逆序：ctx 先于 thread？——thread 先声明后析构...）
    }
};

std::string makePatternData(std::size_t size) {
    std::string s;
    s.reserve(size);
    for (std::size_t i = 0; i < size; ++i) {
        s.push_back(static_cast<char>('a' + (i % 26)));
    }
    return s;
}

void writeLocalFile(const std::string& path, const std::string& data) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
}

std::string readLocalFile(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

/// UTF-8 → path（与 transfer.cpp utf8ToFsPath 同构；测试侧独立副本——测试自身的
/// filesystem 操作同样必须避开 MSVC 窄字符串 GBK 解码）。
std::filesystem::path zhPath(std::string_view utf8) {
    const char8_t* b = reinterpret_cast<const char8_t*>(utf8.data());
    return std::filesystem::path(b, b + utf8.size());
}

void writeLocalFileUtf8(const std::string& utf8Path, const std::string& data) {
    std::ofstream out(zhPath(utf8Path), std::ios::binary | std::ios::trunc);
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
}

std::string readLocalFileUtf8(const std::string& utf8Path) {
    std::ifstream in(zhPath(utf8Path), std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

RemoteFileEntry makeEntry(const std::string& rawName, uint8_t type, std::uint64_t size) {
    RemoteFileEntry e;
    e.rawName = rawName;
    e.displayName = rawName;
    e.type = type;
    e.size = size;
    return e;
}

const std::filesystem::path kTmpBase = std::filesystem::current_path();

TransferOptions opts_default() { return TransferOptions{}; }

} // namespace

// ------------------------------ 单文件：下载 ------------------------------

TEST_CASE(transfer_download_progress_and_content) {
    Fix fix;
    FakeChannel ch;
    const std::string data = makePatternData(1024 * 1024);  // 1 MB
    ch.files["/remote/big"] = data;

    std::vector<std::pair<std::uint64_t, std::uint64_t>> progressCalls;
    TransferOptions opts;
    opts.chunkBytes = 256 * 1024;
    opts.onProgress = [&](std::uint64_t t, std::uint64_t total) {
        progressCalls.emplace_back(t, total);
    };

    const std::string local = (kTmpBase / "test-dl-progress.bin").string();
    const TransferResult r = downloadFile(*fix.ctx, ch, "/remote/big", local, opts);

    TH_CHECK(r.ok);
    TH_CHECK(!r.cancelled);
    TH_CHECK_EQ(r.bytesTransferred, 1024u * 1024u);
    TH_CHECK_EQ(r.filesDone, 1u);
    TH_CHECK_EQ(readLocalFile(local), data);
    TH_CHECK_EQ(ch.readCalls, 5);               // 4 × 256KB 数据块 + 1 次 EOF 探测读
    TH_CHECK_EQ(ch.maxReadCount, 256u * 1024u); // 块大小上限 respected
    TH_CHECK(!progressCalls.empty());
    TH_CHECK_EQ(progressCalls.back().first, 1024u * 1024u);
    TH_CHECK_EQ(progressCalls.back().second, 1024u * 1024u);
    std::filesystem::remove(local);
}

TEST_CASE(transfer_download_zero_byte_file) {
    Fix fix;
    FakeChannel ch;
    ch.files["/remote/empty"] = "";
    const std::string local = (kTmpBase / "test-dl-empty.bin").string();

    std::uint64_t lastTotal = 999;
    TransferOptions opts;
    opts.onProgress = [&](std::uint64_t, std::uint64_t total) { lastTotal = total; };

    const TransferResult r = downloadFile(*fix.ctx, ch, "/remote/empty", local, opts);
    TH_CHECK(r.ok);
    TH_CHECK_EQ(r.bytesTransferred, 0u);
    TH_CHECK_EQ(lastTotal, 0u);  // 终态回调覆盖 0 字节场景
    TH_CHECK(std::filesystem::exists(local));
    std::filesystem::remove(local);
}

TEST_CASE(transfer_download_read_error_cleans_partial) {
    Fix fix;
    FakeChannel ch;
    ch.files["/remote/big"] = makePatternData(1024 * 1024);
    ch.failReadAtCall = 2;  // 第 3 次读失败

    const std::string local = (kTmpBase / "test-dl-fail.bin").string();
    const TransferResult r = downloadFile(*fix.ctx, ch, "/remote/big", local, opts_default());
    TH_CHECK(!r.ok);
    TH_CHECK(!r.cancelled);
    TH_CHECK(!r.errorText.empty());
    TH_CHECK(!std::filesystem::exists(local));  // 半成品已清理
}

// ------------------------------ 单文件：上传 ------------------------------

TEST_CASE(transfer_upload_chunk_boundaries) {
    Fix fix;
    FakeChannel ch;
    const std::string data = makePatternData(700 * 1024);  // 256+256+188
    const std::string local = (kTmpBase / "test-ul-boundary.bin").string();
    writeLocalFile(local, data);

    std::vector<std::pair<std::uint64_t, std::uint64_t>> progressCalls;
    TransferOptions opts;
    opts.chunkBytes = 256 * 1024;
    opts.onProgress = [&](std::uint64_t t, std::uint64_t total) {
        progressCalls.emplace_back(t, total);
    };

    const TransferResult r = uploadFile(*fix.ctx, ch, local, "/remote/up.bin", opts);
    TH_CHECK(r.ok);
    TH_CHECK_EQ(r.bytesTransferred, 700u * 1024u);
    TH_CHECK_EQ(ch.writeCalls, 3);               // 3 块（末块 188KB）
    TH_CHECK_EQ(ch.maxWriteCount, 256u * 1024u);
    TH_CHECK_EQ(ch.files["/remote/up.bin"], data);  // 字节一致
    TH_CHECK(!progressCalls.empty());
    TH_CHECK_EQ(progressCalls.back().second, 700u * 1024u);
    std::filesystem::remove(local);
}

// ------------------------------ 取消 ------------------------------

TEST_CASE(transfer_cancel_midway) {
    Fix fix;
    FakeChannel ch;
    ch.files["/remote/big"] = makePatternData(1024 * 1024);

    std::atomic_bool cancel{false};
    TransferOptions opts;
    opts.chunkBytes = 256 * 1024;
    opts.cancel = &cancel;
    int callIndex = 0;
    opts.onProgress = [&](std::uint64_t, std::uint64_t) {
        if (++callIndex == 2) {
            cancel.store(true);  // 第 2 块完成后请求取消
        }
    };

    const std::string local = (kTmpBase / "test-dl-cancel.bin").string();
    const TransferResult r = downloadFile(*fix.ctx, ch, "/remote/big", local, opts);
    TH_CHECK(r.cancelled);
    TH_CHECK(!r.ok);
    TH_CHECK_EQ(r.bytesTransferred, 512u * 1024u);  // 恰 2 块
    TH_CHECK(!std::filesystem::exists(local));       // 本地半成品已删除
}

// ------------------------------ 目录递归 ------------------------------

TEST_CASE(transfer_directory_download_walk_and_symlink_redline) {
    Fix fix;
    FakeChannel ch;
    ch.files["/root/a.txt"] = makePatternData(300 * 1024);
    ch.files["/root/b.txt"] = makePatternData(100 * 1024);
    ch.files["/root/sub/c.txt"] = makePatternData(50 * 1024);

    std::map<std::string, std::vector<RemoteFileEntry>> listing;
    listing["/root"] = {
        makeEntry("sub", SSH_FILEXFER_TYPE_DIRECTORY, 0),
        makeEntry("link", SSH_FILEXFER_TYPE_SYMLINK, 0),  // 红线：跳过不进入
        makeEntry("a.txt", SSH_FILEXFER_TYPE_REGULAR, 300 * 1024),
        makeEntry("b.txt", SSH_FILEXFER_TYPE_REGULAR, 100 * 1024),
    };
    listing["/root/sub"] = {makeEntry("c.txt", SSH_FILEXFER_TYPE_REGULAR, 50 * 1024)};

    DirectoryTransferOps ops;
    ops.listDir = [&](const std::string& path, std::string& err) {
        err.clear();
        const auto it = listing.find(path);
        return it == listing.end() ? std::vector<RemoteFileEntry>{} : it->second;
    };

    const std::string localRoot = (kTmpBase / "test-dl-tree").string();
    std::filesystem::remove_all(localRoot);
    const TransferResult r =
        downloadDirectory(*fix.ctx, ch, ops, "/root", localRoot, opts_default());

    TH_CHECK(r.ok);
    TH_CHECK_EQ(r.filesDone, 3u);
    TH_CHECK_EQ(r.dirsCreated, 1u);
    TH_CHECK_EQ(r.skippedNames.size(), 1u);
    TH_CHECK_EQ(r.skippedNames[0], std::string("link"));
    TH_CHECK_EQ(r.bytesTransferred, 450u * 1024u);
    TH_CHECK_EQ(readLocalFile((std::filesystem::path(localRoot) / "a.txt").string()),
                ch.files["/root/a.txt"]);
    TH_CHECK_EQ(readLocalFile((std::filesystem::path(localRoot) / "sub" / "c.txt").string()),
                ch.files["/root/sub/c.txt"]);
    std::filesystem::remove_all(localRoot);
}

TEST_CASE(transfer_directory_upload_walk) {
    Fix fix;
    FakeChannel ch;
    const std::string localRoot = (kTmpBase / "test-ul-tree").string();
    std::filesystem::remove_all(localRoot);
    std::filesystem::create_directories(std::filesystem::path(localRoot) / "sub");
    writeLocalFile((std::filesystem::path(localRoot) / "f1.txt").string(), "hello-f1");
    writeLocalFile((std::filesystem::path(localRoot) / "sub" / "f2.txt").string(), "hello-f2");

    std::vector<std::string> madeDirs;
    DirectoryTransferOps ops;
    // 上传遍历走本地目录树（filesystem）——listDir 接缝不使用（文档化）
    ops.makeRemoteDir = [&](const std::string& path, std::string&) {
        madeDirs.push_back(path);
        return true;
    };

    const TransferResult r =
        uploadDirectory(*fix.ctx, ch, ops, localRoot, "/up", opts_default());

    TH_CHECK(r.ok);
    TH_CHECK_EQ(r.filesDone, 2u);
    TH_CHECK_EQ(r.dirsCreated, 1u);  // sub（根 /up 在 uploadDirectory 入口预创建，不计）
    TH_CHECK(ch.files.count("/up/f1.txt") == 1);
    TH_CHECK_EQ(ch.files["/up/f1.txt"], std::string("hello-f1"));
    TH_CHECK_EQ(ch.files["/up/sub/f2.txt"], std::string("hello-f2"));
    TH_CHECK(std::find(madeDirs.begin(), madeDirs.end(), std::string("/up/sub")) !=
             madeDirs.end());  // 远程子目录已创建
    std::filesystem::remove_all(localRoot);
}

TEST_CASE(transfer_directory_depth_limit) {
    Fix fix;
    FakeChannel ch;
    // 合成 70 级目录链（> 64 上限）。注意：遍历按 joinRemotePath 生成完整路径
    // （/chain/0/1/...），listDir 罐装键必须是完整路径（首版用 /d1 平铺键 →
    // 查询 /d0/d1 未命中 → 遍历空结束——测试自身缺陷已修正）。
    std::map<std::string, std::vector<RemoteFileEntry>> listing;
    std::string cur = "/chain";
    listing[cur].push_back(makeEntry("0", SSH_FILEXFER_TYPE_DIRECTORY, 0));
    for (int i = 0; i < 70; ++i) {
        cur += "/" + std::to_string(i);
        listing[cur].push_back(makeEntry(std::to_string(i + 1), SSH_FILEXFER_TYPE_DIRECTORY, 0));
    }
    DirectoryTransferOps ops;
    ops.listDir = [&](const std::string& path, std::string& err) {
        err.clear();
        const auto it = listing.find(path);
        return it == listing.end() ? std::vector<RemoteFileEntry>{} : it->second;
    };
    // MAX_PATH 稳健性：本用例合成 70 级远程目录链，下载遍历会建 65 级本地目录树
    // （深度上限 64）。在较长 CWD（如 ctest 的 build\tests）下最深路径逼近 260 上限，
    // create_directories 会先于触达深度上限以 "create local directory failed" 失败 →
    // 断言错过 "depth"。Windows 下加 \\?\ 长路径前缀绕过上限（MSVC std::filesystem
    // 原样透传 Win32 宽字符 API；POSIX 无此限制）。
    std::string localRoot = (kTmpBase / "test-dl-deep").string();
#ifdef _WIN32
    localRoot = std::string("\\\\?\\") + localRoot;
#endif
    std::filesystem::remove_all(localRoot);
    const TransferResult r =
        downloadDirectory(*fix.ctx, ch, ops, "/chain", localRoot, opts_default());
    TH_CHECK(!r.ok);
    TH_CHECK(r.errorText.find("depth") != std::string::npos);
    std::filesystem::remove_all(localRoot);
}

// ------------------------------ 中文本地路径（UTF-8）回归 ------------------------------
// 实机缺陷回归：MSVC 窄字符串接口按本地代码页（GBK）解码 → 中文路径传输失败
// （"local file stat failed: .../项目研究报告.md"）。传输层本地路径一律经
// utf8ToFsPath（char8_t 区间构造，UTF-8 解码）。

TEST_CASE(transfer_chinese_local_path_roundtrip) {
    Fix fix;
    FakeChannel ch;

    // 本地中文路径（UTF-8 窄串，与 UI 层 QString::toStdString 口径一致）
    const std::string baseDir = (kTmpBase / "test-zh-single").string();
    std::filesystem::remove_all(zhPath(baseDir));
    std::filesystem::create_directories(zhPath(baseDir + "/测试目录"));
    const std::string content = "中文内容-UTF8-报告-0123456789";
    writeLocalFileUtf8(baseDir + "/测试目录/项目研究报告.md", content);

    // 上传：中文本地路径 → 远程（回归 file_size/ifstream 窄串 GBK 解码）
    const TransferResult up =
        uploadFile(*fix.ctx, ch, baseDir + "/测试目录/项目研究报告.md",
                   "/remote/项目研究报告.md", opts_default());
    TH_CHECK(up.ok);
    TH_CHECK_EQ(up.bytesTransferred, content.size());
    TH_CHECK_EQ(ch.files["/remote/项目研究报告.md"], content);

    // 下载：远程 → 另一中文本地路径（回归 ofstream/remove 窄串）
    std::filesystem::create_directories(zhPath(baseDir + "/下载目录"));
    const TransferResult down = downloadFile(
        *fix.ctx, ch, "/remote/项目研究报告.md", baseDir + "/下载目录/副本报告.md",
        opts_default());
    TH_CHECK(down.ok);
    TH_CHECK_EQ(readLocalFileUtf8(baseDir + "/下载目录/副本报告.md"), content);

    std::filesystem::remove_all(zhPath(baseDir));
}

TEST_CASE(transfer_chinese_directory_roundtrip) {
    Fix fix;
    FakeChannel ch;

    // 本地中文目录树：测试目录/报告.md + 测试目录/子目录/数据.txt
    const std::string baseDir = (kTmpBase / "test-zh-dir").string();
    std::filesystem::remove_all(zhPath(baseDir));
    std::filesystem::create_directories(zhPath(baseDir + "/测试目录/子目录"));
    writeLocalFileUtf8(baseDir + "/测试目录/报告.md", "dir-report-content");
    writeLocalFileUtf8(baseDir + "/测试目录/子目录/数据.txt", "sub-data-content");

    // 目录上传：回归 directory_iterator/filename().string() 窄串（GBK）→
    // 远程路径乱码 / 本地文件找不到
    DirectoryTransferOps opsUp;
    std::vector<std::string> madeDirs;
    opsUp.makeRemoteDir = [&](const std::string& path, std::string&) {
        madeDirs.push_back(path);
        return true;
    };
    const TransferResult up =
        uploadDirectory(*fix.ctx, ch, opsUp, baseDir + "/测试目录", "/zhup", opts_default());
    TH_CHECK(up.ok);
    TH_CHECK_EQ(up.filesDone, 2u);
    TH_CHECK(ch.files.count("/zhup/报告.md") == 1);
    TH_CHECK_EQ(ch.files["/zhup/报告.md"], std::string("dir-report-content"));
    TH_CHECK(ch.files.count("/zhup/子目录/数据.txt") == 1);
    TH_CHECK_EQ(ch.files["/zhup/子目录/数据.txt"], std::string("sub-data-content"));
    TH_CHECK(std::find(madeDirs.begin(), madeDirs.end(), std::string("/zhup/子目录")) !=
             madeDirs.end());

    // 目录下载：回另一中文本地目录（回归 create_directories/localChildPath 窄串）
    std::map<std::string, std::vector<RemoteFileEntry>> listing;
    listing["/zhup"] = {makeEntry("报告.md", SSH_FILEXFER_TYPE_REGULAR, 18),
                        makeEntry("子目录", SSH_FILEXFER_TYPE_DIRECTORY, 0)};
    listing["/zhup/子目录"] = {makeEntry("数据.txt", SSH_FILEXFER_TYPE_REGULAR, 16)};
    DirectoryTransferOps opsDown;
    opsDown.listDir = [&](const std::string& path, std::string& err) {
        err.clear();
        const auto it = listing.find(path);
        return it == listing.end() ? std::vector<RemoteFileEntry>{} : it->second;
    };
    const std::string dst = baseDir + "/中文下载目录";
    const TransferResult down =
        downloadDirectory(*fix.ctx, ch, opsDown, "/zhup", dst, opts_default());
    TH_CHECK(down.ok);
    TH_CHECK_EQ(down.filesDone, 2u);
    TH_CHECK_EQ(readLocalFileUtf8(dst + "/报告.md"), std::string("dir-report-content"));
    TH_CHECK_EQ(readLocalFileUtf8(dst + "/子目录/数据.txt"), std::string("sub-data-content"));

    std::filesystem::remove_all(zhPath(baseDir));
}
