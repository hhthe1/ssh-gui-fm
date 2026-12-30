#include "ui/dialogs/tunnel_dialog.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSpinBox>
#include <QTableWidget>
#include <QVBoxLayout>

#include <fstream>
#include <iterator>

#include "core/profile/profile_store.hpp"
#include "core/ssh/ssh_config.hpp"
#include "ui/tunnel_manager.hpp"

namespace sshfm::ui {

namespace {

std::vector<core::ssh::SshConfigHost> loadSshConfigHosts() {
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

QString profileDisplayLabel(const std::string& profileKey) {
    if (profileKey.rfind("alias:", 0) == 0) {
        return QStringLiteral("[SSH Config] ") +
               QString::fromStdString(profileKey.substr(6));
    }
    return QString::fromStdString(profileKey);
}

} // namespace

TunnelDialog::TunnelDialog(core::profile::ProfileStore* store,
                           TunnelManager* manager,
                           QWidget* parent)
    : QDialog(parent), store_(store), manager_(manager) {
    setWindowTitle(tr("SSH 隧道管理"));
    resize(820, 420);

    auto* vbox = new QVBoxLayout(this);
    auto* hint = new QLabel(
        tr("隧道配置保存在本地；勾选「启动自启」的隧道将在每次打开程序时自动创建，失败时给出提示。"),
        this);
    hint->setWordWrap(true);
    vbox->addWidget(hint);

    table_ = new QTableWidget(this);
    table_->setColumnCount(7);
    table_->setHorizontalHeaderLabels(
        {tr("名称"), tr("连接配置"), tr("方向"), tr("端口映射"), tr("自启"), tr("状态"), tr("错误信息")});
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->verticalHeader()->setVisible(false);
    table_->horizontalHeader()->setStretchLastSection(true);
    table_->setAlternatingRowColors(true);
    vbox->addWidget(table_, 1);

    auto* btnRow = new QHBoxLayout();
    auto* btnAdd = new QPushButton(tr("新建..."), this);
    btnEdit_ = new QPushButton(tr("编辑..."), this);
    btnDelete_ = new QPushButton(tr("删除"), this);
    btnStart_ = new QPushButton(tr("启动"), this);
    btnStop_ = new QPushButton(tr("停止"), this);
    auto* btnStartAll = new QPushButton(tr("启动全部"), this);
    auto* btnClose = new QPushButton(tr("关闭"), this);

    btnRow->addWidget(btnAdd);
    btnRow->addWidget(btnEdit_);
    btnRow->addWidget(btnDelete_);
    btnRow->addSpacing(12);
    btnRow->addWidget(btnStart_);
    btnRow->addWidget(btnStop_);
    btnRow->addWidget(btnStartAll);
    btnRow->addStretch(1);
    btnRow->addWidget(btnClose);
    vbox->addLayout(btnRow);

    connect(btnAdd, &QPushButton::clicked, this, &TunnelDialog::onAdd);
    connect(btnEdit_, &QPushButton::clicked, this, &TunnelDialog::onEdit);
    connect(btnDelete_, &QPushButton::clicked, this, &TunnelDialog::onDelete);
    connect(btnStart_, &QPushButton::clicked, this, &TunnelDialog::onStart);
    connect(btnStop_, &QPushButton::clicked, this, &TunnelDialog::onStop);
    connect(btnStartAll, &QPushButton::clicked, this, &TunnelDialog::onStartAll);
    connect(btnClose, &QPushButton::clicked, this, &QDialog::accept);
    connect(table_, &QTableWidget::itemSelectionChanged, this, &TunnelDialog::updateButtonStates);
    connect(table_, &QTableWidget::cellDoubleClicked, this, [this](int, int) { onEdit(); });
    if (manager_ != nullptr) {
        connect(manager_, &TunnelManager::statusChanged, this, [this](int) { reloadTable(); });
        manager_->refreshExternalStates();
    }

    reloadTable();
}

void TunnelDialog::reloadTable() {
    const int keepId = selectedTunnelId();
    table_->setRowCount(0);
    if (store_ == nullptr || manager_ == nullptr) {
        updateButtonStates();
        return;
    }

    const auto tunnels = manager_->listTunnels();
    table_->setRowCount(static_cast<int>(tunnels.size()));
    int rowToSelect = -1;
    for (int i = 0; i < static_cast<int>(tunnels.size()); ++i) {
        const auto& t = tunnels[static_cast<std::size_t>(i)];
        const QString name =
            t.name.empty() ? formatTunnelSpec(t) : QString::fromStdString(t.name);
        auto* itemName = new QTableWidgetItem(name);
        itemName->setData(Qt::UserRole, t.id);
        table_->setItem(i, 0, itemName);
        table_->setItem(i, 1, new QTableWidgetItem(profileDisplayLabel(t.profileName)));
        table_->setItem(i, 2, new QTableWidgetItem(t.isReverse ? tr("远程 (-R)") : tr("本地 (-L)")));
        table_->setItem(i, 3, new QTableWidgetItem(formatTunnelSpec(t)));
        table_->setItem(i, 4, new QTableWidgetItem(t.autoStart ? tr("是") : tr("否")));
        table_->setItem(i, 5, new QTableWidgetItem(tunnelStatusDisplayName(manager_->statusOf(t.id))));
        const QString errMsg = manager_->lastErrorOf(t.id);
        auto* errItem = new QTableWidgetItem(errMsg);
        if (!errMsg.isEmpty()) {
            errItem->setToolTip(errMsg);
        }
        table_->setItem(i, 6, errItem);
        if (t.id == keepId) {
            rowToSelect = i;
        }
    }
    table_->resizeColumnsToContents();
    if (rowToSelect >= 0) {
        table_->selectRow(rowToSelect);
    }
    updateButtonStates();
}

int TunnelDialog::selectedTunnelId() const {
    const int row = table_->currentRow();
    if (row < 0) {
        return -1;
    }
    const auto* item = table_->item(row, 0);
    return item ? item->data(Qt::UserRole).toInt() : -1;
}

void TunnelDialog::updateButtonStates() {
    const int id = selectedTunnelId();
    const bool hasSel = (id > 0);
    btnEdit_->setEnabled(hasSel);
    btnDelete_->setEnabled(hasSel);
    if (!hasSel || manager_ == nullptr) {
        btnStart_->setEnabled(false);
        btnStop_->setEnabled(false);
        return;
    }
    const TunnelStatus st = manager_->statusOf(id);
    const bool active = (st == TunnelStatus::Starting || st == TunnelStatus::Running);
    const bool external = (st == TunnelStatus::ManagedByOther);
    btnStart_->setEnabled(!active && !external);
    btnStop_->setEnabled(active);
}

bool TunnelDialog::editTunnel(core::profile::SshTunnel& t, bool isNew) {
    QDialog dlg(this);
    dlg.setWindowTitle(isNew ? tr("新建 SSH 隧道") : tr("编辑 SSH 隧道"));
    dlg.setMinimumWidth(460);

    auto* vbox = new QVBoxLayout(&dlg);
    auto* form = new QFormLayout();

    auto* nameEdit = new QLineEdit(QString::fromStdString(t.name), &dlg);
    nameEdit->setPlaceholderText(tr("可选，如：TensorBoard / MySQL"));
    form->addRow(tr("名称:"), nameEdit);

    auto* profileCombo = new QComboBox(&dlg);
    if (store_ != nullptr) {
        std::vector<core::profile::Profile> profiles;
        std::string err;
        if (store_->loadAll(profiles, err)) {
            for (const auto& p : profiles) {
                profileCombo->addItem(
                    QStringLiteral("%1 (%2@%3:%4)")
                        .arg(QString::fromStdString(p.name),
                             QString::fromStdString(p.username),
                             QString::fromStdString(p.host))
                        .arg(p.port),
                    QString::fromStdString(p.name));
            }
        }
    }
    for (const auto& h : loadSshConfigHosts()) {
        const QString key = QStringLiteral("alias:") + QString::fromStdString(h.alias);
        profileCombo->addItem(
            QStringLiteral("[SSH Config] %1 (%2@%3:%4)")
                .arg(QString::fromStdString(h.alias),
                     QString::fromStdString(h.user),
                     QString::fromStdString(h.hostName))
                .arg(h.port > 0 ? h.port : 22),
            key);
    }
    const int pIdx = profileCombo->findData(QString::fromStdString(t.profileName));
    if (pIdx >= 0) {
        profileCombo->setCurrentIndex(pIdx);
    }
    form->addRow(tr("连接配置:"), profileCombo);

    auto* dirCombo = new QComboBox(&dlg);
    dirCombo->addItem(tr("本地端口转发 (-L)：本机访问远端服务"), false);
    dirCombo->addItem(tr("远程端口转发 (-R)：远端访问本机服务"), true);
    dirCombo->setCurrentIndex(t.isReverse ? 1 : 0);
    form->addRow(tr("转发方向:"), dirCombo);

    auto* bindEdit = new QLineEdit(
        QString::fromStdString(t.bindHost.empty() ? "127.0.0.1" : t.bindHost), &dlg);
    form->addRow(tr("监听地址:"), bindEdit);

    auto* localPortSpin = new QSpinBox(&dlg);
    localPortSpin->setRange(1, 65535);
    localPortSpin->setValue(t.localPort > 0 ? t.localPort : 6006);
    form->addRow(tr("本地端口:"), localPortSpin);

    auto* remoteHostEdit = new QLineEdit(
        QString::fromStdString(t.remoteHost.empty() ? "127.0.0.1" : t.remoteHost), &dlg);
    form->addRow(tr("目标主机:"), remoteHostEdit);

    auto* remotePortSpin = new QSpinBox(&dlg);
    remotePortSpin->setRange(1, 65535);
    remotePortSpin->setValue(t.remotePort > 0 ? t.remotePort : 6006);
    form->addRow(tr("远端端口:"), remotePortSpin);

    auto* autoCheck = new QCheckBox(tr("每次打开程序时自动创建此隧道"), &dlg);
    autoCheck->setChecked(t.autoStart);
    form->addRow(QString(), autoCheck);

    auto* preview = new QLabel(&dlg);
    preview->setStyleSheet(QStringLiteral("font-family: Consolas, monospace; font-size: 11px;"));
    form->addRow(tr("映射预览:"), preview);

    auto refreshPreview = [&] {
        core::profile::SshTunnel tmp;
        tmp.isReverse = dirCombo->currentData().toBool();
        tmp.bindHost = bindEdit->text().trimmed().toStdString();
        tmp.localPort = localPortSpin->value();
        tmp.remoteHost = remoteHostEdit->text().trimmed().toStdString();
        tmp.remotePort = remotePortSpin->value();
        preview->setText(formatTunnelSpec(tmp));
    };
    refreshPreview();
    connect(dirCombo, &QComboBox::currentIndexChanged, &dlg, [&](int) { refreshPreview(); });
    connect(bindEdit, &QLineEdit::textChanged, &dlg, [&](const QString&) { refreshPreview(); });
    connect(localPortSpin, QOverload<int>::of(&QSpinBox::valueChanged), &dlg,
            [&](int) { refreshPreview(); });
    connect(remoteHostEdit, &QLineEdit::textChanged, &dlg,
            [&](const QString&) { refreshPreview(); });
    connect(remotePortSpin, QOverload<int>::of(&QSpinBox::valueChanged), &dlg,
            [&](int) { refreshPreview(); });

    vbox->addLayout(form);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("保存"));
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    vbox->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);

