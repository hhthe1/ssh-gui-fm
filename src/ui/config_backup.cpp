#include "ui/config_backup.hpp"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>

#include <algorithm>
#include <fstream>
#include <iterator>
#include <set>

#include "core/app_info.hpp"
#include "core/ssh/ssh_config.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <bcrypt.h>
#endif

namespace sshfm::ui {

namespace {

constexpr const char* kBackupFormat = "ssh-gui-fm-backup";
constexpr int kBackupVersion = 1;
constexpr int kPbkdf2Iterations = 100000;
constexpr int kSaltBytes = 16;
constexpr int kNonceBytes = 12;
constexpr int kTagBytes = 16;
constexpr int kKeyBytes = 32;

bool isSafeKeyFileName(const QString& name) {
    if (name.isEmpty() || name.contains(QLatin1Char('/')) || name.contains(QLatin1Char('\\')) ||
        name.contains(QStringLiteral("..")) || name.contains(QLatin1Char(':'))) {
        return false;
    }
    return true;
}

bool isExcludedSshFile(const QString& lowerName) {
    if (lowerName == QLatin1String("config") ||
        lowerName.startsWith(QLatin1String("config.")) ||
        lowerName == QLatin1String("known_hosts") ||
        lowerName.startsWith(QLatin1String("known_hosts")) ||
        lowerName == QLatin1String("authorized_keys") ||
        lowerName.startsWith(QLatin1String("authorized_keys")) ||
        lowerName == QLatin1String("environment") ||
        lowerName == QLatin1String("rc") ||
        lowerName.contains(QLatin1String(".bak"))) {
        return true;
    }
    return false;
}

bool looksLikeSshKeyName(const QString& fileName) {
    const QString lower = fileName.toLower();
    if (isExcludedSshFile(lower)) {
        return false;
    }
    return lower.startsWith(QLatin1String("id_")) ||
           lower.endsWith(QLatin1String(".pub")) ||
           lower.endsWith(QLatin1String(".pem")) ||
           lower.endsWith(QLatin1String("_rsa")) ||
           lower.endsWith(QLatin1String("_ed25519")) ||
           lower.endsWith(QLatin1String("_ecdsa")) ||
           lower.endsWith(QLatin1String("_dsa"));
}

std::vector<core::ssh::SshConfigHost> loadDefaultSshHostsInternal() {
    const std::string cfgPath = core::ssh::defaultSshConfigPath();
    if (cfgPath.empty()) {
        return {};
    }
    std::ifstream in(cfgPath, std::ios::binary);
    if (!in) {
        return {};
    }
    return core::ssh::parseSshConfig(
        std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>()));
}

QByteArray readAllFileBytes(const QString& path, bool& ok) {
    ok = false;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        return {};
    }
    const QByteArray bytes = f.readAll();
    ok = true;
    return bytes;
}

bool writeFileAtomic(const QString& path, const QByteArray& bytes, QString& errorOut) {
    const QFileInfo fi(path);
    QDir().mkpath(fi.absolutePath());
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        errorOut = f.errorString();
        return false;
    }
    if (!bytes.isEmpty() && f.write(bytes) != bytes.size()) {
        errorOut = f.errorString();
        f.cancelWriting();
        return false;
    }
    if (!f.commit()) {
        errorOut = f.errorString();
        return false;
    }
    return true;
}

bool backupFileIfExists(const QString& path, QString& errorOut) {
    if (!QFileInfo::exists(path)) {
        return true;
    }
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"));
    const QString bakPath = path + QStringLiteral(".bak-") + stamp;
    QFile::remove(bakPath);
    if (!QFile::copy(path, bakPath)) {
        errorOut = QCoreApplication::translate("sshfm::ui::ConfigBackup",
                                               "备份现有文件失败：%1").arg(path);
        return false;
    }
    return true;
}

