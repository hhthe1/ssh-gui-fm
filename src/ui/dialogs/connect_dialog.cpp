#include "ui/dialogs/connect_dialog.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSpinBox>
#include <QVBoxLayout>

#include <algorithm>
#include <string>

#include "core/profile/profile_store.hpp"
#include "core/ssh/ssh_config.hpp"

namespace sshfm::ui {

namespace {

// 站点下拉 itemData 编码："M:"=手动 / "P:<name>"=已存配置 / "SEP:"=分隔头 /
// "S:<alias>"=~/.ssh/config 主机。
constexpr const char* kManualPrefix = "M:";
constexpr const char* kProfilePrefix = "P:";
constexpr const char* kSepPrefix = "SEP:";
constexpr const char* kSshPrefix = "S:";

} // namespace

ConnectDialog::ConnectDialog(QWidget* parent, core::profile::ProfileStore* store,
                             core::profile::WinCredStore* creds,
                             const std::vector<core::ssh::SshConfigHost>& sshHosts)
    : QDialog(parent), store_(store), creds_(creds), sshHosts_(sshHosts) {
    setWindowTitle(tr("连接到 SSH 服务器"));
    setMinimumWidth(520);

    auto* layout = new QVBoxLayout(this);
    auto* form = new QFormLayout;

    // ---- T1.6 站点行（配置加载/保存/删除 + ~/.ssh 导入）----
    auto* siteRow = new QWidget(this);
    auto* siteLayout = new QHBoxLayout(siteRow);
    siteLayout->setContentsMargins(0, 0, 0, 0);
    siteCombo_ = new QComboBox(siteRow);
    btnSaveSite_ = new QPushButton(tr("保存为配置..."), siteRow);
    btnDeleteSite_ = new QPushButton(tr("删除配置"), siteRow);
    siteLayout->addWidget(siteCombo_, 1);
    siteLayout->addWidget(btnSaveSite_);
    siteLayout->addWidget(btnDeleteSite_);
    form->addRow(tr("站点(&S):"), siteRow);

    hostEdit_ = new QLineEdit(this);
    hostEdit_->setPlaceholderText(tr("主机名或 IP"));
    form->addRow(tr("主机(&H):"), hostEdit_);

    portSpin_ = new QSpinBox(this);
    portSpin_->setRange(1, 65535);
    portSpin_->setValue(22);
    form->addRow(tr("端口(&P):"), portSpin_);

    proxyJumpEdit_ = new QLineEdit(this);
    proxyJumpEdit_->setPlaceholderText(
        tr("可选，如 jump-host 或 jump-host,alice@198.51.100.49"));
    proxyJumpEdit_->setToolTip(
        tr("支持逗号分隔的多跳 ProxyJump，自动递归展开 ~/.ssh/config 中的别名"));
    form->addRow(tr("跳板(&J):"), proxyJumpEdit_);

    userEdit_ = new QLineEdit(this);
    userEdit_->setPlaceholderText(tr("用户名"));
    form->addRow(tr("用户名(&U):"), userEdit_);

    authCombo_ = new QComboBox(this);
    authCombo_->addItem(tr("密码"), 0);
    authCombo_->addItem(tr("私钥文件"), 1);
    form->addRow(tr("认证方式(&A):"), authCombo_);

    auto* keyRow = new QWidget(this);
    auto* keyLayout = new QHBoxLayout(keyRow);
    keyLayout->setContentsMargins(0, 0, 0, 0);
    keyPathEdit_ = new QLineEdit(keyRow);
    keyPathEdit_->setPlaceholderText(tr("私钥路径（如 ~/.ssh/id_ed25519）；留空则自动尝试默认密钥/Agent"));
    auto* browseBtn = new QPushButton(tr("浏览..."), keyRow);
    keyLayout->addWidget(keyPathEdit_);
    keyLayout->addWidget(browseBtn);
    form->addRow(tr("私钥路径(&K):"), keyRow);

    passwordEdit_ = new QLineEdit(this);
    passwordEdit_->setEchoMode(QLineEdit::Password);
    passwordEdit_->setPlaceholderText(tr("密码（留空则连接时弹窗询问）"));
    form->addRow(tr("密码(&W):"), passwordEdit_);

    keepaliveSpin_ = new QSpinBox(this);
    keepaliveSpin_->setRange(0, 3600);
    keepaliveSpin_->setValue(30);
    keepaliveSpin_->setSuffix(tr(" 秒（0 = 关闭）"));
    keepaliveSpin_->setToolTip(tr("空闲保活 ssh_send_ignore 周期（T1.3）"));
    form->addRow(tr("保活间隔(&B):"), keepaliveSpin_);

    autoConnectCheck_ = new QCheckBox(tr("下次启动时自动连接此配置"), this);
    autoConnectCheck_->setToolTip(
        tr("勾选后，下次打开软件会自动使用该已存配置发起连接（未保存的连接请先「保存为配置...」）"));
    autoConnectCheck_->setEnabled(store_ != nullptr);
    form->addRow(QString(), autoConnectCheck_);

    layout->addLayout(form);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("连接"));
    layout->addWidget(buttons);

