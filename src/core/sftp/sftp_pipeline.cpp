#include "core/sftp/sftp_pipeline.hpp"

#include <libssh/sftp.h>

#include <fcntl.h>

#include <algorithm>
#include <cerrno>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <string_view>
#include <system_error>
#include <utility>

namespace sshfm::core::sftp {

namespace {

std::filesystem::path utf8ToFsPath(std::string_view utf8) {
    const char8_t* b = reinterpret_cast<const char8_t*>(utf8.data());
    return std::filesystem::path(b, b + utf8.size());
}

std::string fsPathToUtf8(const std::filesystem::path& p) {
    const std::u8string u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

std::filesystem::path localChildPath(const std::string& parent, const std::string& rawName) {
    return utf8ToFsPath(parent) / utf8ToFsPath(rawName);
}

std::string formatOpenErrno(int err) {
    if (err == 0) {
        return "unknown error";
    }
    return "errno=" + std::to_string(err) + ": " + std::generic_category().message(err);
}

std::size_t clampWindow(std::size_t windowSize) {
    return std::clamp<std::size_t>(windowSize, 1, 64);
}

std::size_t clampChunkSize(std::uint64_t desired, std::uint64_t minB, std::uint64_t maxB,
                           std::uint64_t serverCap) {
    const std::uint64_t lo = std::max<std::uint64_t>(1, minB);
    std::uint64_t hi = std::max<std::uint64_t>(lo, maxB);
    if (serverCap > 0) {
        hi = std::min<std::uint64_t>(hi, serverCap);
    }
    const std::uint64_t loEff = std::min<std::uint64_t>(lo, hi);
    return static_cast<std::size_t>(std::clamp<std::uint64_t>(desired, loEff, hi));
}

TransferOptions toSyncOptions(const PipelineOptions& opts) {
    TransferOptions sync;
    sync.chunkBytes = std::max<std::uint64_t>(1, opts.initialChunkBytes);
    sync.onProgress = opts.onProgress;
    sync.cancel = opts.cancel;
    sync.remoteFileMode = opts.remoteFileMode;
    return sync;
}

void abortAll(IAioFileChannel& aio, std::deque<AioRequest>& inFlight) noexcept {
    while (!inFlight.empty()) {
        aio.abortRequest(inFlight.front());
        inFlight.pop_front();
    }
}

void enrichErrorWithSsh(ssh::SessionContext& ctx, std::string& err) {
    if (ctx.session() == nullptr) {
        return;
    }
    constexpr std::string_view kOkSuffix = ": ok";
    if (err.size() >= kOkSuffix.size() &&
        err.compare(err.size() - kOkSuffix.size(), kOkSuffix.size(), kOkSuffix) == 0) {
        const char* se = ssh_get_error(ctx.session());
        if (se != nullptr && se[0] != '\0') {
            err += " / ssh: ";
            err += se;
        }
    }
}

/// 复用 SessionThread 的 waitAioWithRetry 封装：映射 bytes>=0 为 SSH_OK，
/// kAioAgain 为 SSH_AGAIN，kAioError 为 SSH_ERROR；SSH_AGAIN 时让出 dopoll + Control burst。
/// 每次 poll 包裹在短阻塞事务内：配合 sftp_file_set_nonblocking，无数据时 ssh_channel_poll
/// 立即返回 SSH_AGAIN（不阻塞），有分片到达时 sftp_packet_read 在阻塞态读完完整 SFTP 包，
/// 避免 libssh 在非阻塞态半包返回 SSH_AGAIN 导致截断/流损坏（报 "failed: ok"）。
ssh::TaskStatus waitAioReadWithRetry(ssh::SessionContext& ctx, IAioFileChannel& aio,
                                     AioRequest& req, void* buf, std::size_t bufSize,
                                     std::int64_t& bytesOut, std::string& errorText) {
    bytesOut = kAioError;
    return ssh::waitAioWithRetry(
        req.handle,
        [&]() -> int {
            std::int64_t n = kAioError;
            const ssh::TaskStatus st = ctx.runBlocking([&] {
                n = aio.pollRead(req, buf, bufSize, errorText);
                return ssh::TaskStatus::success();
            });
            if (!st.ok()) {
                if (errorText.empty()) {
                    errorText = st.message;
                }
                bytesOut = kAioError;
                return SSH_ERROR;
            }
            if (n == kAioAgain) {
                return SSH_AGAIN;
            }
            if (n < 0) {
                enrichErrorWithSsh(ctx, errorText);
                bytesOut = kAioError;
                return SSH_ERROR;
            }
            bytesOut = n;
            return SSH_OK;
        },
        [&] { ctx.yieldToEventLoop(); });
}

ssh::TaskStatus waitAioWriteWithRetry(ssh::SessionContext& ctx, IAioFileChannel& aio,
                                      AioRequest& req, std::int64_t& bytesOut,
                                      std::string& errorText) {
    bytesOut = kAioError;
    return ssh::waitAioWithRetry(
        req.handle,
        [&]() -> int {
            std::int64_t n = kAioError;
            const ssh::TaskStatus st = ctx.runBlocking([&] {
                n = aio.pollWrite(req, errorText);
                return ssh::TaskStatus::success();
            });
            if (!st.ok()) {
                if (errorText.empty()) {
                    errorText = st.message;
                }
                bytesOut = kAioError;
                return SSH_ERROR;
            }
            if (n == kAioAgain) {
                return SSH_AGAIN;
            }
            if (n < 0) {
                enrichErrorWithSsh(ctx, errorText);
                bytesOut = kAioError;
                return SSH_ERROR;
            }
            bytesOut = n;
            return SSH_OK;
        },
        [&] { ctx.yieldToEventLoop(); });
}

} // namespace

// ============================ SftpAioChannel ============================

SftpAioChannel::SftpAioChannel(SftpClient& client) noexcept : client_(&client) {}

bool SftpAioChannel::supportsAio() const noexcept {
    return client_ != nullptr && client_->get() != nullptr;
}

void SftpAioChannel::queryLimits() noexcept {
    maxReadLen_ = 0;
    maxWriteLen_ = 0;
    if (client_ == nullptr || client_->get() == nullptr) {
        return;
    }
    sftp_limits_t limits = sftp_limits(client_->get());
    if (limits != nullptr) {
        maxReadLen_ = limits->max_read_length;
        maxWriteLen_ = limits->max_write_length;
        sftp_limits_free(limits);
    }
}

bool SftpAioChannel::openRead(const std::string& remotePath, std::string& errorText) {
    file_.reset();
    queryLimits();
    sftp_file f = sftp_open(client_->get(), remotePath.c_str(), O_RDONLY, 0);
    if (f == nullptr) {
        errorText = "sftp_open(read) " + remotePath + " failed: " + sftpErrorText(client_->get());
        return false;
    }
    file_ = SftpFileGuard(f);
    // 关键：libssh 0.12.2 sftp_aio_wait_read/write 传 !file->nonblocking 给 sftp_recv_response_msg；
    // 未设置非阻塞时无数据会跳过 ssh_channel_poll 直接 read，在非阻塞 session 上报错 "failed: ok"。
    sftp_file_set_nonblocking(file_.get());
    return true;
}

bool SftpAioChannel::openWrite(const std::string& remotePath, std::uint32_t mode,
                               std::string& errorText) {
    file_.reset();
    queryLimits();
    sftp_file f = sftp_open(client_->get(), remotePath.c_str(),
                            O_WRONLY | O_CREAT | O_TRUNC,
                            static_cast<mode_t>(mode & 07777u));
    if (f == nullptr) {
        errorText =
            "sftp_open(write) " + remotePath + " failed: " + sftpErrorText(client_->get());
        return false;
    }
    file_ = SftpFileGuard(f);
    sftp_file_set_nonblocking(file_.get());
    return true;
}

bool SftpAioChannel::closeChannel(std::string& errorText) {
    if (!file_) {
        return true;
    }
    const int rc = sftp_close(file_.get());
    (void)file_.release();
    if (rc != SSH_OK) {
        errorText = "sftp_close failed: " + sftpErrorText(client_->get());
        return false;
    }
    return true;
}

std::uint64_t SftpAioChannel::remoteSize(const std::string& remotePath,
                                         std::string& errorText) {
    RemoteFileEntry entry;
    if (!client_->lstat(remotePath, entry, errorText)) {
        return 0;
    }
    return entry.isDirectory() ? 0 : entry.size;
}

std::int64_t SftpAioChannel::beginRead(std::size_t len, std::uint64_t offset,
                                       AioRequest& reqOut, std::string& errorText) {
    sftp_aio aio = nullptr;
    const ssize_t issued = sftp_aio_begin_read(file_.get(), len, &aio);
    if (issued == SSH_ERROR || aio == nullptr) {
        errorText = "sftp_aio_begin_read failed: " + sftpErrorText(client_->get());
        return kAioError;
    }
    reqOut.handle = aio;
    reqOut.offset = offset;
    reqOut.requested = static_cast<std::size_t>(issued);
    reqOut.buffer.resize(reqOut.requested);
    return static_cast<std::int64_t>(issued);
}

std::int64_t SftpAioChannel::pollRead(AioRequest& req, void* buf, std::size_t bufSize,
                                      std::string& errorText) {
    if (req.handle == nullptr) {
        errorText = "null sftp_aio handle in pollRead";
        return kAioError;
    }
    sftp_aio aio = static_cast<sftp_aio>(req.handle);
    const ssize_t n = sftp_aio_wait_read(&aio, buf, bufSize);
    if (n == SSH_AGAIN) {
        req.handle = aio;  // 未释放，下次须用同一句柄重试
        return kAioAgain;
    }
    req.handle = nullptr;  // 除 SSH_AGAIN 外 libssh 已释放并置 NULL
    if (n < 0) {
        errorText = "sftp_aio_wait_read failed: " + sftpErrorText(client_->get());
        return kAioError;
    }
    return static_cast<std::int64_t>(n);
}

std::int64_t SftpAioChannel::beginWrite(const void* buf, std::size_t len, std::uint64_t offset,
                                        AioRequest& reqOut, std::string& errorText) {
    reqOut.buffer.assign(static_cast<const char*>(buf),
                         static_cast<const char*>(buf) + len);
    sftp_aio aio = nullptr;
    const ssize_t issued =
        sftp_aio_begin_write(file_.get(), reqOut.buffer.data(), reqOut.buffer.size(), &aio);
    if (issued == SSH_ERROR || aio == nullptr) {
        errorText = "sftp_aio_begin_write failed: " + sftpErrorText(client_->get());
        return kAioError;
    }
    reqOut.handle = aio;
    reqOut.offset = offset;
    reqOut.requested = static_cast<std::size_t>(issued);
    return static_cast<std::int64_t>(issued);
}

std::int64_t SftpAioChannel::pollWrite(AioRequest& req, std::string& errorText) {
    if (req.handle == nullptr) {
        errorText = "null sftp_aio handle in pollWrite";
        return kAioError;
    }
    sftp_aio aio = static_cast<sftp_aio>(req.handle);
    const ssize_t n = sftp_aio_wait_write(&aio);
    if (n == SSH_AGAIN) {
        req.handle = aio;
        return kAioAgain;
    }
    req.handle = nullptr;
    if (n < 0) {
        errorText = "sftp_aio_wait_write failed: " + sftpErrorText(client_->get());
        return kAioError;
    }
    return static_cast<std::int64_t>(n);
}

void SftpAioChannel::abortRequest(AioRequest& req) noexcept {
    if (req.handle != nullptr) {
        sftp_aio aio = static_cast<sftp_aio>(req.handle);
        sftp_aio_free(aio);
        req.handle = nullptr;
    }
}

// ============================ 滑窗异步下载 ============================

TransferResult pipelineDownloadFile(ssh::SessionContext& ctx, IAioFileChannel& aio,
                                    IFileChannel* syncFallback,
                                    const std::string& remotePath,
                                    const std::string& localPath,
                                    const PipelineOptions& opts) {
    if (!aio.supportsAio() && syncFallback != nullptr) {
        return downloadFile(ctx, *syncFallback, remotePath, localPath, toSyncOptions(opts));
    }

    TransferResult result;
    const std::size_t window = clampWindow(opts.windowSize);

    // ---- 1. 远端文件尺寸（非致命，失败 → 0）----
    std::uint64_t total = 0;
    {
        std::string sizeErr;
        (void)ctx.runBlocking([&] {
            total = aio.remoteSize(remotePath, sizeErr);
            return ssh::TaskStatus::success();
        });
    }

    // ---- 2. 本地文件打开 ----
    errno = 0;
    std::ofstream out(utf8ToFsPath(localPath), std::ios::binary | std::ios::trunc);
    if (!out) {
        const int openErrno = errno;
        result.errorText = "cannot open local file for writing: " + localPath + " (" +
                           formatOpenErrno(openErrno) + ")";
        return result;
    }

    // ---- 3. 远端只读打开（短阻塞事务）----
    {
        std::string err;
        const ssh::TaskStatus st = ctx.runBlocking([&] {
            return aio.openRead(remotePath, err) ? ssh::TaskStatus::success()
                                                 : ssh::TaskStatus::error(0, err);
        });
        if (!st.ok()) {
            out.close();
            std::error_code ec;
            std::filesystem::remove(utf8ToFsPath(localPath), ec);
            result.errorText = st.message;
            return result;
        }
    }

    const std::uint64_t serverCap = aio.maxReadLength();
    std::uint64_t curChunk =
        clampChunkSize(opts.initialChunkBytes, opts.minChunkBytes, opts.maxChunkBytes, serverCap);
    std::deque<AioRequest> inFlight;
    std::map<std::uint64_t, std::vector<char>> reorder;  // 乱序完成重排缓冲

    std::uint64_t nextIssueOffset = 0;
    std::uint64_t nextWriteOffset = 0;
    std::uint64_t transferred = 0;
    std::size_t completedStreak = 0;
    bool eofReached = false;

    auto cleanupCancel = [&] {
        abortAll(aio, inFlight);
        std::string closeErr;
        (void)ctx.runBlocking([&] {
            (void)aio.closeChannel(closeErr);
            return ssh::TaskStatus::success();
        });
        out.close();
        std::error_code ec;
        std::filesystem::remove(utf8ToFsPath(localPath), ec);
    };

    auto flushReorder = [&](std::string& writeErr) -> bool {
        for (;;) {
            auto it = reorder.find(nextWriteOffset);
            if (it == reorder.end()) {
                return true;
            }
            const auto& buf = it->second;
            if (!buf.empty()) {
                out.write(buf.data(), static_cast<std::streamsize>(buf.size()));
                if (!out) {
                    writeErr = "local write failed: " + localPath;
                    return false;
                }
                nextWriteOffset += static_cast<std::uint64_t>(buf.size());
                transferred += static_cast<std::uint64_t>(buf.size());
            }
            reorder.erase(it);
            if (opts.onProgress) {
                opts.onProgress(transferred, total);
            }
        }
    };

    while (!eofReached || !inFlight.empty()) {
        if (opts.cancel != nullptr && opts.cancel->load(std::memory_order_acquire)) {
            cleanupCancel();
            result.cancelled = true;
            result.bytesTransferred = transferred;
            return result;
        }

        // ---- 填满滑窗：发起异步读 ----
        while (!eofReached && inFlight.size() < window) {
            if (opts.cancel != nullptr && opts.cancel->load(std::memory_order_acquire)) {
                cleanupCancel();
                result.cancelled = true;
                result.bytesTransferred = transferred;
                return result;
            }
            std::size_t want = static_cast<std::size_t>(curChunk);
            if (total > 0) {
                if (nextIssueOffset >= total) {
                    eofReached = true;
                    break;
                }
                want = static_cast<std::size_t>(
                    std::min<std::uint64_t>(curChunk, total - nextIssueOffset));
            }
            AioRequest req;
            std::string err;
            std::int64_t issued = kAioError;
            const ssh::TaskStatus stBegin = ctx.runBlocking([&] {
                issued = aio.beginRead(want, nextIssueOffset, req, err);
                return ssh::TaskStatus::success();
            });
            if (!stBegin.ok() || issued <= 0) {
                enrichErrorWithSsh(ctx, err);
                abortAll(aio, inFlight);
                std::string closeErr;
                (void)ctx.runBlocking([&] {
                    (void)aio.closeChannel(closeErr);
                    return ssh::TaskStatus::success();
                });
                out.close();
                std::error_code ec;
                std::filesystem::remove(utf8ToFsPath(localPath), ec);
                result.errorText =
                    err.empty() ? (stBegin.ok() ? "beginRead failed" : stBegin.message) : err;
                return result;
            }
            nextIssueOffset += static_cast<std::uint64_t>(issued);
            inFlight.push_back(std::move(req));
            if (total > 0 && nextIssueOffset >= total) {
                eofReached = true;
            }
        }

        if (inFlight.empty()) {
            break;
        }

        // ---- 回收已完成请求（优先扫描全部就绪项支持乱序回收，否则等待队首）----
        bool reclaimedAny = false;
        for (auto it = inFlight.begin(); it != inFlight.end();) {
            std::string err;
            std::int64_t n = kAioError;
            const ssh::TaskStatus stPoll = ctx.runBlocking([&] {
                n = aio.pollRead(*it, it->buffer.data(), it->buffer.size(), err);
                return ssh::TaskStatus::success();
            });
            if (!stPoll.ok()) {
                abortAll(aio, inFlight);
                std::string closeErr;
                (void)ctx.runBlocking([&] {
                    (void)aio.closeChannel(closeErr);
                    return ssh::TaskStatus::success();
                });
                out.close();
                std::error_code ec;
                std::filesystem::remove(utf8ToFsPath(localPath), ec);
                result.errorText = err.empty() ? stPoll.message : err;
                return result;
            }
            if (n == kAioAgain) {
                ++it;
                continue;
            }
            if (n < 0) {
                enrichErrorWithSsh(ctx, err);
                abortAll(aio, inFlight);
                std::string closeErr;
                (void)ctx.runBlocking([&] {
                    (void)aio.closeChannel(closeErr);
                    return ssh::TaskStatus::success();
                });
                out.close();
                std::error_code ec;
                std::filesystem::remove(utf8ToFsPath(localPath), ec);
                result.errorText = err.empty() ? "pollRead failed" : err;
                return result;
            }
            if (n == 0) {
                eofReached = true;
                it = inFlight.erase(it);
                reclaimedAny = true;
                continue;
            }
            // 短读（非 EOF）：说明服务端提前截断该块，回退安全处理——不重排丢失空洞
            it->buffer.resize(static_cast<std::size_t>(n));
            reorder[it->offset] = std::move(it->buffer);
            it = inFlight.erase(it);
            reclaimedAny = true;
            ++completedStreak;
            if (opts.dynamicChunkSize && completedStreak >= window) {
                completedStreak = 0;
                curChunk = clampChunkSize(curChunk * 2, opts.minChunkBytes,
                                          opts.maxChunkBytes, serverCap);
            }
        }

        if (!reclaimedAny) {
            // 全部在飞请求均处于 SSH_AGAIN：用 waitAioWithRetry 等队首（内部让出 dopoll + Control）
            AioRequest& head = inFlight.front();
            std::int64_t n = kAioError;
            std::string err;
            const ssh::TaskStatus ws = waitAioReadWithRetry(
                ctx, aio, head, head.buffer.data(), head.buffer.size(), n, err);
            if (!ws.ok()) {
                abortAll(aio, inFlight);
                std::string closeErr;
                (void)ctx.runBlocking([&] {
                    (void)aio.closeChannel(closeErr);
                    return ssh::TaskStatus::success();
                });
                out.close();
                std::error_code ec;
                std::filesystem::remove(utf8ToFsPath(localPath), ec);
                result.errorText = err.empty() ? ws.message : err;
                return result;
            }
            if (n == 0) {
                eofReached = true;
            } else {
                head.buffer.resize(static_cast<std::size_t>(n));
                reorder[head.offset] = std::move(head.buffer);
                ++completedStreak;
                if (opts.dynamicChunkSize && completedStreak >= window) {
                    completedStreak = 0;
                    curChunk = clampChunkSize(curChunk * 2, opts.minChunkBytes,
                                              opts.maxChunkBytes, serverCap);
                }
            }
            inFlight.pop_front();
        }

        // ---- 顺序落盘连续块 ----
        std::string writeErr;
        if (!flushReorder(writeErr)) {
            cleanupCancel();
            result.errorText = writeErr;
            return result;
        }
        ctx.yieldToEventLoop();  // 每轮让出：Control 操作（刷新/改名/删除）随时插队
    }

    // ---- 4. 收尾：刷新残余重排缓冲（处理非连续短读场景）----
    std::string finalWriteErr;
    if (!reorder.empty() && !flushReorder(finalWriteErr)) {
        cleanupCancel();
        result.errorText = finalWriteErr;
        return result;
    }

    std::string closeErr;
    const ssh::TaskStatus stClose = ctx.runBlocking([&] {
        return aio.closeChannel(closeErr) ? ssh::TaskStatus::success()
                                          : ssh::TaskStatus::error(0, closeErr);
    });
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
        opts.onProgress(transferred, total);
    }
    result.ok = true;
    result.bytesTransferred = transferred;
    result.filesDone = 1;
    return result;
}

// ============================ 滑窗异步上传 ============================

TransferResult pipelineUploadFile(ssh::SessionContext& ctx, IAioFileChannel& aio,
                                  IFileChannel* syncFallback,
                                  const std::string& localPath,
                                  const std::string& remotePath,
                                  const PipelineOptions& opts) {
    if (!aio.supportsAio() && syncFallback != nullptr) {
        return uploadFile(ctx, *syncFallback, localPath, remotePath, toSyncOptions(opts));
    }

    TransferResult result;
    const std::size_t window = clampWindow(opts.windowSize);

    // ---- 1. 本地文件尺寸 ----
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

    // ---- 2. 远端写打开 ----
    {
        std::string err;
        const ssh::TaskStatus st = ctx.runBlocking([&] {
            return aio.openWrite(remotePath, opts.remoteFileMode, err)
                       ? ssh::TaskStatus::success()
                       : ssh::TaskStatus::error(0, err);
        });
        if (!st.ok()) {
            result.errorText = st.message;
            return result;
        }
    }

    const std::uint64_t serverCap = aio.maxWriteLength();
    std::uint64_t curChunk =
        clampChunkSize(opts.initialChunkBytes, opts.minChunkBytes, opts.maxChunkBytes, serverCap);
    std::deque<AioRequest> inFlight;
    std::vector<char> pendingBuf;
    std::size_t pendingOffset = 0;
    std::uint64_t nextIssueOffset = 0;
    std::uint64_t transferred = 0;
    std::size_t completedStreak = 0;
    bool eofReached = false;

    auto abortAndClose = [&] {
        abortAll(aio, inFlight);
        std::string closeErr;
        (void)ctx.runBlocking([&] {
            (void)aio.closeChannel(closeErr);
            return ssh::TaskStatus::success();
        });
    };

    while (!eofReached || pendingOffset < pendingBuf.size() || !inFlight.empty()) {
        if (opts.cancel != nullptr && opts.cancel->load(std::memory_order_acquire)) {
            abortAndClose();
            result.cancelled = true;
            result.bytesTransferred = transferred;
            return result;
        }

        // ---- 填满滑窗：读取并切分发送 ----
        while (inFlight.size() < window && (!eofReached || pendingOffset < pendingBuf.size())) {
            if (opts.cancel != nullptr && opts.cancel->load(std::memory_order_acquire)) {
                abortAndClose();
                result.cancelled = true;
                result.bytesTransferred = transferred;
                return result;
            }
            if (pendingOffset >= pendingBuf.size()) {
                pendingBuf.resize(static_cast<std::size_t>(curChunk));
                in.read(pendingBuf.data(), static_cast<std::streamsize>(pendingBuf.size()));
                const std::streamsize got = in.gcount();
                if (got <= 0) {
                    if (in.eof()) {
                        eofReached = true;
                        pendingBuf.clear();
                        pendingOffset = 0;
                        break;
                    }
                    abortAndClose();
                    result.errorText = "local read failed: " + localPath;
                    return result;
                }
                pendingBuf.resize(static_cast<std::size_t>(got));
                pendingOffset = 0;
            }

            const std::size_t remain = pendingBuf.size() - pendingOffset;
            AioRequest req;
            std::string err;
            std::int64_t issued = kAioError;
            const ssh::TaskStatus stBegin = ctx.runBlocking([&] {
                issued = aio.beginWrite(pendingBuf.data() + pendingOffset, remain,
                                        nextIssueOffset, req, err);
                return ssh::TaskStatus::success();
            });
            if (!stBegin.ok() || issued <= 0) {
                enrichErrorWithSsh(ctx, err);
                abortAndClose();
                result.errorText =
                    err.empty() ? (stBegin.ok() ? "beginWrite failed" : stBegin.message) : err;
                return result;
            }
            pendingOffset += static_cast<std::size_t>(issued);
            nextIssueOffset += static_cast<std::uint64_t>(issued);
            inFlight.push_back(std::move(req));
        }

        if (inFlight.empty()) {
            break;
        }

        // ---- 回收已完成写请求（支持乱序回收）----
        bool reclaimedAny = false;
        for (auto it = inFlight.begin(); it != inFlight.end();) {
            std::string err;
            std::int64_t n = kAioError;
            const ssh::TaskStatus stPoll = ctx.runBlocking([&] {
                n = aio.pollWrite(*it, err);
                return ssh::TaskStatus::success();
            });
            if (!stPoll.ok()) {
                abortAndClose();
                result.errorText = err.empty() ? stPoll.message : err;
                return result;
            }
            if (n == kAioAgain) {
                ++it;
                continue;
            }
            if (n < 0 || static_cast<std::size_t>(n) != it->requested) {
                enrichErrorWithSsh(ctx, err);
                abortAndClose();
                result.errorText = err.empty() ? "pollWrite short/failed" : err;
                return result;
            }
            transferred += static_cast<std::uint64_t>(n);
            it = inFlight.erase(it);
            reclaimedAny = true;
            ++completedStreak;
            if (opts.dynamicChunkSize && completedStreak >= window) {
                completedStreak = 0;
                curChunk = clampChunkSize(curChunk * 2, opts.minChunkBytes,
                                          opts.maxChunkBytes, serverCap);
            }
            if (opts.onProgress) {
                opts.onProgress(transferred, total);
            }
        }

        if (!reclaimedAny) {
            AioRequest& head = inFlight.front();
            std::int64_t n = kAioError;
            std::string err;
            const ssh::TaskStatus ws = waitAioWriteWithRetry(ctx, aio, head, n, err);
            if (!ws.ok() || n < 0 || static_cast<std::size_t>(n) != head.requested) {
                abortAndClose();
                result.errorText = err.empty() ? (ws.ok() ? "short write" : ws.message) : err;
                return result;
            }
            transferred += static_cast<std::uint64_t>(n);
            inFlight.pop_front();
            ++completedStreak;
            if (opts.dynamicChunkSize && completedStreak >= window) {
                completedStreak = 0;
                curChunk = clampChunkSize(curChunk * 2, opts.minChunkBytes,
                                          opts.maxChunkBytes, serverCap);
            }
            if (opts.onProgress) {
                opts.onProgress(transferred, total);
            }
        }
        ctx.yieldToEventLoop();
    }

    std::string closeErr;
    const ssh::TaskStatus stClose = ctx.runBlocking([&] {
        return aio.closeChannel(closeErr) ? ssh::TaskStatus::success()
                                          : ssh::TaskStatus::error(0, closeErr);
    });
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

// ============================ 滑窗异步目录传输 ============================

namespace {

struct PipelineWalkState {
    ssh::SessionContext* ctx = nullptr;
    IAioFileChannel* aio = nullptr;
    IFileChannel* syncFallback = nullptr;
    const DirectoryTransferOps* ops = nullptr;
    const PipelineOptions* opts = nullptr;
    TransferResult* agg = nullptr;
    bool cancelled = false;
};

bool walkPipelineDownload(PipelineWalkState& w, const std::string& remoteDir,
                          const std::string& localDir, int depth) {
    if (depth > kTransferMaxDepth) {
        w.agg->errorText = "directory depth limit (" + std::to_string(kTransferMaxDepth) +
                           ") exceeded at: " + remoteDir;
        return false;
    }
    if (w.cancelled) {
        return false;
    }
    std::vector<RemoteFileEntry> entries;
    {
        std::string err;
        const ssh::TaskStatus st = w.ctx->runBlocking([&] {
            entries = w.ops->listDir(remoteDir, err);
            return err.empty() ? ssh::TaskStatus::success() : ssh::TaskStatus::error(0, err);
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
        if (e.isSymlink()) {
            w.agg->skippedNames.push_back(e.rawName);
            continue;
        }
        const std::string remoteChild = joinRemotePath(remoteDir, e.rawName);
        const std::string localChild = fsPathToUtf8(localChildPath(localDir, e.rawName));
        if (e.isDirectory()) {
            std::error_code ec;
            std::filesystem::create_directories(utf8ToFsPath(localChild), ec);
            if (ec) {
                w.agg->errorText =
                    "create local directory failed: " + localChild + " (" + ec.message() + ")";
                return false;
            }
            w.agg->dirsCreated++;
            if (!walkPipelineDownload(w, remoteChild, localChild, depth + 1)) {
                return false;
            }
        } else {
            const TransferResult fr = pipelineDownloadFile(
                *w.ctx, *w.aio, w.syncFallback, remoteChild, localChild, *w.opts);
            if (fr.cancelled) {
                w.cancelled = true;
                return false;
            }
            if (!fr.ok) {
                w.agg->errorText = fr.errorText;
                return false;
            }
            w.agg->bytesTransferred += fr.bytesTransferred;
            w.agg->filesDone++;
            w.ctx->yieldToEventLoop();
        }
    }
    return true;
}

bool walkPipelineUpload(PipelineWalkState& w, const std::string& remoteDir,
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
        for (const auto& it : std::filesystem::directory_iterator(utf8ToFsPath(localDir), ec)) {
            children.push_back(it);
        }
        if (ec) {
            w.agg->errorText =
                "list local directory failed: " + localDir + " (" + ec.message() + ")";
            return false;
        }
    }
    std::sort(children.begin(), children.end());
    for (const auto& it : children) {
        if (w.cancelled) {
            return false;
        }
        const std::string name = fsPathToUtf8(it.path().filename());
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
            if (!walkPipelineUpload(w, remoteChild, fsPathToUtf8(it.path()), depth + 1)) {
                return false;
            }
        } else if (it.is_regular_file()) {
            const TransferResult fr = pipelineUploadFile(
                *w.ctx, *w.aio, w.syncFallback, fsPathToUtf8(it.path()), remoteChild, *w.opts);
            if (fr.cancelled) {
                w.cancelled = true;
                return false;
            }
            if (!fr.ok) {
                w.agg->errorText = fr.errorText;
                return false;
            }
            w.agg->bytesTransferred += fr.bytesTransferred;
            w.agg->filesDone++;
            w.ctx->yieldToEventLoop();
        } else {
            w.agg->skippedNames.push_back(name);
        }
    }
    return true;
}

} // namespace

TransferResult pipelineDownloadDirectory(ssh::SessionContext& ctx, IAioFileChannel& aio,
                                         IFileChannel* syncFallback,
                                         const DirectoryTransferOps& ops,
                                         const std::string& remoteDir,
                                         const std::string& localDir,
                                         const PipelineOptions& opts) {
    TransferResult result;
    {
        std::error_code ec;
        std::filesystem::create_directories(utf8ToFsPath(localDir), ec);
        if (ec) {
            result.errorText =
                "create local root directory failed: " + localDir + " (" + ec.message() + ")";
            return result;
        }
    }
    PipelineWalkState w{&ctx, &aio, syncFallback, &ops, &opts, &result, false};
    const bool ok = walkPipelineDownload(w, remoteDir, localDir, 0);
    result.cancelled = w.cancelled;
    if (ok) {
        result.ok = true;
    } else if (!w.cancelled && result.errorText.empty()) {
        result.errorText = "directory transfer aborted";
    }
    return result;
}

TransferResult pipelineUploadDirectory(ssh::SessionContext& ctx, IAioFileChannel& aio,
                                       IFileChannel* syncFallback,
                                       const DirectoryTransferOps& ops,
                                       const std::string& localDir,
                                       const std::string& remoteDir,
                                       const PipelineOptions& opts) {
    TransferResult result;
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
    PipelineWalkState w{&ctx, &aio, syncFallback, &ops, &opts, &result, false};
    const bool ok = walkPipelineUpload(w, remoteDir, localDir, 0);
    result.cancelled = w.cancelled;
    if (ok) {
        result.ok = true;
    } else if (!w.cancelled && result.errorText.empty()) {
        result.errorText = "directory transfer aborted";
    }
    return result;
}

} // namespace sshfm::core::sftp
