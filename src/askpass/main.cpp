// ============================================================================
// sshfm-askpass — 零依赖轻量 SSH_ASKPASS 辅助程序（Windows 原生控制台）
//
// 仅从内存环境变量读取凭据（磁盘零明文）：
//   - SSHFM_ASKPASS_MAP: 格式为 "b64(user@host):b64(secret);..."（纯 ASCII，
//     免疫一切 PowerShell / cmd.exe / 代码页转义问题）
//   - SSHFM_ASKPASS_PW_B64: 单目标回退密码（Base64 UTF-8）
//
// 按 OpenSSH 传入的 prompt（argv[1]）匹配：
//   1. 非 password 提示（如主机密钥 yes/no 确认）直接退出码 1，绝不误填密码；
//   2. 在非 [a-z0-9._-] 边界处不区分大小写匹配 user@host，最长键优先；
//   3. 以二进制模式原样输出 UTF-8 密码字节至 stdout 并退出码 0。
// ============================================================================

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#endif

namespace {

int b64Value(unsigned char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

std::string base64Decode(const std::string& input) {
    std::string out;
    out.reserve((input.size() * 3) / 4);
    std::uint32_t buf = 0;
    int bits = 0;
    for (unsigned char ch : input) {
        if (ch == '=') break;
        const int v = b64Value(ch);
        if (v < 0) continue;
        buf = (buf << 6) | static_cast<std::uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<char>((buf >> bits) & 0xFFu));
        }
    }
    return out;
}

std::string toLowerAscii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

bool isHostChar(char c) {
    const unsigned char u = static_cast<unsigned char>(c);
    return (u >= 'a' && u <= 'z') || (u >= '0' && u <= '9') ||
           c == '.' || c == '_' || c == '-';
}

#ifdef _WIN32
std::string getEnvUtf8(const wchar_t* name) {
    const DWORD need = GetEnvironmentVariableW(name, nullptr, 0);
    if (need == 0) {
        return {};
    }
    std::wstring buf(static_cast<std::size_t>(need), L'\0');
    const DWORD got = GetEnvironmentVariableW(name, buf.data(), need);
    if (got == 0) {
        return {};
    }
    buf.resize(static_cast<std::size_t>(got));
    const int utf8Len = WideCharToMultiByte(CP_UTF8, 0, buf.data(),
                                            static_cast<int>(buf.size()),
                                            nullptr, 0, nullptr, nullptr);
    if (utf8Len <= 0) {
        return {};
    }
    std::string out(static_cast<std::size_t>(utf8Len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, buf.data(), static_cast<int>(buf.size()),
                        out.data(), utf8Len, nullptr, nullptr);
    return out;
}

std::string wideToUtf8(const wchar_t* text) {
    if (text == nullptr || text[0] == L'\0') {
        return {};
    }
    const int utf8Len = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    if (utf8Len <= 1) {
        return {};
    }
    std::string out(static_cast<std::size_t>(utf8Len - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), utf8Len - 1, nullptr, nullptr);
    return out;
}
#else
std::string getEnvUtf8(const char* name) {
    const char* v = std::getenv(name);
    return (v != nullptr) ? std::string(v) : std::string();
}
#endif

int resolveAndWrite(const std::string& prompt) {
    const std::string promptLower = toLowerAscii(prompt);
    if (promptLower.find("password") == std::string::npos) {
        return 1;
    }

#ifdef _WIN32
    const std::string mapRaw = getEnvUtf8(L"SSHFM_ASKPASS_MAP");
#else
    const std::string mapRaw = getEnvUtf8("SSHFM_ASKPASS_MAP");
#endif
    if (!mapRaw.empty()) {
        std::size_t bestLen = 0;
        std::string bestSecret;
        bool matched = false;

        std::size_t start = 0;
        while (start < mapRaw.size()) {
            const std::size_t semi = mapRaw.find(';', start);
            const std::size_t end = (semi == std::string::npos) ? mapRaw.size() : semi;
            const std::string item = mapRaw.substr(start, end - start);
            const std::size_t colon = item.find(':');
            if (colon != std::string::npos && colon > 0 && colon + 1 < item.size()) {
                const std::string keyLower = toLowerAscii(base64Decode(item.substr(0, colon)));
                if (!keyLower.empty()) {
                    std::size_t pos = promptLower.find(keyLower);
                    while (pos != std::string::npos) {
                        const std::size_t after = pos + keyLower.size();
                        const bool okL = (pos == 0) || !isHostChar(promptLower[pos - 1]);
                        const bool okR =
                            (after >= promptLower.size()) || !isHostChar(promptLower[after]);
                        if (okL && okR && keyLower.size() > bestLen) {
                            bestLen = keyLower.size();
                            bestSecret = base64Decode(item.substr(colon + 1));
                            matched = true;
                            break;
                        }
                        pos = promptLower.find(keyLower, pos + 1);
                    }
                }
            }
            if (semi == std::string::npos) break;
            start = semi + 1;
        }

        if (matched && !bestSecret.empty()) {
#ifdef _WIN32
            (void)_setmode(_fileno(stdout), _O_BINARY);
#endif
            std::fwrite(bestSecret.data(), 1, bestSecret.size(), stdout);
            std::fflush(stdout);
            return 0;
        }
    }

#ifdef _WIN32
    const std::string singleB64 = getEnvUtf8(L"SSHFM_ASKPASS_PW_B64");
#else
    const std::string singleB64 = getEnvUtf8("SSHFM_ASKPASS_PW_B64");
#endif
    if (!singleB64.empty()) {
        const std::string secret = base64Decode(singleB64);
        if (!secret.empty()) {
#ifdef _WIN32
            (void)_setmode(_fileno(stdout), _O_BINARY);
#endif
            std::fwrite(secret.data(), 1, secret.size(), stdout);
            std::fflush(stdout);
            return 0;
        }
    }

    return 1;
}

} // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t* argv[]) {
    const std::string prompt = (argc >= 2) ? wideToUtf8(argv[1]) : std::string();
    return resolveAndWrite(prompt);
}
#else
int main(int argc, char* argv[]) {
    const std::string prompt = (argc >= 2 && argv[1] != nullptr) ? std::string(argv[1]) : std::string();
    return resolveAndWrite(prompt);
}
#endif
