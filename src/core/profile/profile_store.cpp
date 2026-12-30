#include "core/profile/profile_store.hpp"

#include <SQLiteCpp/SQLiteCpp.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#ifdef SSHFM_WINCRED_USE_SYSTEM_HEADER
// ---- 本机 SDK 变体（CMake 探测：SSHFM_WINCRED_USE_SYSTEM_HEADER）----
// 本机 Windows SDK 10.0.26100.0 的 wincred.h 为非标准变体：凭据结构体命名
// CREDENTIALW（字段序 Flags/Type/TargetName/Comment/.../Attributes/TargetAlias/
// UserName——UserName 在末尾；与微软公开文档的标准 CREDW（UserName 第 4 字段）
// 不同），且本机 advapi32 实测与该布局一致（探针 CredWriteW err=0 实证；
// 标准布局在本机 err=87）。故本变体直接使用系统头文件类型。
#include <wincred.h>
using FmlCredW = CREDENTIALW;
constexpr DWORD kCredTypeGeneric = CRED_TYPE_GENERIC;
constexpr DWORD kCredPersistLocalMachine = CRED_PERSIST_LOCAL_MACHINE;
constexpr DWORD kErrorNotFound = ERROR_NOT_FOUND;
// CredWriteW/CredReadW/CredDeleteW/CredFree 由 wincred.h 声明、advapi32 导出。
#else
// ---- 标准 ABI 自声明（默认；含 SDK 头文件不可用/非标准且未探测到的兜底）----
// credman 导出符号（CredWriteW/CredReadW/CredDeleteW/CredFree）自 Windows 2000
// 起 ABI 稳定（advapi32.dll），结构体布局按微软公开文档（标准 CREDW：
// Flags/Type/TargetName/UserName/Comment/LastWritten/CredentialBlobSize/
// CredentialBlob/Persist/AttributeCount/Attribute/TargetInformation/Duration）。
// extern "C" 不重整名 → 链接真实 advapi32 导出；与包含标准 wincred.h 的 TU 无冲突。
constexpr DWORD kCredTypeGeneric = 1;         // CRED_TYPE_GENERIC
constexpr DWORD kCredPersistLocalMachine = 2; // CRED_PERSIST_LOCAL_MACHINE
constexpr DWORD kErrorNotFound = 1168;        // ERROR_NOT_FOUND

struct FmlCredW {
    DWORD Flags;
    DWORD Type;
    LPWSTR TargetName;
    LPWSTR UserName;
    LPWSTR Comment;
    FILETIME LastWritten;
    DWORD CredentialBlobSize;
    LPBYTE CredentialBlob;
    DWORD Persist;
    DWORD AttributeCount;
    void* Attribute;          // PCREDUAL（本实现不使用）
    void* TargetInformation;  // 本实现不使用
    DWORD Duration;
};

extern "C" {
__declspec(dllimport) BOOL CredWriteW(FmlCredW* credential, DWORD flags);
__declspec(dllimport) BOOL CredReadW(LPCWSTR targetName, DWORD type, DWORD flags,
                                     FmlCredW** credential);
__declspec(dllimport) BOOL CredDeleteW(LPCWSTR targetName, DWORD type, DWORD flags);
__declspec(dllimport) void CredFree(void* cred);
}
#endif  // SSHFM_WINCRED_USE_SYSTEM_HEADER

std::string lastSystemErrorText(const char* what) {
    DWORD err = GetLastError();
    char* msg = nullptr;
    std::string out;
    if (FormatMessageA(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                           FORMAT_MESSAGE_IGNORE_INSERTS,
                       nullptr, err, 0, reinterpret_cast<LPSTR>(&msg), 0, nullptr) != 0 &&
        msg != nullptr) {
        out = what;
        out += ": err=";
        out += std::to_string(err);
        out += " (";
        out += msg;
        LocalFree(msg);
    } else {
        out = std::string(what) + ": err=" + std::to_string(err);
    }
    // 去掉 FormatMessage 尾部 CRLF
    while (!out.empty() && (out.back() == '\r' || out.back() == '\n')) {
        out.pop_back();
    }
    return out;
}
#endif  // _WIN32