#ifdef _WIN32
bool deriveKeyPbkdf2(const QString& password, const QByteArray& salt, int iterations,
                     QByteArray& keyOut, QString& errorOut) {
    BCRYPT_ALG_HANDLE hPrf = nullptr;
    NTSTATUS st = BCryptOpenAlgorithmProvider(&hPrf, BCRYPT_SHA256_ALGORITHM, nullptr,
                                              BCRYPT_ALG_HANDLE_HMAC_FLAG);
    if (st < 0) {
        errorOut = QCoreApplication::translate("sshfm::ui::ConfigBackup",
                                               "无法初始化 SHA256 算法（0x%1）")
                       .arg(static_cast<unsigned int>(st), 0, 16);
        return false;
    }
    const QByteArray pwUtf8 = password.toUtf8();
    keyOut.resize(kKeyBytes);
    st = BCryptDeriveKeyPBKDF2(
        hPrf,
        reinterpret_cast<PUCHAR>(const_cast<char*>(pwUtf8.constData())),
        static_cast<ULONG>(pwUtf8.size()),
        reinterpret_cast<PUCHAR>(const_cast<char*>(salt.constData())),
        static_cast<ULONG>(salt.size()),
        static_cast<ULONGLONG>(iterations),
        reinterpret_cast<PUCHAR>(keyOut.data()),
        static_cast<ULONG>(keyOut.size()),
        0);
    BCryptCloseAlgorithmProvider(hPrf, 0);
    if (st < 0) {
        errorOut = QCoreApplication::translate("sshfm::ui::ConfigBackup",
                                               "派生加密密钥失败（0x%1）")
                       .arg(static_cast<unsigned int>(st), 0, 16);
        return false;
    }
    return true;
}

bool aesGcmEncrypt(const QByteArray& plaintext, const QString& password,
                   QByteArray& saltOut, QByteArray& nonceOut,
                   QByteArray& tagOut, QByteArray& cipherOut, QString& errorOut) {
    saltOut.resize(kSaltBytes);
    nonceOut.resize(kNonceBytes);
    tagOut.resize(kTagBytes);
    if (BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(saltOut.data()), kSaltBytes,
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0 ||
        BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(nonceOut.data()), kNonceBytes,
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) {
        errorOut = QCoreApplication::translate("sshfm::ui::ConfigBackup", "生成随机盐/Nonce 失败");
        return false;
    }
    QByteArray key;
    if (!deriveKeyPbkdf2(password, saltOut, kPbkdf2Iterations, key, errorOut)) {
        return false;
    }

    BCRYPT_ALG_HANDLE hAes = nullptr;
    NTSTATUS st = BCryptOpenAlgorithmProvider(&hAes, BCRYPT_AES_ALGORITHM, nullptr, 0);
    if (st < 0) {
        errorOut = QCoreApplication::translate("sshfm::ui::ConfigBackup", "无法初始化 AES 算法");
        return false;
    }
    st = BCryptSetProperty(
        hAes, BCRYPT_CHAINING_MODE,
        reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_GCM)),
        sizeof(BCRYPT_CHAIN_MODE_GCM), 0);
    BCRYPT_KEY_HANDLE hKey = nullptr;
    if (st >= 0) {
        st = BCryptGenerateSymmetricKey(
            hAes, &hKey, nullptr, 0,
            reinterpret_cast<PUCHAR>(key.data()), static_cast<ULONG>(key.size()), 0);
    }
    if (st < 0) {
        if (hKey) BCryptDestroyKey(hKey);
        BCryptCloseAlgorithmProvider(hAes, 0);
        errorOut = QCoreApplication::translate("sshfm::ui::ConfigBackup", "创建 AES 密钥失败");
        return false;
    }

    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO authInfo;
    BCRYPT_INIT_AUTH_MODE_INFO(authInfo);
    authInfo.pbNonce = reinterpret_cast<PUCHAR>(nonceOut.data());
    authInfo.cbNonce = static_cast<ULONG>(nonceOut.size());
    authInfo.pbTag = reinterpret_cast<PUCHAR>(tagOut.data());
    authInfo.cbTag = static_cast<ULONG>(tagOut.size());

    cipherOut.resize(plaintext.size());
    ULONG outLen = 0;
    st = BCryptEncrypt(
        hKey,
        reinterpret_cast<PUCHAR>(const_cast<char*>(plaintext.constData())),
        static_cast<ULONG>(plaintext.size()),
        &authInfo, nullptr, 0,
        reinterpret_cast<PUCHAR>(cipherOut.data()),
        static_cast<ULONG>(cipherOut.size()),
        &outLen, 0);
    BCryptDestroyKey(hKey);
    BCryptCloseAlgorithmProvider(hAes, 0);
    if (st < 0) {
        errorOut = QCoreApplication::translate("sshfm::ui::ConfigBackup", "加密失败（0x%1）")
                       .arg(static_cast<unsigned int>(st), 0, 16);
        return false;
    }
    cipherOut.resize(static_cast<qsizetype>(outLen));
    return true;
}