    connect(buttons, &QDialogButtonBox::accepted, this, &ConnectDialog::onAcceptClicked);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(authCombo_, &QComboBox::currentIndexChanged, this, &ConnectDialog::onAuthChanged);

    connect(browseBtn, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(
            this, tr("选择私钥文件"), QString(), tr("所有文件 (*)"));
        if (!path.isEmpty()) {
            keyPathEdit_->setText(path);
        }
    });

    connect(btnSaveSite_, &QPushButton::clicked, this, &ConnectDialog::saveSiteProfile);
    connect(btnDeleteSite_, &QPushButton::clicked, this, &ConnectDialog::deleteSiteProfile);
    connect(siteCombo_, &QComboBox::currentIndexChanged, this, &ConnectDialog::onSiteChanged);

    rebuildSiteCombo();
    onAuthChanged(0);
}

ConnectParams ConnectDialog::params() const {
    ConnectParams p;
    p.host = hostEdit_->text().toStdString();
    p.port = portSpin_->value();
    p.username = userEdit_->text().toStdString();
    p.password = passwordEdit_->text().toStdString();
    p.privateKeyPath = keyPathEdit_->text().toStdString();
    p.keepaliveIntervalSec = keepaliveSpin_->value();
    p.proxyJump = proxyJumpEdit_->text().trimmed().toStdString();
    const QString siteData = siteCombo_->currentData().toString();
    if (siteData.startsWith(QLatin1String(kSshPrefix))) {
        p.sshAlias = siteData.mid(QString::fromLatin1(kSshPrefix).size()).toStdString();
    }
    return p;
}

QString ConnectDialog::selectedProfileName() const {
    const QString siteData = siteCombo_->currentData().toString();
    if (siteData.startsWith(QLatin1String(kProfilePrefix))) {
        return siteData.mid(QString::fromLatin1(kProfilePrefix).size());
    }
    return {};
}

void ConnectDialog::selectProfile(const QString& profileName) {
    if (profileName.isEmpty()) {
        return;
    }
    const QString target = QString::fromLatin1(kProfilePrefix) + profileName;
    for (int i = 0; i < siteCombo_->count(); ++i) {
        if (siteCombo_->itemData(i).toString() == target) {
            siteCombo_->setCurrentIndex(i);
            return;
        }
    }
}

void ConnectDialog::selectSshHost(const QString& alias) {
    if (alias.isEmpty()) {
        return;
    }
    const QString target = QString::fromLatin1(kSshPrefix) + alias;
    for (int i = 0; i < siteCombo_->count(); ++i) {
        if (siteCombo_->itemData(i).toString() == target) {
            siteCombo_->setCurrentIndex(i);
            return;
        }
    }
}

void ConnectDialog::onAuthChanged(int index) {
    const bool keyMode = (authCombo_->itemData(index) == 1);
    keyPathEdit_->setEnabled(keyMode);
    passwordEdit_->setEnabled(!keyMode);
}

// ------------------------------ T1.6 站点 ------------------------------

void ConnectDialog::rebuildSiteCombo(const QString& selectProfileName) {
    siteCombo_->blockSignals(true);
    siteCombo_->clear();

    std::string autoErr;
    const std::string autoName =
        (store_ != nullptr) ? store_->getAutoConnectProfile(autoErr) : std::string();

    siteCombo_->addItem(tr("（手动）"), QString::fromLatin1(kManualPrefix));
    int indexToSelect = 0;
    if (store_ != nullptr) {
        std::vector<core::profile::Profile> profiles;
        std::string err;
        if (store_->loadAll(profiles, err)) {
            for (const auto& p : profiles) {
                const QString qName = QString::fromStdString(p.name);
                const QString label = (p.name == autoName)
                                          ? tr("%1（启动自动连接）").arg(qName)
                                          : qName;
                siteCombo_->addItem(label, QString::fromLatin1(kProfilePrefix) + qName);
                if (!selectProfileName.isEmpty() && qName == selectProfileName) {
                    indexToSelect = siteCombo_->count() - 1;
                }
            }
        }
    }
    if (!sshHosts_.empty()) {
        siteCombo_->addItem(tr("── ~/.ssh/config ──"), QString::fromLatin1(kSepPrefix));
        for (const auto& h : sshHosts_) {
            // 展示："alias  (hostName : user:port)"——空段省略
            QString userPart;
            if (!h.user.empty()) {
                userPart = QStringLiteral(" : ") + QString::fromStdString(h.user);
            }
            QString portPart;
            if (h.port != 22) {
                portPart = QLatin1Char(':') + QString::number(h.port);
            }
            QString jumpPart;
            if (!h.proxyJump.empty()) {
                jumpPart = QStringLiteral(" via ") + QString::fromStdString(h.proxyJump);
            }
            siteCombo_->addItem(
                QStringLiteral("%1  (%2%3%4%5)")
                    .arg(QString::fromStdString(h.alias))
                    .arg(QString::fromStdString(h.hostName))
                    .arg(userPart)
                    .arg(portPart)
                    .arg(jumpPart),
                QString::fromLatin1(kSshPrefix) + QString::fromStdString(h.alias));
        }
    }
    siteCombo_->setCurrentIndex(indexToSelect);
    siteCombo_->blockSignals(false);
    lastSiteIndex_ = indexToSelect;

    if (indexToSelect > 0 && !selectProfileName.isEmpty()) {
        autoConnectCheck_->setChecked(selectProfileName.toStdString() == autoName);
    }
}

