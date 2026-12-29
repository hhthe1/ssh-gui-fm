#include "core/sftp/sftp_client.hpp"

#include <fcntl.h>

#include <cstring>
#include <utility>

namespace sshfm::core::sftp {

namespace {

std::string sessionErrorText(ssh_session session) {
    const char* e = ssh_get_error(session);
    return (e != nullptr && e[0] != '\0') ? std::string(e) : std::string("unknown libssh error");
}

// UTF-8 序列合法性（过long/代理区/超范围经码点范围拒绝；前导字节低位是数据位，
// 不做零检查——此前误加导致合法 3 字节序列被判非法，单测捕获）
bool validUtf8Sequence(unsigned char lead, const unsigned char* bytes, std::size_t available,
                       int extra) {
    if (static_cast<std::size_t>(extra) + 1 > available) {
        return false;
    }
    for (int k = 1; k <= extra; ++k) {
        if ((bytes[k] & 0xC0) != 0x80) {
            return false;
        }
    }
    unsigned int cp = 0;
    if (extra == 1) {  // 2 字节：C2..DF 合法；C0/C1 为过long（cp < 0x80）
        cp = ((lead & 0x1Fu) << 6) | (bytes[1] & 0x3Fu);
        return cp >= 0x80;
    }
    if (extra == 2) {  // 3 字节：E0..EF；过long（cp < 0x800）与代理区拒绝
        cp = ((lead & 0x0Fu) << 12) | ((bytes[1] & 0x3Fu) << 6) | (bytes[2] & 0x3Fu);
        if (cp < 0x800) {
            return false;
        }
        if (cp >= 0xD800 && cp <= 0xDFFF) {
            return false;
        }
        return true;
    }
    // extra == 3：4 字节 F0..F4；过long（cp < 0x10000）与超范围（> U+10FFFF）拒绝
    if (lead > 0xF4) {
        return false;
    }
    cp = ((lead & 0x07u) << 18) | ((bytes[1] & 0x3Fu) << 12) | ((bytes[2] & 0x3Fu) << 6) |
         (bytes[3] & 0x3Fu);
    return cp >= 0x10000 && cp <= 0x10FFFF;
}

constexpr char kReplacementChar[] = "\xEF\xBF\xBD";  // U+FFFD

} // namespace

std::string toDisplayUtf8(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    const unsigned char* data = reinterpret_cast<const unsigned char*>(raw.data());
    const std::size_t len = raw.size();
    std::size_t i = 0;
    while (i < len) {
        const unsigned char c = data[i];
        if (c < 0x80) {  // ASCII
            out.push_back(static_cast<char>(c));
            ++i;
            continue;
        }
        int extra = 0;
        if ((c & 0xE0) == 0xC0) extra = 1;
        else if ((c & 0xF0) == 0xE0) extra = 2;
        else if ((c & 0xF8) == 0xF0) extra = 3;
        // 0x80..0xBF（孤立后续字节）与 0xF5..0xFF：非法
        if (extra == 0 || !validUtf8Sequence(c, data + i, len - i, extra)) {
            out.append(kReplacementChar);
            ++i;
            continue;
        }
        out.append(raw, i, static_cast<std::size_t>(extra) + 1);
        i += static_cast<std::size_t>(extra) + 1;
    }
    return out;
}

std::string joinRemotePath(const std::string& base, const std::string& name) {
    if (base.empty()) {
        return name;
    }
    if (name.empty()) {
        return base;
    }
    std::string b = base;
    while (b.size() > 1 && b.back() == '/') {
        b.pop_back();
    }
    std::string joined = (name[0] == '/') ? name : (b + "/" + name);
    // 折叠重复 '/'（保留单个前导）
    std::string out;
    out.reserve(joined.size());
    bool prevSlash = false;
    for (const char c : joined) {
        if (c == '/') {
            if (!prevSlash) {
                out.push_back(c);
            }
            prevSlash = true;
        } else {
            out.push_back(c);
            prevSlash = false;
        }
    }
    return out;
}

std::string parentPathOf(const std::string& path) {
    if (path.empty()) {
        return {};
    }
    std::string p = path;
    while (p.size() > 1 && p.back() == '/') {
        p.pop_back();
    }
    const std::size_t pos = p.find_last_of('/');
    if (pos == std::string::npos) {
        return {};
    }
    if (pos == 0) {
        return "/";
    }
    std::string parent = p.substr(0, pos);
    while (parent.size() > 1 && parent.back() == '/') {
        parent.pop_back();
    }
    return parent;
}

RemoteFileEntry entryFromAttributes(const sftp_attributes_struct& attr,
                                    const std::string& rawNameOverride) {
    RemoteFileEntry entry;
    entry.rawName = (attr.name != nullptr) ? std::string(attr.name) : rawNameOverride;
    entry.displayName = toDisplayUtf8(entry.rawName);
    entry.size = attr.size;
    entry.mtimeSec = (attr.mtime64 != 0) ? attr.mtime64 : attr.mtime;
    entry.permissions = attr.permissions;
    entry.uid = attr.uid;
    entry.gid = attr.gid;
    if (attr.owner != nullptr) {
        entry.ownerName = attr.owner;
    }
    if (attr.group != nullptr) {
        entry.groupName = attr.group;
    }
    entry.type = attr.type;
    return entry;
}

RenameTargetAction renameTargetActionFor(uint8_t attrType) {
    if (attrType == SSH_FILEXFER_TYPE_DIRECTORY) {
        return RenameTargetAction::RmdirDir;
    }
    if (attrType == SSH_FILEXFER_TYPE_REGULAR || attrType == SSH_FILEXFER_TYPE_SYMLINK ||
        attrType == SSH_FILEXFER_TYPE_SPECIAL || attrType == SSH_FILEXFER_TYPE_UNKNOWN) {
        // 软链接一律 unlink（只删链接本身，严禁触及目标）
        return RenameTargetAction::UnlinkFile;
    }
    return RenameTargetAction::UnlinkFile;
}

std::string sftpErrorText(sftp_session sftp) {
    const int err = sftp_get_error(sftp);
    switch (err) {
    case SSH_FX_OK:                 return "ok";
    case SSH_FX_EOF:                return "end of file";
    case SSH_FX_NO_SUCH_FILE:       return "no such file";
    case SSH_FX_PERMISSION_DENIED:  return "permission denied";
    case SSH_FX_FAILURE:            return "generic failure";
    case SSH_FX_BAD_MESSAGE:        return "bad message";
    case SSH_FX_NO_CONNECTION:      return "no connection";
    case SSH_FX_CONNECTION_LOST:    return "connection lost";
    case SSH_FX_OP_UNSUPPORTED:     return "operation unsupported";
    case SSH_FX_INVALID_HANDLE:     return "invalid handle";
    case SSH_FX_NO_SUCH_PATH:       return "no such path";
    case SSH_FX_FILE_ALREADY_EXISTS:return "file already exists";
    case SSH_FX_WRITE_PROTECT:      return "write protected";
    case SSH_FX_NO_MEDIA:           return "no media";
    default:                        return "sftp error " + std::to_string(err);
    }
}

// ------------------------------ 创建 ------------------------------

SftpCreateResult SftpClient::create(ssh_session sshSession) {
    SftpCreateResult result;
    if (sshSession == nullptr) {
        result.errorText = "null ssh session";
        return result;
    }

    ssh_channel channel = ssh_channel_new(sshSession);
    if (channel == nullptr) {
        result.errorText = "ssh_channel_new failed: " + sessionErrorText(sshSession);
        return result;
    }
    if (ssh_channel_open_session(channel) != SSH_OK) {
        ssh_channel_free(channel);
        result.errorText = "ssh_channel_open_session failed: " + sessionErrorText(sshSession);
        return result;
    }
    if (ssh_channel_request_sftp(channel) != SSH_OK) {
        ssh_channel_free(channel);
        result.errorText = "ssh_channel_request_sftp failed: " + sessionErrorText(sshSession);
        return result;
    }

    // 两参 sftp_new_channel（libssh 0.12.2 实测签名；0.12.2 源码实证：sftp_free 内部
    // ssh_channel_free——channel 所有权自此移交 sftp，本文件任何路径不得再 free channel）
    sftp_session raw = sftp_new_channel(sshSession, channel);
    if (raw == nullptr) {
        ssh_channel_free(channel);  // 未移交，自行释放
        result.errorText = "sftp_new_channel failed: " + sessionErrorText(sshSession);
        return result;
    }
    if (sftp_init(raw) != SSH_OK) {
        sftp_free(raw);  // 连带释放 channel
        result.errorText = "sftp_init failed: " + sftpErrorText(raw);
        return result;
    }

    result.ok = true;
    result.sftp = SftpSessionGuard(raw);
    return result;
}

// ------------------------------ 查询 ------------------------------

std::vector<RemoteFileEntry> SftpClient::listDir(const std::string& path,
                                                 std::string& errorText) {
    std::vector<RemoteFileEntry> entries;
    SftpDirGuard dir(sftp_opendir(sftp_.get(), path.c_str()));
    if (!dir) {
        errorText = "sftp_opendir(" + path + ") failed: " + sftpErrorText(sftp_.get());
        return entries;
    }
    for (;;) {
        sftp_attributes attr = sftp_readdir(sftp_.get(), dir.get());
        if (attr == nullptr) {
            break;  // EOF 或错误（错误时 errorText 由调用方按需经 sftp_get_error 追查）
        }
        RemoteFileEntry entry = entryFromAttributes(*attr);
        const bool isDot = (entry.rawName == "." || entry.rawName == "..");
        sftp_attributes_free(attr);
        if (isDot) {
            continue;
        }
        if (entry.isSymlink()) {
            resolveSymlinkEntry(path, entry);  // best-effort，失败不影响枚举
        }
        entries.push_back(std::move(entry));
    }
    return entries;
}

void SftpClient::resolveSymlinkEntry(const std::string& dirPath, RemoteFileEntry& entry) {
    std::string linkErr;
    entry.linkTarget = readlink(joinRemotePath(dirPath, entry.rawName), linkErr);
    if (!linkErr.empty() || entry.linkTarget.empty()) {
        return;  // readlink 失败：保持未解析状态（不报错）
    }
    entry.linkTargetRead = true;

    // 解析目标：绝对目标直接用；相对目标相对链接所在目录解析
    const std::string resolved = (entry.linkTarget[0] == '/')
                                     ? entry.linkTarget
                                     : joinRemotePath(parentPathOf(dirPath), entry.linkTarget);
    sftp_attributes target = sftp_stat(sftp_.get(), resolved.c_str());
    if (target != nullptr) {
        entry.linkTargetTypeKnown = true;
        entry.linkTargetIsDir = (target->type == SSH_FILEXFER_TYPE_DIRECTORY);
        sftp_attributes_free(target);
        return;
    }
    const int err = sftp_get_error(sftp_.get());
    entry.linkDangling = (err == SSH_FX_NO_SUCH_FILE || err == SSH_FX_NO_SUCH_PATH);
    // 其他错误（权限等）：类型未知，不作悬空判定
}

bool SftpClient::stat(const std::string& path, RemoteFileEntry& out, std::string& errorText) {
    SftpAttributesGuard attr(sftp_stat(sftp_.get(), path.c_str()));
    if (!attr) {
        errorText = "sftp_stat(" + path + ") failed: " + sftpErrorText(sftp_.get());
        return false;
    }
    const std::string::size_type slash = path.find_last_of('/');
    const std::string base = (slash == std::string::npos) ? path : path.substr(slash + 1);
    out = entryFromAttributes(*attr.get(), base);
    return true;
}

bool SftpClient::lstat(const std::string& path, RemoteFileEntry& out, std::string& errorText) {
    SftpAttributesGuard attr(sftp_lstat(sftp_.get(), path.c_str()));
    if (!attr) {
        errorText = "sftp_lstat(" + path + ") failed: " + sftpErrorText(sftp_.get());
        return false;
    }
    const std::string::size_type slash = path.find_last_of('/');
    const std::string base = (slash == std::string::npos) ? path : path.substr(slash + 1);
    out = entryFromAttributes(*attr.get(), base);
    return true;
}

std::string SftpClient::readlink(const std::string& path, std::string& errorText) {
    char* raw = sftp_readlink(sftp_.get(), path.c_str());
    if (raw == nullptr) {
        errorText = "sftp_readlink(" + path + ") failed: " + sftpErrorText(sftp_.get());
        return {};
    }
    std::string target(raw);
    ssh_string_free_char(raw);
    return target;
}

std::string SftpClient::canonicalizePath(const std::string& path, std::string& errorText) {
    char* raw = sftp_canonicalize_path(sftp_.get(), path.c_str());
    if (raw == nullptr) {
        errorText = "sftp_canonicalize_path(" + path + ") failed: " + sftpErrorText(sftp_.get());
        return {};
    }
    std::string result(raw);
    ssh_string_free_char(raw);
    return result;
}

// ------------------------------ 变更 ------------------------------

bool SftpClient::mkdir(const std::string& path, uint32_t mode, std::string& errorText) {
    if (sftp_mkdir(sftp_.get(), path.c_str(), static_cast<mode_t>(mode)) != SSH_OK) {
        errorText = "sftp_mkdir(" + path + ") failed: " + sftpErrorText(sftp_.get());
        return false;
    }
    return true;
}

bool SftpClient::mkdirAll(const std::string& path, uint32_t mode, std::string& errorText) {
    if (path.empty()) {
        errorText = "mkdirAll: empty path";
        return false;
    }
    // 逐级创建；已存在且为目录 → 跳过；已存在但非目录 → 失败
    std::string prefix = (path[0] == '/') ? std::string("/") : std::string();
    std::string::size_type i = 0;
    while (i < path.size()) {
        const std::size_t slash = path.find('/', i);
        const std::string segment =
            (slash == std::string::npos) ? path.substr(i) : path.substr(i, slash - i);
        i = (slash == std::string::npos) ? path.size() : slash + 1;
        if (segment.empty() || segment == "." || segment == "..") {
            continue;
        }
        const std::string candidate = joinRemotePath(prefix, segment);
        if (sftp_mkdir(sftp_.get(), candidate.c_str(), static_cast<mode_t>(mode)) == SSH_OK) {
            prefix = candidate;
            continue;
        }
        // 已存在？必须是目录才可继续
        RemoteFileEntry existing;
        std::string lerr;
        if (lstat(candidate, existing, lerr) && existing.isDirectory()) {
            prefix = candidate;
            continue;
        }
        errorText = "mkdirAll: cannot create '" + candidate + "': " + sftpErrorText(sftp_.get());
        return false;
    }
    return true;
}

bool SftpClient::rename(const std::string& from, const std::string& to, bool overwrite,
                        std::string& errorText) {
    int rc = sftp_rename(sftp_.get(), from.c_str(), to.c_str());
    if (rc == SSH_OK) {
        return true;
    }
    const int firstError = sftp_get_error(sftp_.get());
    if (!overwrite) {
        errorText = "sftp_rename(" + from + " -> " + to + ") failed: " +
                    sftpErrorText(sftp_.get()) + " (code " + std::to_string(firstError) + ")";
        return false;
    }
    // SFTP v3 无协议级 overwrite 标志（LIBSFTP_VERSION=3）：客户端预删除目标。
    // lstat 语义（不跟随软链接）：目录 → rmdir；文件/软链接 → unlink（只删链接本身）。
    RemoteFileEntry target;
    std::string lerr;
    if (!lstat(to, target, lerr)) {
        // 目标不存在：首次 rename 失败另有原因，如实上报
        errorText = "sftp_rename(" + from + " -> " + to + ") failed: " +
                    sftpErrorText(sftp_.get()) + " (code " + std::to_string(firstError) + ")";
        return false;
    }
    const RenameTargetAction action = renameTargetActionFor(target.type);
    const int removeRc = (action == RenameTargetAction::RmdirDir)
                             ? sftp_rmdir(sftp_.get(), to.c_str())
                             : sftp_unlink(sftp_.get(), to.c_str());
    if (removeRc != SSH_OK) {
        errorText = "rename overwrite: remove existing target '" + to + "' failed: " +
                    sftpErrorText(sftp_.get());
        return false;
    }
    rc = sftp_rename(sftp_.get(), from.c_str(), to.c_str());
    if (rc != SSH_OK) {
        errorText = "sftp_rename(" + from + " -> " + to + ") failed after overwrite: " +
                    sftpErrorText(sftp_.get());
        return false;
    }
    return true;
}

bool SftpClient::removeFile(const std::string& path, std::string& errorText) {
    if (sftp_unlink(sftp_.get(), path.c_str()) != SSH_OK) {
        errorText = "sftp_unlink(" + path + ") failed: " + sftpErrorText(sftp_.get());
        return false;
    }
    return true;
}

bool SftpClient::removeDir(const std::string& path, std::string& errorText) {
    if (sftp_rmdir(sftp_.get(), path.c_str()) != SSH_OK) {
        errorText = "sftp_rmdir(" + path + ") failed: " + sftpErrorText(sftp_.get());
        return false;
    }
    return true;
}

bool SftpClient::removeRecursive(const std::string& path, std::string& errorText) {
    return removeRecursiveInternal(path, 0, errorText);
}

bool SftpClient::removeRecursiveInternal(const std::string& path, int depth,
                                         std::string& errorText) {
    if (depth > kMaxRecursionDepth) {
        errorText = "removeRecursive: depth limit (" + std::to_string(kMaxRecursionDepth) +
                    ") exceeded at '" + path + "'";
        return false;
    }
    RemoteFileEntry entry;
    if (!lstat(path, entry, errorText)) {
        return false;  // lstat 不跟随软链接：悬空链接/软链接本身都能安全取到属性
    }

    if (entry.isDirectory()) {
        SftpDirGuard dir(sftp_opendir(sftp_.get(), path.c_str()));
        if (!dir) {
            errorText = "sftp_opendir(" + path + ") failed: " + sftpErrorText(sftp_.get());
            return false;
        }
        for (;;) {
            sftp_attributes attr = sftp_readdir(sftp_.get(), dir.get());
            if (attr == nullptr) {
                break;
            }
            const std::string name = (attr->name != nullptr) ? attr->name : "";
            const uint8_t type = attr->type;
            sftp_attributes_free(attr);
            if (name.empty() || name == "." || name == "..") {
                continue;
            }
            const std::string child = joinRemotePath(path, name);
            bool ok = false;
            if (type == SSH_FILEXFER_TYPE_SYMLINK) {
                // 安全红线：目录软链接也只 unlink 链接本身，严禁递归进入目标
                ok = removeFile(child, errorText);
            } else if (type == SSH_FILEXFER_TYPE_DIRECTORY) {
                ok = removeRecursiveInternal(child, depth + 1, errorText);
            } else {
                ok = removeFile(child, errorText);
            }
            if (!ok) {
                errorText = "removeRecursive('" + path + "') child '" + name + "': " + errorText;
                return false;
            }
        }
        if (sftp_rmdir(sftp_.get(), path.c_str()) != SSH_OK) {
            errorText = "sftp_rmdir(" + path + ") failed: " + sftpErrorText(sftp_.get());
            return false;
        }
        return true;
    }

    // 文件 / 软链接 / 特殊文件：一律 unlink（软链接只删链接本身）
    if (sftp_unlink(sftp_.get(), path.c_str()) != SSH_OK) {
        errorText = "sftp_unlink(" + path + ") failed: " + sftpErrorText(sftp_.get());
        return false;
    }
    return true;
}

bool SftpClient::chmod(const std::string& path, uint32_t mode, std::string& errorText) {
    // sftp_setstat 修改权限位（跟随软链接改目标，POSIX chmod 语义）
    sftp_attributes_struct attr{};
    attr.flags = SSH_FILEXFER_ATTR_PERMISSIONS;
    attr.permissions = mode & 07777u;
    if (sftp_setstat(sftp_.get(), path.c_str(), &attr) != SSH_OK) {
        errorText = "sftp_setstat(" + path + ") failed: " + sftpErrorText(sftp_.get());
        return false;
    }
    return true;
}

bool SftpClient::symlink(const std::string& target, const std::string& linkPath,
                         std::string& errorText) {
    if (sftp_symlink(sftp_.get(), target.c_str(), linkPath.c_str()) != SSH_OK) {
        errorText = "sftp_symlink(" + target + " -> " + linkPath + ") failed: " +
                    sftpErrorText(sftp_.get());
        return false;
    }
    return true;
}

bool SftpClient::writeFile(const std::string& path, const std::string& data, uint32_t mode,
                           std::string& errorText) {
    SftpFileGuard file(sftp_open(sftp_.get(), path.c_str(),
                                 O_WRONLY | O_CREAT | O_TRUNC, static_cast<mode_t>(mode)));
    if (!file) {
        errorText = "sftp_open(" + path + ") failed: " + sftpErrorText(sftp_.get());
        return false;
    }
    std::size_t written = 0;
    while (written < data.size()) {
        const ssize_t n = sftp_write(file.get(), data.data() + written, data.size() - written);
        if (n < 0) {
            errorText = "sftp_write(" + path + ") failed: " + sftpErrorText(sftp_.get());
            return false;
        }
        if (n == 0) {
            errorText = "sftp_write(" + path + ") wrote nothing";
            return false;
        }
        written += static_cast<std::size_t>(n);
    }
    return true;  // SftpFileGuard 析构 sftp_close
}

} // namespace sshfm::core::sftp