bool aesGcmDecrypt(const QByteArray& ciphertext, const QString& password,
                   const QByteArray& salt, const QByteArray& nonce,
                   const QByteArray& tag, int iterations,
                   QByteArray& plainOut, QString& errorOut) {
    QByteArray key;
    if (!deriveKeyPbkdf2(password, salt, iterations, key, errorOut)) {
        return false;
    }
    BCRYPT_ALG_HANDLE hAes = nullptr;
    NTSTATUS st = BCryptOpenAlgorithmProvider(&hAes, BCRYPT_AES_ALGORITHM, nullptr, 0);
    if (st < 0) {
        errorOut = QCoreApplication::translate("sshfm::ui::ConfigBackup", "无法初始化 AES 算法");
        return false;
    }
    st = BCryptSetProperty(
        hAes, BCRYPT_CHAINING_MODE,
        reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_GCM)),
        sizeof(BCRYPT_CHAIN_MODE_GCM), 0);
    BCRYPT_KEY_HANDLE hKey = nullptr;
    if (st >= 0) {
        st = BCryptGenerateSymmetricKey(
            hAes, &hKey, nullptr, 0,
            reinterpret_cast<PUCHAR>(key.data()), static_cast<ULONG>(key.size()), 0);
    }
    if (st < 0) {
        if (hKey) BCryptDestroyKey(hKey);
        BCryptCloseAlgorithmProvider(hAes, 0);
        errorOut = QCoreApplication::translate("sshfm::ui::ConfigBackup", "创建 AES 密钥失败");
        return false;
    }

    QByteArray tagCopy = tag;
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO authInfo;
    BCRYPT_INIT_AUTH_MODE_INFO(authInfo);
    authInfo.pbNonce = reinterpret_cast<PUCHAR>(const_cast<char*>(nonce.constData()));
    authInfo.cbNonce = static_cast<ULONG>(nonce.size());
    authInfo.pbTag = reinterpret_cast<PUCHAR>(tagCopy.data());
    authInfo.cbTag = static_cast<ULONG>(tagCopy.size());

    plainOut.resize(ciphertext.size());
    ULONG outLen = 0;
    st = BCryptDecrypt(
        hKey,
        reinterpret_cast<PUCHAR>(const_cast<char*>(ciphertext.constData())),
        static_cast<ULONG>(ciphertext.size()),
        &authInfo, nullptr, 0,
        reinterpret_cast<PUCHAR>(plainOut.data()),
        static_cast<ULONG>(plainOut.size()),
        &outLen, 0);
    BCryptDestroyKey(hKey);
    BCryptCloseAlgorithmProvider(hAes, 0);
    if (st < 0) {
        errorOut = QCoreApplication::translate("sshfm::ui::ConfigBackup",
                                               "解密失败：备份密码错误或文件已损坏。");
        return false;
    }
    plainOut.resize(static_cast<qsizetype>(outLen));
    return true;
}
#endif

