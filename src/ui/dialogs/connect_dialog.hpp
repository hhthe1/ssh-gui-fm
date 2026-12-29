#pragma once

// ============================================================================
// Phase 1 T1.5/T1.6 — 连接对话框
//
// T1.5：主机/端口/用户名/认证方式/私钥路径/密码/保活间隔。
// T1.6（领导指令）：
//   - 站点配置：保存配置（SQLite 元数据；密码经 Win32 Credential Manager）、
//     一键加载填充、删除配置；
//   - ~/.ssh/config 自动导入（领导补充指令）：扫描结果以「ssh:」段呈现于
//     站点下拉（MainWindow 打开对话框时新鲜扫描传入）。
// ============================================================================

#include <QDialog>

#include <string>
#include <vector>

#include "ui/session_controller.hpp"
#include "core/ssh/ssh_config.hpp"  // SshConfigHost 完整类型（moc 对 vector<T> 形参需完整类型）

class QCheckBox;
class QComboBox;
class QLineEdit;
class QSpinBox;
class QPushButton;

namespace sshfm::core::profile {
class ProfileStore;
class WinCredStore;
}

namespace sshfm::ui {

class ConnectDialog : public QDialog {
    Q_OBJECT
public:
    ConnectDialog(QWidget* parent, core::profile::ProfileStore* store,
                  core::profile::WinCredStore* creds,
                  const std::vector<core::ssh::SshConfigHost>& sshHosts);

    ConnectParams params() const;
    /// 当前选中且为已存配置时返回配置名，否则空串。
    QString selectedProfileName() const;
    /// 打开对话框后预选已存配置或 ~/.ssh/config 主机。
    void selectProfile(const QString& profileName);
    void selectSshHost(const QString& alias);

private:
    QLineEdit* hostEdit_ = nullptr;
    QSpinBox* portSpin_ = nullptr;
    QLineEdit* proxyJumpEdit_ = nullptr;
    QLineEdit* userEdit_ = nullptr;
    QComboBox* authCombo_ = nullptr;
    QLineEdit* keyPathEdit_ = nullptr;
    QLineEdit* passwordEdit_ = nullptr;
    QSpinBox* keepaliveSpin_ = nullptr;
    QCheckBox* autoConnectCheck_ = nullptr;

    // T1.6 站点
    QComboBox* siteCombo_ = nullptr;
    QPushButton* btnSaveSite_ = nullptr;
    QPushButton* btnDeleteSite_ = nullptr;
    core::profile::ProfileStore* store_ = nullptr;
    core::profile::WinCredStore* creds_ = nullptr;
    std::vector<core::ssh::SshConfigHost> sshHosts_;
    int lastSiteIndex_ = 0;

    void onAuthChanged(int index);
    void rebuildSiteCombo(const QString& selectProfileName = QString());
    void onSiteChanged(int index);
    bool saveSiteProfile();
    void deleteSiteProfile();
    void applyAutoConnectChoiceForProfile(const std::string& profileName);
    void onAcceptClicked();
};

} // namespace sshfm::ui
