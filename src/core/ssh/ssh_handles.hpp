#pragma once

// ============================================================================
// libssh 句柄 RAII 封装（Phase 1 T1.2）：ssh_session（ssh_free）/ ssh_event
// （ssh_event_free）。可移动、不可拷贝；析构自动释放（nullptr 安全）。
// core/ 零 Qt 护栏：仅 libssh + STL。
// ============================================================================

#include <libssh/libssh.h>

#include <utility>

namespace sshfm::core::ssh {

class SshSessionGuard {
public:
    SshSessionGuard() = default;
    explicit SshSessionGuard(ssh_session session) : session_(session) {}
    ~SshSessionGuard() { reset(); }

    SshSessionGuard(const SshSessionGuard&) = delete;
    SshSessionGuard& operator=(const SshSessionGuard&) = delete;

    SshSessionGuard(SshSessionGuard&& other) noexcept : session_(other.session_) {
        other.session_ = nullptr;
    }
    SshSessionGuard& operator=(SshSessionGuard&& other) noexcept {
        if (this != &other) {
            reset();
            session_ = other.session_;
            other.session_ = nullptr;
        }
        return *this;
    }

    ssh_session get() const noexcept { return session_; }
    explicit operator bool() const noexcept { return session_ != nullptr; }
    ssh_session operator->() const noexcept { return session_; }

    ssh_session release() noexcept {
        ssh_session s = session_;
        session_ = nullptr;
        return s;
    }

    void reset(ssh_session next = nullptr) noexcept {
        if (session_ != nullptr) {
            ssh_free(session_);
        }
        session_ = next;
    }

private:
    ssh_session session_ = nullptr;
};

class SshEventGuard {
public:
    SshEventGuard() = default;
    explicit SshEventGuard(ssh_event event) : event_(event) {}
    ~SshEventGuard() { reset(); }

    SshEventGuard(const SshEventGuard&) = delete;
    SshEventGuard& operator=(const SshEventGuard&) = delete;

    SshEventGuard(SshEventGuard&& other) noexcept : event_(other.event_) {
        other.event_ = nullptr;
    }
    SshEventGuard& operator=(SshEventGuard&& other) noexcept {
        if (this != &other) {
            reset();
            event_ = other.event_;
            other.event_ = nullptr;
        }
        return *this;
    }

    ssh_event get() const noexcept { return event_; }
    explicit operator bool() const noexcept { return event_ != nullptr; }
    ssh_event operator->() const noexcept { return event_; }

    ssh_event release() noexcept {
        ssh_event e = event_;
        event_ = nullptr;
        return e;
    }

    void reset(ssh_event next = nullptr) noexcept {
        if (event_ != nullptr) {
            ssh_event_free(event_);
        }
        event_ = next;
    }

private:
    ssh_event event_ = nullptr;
};

} // namespace sshfm::core::ssh