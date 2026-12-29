#pragma once

// ============================================================================
// Phase 1 T1.3 — SftpClient：SFTP 元数据操作（list/stat/lstat/mkdir/mkdirAll/
// rename/removeFile/removeDir/removeRecursive/chmod/symlink/readlink/writeFile）
//
// 线程模型（铁律，规格书 §4 + T1.1 组件复用）：
//   - SFTP 会话创建必须在 SessionContext::runBlocking() 短事务内
//     （ssh_channel_new → open_session → request_sftp → 两参 sftp_new_channel
//       → sftp_init；libssh 0.12.2 实测：sftp_new_channel 要求 channel 已挂
//       subsystem；sftp_free 内部 ssh_channel_free——channel 所有权移交 sftp，
//       创建失败路径才需自行 ssh_channel_free，严禁双重释放）；
//   - 所有 sftp_* 调用要求 session 处于**阻塞态**：本类每个方法都是同步包装，
//     调用方必须保证处于 runBlocking 短事务内（典型用法：每个操作一个
//     SessionThread::post(TaskPriority::Control, ...) 任务，任务体内
//     ctx.runBlocking([...]{ return client.op(...); })）；
//   - Control 任务在循环线程串行执行 → SftpClient 实例跨任务共享无需加锁
//     （最后访问与 stop()/join 之间的 happens-before 由 SessionThread 保证）。
//
// 安全红线（规格书 §6.2）：
//   - 条目同时保留原始字节名 rawName（所有 SFTP 请求只用它）与展示名
//     displayName（UTF-8 有损清洗，仅 UI 展示）；
//   - 软链接识别用 lstat 语义（readdir 返回的 type 即 lstat 语义）；
//     删除软链接**只** sftp_unlink，removeRecursive 严禁递归进入目录软链接；
//   - 悬空链接（目标不存在）不报错：readlink/stat 目标尽力而为，
//     dangling 标记供 UI 展示。
//
// rename 与 overwrite（SFTP v3 无协议级 overwrite 标志，LIBSFTP_VERSION=3）：
//   overwrite=false → 直接 sftp_rename（目标存在则失败）；
//   overwrite=true  → 先 lstat 目标（不跟随软链接）：目录 → sftp_rmdir、
//                     文件/软链接 → sftp_unlink，然后重试 sftp_rename。
// ============================================================================

#include "core/sftp/sftp_handles.hpp"

#include <libssh/libssh.h>
#include <libssh/sftp.h>

#include <cstdint>
#include <string>
#include <vector>

namespace sshfm::core::sftp {

// ------------------------------ 目录条目 ------------------------------

struct RemoteFileEntry {
    std::string rawName;        // 原始字节名（非 UTF-8 安全；所有 SFTP 请求只用它）
    std::string displayName;    // 展示名（UTF-8 有损清洗：非法字节 → U+FFFD，仅 UI 用）
    uint64_t size = 0;
    uint64_t mtimeSec = 0;      // mtime64 优先，回退 32 位 mtime
    uint32_t permissions = 0;   // 服务器返回的原始权限字（可能含 S_IF* 类型位）
    uint32_t uid = 0;
    uint32_t gid = 0;
    std::string ownerName;      // openssh + v4 时服务器提供，否则空
    std::string groupName;
    uint8_t type = SSH_FILEXFER_TYPE_UNKNOWN;  // SSH_FILEXFER_TYPE_*

    bool isRegular() const { return type == SSH_FILEXFER_TYPE_REGULAR; }
    bool isDirectory() const { return type == SSH_FILEXFER_TYPE_DIRECTORY; }
    bool isSymlink() const { return type == SSH_FILEXFER_TYPE_SYMLINK; }

    /// 纯 Unix 权限位（0o7777，屏蔽 S_IF* 类型位）
    uint32_t permissionBits() const { return permissions & 07777u; }