QJsonObject payloadToJson(const ConfigBackupData& data) {
    QJsonObject obj;

    QJsonArray profArr;
    for (const auto& p : data.profiles) {
        QJsonObject po;
        po.insert(QStringLiteral("name"), QString::fromStdString(p.name));
        po.insert(QStringLiteral("host"), QString::fromStdString(p.host));
        po.insert(QStringLiteral("port"), p.port);
        po.insert(QStringLiteral("username"), QString::fromStdString(p.username));
        po.insert(QStringLiteral("authMethod"), static_cast<int>(p.authMethod));
        po.insert(QStringLiteral("privateKeyPath"), QString::fromStdString(p.privateKeyPath));
        po.insert(QStringLiteral("keepaliveIntervalSec"), p.keepaliveIntervalSec);
        po.insert(QStringLiteral("proxyJump"), QString::fromStdString(p.proxyJump));
        profArr.append(po);
    }
    obj.insert(QStringLiteral("profiles"), profArr);

    QJsonArray bmArr;
    for (const auto& b : data.bookmarks) {
        QJsonObject bo;
        bo.insert(QStringLiteral("profileName"), QString::fromStdString(b.profileName));
        bo.insert(QStringLiteral("label"), QString::fromStdString(b.label));
        bo.insert(QStringLiteral("remotePath"), QString::fromStdString(b.remotePath));
        bmArr.append(bo);
    }
    obj.insert(QStringLiteral("bookmarks"), bmArr);

    QJsonArray tunArr;
    for (const auto& t : data.tunnels) {
        QJsonObject to;
        to.insert(QStringLiteral("name"), QString::fromStdString(t.name));
        to.insert(QStringLiteral("profileName"), QString::fromStdString(t.profileName));
        to.insert(QStringLiteral("isReverse"), t.isReverse);
        to.insert(QStringLiteral("bindHost"), QString::fromStdString(t.bindHost));
        to.insert(QStringLiteral("localPort"), t.localPort);
        to.insert(QStringLiteral("remoteHost"), QString::fromStdString(t.remoteHost));
        to.insert(QStringLiteral("remotePort"), t.remotePort);
        to.insert(QStringLiteral("autoStart"), t.autoStart);
        tunArr.append(to);
    }
    obj.insert(QStringLiteral("tunnels"), tunArr);

    QJsonObject settingsObj;
    for (const auto& kv : data.settings) {
        settingsObj.insert(QString::fromStdString(kv.first), QString::fromStdString(kv.second));
    }
    obj.insert(QStringLiteral("settings"), settingsObj);

    QJsonObject credObj;
    for (const auto& kv : data.credentials) {
        credObj.insert(QString::fromStdString(kv.first), QString::fromStdString(kv.second));
    }
    obj.insert(QStringLiteral("credentials"), credObj);

    if (data.hasSshConfig) {
        QJsonObject cfgObj;
        cfgObj.insert(QStringLiteral("present"), true);
        cfgObj.insert(QStringLiteral("contentBase64"),
                      QString::fromLatin1(data.sshConfigBytes.toBase64()));
        obj.insert(QStringLiteral("sshConfig"), cfgObj);
    }

    QJsonArray keysArr;
    for (const auto& k : data.sshKeys) {
        QJsonObject ko;
        ko.insert(QStringLiteral("fileName"), k.fileName);
        ko.insert(QStringLiteral("contentBase64"), QString::fromLatin1(k.content.toBase64()));
        keysArr.append(ko);
    }
    obj.insert(QStringLiteral("sshKeys"), keysArr);

    return obj;
}

void jsonToPayload(const QJsonObject& obj, ConfigBackupData& out) {
    out.profiles.clear();
    for (const QJsonValue& v : obj.value(QStringLiteral("profiles")).toArray()) {
        const QJsonObject po = v.toObject();
        core::profile::Profile p;
        p.name = po.value(QStringLiteral("name")).toString().toStdString();
        p.host = po.value(QStringLiteral("host")).toString().toStdString();
        p.port = po.value(QStringLiteral("port")).toInt(22);
        p.username = po.value(QStringLiteral("username")).toString().toStdString();
        p.authMethod = static_cast<core::profile::AuthMethod>(
            po.value(QStringLiteral("authMethod")).toInt(0));
        p.privateKeyPath = po.value(QStringLiteral("privateKeyPath")).toString().toStdString();
        p.keepaliveIntervalSec = po.value(QStringLiteral("keepaliveIntervalSec")).toInt(30);
        p.proxyJump = po.value(QStringLiteral("proxyJump")).toString().toStdString();
        if (!p.name.empty() && !p.host.empty()) {
            out.profiles.push_back(std::move(p));
        }
    }

    out.bookmarks.clear();
    for (const QJsonValue& v : obj.value(QStringLiteral("bookmarks")).toArray()) {
        const QJsonObject bo = v.toObject();
        core::profile::RemoteBookmark b;
        b.profileName = bo.value(QStringLiteral("profileName")).toString().toStdString();
        b.label = bo.value(QStringLiteral("label")).toString().toStdString();
        b.remotePath = bo.value(QStringLiteral("remotePath")).toString().toStdString();
        if (!b.remotePath.empty()) {
            out.bookmarks.push_back(std::move(b));
        }
    }

    out.tunnels.clear();
    for (const QJsonValue& v : obj.value(QStringLiteral("tunnels")).toArray()) {
        const QJsonObject to = v.toObject();
        core::profile::SshTunnel t;
        t.name = to.value(QStringLiteral("name")).toString().toStdString();
        t.profileName = to.value(QStringLiteral("profileName")).toString().toStdString();
        t.isReverse = to.value(QStringLiteral("isReverse")).toBool(false);
        t.bindHost = to.value(QStringLiteral("bindHost")).toString(QStringLiteral("127.0.0.1")).toStdString();
        t.localPort = to.value(QStringLiteral("localPort")).toInt(0);
        t.remoteHost = to.value(QStringLiteral("remoteHost")).toString(QStringLiteral("127.0.0.1")).toStdString();
        t.remotePort = to.value(QStringLiteral("remotePort")).toInt(0);
        t.autoStart = to.value(QStringLiteral("autoStart")).toBool(true);
        if (!t.profileName.empty() && t.localPort > 0 && t.remotePort > 0) {
            out.tunnels.push_back(std::move(t));
        }
    }

    out.settings.clear();
    const QJsonObject sObj = obj.value(QStringLiteral("settings")).toObject();
    for (auto it = sObj.begin(); it != sObj.end(); ++it) {
        out.settings.emplace_back(it.key().toStdString(), it.value().toString().toStdString());
    }

    out.credentials.clear();
    const QJsonObject cObj = obj.value(QStringLiteral("credentials")).toObject();
    for (auto it = cObj.begin(); it != cObj.end(); ++it) {
        out.credentials.emplace_back(it.key().toStdString(), it.value().toString().toStdString());
    }

    out.hasSshConfig = false;
    out.sshConfigBytes.clear();
    const QJsonObject cfgObj = obj.value(QStringLiteral("sshConfig")).toObject();
    if (cfgObj.value(QStringLiteral("present")).toBool(false)) {
        out.hasSshConfig = true;
        out.sshConfigBytes = QByteArray::fromBase64(
            cfgObj.value(QStringLiteral("contentBase64")).toString().toLatin1());
    }

    out.sshKeys.clear();
    for (const QJsonValue& v : obj.value(QStringLiteral("sshKeys")).toArray()) {
        const QJsonObject ko = v.toObject();
        const QString name = ko.value(QStringLiteral("fileName")).toString();
        if (!isSafeKeyFileName(name)) {
            continue;
        }
        SshKeyFileEntry entry;
        entry.fileName = name;
        entry.content = QByteArray::fromBase64(
            ko.value(QStringLiteral("contentBase64")).toString().toLatin1());
        out.sshKeys.push_back(std::move(entry));
    }
}

} // namespace

