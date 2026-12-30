#pragma once

// ============================================================================
// 配置导出与导入引擎（ConfigBackup）
//
// 支持可选项：
//   - 站点配置（profiles）、常用远程书签（remote_bookmarks）、SSH 隧道（ssh_tunnels）
//   - 应用设置与主题（app_settings）
//   - 已保存密码/跳板凭据（Windows Credential Manager）
//   - 系统 ~/.ssh/config 与 ~/.ssh/ 公私钥文件（排除 known_hosts/authorized_keys）
// 安全：
//   - 可选使用备份密码经 Windows CNG PBKDF2-HMAC-SHA256 + AES-256-GCM 认证加密；
//   - 导入覆盖已有 ~/.ssh/* 文件时默认先备份为 .bak-<timestamp>；
//   - 校验所有导出/导入文件名，严防路径穿越。
// ============================================================================

#include <QByteArray>
#include <QString>
#include <QStringList>

#include <string>
#include <utility>
#include <vector>

#include "core/profile/profile_store.hpp"

namespace sshfm::ui {

struct SshKeyFileEntry {
    QString fileName;   // 仅文件名（不含目录分隔符）
    QByteArray content; // 原始字节
};

struct BackupOptions {
    bool includeProfiles = true;
    bool includeBookmarks = true;
    bool includeTunnels = true;
    bool includeSettings = true;
    bool includeCredentials = false;
    bool includeSshConfig = true;
    bool includeSshKeys = false;
    bool overwriteExistingSshFiles = false;  // 导入时是否覆盖已存在的 ~/.ssh/* 文件
    bool backupExistingSshFiles = true;      // 覆盖前备份为 .bak-<timestamp>
};

struct ConfigBackupData {
    QString createdAt;
    QString appVersion;
    std::vector<core::profile::Profile> profiles;
    std::vector<core::profile::RemoteBookmark> bookmarks;
    std::vector<core::profile::SshTunnel> tunnels;
    std::vector<std::pair<std::string, std::string>> settings;
    std::vector<std::pair<std::string, std::string>> credentials;
    bool hasSshConfig = false;
    QByteArray sshConfigBytes;
    std::vector<SshKeyFileEntry> sshKeys;
};

struct ImportSummary {
    int profilesImported = 0;
    int bookmarksImported = 0;
    int tunnelsImported = 0;
    int settingsImported = 0;
    int credentialsImported = 0;
    bool sshConfigWritten = false;
    bool sshConfigSkipped = false;
    int sshKeysWritten = 0;
    int sshKeysSkipped = 0;
    bool languageChanged = false;
    bool themeChanged = false;
};

/// 定位用户 ~/.ssh 目录。
QString defaultSshDirectory();

/// 扫描 ~/.ssh/ 下可安全打包的公私钥文件名（排除 known_hosts / authorized_keys / config 等）。
QStringList discoverSshKeyFiles();

/// 校验备份文件是否加密（不解密载荷）。
bool isBackupFileEncrypted(const QString& filePath, bool& encryptedOut, QString& errorOut);

/// 从本机采集所选配置与 ~/.ssh 文件。
ConfigBackupData collectBackupData(const core::profile::ProfileStore* store,
                                   const core::profile::WinCredStore* creds,
                                   const BackupOptions& opts);

/// 将备份数据序列化并写入 .sshfm-backup（password 非空时启用 AES-256-GCM 加密）。
bool writeBackupFile(const QString& filePath,
                     const ConfigBackupData& data,
                     const QString& password,
                     QString& errorOut);

/// 读取并解析（若加密则解密）备份文件。
bool readBackupFile(const QString& filePath,
                    const QString& password,
                    ConfigBackupData& out,
                    QString& errorOut);

/// 将备份数据按选项导入本机 SQLite / Credential Manager / ~/.ssh/。
bool applyBackupData(core::profile::ProfileStore* store,
                     core::profile::WinCredStore* creds,
                     const ConfigBackupData& data,
                     const BackupOptions& opts,
                     ImportSummary& summary,
                     QString& errorOut);

} // namespace sshfm::ui