    if (profileCombo->count() == 0) {
        QMessageBox::warning(this, tr("SSH 隧道"),
                             tr("请先在「连接」或 ~/.ssh/config 中添加至少一个服务器配置。"));
        return false;
    }

    if (dlg.exec() != QDialog::Accepted) {
        return false;
    }
    t.name = nameEdit->text().trimmed().toStdString();
    t.profileName = profileCombo->currentData().toString().toStdString();
    t.isReverse = dirCombo->currentData().toBool();
    t.bindHost = bindEdit->text().trimmed().toStdString();
    if (t.bindHost.empty()) t.bindHost = "127.0.0.1";
    t.localPort = localPortSpin->value();
    t.remoteHost = remoteHostEdit->text().trimmed().toStdString();
    if (t.remoteHost.empty()) t.remoteHost = "127.0.0.1";
    t.remotePort = remotePortSpin->value();
    t.autoStart = autoCheck->isChecked();
    return true;
}

void TunnelDialog::onAdd() {
    if (store_ == nullptr) {
        return;
    }
    core::profile::SshTunnel t;
    if (!editTunnel(t, true)) {
        return;
    }
    std::string err;
    if (!store_->saveTunnel(t, err).ok) {
        QMessageBox::warning(this, tr("SSH 隧道"),
                             tr("保存隧道失败：%1").arg(QString::fromStdString(err)));
        return;
    }
    reloadTable();
}

