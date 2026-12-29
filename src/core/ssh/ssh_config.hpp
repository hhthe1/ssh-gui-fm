#pragma once

// ============================================================================
// Phase 1 T1.6 — ~/.ssh/config 解析（站点设置自动导入，领导补充指令）
//
// 纯函数解析（可单测）：Host 块 + 缩进关键字行。支持子集：
//   Host（别名；通配模式 * ? 跳过；多别名行 → 每别名各建一块，关键字同步应用）、
//   HostName / Port / User / IdentityFile（~ 展开）/ ProxyJump / HostKeyAlias。
// 其余关键字（RemoteForward/ForwardAgent/...）忽略。
// `Key value` 与 `Key=value` 两种写法均支持；关键字大小写不敏感（OpenSSH 语义）。
// ============================================================================

#include <string>
#include <vector>

namespace sshfm::core::ssh {

struct SshConfigHost {
    std::string alias;         // Host 别名（展示/选择键）
    std::string hostName;      // HostName（缺省 = alias）
    int port = 22;
    std::string user;          // User（可空）
    std::string identityFile;  // IdentityFile（~ 已展开；可空）
    std::string proxyJump;     // ProxyJump 原始值（逗号分隔，可含别名或 user@host:port）
    std::string hostKeyAlias;  // HostKeyAlias（可空）
};

/// 展开后的单个跳板节点（按实际建连顺序排列：第 0 跳直连，后续逐跳转发）。
struct JumpHopSpec {
    std::string host;
    int port = 22;
    std::string user;
    std::string identityFile;
};

/// 解析 ssh config 文本（整文件内容）。无有效 Host 块 → 空 vector。
std::vector<SshConfigHost> parseSshConfig(const std::string& configText);

/// 解析单个 ProxyJump 令牌：[user@]host[:port]（支持 IPv6 [host]:port；"none" 返回 false）。
bool parseJumpHopToken(const std::string& token, JumpHopSpec& out);

/// 将 ProxyJump 表达式递归展开为按顺序建连的跳板列表（含环路检测）。
/// 支持逗号分隔多跳及引用 hosts 中的别名（例如 jump-host,alice@198.51.100.49）。
bool resolveProxyJumpChain(const std::vector<SshConfigHost>& hosts,
                           const std::string& proxyJumpSpec,
                           std::vector<JumpHopSpec>& outHops,
                           std::string& errorText);

/// 默认 config 路径：Windows = USERPROFILE + "/.ssh/config"（与
/// defaultKnownHostsPath 同源约定）；环境变量未设置 → 空串。
std::string defaultSshConfigPath();

} // namespace sshfm::core::ssh