QString defaultSshDirectory() {
    const QString home = QStandardPaths::writableLocation(QStandardPaths::HomeLocation);
    return QDir::toNativeSeparators(QDir(home).filePath(QStringLiteral(".ssh")));
}

QStringList discoverSshKeyFiles() {
    const QString sshDirPath = defaultSshDirectory();
    const QDir sshDir(sshDirPath);
    if (!sshDir.exists()) {
        return {};
    }

    std::set<QString> names;
    const QFileInfoList entries = sshDir.entryInfoList(QDir::Files | QDir::Readable);
    for (const QFileInfo& fi : entries) {
        const QString fn = fi.fileName();
        if (isSafeKeyFileName(fn) && looksLikeSshKeyName(fn)) {
            names.insert(fn);
        }
    }

    // 补充 ~/.ssh/config 的 IdentityFile 引用的同目录密钥文件（含 .pub 配对）
    const auto hosts = loadDefaultSshHostsInternal();
    for (const auto& h : hosts) {
        if (h.identityFile.empty()) {
            continue;
        }
        QString idPath = QString::fromStdString(h.identityFile);
        if (idPath.startsWith(QStringLiteral("~/")) || idPath.startsWith(QStringLiteral("~\\"))) {
            idPath = QDir(QStandardPaths::writableLocation(QStandardPaths::HomeLocation))
                         .filePath(idPath.mid(2));
        }
        const QFileInfo idFi(idPath);
        if (idFi.absolutePath().compare(sshDir.absolutePath(), Qt::CaseInsensitive) == 0 &&
            idFi.exists() && isSafeKeyFileName(idFi.fileName()) &&
            !isExcludedSshFile(idFi.fileName().toLower())) {
            names.insert(idFi.fileName());
            const QString pubName = idFi.fileName() + QStringLiteral(".pub");
            if (QFileInfo::exists(sshDir.filePath(pubName))) {
                names.insert(pubName);
            }
        }
    }

    QStringList out;
    for (const QString& n : names) {
        out.push_back(n);
    }
    return out;
}

