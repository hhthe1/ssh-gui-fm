#pragma once

// ============================================================================
// Phase 1 T1.6 — 站点配置持久化
//
// 领导 T1.6 指令：
//   - core/ 纯 C++ ProfileStore：SQLite 建表与增删改查，保存连接配置
//     （名称、主机、端口、用户名、认证方式、私钥路径、保活间隔）；
//   - 密码与私钥口令 → **Win32 原生 wincred.h**（CredWriteW / CredReadW /
//     CredDeleteW）存入 Windows Credential Manager（phase1 日志 §2 决定：
//     Windows 锁定后 qtkeychain 作废，凭据走系统凭据管理器）。
//
// 分层红线：core/ 零 Qt——SQLiteCpp 仅在 .cpp 出现（头文件不暴露 SQLite 类型，
// core 的 PRIVATE 链接经 CMake 进入消费方链接行，与 deps_probe 同模式）。
// 线程约定：ProfileStore/WinCredStore 仅主线程使用（UI 层），不做内部加锁。
// ============================================================================

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace sshfm::core::profile {

enum class AuthMethod : std::uint8_t {
    Password = 0,    // 密码认证（秘密 = 密码，存 Credential Manager）
    PrivateKey = 1,  // 私钥认证（秘密 = 私钥口令，可空；存 Credential Manager）
};

struct Profile {
    int id = 0;                  // 0 = 未入库（save 后回填）
    std::string name;            // 唯一名称（查找/展示键）
    std::string host;
    int port = 22;
    std::string username;
    AuthMethod authMethod = AuthMethod::Password;
    std::string privateKeyPath;  // authMethod == PrivateKey 时有效
    int keepaliveIntervalSec = 30;
    std::string proxyJump;       // 可选：ProxyJump 跳板表达式（逗号分隔，可引用 ~/.ssh/config 别名）

    /// 查询期标记（非 DB 字段）：Credential Manager 是否存有该配置的秘密。
    /// 由 UI 层经 WinCredStore::hasSecret 填充（避免 ProfileStore 依赖凭据 API）。
    bool hasStoredSecret = false;
};

struct RemoteBookmark {
    int id = 0;
    std::string profileName;  // 空 = 全局书签；非空 = 绑定到指定站点配置名
    std::string label;        // 展示名（空则 UI 回退 remotePath）
    std::string remotePath;   // 原始远程路径
};

/// 本地持久化 SSH 端口转发隧道（-L / -R）
struct SshTunnel {
    int id = 0;
    std::string name;                  // 展示名（空则自动生成）
    std::string profileName;           // 已保存站点名，或 "alias:<sshAlias>"
    bool isReverse = false;            // false = 本地转发(-L)；true = 远程转发(-R)
    std::string bindHost = "127.0.0.1";
    int localPort = 0;
    std::string remoteHost = "127.0.0.1";
    int remotePort = 0;
    bool autoStart = true;             // 启动程序时自动创建
};

struct StoreResult {
    bool ok = false;
    std::string errorText;
};

/// SQLite 元数据存储。dbPath：数据库文件路径（单元测试传工作区内临时文件）。
class ProfileStore {
public:
    explicit ProfileStore(const std::string& dbPath);

    /// 建表（CREATE TABLE IF NOT EXISTS；构造后须调用一次）。
    StoreResult init(std::string& errorText);

    /// 按 name upsert（存在 → 更新；不存在 → 插入）。成功回填 p.id（非 const 引用）。
    StoreResult save(Profile& p, std::string& errorText);

    /// 全量加载（id 升序）。false = 查询失败（errorText）。
    bool loadAll(std::vector<Profile>& out, std::string& errorText) const;

    /// 按名称查找。false = 不存在或查询失败。
    bool findByName(const std::string& name, Profile& out, std::string& errorText) const;

    /// 按名称删除。不存在 → ok=false（"not found"，UI 层先确认再删）。
    /// 若删除的是当前启动自动连接配置，一并清除 auto_connect_profile。
    StoreResult removeByName(const std::string& name, std::string& errorText);

    /// 设置下次启动自动连接的配置名称（空串 = 清除）。
    StoreResult setAutoConnectProfile(const std::string& name, std::string& errorText);

    /// 读取下次启动自动连接的配置名称（空串 = 未设置或读取失败）。
    std::string getAutoConnectProfile(std::string& errorText) const;

    /// 通用应用配置键值（存于 app_settings 表；value 为空时删除该键）。
    StoreResult setSetting(const std::string& key, const std::string& value,
                           std::string& errorText);
    std::string getSetting(const std::string& key, std::string& errorText) const;
    /// 查询全部应用配置键值（存于 app_settings 表，按 key 升序）。
    bool loadAllSettings(std::vector<std::pair<std::string, std::string>>& out,
                         std::string& errorText) const;

    // ---- Phase 2 T2.1：常用远程书签路径 ----
    /// 添加或更新书签（按 (profile_name, remote_path) 唯一）。成功回填 b.id。
    StoreResult addBookmark(RemoteBookmark& b, std::string& errorText);

    /// 查询书签：profileName 非空时返回该配置 + 全局（空 profile_name）书签；
    /// profileName 为空时返回全部书签。按 id 升序。
    bool listBookmarks(const std::string& profileName, std::vector<RemoteBookmark>& out,
                       std::string& errorText) const;

    /// 按 id 删除书签。
    StoreResult removeBookmarkById(int id, std::string& errorText);

    // ---- SSH 隧道持久化 ----
    /// 新建（id==0）或更新（id>0）隧道配置。成功回填 t.id。
    StoreResult saveTunnel(SshTunnel& t, std::string& errorText);
    /// 查询全部隧道配置（id 升序）。
    bool loadAllTunnels(std::vector<SshTunnel>& out, std::string& errorText) const;
    /// 按 id 删除隧道配置。
    StoreResult removeTunnelById(int id, std::string& errorText);

private:
    std::string dbPath_;
};

/// Win32 Credential Manager 秘密存储。
/// target 命名："ssh-gui-fm/profile/<name>"；CredentialBlob = UTF-8 字节
/// （密码或私钥口令；空串 = 无秘密，hasSecret=false 语义由调用方约定：
///  writeSecret(空) 等价 deleteSecret）。
/// 非 Windows 平台：全部方法返回失败（项目锁定 Windows，见 phase1 日志 §2）。
class WinCredStore {
public:
    StoreResult writeSecret(const std::string& profileName, const std::string& secret,
                            std::string& errorText);
    /// true = 读到（secretOut 填充）；false = 不存在或失败（errorText 区分）。
    bool readSecret(const std::string& profileName, std::string& secretOut,
                    std::string& errorText) const;
    bool hasSecret(const std::string& profileName, std::string& errorText) const;
    /// 删除。不存在 → ok=true（幂等）。
    StoreResult deleteSecret(const std::string& profileName, std::string& errorText);

    /// target 名（UTF-8）：ssh-gui-fm/profile/<name>。
    static std::string targetFor(const std::string& profileName);

private:
#ifdef _WIN32
    static std::wstring toWide(const std::string& utf8);
#endif
};

} // namespace sshfm::core::profile
