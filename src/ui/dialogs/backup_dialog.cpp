#include "ui/dialogs/backup_dialog.hpp"

#include <QCheckBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QVBoxLayout>

namespace sshfm::ui {

ExportBackupDialog::ExportBackupDialog(const core::profile::ProfileStore* store,
                                       const core::profile::WinCredStore* /*creds*/,
                                       QWidget* parent)
    : QDialog(parent) {
    setWindowTitle(tr("导出配置"));
    setMinimumWidth(480);

    std::string err;
    std::vector<core::profile::Profile> profiles;
    std::vector<core::profile::RemoteBookmark> bookmarks;
    std::vector<core::profile::SshTunnel> tunnels;
    if (store != nullptr) {
        (void)store->loadAll(profiles, err);
        (void)store->listBookmarks(std::string(), bookmarks, err);
        (void)store->loadAllTunnels(tunnels, err);
    }
    const QString sshConfigPath = QDir(defaultSshDirectory()).filePath(QStringLiteral("config"));
    const bool hasSshConfig = QFileInfo::exists(sshConfigPath);
    const QStringList keyFiles = discoverSshKeyFiles();

    auto* vbox = new QVBoxLayout(this);

    auto* contentGroup = new QGroupBox(tr("选择要导出的内容"), this);
    auto* cl = new QVBoxLayout(contentGroup);

    chkProfiles_ = new QCheckBox(
        tr("站点配置（%1 项）").arg(profiles.size()), contentGroup);
    chkProfiles_->setChecked(true);
    chkBookmarks_ = new QCheckBox(
        tr("常用远程书签（%1 项）").arg(bookmarks.size()), contentGroup);
    chkBookmarks_->setChecked(true);
    chkTunnels_ = new QCheckBox(
        tr("SSH 隧道配置（%1 项）").arg(tunnels.size()), contentGroup);
    chkTunnels_->setChecked(true);
    chkSettings_ = new QCheckBox(
        tr("应用设置与主题（终端、传输方式、配色、语言等）"), contentGroup);
    chkSettings_->setChecked(true);
    chkCredentials_ = new QCheckBox(
        tr("已保存的密码 / 跳板凭据（来自 Windows 凭据管理器）"), contentGroup);
    chkCredentials_->setChecked(false);

    chkSshConfig_ = new QCheckBox(
        hasSshConfig ? tr("系统 ~/.ssh/config") : tr("系统 ~/.ssh/config（未检测到）"),
        contentGroup);
    chkSshConfig_->setChecked(hasSshConfig);
    chkSshConfig_->setEnabled(hasSshConfig);

    chkSshKeys_ = new QCheckBox(
        tr("系统 ~/.ssh/ 公私钥文件（%1 个）").arg(keyFiles.size()), contentGroup);
    chkSshKeys_->setChecked(false);
    chkSshKeys_->setEnabled(!keyFiles.isEmpty());
    if (!keyFiles.isEmpty()) {
        chkSshKeys_->setToolTip(keyFiles.join(QLatin1Char('\n')));
    }

    cl->addWidget(chkProfiles_);
    cl->addWidget(chkBookmarks_);
    cl->addWidget(chkTunnels_);
    cl->addWidget(chkSettings_);
    cl->addWidget(chkCredentials_);
    cl->addWidget(chkSshConfig_);
    cl->addWidget(chkSshKeys_);
    vbox->addWidget(contentGroup);

    auto* secGroup = new QGroupBox(tr("备份加密（推荐）"), this);
    auto* sf = new QFormLayout(secGroup);
    pwEdit_ = new QLineEdit(secGroup);
    pwEdit_->setEchoMode(QLineEdit::Password);
    pwEdit_->setPlaceholderText(tr("可选；留空则导出未加密 JSON"));
    pwConfirmEdit_ = new QLineEdit(secGroup);
    pwConfirmEdit_->setEchoMode(QLineEdit::Password);
    pwConfirmEdit_->setPlaceholderText(tr("再次输入备份密码"));
    sf->addRow(tr("加密密码:"), pwEdit_);
    sf->addRow(tr("确认密码:"), pwConfirmEdit_);

    warnLabel_ = new QLabel(secGroup);
    warnLabel_->setWordWrap(true);
    warnLabel_->setStyleSheet(QStringLiteral("color: #D97706; font-size: 11px;"));
    sf->addRow(QString(), warnLabel_);
    vbox->addWidget(secGroup);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("选择导出位置..."));
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    vbox->addWidget(buttons);

