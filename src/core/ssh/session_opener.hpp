#pragma once

// ============================================================================
// Phase 1 T1.2 — 单跳连接流程（阻塞态一次性完成）+ known_hosts TOFU 校验
//
// 规格依据：c_gui_ssh_v2_1.md §5.2（认证矩阵/指纹校验）+ 复审报告 N4（已逐行
// 核验）+ phase0/phase1 施工日志勘误。libssh 0.12.2 实测约束（违反必炸）：
//   - ssh_set_blocking 返回 void；禁用 SSH_ERR_* 常量族；错误文本走 ssh_get_error()
//   - SSH_OPTIONS_STRICTHOSTKEYCHECK 为 **int**（0/1），规格书「ASK」写法不存在：
//     必须置 1，否则 is_known_server 对未知主机谎报 SSH_KNOWN_HOSTS_OK（静默跳过校验）
//   - 0.12.2 无 SSH_OPTIONS_SERVER_ALIVE_INTERVAL/COUNT_MAX（保活需应用层
//     ssh_send_ignore 周期任务，见 phase1 日志 §2.3，T1.3+ 接线）
//   - 认证结果码：SSH_AUTH_SUCCESS=0 / SSH_AUTH_DENIED / SSH_AUTH_PARTIAL /
//     SSH_AUTH_INFO / SSH_AUTH_ERROR=-1（libssh.h 实测）
//
// 流程（connect，全程阻塞态）：
//   ssh_new → options（host/port/user/known_hosts/strict=1/timeout）→ ssh_connect
//   → 主机密钥校验（TOFU，见下）→ 认证（私钥→auto→密码）→ 返回已认证 session
//   调用方随后 SessionThread::adoptBlockingSession(session, event) 切入非阻塞循环。
//
// TOFU 分支（ssh_session_is_known_server，官方 examples/knownhosts.c 同构）：
//   OK                    → 直接放行
//   UNKNOWN / NOT_FOUND   → 展示 SHA256 指纹弹窗确认；接受 → ssh_session_update_known_hosts
//                           （NOT_FOUND 时该调用会创建 known_hosts 文件）；拒绝 → 中止
//   CHANGED / OTHER       → 红色高危展示（decideHostKey 仅作展示用途），**核心无条件中止**
//                           （防 MITM 硬阻断：任何用户应答都不能解锁，规格书 §5.2）
//   ERROR                 → 中止（ssh_get_error 文本）
// ============================================================================

#include "core/ssh/session_thread.hpp"  // AuthRequest / AuthResponse / AuthKind
#include "core/ssh/ssh_handles.hpp"

#include <atomic>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace sshfm::core::ssh {

// ------------------------------ 连接选项 ------------------------------

/// 单个前置跳板节点（按建连顺序排列：第 0 跳直连，后续逐跳转发）。
struct JumpHop {
    std::string host;
    int port = 22;
    std::string username;
    std::string password;
    std::string privateKeyPath;
    std::string privateKeyPassphrase;
};

struct ConnectOptions {
    std::string host;
    int port = 22;
    std::string username;

    // 认证材料（顺序：显式私钥 → auto（默认密钥/Agent）→ 密码；见 connect()）
    std::string password;             // 非空 → 密码认证（回退路径）
    std::string privateKeyPath;       // 非空 → 公钥认证
    std::string privateKeyPassphrase; // 私钥口令；留空时导入失败会自动经 getSecret 询问一次

    // known_hosts：留空 → libssh 默认（~/.ssh/known_hosts）
    std::string knownHostsPath;
    // OpenSSH HostKeyAlias：非空时按此别名校验/写入 known_hosts（端口视为 22，
    // 解决同一内网 IP 如 192.0.2.2 经不同跳板对应多台主机时误报 CHANGED）。
    std::string hostKeyAlias;

    int connectTimeoutSec = 15;       // SSH_OPTIONS_TIMEOUT（秒）

    // 多层跳板链（空 = 单跳直连；非空 = 依次经 proxyJumps 转发至 host:port）。
    std::vector<JumpHop> proxyJumps;

    // 可选取消标志（每跳之间检查；nullptr = 不可取消）。
    const std::atomic_bool* cancel = nullptr;
};

// ------------------------------ 主机密钥校验 ------------------------------

enum class HostKeyState { Ok, Unknown, NotFound, Changed, Other, Error };

struct HostKeyInfo {
    HostKeyState state = HostKeyState::Unknown;
    std::string fingerprintSha256;  // "SHA256:<base64 无填充>"（OpenSSH 同款格式）
};

