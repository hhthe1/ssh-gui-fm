#include "core/ssh/session_opener.hpp"

#include <libssh/libssh.h>

#include <array>
#include <cstdint>
#include <utility>

namespace sshfm::core::ssh {

namespace {

// ------------------------------ base64（RFC 4648 标准表，无填充） ------------------------------

constexpr char kBase64Table[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string sessionErrorText(ssh_session session) {
    const char* e = ssh_get_error(session);
    return (e != nullptr && e[0] != '\0') ? std::string(e) : std::string("unknown libssh error");
}

} // namespace

std::string base64EncodeNoPadding(const unsigned char* data, std::size_t len) {
    if (data == nullptr || len == 0) {
        return {};
    }
    std::string out;
    out.reserve(((len + 2) / 3) * 4);  // 上界（含填充位，最后裁掉）
    std::size_t i = 0;
    for (; i + 2 < len; i += 3) {
        const std::uint32_t v = (static_cast<std::uint32_t>(data[i]) << 16) |
                                (static_cast<std::uint32_t>(data[i + 1]) << 8) |
                                static_cast<std::uint32_t>(data[i + 2]);
        out.push_back(kBase64Table[(v >> 18) & 0x3F]);
        out.push_back(kBase64Table[(v >> 12) & 0x3F]);
        out.push_back(kBase64Table[(v >> 6) & 0x3F]);
        out.push_back(kBase64Table[v & 0x3F]);
    }
    const std::size_t remaining = len - i;  // 0/1/2
    if (remaining == 1) {
        const std::uint32_t v = static_cast<std::uint32_t>(data[i]) << 16;
        out.push_back(kBase64Table[(v >> 18) & 0x3F]);
        out.push_back(kBase64Table[(v >> 12) & 0x3F]);
    } else if (remaining == 2) {
        const std::uint32_t v = (static_cast<std::uint32_t>(data[i]) << 16) |
                                (static_cast<std::uint32_t>(data[i + 1]) << 8);
        out.push_back(kBase64Table[(v >> 18) & 0x3F]);
        out.push_back(kBase64Table[(v >> 12) & 0x3F]);
        out.push_back(kBase64Table[(v >> 6) & 0x3F]);
    }
    return out;  // OpenSSH 指纹惯例：无填充（不追加 '='）
}

std::string fingerprintSha256(const unsigned char* hash, std::size_t len) {
    if (hash == nullptr || len == 0) {
        return {};
    }
    return std::string("SHA256:") + base64EncodeNoPadding(hash, len);
}

HostKeyState mapKnownHostsState(int libsshState) {
    switch (libsshState) {
    case SSH_KNOWN_HOSTS_OK:        return HostKeyState::Ok;
    case SSH_KNOWN_HOSTS_UNKNOWN:   return HostKeyState::Unknown;
    case SSH_KNOWN_HOSTS_NOT_FOUND: return HostKeyState::NotFound;
    case SSH_KNOWN_HOSTS_CHANGED:   return HostKeyState::Changed;
    case SSH_KNOWN_HOSTS_OTHER:     return HostKeyState::Other;
    default:                        return HostKeyState::Error;  // SSH_KNOWN_HOSTS_ERROR 等
    }
}

HostKeyDecision evaluateHostKey(HostKeyState state, bool userApproved) {
    switch (state) {
    case HostKeyState::Ok:
        return HostKeyDecision::Proceed;
    case HostKeyState::Unknown:
    case HostKeyState::NotFound:
        // TOFU：仅用户明确接受才放行（接受后调用方写 known_hosts）
        return userApproved ? HostKeyDecision::Proceed : HostKeyDecision::Abort;
    case HostKeyState::Changed:
    case HostKeyState::Other:
        // 防 MITM 硬阻断：密钥变更/类型不符一律中止，用户应答不能解锁
        (void)userApproved;
        return HostKeyDecision::Abort;
    case HostKeyState::Error:
        return HostKeyDecision::Abort;
    default:
        return HostKeyDecision::Abort;
    }
}

bool applyConnectOptions(ssh_session session, const ConnectOptions& options,
                         std::string& errorText) {
    if (session == nullptr) {
        errorText = "null session";
        return false;
    }
    if (options.host.empty()) {
        errorText = "empty host";
        return false;
    }

    struct SetCheck {
        ssh_session session;
        std::string* errorText;
        bool operator()(int rc, const char* what) {
            if (rc != SSH_OK) {
                *errorText = std::string("ssh_options_set(") + what + ") failed";
                return false;
            }
            return true;
        }
    } check{session, &errorText};

    if (!check(ssh_options_set(session, SSH_OPTIONS_HOST, options.host.c_str()), "HOST")) return false;

    const int port = options.port;
    if (!check(ssh_options_set(session, SSH_OPTIONS_PORT, &port), "PORT")) return false;

    if (!options.username.empty()) {
        if (!check(ssh_options_set(session, SSH_OPTIONS_USER, options.username.c_str()), "USER"))
            return false;
    }

    if (!options.knownHostsPath.empty()) {
        if (!check(ssh_options_set(session, SSH_OPTIONS_KNOWNHOSTS,
                                   options.knownHostsPath.c_str()), "KNOWNHOSTS"))
            return false;
    }

    // 勘误（0.12.2 实测）：StrictHostKeyChecking 为 int 选项。必须置 1：
    // 置 0（默认）时 ssh_session_is_known_server 对「任何文件都无匹配」谎报
    // SSH_KNOWN_HOSTS_OK，TOFU 校验被静默跳过（libssh-0.12.2 knownhosts.c 实证）。
    const int strictHostKeyCheck = 1;
    if (!check(ssh_options_set(session, SSH_OPTIONS_STRICTHOSTKEYCHECK, &strictHostKeyCheck),
               "STRICTHOSTKEYCHECK"))
        return false;

    if (options.connectTimeoutSec > 0) {
        const int timeoutSec = options.connectTimeoutSec;
        if (!check(ssh_options_set(session, SSH_OPTIONS_TIMEOUT, &timeoutSec), "TIMEOUT"))
            return false;
    }
    return true;
}

ConnectResult SessionOpener::connect(const ConnectOptions& options,
                                     const SecretProvider& getSecret,
                                     const HostKeyDecider& decideHostKey) {
    ConnectResult result;

    ssh_session raw = ssh_new();
    if (raw == nullptr) {
        result.errorText = "ssh_new failed";
        return result;
    }
    SshSessionGuard session(raw);

    SshEventGuard event(ssh_event_new());
    if (!event) {
        result.errorText = "ssh_event_new failed";
        return result;
    }

    // ---- 1. 选项 + 建连（阻塞态） ----
    if (!applyConnectOptions(session.get(), options, result.errorText)) {
        return result;
    }
    const int connectRc = ssh_connect(session.get());
    if (connectRc != SSH_OK) {
        result.errorText = "connect failed: " + sessionErrorText(session.get());
        return result;
    }

    // ---- 2. 主机密钥校验（TOFU，官方 examples/knownhosts.c 同构流程） ----
    ssh_key serverPubkey = nullptr;
    if (ssh_get_server_publickey(session.get(), &serverPubkey) != SSH_OK) {
        result.errorText = "ssh_get_server_publickey failed: " + sessionErrorText(session.get());
        return result;
    }
    unsigned char* hash = nullptr;
    std::size_t hashLen = 0;
    const int hashRc =
        ssh_get_publickey_hash(serverPubkey, SSH_PUBLICKEY_HASH_SHA256, &hash, &hashLen);
    ssh_key_free(serverPubkey);
    if (hashRc != SSH_OK || hash == nullptr) {
        result.errorText = "ssh_get_publickey_hash failed: " + sessionErrorText(session.get());
        return result;
    }
    result.hostKey.fingerprintSha256 = fingerprintSha256(hash, hashLen);
    ssh_clean_pubkey_hash(&hash);  // libssh 官方释放路径（非 free()）

    result.hostKey.state = mapKnownHostsState(ssh_session_is_known_server(session.get()));

    switch (result.hostKey.state) {
    case HostKeyState::Ok:
        break;  // 已知且匹配：放行
    case HostKeyState::Unknown:
    case HostKeyState::NotFound: {
        const bool approved = decideHostKey ? decideHostKey(result.hostKey) : false;
        if (evaluateHostKey(result.hostKey.state, approved) != HostKeyDecision::Proceed) {
            result.errorText = "host key rejected by user (TOFU)";
            return result;
        }
        if (ssh_session_update_known_hosts(session.get()) != SSH_OK) {
            result.errorText = "ssh_session_update_known_hosts failed: " +
                               sessionErrorText(session.get());
            return result;
        }
        break;
    }
    case HostKeyState::Changed:
    case HostKeyState::Other: {
        // 红色高危展示（UI 侧弹窗）；核心无条件中止——任何应答都不能解锁（防 MITM）
        if (decideHostKey) {
            (void)decideHostKey(result.hostKey);
        }
        result.errorText = (result.hostKey.state == HostKeyState::Changed)
                               ? "host key CHANGED - possible MITM, connection blocked"
                               : "host key type mismatch (OTHER) - possible MITM, connection blocked";
        return result;
    }
    case HostKeyState::Error:
    default:
        result.errorText = "host key check error: " + sessionErrorText(session.get());
        return result;
    }

    // ---- 3. 认证（阻塞态；顺序：显式私钥 → auto（默认密钥/Agent）→ 密码） ----
    // 注：Keyboard-Interactive（2FA）属 T2.2，此处不支持。
    std::string authError;

    auto tryPrivateKey = [&]() -> bool {
        if (options.privateKeyPath.empty()) {
            return false;
        }
        ssh_key priv = nullptr;
        const bool havePass = !options.privateKeyPassphrase.empty();
        const char* pass = havePass ? options.privateKeyPassphrase.c_str() : nullptr;
        int rc = ssh_pki_import_privkey_file(options.privateKeyPath.c_str(), pass, nullptr,
                                             nullptr, &priv);
        // 0.12.2 无「需要口令」专用错误码（SSH_ERR_* 族已移除）：无口令导入失败时，
        // 若有 UI 桥则询问一次口令并重试（对损坏密钥最多多问一次，可接受）。
        if (rc != SSH_OK && !havePass && getSecret) {
            AuthRequest req;
            req.kind = AuthKind::Passphrase;
            req.prompt = "passphrase for private key '" + options.privateKeyPath + "'";
            req.username = options.username;
            req.secretEcho = false;
            const AuthResponse resp = getSecret(req);
            if (resp.approved && !resp.secret.empty()) {
                rc = ssh_pki_import_privkey_file(options.privateKeyPath.c_str(),
                                                 resp.secret.c_str(), nullptr, nullptr, &priv);
            }
        }
        if (rc != SSH_OK || priv == nullptr) {
            authError = "private key import failed: " + sessionErrorText(session.get());
            return false;
        }
        rc = ssh_userauth_publickey(session.get(), nullptr, priv);
        ssh_key_free(priv);
        if (rc == SSH_AUTH_SUCCESS) {
            return true;
        }
        authError = "publickey auth failed (rc=" + std::to_string(rc) + "): " +
                    sessionErrorText(session.get());
        return false;
    };

    auto tryPassword = [&]() -> bool {
        std::string password = options.password;
        if (password.empty() && getSecret) {
            AuthRequest req;
            req.kind = AuthKind::Password;
            req.prompt = "password for '" + options.username + "@" + options.host + "'";
            req.username = options.username;
            req.secretEcho = false;
            const AuthResponse resp = getSecret(req);
            if (!resp.approved) {
                authError = "password prompt cancelled by user";
                return false;
            }
            password = resp.secret;
        }
        if (password.empty()) {
            return false;  // 无密码可试
        }
        const int rc = ssh_userauth_password(session.get(), nullptr, password.c_str());
        if (rc == SSH_AUTH_SUCCESS) {
            return true;
        }
        authError = "password auth failed (rc=" + std::to_string(rc) + "): " +
                    sessionErrorText(session.get());
        return false;
    };

    bool authenticated = tryPrivateKey();
    if (!authenticated) {
        // auto：libssh 默认密钥（~/.ssh/id_*）+ 系统 Agent（Windows 为命名管道/Pageant，
        // Phase 2 Spike 前可能不可用——失败静默落入密码路径）
        const int autoRc = ssh_userauth_publickey_auto(session.get(), nullptr, nullptr);
        if (autoRc == SSH_AUTH_SUCCESS) {
            authenticated = true;
        } else if (authError.empty()) {
            authError = "publickey_auto failed (rc=" + std::to_string(autoRc) + ")";
        }
    }
    if (!authenticated) {
        authenticated = tryPassword();
    }
    if (!authenticated) {
        result.errorText = authError.empty() ? "authentication failed" : authError;
        return result;
    }

    // ---- 4. 成功：session 仍处阻塞态，event 为空事件环，移交 SessionThread ----
    result.ok = true;
    result.session = std::move(session);
    result.event = std::move(event);
    return result;
}

} // namespace sshfm::core::ssh