    connect(chkCredentials_, &QCheckBox::toggled, this,
            &ExportBackupDialog::updateSensitivityWarning);
    connect(chkSshKeys_, &QCheckBox::toggled, this,
            &ExportBackupDialog::updateSensitivityWarning);
    connect(pwEdit_, &QLineEdit::textChanged, this,
            &ExportBackupDialog::updateSensitivityWarning);
    connect(buttons, &QDialogButtonBox::accepted, this, &ExportBackupDialog::onAcceptClicked);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    updateSensitivityWarning();
}

void ExportBackupDialog::updateSensitivityWarning() {
    const bool sensitive = chkCredentials_->isChecked() || chkSshKeys_->isChecked();
    if (sensitive && pwEdit_->text().isEmpty()) {
        warnLabel_->setText(
            tr("⚠ 您勾选了密码凭据或 SSH 私钥，强烈建议设置加密密码（AES-256-GCM）。"));
        warnLabel_->setVisible(true);
    } else if (!pwEdit_->text().isEmpty()) {
        warnLabel_->setText(tr("将使用 PBKDF2-HMAC-SHA256 + AES-256-GCM 加密导出。"));
        warnLabel_->setVisible(true);
    } else {
        warnLabel_->clear();
        warnLabel_->setVisible(false);
    }
}

