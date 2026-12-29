#pragma once

// ============================================================================
// libssh SFTP 句柄 RAII 封装（Phase 1 T1.3）。对应释放函数：
//   sftp_session → sftp_free（**内部连带 ssh_channel_free：channel 所有权已移交**）
//   sftp_file    → sftp_close
//   sftp_dir     → sftp_closedir
//   sftp_attributes → sftp_attributes_free
// 可移动、不可拷贝；析构自动释放（nullptr 安全）。core/ 零 Qt 护栏：仅 libssh + STL。
// ============================================================================

#include <libssh/sftp.h>

#include <utility>

namespace sshfm::core::sftp {

class SftpSessionGuard {
public:
    SftpSessionGuard() = default;
    explicit SftpSessionGuard(sftp_session session) : session_(session) {}
    ~SftpSessionGuard() { reset(); }

    SftpSessionGuard(const SftpSessionGuard&) = delete;
    SftpSessionGuard& operator=(const SftpSessionGuard&) = delete;

    SftpSessionGuard(SftpSessionGuard&& other) noexcept : session_(other.session_) {
        other.session_ = nullptr;
    }
    SftpSessionGuard& operator=(SftpSessionGuard&& other) noexcept {
        if (this != &other) {
            reset();
            session_ = other.session_;
            other.session_ = nullptr;
        }
        return *this;
    }

    sftp_session get() const noexcept { return session_; }
    explicit operator bool() const noexcept { return session_ != nullptr; }
    sftp_session operator->() const noexcept { return session_; }

    sftp_session release() noexcept {
        sftp_session s = session_;
        session_ = nullptr;
        return s;
    }

    void reset(sftp_session next = nullptr) noexcept {
        if (session_ != nullptr) {
            sftp_free(session_);  // 连带释放内部 channel
        }
        session_ = next;
    }

private:
    sftp_session session_ = nullptr;
};

class SftpFileGuard {
public:
    SftpFileGuard() = default;
    explicit SftpFileGuard(sftp_file file) : file_(file) {}
    ~SftpFileGuard() { reset(); }

    SftpFileGuard(const SftpFileGuard&) = delete;
    SftpFileGuard& operator=(const SftpFileGuard&) = delete;

    SftpFileGuard(SftpFileGuard&& other) noexcept : file_(other.file_) { other.file_ = nullptr; }
    SftpFileGuard& operator=(SftpFileGuard&& other) noexcept {
        if (this != &other) {
            reset();
            file_ = other.file_;
            other.file_ = nullptr;
        }
        return *this;
    }

    sftp_file get() const noexcept { return file_; }
    explicit operator bool() const noexcept { return file_ != nullptr; }
    sftp_file operator->() const noexcept { return file_; }

    sftp_file release() noexcept {
        sftp_file f = file_;
        file_ = nullptr;
        return f;
    }

    void reset(sftp_file next = nullptr) noexcept {
        if (file_ != nullptr) {
            (void)sftp_close(file_);
        }
        file_ = next;
    }

private:
    sftp_file file_ = nullptr;
};

class SftpDirGuard {
public:
    SftpDirGuard() = default;
    explicit SftpDirGuard(sftp_dir dir) : dir_(dir) {}
    ~SftpDirGuard() { reset(); }

    SftpDirGuard(const SftpDirGuard&) = delete;
    SftpDirGuard& operator=(const SftpDirGuard&) = delete;

    SftpDirGuard(SftpDirGuard&& other) noexcept : dir_(other.dir_) { other.dir_ = nullptr; }
    SftpDirGuard& operator=(SftpDirGuard&& other) noexcept {
        if (this != &other) {
            reset();
            dir_ = other.dir_;
            other.dir_ = nullptr;
        }
        return *this;
    }

    sftp_dir get() const noexcept { return dir_; }
    explicit operator bool() const noexcept { return dir_ != nullptr; }
    sftp_dir operator->() const noexcept { return dir_; }

    sftp_dir release() noexcept {
        sftp_dir d = dir_;
        dir_ = nullptr;
        return d;
    }

    void reset(sftp_dir next = nullptr) noexcept {
        if (dir_ != nullptr) {
            (void)sftp_closedir(dir_);
        }
        dir_ = next;
    }

private:
    sftp_dir dir_ = nullptr;
};

class SftpAttributesGuard {
public:
    SftpAttributesGuard() = default;
    explicit SftpAttributesGuard(sftp_attributes attr) : attr_(attr) {}
    ~SftpAttributesGuard() { reset(); }

    SftpAttributesGuard(const SftpAttributesGuard&) = delete;
    SftpAttributesGuard& operator=(const SftpAttributesGuard&) = delete;

    SftpAttributesGuard(SftpAttributesGuard&& other) noexcept : attr_(other.attr_) {
        other.attr_ = nullptr;
    }
    SftpAttributesGuard& operator=(SftpAttributesGuard&& other) noexcept {
        if (this != &other) {
            reset();
            attr_ = other.attr_;
            other.attr_ = nullptr;
        }
        return *this;
    }

    sftp_attributes get() const noexcept { return attr_; }
    explicit operator bool() const noexcept { return attr_ != nullptr; }
    sftp_attributes operator->() const noexcept { return attr_; }

    sftp_attributes release() noexcept {
        sftp_attributes a = attr_;
        attr_ = nullptr;
        return a;
    }

    void reset(sftp_attributes next = nullptr) noexcept {
        if (attr_ != nullptr) {
            sftp_attributes_free(attr_);
        }
        attr_ = next;
    }

private:
    sftp_attributes attr_ = nullptr;
};

} // namespace sshfm::core::sftp