#include <utility>

namespace sshfm::core::profile {

namespace {

constexpr const char* kTableName = "profiles";

std::string sqliteErrorText(const SQLite::Exception& e) {
    return std::string("sqlite: ") + e.what();
}

/// 打开数据库并统一设置 5 秒 busy_timeout，保障多开进程并发读写安全。
SQLite::Database openDb(const std::string& path, int flags) {
    SQLite::Database db(path, flags);
    db.setBusyTimeout(5000);
    return db;
}

} // namespace

// ============================== ProfileStore ==============================

ProfileStore::ProfileStore(const std::string& dbPath) : dbPath_(dbPath) {}

StoreResult ProfileStore::init(std::string& errorText) {
    try {
        SQLite::Database db = openDb(dbPath_, SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
        db.exec("PRAGMA journal_mode=WAL");
        db.exec(
            "CREATE TABLE IF NOT EXISTS profiles ("
            "id INTEGER PRIMARY KEY AUTOINCREMENT,"
            "name TEXT NOT NULL UNIQUE,"
            "host TEXT NOT NULL,"
            "port INTEGER NOT NULL DEFAULT 22,"
            "username TEXT NOT NULL DEFAULT '',"
            "auth_method INTEGER NOT NULL DEFAULT 0,"
            "private_key_path TEXT NOT NULL DEFAULT '',"
            "keepalive_sec INTEGER NOT NULL DEFAULT 30,"
            "proxy_jump TEXT NOT NULL DEFAULT '')");
        // 兼容旧版 profiles.db：按 PRAGMA table_info 检查并补列 proxy_jump
        bool hasProxyJump = false;
        {
            SQLite::Statement cols(db, "PRAGMA table_info(profiles)");
            while (cols.executeStep()) {
                if (cols.getColumn(1).getString() == "proxy_jump") {
                    hasProxyJump = true;
                    break;
                }
            }
        }
        if (!hasProxyJump) {
            db.exec("ALTER TABLE profiles ADD COLUMN proxy_jump TEXT NOT NULL DEFAULT ''");
        }
        db.exec(
            "CREATE TABLE IF NOT EXISTS app_settings ("
            "key TEXT PRIMARY KEY,"
            "value TEXT NOT NULL)");
        db.exec(
            "CREATE TABLE IF NOT EXISTS remote_bookmarks ("
            "id INTEGER PRIMARY KEY AUTOINCREMENT,"
            "profile_name TEXT NOT NULL DEFAULT '',"
            "label TEXT NOT NULL,"
            "remote_path TEXT NOT NULL,"
            "UNIQUE(profile_name, remote_path))");
        db.exec(
            "CREATE TABLE IF NOT EXISTS ssh_tunnels ("
            "id INTEGER PRIMARY KEY AUTOINCREMENT,"
            "name TEXT NOT NULL DEFAULT '',"
            "profile_name TEXT NOT NULL,"
            "is_reverse INTEGER NOT NULL DEFAULT 0,"
            "bind_host TEXT NOT NULL DEFAULT '127.0.0.1',"
            "local_port INTEGER NOT NULL,"
            "remote_host TEXT NOT NULL DEFAULT '127.0.0.1',"
            "remote_port INTEGER NOT NULL,"
            "auto_start INTEGER NOT NULL DEFAULT 1)");
        return {true, {}};
    } catch (const SQLite::Exception& e) {
        errorText = sqliteErrorText(e);
        return {false, errorText};
    }
}

StoreResult ProfileStore::save(Profile& p, std::string& errorText) {
    if (p.name.empty()) {
        errorText = "profile name is empty";
        return {false, errorText};
    }
    try {
        SQLite::Database db = openDb(dbPath_, SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
        SQLite::Statement st(
            db,
            "INSERT INTO profiles(name, host, port, username, auth_method, private_key_path,"
            " keepalive_sec, proxy_jump) VALUES(?,?,?,?,?,?,?,?)"
            " ON CONFLICT(name) DO UPDATE SET"
            " host=excluded.host, port=excluded.port, username=excluded.username,"
            " auth_method=excluded.auth_method, private_key_path=excluded.private_key_path,"
            " keepalive_sec=excluded.keepalive_sec, proxy_jump=excluded.proxy_jump");
        st.bind(1, p.name);
        st.bind(2, p.host);
        st.bind(3, p.port);
        st.bind(4, p.username);
        st.bind(5, static_cast<int>(p.authMethod));
        st.bind(6, p.privateKeyPath);
        st.bind(7, p.keepaliveIntervalSec);
        st.bind(8, p.proxyJump);
        st.exec();

        SQLite::Statement q(db, "SELECT id FROM profiles WHERE name = ?");
        q.bind(1, p.name);
        if (q.executeStep()) {
            p.id = q.getColumn(0).getInt();  // 回填出参 id
        }
        return {true, {}};
    } catch (const SQLite::Exception& e) {
        errorText = sqliteErrorText(e);
        return {false, errorText};
    }
}

bool ProfileStore::loadAll(std::vector<Profile>& out, std::string& errorText) const {
    try {
        SQLite::Database db = openDb(dbPath_, SQLite::OPEN_READONLY);
        SQLite::Statement st(
            db,
            "SELECT id, name, host, port, username, auth_method, private_key_path,"
            " keepalive_sec, proxy_jump FROM profiles ORDER BY id");
        out.clear();
        while (st.executeStep()) {
            Profile p;
            p.id = st.getColumn(0).getInt();
            p.name = st.getColumn(1).getString();
            p.host = st.getColumn(2).getString();
            p.port = st.getColumn(3).getInt();
            p.username = st.getColumn(4).getString();
            p.authMethod = static_cast<AuthMethod>(st.getColumn(5).getInt());
            p.privateKeyPath = st.getColumn(6).getString();
            p.keepaliveIntervalSec = st.getColumn(7).getInt();
            p.proxyJump = st.getColumn(8).getString();
            out.push_back(std::move(p));
        }
        return true;
    } catch (const SQLite::Exception& e) {
        errorText = sqliteErrorText(e);
        return false;
    }
}

bool ProfileStore::findByName(const std::string& name, Profile& out,
                              std::string& errorText) const {
    try {
        SQLite::Database db = openDb(dbPath_, SQLite::OPEN_READONLY);
        SQLite::Statement st(
            db,
            "SELECT id, name, host, port, username, auth_method, private_key_path,"
            " keepalive_sec, proxy_jump FROM profiles WHERE name = ?");
        st.bind(1, name);
        if (!st.executeStep()) {
            return false;
        }
        out.id = st.getColumn(0).getInt();
        out.name = st.getColumn(1).getString();
        out.host = st.getColumn(2).getString();
        out.port = st.getColumn(3).getInt();
        out.username = st.getColumn(4).getString();
        out.authMethod = static_cast<AuthMethod>(st.getColumn(5).getInt());
        out.privateKeyPath = st.getColumn(6).getString();
        out.keepaliveIntervalSec = st.getColumn(7).getInt();
        out.proxyJump = st.getColumn(8).getString();
        return true;
    } catch (const SQLite::Exception& e) {
        errorText = sqliteErrorText(e);
        return false;
    }
}

StoreResult ProfileStore::removeByName(const std::string& name, std::string& errorText) {
    try {
        SQLite::Database db = openDb(dbPath_, SQLite::OPEN_READWRITE);
        SQLite::Statement st(db, "DELETE FROM profiles WHERE name = ?");
        st.bind(1, name);
        const int changes = st.exec();
        if (changes == 0) {
            errorText = "profile not found: " + name;
            return {false, errorText};
        }
        // 若删掉的是当前启动自动连接配置，一并清除设置
        SQLite::Statement clr(
            db, "DELETE FROM app_settings WHERE key = 'auto_connect_profile' AND value = ?");
        clr.bind(1, name);
        clr.exec();
        // 一并清理绑定到该配置的远程书签
        SQLite::Statement clrBm(db, "DELETE FROM remote_bookmarks WHERE profile_name = ?");
        clrBm.bind(1, name);
        clrBm.exec();
        return {true, {}};
    } catch (const SQLite::Exception& e) {
        errorText = sqliteErrorText(e);
        return {false, errorText};
    }
}

StoreResult ProfileStore::setSetting(const std::string& key, const std::string& value,
                                      std::string& errorText) {
    if (key.empty()) {
        errorText = "setting key is empty";
        return {false, errorText};
    }
    try {
        SQLite::Database db = openDb(dbPath_, SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
        db.exec(
            "CREATE TABLE IF NOT EXISTS app_settings ("
            "key TEXT PRIMARY KEY,"
            "value TEXT NOT NULL)");
        if (value.empty()) {
            SQLite::Statement st(db, "DELETE FROM app_settings WHERE key = ?");
            st.bind(1, key);
            st.exec();
        } else {
            SQLite::Statement st(
                db,
                "INSERT INTO app_settings(key, value) VALUES(?, ?)"
                " ON CONFLICT(key) DO UPDATE SET value=excluded.value");
            st.bind(1, key);
            st.bind(2, value);
            st.exec();
        }
        return {true, {}};
    } catch (const SQLite::Exception& e) {
        errorText = sqliteErrorText(e);
        return {false, errorText};
    }
}

std::string ProfileStore::getSetting(const std::string& key, std::string& errorText) const {
    if (key.empty()) {
        return {};
    }
    try {
        SQLite::Database db = openDb(dbPath_, SQLite::OPEN_READONLY);
        SQLite::Statement tbl(
            db,
            "SELECT 1 FROM sqlite_master WHERE type='table' AND name='app_settings'");
        if (!tbl.executeStep()) {
            return {};
        }
        SQLite::Statement st(db, "SELECT value FROM app_settings WHERE key = ?");
        st.bind(1, key);
        if (!st.executeStep()) {
            return {};
        }
        return st.getColumn(0).getString();
    } catch (const SQLite::Exception& e) {
        errorText = sqliteErrorText(e);
        return {};
    }
}

bool ProfileStore::loadAllSettings(std::vector<std::pair<std::string, std::string>>& out,
                                   std::string& errorText) const {
    try {
        SQLite::Database db = openDb(dbPath_, SQLite::OPEN_READONLY);
        SQLite::Statement tbl(
            db,
            "SELECT 1 FROM sqlite_master WHERE type='table' AND name='app_settings'");
        out.clear();
        if (!tbl.executeStep()) {
            return true;
        }
        SQLite::Statement st(db, "SELECT key, value FROM app_settings ORDER BY key");
        while (st.executeStep()) {
            out.emplace_back(st.getColumn(0).getString(), st.getColumn(1).getString());
        }
        return true;
    } catch (const SQLite::Exception& e) {
        errorText = sqliteErrorText(e);
        return false;
    }
}

StoreResult ProfileStore::setAutoConnectProfile(const std::string& name, std::string& errorText) {
    return setSetting("auto_connect_profile", name, errorText);
}

std::string ProfileStore::getAutoConnectProfile(std::string& errorText) const {
    return getSetting("auto_connect_profile", errorText);
}

StoreResult ProfileStore::addBookmark(RemoteBookmark& b, std::string& errorText) {
    if (b.remotePath.empty()) {
        errorText = "bookmark remote path is empty";
        return {false, errorText};
    }
    const std::string label = b.label.empty() ? b.remotePath : b.label;
    try {
        SQLite::Database db = openDb(dbPath_, SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
        db.exec(
            "CREATE TABLE IF NOT EXISTS remote_bookmarks ("
            "id INTEGER PRIMARY KEY AUTOINCREMENT,"
            "profile_name TEXT NOT NULL DEFAULT '',"
            "label TEXT NOT NULL,"
            "remote_path TEXT NOT NULL,"
            "UNIQUE(profile_name, remote_path))");
        SQLite::Statement st(
            db,
            "INSERT INTO remote_bookmarks(profile_name, label, remote_path)"
            " VALUES(?,?,?)"
            " ON CONFLICT(profile_name, remote_path) DO UPDATE SET label=excluded.label");
        st.bind(1, b.profileName);
        st.bind(2, label);
        st.bind(3, b.remotePath);
        st.exec();

        SQLite::Statement q(
            db,
            "SELECT id FROM remote_bookmarks WHERE profile_name = ? AND remote_path = ?");
        q.bind(1, b.profileName);
        q.bind(2, b.remotePath);
        if (q.executeStep()) {
            b.id = q.getColumn(0).getInt();
        }
        b.label = label;
        return {true, {}};
    } catch (const SQLite::Exception& e) {
        errorText = sqliteErrorText(e);
        return {false, errorText};
    }
}

bool ProfileStore::listBookmarks(const std::string& profileName,
                                 std::vector<RemoteBookmark>& out,
                                 std::string& errorText) const {
    try {
        SQLite::Database db = openDb(dbPath_, SQLite::OPEN_READONLY);
        SQLite::Statement tbl(
            db,
            "SELECT 1 FROM sqlite_master WHERE type='table' AND name='remote_bookmarks'");
        out.clear();
        if (!tbl.executeStep()) {
            return true;
        }
        if (profileName.empty()) {
            SQLite::Statement st(
                db,
                "SELECT id, profile_name, label, remote_path FROM remote_bookmarks ORDER BY id");
            while (st.executeStep()) {
                RemoteBookmark b;
                b.id = st.getColumn(0).getInt();
                b.profileName = st.getColumn(1).getString();
                b.label = st.getColumn(2).getString();
                b.remotePath = st.getColumn(3).getString();
                out.push_back(std::move(b));
            }
        } else {
            SQLite::Statement st(
                db,
                "SELECT id, profile_name, label, remote_path FROM remote_bookmarks"
                " WHERE profile_name = ? OR profile_name = '' ORDER BY id");
            st.bind(1, profileName);
            while (st.executeStep()) {
                RemoteBookmark b;
                b.id = st.getColumn(0).getInt();
                b.profileName = st.getColumn(1).getString();
                b.label = st.getColumn(2).getString();
                b.remotePath = st.getColumn(3).getString();
                out.push_back(std::move(b));
            }
        }
        return true;
    } catch (const SQLite::Exception& e) {
        errorText = sqliteErrorText(e);
        return false;
    }
}

StoreResult ProfileStore::removeBookmarkById(int id, std::string& errorText) {
    try {
        SQLite::Database db = openDb(dbPath_, SQLite::OPEN_READWRITE);
        SQLite::Statement st(db, "DELETE FROM remote_bookmarks WHERE id = ?");
        st.bind(1, id);
        if (st.exec() == 0) {
            errorText = "bookmark not found: " + std::to_string(id);
            return {false, errorText};
        }
        return {true, {}};
    } catch (const SQLite::Exception& e) {
        errorText = sqliteErrorText(e);
        return {false, errorText};
    }
}

StoreResult ProfileStore::saveTunnel(SshTunnel& t, std::string& errorText) {
    if (t.profileName.empty()) {
        errorText = "tunnel profile is empty";
        return {false, errorText};
    }
    if (t.localPort <= 0 || t.localPort > 65535 || t.remotePort <= 0 || t.remotePort > 65535) {
        errorText = "tunnel port out of range (1-65535)";
        return {false, errorText};
    }
    const std::string bindHost = t.bindHost.empty() ? "127.0.0.1" : t.bindHost;
    const std::string remoteHost = t.remoteHost.empty() ? "127.0.0.1" : t.remoteHost;
    try {
        SQLite::Database db = openDb(dbPath_, SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
        if (t.id > 0) {
            SQLite::Statement st(
                db,
                "UPDATE ssh_tunnels SET name=?, profile_name=?, is_reverse=?, bind_host=?,"
                " local_port=?, remote_host=?, remote_port=?, auto_start=? WHERE id=?");
            st.bind(1, t.name);
            st.bind(2, t.profileName);
            st.bind(3, t.isReverse ? 1 : 0);
            st.bind(4, bindHost);
            st.bind(5, t.localPort);
            st.bind(6, remoteHost);
            st.bind(7, t.remotePort);
            st.bind(8, t.autoStart ? 1 : 0);
            st.bind(9, t.id);
            if (st.exec() == 0) {
                errorText = "tunnel not found: " + std::to_string(t.id);
                return {false, errorText};
            }
        } else {
            SQLite::Statement st(
                db,
                "INSERT INTO ssh_tunnels(name, profile_name, is_reverse, bind_host,"
                " local_port, remote_host, remote_port, auto_start)"
                " VALUES(?,?,?,?,?,?,?,?)");
            st.bind(1, t.name);
            st.bind(2, t.profileName);
            st.bind(3, t.isReverse ? 1 : 0);
            st.bind(4, bindHost);
            st.bind(5, t.localPort);
            st.bind(6, remoteHost);
            st.bind(7, t.remotePort);
            st.bind(8, t.autoStart ? 1 : 0);
            st.exec();
            t.id = static_cast<int>(db.getLastInsertRowid());
        }
        t.bindHost = bindHost;
        t.remoteHost = remoteHost;
        return {true, {}};
    } catch (const SQLite::Exception& e) {
        errorText = sqliteErrorText(e);
        return {false, errorText};
    }
}

bool ProfileStore::loadAllTunnels(std::vector<SshTunnel>& out, std::string& errorText) const {
    try {
        SQLite::Database db = openDb(dbPath_, SQLite::OPEN_READONLY);
        SQLite::Statement tbl(
            db, "SELECT 1 FROM sqlite_master WHERE type='table' AND name='ssh_tunnels'");
        out.clear();
        if (!tbl.executeStep()) {
            return true;
        }
        SQLite::Statement st(
            db,
            "SELECT id, name, profile_name, is_reverse, bind_host, local_port,"
            " remote_host, remote_port, auto_start FROM ssh_tunnels ORDER BY id");
        while (st.executeStep()) {
            SshTunnel t;
            t.id = st.getColumn(0).getInt();
            t.name = st.getColumn(1).getString();
            t.profileName = st.getColumn(2).getString();
            t.isReverse = st.getColumn(3).getInt() != 0;
            t.bindHost = st.getColumn(4).getString();
            t.localPort = st.getColumn(5).getInt();
            t.remoteHost = st.getColumn(6).getString();
            t.remotePort = st.getColumn(7).getInt();
            t.autoStart = st.getColumn(8).getInt() != 0;
            out.push_back(std::move(t));
        }
        return true;
    } catch (const SQLite::Exception& e) {
        errorText = sqliteErrorText(e);
        return false;
    }
}

StoreResult ProfileStore::removeTunnelById(int id, std::string& errorText) {
    try {
        SQLite::Database db = openDb(dbPath_, SQLite::OPEN_READWRITE);
        SQLite::Statement st(db, "DELETE FROM ssh_tunnels WHERE id = ?");
        st.bind(1, id);
        if (st.exec() == 0) {
            errorText = "tunnel not found: " + std::to_string(id);
            return {false, errorText};
        }
        return {true, {}};
    } catch (const SQLite::Exception& e) {
        errorText = sqliteErrorText(e);
        return {false, errorText};
    }
}

// ============================== WinCredStore ==============================

std::string WinCredStore::targetFor(const std::string& profileName) {
    return "ssh-gui-fm/profile/" + profileName;
}

#ifdef _WIN32
// static
std::wstring WinCredStore::toWide(const std::string& utf8) {
    if (utf8.empty()) {
        return {};
    }
    const int need =
        MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()), nullptr, 0);
    if (need <= 0) {
        return {};
    }
    std::wstring wide(static_cast<size_t>(need), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()), wide.data(),
                        need);
    return wide;
}

StoreResult WinCredStore::writeSecret(const std::string& profileName, const std::string& secret,
                                      std::string& errorText) {
    const std::wstring target = toWide(targetFor(profileName));
    if (target.empty()) {
        errorText = "profile name is not valid UTF-8";
        return {false, errorText};
    }
    if (secret.empty()) {
        // 空秘密 = 无秘密：幂等删除（hasSecret → false）
        return deleteSecret(profileName, errorText);
    }
    FmlCredW cw = {};
    cw.Type = kCredTypeGeneric;
    cw.TargetName = const_cast<LPWSTR>(target.c_str());
    cw.UserName = const_cast<LPWSTR>(L"ssh-gui-fm");
    cw.Comment = const_cast<LPWSTR>(L"ssh-gui-fm connection secret");
    cw.CredentialBlobSize = static_cast<DWORD>(secret.size());
    cw.CredentialBlob = reinterpret_cast<LPBYTE>(const_cast<char*>(secret.data()));
    cw.Persist = kCredPersistLocalMachine;
    if (CredWriteW(&cw, 0) == FALSE) {
        errorText = lastSystemErrorText("CredWriteW failed");
        return {false, errorText};
    }
    return {true, {}};
}

bool WinCredStore::readSecret(const std::string& profileName, std::string& secretOut,
                              std::string& errorText) const {
    const std::wstring target = toWide(targetFor(profileName));
    if (target.empty()) {
        errorText = "profile name is not valid UTF-8";
        return false;
    }
    FmlCredW* cred = nullptr;
    if (CredReadW(target.c_str(), kCredTypeGeneric, 0, &cred) == FALSE) {
        const DWORD err = GetLastError();
        if (err == kErrorNotFound) {
            return false;  // 不存在（非错误；errorText 不置位）
        }
        errorText = lastSystemErrorText("CredReadW failed");
        return false;
    }
    secretOut.assign(reinterpret_cast<const char*>(cred->CredentialBlob),
                     cred->CredentialBlobSize);
    CredFree(cred);
    return true;
}

bool WinCredStore::hasSecret(const std::string& profileName, std::string& errorText) const {
    std::string ignored;
    const std::wstring target = toWide(targetFor(profileName));
    if (target.empty()) {
        errorText = "profile name is not valid UTF-8";
        return false;
    }
    FmlCredW* cred = nullptr;
    if (CredReadW(target.c_str(), kCredTypeGeneric, 0, &cred) == FALSE) {
        // 不存在（NOT_FOUND）→ false；其他错误 → false + errorText（单测捕获的
        // 反转 bug：原实现 NOT_FOUND 时返回 true）
        const DWORD err = GetLastError();
        if (err != kErrorNotFound) {
            errorText = lastSystemErrorText("CredReadW failed");
        }
        return false;
    }
    CredFree(cred);
    return true;
}

StoreResult WinCredStore::deleteSecret(const std::string& profileName, std::string& errorText) {
    const std::wstring target = toWide(targetFor(profileName));
    if (target.empty()) {
        errorText = "profile name is not valid UTF-8";
        return {false, errorText};
    }
    if (CredDeleteW(target.c_str(), kCredTypeGeneric, 0) == FALSE) {
        const DWORD err = GetLastError();
        if (err == kErrorNotFound) {
            return {true, {}};  // 幂等：不存在视为成功
        }
        errorText = lastSystemErrorText("CredDeleteW failed");
        return {false, errorText};
    }
    return {true, {}};
}

#else  // 非 Windows（项目锁定 Windows；此分支仅为可编译性）

StoreResult WinCredStore::writeSecret(const std::string&, const std::string&,
                                      std::string& errorText) {
    errorText = "wincred is Windows-only";
    return {false, errorText};
}
bool WinCredStore::readSecret(const std::string&, std::string&, std::string& errorText) const {
    errorText = "wincred is Windows-only";
    return false;
}
bool WinCredStore::hasSecret(const std::string&, std::string& errorText) const {
    errorText = "wincred is Windows-only";
    return false;
}
StoreResult WinCredStore::deleteSecret(const std::string&, std::string& errorText) {
    errorText = "wincred is Windows-only";
    return {false, errorText};
}

#endif

} // namespace sshfm::core::profile