void ConnectDialog::onSiteChanged(int index) {
    const QString siteData = siteCombo_->itemData(index).toString();
    if (siteData.startsWith(QLatin1String(kSepPrefix))) {
        // 分隔头不可选：回退上一有效项
        siteCombo_->blockSignals(true);
        siteCombo_->setCurrentIndex(lastSiteIndex_);
        siteCombo_->blockSignals(false);
        return;
    }
    lastSiteIndex_ = index;

    if (siteData.startsWith(QLatin1String(kProfilePrefix))) {
        const std::string name =
            siteData.mid(QString::fromLatin1(kProfilePrefix).size()).toStdString();
        if (store_ == nullptr) {
            return;
        }
        core::profile::Profile p;
        std::string err;
        if (!store_->findByName(name, p, err)) {
            QMessageBox::warning(this, tr("站点"), tr("配置不存在或读取失败：%1").arg(
                QString::fromStdString(err.empty() ? name : err)));
            return;
        }
        hostEdit_->setText(QString::fromStdString(p.host));
        portSpin_->setValue(p.port);
        proxyJumpEdit_->setText(QString::fromStdString(p.proxyJump));
        userEdit_->setText(QString::fromStdString(p.username));
        authCombo_->setCurrentIndex(p.authMethod == core::profile::AuthMethod::PrivateKey ? 1 : 0);
        keyPathEdit_->setText(QString::fromStdString(p.privateKeyPath));
        keepaliveSpin_->setValue(p.keepaliveIntervalSec);
        // 秘密（密码模式）：Credential Manager 有存 → 回填（用户可见可改）
        passwordEdit_->clear();
        if (creds_ != nullptr && p.authMethod == core::profile::AuthMethod::Password) {
            std::string secret;
            std::string credErr;
            if (creds_->readSecret(name, secret, credErr)) {
                passwordEdit_->setText(QString::fromStdString(secret));
            }
        }
        std::string autoErr;
        autoConnectCheck_->setChecked(store_->getAutoConnectProfile(autoErr) == name);
        return;
    }

    if (siteData.startsWith(QLatin1String(kSshPrefix))) {
        const QString alias = siteData.mid(QString::fromLatin1(kSshPrefix).size());
        const auto it = std::find_if(sshHosts_.begin(), sshHosts_.end(),
                                     [&alias](const core::ssh::SshConfigHost& h) {
                                         return QString::fromStdString(h.alias) == alias;
                                     });
        if (it == sshHosts_.end()) {
            return;
        }
        hostEdit_->setText(QString::fromStdString(it->hostName));
        portSpin_->setValue(it->port);
        proxyJumpEdit_->setText(QString::fromStdString(it->proxyJump));
        userEdit_->setText(QString::fromStdString(it->user));
        keyPathEdit_->setText(QString::fromStdString(it->identityFile));
        authCombo_->setCurrentIndex(it->identityFile.empty() ? 0 : 1);
        autoConnectCheck_->setChecked(false);
        return;
    }
    // kManualPrefix：保持输入内容，重置自动连接勾选项
    autoConnectCheck_->setChecked(false);
}

void ConnectDialog::applyAutoConnectChoiceForProfile(const std::string& profileName) {
    if (store_ == nullptr || profileName.empty()) {
        return;
    }
    std::string err;
    if (autoConnectCheck_->isChecked()) {
        const auto r = store_->setAutoConnectProfile(profileName, err);
        if (!r.ok) {
            QMessageBox::warning(this, tr("站点"),
                                 tr("设置启动自动连接失败：%1").arg(QString::fromStdString(err)));
        }
    } else if (store_->getAutoConnectProfile(err) == profileName) {
        std::string clrErr;
        (void)store_->setAutoConnectProfile(std::string(), clrErr);
    }
}

