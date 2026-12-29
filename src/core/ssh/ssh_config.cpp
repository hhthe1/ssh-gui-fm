#include "core/ssh/ssh_config.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <set>
#include <sstream>

namespace sshfm::core::ssh {

namespace {

std::string trim(const std::string& s) {
    std::size_t b = 0;
    std::size_t e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

std::string toLower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

/// "~" / "~/x" → 用户目录展开（Windows：USERPROFILE）。其余原样返回。
std::string expandTilde(const std::string& path) {
    if (path.empty() || path[0] != '~') {
        return path;
    }
#ifdef _WIN32
    char* buf = nullptr;
    size_t len = 0;
    if (_dupenv_s(&buf, &len, "USERPROFILE") != 0 || buf == nullptr) {
        return path;  // 环境缺失：原样返回（调用方容错）
    }
    std::string home(buf);
    std::free(buf);
#else
    const char* home = std::getenv("HOME");
    if (home == nullptr || home[0] == '\0') {
        return path;
    }
#endif
    if (path == "~") {
        return home;
    }
    if (path.size() > 1 && (path[1] == '/' || path[1] == '\\')) {
        return home + path.substr(1);
    }
    return path;  // ~user 形式：Phase 1 不展开
}

/// 拆分 "Key value" / "Key=value" → (keyword 小写, value)。无值 → value 空。
bool splitKeyword(const std::string& line, std::string& keyword, std::string& value) {
    std::size_t sep = line.find_first_of(" =\t");
    if (sep == std::string::npos) {
        return false;
    }
    keyword = toLower(line.substr(0, sep));
    value = trim(line.substr(sep + 1));
    // "Key=value" 形式：值可能再含 '='（如 IdentityFile 路径），仅首个分隔符生效
    if (sep == 0) {
        return false;
    }
    return true;
}

bool hasWildcard(const std::string& token) {
    return token.find('*') != std::string::npos || token.find('?') != std::string::npos;
}

} // namespace

std::vector<SshConfigHost> parseSshConfig(const std::string& configText) {
    std::vector<SshConfigHost> hosts;
    std::vector<std::size_t> activeBlocks;  // 当前 Host 行的全部别名块索引
    std::istringstream iss(configText);
    std::string line;

    while (std::getline(iss, line)) {
        const std::string t = trim(line);
        if (t.empty() || t[0] == '#') {
            continue;
        }
        std::string keyword;
        std::string value;
        if (!splitKeyword(t, keyword, value)) {
            continue;
        }

        if (keyword == "host") {
            activeBlocks.clear();
            // 多别名："Host a b c" → 每别名一块（Phase 1：通配模式跳过）
            std::istringstream aliases(value);
            std::string token;
            while (aliases >> token) {
                if (hasWildcard(token)) {
                    continue;  // 通配 Host：Phase 1 不支持（文档化）
                }
                hosts.push_back(SshConfigHost{});
                hosts.back().alias = token;
                hosts.back().hostName = token;  // 缺省 HostName = alias
                activeBlocks.push_back(hosts.size() - 1);
            }
            continue;
        }

        if (activeBlocks.empty()) {
            continue;  // Host 块外的关键字：忽略
        }

        if (keyword == "hostname") {
            if (!value.empty()) {
                for (std::size_t idx : activeBlocks) {
                    hosts[idx].hostName = value;
                }
            }
        } else if (keyword == "port") {
            // 非法值保持 22（OpenSSH 容错语义近似；文档化）
            try {
                const int port = std::stoi(value);
                if (port > 0 && port <= 65535) {
                    for (std::size_t idx : activeBlocks) {
                        hosts[idx].port = port;
                    }
                }
            } catch (const std::exception&) {
                // 忽略非法 Port
            }
        } else if (keyword == "user") {
            for (std::size_t idx : activeBlocks) {
                hosts[idx].user = value;
            }
        } else if (keyword == "identityfile") {
            if (!value.empty()) {
                const std::string expanded = expandTilde(value);
                for (std::size_t idx : activeBlocks) {
                    hosts[idx].identityFile = expanded;
                }
            }
        } else if (keyword == "proxyjump") {
            if (!value.empty() && toLower(value) != "none") {
                for (std::size_t idx : activeBlocks) {
                    hosts[idx].proxyJump = value;
                }
            }
        } else if (keyword == "hostkeyalias") {
            if (!value.empty()) {
                for (std::size_t idx : activeBlocks) {
                    hosts[idx].hostKeyAlias = value;
                }
            }
        }
        // 其余关键字（RemoteForward/ForwardAgent/...）忽略
    }
    return hosts;
}

bool parseJumpHopToken(const std::string& rawToken, JumpHopSpec& out) {
    out = JumpHopSpec{};
    std::string token = trim(rawToken);
    if (token.empty() || toLower(token) == "none") {
        return false;
    }

    // 拆分 user@rest（取最后一个 '@'，避免极端用户名问题）
    const std::size_t atPos = token.rfind('@');
    if (atPos != std::string::npos) {
        out.user = token.substr(0, atPos);
        token = token.substr(atPos + 1);
    }
    if (token.empty()) {
        return false;
    }

    // IPv6 字面量：[host]:port 或 [host]
    if (token.front() == '[') {
        const std::size_t closeBracket = token.find(']');
        if (closeBracket == std::string::npos) {
            return false;
        }
        out.host = token.substr(1, closeBracket - 1);
        if (closeBracket + 1 < token.size()) {
            if (token[closeBracket + 1] != ':') {
                return false;
            }
            const std::string portStr = token.substr(closeBracket + 2);
            try {
                const int port = std::stoi(portStr);
                if (port <= 0 || port > 65535) {
                    return false;
                }
                out.port = port;
            } catch (const std::exception&) {
                return false;
            }
        }
        return !out.host.empty();
    }

    // 普通 host[:port]（含多个 ':' 视为未加方括号的 IPv6 地址，不拆端口）
    const std::size_t firstColon = token.find(':');
    const std::size_t lastColon = token.rfind(':');
    if (firstColon != std::string::npos && firstColon == lastColon) {
        out.host = token.substr(0, firstColon);
        const std::string portStr = token.substr(firstColon + 1);
        try {
            const int port = std::stoi(portStr);
            if (port <= 0 || port > 65535) {
                return false;
            }
            out.port = port;
        } catch (const std::exception&) {
            return false;
        }
    } else {
        out.host = token;
    }
    return !out.host.empty();
}

namespace {

const SshConfigHost* findHostByAlias(const std::vector<SshConfigHost>& hosts,
                                     const std::string& alias) {
    for (const auto& h : hosts) {
        if (h.alias == alias) {
            return &h;
        }
    }
    return nullptr;
}

bool expandProxyJumpRecursive(const std::vector<SshConfigHost>& hosts,
                              const std::string& proxyJumpSpec,
                              std::set<std::string>& visiting,
                              std::vector<JumpHopSpec>& outHops,
                              std::string& errorText) {
    constexpr std::size_t kMaxHops = 16;
    std::istringstream iss(proxyJumpSpec);
    std::string rawPart;
    while (std::getline(iss, rawPart, ',')) {
        const std::string part = trim(rawPart);
        if (part.empty()) {
            continue;
        }
        if (toLower(part) == "none") {
            continue;
        }
        JumpHopSpec parsed;
        if (!parseJumpHopToken(part, parsed)) {
            errorText = "invalid ProxyJump entry: " + part;
            return false;
        }
        const SshConfigHost* matched = findHostByAlias(hosts, parsed.host);
        if (matched != nullptr) {
            if (visiting.count(matched->alias) != 0) {
                errorText = "cyclic ProxyJump detected at alias: " + matched->alias;
                return false;
            }
            visiting.insert(matched->alias);
            if (!matched->proxyJump.empty()) {
                if (!expandProxyJumpRecursive(hosts, matched->proxyJump, visiting, outHops,
                                              errorText)) {
                    visiting.erase(matched->alias);
                    return false;
                }
            }
            visiting.erase(matched->alias);

            JumpHopSpec hop;
            hop.host = matched->hostName.empty() ? matched->alias : matched->hostName;
            hop.port = matched->port;
            hop.user = !parsed.user.empty() ? parsed.user : matched->user;
            hop.identityFile = matched->identityFile;
            // 若令牌显式写了端口（如 alias:2222），以令牌端口为准
            const bool tokenHasExplicitPort =
                (part.find(':') != std::string::npos) && (parsed.port > 0);
            if (tokenHasExplicitPort) {
                hop.port = parsed.port;
            }
            outHops.push_back(std::move(hop));
        } else {
            outHops.push_back(std::move(parsed));
        }
        if (outHops.size() > kMaxHops) {
            errorText = "ProxyJump chain exceeds maximum depth (" + std::to_string(kMaxHops) + ")";
            return false;
        }
    }
    return true;
}

} // namespace

bool resolveProxyJumpChain(const std::vector<SshConfigHost>& hosts,
                           const std::string& proxyJumpSpec,
                           std::vector<JumpHopSpec>& outHops,
                           std::string& errorText) {
    outHops.clear();
    errorText.clear();
    const std::string spec = trim(proxyJumpSpec);
    if (spec.empty() || toLower(spec) == "none") {
        return true;
    }
    std::set<std::string> visiting;
    return expandProxyJumpRecursive(hosts, spec, visiting, outHops, errorText);
}

std::string defaultSshConfigPath() {
    std::string home;
#ifdef _WIN32
    char* buf = nullptr;
    size_t len = 0;
    if (_dupenv_s(&buf, &len, "USERPROFILE") == 0 && buf != nullptr) {
        home = buf;
        std::free(buf);
    }
#else
    if (const char* h = std::getenv("HOME")) {
        home = h;
    }
    if (home.empty()) {
        if (const char* h = std::getenv("USERPROFILE")) {
            home = h;
        }
    }
#endif
    if (home.empty()) {
        return {};
    }
    while (home.size() > 1 && (home.back() == '/' || home.back() == '\\')) {
        home.pop_back();
    }
    return home + "/.ssh/config";
}

} // namespace sshfm::core::ssh