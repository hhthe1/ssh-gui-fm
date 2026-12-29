// ============================================================================
// Phase 2 T2.5 单元测试 — 异步滑窗 SFTP 传输流水线
//
// 覆盖：
//   1. 滑窗边界（windowSize = 1 / 8 / 16、0 字节文件、小于单块、非整块对齐）；
//   2. 乱序回收重排 + kAioAgain（SSH_AGAIN）重试（字节级一致）；
//   3. 上传滑窗并发 + 动态块大小翻倍与服务端上限钳制；
//   4. 中途取消：所有在飞 aio 句柄全部 abort 释放，下载半成品删除；
//   5. 不支持 AIO 时无缝回退同步 IFileChannel；
//   6. Control 队列元数据操作在 Normal 传输等待 SSH_AGAIN 期间可随时插队。
// ============================================================================

#include "harness/test_harness.hpp"

#include <libssh/sftp.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/sftp/sftp_pipeline.hpp"
#include "core/ssh/session_thread.hpp"

using namespace sshfm::core::sftp;
using sshfm::core::ssh::IEventLoopBackend;
using sshfm::core::ssh::SessionContext;
using sshfm::core::ssh::SessionThread;
using sshfm::core::ssh::TaskPriority;
using sshfm::core::ssh::TaskStatus;

namespace {

class PipelineFakeBackend : public IEventLoopBackend {
public:
    std::atomic<int> dopollCalls{0};
    int dopoll(int) override {
        dopollCalls.fetch_add(1, std::memory_order_relaxed);
        return SSH_OK;
    }
    void beginBlockingTransaction() override {}
    void endBlockingTransaction() override {}
};

std::filesystem::path pipelineTempFile(const char* name) {
    const std::filesystem::path dir =
        std::filesystem::current_path() / "it-pipeline-tmp";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir / name;
}

std::string makePatternBytes(std::size_t len) {
    std::string s(len, '\0');
    for (std::size_t i = 0; i < len; ++i) {
        s[i] = static_cast<char>((i * 37u + (i >> 8) * 13u + 19u) & 0xFFu);
    }
    return s;
}

std::string readBinaryFile(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)),
                       std::istreambuf_iterator<char>());
}

void writeBinaryFile(const std::filesystem::path& p, const std::string& data) {
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
}

struct FakeAioSlot {
    bool isRead = true;
    std::uint64_t offset = 0;
    std::size_t len = 0;
    std::vector<char> writeData;
    int pendingAgainPolls = 0;
    bool ready = false;
};

class FakeAioChannel final : public IAioFileChannel {
public:
    bool aioSupported = true;
    std::uint64_t serverReadCap = 0;
    std::uint64_t serverWriteCap = 0;
    int againPerRequest = 0;
    bool reverseReadyOrder = false;

    std::map<std::string, std::string> files;
    std::size_t maxObservedInFlight = 0;
    std::size_t abortedCount = 0;
    std::size_t maxIssuedChunk = 0;
    int activeHandles = 0;

    bool supportsAio() const noexcept override { return aioSupported; }

    bool openRead(const std::string& remotePath, std::string& errorText) override {
        const auto it = files.find(remotePath);
        if (it == files.end()) {
            errorText = "missing remote file: " + remotePath;
            return false;
        }
        activePath_ = remotePath;
        readBuf_ = it->second;
        return true;
    }

    bool openWrite(const std::string& remotePath, std::uint32_t, std::string&) override {
        activePath_ = remotePath;
        writeBuf_.clear();
        return true;
    }

    bool closeChannel(std::string&) override {
        if (!activePath_.empty() && isWrite_) {
            files[activePath_] = writeBuf_;
        }
        isWrite_ = false;
        return true;
    }

    std::uint64_t remoteSize(const std::string& remotePath, std::string& errorText) override {
        const auto it = files.find(remotePath);
        if (it == files.end()) {
            errorText = "missing";
            return 0;
        }
        return static_cast<std::uint64_t>(it->second.size());
    }

    std::uint64_t maxReadLength() const noexcept override { return serverReadCap; }
    std::uint64_t maxWriteLength() const noexcept override { return serverWriteCap; }