bool ConnectDialog::saveSiteProfile() {
    if (store_ == nullptr) {
        QMessageBox::information(this, tr("站点"), tr("配置存储不可用（数据库初始化失败）"));
        return false;
    }
    const QString defaultName =
        userEdit_->text().isEmpty() ? hostEdit_->text()
                                    : userEdit_->text() + QLatin1Char('@') + hostEdit_->text();
    bool ok = false;
    const QString name = QInputDialog::getText(
        this, tr("保存为配置"), tr("配置名称:"), QLineEdit::Normal, defaultName, &ok);
    if (!ok || name.isEmpty()) {
        return false;
    }
    core::profile::Profile p;
    p.name = name.toStdString();
    p.host = hostEdit_->text().toStdString();
    p.port = portSpin_->value();
    p.username = userEdit_->text().toStdString();
    p.authMethod = (authCombo_->currentData() == 1) ? core::profile::AuthMethod::PrivateKey
                                                    : core::profile::AuthMethod::Password;
    p.privateKeyPath = keyPathEdit_->text().toStdString();
    p.keepaliveIntervalSec = keepaliveSpin_->value();
    p.proxyJump = proxyJumpEdit_->text().trimmed().toStdString();

    std::string err;
    const auto saved = store_->save(p, err);
    if (!saved.ok) {
        QMessageBox::warning(this, tr("站点"),
                             tr("保存失败：%1").arg(QString::fromStdString(err)));
        return false;
    }
    // 密码 → Windows Credential Manager（私钥口令在连接时经桥询问，不在此收集）
    if (p.authMethod == core::profile::AuthMethod::Password &&
        !passwordEdit_->text().isEmpty()) {
        const auto answer = QMessageBox::question(
            this, tr("保存秘密"),
            tr("将密码存入 Windows Credential Manager？\n（凭据管理器存储，不入库）"),
            QMessageBox::Yes | QMessageBox::No);
        if (answer == QMessageBox::Yes) {
            std::string credErr;
            const auto wr = creds_->writeSecret(p.name, passwordEdit_->text().toStdString(),
                                                credErr);
            if (!wr.ok) {
                QMessageBox::warning(this, tr("站点"),
                                     tr("凭据写入失败：%1").arg(QString::fromStdString(credErr)));
            }
        }
    }
    applyAutoConnectChoiceForProfile(p.name);
    rebuildSiteCombo(name);
    return true;
}

void ConnectDialog::onAcceptClicked() {
    const QString siteData = siteCombo_->currentData().toString();
    if (siteData.startsWith(QLatin1String(kProfilePrefix))) {
        const std::string name =
            siteData.mid(QString::fromLatin1(kProfilePrefix).size()).toStdString();
        applyAutoConnectChoiceForProfile(name);
    } else if (autoConnectCheck_->isChecked() && store_ != nullptr) {
        const auto answer = QMessageBox::question(
            this, tr("启动自动连接"),
            tr("要设为「下次启动时自动连接」，需要先将当前连接保存为配置。\n是否现在保存？"),
            QMessageBox::Yes | QMessageBox::No);
        if (answer == QMessageBox::Yes && !saveSiteProfile()) {
            return;  // 用户取消保存或保存失败：留在对话框
        }
    }
    accept();
}

void ConnectDialog::deleteSiteProfile() {
    if (store_ == nullptr) {
        return;
    }
    const QString siteData = siteCombo_->currentData().toString();
    if (!siteData.startsWith(QLatin1String(kProfilePrefix))) {
        QMessageBox::information(this, tr("站点"), tr("请先在站点下拉中选择一个已存配置"));
        return;
    }
    const QString name = siteData.mid(QString::fromLatin1(kProfilePrefix).size());
    const auto answer =
        QMessageBox::question(this, tr("删除配置"),
                              tr("删除配置「%1」？（Credential Manager 中的密码一并删除）")
                                  .arg(name));
    if (answer != QMessageBox::Yes) {
        return;
    }
    std::string err;
    const auto removed = store_->removeByName(name.toStdString(), err);
    if (!removed.ok) {
        QMessageBox::warning(this, tr("站点"),
                             tr("删除失败：%1").arg(QString::fromStdString(err)));
        return;
    }
    if (creds_ != nullptr) {
        std::string credErr;
        (void)creds_->deleteSecret(name.toStdString(), credErr);  // 幂等
    }
    autoConnectCheck_->setChecked(false);
    rebuildSiteCombo();
}

} // namespace sshfm::ui
