#pragma once

// ============================================================================
// Phase 2 T2.5 — 高性能异步滑窗 SFTP 传输流水线
//
// 架构红线（规格书 §4）：
//   - core/ 零 Qt 依赖；
//   - 全部 libssh 调用均在 SessionThread 循环线程上执行；
//   - 非阻塞 sftp_aio_wait_read / sftp_aio_wait_write 返回 SSH_AGAIN 时，
//     复用 waitAioWithRetry + ctx.yieldToEventLoop()（dopoll + Control burst），
//     保证 Control 队列元数据操作（刷新/改名/删除）在传输期间可随时插队；
//   - 严格保证 sftp_close 之前所有在飞 sftp_aio 句柄已回收或经 sftp_aio_free 释放；
//   - 保留原有同步传输路径（transfer.hpp / IFileChannel）作为兼容回退。
//
// 测试接缝：IAioFileChannel（纯虚接口）供单元测试注入 FakeAioChannel，
// 验证滑窗边界（1/8/16/0 字节/非整块）、乱序回收重排、SSH_AGAIN 重试与
// Control 插队、动态块大小缩放、中途取消与句柄回收、以及同步回退。
// ============================================================================

#include "core/sftp/sftp_client.hpp"
#include "core/sftp/transfer.hpp"
#include "core/ssh/session_thread.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace sshfm::core::sftp {

// ------------------------------ 选项 ------------------------------

struct PipelineOptions {
    /// 在飞并发窗口数（建议 8~16；钳制到 [1, 64]）。
    std::size_t windowSize = 12;
    /// 初始块大小（字节）。
    std::uint64_t initialChunkBytes = 256 * 1024;
    /// 动态块大小下限/上限（同时受服务端 sftp_limits 约束）。
    std::uint64_t minChunkBytes = 32 * 1024;
    std::uint64_t maxChunkBytes = 1024 * 1024;
    /// true = 连续完成时平滑翻倍块大小直至 min(maxChunkBytes, serverLimit)。
    bool dynamicChunkSize = true;
    /// 进度回调（循环线程调用——UI 层须经 QueuedConnection 节流回投）。
    std::function<void(std::uint64_t transferred, std::uint64_t total)> onProgress;
    /// 取消标志（nullptr = 不可取消）。
    const std::atomic_bool* cancel = nullptr;
    /// 上传新建远端文件的权限位。
    std::uint32_t remoteFileMode = 0644u;
};

// ------------------------------ AIO 通道接缝 ------------------------------

/// 单个在飞 aio 请求的元数据（句柄 + 字节偏移 + 请求长度 + 缓冲）。
struct AioRequest {
    void* handle = nullptr;
    std::uint64_t offset = 0;
    std::size_t requested = 0;
    std::vector<char> buffer;
};

/// 异步读写结果码（与 libssh 返回语义对齐）：
///   >0 = 实际字节数；0 = EOF（仅读）；kAioAgain = SSH_AGAIN；kAioError = 致命错误。
constexpr std::int64_t kAioAgain = -2;
constexpr std::int64_t kAioError = -1;

class IAioFileChannel {
public:
    virtual ~IAioFileChannel() = default;

    /// 是否支持异步流水线（false → 流水线无缝回退到同步 IFileChannel）。
    virtual bool supportsAio() const noexcept = 0;

    virtual bool openRead(const std::string& remotePath, std::string& errorText) = 0;
    virtual bool openWrite(const std::string& remotePath, std::uint32_t mode,
                           std::string& errorText) = 0;
    virtual bool closeChannel(std::string& errorText) = 0;
    virtual std::uint64_t remoteSize(const std::string& remotePath,
                                     std::string& errorText) = 0;

    /// 服务端单次读写包上限（0 = 未知，调用方使用 PipelineOptions 默认值）。
    virtual std::uint64_t maxReadLength() const noexcept = 0;
    virtual std::uint64_t maxWriteLength() const noexcept = 0;

    /// 发起一次异步读（返回实际受服务端上限钳制的请求字节数 >0；<0 出错）。
    virtual std::int64_t beginRead(std::size_t len, std::uint64_t offset,
                                   AioRequest& reqOut, std::string& errorText) = 0;
    /// 轮询/回收异步读：>0 已读字节 / 0 EOF / kAioAgain 重试 / kAioError 错误。
    /// 除 kAioAgain 外，本调用负责释放 req.handle 并置 nullptr。
    virtual std::int64_t pollRead(AioRequest& req, void* buf, std::size_t bufSize,
                                  std::string& errorText) = 0;

