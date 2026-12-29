#pragma once

// ============================================================================
// Phase 1 T1.6 — 分块流式传输（下载/上传 + 目录递归）
//
// 领导 T1.6 指令：
//   - downloadFile：sftp_open 只读 → 循环 sftp_read → 本地 std::ofstream（二进制分块）；
//   - uploadFile：本地 std::ifstream → sftp_open(WRITE|CREAT|TRUNC) → 循环 sftp_write；
//   - 目录递归传输；每完成若干数据块（256KB~1MB）回调字节进度并检查
//     std::atomic<bool> 取消标志；传输任务由 UI 层提交至 SessionThread 的
//     **Normal 队列**（保证高频 Control 操作——刷新/改名/删除——传输期间可插队）。
//
// 线程模型（铁律，规格书 §4 + T1.1/T1.3 复用）：
//   - sftp_* 要求 session 阻塞态 → 本层每个数据块调用都包裹在
//     ctx.runBlocking() 短事务内（块间 session 回到事件环、非阻塞态）；
//   - 块间调用 ctx.yieldToEventLoop()（dopoll + 仅控制 burst，不执行 Normal——
//     防递归）：传输循环长时间占用 Normal 槽位期间，Control 任务仍可插队
//     （yieldOnce 语义，T1.1 session_thread.cpp 实证）；
//   - 取消：块边界检查 opts.cancel（原子读）→ 中止并落 cancelled 结果。
//
// 软链接红线（T1.3 §3.2-4 复用）：**目录递归对软链接条目（含目录软链接）一律跳过**
// 并记入 TransferResult::skippedNames——严禁递归进入链接目标；深度上限 64。
//
// 测试接缝（IEventLoopBackend 模式，T1.1）：IFileChannel 为纯虚接口——
// 单元测试注入 FakeChannel（内存数据 + 真实临时本地文件）验证进度/取消/分块/
// 目录遍历；生产实现 SftpDataChannel 基于 SftpClient::get()（sftp_session）。
// ============================================================================

