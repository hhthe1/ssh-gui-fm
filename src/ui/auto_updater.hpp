#pragma once

// ============================================================================
// GitHub Releases 自动更新器（AutoUpdater）
//
// - 启动时静默检查（失败/离线/无更新不打扰用户），也可手动触发检查；
// - 语义化版本比较 vs core::kAppVersion；
// - 发现新版本后弹窗展示更新说明，用户确认后下载 Windows x64 zip、可选校验
//   SHA-256、生成辅助 PowerShell 脚本并在退出后原地覆盖安装并自动重启。
// ============================================================================

#include <QObject>
#include <QString>
#include <QUrl>

class QNetworkAccessManager;
class QNetworkReply;
class QWidget;

namespace sshfm::ui {

struct ReleaseInfo {
    QString tagName;         // e.g. "v0.2.0"
    QString version;         // e.g. "0.2.0"
    QString body;            // Release notes (Markdown)
    QUrl htmlUrl;            // Release web page
    QString assetName;       // e.g. "ssh-gui-fm-v0.2.0-win64.zip"
    QUrl assetDownloadUrl;   // Direct browser_download_url
    qint64 assetSize = 0;
    QString expectedSha256;  // Optional SHA-256 extracted from release body
};

class AutoUpdater : public QObject {
    Q_OBJECT
public:
    static constexpr const char* kDefaultRepo = "hhthe1/ssh-gui-fm";

    explicit AutoUpdater(QWidget* parentWindow, QObject* parent = nullptr);

    /// 语义化版本比较：a < b 返回 -1，a == b 返回 0，a > b 返回 1。
    static int compareVersions(const QString& a, const QString& b);
    /// 去除前导 'v'/'V' 与空白。
    static QString normalizeVersion(const QString& raw);

    /// 检查 GitHub Releases 最新版本。silent=true 时无更新或网络错误不弹窗提示。
    void checkForUpdates(bool silent);

signals:
    /// 用户确认更新并完成下载准备重启时发出；主窗口应确认未保存改动后返回 *ok = true。
    void readyToRestart(bool* allowQuit);

private:
    void handleCheckFinished(QNetworkReply* reply, bool silent);
    void promptUpdateAvailable(const ReleaseInfo& info);
    void downloadAndInstall(const ReleaseInfo& info);
    bool writeAndLaunchInstaller(const ReleaseInfo& info, const QString& zipPath,
                                 QString& errorOut);

    QWidget* parentWindow_ = nullptr;
    QNetworkAccessManager* nam_ = nullptr;
    bool checking_ = false;
    bool downloading_ = false;
};

} // namespace sshfm::ui
