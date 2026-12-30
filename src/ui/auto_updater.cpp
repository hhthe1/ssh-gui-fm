#include "ui/auto_updater.hpp"

#include <QApplication>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPlainTextEdit>
#include <QProcess>
#include <QProgressDialog>
#include <QPushButton>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QVBoxLayout>

#include <spdlog/spdlog.h>

#include <algorithm>

#include "core/app_info.hpp"

namespace sshfm::ui {

namespace {

QList<int> parseVersionParts(const QString& raw) {
    QString s = AutoUpdater::normalizeVersion(raw);
    const int dash = s.indexOf(QLatin1Char('-'));
    if (dash >= 0) {
        s = s.left(dash);
    }
    const int plus = s.indexOf(QLatin1Char('+'));
    if (plus >= 0) {
        s = s.left(plus);
    }
    QList<int> parts;
    for (const QString& seg : s.split(QLatin1Char('.'), Qt::SkipEmptyParts)) {
        bool ok = false;
        const int v = seg.toInt(&ok);
        parts.push_back(ok ? v : 0);
    }
    return parts;
}

QString extractSha256ForAsset(const QString& body, const QString& assetName) {
    // 支持常见格式："<64-hex>  asset.zip" 或 "asset.zip ... SHA-256: <64-hex>"
    const QString escapedName = QRegularExpression::escape(assetName);
    QRegularExpression re1(
        QStringLiteral("([0-9a-fA-F]{64})\\s+\\*?%1").arg(escapedName));
    auto m1 = re1.match(body);
    if (m1.hasMatch()) {
        return m1.captured(1).toLower();
    }
    QRegularExpression re2(
        QStringLiteral("SHA-?256[^0-9a-fA-F]{0,16}([0-9a-fA-F]{64})"),
        QRegularExpression::CaseInsensitiveOption);
    auto m2 = re2.match(body);
    if (m2.hasMatch()) {
        return m2.captured(1).toLower();
    }
    return {};
}

QString quotePs(const QString& s) {
    QString out = s;
    out.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + out + QLatin1Char('\'');
}

} // namespace

AutoUpdater::AutoUpdater(QWidget* parentWindow, QObject* parent)
    : QObject(parent),
      parentWindow_(parentWindow),
      nam_(new QNetworkAccessManager(this)) {}

QString AutoUpdater::normalizeVersion(const QString& raw) {
    QString s = raw.trimmed();
    if (s.startsWith(QLatin1Char('v')) || s.startsWith(QLatin1Char('V'))) {
        s = s.mid(1);
    }
    return s.trimmed();
}

int AutoUpdater::compareVersions(const QString& a, const QString& b) {
    const QList<int> pa = parseVersionParts(a);
    const QList<int> pb = parseVersionParts(b);
    const qsizetype n = std::max(pa.size(), pb.size());
    for (qsizetype i = 0; i < n; ++i) {
        const int va = (i < pa.size()) ? pa[i] : 0;
        const int vb = (i < pb.size()) ? pb[i] : 0;
        if (va < vb) return -1;
        if (va > vb) return 1;
    }
    return 0;
}

void AutoUpdater::checkForUpdates(bool silent) {
    if (checking_ || downloading_) {
        if (!silent) {
            QMessageBox::information(parentWindow_, tr("检查更新"),
                                     tr("正在检查或下载更新，请稍候。"));
        }
        return;
    }
    checking_ = true;

    const QUrl apiUrl(
        QStringLiteral("https://api.github.com/repos/%1/releases/latest")
            .arg(QLatin1String(kDefaultRepo)));
    QNetworkRequest req(apiUrl);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                     QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setRawHeader("Accept", "application/vnd.github+json");
    req.setRawHeader(
        "User-Agent",
        QStringLiteral("ssh-gui-fm/%1").arg(QLatin1String(core::kAppVersion)).toUtf8());
    req.setTransferTimeout(15000);

    spdlog::info("[updater] 检查更新: {}", apiUrl.toString().toStdString());
    QNetworkReply* reply = nam_->get(req);
    connect(reply, &QNetworkReply::finished, this, [this, reply, silent] {
        handleCheckFinished(reply, silent);
    });
}

void AutoUpdater::handleCheckFinished(QNetworkReply* reply, bool silent) {
    checking_ = false;
    reply->deleteLater();

    const int statusCode =
        reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (reply->error() != QNetworkReply::NoError) {
        const QString errStr = reply->errorString();
        spdlog::warn("[updater] 检查更新失败: http={} err={}", statusCode,
                     errStr.toStdString());
        if (!silent) {
            QString detail = errStr;
            if (statusCode == 404) {
                detail = tr("未找到可访问的 Release（仓库可能暂无发布或当前为私有库）。");
            } else if (statusCode == 403) {
                detail = tr("GitHub API 访问受限（速率限制或需要认证），请稍后再试。");
            }
            QMessageBox::warning(parentWindow_, tr("检查更新失败"),
                                 tr("无法连接 GitHub 检查更新：\n%1").arg(detail));
        }
        return;
    }

    const QByteArray body = reply->readAll();
    QJsonParseError parseErr;
    const QJsonDocument doc = QJsonDocument::fromJson(body, &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
        spdlog::warn("[updater] 解析 GitHub Release JSON 失败: {}",
                     parseErr.errorString().toStdString());
        if (!silent) {
            QMessageBox::warning(parentWindow_, tr("检查更新失败"),
                                 tr("返回数据格式异常：%1").arg(parseErr.errorString()));
        }
        return;
    }

    const QJsonObject obj = doc.object();
    ReleaseInfo info;
    info.tagName = obj.value(QStringLiteral("tag_name")).toString();
    info.version = normalizeVersion(info.tagName);
    info.body = obj.value(QStringLiteral("body")).toString();
    info.htmlUrl = QUrl(obj.value(QStringLiteral("html_url")).toString());

    const QJsonArray assets = obj.value(QStringLiteral("assets")).toArray();
    for (const QJsonValue& v : assets) {
        const QJsonObject ao = v.toObject();
        const QString name = ao.value(QStringLiteral("name")).toString();
        if (!name.endsWith(QLatin1String(".zip"), Qt::CaseInsensitive)) {
            continue;
        }
        if (info.assetName.isEmpty() ||
            name.contains(QLatin1String("win64"), Qt::CaseInsensitive) ||
            name.contains(QLatin1String("windows"), Qt::CaseInsensitive)) {
            info.assetName = name;
            info.assetDownloadUrl =
                QUrl(ao.value(QStringLiteral("browser_download_url")).toString());
            info.assetSize = ao.value(QStringLiteral("size")).toInteger();
            if (name.contains(QLatin1String("win64"), Qt::CaseInsensitive)) {
                break;
            }
        }
    }
    if (!info.assetName.isEmpty()) {
        info.expectedSha256 = extractSha256ForAsset(info.body, info.assetName);
    }

    const QString current = QString::fromLatin1(core::kAppVersion);
    if (info.version.isEmpty() || compareVersions(info.version, current) <= 0) {
        spdlog::info("[updater] 已是最新版本: current={} latest={}",
                     current.toStdString(), info.version.toStdString());
        if (!silent) {
            QMessageBox::information(
                parentWindow_, tr("检查更新"),
                tr("当前已是最新版本（v%1）。").arg(current));
        }
        return;
    }

    spdlog::info("[updater] 发现新版本: current={} latest={} asset={}",
                 current.toStdString(), info.version.toStdString(),
                 info.assetName.toStdString());
    promptUpdateAvailable(info);
}

void AutoUpdater::promptUpdateAvailable(const ReleaseInfo& info) {
    QDialog dlg(parentWindow_);
    dlg.setWindowTitle(tr("发现新版本"));
    dlg.resize(520, 360);

    auto* vbox = new QVBoxLayout(&dlg);
    auto* title = new QLabel(
        tr("发现新版本：<b>v%1</b>（当前版本：v%2）")
            .arg(info.version, QString::fromLatin1(core::kAppVersion)),
        &dlg);
    vbox->addWidget(title);

    if (!info.assetName.isEmpty()) {
        const QString sizeStr =
            (info.assetSize > 0)
                ? tr("（%1 MB）").arg(static_cast<double>(info.assetSize) / (1024.0 * 1024.0),
                                      0, 'f', 2)
                : QString();
        vbox->addWidget(new QLabel(tr("安装包：%1 %2").arg(info.assetName, sizeStr), &dlg));
    }

    auto* notes = new QPlainTextEdit(&dlg);
    notes->setReadOnly(true);
    notes->setPlainText(info.body.isEmpty() ? tr("（无更新说明）") : info.body);
    vbox->addWidget(notes, 1);

    auto* btns = new QHBoxLayout();
    btns->addStretch(1);
    auto* btnOpenPage = new QPushButton(tr("打开发布页"), &dlg);
    auto* btnLater = new QPushButton(tr("稍后提醒"), &dlg);
    auto* btnInstall = new QPushButton(tr("立即下载并安装"), &dlg);
    btnInstall->setDefault(true);
    btnInstall->setEnabled(info.assetDownloadUrl.isValid());
    btnOpenPage->setEnabled(info.htmlUrl.isValid());
    btns->addWidget(btnOpenPage);
    btns->addWidget(btnLater);
    btns->addWidget(btnInstall);
    vbox->addLayout(btns);

    bool doInstall = false;
    connect(btnOpenPage, &QPushButton::clicked, &dlg, [&info] {
        QDesktopServices::openUrl(info.htmlUrl);
    });
    connect(btnLater, &QPushButton::clicked, &dlg, &QDialog::reject);
    connect(btnInstall, &QPushButton::clicked, &dlg, [&dlg, &doInstall] {
        doInstall = true;
        dlg.accept();
    });

    dlg.exec();
    if (doInstall) {
        downloadAndInstall(info);
    }
}

void AutoUpdater::downloadAndInstall(const ReleaseInfo& info) {
    if (downloading_) {
        return;
    }
    downloading_ = true;

    const QString tempRoot = QDir(QStandardPaths::writableLocation(QStandardPaths::TempLocation))
                                 .filePath(QStringLiteral("ssh-gui-fm-update-%1")
                                               .arg(info.version));
    QDir().mkpath(tempRoot);
    const QString zipPath = QDir(tempRoot).filePath(info.assetName);

    auto* file = new QFile(zipPath);
    if (!file->open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        downloading_ = false;
        const QString err = file->errorString();
        delete file;
        QMessageBox::warning(parentWindow_, tr("下载失败"),
                             tr("无法创建临时文件：\n%1").arg(err));
        return;
    }

    auto* progress = new QProgressDialog(
        tr("正在下载 %1...").arg(info.assetName), tr("取消"), 0,
        info.assetSize > 0 ? 1000 : 0, parentWindow_);
    progress->setWindowTitle(tr("自动更新"));
    progress->setWindowModality(Qt::WindowModal);
    progress->setMinimumDuration(0);
    progress->show();

    QNetworkRequest req(info.assetDownloadUrl);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                     QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setRawHeader(
        "User-Agent",
        QStringLiteral("ssh-gui-fm/%1").arg(QLatin1String(core::kAppVersion)).toUtf8());
    QNetworkReply* reply = nam_->get(req);

    auto* hasher = new QCryptographicHash(QCryptographicHash::Sha256);

    connect(progress, &QProgressDialog::canceled, reply, &QNetworkReply::abort);
    connect(reply, &QNetworkReply::readyRead, reply, [reply, file, hasher] {
        const QByteArray chunk = reply->readAll();
        if (!chunk.isEmpty()) {
            file->write(chunk);
            hasher->addData(chunk);
        }
    });
    connect(reply, &QNetworkReply::downloadProgress, progress,
            [progress](qint64 rec, qint64 total) {
                if (total > 0) {
                    progress->setRange(0, 1000);
                    progress->setValue(static_cast<int>(rec * 1000 / total));
                    progress->setLabelText(
                        QObject::tr("正在下载更新：%1 / %2 MB")
                            .arg(static_cast<double>(rec) / (1024.0 * 1024.0), 0, 'f', 2)
                            .arg(static_cast<double>(total) / (1024.0 * 1024.0), 0, 'f', 2));
                }
            });
    connect(reply, &QNetworkReply::finished, this,
            [this, reply, file, hasher, progress, info, zipPath] {
                downloading_ = false;
                const QByteArray tail = reply->readAll();
                if (!tail.isEmpty()) {
                    file->write(tail);
                    hasher->addData(tail);
                }
                file->flush();
                file->close();
                const QString sha256Hex = QString::fromLatin1(hasher->result().toHex()).toLower();
                delete hasher;
                delete file;
                progress->close();
                progress->deleteLater();
                const auto err = reply->error();
                const QString errText = reply->errorString();
                reply->deleteLater();

                if (err == QNetworkReply::OperationCanceledError) {
                    QFile::remove(zipPath);
                    return;
                }
                if (err != QNetworkReply::NoError) {
                    QFile::remove(zipPath);
                    QMessageBox::warning(parentWindow_, tr("下载失败"),
                                         tr("下载更新包失败：\n%1").arg(errText));
                    return;
                }

                if (!info.expectedSha256.isEmpty() && sha256Hex != info.expectedSha256) {
                    QFile::remove(zipPath);
                    spdlog::error("[updater] SHA-256 校验失败: expected={} actual={}",
                                  info.expectedSha256.toStdString(), sha256Hex.toStdString());
                    QMessageBox::warning(
                        parentWindow_, tr("校验失败"),
                        tr("安装包 SHA-256 校验不匹配，已中止安装。\n期望：%1\n实际：%2")
                            .arg(info.expectedSha256, sha256Hex));
                    return;
                }

                bool allowQuit = true;
                emit readyToRestart(&allowQuit);
                if (!allowQuit) {
                    return;
                }

                QString instErr;
                if (!writeAndLaunchInstaller(info, zipPath, instErr)) {
                    QMessageBox::warning(parentWindow_, tr("安装失败"), instErr);
                    return;
                }
                spdlog::info("[updater] 已启动更新脚本，准备重启安装 v{}",
                             info.version.toStdString());
                QApplication::quit();
            });
}

bool AutoUpdater::writeAndLaunchInstaller(const ReleaseInfo& info, const QString& zipPath,
                                          QString& errorOut) {
    const QString appDir =
        QDir::toNativeSeparators(QCoreApplication::applicationDirPath());
    const QString exePath =
        QDir::toNativeSeparators(QCoreApplication::applicationFilePath());
    const QString tempRoot = QDir::toNativeSeparators(QFileInfo(zipPath).absolutePath());
    const QString extractDir = QDir::toNativeSeparators(QDir(tempRoot).filePath(QStringLiteral("extracted")));
    const QString scriptPath = QDir::toNativeSeparators(QDir(tempRoot).filePath(QStringLiteral("apply_update.ps1")));
    const qint64 pid = QCoreApplication::applicationPid();

    const QString script = QStringLiteral(
                               "$ErrorActionPreference = 'Stop'\n"
                               "$pidToWait = %1\n"
                               "while (Get-Process -Id $pidToWait -ErrorAction SilentlyContinue) {\n"
                               "  Start-Sleep -Milliseconds 300\n"
                               "}\n"
                               "$deadline = (Get-Date).AddSeconds(60)\n"
                               "while ((Get-Process -Name 'ssh-gui-fm' -ErrorAction SilentlyContinue) -and (Get-Date) -lt $deadline) {\n"
                               "  Start-Sleep -Milliseconds 400\n"
                               "}\n"
                               "$zip = %2\n"
                               "$extract = %3\n"
                               "$target = %4\n"
                               "$exe = %5\n"
                               "if (Test-Path $extract) { Remove-Item -Recurse -Force $extract }\n"
                               "Expand-Archive -Path $zip -DestinationPath $extract -Force\n"
                               "$src = $extract\n"
                               "$items = Get-ChildItem -Path $extract\n"
                               "if ($items.Count -eq 1 -and $items[0].PSIsContainer) {\n"
                               "  $src = $items[0].FullName\n"
                               "}\n"
                               "Copy-Item -Path (Join-Path $src '*') -Destination $target -Recurse -Force\n"
                               "Start-Process -FilePath $exe -WorkingDirectory $target\n"
                               "Start-Sleep -Seconds 2\n"
                               "Remove-Item -Recurse -Force %6 -ErrorAction SilentlyContinue\n")
                               .arg(pid)
                               .arg(quotePs(QDir::toNativeSeparators(zipPath)))
                               .arg(quotePs(extractDir))
                               .arg(quotePs(appDir))
                               .arg(quotePs(exePath))
                               .arg(quotePs(tempRoot));

    QFile sf(scriptPath);
    if (!sf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        errorOut = tr("无法写入更新脚本：%1").arg(sf.errorString());
        return false;
    }
    sf.write("\xEF\xBB\xBF");  // UTF-8 BOM for PowerShell 5.1 compatibility
    sf.write(script.toUtf8());
    sf.close();

    QString psExe = QStandardPaths::findExecutable(QStringLiteral("powershell.exe"));
    if (psExe.isEmpty()) {
        psExe = QStringLiteral("C:\\Windows\\System32\\WindowsPowerShell\\v1.0\\powershell.exe");
    }
    const QStringList args = {
        QStringLiteral("-NoProfile"),
        QStringLiteral("-ExecutionPolicy"),
        QStringLiteral("Bypass"),
        QStringLiteral("-WindowStyle"),
        QStringLiteral("Hidden"),
        QStringLiteral("-File"),
        scriptPath,
    };
    if (!QProcess::startDetached(psExe, args, tempRoot)) {
        errorOut = tr("无法启动 PowerShell 更新脚本。");
        return false;
    }
    spdlog::info("[updater] 更新脚本已启动: v{} -> {}", info.version.toStdString(),
                 appDir.toStdString());
    return true;
}

} // namespace sshfm::ui