#include "core/sftp/sftp_client.hpp"
#include "core/ssh/session_thread.hpp"  // SessionContext / TaskStatus（core 内部，零 Qt）

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace sshfm::core::sftp {

// ------------------------------ 选项 / 结果 ------------------------------

struct TransferOptions {
    /// 块粒度（进度回调 + 取消检查 + sftp_read/write 单次上限）。领导口径 256KB~1MB。
    std::uint64_t chunkBytes = 256 * 1024;
    /// 每完成一块回调（**循环线程调用**——UI 层须自行编组回主线程）。
    /// transferred：本文件累计已传字节；total：本文件总字节（0 = 未知/空文件）。
    std::function<void(std::uint64_t transferred, std::uint64_t total)> onProgress;
    /// 取消标志（块边界检查）。 nullptr = 不可取消。
    const std::atomic_bool* cancel = nullptr;
    /// 上传新建远程文件的权限位（默认 0644）。
    std::uint32_t remoteFileMode = 0644u;
};

struct TransferResult {
    bool ok = false;
    bool cancelled = false;          // 取消中止（ok=false）
    std::uint64_t bytesTransferred = 0;
    std::uint64_t filesDone = 0;     // 目录递归：成功传输的文件数
    std::uint64_t dirsCreated = 0;   // 目录递归：新建目录数（下载=本地/上传=远程）
    std::vector<std::string> skippedNames;  // 跳过的软链接等条目名（红线：不跟随）
    std::string errorText;
};

// ------------------------------ 通道接缝 ------------------------------

/// 远程文件数据通道（单文件一次 open → 循环 read/write → close）。
/// **所有方法由传输循环在 ctx.runBlocking() 短事务内调用**（sftp_* 阻塞态要求）。
class IFileChannel {
public:
    virtual ~IFileChannel() = default;

    virtual bool openRead(const std::string& remotePath, std::string& errorText) = 0;
    virtual bool openWrite(const std::string& remotePath, std::uint32_t mode,
                           std::string& errorText) = 0;
    /// >0 读取字节数 / 0 = EOF / <0 = 错误（errorText 经最近一次调用置位）
    virtual std::int64_t readChunk(void* buf, std::size_t count, std::string& errorText) = 0;
    /// >=0 写入字节数 / <0 = 错误
    virtual std::int64_t writeChunk(const void* buf, std::size_t count,
                                    std::string& errorText) = 0;
    virtual bool closeChannel(std::string& errorText) = 0;
    /// 远程文件尺寸（下载进度 total；失败 → 0 且 errorText 置位）
    virtual std::uint64_t remoteSize(const std::string& remotePath,
                                     std::string& errorText) = 0;
};

/// 生产通道：SftpClient::get()（sftp_session）+ SftpFileGuard RAII。
/// sftp_open(SSH_FXF_READ) / sftp_open(SSH_FXF_WRITE|SSH_FXF_CREAT|SSH_FXF_TRUNC) /
/// sftp_read / sftp_write / sftp_close / lstat 尺寸。
class SftpDataChannel final : public IFileChannel {
public:
    explicit SftpDataChannel(SftpClient& client) noexcept;

    bool openRead(const std::string& remotePath, std::string& errorText) override;
    bool openWrite(const std::string& remotePath, std::uint32_t mode,
                   std::string& errorText) override;
    std::int64_t readChunk(void* buf, std::size_t count, std::string& errorText) override;
    std::int64_t writeChunk(const void* buf, std::size_t count,
                            std::string& errorText) override;
    bool closeChannel(std::string& errorText) override;
    std::uint64_t remoteSize(const std::string& remotePath,
                             std::string& errorText) override;

private:
    SftpClient* client_;
    SftpFileGuard file_;  // sftp_close RAII（open 前 reset 保证单文件句柄语义）
};

// ------------------------------ 单文件传输 ------------------------------

/// 下载：远程 → 本地（ofstream 二进制分块）。total = channel.remoteSize()。
/// 取消时删除本地半成品文件（closeChannel 后 std::filesystem::remove）。
TransferResult downloadFile(ssh::SessionContext& ctx, IFileChannel& remote,
                            const std::string& remotePath,
                            const std::string& localPath, const TransferOptions& opts);

/// 上传：本地（ifstream 二进制分块）→ 远程（WRITE|CREAT|TRUNC）。
/// total = std::filesystem::file_size(localPath)。取消时关闭远程句柄
/// （远程半成品文件保留——服务器侧清理属用户操作，文档化行为）。
TransferResult uploadFile(ssh::SessionContext& ctx, IFileChannel& remote,
                          const std::string& localPath, const std::string& remotePath,
                          const TransferOptions& opts);

// ------------------------------ 目录递归 ------------------------------

/// listDir 接缝（**仅 downloadDirectory 使用**——上传的数据源是本地目录树，
/// 远程目标目录尚不存在不可列）：(pathRaw, errorText) → 条目。
/// **接缝实现做裸 sftp 操作**（SftpClient::listDir 原样）——遍历循环负责把
/// 调用包裹进 runBlocking 短事务（sftp_opendir/readdir 要求阻塞态）。
/// 生产 = SftpClient::listDir 包装；单元测试 = 罐装数据。
using DirectoryLister =
    std::function<std::vector<RemoteFileEntry>(const std::string& pathRaw, std::string& errorText)>;

/// 上传专用（**仅 uploadDirectory 使用**）：创建远程目录（mkdirAll 语义；
/// **裸 sftp 操作**，遍历循环包裹事务）。下载忽略（本地用 std::filesystem）。
using RemoteDirMaker = std::function<bool(const std::string& pathRaw, std::string& errorText)>;

struct DirectoryTransferOps {
    DirectoryLister listDir;        // 仅 downloadDirectory 使用
    RemoteDirMaker makeRemoteDir;   // 仅 uploadDirectory 使用
};

/// 下载目录：本地 create_directories + 逐文件 downloadFile（DFS，深度上限 64）。
/// 失败策略：首个文件/目录错误即 fail-fast（cancelled 单独落定）。
TransferResult downloadDirectory(ssh::SessionContext& ctx, IFileChannel& remote,
                                 const DirectoryTransferOps& ops, const std::string& remoteDir,
                                 const std::string& localDir, const TransferOptions& opts);

/// 上传目录：远程 mkdirAll + 逐文件 uploadFile（DFS，深度上限 64）。
TransferResult uploadDirectory(ssh::SessionContext& ctx, IFileChannel& remote,
                               const DirectoryTransferOps& ops, const std::string& localDir,
                               const std::string& remoteDir, const TransferOptions& opts);

/// 深度上限（与 SftpClient::kMaxRecursionDepth 同值语义）。
constexpr int kTransferMaxDepth = 64;

} // namespace sshfm::core::sftp