void TunnelDialog::onEdit() {
    const int id = selectedTunnelId();
    if (id <= 0 || store_ == nullptr || manager_ == nullptr) {
        return;
    }
    const auto all = manager_->listTunnels();
    for (auto t : all) {
        if (t.id == id) {
            if (!editTunnel(t, false)) {
                return;
            }
            std::string err;
            if (!store_->saveTunnel(t, err).ok) {
                QMessageBox::warning(this, tr("SSH 隧道"),
                                     tr("保存隧道失败：%1").arg(QString::fromStdString(err)));
                return;
            }
            reloadTable();
            return;
        }
    }
}

void TunnelDialog::onDelete() {
    const int id = selectedTunnelId();
    if (id <= 0 || store_ == nullptr || manager_ == nullptr) {
        return;
    }
    if (QMessageBox::question(this, tr("删除隧道"), tr("确定删除选中的 SSH 隧道配置？")) !=
        QMessageBox::Yes) {
        return;
    }
    manager_->stopTunnel(id);
    std::string err;
    if (!store_->removeTunnelById(id, err).ok) {
        QMessageBox::warning(this, tr("SSH 隧道"),
                             tr("删除隧道失败：%1").arg(QString::fromStdString(err)));
        return;
    }
    reloadTable();
}

void TunnelDialog::onStart() {
    const int id = selectedTunnelId();
    if (id <= 0 || manager_ == nullptr) {
        return;
    }
    QString err;
    if (!manager_->startTunnel(id, err)) {
        if (manager_->statusOf(id) == TunnelStatus::ManagedByOther) {
            QMessageBox::information(this, tr("SSH 隧道"), err);
        } else {
            QMessageBox::warning(this, tr("启动隧道失败"), err);
        }
    }
    reloadTable();
}

void TunnelDialog::onStop() {
    const int id = selectedTunnelId();
    if (id <= 0 || manager_ == nullptr) {
        return;
    }
    manager_->stopTunnel(id);
    reloadTable();
}

void TunnelDialog::onStartAll() {
    if (manager_ == nullptr) {
        return;
    }
    manager_->refreshExternalStates();
    for (const auto& t : manager_->listTunnels()) {
        const auto st = manager_->statusOf(t.id);
        if (st != TunnelStatus::Running && st != TunnelStatus::Starting &&
            st != TunnelStatus::ManagedByOther) {
            QString err;
            (void)manager_->startTunnel(t.id, err);
        }
    }
    reloadTable();
}

} // namespace sshfm::ui
