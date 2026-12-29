#include "core/ssh/remote_exec.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>

namespace sshfm::core::ssh {

namespace {

class ExecChannelGuard {
public:
    explicit ExecChannelGuard(ssh_channel ch = nullptr) : ch_(ch) {}
    ~ExecChannelGuard() { reset(); }

    ExecChannelGuard(const ExecChannelGuard&) = delete;
    ExecChannelGuard& operator=(const ExecChannelGuard&) = delete;

    ssh_channel get() const noexcept { return ch_; }
    explicit operator bool() const noexcept { return ch_ != nullptr; }

    void reset(ssh_channel next = nullptr) noexcept {
        if (ch_ != nullptr) {
            if (ssh_channel_is_open(ch_)) {
                (void)ssh_channel_send_eof(ch_);
                (void)ssh_channel_close(ch_);
            }
            ssh_channel_free(ch_);
        }
        ch_ = next;
    }

private:
    ssh_channel ch_ = nullptr;
};

void appendCapped(std::string& dst, const char* data, std::size_t len, std::size_t cap) {
    if (dst.size() >= cap || len == 0) {
        return;
    }
    const std::size_t room = cap - dst.size();
    dst.append(data, len < room ? len : room);
}

std::string safeZipArg(std::string_view name) {
    if (!name.empty() && name.front() == '-') {
        std::string prefixed("./");
        prefixed.append(name);
        return shellQuotePosix(prefixed);
    }
    return shellQuotePosix(name);
}

std::string toLowerAscii(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

bool endsWith(std::string_view s, std::string_view suffix) {
    return s.size() >= suffix.size() &&
           s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

std::string_view matchedArchiveSuffix(std::string_view lowerName) {
    constexpr std::string_view kSuffixes[] = {
        ".tar.gz", ".tar.bz2", ".tar.xz", ".tar.zst",
        ".tgz",    ".tbz2",    ".txz",    ".tar",    ".zip",
    };
    for (std::string_view suf : kSuffixes) {
        if (endsWith(lowerName, suf) && lowerName.size() > suf.size()) {
            return suf;
        }
    }
    return {};
}

void drainStreamNonBlocking(ssh_channel ch, int isStderr, std::string& out,
                            std::size_t maxBytes, bool& gotData) {
    std::array<char, 8192> buf{};
    for (;;) {
        const int avail = ssh_channel_poll(ch, isStderr);
        if (avail <= 0) {
            break;
        }
        const std::uint32_t want =
            static_cast<std::uint32_t>(avail) < buf.size()
                ? static_cast<std::uint32_t>(avail)
                : static_cast<std::uint32_t>(buf.size());
        const int n = ssh_channel_read_nonblocking(ch, buf.data(), want, isStderr);
        if (n <= 0) {
            break;
        }
        gotData = true;
        appendCapped(out, buf.data(), static_cast<std::size_t>(n), maxBytes);
    }
}

} // namespace

std::string shellQuotePosix(std::string_view arg) {
    std::string out;
    out.reserve(arg.size() + 2);
    out.push_back('\'');
    for (char c : arg) {
        if (c == '\'') {
            out.append("'\\''");
        } else {
            out.push_back(c);
        }
    }
    out.push_back('\'');
    return out;
}

std::string buildRemoteZipCommand(const std::string& workingDir,
                                  const std::string& archiveName,
                                  const std::vector<std::string>& itemNames) {
    if (workingDir.empty() || archiveName.empty() || itemNames.empty()) {
        return {};
    }
    std::string cmd = "cd -- ";
    cmd += shellQuotePosix(workingDir);
    cmd += " && zip -r ";
    cmd += safeZipArg(archiveName);
    cmd += " --";
    for (const std::string& name : itemNames) {
        if (name.empty()) {
            return {};
        }
        cmd.push_back(' ');
        cmd += shellQuotePosix(name);
    }
    return cmd;
}

bool isExtractableArchiveName(std::string_view fileName) {
    return !matchedArchiveSuffix(toLowerAscii(fileName)).empty();
}

std::string defaultExtractDirName(std::string_view archiveName) {
    const std::string lower = toLowerAscii(archiveName);
    const std::string_view suf = matchedArchiveSuffix(lower);
    if (!suf.empty() && archiveName.size() > suf.size()) {
        return std::string(archiveName.substr(0, archiveName.size() - suf.size()));
    }
    return "extracted";
}

std::string buildRemoteExtractCommand(const std::string& workingDir,
                                      const std::string& archiveName,
                                      const std::string& targetDir) {
    if (workingDir.empty() || archiveName.empty() || targetDir.empty()) {
        return {};
    }
    const std::string lower = toLowerAscii(archiveName);
    const std::string_view suf = matchedArchiveSuffix(lower);
    if (suf.empty()) {
        return {};
    }
    const bool extractHere = (targetDir == ".");
    std::string cmd = "cd -- ";
    cmd += shellQuotePosix(workingDir);
    if (!extractHere) {
        cmd += " && mkdir -p -- ";
        cmd += safeZipArg(targetDir);
    }
    cmd += " && ";
    const std::string quotedArchive = safeZipArg(archiveName);
    if (suf == ".zip") {
        cmd += "unzip -o ";
        cmd += quotedArchive;
        if (!extractHere) {
            cmd += " -d ";
            cmd += safeZipArg(targetDir);
        }
    } else {
        if (suf == ".tar.gz" || suf == ".tgz") {
            cmd += "tar -xzf ";
        } else if (suf == ".tar.bz2" || suf == ".tbz2") {
            cmd += "tar -xjf ";
        } else if (suf == ".tar.xz" || suf == ".txz") {
            cmd += "tar -xJf ";
        } else if (suf == ".tar.zst") {
            cmd += "tar --zstd -xf ";
        } else {
            cmd += "tar -xf ";
        }
        cmd += quotedArchive;
        if (!extractHere) {
            cmd += " -C ";
            cmd += safeZipArg(targetDir);
        }
    }
    return cmd;
}

namespace {

std::string escapeFindInamePattern(std::string_view pattern) {
    std::string out;
    out.reserve(pattern.size() + 4);
    for (char c : pattern) {
        if (c == '\\' || c == '*' || c == '?' || c == '[' || c == ']') {
            out.push_back('\\');
        }
        out.push_back(c);
    }
    return out;
}

} // namespace

std::string buildRemoteFindCommand(const std::string& workingDir,
                                   const std::string& pattern,
                                   int maxDepth,
                                   int maxResults) {
    if (workingDir.empty() || pattern.empty()) {
        return {};
    }
    const int depth = std::clamp(maxDepth, 1, 32);
    const int limit = std::clamp(maxResults, 1, 5000);
    const std::string glob = "*" + escapeFindInamePattern(pattern) + "*";
    std::string cmd = "cd -- ";
    cmd += shellQuotePosix(workingDir);
    cmd += " && find . -maxdepth ";
    cmd += std::to_string(depth);
    cmd += " -iname ";
    cmd += shellQuotePosix(glob);
    cmd += " 2>/dev/null | head -n ";
    cmd += std::to_string(limit);
    return cmd;
}

RemoteExecResult runRemoteExec(SessionContext& ctx,
                               const std::string& command,
                               const std::atomic_bool* cancel,
                               std::size_t maxOutputBytes) {
    RemoteExecResult res;
    if (ctx.session() == nullptr) {
        res.errorText = "ssh session is null";
        return res;
    }
    if (command.empty()) {
        res.errorText = "empty remote command";
        return res;
    }

    ExecChannelGuard channel;
    // 1. 建立 exec channel 并发送命令（短阻塞事务）
    {
        std::string err;
        const TaskStatus st = ctx.runBlocking([&] {
            ssh_channel raw = ssh_channel_new(ctx.session());
            if (raw == nullptr) {
                err = "ssh_channel_new failed";
                return TaskStatus::error(0, err);
            }
            channel.reset(raw);
            if (ssh_channel_open_session(channel.get()) != SSH_OK) {
                const char* se = ssh_get_error(ctx.session());
                err = std::string("ssh_channel_open_session failed: ") +
                      (se != nullptr ? se : "unknown");
                return TaskStatus::error(0, err);
            }
            if (ssh_channel_request_exec(channel.get(), command.c_str()) != SSH_OK) {
                const char* se = ssh_get_error(ctx.session());
                err = std::string("ssh_channel_request_exec failed: ") +
                      (se != nullptr ? se : "unknown");
                return TaskStatus::error(0, err);
            }
            return TaskStatus::success();
        });
        if (!st.ok()) {
            res.errorText = err.empty() ? st.message : err;
            return res;
        }
    }

    // 2. 非阻塞轮询 stdout/stderr，空闲时让出 dopoll + Control burst（不卡浏览）
    bool finished = false;
    bool pollError = false;
    std::string pollErrText;
    while (!finished) {
        if (cancel != nullptr && cancel->load(std::memory_order_acquire)) {
            res.cancelled = true;
            (void)ctx.runBlocking([&] {
                channel.reset();
                return TaskStatus::success();
            });
            return res;
        }

        bool gotData = false;
        const TaskStatus st = ctx.runBlocking([&] {
            drainStreamNonBlocking(channel.get(), 0, res.stdoutText, maxOutputBytes, gotData);
            drainStreamNonBlocking(channel.get(), 1, res.stderrText, maxOutputBytes, gotData);
            const int eof = ssh_channel_is_eof(channel.get());
            const int closed = ssh_channel_is_closed(channel.get());
            if (eof || closed) {
                // 再排干一次尾包
                drainStreamNonBlocking(channel.get(), 0, res.stdoutText, maxOutputBytes, gotData);
                drainStreamNonBlocking(channel.get(), 1, res.stderrText, maxOutputBytes, gotData);
                finished = true;
            }
            if (ctx.session() != nullptr && ssh_is_connected(ctx.session()) == 0) {
                pollError = true;
                pollErrText = "ssh connection lost while executing command";
                finished = true;
            }
            return TaskStatus::success();
        });
        if (!st.ok()) {
            res.errorText = st.message;
            (void)ctx.runBlocking([&] {
                channel.reset();
                return TaskStatus::success();
            });
            return res;
        }
        if (!finished && !gotData) {
            ctx.yieldToEventLoop();
        }
    }

    if (pollError) {
        res.errorText = pollErrText;
        (void)ctx.runBlocking([&] {
            channel.reset();
            return TaskStatus::success();
        });
        return res;
    }

    // 3. 获取退出码并关闭释放 channel（短阻塞事务）
    (void)ctx.runBlocking([&] {
        res.exitCode = ssh_channel_get_exit_status(channel.get());
        channel.reset();
        return TaskStatus::success();
    });

    res.ok = true;
    return res;
}

} // namespace sshfm::core::ssh