// 纯逻辑判定（可单测）：known_hosts 状态 + 用户是否接受 → 是否继续。
// CHANGED/OTHER 无论 userApproved 为何一律 Abort（防 MITM 硬阻断）。
enum class HostKeyDecision { Proceed, Abort };
HostKeyDecision evaluateHostKey(HostKeyState state, bool userApproved);

// libssh enum ssh_known_hosts_e → HostKeyState 映射（可单测）
HostKeyState mapKnownHostsState(int libsshState);

// SHA256 摘要 → "SHA256:<base64 无填充>" 指纹（零依赖 base64，可单测；
// 不用 ssh_get_fingerprint_hash 以规避其返回缓冲释放语义歧义）
std::string fingerprintSha256(const unsigned char* hash, std::size_t len);

// base64 编码（RFC 4648 标准表，无填充；可单测）
std::string base64EncodeNoPadding(const unsigned char* data, std::size_t len);

// 选项应用（可单测：离线对新建 session 应用后可经 ssh_options_get 读回）
bool applyConnectOptions(ssh_session session, const ConnectOptions& options,
                         std::string& errorText);

// ------------------------------ known_hosts 显式路径（T1.5 实机 Bug 修复） ------------------------------

/// 默认 known_hosts 路径（**显式解析**，不依赖 libssh 隐式默认——实机实证：
/// GUI 进程 HOME 未设置时 libssh 0.12.2 隐式默认路径下 update_known_hosts
/// 静默失败，TOFU 接受后连接中止且 known_hosts 未写入）：
///   Windows：USERPROFILE + "/.ssh/known_hosts"；其余平台：HOME + "/.ssh/known_hosts"。
/// 环境变量未设置/为空 → 返回空串（调用方须报错，不得回退隐式默认）。纯函数可单测。
std::string defaultKnownHostsPath();

/// 确保 filePath 的父目录存在（std::filesystem::create_directories，含 "."/.ssh
/// 目录自动创建——ssh_session_update_known_hosts 仅自动创建**文件**，不创建目录）。
/// 失败返回 false，errorText = filesystem_error 消息。
bool ensureParentDirectoryExists(const std::string& filePath, std::string& errorText);

// ------------------------------ 回调（UI 层实现） ------------------------------

// 秘密索取（密码/口令）：在**连接线程**同步调用；UI 层经 QtAuthBridge 编组到
// 主线程弹 auth_dialog 并阻塞等待（AuthPromise 模式，见 qt_auth_bridge.hpp）。
// 返回 approved=false → 认证中止。
using SecretProvider = std::function<AuthResponse(const AuthRequest&)>;

// 主机密钥决策：在**连接线程**同步调用。
//   UNKNOWN/NOT_FOUND → 返回 true=接受并写入 known_hosts，false=中止；
//   CHANGED/OTHER     → 仅作红色高危展示（返回值被核心忽略，强制中止）。
using HostKeyDecider = std::function<bool(const HostKeyInfo&)>;

// ------------------------------ 连接结果 ------------------------------

/// 多跳转发隧道（RAII 隐藏平台 socket/线程细节；须晚于目标 session/event 析构）。
struct ProxyTunnel;
struct ProxyTunnelDeleter {
    void operator()(ProxyTunnel* tunnel) const noexcept;
};
using ProxyTunnelPtr = std::unique_ptr<ProxyTunnel, ProxyTunnelDeleter>;

struct ConnectResult {
    bool ok = false;
    std::string errorText;          // ssh_get_error() / 应用层错误文本
    HostKeyInfo hostKey;            // 校验结果（含指纹，供日志/UI 展示）
    // 成员析构顺序（逆序）：session → event → proxyTunnels（末跳 → 首跳）
    std::vector<ProxyTunnelPtr> proxyTunnels;
    SshSessionGuard session;        // 成功：已认证、**仍处阻塞态**的会话
    SshEventGuard event;            // 成功：已创建的空事件环（供 adoptBlockingSession）

    ConnectResult() = default;
    ConnectResult(ConnectResult&&) = default;
    ConnectResult& operator=(ConnectResult&&) = default;
    ConnectResult(const ConnectResult&) = delete;
    ConnectResult& operator=(const ConnectResult&) = delete;
};

// ------------------------------ SessionOpener ------------------------------

class SessionOpener {
public:
    // 阻塞态完成：建连 → TOFU → 认证。成功返回已认证 session + 空事件环；
    // 失败返回 ok=false + errorText（session/event 已自动释放）。
    // 本函数不启动任何线程；UI 层应在后台线程调用（对话框经桥编组回主线程）。
    static ConnectResult connect(const ConnectOptions& options,
                                 const SecretProvider& getSecret,
                                 const HostKeyDecider& decideHostKey);
};

} // namespace sshfm::core::ssh