    /// 发起一次异步写（req.buffer 由调用方填充并在回收前保持存活）。
    virtual std::int64_t beginWrite(const void* buf, std::size_t len, std::uint64_t offset,
                                    AioRequest& reqOut, std::string& errorText) = 0;
    /// 轮询/回收异步写：>=0 已写字节 / kAioAgain 重试 / kAioError 错误。
    /// 除 kAioAgain 外，本调用负责释放 req.handle 并置 nullptr。
    virtual std::int64_t pollWrite(AioRequest& req, std::string& errorText) = 0;

    /// 中止并释放尚未回收的 aio 句柄（sftp_aio_free 语义；幂等）。
    virtual void abortRequest(AioRequest& req) noexcept = 0;
};

/// 生产实现：封装 libssh 0.12.2 sftp_aio_* + sftp_limits。
class SftpAioChannel final : public IAioFileChannel {
public:
    explicit SftpAioChannel(SftpClient& client) noexcept;

    bool supportsAio() const noexcept override;

    bool openRead(const std::string& remotePath, std::string& errorText) override;
    bool openWrite(const std::string& remotePath, std::uint32_t mode,
                   std::string& errorText) override;
    bool closeChannel(std::string& errorText) override;
    std::uint64_t remoteSize(const std::string& remotePath,
                             std::string& errorText) override;

    std::uint64_t maxReadLength() const noexcept override { return maxReadLen_; }
    std::uint64_t maxWriteLength() const noexcept override { return maxWriteLen_; }

    std::int64_t beginRead(std::size_t len, std::uint64_t offset,
                           AioRequest& reqOut, std::string& errorText) override;
    std::int64_t pollRead(AioRequest& req, void* buf, std::size_t bufSize,
                          std::string& errorText) override;

    std::int64_t beginWrite(const void* buf, std::size_t len, std::uint64_t offset,
                            AioRequest& reqOut, std::string& errorText) override;
    std::int64_t pollWrite(AioRequest& req, std::string& errorText) override;

    void abortRequest(AioRequest& req) noexcept override;

private:
    void queryLimits() noexcept;

    SftpClient* client_;
    SftpFileGuard file_;
    std::uint64_t maxReadLen_ = 0;
    std::uint64_t maxWriteLen_ = 0;
};

// ------------------------------ 流水线传输 API ------------------------------

/// 滑窗异步下载（支持乱序完成重排、动态块大小、取消清理；不支持 AIO 时回退 syncFallback）。
TransferResult pipelineDownloadFile(ssh::SessionContext& ctx, IAioFileChannel& aio,
                                    IFileChannel* syncFallback,
                                    const std::string& remotePath,
                                    const std::string& localPath,
                                    const PipelineOptions& opts);

/// 滑窗异步上传（支持动态块大小、短写续发、取消回收；不支持 AIO 时回退 syncFallback）。
TransferResult pipelineUploadFile(ssh::SessionContext& ctx, IAioFileChannel& aio,
                                  IFileChannel* syncFallback,
                                  const std::string& localPath,
                                  const std::string& remotePath,
                                  const PipelineOptions& opts);

/// 滑窗异步目录下载（DFS，深度上限 kTransferMaxDepth，软链接跳过）。
TransferResult pipelineDownloadDirectory(ssh::SessionContext& ctx, IAioFileChannel& aio,
                                         IFileChannel* syncFallback,
                                         const DirectoryTransferOps& ops,
                                         const std::string& remoteDir,
                                         const std::string& localDir,
                                         const PipelineOptions& opts);

/// 滑窗异步目录上传（DFS，深度上限 kTransferMaxDepth，软链接跳过）。
TransferResult pipelineUploadDirectory(ssh::SessionContext& ctx, IAioFileChannel& aio,
                                       IFileChannel* syncFallback,
                                       const DirectoryTransferOps& ops,
                                       const std::string& localDir,
                                       const std::string& remoteDir,
                                       const PipelineOptions& opts);

} // namespace sshfm::core::sftp