    std::int64_t beginRead(std::size_t len, std::uint64_t offset,
                           AioRequest& reqOut, std::string&) override {
        isWrite_ = false;
        const std::size_t cap =
            serverReadCap > 0 ? static_cast<std::size_t>(serverReadCap) : len;
        const std::size_t issued = std::min(len, cap);
        maxIssuedChunk = std::max(maxIssuedChunk, issued);

        auto* slot = new FakeAioSlot();
        slot->isRead = true;
        slot->offset = offset;
        slot->len = issued;
        slot->pendingAgainPolls = againPerRequest;
        slot->ready = (againPerRequest == 0);
        issuedSlots_.push_back(slot);

        reqOut.handle = slot;
        reqOut.offset = offset;
        reqOut.requested = issued;
        reqOut.buffer.resize(issued);
        ++activeHandles;
        maxObservedInFlight = std::max(maxObservedInFlight, static_cast<std::size_t>(activeHandles));
        return static_cast<std::int64_t>(issued);
    }

    std::int64_t pollRead(AioRequest& req, void* buf, std::size_t bufSize,
                          std::string&) override {
        auto* slot = static_cast<FakeAioSlot*>(req.handle);
        if (slot == nullptr) {
            return kAioError;
        }
        // 模拟乱序回收：倒序让后发请求先就绪，队首请求延后
        if (reverseReadyOrder && issuedSlots_.size() >= 2 && slot == issuedSlots_.front()) {
            return kAioAgain;
        }
        if (slot->pendingAgainPolls > 0) {
            --slot->pendingAgainPolls;
            return kAioAgain;
        }
        const std::size_t avail =
            slot->offset >= readBuf_.size()
                ? 0
                : std::min<std::size_t>({slot->len, bufSize, readBuf_.size() - slot->offset});
        if (avail > 0) {
            std::memcpy(buf, readBuf_.data() + slot->offset, avail);
        }
        eraseSlot(slot);
        delete slot;
        req.handle = nullptr;
        --activeHandles;
        return static_cast<std::int64_t>(avail);
    }

    std::int64_t beginWrite(const void* buf, std::size_t len, std::uint64_t offset,
                            AioRequest& reqOut, std::string&) override {
        isWrite_ = true;
        const std::size_t cap =
            serverWriteCap > 0 ? static_cast<std::size_t>(serverWriteCap) : len;
        const std::size_t issued = std::min(len, cap);
        maxIssuedChunk = std::max(maxIssuedChunk, issued);

        auto* slot = new FakeAioSlot();
        slot->isRead = false;
        slot->offset = offset;
        slot->len = issued;
        slot->writeData.assign(static_cast<const char*>(buf),
                               static_cast<const char*>(buf) + issued);
        slot->pendingAgainPolls = againPerRequest;
        issuedSlots_.push_back(slot);

        reqOut.handle = slot;
        reqOut.offset = offset;
        reqOut.requested = issued;
        ++activeHandles;
        maxObservedInFlight = std::max(maxObservedInFlight, static_cast<std::size_t>(activeHandles));
        return static_cast<std::int64_t>(issued);
    }

    std::int64_t pollWrite(AioRequest& req, std::string&) override {
        auto* slot = static_cast<FakeAioSlot*>(req.handle);
        if (slot == nullptr) {
            return kAioError;
        }
        if (slot->pendingAgainPolls > 0) {
            --slot->pendingAgainPolls;
            return kAioAgain;
        }
        const std::size_t end = static_cast<std::size_t>(slot->offset) + slot->writeData.size();
        if (writeBuf_.size() < end) {
            writeBuf_.resize(end, '\0');
        }
        if (!slot->writeData.empty()) {
            std::memcpy(writeBuf_.data() + slot->offset, slot->writeData.data(),
                        slot->writeData.size());
        }
        const std::int64_t written = static_cast<std::int64_t>(slot->writeData.size());
        eraseSlot(slot);
        delete slot;
        req.handle = nullptr;
        --activeHandles;
        return written;
    }

    void abortRequest(AioRequest& req) noexcept override {
        if (req.handle != nullptr) {
            auto* slot = static_cast<FakeAioSlot*>(req.handle);
            eraseSlot(slot);
            delete slot;
            req.handle = nullptr;
            --activeHandles;
            ++abortedCount;
        }
    }

private:
    void eraseSlot(FakeAioSlot* target) {
        issuedSlots_.erase(std::remove(issuedSlots_.begin(), issuedSlots_.end(), target),
                           issuedSlots_.end());
    }

    std::string activePath_;
    std::string readBuf_;
    std::string writeBuf_;
    bool isWrite_ = false;
    std::vector<FakeAioSlot*> issuedSlots_;
};

class SyncFallbackChannel final : public IFileChannel {
public:
    std::map<std::string, std::string> files;
    int readCalls = 0;

