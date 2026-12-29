#include "core/ssh/session_opener.hpp"

#include <libssh/libssh.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>
#include <utility>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#endif

namespace sshfm::core::ssh {

namespace {

// ------------------------------ base64（RFC 4648 标准表，无填充） ------------------------------

constexpr char kBase64Table[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string sessionErrorText(ssh_session session) {
    const char* e = ssh_get_error(session);
    return (e != nullptr && e[0] != '\0') ? std::string(e) : std::string("unknown libssh error");
}

#ifdef _WIN32
/// MSVC：getenv 已 C4996 弃用 → _dupenv_s（/W4 零告警口径）。
std::string getEnvVar(const char* name) {
    char* buf = nullptr;
    size_t bufSize = 0;
    if (_dupenv_s(&buf, &bufSize, name) != 0 || buf == nullptr) {
        return {};
    }
    std::string out(buf);
    std::free(buf);
    return out;
}
#endif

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

std::string defaultKnownHostsPath() {
    std::string home;
#ifdef _WIN32
    home = getEnvVar("USERPROFILE");
#else
    if (const char* h = std::getenv("HOME")) {
        home = h;
    }
    if (home.empty()) {
        if (const char* h = std::getenv("USERPROFILE")) {
            home = h;  // MSYS/Git-Bash 类环境回退
        }
    }
#endif
    if (home.empty()) {
        return {};
    }
    std::string base = std::move(home);
    // 去尾部重复分隔符（"C:\Users\x\" / "C:\Users\x\\"）
    while (base.size() > 1 && (base.back() == '/' || base.back() == '\\')) {
        base.pop_back();
    }
    return base + "/.ssh/known_hosts";
}

bool ensureParentDirectoryExists(const std::string& filePath, std::string& errorText) {
    try {
        const std::filesystem::path p(filePath);
        const std::filesystem::path parent = p.parent_path();
        if (parent.empty()) {
            errorText = "no parent directory for path: " + filePath;
            return false;
        }
        std::error_code ec;
        std::filesystem::create_directories(parent, ec);  // 已存在 → ec 为空（幂等）
        if (ec) {
            errorText = "create_directories(" + parent.string() + ") failed: " + ec.message();
            return false;
        }
        return true;
    } catch (const std::exception& e) {
        errorText = e.what();
        return false;
    }
}

#ifdef _WIN32
namespace {

bool ensureWinsockStarted(std::string& errorText) {
    static std::once_flag once;
    static int wsaRc = 0;
    std::call_once(once, [] {
        WSADATA wsa = {};
        wsaRc = WSAStartup(MAKEWORD(2, 2), &wsa);
    });
    if (wsaRc != 0) {
        errorText = "WSAStartup failed: " + std::to_string(wsaRc);
        return false;
    }
    return true;
}

bool createLoopbackSocketPair(SOCKET& clientOut, SOCKET& serverOut, std::string& errorText) {
    clientOut = INVALID_SOCKET;
    serverOut = INVALID_SOCKET;
    if (!ensureWinsockStarted(errorText)) {
        return false;
    }

    SOCKET listenSock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listenSock == INVALID_SOCKET) {
        errorText = "socket(listen) failed: " + std::to_string(WSAGetLastError());
        return false;
    }
    sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (bind(listenSock, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
        errorText = "bind(loopback) failed: " + std::to_string(WSAGetLastError());
        closesocket(listenSock);
        return false;
    }
    int addrLen = sizeof(addr);
    if (getsockname(listenSock, reinterpret_cast<sockaddr*>(&addr), &addrLen) == SOCKET_ERROR) {
        errorText = "getsockname(loopback) failed: " + std::to_string(WSAGetLastError());
        closesocket(listenSock);
        return false;
    }
    if (listen(listenSock, 1) == SOCKET_ERROR) {
        errorText = "listen(loopback) failed: " + std::to_string(WSAGetLastError());
        closesocket(listenSock);
        return false;
    }

    SOCKET clientSock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (clientSock == INVALID_SOCKET) {
        errorText = "socket(client) failed: " + std::to_string(WSAGetLastError());
        closesocket(listenSock);
        return false;
    }
    if (connect(clientSock, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) ==
        SOCKET_ERROR) {
        errorText = "connect(loopback) failed: " + std::to_string(WSAGetLastError());
        closesocket(clientSock);
        closesocket(listenSock);
        return false;
    }

    SOCKET serverSock = accept(listenSock, nullptr, nullptr);
    closesocket(listenSock);
    if (serverSock == INVALID_SOCKET) {
        errorText = "accept(loopback) failed: " + std::to_string(WSAGetLastError());
        closesocket(clientSock);
        return false;
    }

    const int noDelay = 1;
    setsockopt(clientSock, IPPROTO_TCP, TCP_NODELAY,
               reinterpret_cast<const char*>(&noDelay), sizeof(noDelay));
    setsockopt(serverSock, IPPROTO_TCP, TCP_NODELAY,
               reinterpret_cast<const char*>(&noDelay), sizeof(noDelay));

    u_long nonBlocking = 1;
    if (ioctlsocket(serverSock, FIONBIO, &nonBlocking) == SOCKET_ERROR) {
        errorText = "ioctlsocket(FIONBIO) failed: " + std::to_string(WSAGetLastError());
        closesocket(clientSock);
        closesocket(serverSock);
        return false;
    }

    clientOut = clientSock;
    serverOut = serverSock;
    return true;
}

bool sendAllNonBlocking(SOCKET sock, const char* data, std::size_t len,
                        const std::atomic_bool& stopFlag) {
    std::size_t sent = 0;
    while (sent < len && !stopFlag.load(std::memory_order_acquire)) {
        const int n = send(sock, data + sent, static_cast<int>(len - sent), 0);
        if (n > 0) {
            sent += static_cast<std::size_t>(n);
            continue;
        }
        const int wsaErr = WSAGetLastError();
        if (n == SOCKET_ERROR && wsaErr == WSAEWOULDBLOCK) {
            fd_set wfds;
            FD_ZERO(&wfds);
            FD_SET(sock, &wfds);
            timeval tv = {0, 10000};  // 10ms
            (void)select(0, nullptr, &wfds, nullptr, &tv);
            continue;
        }
        return false;
    }
    return sent == len;
}

bool writeAllChannel(ssh_channel ch, const char* data, std::size_t len,
                     const std::atomic_bool& stopFlag) {
    std::size_t written = 0;
    while (written < len && !stopFlag.load(std::memory_order_acquire)) {
        const int n = ssh_channel_write(ch, data + written, static_cast<uint32_t>(len - written));
        if (n > 0) {
            written += static_cast<std::size_t>(n);
            continue;
        }
        if (n == SSH_AGAIN) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            continue;
        }
        return false;
    }
    return written == len;
}

} // namespace

struct ProxyTunnel {
    SshSessionGuard session;
    SshEventGuard event;
    ssh_channel channel = nullptr;
    SOCKET serverSock = INVALID_SOCKET;
    std::atomic_bool stop{false};
    std::thread relayThread;

