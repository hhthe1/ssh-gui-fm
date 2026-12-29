#include "core/sftp/transfer.hpp"

#include <libssh/sftp.h>

#include <fcntl.h>

#include <algorithm>
#include <cerrno>
#include <filesystem>
#include <fstream>
#include <string_view>
#include <system_error>
#include <utility>

namespace sshfm::core::sftp {

namespace {

/// 块大小钳制：>=1（opts.chunkBytes 异常值防护；建议 256KB~1MB）。
std::size_t clampChunk(std::uint64_t chunkBytes) {
    return static_cast<std::size_t>(std::max<std::uint64_t>(1, chunkBytes));
}

/// 把「bool(std::string& err)」型 sftp 调用包裹进 runBlocking 短事务。
template <typename Fn>
ssh::TaskStatus runSftpBool(ssh::SessionContext& ctx, Fn&& fn) {
    std::string err;
    return ctx.runBlocking([&] {
        if (fn(err)) {
            return ssh::TaskStatus::success();
        }
        return ssh::TaskStatus::error(0, err);
    });
}

/// UTF-8 std::string → std::filesystem::path：经 char8_t 区间构造，保证按 UTF-8 解码。
/// MSVC 的窄字符串接口（path 窄构造 / ofstream / ifstream / filesystem 查询）按本地
/// 代码页（GBK）解码——中文路径会被误解码而找不到（实机实证："local file stat
/// failed: .../项目研究报告.md"）。本文件内所有本地路径探测/创建/读写必须经此函数
/// （或其 path 重载），禁止直接向 std::filesystem / std::fstream 传窄 std::string。
std::filesystem::path utf8ToFsPath(std::string_view utf8) {
    const char8_t* b = reinterpret_cast<const char8_t*>(utf8.data());
    return std::filesystem::path(b, b + utf8.size());
}

/// path → UTF-8 std::string：path::u8string() 返回 char8_t 串（std::u8string，
/// 并非 UTF-8 窄串）——字节 reinterpret 为 char 即得 UTF-8（与本文件 std::string
/// 的 UTF-8 约定一致）。禁止用 path::string()（Windows 回转 ANSI/GBK 窄串）。
std::string fsPathToUtf8(const std::filesystem::path& p) {
    const std::u8string u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

/// 翻译 C 运行时 errno（std::fstream 打开失败后立即捕获）。
/// Windows 下必须使用 std::generic_category() 而非 std::system_category()：
/// 后者按 Win32 错误码表解读 errno（例如 CRT EACCES=13 会被误翻为
/// ERROR_INVALID_DATA "The data is invalid."）。
std::string formatOpenErrno(int err) {
    if (err == 0) {
        return "unknown error";
    }
    return "errno=" + std::to_string(err) + ": " + std::generic_category().message(err);
}

/// 本地路径子项（原始字节名 → path）。非法 UTF-8 名在 Windows 宽路径下无法表示——
/// filesystem_error 由调用方逐条捕获记错（Phase 1 文档化限制）。
std::filesystem::path localChildPath(const std::string& parent, const std::string& rawName) {
    return utf8ToFsPath(parent) / utf8ToFsPath(rawName);
}

} // namespace

// ============================ SftpDataChannel ============================

SftpDataChannel::SftpDataChannel(SftpClient& client) noexcept : client_(&client) {}

bool SftpDataChannel::openRead(const std::string& remotePath, std::string& errorText) {
    file_.reset();  // 单文件句柄语义：open 前必无残留
    // sftp_open 接受 open() 的 O_* 标志（libssh 内部转换为 SSH_FXF_*）——直接传
    // SSH_FXF_READ(0x1) 在 Windows 下会被误读为 O_WRONLY（只写打开）。
    sftp_file f = sftp_open(client_->get(), remotePath.c_str(), O_RDONLY, 0);
    if (f == nullptr) {
        errorText =
            "sftp_open(read) " + remotePath + " failed: " + sftpErrorText(client_->get());
        return false;
    }
    file_ = SftpFileGuard(f);
    return true;
}

bool SftpDataChannel::openWrite(const std::string& remotePath, std::uint32_t mode,
                                std::string& errorText) {
    file_.reset();
    // 同 openRead：必须用 O_* 标志。传 SSH_FXF_WRITE|CREAT|TRUNC(0xE) 会被 libssh
    // 误读为 O_RDWR 且丢失 O_CREAT → 对不存在的文件以"打开已有"语义 open →
    // SSH_FX_NO_SUCH_FILE（真实 sshd 首跑实证；FakeChannel 单测不可见此缺陷）。
    sftp_file f = sftp_open(client_->get(), remotePath.c_str(),
                            O_WRONLY | O_CREAT | O_TRUNC,
                            static_cast<mode_t>(mode & 07777u));
    if (f == nullptr) {
        errorText =
            "sftp_open(write) " + remotePath + " failed: " + sftpErrorText(client_->get());
        return false;
    }
    file_ = SftpFileGuard(f);
    return true;
}

std::int64_t SftpDataChannel::readChunk(void* buf, std::size_t count, std::string& errorText) {
    const ssize_t n = sftp_read(file_.get(), buf, count);
    if (n < 0) {
        errorText = "sftp_read failed: " + sftpErrorText(client_->get());
    }
    return static_cast<std::int64_t>(n);
}

std::int64_t SftpDataChannel::writeChunk(const void* buf, std::size_t count,
                                         std::string& errorText) {
    // sftp_write 允许短写（单次 WRITE 服务器实际落盘字节数由服务端决定，可小于
    // 请求值）——循环补写直至全部写出或出错。调用方 uploadFile 以「未写满 = 短写
    // 失败」判定，故本函数要么写满 count 返回 count，要么出错返回 -1。
    const char* p = static_cast<const char*>(buf);
    std::size_t remaining = count;
    while (remaining > 0) {
        const ssize_t n = sftp_write(file_.get(), p, remaining);
        if (n < 0) {
            errorText = "sftp_write failed: " + sftpErrorText(client_->get());
            return -1;
        }
        if (n == 0) {
            errorText = "sftp_write wrote nothing";
            return -1;
        }
        p += n;
        remaining -= static_cast<std::size_t>(n);
    }
    return static_cast<std::int64_t>(count);
}

bool SftpDataChannel::closeChannel(std::string& errorText) {
    if (!file_) {
        return true;  // 幂等
    }
    const int rc = sftp_close(file_.get());
    (void)file_.release();  // 摘出句柄防 SftpFileGuard 析构/reset 二次 sftp_close（双重释放）
    if (rc != SSH_OK) {
        errorText = "sftp_close failed: " + sftpErrorText(client_->get());
        return false;
    }
    return true;
}

std::uint64_t SftpDataChannel::remoteSize(const std::string& remotePath,
                                          std::string& errorText) {
    RemoteFileEntry entry;
    if (!client_->lstat(remotePath, entry, errorText)) {
        return 0;
    }
    return entry.isDirectory() ? 0 : entry.size;
}

// ============================ 单文件传输 ============================

TransferResult downloadFile(ssh::SessionContext& ctx, IFileChannel& remote,
                            const std::string& remotePath, const std::string& localPath,
                            const TransferOptions& opts) {
    TransferResult result;
    const std::size_t chunk = clampChunk(opts.chunkBytes);

    // ---- total：远程尺寸（lstat 亦为 sftp 操作 → 事务内；失败非致命，total=0）----
    std::uint64_t total = 0;
    {
        std::string sizeErr;
        (void)ctx.runBlocking([&] {
            total = remote.remoteSize(remotePath, sizeErr);
            return ssh::TaskStatus::success();
        });
    }

    // ---- 本地输出流 ----
    errno = 0;
    std::ofstream out(utf8ToFsPath(localPath), std::ios::binary | std::ios::trunc);
    if (!out) {
        const int openErrno = errno;
        result.errorText = "cannot open local file for writing: " + localPath + " (" +
                           formatOpenErrno(openErrno) + ")";
        return result;
    }

    // ---- 远程只读打开（短事务）----
    const ssh::TaskStatus stOpen =
        runSftpBool(ctx, [&](std::string& e) { return remote.openRead(remotePath, e); });
    if (!stOpen.ok()) {
        out.close();
        std::error_code ec;
        std::filesystem::remove(utf8ToFsPath(localPath), ec);  // 清理可能的空文件
        result.errorText = stOpen.message;
        return result;
    }

    // ---- 分块循环：每块 = runBlocking 短事务；块间 yield（dopoll + Control burst）----
    std::vector<char> buf(chunk);
    std::uint64_t transferred = 0;
    bool eof = false;
    while (!eof) {
        if (opts.cancel != nullptr && opts.cancel->load(std::memory_order_acquire)) {
            (void)runSftpBool(ctx, [&](std::string& e) { return remote.closeChannel(e); });
            out.close();
            std::error_code ec;
            std::filesystem::remove(utf8ToFsPath(localPath), ec);  // 删除本地半成品（文档化行为）
            result.cancelled = true;
            result.bytesTransferred = transferred;
            return result;
        }
        std::int64_t n = -1;
        std::string chunkErr;
        const ssh::TaskStatus st = ctx.runBlocking([&] {
            n = remote.readChunk(buf.data(), buf.size(), chunkErr);
            return n < 0 ? ssh::TaskStatus::error(0, chunkErr) : ssh::TaskStatus::success();
        });
        if (!st.ok()) {
            (void)runSftpBool(ctx, [&](std::string& e) { return remote.closeChannel(e); });
            out.close();
            std::error_code ec;
            std::filesystem::remove(utf8ToFsPath(localPath), ec);
            result.errorText = st.message;
            return result;
        }
        if (n == 0) {
            eof = true;
            break;
        }
        out.write(buf.data(), static_cast<std::streamsize>(n));
        if (!out) {
            (void)runSftpBool(ctx, [&](std::string& e) { return remote.closeChannel(e); });
            result.errorText = "local write failed: " + localPath;
            return result;  // ofstream 析构自动关闭
        }
        transferred += static_cast<std::uint64_t>(n);
        if (opts.onProgress) {
            opts.onProgress(transferred, total);
        }
        ctx.yieldToEventLoop();  // 块间让出：Control 任务（刷新/改名/删除）可插队
    }

    // ---- 收尾 ----
    const ssh::TaskStatus stClose =
        runSftpBool(ctx, [&](std::string& e) { return remote.closeChannel(e); });
    out.close();
    if (!out) {
        result.errorText = "local flush failed: " + localPath;
        return result;
    }
    if (!stClose.ok()) {
        result.errorText = stClose.message;
        return result;
    }
    if (opts.onProgress) {
        opts.onProgress(transferred, total);  // 终态回调（覆盖 0 字节文件场景）
    }
    result.ok = true;
    result.bytesTransferred = transferred;
    result.filesDone = 1;
    return result;
}

TransferResult uploadFile(ssh::SessionContext& ctx, IFileChannel& remote,
                          const std::string& localPath, const std::string& remotePath,
                          const TransferOptions& opts) {
    TransferResult result;
    const std::size_t chunk = clampChunk(opts.chunkBytes);

    // ---- total：本地文件尺寸 ----
    std::uint64_t total = 0;
    {
        std::error_code ec;
        const auto sz = std::filesystem::file_size(utf8ToFsPath(localPath), ec);
        if (ec) {
            result.errorText =
                "local file stat failed: " + localPath + " (" + ec.message() + ")";
            return result;
        }
        total = static_cast<std::uint64_t>(sz);
    }

    errno = 0;
    std::ifstream in(utf8ToFsPath(localPath), std::ios::binary);
    if (!in) {
        const int openErrno = errno;
        result.errorText = "cannot open local file for reading: " + localPath + " (" +
                           formatOpenErrno(openErrno) + ")";
        return result;
    }

    // ---- 远程写打开（WRITE|CREAT|TRUNC；短事务）----
    const ssh::TaskStatus stOpen = runSftpBool(
        ctx, [&](std::string& e) { return remote.openWrite(remotePath, opts.remoteFileMode, e); });
    if (!stOpen.ok()) {
        result.errorText = stOpen.message;
        return result;
    }

    // ---- 分块循环 ----
    std::vector<char> buf(chunk);
    std::uint64_t transferred = 0;
    bool eof = false;
    while (!eof) {
        if (opts.cancel != nullptr && opts.cancel->load(std::memory_order_acquire)) {
            (void)runSftpBool(ctx, [&](std::string& e) { return remote.closeChannel(e); });
            result.cancelled = true;  // 远程半成品保留（文档化行为）
            result.bytesTransferred = transferred;
            return result;
        }
        in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
        const std::streamsize gcount = in.gcount();
        if (gcount <= 0) {
            if (in.eof()) {
                eof = true;
                break;
            }
            // 读错误（非 EOF）：不可按 EOF 静默截断上传
            (void)runSftpBool(ctx, [&](std::string& e) { return remote.closeChannel(e); });
            result.errorText = "local read failed: " + localPath;
            return result;
        }
        std::int64_t written = -1;
        std::string chunkErr;
        const ssh::TaskStatus st = ctx.runBlocking([&] {
            written = remote.writeChunk(buf.data(), static_cast<std::size_t>(gcount), chunkErr);
            return (written < 0 ||
                    static_cast<std::uint64_t>(written) != static_cast<std::uint64_t>(gcount))
                       ? ssh::TaskStatus::error(0, chunkErr.empty() ? "short write" : chunkErr)
                       : ssh::TaskStatus::success();
        });
        if (!st.ok()) {
            (void)runSftpBool(ctx, [&](std::string& e) { return remote.closeChannel(e); });
            result.errorText = st.message;
            return result;
        }
        transferred += static_cast<std::uint64_t>(gcount);
        if (opts.onProgress) {
            opts.onProgress(transferred, total);
        }
        ctx.yieldToEventLoop();
    }

    const ssh::TaskStatus stClose =
        runSftpBool(ctx, [&](std::string& e) { return remote.closeChannel(e); });
    if (!stClose.ok()) {
        result.errorText = stClose.message;
        return result;
    }
    if (opts.onProgress) {
        opts.onProgress(transferred, total);
    }
    result.ok = true;
    result.bytesTransferred = transferred;
    result.filesDone = 1;
    return result;
}

// ============================ 目录递归 ============================

namespace {

struct WalkState {
    ssh::SessionContext* ctx = nullptr;
    IFileChannel* remote = nullptr;
    const DirectoryTransferOps* ops = nullptr;
    const TransferOptions* opts = nullptr;
    TransferResult* agg = nullptr;
    bool cancelled = false;
};

/// 下载遍历：列**远程**源目录（listDir 接缝，事务包裹）→ 本地建目录 + downloadFile。
bool walkDirectoryDownload(WalkState& w, const std::string& remoteDir,
                           const std::string& localDir, int depth) {
    if (depth > kTransferMaxDepth) {
        w.agg->errorText = "directory depth limit (" + std::to_string(kTransferMaxDepth) +
                           ") exceeded at: " + remoteDir;
        return false;
    }
    if (w.cancelled) {
        return false;
    }

    // ---- 列目录（裸 sftp → 事务包裹）----
    std::vector<RemoteFileEntry> entries;
    {
        std::string err;
        const ssh::TaskStatus st = w.ctx->runBlocking([&] {
            entries = w.ops->listDir(remoteDir, err);
            return err.empty() ? ssh::TaskStatus::success()
                               : ssh::TaskStatus::error(0, err);
        });
        if (!st.ok()) {
            w.agg->errorText = "listDir " + remoteDir + " failed: " + st.message;
            return false;
        }
    }

    for (const RemoteFileEntry& e : entries) {
        if (w.cancelled) {
            return false;
        }
        // 软链接红线（T1.3 §3.2-4 复用）：一律跳过，严禁递归进入目标
        if (e.isSymlink()) {
            w.agg->skippedNames.push_back(e.rawName);
            continue;
        }
        const std::string remoteChild = joinRemotePath(remoteDir, e.rawName);

        if (e.isDirectory()) {
            std::error_code ec;
            std::filesystem::create_directories(localChildPath(localDir, e.rawName), ec);
            if (ec) {
                w.agg->errorText = "create local directory failed: " +
                                   fsPathToUtf8(localChildPath(localDir, e.rawName)) + " (" +
                                   ec.message() + ")";
                return false;
            }
            w.agg->dirsCreated++;

            if (!walkDirectoryDownload(w, remoteChild,
                                       fsPathToUtf8(localChildPath(localDir, e.rawName)),
                                       depth + 1)) {
                return false;
            }
        } else {
            // 文件传输（每文件一次通道事务序列；进度回调按文件粒度——UI 层聚合）
            TransferResult fr = downloadFile(*w.ctx, *w.remote, remoteChild,
                                             fsPathToUtf8(localChildPath(localDir, e.rawName)),
                                             *w.opts);
            if (fr.cancelled) {
                w.cancelled = true;
                return false;
            }
            if (!fr.ok) {
                w.agg->errorText = fr.errorText;
                return false;  // fail-fast（Phase 1 策略，文档化）
            }
            w.agg->bytesTransferred += fr.bytesTransferred;
            w.agg->filesDone++;
            w.ctx->yieldToEventLoop();  // 文件间让出（Control 可插队）
        }
    }
    return true;
}

/// 上传遍历：走**本地**目录树（数据源；远程目标目录尚不存在，不可列）→
/// 远程 mkdirAll + uploadFile。软链接（filesystem::is_symlink，lstat 语义）与
/// 非常规文件一律跳过记名（红线复用）。
bool walkDirectoryUpload(WalkState& w, const std::string& remoteDir,
                         const std::string& localDir, int depth) {
    if (depth > kTransferMaxDepth) {
        w.agg->errorText = "directory depth limit (" + std::to_string(kTransferMaxDepth) +
                           ") exceeded at: " + localDir;
        return false;
    }
    if (w.cancelled) {
        return false;
    }

    std::vector<std::filesystem::directory_entry> children;
    {
        std::error_code ec;
        for (const auto& it :
             std::filesystem::directory_iterator(utf8ToFsPath(localDir), ec)) {
            children.push_back(it);
        }
        if (ec) {
            w.agg->errorText =
                "list local directory failed: " + localDir + " (" + ec.message() + ")";
            return false;
        }
    }
    std::sort(children.begin(), children.end());  // 确定性顺序（跨平台一致）

    for (const auto& it : children) {
        if (w.cancelled) {
            return false;
        }
        const std::string name = fsPathToUtf8(it.path().filename());  // UTF-8：远程路径/跳过记名
        // 软链接红线：lstat 语义跳过（含目录软链接——严禁进入目标）
        std::error_code symEc;
        if (std::filesystem::is_symlink(it.path(), symEc)) {
            w.agg->skippedNames.push_back(name);
            continue;
        }
        const std::string remoteChild = joinRemotePath(remoteDir, name);

        if (it.is_directory()) {
            std::string err;
            const ssh::TaskStatus st = w.ctx->runBlocking([&] {
                return w.ops->makeRemoteDir(remoteChild, err) ? ssh::TaskStatus::success()
                                                              : ssh::TaskStatus::error(0, err);
            });
            if (!st.ok()) {
                w.agg->errorText =
                    "create remote directory " + remoteChild + " failed: " + st.message;
                return false;
            }
            w.agg->dirsCreated++;
            if (!walkDirectoryUpload(w, remoteChild, fsPathToUtf8(it.path()), depth + 1)) {
                return false;
            }
        } else if (it.is_regular_file()) {
            TransferResult fr =
                uploadFile(*w.ctx, *w.remote, fsPathToUtf8(it.path()), remoteChild, *w.opts);
            if (fr.cancelled) {
                w.cancelled = true;
                return false;
            }
            if (!fr.ok) {
                w.agg->errorText = fr.errorText;
                return false;  // fail-fast
            }
            w.agg->bytesTransferred += fr.bytesTransferred;
            w.agg->filesDone++;
            w.ctx->yieldToEventLoop();
        } else {
            // 非常规文件（fifo/socket/device）：跳过记名
            w.agg->skippedNames.push_back(name);
        }
    }
    return true;
}

} // namespace

TransferResult downloadDirectory(ssh::SessionContext& ctx, IFileChannel& remote,
                                 const DirectoryTransferOps& ops, const std::string& remoteDir,
                                 const std::string& localDir, const TransferOptions& opts) {
    TransferResult result;
    // 本地根目录（已存在则幂等）
    {
        std::error_code ec;
        std::filesystem::create_directories(utf8ToFsPath(localDir), ec);
        if (ec) {
            result.errorText =
                "create local root directory failed: " + localDir + " (" + ec.message() + ")";
            return result;
        }
    }
    WalkState w{&ctx, &remote, &ops, &opts, &result, false};
    const bool ok = walkDirectoryDownload(w, remoteDir, localDir, 0);
    result.cancelled = w.cancelled;
    if (ok) {
        result.ok = true;
    } else if (!w.cancelled && result.errorText.empty()) {
        result.errorText = "directory transfer aborted";
    }
    return result;
}

TransferResult uploadDirectory(ssh::SessionContext& ctx, IFileChannel& remote,
                               const DirectoryTransferOps& ops, const std::string& localDir,
                               const std::string& remoteDir, const TransferOptions& opts) {
    TransferResult result;
    // 远程根目录（mkdirAll 语义：已存在为目录 → 跳过）
    {
        std::string err;
        const ssh::TaskStatus st = ctx.runBlocking([&] {
            return ops.makeRemoteDir(remoteDir, err) ? ssh::TaskStatus::success()
                                                     : ssh::TaskStatus::error(0, err);
        });
        if (!st.ok()) {
            result.errorText = "create remote root directory failed: " + st.message;
            return result;
        }
    }
    WalkState w{&ctx, &remote, &ops, &opts, &result, false};
    const bool ok = walkDirectoryUpload(w, remoteDir, localDir, 0);
    result.cancelled = w.cancelled;
    if (ok) {
        result.ok = true;
    } else if (!w.cancelled && result.errorText.empty()) {
        result.errorText = "directory transfer aborted";
    }
    return result;
}

} // namespace sshfm::core::sftp