    // ---- 软链接附加信息（listDir 尽力解析；best-effort，失败不报错） ----
    std::string linkTarget;          // sftp_readlink 目标（原始字节）
    bool linkTargetRead = false;     // readlink 是否成功
    bool linkDangling = false;       // 目标不存在（stat 目标返回 NO_SUCH_FILE/NO_SUCH_PATH）
    bool linkTargetIsDir = false;    // 目标是否为目录
    bool linkTargetTypeKnown = false;
};

// ------------------------------ 纯函数（可单测） ------------------------------

/// UTF-8 有损清洗：非法/截断/代理区/超范围序列 → U+FFFD（EF BF BD）。仅用于展示名。
std::string toDisplayUtf8(const std::string& raw);

/// 远程路径拼接规范化：折叠重复 '/'、去 base 尾斜杠；("" , "a")→"a"；("/","a")→"/a"。
std::string joinRemotePath(const std::string& base, const std::string& name);

/// 父目录：("/a/b/c")→"/a/b"；("/a")→"/"；("a/b")→"a"；("/")→"/"。
std::string parentPathOf(const std::string& path);

/// sftp_attributes → RemoteFileEntry 映射（readdir/stat/lstat 共用）。
/// rawNameOverride：attr.name 为空时的回退（stat 场景传路径 basename）。
RemoteFileEntry entryFromAttributes(const sftp_attributes_struct& attr,
                                    const std::string& rawNameOverride = {});

/// rename(overwrite=true) 预删除决策：目录 → rmdir；其余（含软链接）→ unlink。
enum class RenameTargetAction { None, UnlinkFile, RmdirDir };
RenameTargetAction renameTargetActionFor(uint8_t attrType);

// ------------------------------ 错误文本 ------------------------------

/// sftp_get_error → 短文本（SSH_FX_* 常见码映射 + 原始码；详情另可经 ssh_get_error）
std::string sftpErrorText(sftp_session sftp);

// ------------------------------ SftpClient ------------------------------

struct SftpCreateResult {
    bool ok = false;
    SftpSessionGuard sftp;   // 成功：sftp 会话（连带持有 channel，析构 sftp_free）
    std::string errorText;
    SftpCreateResult() = default;
    SftpCreateResult(SftpCreateResult&&) = default;
    SftpCreateResult& operator=(SftpCreateResult&&) = default;
    SftpCreateResult(const SftpCreateResult&) = delete;
    SftpCreateResult& operator=(const SftpCreateResult&) = delete;
};

class SftpClient {
public:
    /// 在 runBlocking 短事务内创建 SFTP 会话：
    ///   ssh_channel_new → ssh_channel_open_session → ssh_channel_request_sftp
    ///   → sftp_new_channel(session, channel)（两参，0.12.2 实测签名）→ sftp_init。
    /// 成功返回持有 sftp+channel 的守卫；失败 errorText 非空（channel 已自行释放）。
    static SftpCreateResult create(ssh_session sshSession);

    /// 生命周期红线（libssh 0.12.2 源码实证，T1.3 IT 曾复现 use-after-free AV）：
    /// ssh_disconnect / ssh_free 会释放 session 的全部 channel，而 sftp_free 内部
    /// 仍会 ssh_channel_send_eof/ssh_channel_free 其绑定的 channel——**SftpClient
    /// 必须先于 ssh_disconnect/ssh_free 析构**（SftpSessionGuard 作用域管理）。
    /// 正确顺序：stop 事件循环 → sftp_free → ssh_disconnect → ssh_free。
    explicit SftpClient(SftpSessionGuard sftp) : sftp_(std::move(sftp)) {}

    sftp_session get() const noexcept { return sftp_.get(); }
    explicit operator bool() const noexcept { return static_cast<bool>(sftp_); }

    // ---- 查询 ----

    /// 枚举目录。软链接条目尽力解析（readlink + stat 目标）：
    /// linkTarget / linkDangling / linkTargetIsDir；解析失败不使整次 listDir 失败。
    std::vector<RemoteFileEntry> listDir(const std::string& path, std::string& errorText);

    /// stat：跟随软链接（POSIX stat 语义）
    bool stat(const std::string& path, RemoteFileEntry& out, std::string& errorText);

    /// lstat：不跟随软链接（识别链接本身；悬空链接安全）
    bool lstat(const std::string& path, RemoteFileEntry& out, std::string& errorText);

    std::string readlink(const std::string& path, std::string& errorText);

    /// 远端规范化绝对路径（sftp_canonicalize_path；T1.5 初始目录/路径栏显示用）。
    std::string canonicalizePath(const std::string& path, std::string& errorText);

    // ---- 变更 ----

    bool mkdir(const std::string& path, uint32_t mode, std::string& errorText);

    /// 递归创建（逐级 mkdir；已存在且为目录 → 跳过；已存在但非目录 → 失败）
    bool mkdirAll(const std::string& path, uint32_t mode, std::string& errorText);

    /// 重命名。overwrite=true 时目标存在则先删（目录 rmdir / 文件与软链接 unlink）再 rename。
    bool rename(const std::string& from, const std::string& to, bool overwrite,
                std::string& errorText);

    bool removeFile(const std::string& path, std::string& errorText);   // sftp_unlink
    bool removeDir(const std::string& path, std::string& errorText);    // sftp_rmdir

    /// 纯 SFTP 安全递归删除：软链接（含目录软链接）一律 sftp_unlink 不递归；
    /// 目录递归（深度上限 kMaxRecursionDepth=64 防 pathological 环）；最后 rmdir 自身。
    static constexpr int kMaxRecursionDepth = 64;
    bool removeRecursive(const std::string& path, std::string& errorText);

    /// chmod：sftp_setstat 修改权限位（跟随软链接改目标，POSIX chmod 语义；
    /// 改链接本身用 lsetstat——暂不提供）。mode 取低 12 位（0o7777）。
    bool chmod(const std::string& path, uint32_t mode, std::string& errorText);

    bool symlink(const std::string& target, const std::string& linkPath,
                 std::string& errorText);

    /// 测试/基础支持：整文件写入（O_WRONLY|O_CREAT|O_TRUNC；SftpFileGuard 管理句柄）。
    /// 传输流水线（aio 滑窗）属 T2.5，不在本任务范围。
    bool writeFile(const std::string& path, const std::string& data, uint32_t mode,
                   std::string& errorText);

private:
    bool removeRecursiveInternal(const std::string& path, int depth, std::string& errorText);
    void resolveSymlinkEntry(const std::string& dirPath, RemoteFileEntry& entry);

    SftpSessionGuard sftp_;
};

} // namespace sshfm::core::sftp