    bool openRead(const std::string& remotePath, std::string& err) override {
        auto it = files.find(remotePath);
        if (it == files.end()) {
            err = "missing";
            return false;
        }
        data_ = it->second;
        pos_ = 0;
        return true;
    }
    bool openWrite(const std::string&, std::uint32_t, std::string&) override { return true; }
    std::int64_t readChunk(void* buf, std::size_t count, std::string&) override {
        ++readCalls;
        if (pos_ >= data_.size()) return 0;
        const std::size_t n = std::min(count, data_.size() - pos_);
        std::memcpy(buf, data_.data() + pos_, n);
        pos_ += n;
        return static_cast<std::int64_t>(n);
    }
    std::int64_t writeChunk(const void*, std::size_t count, std::string&) override {
        return static_cast<std::int64_t>(count);
    }
    bool closeChannel(std::string&) override { return true; }
    std::uint64_t remoteSize(const std::string& remotePath, std::string&) override {
        auto it = files.find(remotePath);
        return it == files.end() ? 0 : static_cast<std::uint64_t>(it->second.size());
    }

private:
    std::string data_;
    std::size_t pos_ = 0;
};

} // namespace

TEST_CASE(pipeline_download_window_boundaries) {
    SessionThread thread;
    PipelineFakeBackend backend;
    SessionContext ctx(thread, backend, nullptr);

    const std::vector<std::size_t> sizes = {0u, 17u, 64 * 1024u + 123u, 512 * 1024u + 777u};
    const std::vector<std::size_t> windows = {1u, 8u, 16u};

    for (std::size_t sz : sizes) {
        for (std::size_t win : windows) {
            FakeAioChannel aio;
            const std::string payload = makePatternBytes(sz);
            aio.files["/r/data.bin"] = payload;

            const auto dst = pipelineTempFile("win_dl.bin");
            PipelineOptions opts;
            opts.windowSize = win;
            opts.initialChunkBytes = 32 * 1024u;
            opts.minChunkBytes = 32 * 1024u;
            opts.maxChunkBytes = 128 * 1024u;

            const TransferResult r =
                pipelineDownloadFile(ctx, aio, nullptr, "/r/data.bin", dst.string(), opts);
            TH_CHECK(r.ok);
            TH_CHECK(!r.cancelled);
            TH_CHECK_EQ(r.bytesTransferred, static_cast<std::uint64_t>(sz));
            TH_CHECK_EQ(aio.activeHandles, 0);
            TH_CHECK(aio.maxObservedInFlight <= win);
            TH_CHECK_EQ(readBinaryFile(dst), payload);
            std::error_code ec;
            std::filesystem::remove(dst, ec);
        }
    }
}

TEST_CASE(pipeline_download_out_of_order_and_retry) {
    SessionThread thread;
    PipelineFakeBackend backend;
    SessionContext ctx(thread, backend, nullptr);

    FakeAioChannel aio;
    aio.againPerRequest = 2;
    aio.reverseReadyOrder = true;
    const std::string payload = makePatternBytes(384 * 1024u + 555u);
    aio.files["/r/ooo.bin"] = payload;

    const auto dst = pipelineTempFile("ooo_dl.bin");
    PipelineOptions opts;
    opts.windowSize = 8;
    opts.initialChunkBytes = 32 * 1024u;
    opts.minChunkBytes = 32 * 1024u;
    opts.maxChunkBytes = 64 * 1024u;

    const TransferResult r =
        pipelineDownloadFile(ctx, aio, nullptr, "/r/ooo.bin", dst.string(), opts);
    TH_CHECK(r.ok);
    TH_CHECK_EQ(r.bytesTransferred, static_cast<std::uint64_t>(payload.size()));
    TH_CHECK_EQ(aio.activeHandles, 0);
    TH_CHECK(backend.dopollCalls.load() > 0);
    TH_CHECK_EQ(readBinaryFile(dst), payload);

    std::error_code ec;
    std::filesystem::remove(dst, ec);
}