bool isBackupFileEncrypted(const QString& filePath, bool& encryptedOut, QString& errorOut) {
    encryptedOut = false;
    bool ok = false;
    const QByteArray bytes = readAllFileBytes(filePath, ok);
    if (!ok) {
        errorOut = QCoreApplication::translate("sshfm::ui::ConfigBackup",
                                               "无法读取备份文件：%1").arg(filePath);
        return false;
    }
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(bytes, &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        errorOut = QCoreApplication::translate("sshfm::ui::ConfigBackup",
                                               "备份文件格式无效：%1").arg(pe.errorString());
        return false;
    }
    const QJsonObject root = doc.object();
    if (root.value(QStringLiteral("format")).toString() != QLatin1String(kBackupFormat)) {
        errorOut = QCoreApplication::translate("sshfm::ui::ConfigBackup",
                                               "不是有效的 ssh-gui-fm 配置备份文件。");
        return false;
    }
    encryptedOut = root.value(QStringLiteral("encrypted")).toBool(false);
    return true;
}

ConfigBackupData collectBackupData(const core::profile::ProfileStore* store,
                                   const core::profile::WinCredStore* creds,
                                   const BackupOptions& opts) {
    ConfigBackupData data;
    data.createdAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
    data.appVersion = QString::fromLatin1(core::kAppVersion);

    std::string err;
    std::vector<core::profile::Profile> allProfiles;
    if (store != nullptr) {
        (void)store->loadAll(allProfiles, err);
    }
    const auto sshHosts = loadDefaultSshHostsInternal();

    if (opts.includeProfiles) {
        data.profiles = allProfiles;
    }
    if (opts.includeBookmarks && store != nullptr) {
        (void)store->listBookmarks(std::string(), data.bookmarks, err);
    }
    if (opts.includeTunnels && store != nullptr) {
        (void)store->loadAllTunnels(data.tunnels, err);
    }
    if (opts.includeSettings && store != nullptr) {
        (void)store->loadAllSettings(data.settings, err);
    }
    if (opts.includeCredentials && creds != nullptr) {
        std::set<std::string> candidateKeys;
        auto addJumpKeys = [&](const std::string& proxyJump) {
            if (proxyJump.empty()) {
                return;
            }
            std::vector<core::ssh::JumpHopSpec> hops;
            std::string jErr;
            if (core::ssh::resolveProxyJumpChain(sshHosts, proxyJump, hops, jErr)) {
                for (const auto& hop : hops) {
                    if (!hop.host.empty()) {
                        const int hp = hop.port > 0 ? hop.port : 22;
                        candidateKeys.insert("host:" + hop.user + "@" + hop.host + ":" +
                                             std::to_string(hp));
                    }
                }
            }
        };
        for (const auto& p : allProfiles) {
            candidateKeys.insert(p.name);
            candidateKeys.insert("alias:" + p.name);
            const int port = p.port > 0 ? p.port : 22;
            candidateKeys.insert("host:" + p.username + "@" + p.host + ":" +
                                 std::to_string(port));
            addJumpKeys(p.proxyJump);
        }
        for (const auto& h : sshHosts) {
            candidateKeys.insert("alias:" + h.alias);
            addJumpKeys(h.proxyJump);
        }
        for (const std::string& key : candidateKeys) {
            std::string secret;
            std::string cErr;
            if (creds->readSecret(key, secret, cErr) && !secret.empty()) {
                data.credentials.emplace_back(key, secret);
            }
        }
    }

    const QDir sshDir(defaultSshDirectory());
    if (opts.includeSshConfig && sshDir.exists()) {
        bool ok = false;
        const QByteArray bytes =
            readAllFileBytes(sshDir.filePath(QStringLiteral("config")), ok);
        if (ok) {
            data.hasSshConfig = true;
            data.sshConfigBytes = bytes;
        }
    }
    if (opts.includeSshKeys && sshDir.exists()) {
        for (const QString& fn : discoverSshKeyFiles()) {
            bool ok = false;
            const QByteArray bytes = readAllFileBytes(sshDir.filePath(fn), ok);
            if (ok) {
                data.sshKeys.push_back(SshKeyFileEntry{fn, bytes});
            }
        }
    }
    return data;
}