void ExportBackupDialog::onAcceptClicked() {
    const BackupOptions opts = options();
    if (!opts.includeProfiles && !opts.includeBookmarks && !opts.includeTunnels &&
        !opts.includeSettings && !opts.includeCredentials && !opts.includeSshConfig &&
        !opts.includeSshKeys) {
        QMessageBox::warning(this, tr("导出配置"), tr("请至少选择一项要导出的内容。"));
        return;
    }
    if (pwEdit_->text() != pwConfirmEdit_->text()) {
        QMessageBox::warning(this, tr("导出配置"), tr("两次输入的加密密码不一致。"));
        return;
    }
    if ((opts.includeCredentials || opts.includeSshKeys) && pwEdit_->text().isEmpty()) {
        const auto ans = QMessageBox::warning(
            this, tr("未加密导出确认"),
            tr("备份包含密码凭据或 SSH 私钥，且未设置加密密码。\n"
               "备份文件将以明文保存，确定继续？"),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (ans != QMessageBox::Yes) {
            return;
        }
    }
    accept();
}

BackupOptions ExportBackupDialog::options() const {
    BackupOptions o;
    o.includeProfiles = chkProfiles_->isChecked();
    o.includeBookmarks = chkBookmarks_->isChecked();
    o.includeTunnels = chkTunnels_->isChecked();
    o.includeSettings = chkSettings_->isChecked();
    o.includeCredentials = chkCredentials_->isChecked();
    o.includeSshConfig = chkSshConfig_->isChecked() && chkSshConfig_->isEnabled();
    o.includeSshKeys = chkSshKeys_->isChecked() && chkSshKeys_->isEnabled();
    return o;
}

QString ExportBackupDialog::password() const {
    return pwEdit_->text();
}

// ============================================================================
// ImportBackupDialog
// ============================================================================

ImportBackupDialog::ImportBackupDialog(const ConfigBackupData& data, QWidget* parent)
    : QDialog(parent) {
    setWindowTitle(tr("导入配置"));
    setMinimumWidth(480);

    auto* vbox = new QVBoxLayout(this);

    const QString meta = tr("备份时间：%1  ·  来源版本：%2")
                             .arg(data.createdAt.isEmpty() ? tr("未知") : data.createdAt,
                                  data.appVersion.isEmpty() ? tr("未知") : data.appVersion);
    auto* metaLabel = new QLabel(meta, this);
    metaLabel->setStyleSheet(QStringLiteral("opacity: 0.8;"));
    vbox->addWidget(metaLabel);

    auto* contentGroup = new QGroupBox(tr("选择要导入的内容"), this);
    auto* cl = new QVBoxLayout(contentGroup);

    auto makeItem = [&](const QString& text, bool available) {
        auto* cb = new QCheckBox(text, contentGroup);
        cb->setChecked(available);
        cb->setEnabled(available);
        cl->addWidget(cb);
        return cb;
    };

    chkProfiles_ = makeItem(tr("站点配置（%1 项）").arg(data.profiles.size()),
                            !data.profiles.empty());
    chkBookmarks_ = makeItem(tr("常用远程书签（%1 项）").arg(data.bookmarks.size()),
                             !data.bookmarks.empty());
    chkTunnels_ = makeItem(tr("SSH 隧道配置（%1 项）").arg(data.tunnels.size()),
                           !data.tunnels.empty());
    chkSettings_ = makeItem(tr("应用设置与主题（%1 项）").arg(data.settings.size()),
                            !data.settings.empty());
    chkCredentials_ = makeItem(tr("密码 / 跳板凭据（%1 项）").arg(data.credentials.size()),
                               !data.credentials.empty());
    chkSshConfig_ = makeItem(tr("系统 ~/.ssh/config（%1 字节）").arg(data.sshConfigBytes.size()),
                             data.hasSshConfig);
    chkSshKeys_ = makeItem(tr("系统 ~/.ssh/ 公私钥文件（%1 个）").arg(data.sshKeys.size()),
                           !data.sshKeys.empty());
    if (!data.sshKeys.empty()) {
        QStringList names;
        for (const auto& k : data.sshKeys) {
            names << k.fileName;
        }
        chkSshKeys_->setToolTip(names.join(QLatin1Char('\n')));
    }
    vbox->addWidget(contentGroup);

    auto* conflictGroup = new QGroupBox(tr("~/.ssh/ 文件冲突处理"), this);
    auto* fl = new QVBoxLayout(conflictGroup);
    chkOverwriteSsh_ = new QCheckBox(tr("覆盖已存在的 ~/.ssh/config 与密钥文件"), conflictGroup);
    chkOverwriteSsh_->setChecked(false);
    chkBackupSsh_ = new QCheckBox(tr("覆盖前自动备份原文件（.bak-时间戳）"), conflictGroup);
    chkBackupSsh_->setChecked(true);
    chkBackupSsh_->setEnabled(false);
    connect(chkOverwriteSsh_, &QCheckBox::toggled, chkBackupSsh_, &QCheckBox::setEnabled);
    fl->addWidget(chkOverwriteSsh_);
    fl->addWidget(chkBackupSsh_);
    vbox->addWidget(conflictGroup);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("开始导入"));
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    vbox->addWidget(buttons);

    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
}

BackupOptions ImportBackupDialog::options() const {
    BackupOptions o;
    o.includeProfiles = chkProfiles_->isChecked() && chkProfiles_->isEnabled();
    o.includeBookmarks = chkBookmarks_->isChecked() && chkBookmarks_->isEnabled();
    o.includeTunnels = chkTunnels_->isChecked() && chkTunnels_->isEnabled();
    o.includeSettings = chkSettings_->isChecked() && chkSettings_->isEnabled();
    o.includeCredentials = chkCredentials_->isChecked() && chkCredentials_->isEnabled();
    o.includeSshConfig = chkSshConfig_->isChecked() && chkSshConfig_->isEnabled();
    o.includeSshKeys = chkSshKeys_->isChecked() && chkSshKeys_->isEnabled();
    o.overwriteExistingSshFiles = chkOverwriteSsh_->isChecked();
    o.backupExistingSshFiles = chkBackupSsh_->isChecked();
    return o;
}

} // namespace sshfm::ui