    void startRelay() {
        relayThread = std::thread([this] {
            std::array<char, 32768> sockBuf{};
            std::array<char, 32768> chanBuf{};
            while (!stop.load(std::memory_order_acquire)) {
                bool progressed = false;

                // 1) local loopback socket → remote direct-tcpip channel
                const int r = recv(serverSock, sockBuf.data(),
                                   static_cast<int>(sockBuf.size()), 0);
                if (r > 0) {
                    progressed = true;
                    if (!writeAllChannel(channel, sockBuf.data(),
                                         static_cast<std::size_t>(r), stop)) {
                        break;
                    }
                } else if (r == 0) {
                    if (channel != nullptr) {
                        (void)ssh_channel_send_eof(channel);
                    }
                    break;
                } else {
                    const int wsaErr = WSAGetLastError();
                    if (wsaErr != WSAEWOULDBLOCK) {
                        break;
                    }
                }

                // 2) remote direct-tcpip channel → local loopback socket
                const int c = ssh_channel_read_nonblocking(
                    channel, chanBuf.data(), static_cast<uint32_t>(chanBuf.size()), 0);
                if (c > 0) {
                    progressed = true;
                    if (!sendAllNonBlocking(serverSock, chanBuf.data(),
                                            static_cast<std::size_t>(c), stop)) {
                        break;
                    }
                } else if (c == SSH_ERROR) {
                    break;
                } else if (c == 0 && (ssh_channel_is_eof(channel) ||
                                      ssh_channel_is_closed(channel))) {
                    shutdown(serverSock, SD_SEND);
                    break;
                }

                if (!progressed) {
                    fd_set rfds;
                    FD_ZERO(&rfds);
                    FD_SET(serverSock, &rfds);
                    const socket_t sshFd = ssh_get_fd(session.get());
                    if (sshFd != SSH_INVALID_SOCKET) {
                        FD_SET(sshFd, &rfds);
                    }
                    timeval tv = {0, 10000};  // 10ms，0% CPU 且双向即时唤醒
                    (void)select(0, &rfds, nullptr, nullptr, &tv);
                }
            }
        });
    }