bool writeBackupFile(const QString& filePath,
                     const ConfigBackupData& data,
                     const QString& password,
                     QString& errorOut) {
    QJsonObject root;
    root.insert(QStringLiteral("format"), QString::fromLatin1(kBackupFormat));
    root.insert(QStringLiteral("version"), kBackupVersion);
    root.insert(QStringLiteral("createdAt"), data.createdAt);
    root.insert(QStringLiteral("appVersion"), data.appVersion);

    const QJsonObject payloadObj = payloadToJson(data);
    if (password.isEmpty()) {
        root.insert(QStringLiteral("encrypted"), false);
        root.insert(QStringLiteral("payload"), payloadObj);
    } else {
#ifdef _WIN32
        const QByteArray plainBytes =
            QJsonDocument(payloadObj).toJson(QJsonDocument::Compact);
        QByteArray salt, nonce, tag, cipher;
        if (!aesGcmEncrypt(plainBytes, password, salt, nonce, tag, cipher, errorOut)) {
            return false;
        }
        root.insert(QStringLiteral("encrypted"), true);
        root.insert(QStringLiteral("kdf"), QStringLiteral("PBKDF2-HMAC-SHA256"));
        root.insert(QStringLiteral("iterations"), kPbkdf2Iterations);
        root.insert(QStringLiteral("cipher"), QStringLiteral("AES-256-GCM"));
        root.insert(QStringLiteral("salt"), QString::fromLatin1(salt.toBase64()));
        root.insert(QStringLiteral("nonce"), QString::fromLatin1(nonce.toBase64()));
        root.insert(QStringLiteral("tag"), QString::fromLatin1(tag.toBase64()));
        root.insert(QStringLiteral("ciphertext"), QString::fromLatin1(cipher.toBase64()));
#else
        errorOut = QCoreApplication::translate("sshfm::ui::ConfigBackup",
                                               "当前平台暂不支持加密备份。");
        return false;
#endif
    }

    const QByteArray outBytes = QJsonDocument(root).toJson(QJsonDocument::Indented);
    return writeFileAtomic(filePath, outBytes, errorOut);
}

bool readBackupFile(const QString& filePath,
                    const QString& password,
                    ConfigBackupData& out,
                    QString& errorOut) {
    bool ok = false;
    const QByteArray bytes = readAllFileBytes(filePath, ok);
    if (!ok) {
        errorOut = QCoreApplication::translate("sshfm::ui::ConfigBackup",
                                               "无法读取备份文件：%1").arg(filePath);
        return false;
    }
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(bytes, &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        errorOut = QCoreApplication::translate("sshfm::ui::ConfigBackup",
                                               "备份文件格式无效：%1").arg(pe.errorString());
        return false;
    }
    const QJsonObject root = doc.object();
    if (root.value(QStringLiteral("format")).toString() != QLatin1String(kBackupFormat)) {
        errorOut = QCoreApplication::translate("sshfm::ui::ConfigBackup",
                                               "不是有效的 ssh-gui-fm 配置备份文件。");
        return false;
    }
    out = ConfigBackupData{};
    out.createdAt = root.value(QStringLiteral("createdAt")).toString();
    out.appVersion = root.value(QStringLiteral("appVersion")).toString();

    if (!root.value(QStringLiteral("encrypted")).toBool(false)) {
        jsonToPayload(root.value(QStringLiteral("payload")).toObject(), out);
        return true;
    }

#ifdef _WIN32
    if (password.isEmpty()) {
        errorOut = QCoreApplication::translate("sshfm::ui::ConfigBackup", "请输入备份解密密码。");
        return false;
    }
    const int iterations = root.value(QStringLiteral("iterations")).toInt(kPbkdf2Iterations);
    const QByteArray salt =
        QByteArray::fromBase64(root.value(QStringLiteral("salt")).toString().toLatin1());
    const QByteArray nonce =
        QByteArray::fromBase64(root.value(QStringLiteral("nonce")).toString().toLatin1());
    const QByteArray tag =
        QByteArray::fromBase64(root.value(QStringLiteral("tag")).toString().toLatin1());
    const QByteArray cipher =
        QByteArray::fromBase64(root.value(QStringLiteral("ciphertext")).toString().toLatin1());
    if (salt.size() != kSaltBytes || nonce.size() != kNonceBytes || tag.size() != kTagBytes) {
        errorOut = QCoreApplication::translate("sshfm::ui::ConfigBackup", "加密备份元数据已损坏。");
        return false;
    }
    QByteArray plainBytes;
    if (!aesGcmDecrypt(cipher, password, salt, nonce, tag, iterations, plainBytes, errorOut)) {
        return false;
    }
    const QJsonDocument pDoc = QJsonDocument::fromJson(plainBytes, &pe);
    if (pe.error != QJsonParseError::NoError || !pDoc.isObject()) {
        errorOut = QCoreApplication::translate("sshfm::ui::ConfigBackup", "备份载荷解析失败。");
        return false;
    }
    jsonToPayload(pDoc.object(), out);
    return true;
#else
    errorOut = QCoreApplication::translate("sshfm::ui::ConfigBackup",
                                           "当前平台暂不支持解密备份。");
    return false;
#endif
}