TEST_CASE(pipeline_upload_window_and_dynamic_chunk) {
    SessionThread thread;
    PipelineFakeBackend backend;
    SessionContext ctx(thread, backend, nullptr);

    const std::string payload = makePatternBytes(900 * 1024u + 333u);
    const auto src = pipelineTempFile("win_ul.bin");
    writeBinaryFile(src, payload);

    FakeAioChannel aio;
    aio.serverWriteCap = 96 * 1024u;  // 服务端单包上限钳制
    PipelineOptions opts;
    opts.windowSize = 8;
    opts.initialChunkBytes = 32 * 1024u;
    opts.minChunkBytes = 32 * 1024u;
    opts.maxChunkBytes = 256 * 1024u;
    opts.dynamicChunkSize = true;

    const TransferResult r =
        pipelineUploadFile(ctx, aio, nullptr, src.string(), "/r/uploaded.bin", opts);
    TH_CHECK(r.ok);
    TH_CHECK_EQ(r.bytesTransferred, static_cast<std::uint64_t>(payload.size()));
    TH_CHECK_EQ(aio.activeHandles, 0);
    TH_CHECK(aio.maxObservedInFlight > 1u);
    TH_CHECK(aio.maxIssuedChunk <= aio.serverWriteCap);
    TH_CHECK(aio.maxIssuedChunk > 32 * 1024u);  // 动态块已向上放大
    TH_CHECK_EQ(aio.files["/r/uploaded.bin"], payload);

    std::error_code ec;
    std::filesystem::remove(src, ec);
}

TEST_CASE(pipeline_mid_transfer_cancel_aborts_inflight) {
    SessionThread thread;
    PipelineFakeBackend backend;
    SessionContext ctx(thread, backend, nullptr);

    FakeAioChannel aio;
    aio.againPerRequest = 1;
    aio.files["/r/big.bin"] = makePatternBytes(2 * 1024 * 1024u);

    const auto dst = pipelineTempFile("cancel_dl.bin");
    std::atomic_bool cancel{false};
    PipelineOptions opts;
    opts.windowSize = 8;
    opts.initialChunkBytes = 32 * 1024u;
    opts.cancel = &cancel;
    opts.onProgress = [&cancel](std::uint64_t transferred, std::uint64_t) {
        if (transferred >= 32 * 1024u) {
            cancel.store(true, std::memory_order_release);
        }
    };

    const TransferResult r =
        pipelineDownloadFile(ctx, aio, nullptr, "/r/big.bin", dst.string(), opts);
    TH_CHECK(!r.ok);
    TH_CHECK(r.cancelled);
    TH_CHECK_EQ(aio.activeHandles, 0);
    TH_CHECK(!std::filesystem::exists(dst));
}

TEST_CASE(pipeline_fallback_to_sync_when_aio_unsupported) {
    SessionThread thread;
    PipelineFakeBackend backend;
    SessionContext ctx(thread, backend, nullptr);

    FakeAioChannel aio;
    aio.aioSupported = false;
    SyncFallbackChannel fallback;
    const std::string payload = makePatternBytes(80 * 1024u + 19u);
    fallback.files["/r/fb.bin"] = payload;

    const auto dst = pipelineTempFile("fb_dl.bin");
    PipelineOptions opts;
    const TransferResult r =
        pipelineDownloadFile(ctx, aio, &fallback, "/r/fb.bin", dst.string(), opts);
    TH_CHECK(r.ok);
    TH_CHECK(fallback.readCalls > 0);
    TH_CHECK_EQ(readBinaryFile(dst), payload);

    std::error_code ec;
    std::filesystem::remove(dst, ec);
}

TEST_CASE(pipeline_control_preempts_during_aio_again) {
    SessionThread thread;
    thread.setBackend(std::make_unique<PipelineFakeBackend>());
    TH_CHECK(thread.start());

    FakeAioChannel aio;
    aio.againPerRequest = 4;
    aio.files["/r/ctrl.bin"] = makePatternBytes(256 * 1024u);

    const auto dst = pipelineTempFile("ctrl_dl.bin");
    std::atomic_bool controlRan{false};
    std::atomic_bool transferDone{false};
    std::atomic_bool controlBeforeDone{false};

    auto fNorm = thread.post(TaskPriority::Normal, [&](SessionContext& ctx) {
        PipelineOptions opts;
        opts.windowSize = 4;
        opts.initialChunkBytes = 32 * 1024u;
        const TransferResult r =
            pipelineDownloadFile(ctx, aio, nullptr, "/r/ctrl.bin", dst.string(), opts);
        transferDone.store(true, std::memory_order_release);
        return r.ok ? TaskStatus::success() : TaskStatus::error(0, r.errorText);
    });

    auto fCtrl = thread.post(TaskPriority::Control, [&](SessionContext&) {
        controlRan.store(true, std::memory_order_release);
        controlBeforeDone.store(!transferDone.load(std::memory_order_acquire),
                                std::memory_order_release);
        return TaskStatus::success();
    });

    TH_CHECK(fCtrl.get().ok());
    TH_CHECK(fNorm.get().ok());
    TH_CHECK(controlRan.load());
    TH_CHECK(controlBeforeDone.load());
    thread.stop();

    std::error_code ec;
    std::filesystem::remove(dst, ec);
}