    ~ProxyTunnel() {
        stop.store(true, std::memory_order_release);
        if (serverSock != INVALID_SOCKET) {
            shutdown(serverSock, SD_BOTH);
            closesocket(serverSock);
            serverSock = INVALID_SOCKET;
        }
        if (relayThread.joinable()) {
            relayThread.join();
        }
        if (channel != nullptr) {
            ssh_channel_send_eof(channel);
            ssh_channel_close(channel);
            ssh_channel_free(channel);
            channel = nullptr;
        }
        if (session) {
            ssh_disconnect(session.get());
        }
        event.reset();
        session.reset();
    }
};
#else
struct ProxyTunnel {};
#endif

void ProxyTunnelDeleter::operator()(ProxyTunnel* tunnel) const noexcept {
    delete tunnel;
}

namespace {

std::string toLowerAscii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

/// 按 OpenSSH HostKeyAlias 直接校验 known_hosts：
/// libssh 0.12.2 无 SSH_OPTIONS_HOSTKEYALIAS，且 ssh_options_set(SSH_OPTIONS_HOST, ...)
/// 会调用 ssh_check_hostname_syntax()，拒绝含下划线 '_' 的别名（如 host_a / host_b），
/// 导致静默回退到真实 IP（192.0.2.2）并误报 CHANGED。
/// 直接使用 ssh_known_hosts_parse_line() 可支持下划线、逗号列表、通配符与 |1| 哈希项。
HostKeyState checkKnownHostsByAlias(const std::string& knownHostsPath,
                                    const std::string& hostKeyAlias,
                                    ssh_key serverPubkey,
                                    std::string& errorText) {
    if (knownHostsPath.empty()) {
        errorText = "known_hosts path is empty";
        return HostKeyState::Error;
    }
    std::error_code ec;
    if (!std::filesystem::exists(knownHostsPath, ec)) {
        return HostKeyState::NotFound;
    }
    std::ifstream in(knownHostsPath, std::ios::binary);
    if (!in) {
        errorText = "failed to open known_hosts: " + knownHostsPath;
        return HostKeyState::Error;
    }

    const std::string aliasLower = toLowerAscii(hostKeyAlias);
    HostKeyState found = HostKeyState::Unknown;
    std::string line;
    while (std::getline(in, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
            line.pop_back();
        }
        std::size_t pos = 0;
        while (pos < line.size() && std::isspace(static_cast<unsigned char>(line[pos]))) {
            ++pos;
        }
        if (pos >= line.size() || line[pos] == '#' || line[pos] == '@') {
            continue;
        }
        struct ssh_knownhosts_entry* entry = nullptr;
        const int rc = ssh_known_hosts_parse_line(aliasLower.c_str(), line.c_str() + pos, &entry);
        if (rc == SSH_AGAIN || rc != SSH_OK || entry == nullptr) {
            continue;
        }
        if (entry->publickey != nullptr) {
            if (ssh_key_cmp(serverPubkey, entry->publickey, SSH_KEY_CMP_PUBLIC) == 0) {
                found = HostKeyState::Ok;
                ssh_knownhosts_entry_free(entry);
                break;
            }
            if (ssh_key_type(serverPubkey) == ssh_key_type(entry->publickey)) {
                found = HostKeyState::Changed;
            } else if (found != HostKeyState::Changed) {
                found = HostKeyState::Other;
            }
        }
        ssh_knownhosts_entry_free(entry);
    }
    return found;
}

bool appendKnownHostsEntryByAlias(ssh_session session,
                                  const std::string& knownHostsPath,
                                  const std::string& hostKeyAlias,
                                  std::string& errorText) {
    char* exported = nullptr;
    if (ssh_session_export_known_hosts_entry(session, &exported) != SSH_OK || exported == nullptr) {
        errorText = "ssh_session_export_known_hosts_entry failed: " + sessionErrorText(session);
        return false;
    }
    std::string entryLine(exported);
    ssh_string_free_char(exported);

    const std::size_t sp = entryLine.find(' ');
    if (sp == std::string::npos) {
        errorText = "unexpected exported known_hosts entry format";
        return false;
    }
    std::string outLine = toLowerAscii(hostKeyAlias) + entryLine.substr(sp);
    if (outLine.empty() || outLine.back() != '\n') {
        outLine.push_back('\n');
    }

    // 若现有文件末尾缺少换行，先补换行避免两条记录粘在同一行
    bool needLeadingNewline = false;
    {
        std::ifstream check(knownHostsPath, std::ios::binary | std::ios::ate);
        if (check && check.tellg() > 0) {
            check.seekg(-1, std::ios::end);
            char last = '\n';
            if (check.get(last) && last != '\n') {
                needLeadingNewline = true;
            }
        }
    }

    std::ofstream out(knownHostsPath, std::ios::binary | std::ios::app);
    if (!out) {
        errorText = "failed to write known_hosts: " + knownHostsPath;
        return false;
    }
    if (needLeadingNewline) {
        out.put('\n');
    }
    out.write(outLine.data(), static_cast<std::streamsize>(outLine.size()));
    if (!out.good()) {
        errorText = "failed to flush known_hosts: " + knownHostsPath;
        return false;
    }
    return true;
}

std::string hopLabel(const ConnectOptions& opts) {
    const std::string userPart = opts.username.empty() ? std::string() : (opts.username + "@");
    return userPart + opts.host + ":" + std::to_string(opts.port);
}

#ifdef _WIN32
bool buildForwardTunnel(SshSessionGuard& jumpSession, SshEventGuard& jumpEvent,
                        const std::string& nextHost, int nextPort,
                        SOCKET& nextClientSockOut, ProxyTunnelPtr& tunnelOut,
                        std::string& errorText) {
    SOCKET clientSock = INVALID_SOCKET;
    SOCKET serverSock = INVALID_SOCKET;
    if (!createLoopbackSocketPair(clientSock, serverSock, errorText)) {
        return false;
    }

    ssh_channel ch = ssh_channel_new(jumpSession.get());
    if (ch == nullptr) {
        closesocket(clientSock);
        closesocket(serverSock);
        errorText = "ssh_channel_new(forward) failed: " + sessionErrorText(jumpSession.get());
        return false;
    }
    const int rc = ssh_channel_open_forward(ch, nextHost.c_str(), nextPort, "127.0.0.1", 0);
    if (rc != SSH_OK) {
        ssh_channel_free(ch);
        closesocket(clientSock);
        closesocket(serverSock);
        errorText = "ssh_channel_open_forward(" + nextHost + ":" + std::to_string(nextPort) +
                    ") failed: " + sessionErrorText(jumpSession.get());
        return false;
    }

    ProxyTunnelPtr tunnel(new ProxyTunnel());
    tunnel->session = std::move(jumpSession);
    tunnel->event = std::move(jumpEvent);
    tunnel->channel = ch;
    tunnel->serverSock = serverSock;
    tunnel->startRelay();

    nextClientSockOut = clientSock;
    tunnelOut = std::move(tunnel);
    return true;
}
#endif

ConnectResult connectSingleHop(const ConnectOptions& effective,
                               const SecretProvider& getSecret,
                               const HostKeyDecider& decideHostKey,
                               bool isJumpHop = false
#ifdef _WIN32
                               ,
                               SOCKET overrideFd = INVALID_SOCKET
#endif
) {
    ConnectResult result;

    ssh_session raw = ssh_new();
    if (raw == nullptr) {
#ifdef _WIN32
        if (overrideFd != INVALID_SOCKET) closesocket(overrideFd);
#endif
        result.errorText = "ssh_new failed";
        return result;
    }
    SshSessionGuard session(raw);

    SshEventGuard event(ssh_event_new());
    if (!event) {
#ifdef _WIN32
        if (overrideFd != INVALID_SOCKET) closesocket(overrideFd);
#endif
        result.errorText = "ssh_event_new failed";
        return result;
    }

    // ---- 1. 选项 + 建连（阻塞态） ----
    if (!applyConnectOptions(session.get(), effective, result.errorText)) {
#ifdef _WIN32
        if (overrideFd != INVALID_SOCKET) closesocket(overrideFd);
#endif
        return result;
    }
#ifdef _WIN32
    if (overrideFd != INVALID_SOCKET) {
        // SSH_OPTIONS_FD 接管 socket 所有权（libssh 在 disconnect/free 时关闭）；
        // SSH_OPTIONS_HOST/PORT 仍保持真实目标，确保 known_hosts 按真实主机校验。
        socket_t fd = overrideFd;
        if (ssh_options_set(session.get(), SSH_OPTIONS_FD, &fd) != SSH_OK) {
            closesocket(overrideFd);
            result.errorText = "ssh_options_set(FD) failed";
            return result;
        }
    }
#endif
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
    if (hashRc != SSH_OK || hash == nullptr) {
        ssh_key_free(serverPubkey);
        result.errorText = "ssh_get_publickey_hash failed: " + sessionErrorText(session.get());
        return result;
    }
    result.hostKey.fingerprintSha256 = fingerprintSha256(hash, hashLen);
    ssh_clean_pubkey_hash(&hash);  // libssh 官方释放路径（非 free()）

    // OpenSSH HostKeyAlias：非空时绕开 SSH_OPTIONS_HOST（会拒绝下划线如 host_a），
    // 直接按 alias 解析 known_hosts 并比对公钥。
    const bool useHostKeyAlias = !effective.hostKeyAlias.empty();
    if (useHostKeyAlias) {
        std::string checkErr;
        result.hostKey.state = checkKnownHostsByAlias(
            effective.knownHostsPath, effective.hostKeyAlias, serverPubkey, checkErr);
        if (result.hostKey.state == HostKeyState::Error) {
            ssh_key_free(serverPubkey);
            result.errorText = "host key check error: " + checkErr;
            return result;
        }
    } else {
        result.hostKey.state = mapKnownHostsState(ssh_session_is_known_server(session.get()));
    }
    ssh_key_free(serverPubkey);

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
        if (useHostKeyAlias) {
            std::string writeErr;
            if (!appendKnownHostsEntryByAlias(session.get(), effective.knownHostsPath,
                                              effective.hostKeyAlias, writeErr)) {
                result.errorText = writeErr;
                return result;
            }
        } else if (ssh_session_update_known_hosts(session.get()) != SSH_OK) {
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
    std::string authError;

    auto tryPrivateKey = [&]() -> bool {
        if (effective.privateKeyPath.empty()) {
            return false;
        }
        ssh_key priv = nullptr;
        const bool havePass = !effective.privateKeyPassphrase.empty();
        const char* pass = havePass ? effective.privateKeyPassphrase.c_str() : nullptr;
        int rc = ssh_pki_import_privkey_file(effective.privateKeyPath.c_str(), pass, nullptr,
                                             nullptr, &priv);
        if (rc != SSH_OK && !havePass && getSecret) {
            AuthRequest req;
            req.kind = AuthKind::Passphrase;
            req.prompt = "passphrase for private key '" + effective.privateKeyPath + "'";
            req.username = effective.username;
            req.secretEcho = false;
            const AuthResponse resp = getSecret(req);
            if (resp.approved && !resp.secret.empty()) {
                rc = ssh_pki_import_privkey_file(effective.privateKeyPath.c_str(),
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
        std::string password = effective.password;
        if (!password.empty()) {
            const int rc = ssh_userauth_password(session.get(), nullptr, password.c_str());
            if (rc == SSH_AUTH_SUCCESS) {
                return true;
            }
            authError = "password auth failed (rc=" + std::to_string(rc) + "): " +
                        sessionErrorText(session.get());
            password.clear();  // 已存密码失效（如远端改密），回退询问一次用户
        }
        if (password.empty() && getSecret) {
            AuthRequest req;
            req.kind = AuthKind::Password;
            req.prompt = "password for '" + effective.username + "@" + effective.host + "'";
            req.username = effective.username;
            req.host = effective.host;
            req.port = effective.port;
            req.isJumpHop = isJumpHop;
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

    // ---- 4. 成功：session 仍处阻塞态，event 为空事件环 ----
    result.ok = true;
    result.session = std::move(session);
    result.event = std::move(event);
    return result;
}

} // namespace

ConnectResult SessionOpener::connect(const ConnectOptions& options,
                                     const SecretProvider& getSecret,
                                     const HostKeyDecider& decideHostKey) {
    ConnectResult result;

    // ---- 0. known_hosts 显式路径（T1.5 实机 Bug 修复）----
    ConnectOptions effective = options;
    if (effective.knownHostsPath.empty() && !effective.host.empty()) {
        effective.knownHostsPath = defaultKnownHostsPath();
        if (effective.knownHostsPath.empty()) {
            result.errorText =
                "cannot resolve default known_hosts path (USERPROFILE/HOME not set)";
            return result;
        }
        std::string dirErr;
        if (!ensureParentDirectoryExists(effective.knownHostsPath, dirErr)) {
            result.errorText = "known_hosts directory setup failed: " + dirErr;
            return result;
        }
    }

    // ---- 单跳直连（无 ProxyJump）----
    if (effective.proxyJumps.empty()) {
        return connectSingleHop(effective, getSecret, decideHostKey);
    }

#ifndef _WIN32
    result.errorText = "multi-hop ProxyJump is only implemented on Windows in this build";
    return result;
#else
    // ---- 多跳串联：依次建立跳板 → direct-tcpip 隧道 → 目标会话 ----
    std::vector<ProxyTunnelPtr> tunnels;
    const std::size_t totalLegs = effective.proxyJumps.size() + 1;

    auto makeHopOptions = [&](const JumpHop& hop) {
        ConnectOptions ho;
        ho.host = hop.host;
        ho.port = hop.port;
        ho.username = hop.username;
        ho.password = hop.password;
        ho.privateKeyPath = hop.privateKeyPath;
        ho.privateKeyPassphrase = hop.privateKeyPassphrase;
        ho.knownHostsPath = effective.knownHostsPath;
        ho.connectTimeoutSec = effective.connectTimeoutSec;
        return ho;
    };

    auto unwindTunnels = [&]() {
        while (!tunnels.empty()) {
            tunnels.pop_back();  // 严格逆序拆除：末跳 → 首跳
        }
    };

    // 第 0 跳：直连
    ConnectOptions firstHop = makeHopOptions(effective.proxyJumps.front());
    ConnectResult prev = connectSingleHop(firstHop, getSecret, decideHostKey, true);
    if (!prev.ok) {
        result.errorText = "[hop 1/" + std::to_string(totalLegs) + " " +
                           hopLabel(firstHop) + "] " + prev.errorText;
        result.hostKey = prev.hostKey;
        return result;
    }

    for (std::size_t i = 1; i < totalLegs; ++i) {
        if (effective.cancel != nullptr && effective.cancel->load(std::memory_order_acquire)) {
            if (prev.session) ssh_disconnect(prev.session.get());
            prev.event.reset();
            prev.session.reset();
            unwindTunnels();
            result.errorText = "connect cancelled by user";
            return result;
        }
        const bool isTarget = (i == effective.proxyJumps.size());
        ConnectOptions nextOpts =
            isTarget ? effective : makeHopOptions(effective.proxyJumps[i]);

        SOCKET nextClientSock = INVALID_SOCKET;
        ProxyTunnelPtr tunnel;
        std::string tunnelErr;
        if (!buildForwardTunnel(prev.session, prev.event, nextOpts.host, nextOpts.port,
                                nextClientSock, tunnel, tunnelErr)) {
            if (prev.session) ssh_disconnect(prev.session.get());
            prev.event.reset();
            prev.session.reset();
            unwindTunnels();
            result.errorText = "[tunnel " + std::to_string(i) + "/" + std::to_string(totalLegs) +
                               " -> " + hopLabel(nextOpts) + "] " + tunnelErr;
            return result;
        }
        tunnels.push_back(std::move(tunnel));

        ConnectResult next =
            connectSingleHop(nextOpts, getSecret, decideHostKey, !isTarget, nextClientSock);
        if (!next.ok) {
            unwindTunnels();
            result.errorText = "[hop " + std::to_string(i + 1) + "/" + std::to_string(totalLegs) +
                               " " + hopLabel(nextOpts) + "] " + next.errorText;
            result.hostKey = next.hostKey;
            return result;
        }
        prev = std::move(next);
    }

    prev.proxyTunnels = std::move(tunnels);
    return prev;
#endif
}

} // namespace sshfm::core::ssh