bool applyBackupData(core::profile::ProfileStore* store,
                     core::profile::WinCredStore* creds,
                     const ConfigBackupData& data,
                     const BackupOptions& opts,
                     ImportSummary& summary,
                     QString& errorOut) {
    summary = ImportSummary{};
    std::string err;

    if (opts.includeProfiles && store != nullptr) {
        for (auto p : data.profiles) {
            p.id = 0;  // 按 name upsert
            if (!store->save(p, err).ok) {
                errorOut = QString::fromStdString(err);
                return false;
            }
            ++summary.profilesImported;
        }
    }

    if (opts.includeBookmarks && store != nullptr) {
        for (auto b : data.bookmarks) {
            b.id = 0;
            if (store->addBookmark(b, err).ok) {
                ++summary.bookmarksImported;
            }
        }
    }

    if (opts.includeTunnels && store != nullptr) {
        std::vector<core::profile::SshTunnel> existing;
        (void)store->loadAllTunnels(existing, err);
        for (auto t : data.tunnels) {
            t.id = 0;
            // 按 (profileName, isReverse, bindHost, localPort, remoteHost, remotePort) 去重更新
            for (const auto& ex : existing) {
                if (ex.profileName == t.profileName && ex.isReverse == t.isReverse &&
                    ex.bindHost == t.bindHost && ex.localPort == t.localPort &&
                    ex.remoteHost == t.remoteHost && ex.remotePort == t.remotePort) {
                    t.id = ex.id;
                    break;
                }
            }
            if (store->saveTunnel(t, err).ok) {
                ++summary.tunnelsImported;
            }
        }
    }

    if (opts.includeSettings && store != nullptr) {
        const std::string prevLang = store->getSetting("ui_language", err);
        for (const auto& kv : data.settings) {
            if (store->setSetting(kv.first, kv.second, err).ok) {
                ++summary.settingsImported;
                if (kv.first == "ui_language" && kv.second != prevLang) {
                    summary.languageChanged = true;
                }
                if (kv.first.rfind("theme_", 0) == 0 || kv.first == "editor_dark_theme") {
                    summary.themeChanged = true;
                }
            }
        }
    }

    if (opts.includeCredentials && creds != nullptr) {
        for (const auto& kv : data.credentials) {
            if (creds->writeSecret(kv.first, kv.second, err).ok) {
                ++summary.credentialsImported;
            }
        }
    }

    const QDir sshDir(defaultSshDirectory());
    if ((opts.includeSshConfig && data.hasSshConfig) ||
        (opts.includeSshKeys && !data.sshKeys.empty())) {
        QDir().mkpath(sshDir.absolutePath());
    }

    if (opts.includeSshConfig && data.hasSshConfig) {
        const QString cfgPath = sshDir.filePath(QStringLiteral("config"));
        if (QFileInfo::exists(cfgPath) && !opts.overwriteExistingSshFiles) {
            summary.sshConfigSkipped = true;
        } else {
            if (opts.backupExistingSshFiles && !backupFileIfExists(cfgPath, errorOut)) {
                return false;
            }
            if (!writeFileAtomic(cfgPath, data.sshConfigBytes, errorOut)) {
                return false;
            }
            summary.sshConfigWritten = true;
        }
    }

    if (opts.includeSshKeys) {
        for (const auto& k : data.sshKeys) {
            if (!isSafeKeyFileName(k.fileName)) {
                continue;
            }
            const QString keyPath = sshDir.filePath(k.fileName);
            if (QFileInfo::exists(keyPath) && !opts.overwriteExistingSshFiles) {
                ++summary.sshKeysSkipped;
                continue;
            }
            if (opts.backupExistingSshFiles && !backupFileIfExists(keyPath, errorOut)) {
                return false;
            }
            if (!writeFileAtomic(keyPath, k.content, errorOut)) {
                return false;
            }
            ++summary.sshKeysWritten;
        }
    }

    return true;
}

} // namespace sshfm::ui
