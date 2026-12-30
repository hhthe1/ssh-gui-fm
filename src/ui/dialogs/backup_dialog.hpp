#pragma once

// ============================================================================
// 配置导出 / 导入对话框（入口：文件 → 导出配置... / 导入配置...）
// ============================================================================

#include <QDialog>

#include "ui/config_backup.hpp"

class QCheckBox;
class QLabel;
class QLineEdit;

namespace sshfm::ui {

class ExportBackupDialog : public QDialog {
    Q_OBJECT
public:
    explicit ExportBackupDialog(const core::profile::ProfileStore* store,
                                const core::profile::WinCredStore* creds,
                                QWidget* parent = nullptr);

    BackupOptions options() const;
    QString password() const;

private:
    void onAcceptClicked();
    void updateSensitivityWarning();

    QCheckBox* chkProfiles_ = nullptr;
    QCheckBox* chkBookmarks_ = nullptr;
    QCheckBox* chkTunnels_ = nullptr;
    QCheckBox* chkSettings_ = nullptr;
    QCheckBox* chkCredentials_ = nullptr;
    QCheckBox* chkSshConfig_ = nullptr;
    QCheckBox* chkSshKeys_ = nullptr;
    QLineEdit* pwEdit_ = nullptr;
    QLineEdit* pwConfirmEdit_ = nullptr;
    QLabel* warnLabel_ = nullptr;
};

class ImportBackupDialog : public QDialog {
    Q_OBJECT
public:
    explicit ImportBackupDialog(const ConfigBackupData& data,
                                QWidget* parent = nullptr);

    BackupOptions options() const;

private:
    QCheckBox* chkProfiles_ = nullptr;
    QCheckBox* chkBookmarks_ = nullptr;
    QCheckBox* chkTunnels_ = nullptr;
    QCheckBox* chkSettings_ = nullptr;
    QCheckBox* chkCredentials_ = nullptr;
    QCheckBox* chkSshConfig_ = nullptr;
    QCheckBox* chkSshKeys_ = nullptr;
    QCheckBox* chkOverwriteSsh_ = nullptr;
    QCheckBox* chkBackupSsh_ = nullptr;
};

} // namespace sshfm::ui
