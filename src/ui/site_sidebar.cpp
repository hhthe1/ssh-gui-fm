#include "ui/site_sidebar.hpp"
#include "ui/icon_theme.hpp"
#include "ui/theme.hpp"

#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPushButton>
#include <QStyle>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <fstream>
#include <iterator>

#include "core/profile/profile_store.hpp"

namespace sshfm::ui {

namespace {

constexpr int kRoleKind = Qt::UserRole + 1;
constexpr int kRoleValue = Qt::UserRole + 2;
constexpr int kRoleExtraId = Qt::UserRole + 3;

std::vector<core::ssh::SshConfigHost> loadDefaultSshHosts() {
    std::vector<core::ssh::SshConfigHost> hosts;
    const std::string cfgPath = core::ssh::defaultSshConfigPath();
    if (cfgPath.empty()) {
        return hosts;
    }
    std::ifstream in(cfgPath, std::ios::binary);
    if (!in) {
        return hosts;
    }
    return core::ssh::parseSshConfig(
        std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>()));
}

} // namespace

SiteSidebar::SiteSidebar(core::profile::ProfileStore* store,
                         core::profile::WinCredStore* creds,
                         QWidget* parent)
    : QWidget(parent), store_(store), creds_(creds) {
    setObjectName(QStringLiteral("SiteSidebar"));
    setupUi();
    reload();
}

void SiteSidebar::setupUi() {
    auto* vbox = new QVBoxLayout(this);
    vbox->setContentsMargins(0, 0, 0, 0);
    vbox->setSpacing(0);

    // ---- 顶栏 ----
    auto* header = new QWidget(this);
    auto* hbox = new QHBoxLayout(header);
    hbox->setContentsMargins(8, 4, 4, 4);
    hbox->setSpacing(2);

    auto* title = new QLabel(tr("站点管理"), header);
    QFont tf = title->font();
    tf.setBold(true);
    title->setFont(tf);

    btnNew_ = new QPushButton(header);
    btnNew_->setIcon(appIcon(QStringLiteral("plus")));
    btnNew_->setIconSize(QSize(14, 14));
    btnNew_->setFixedSize(26, 26);
    btnNew_->setFlat(true);
    btnNew_->setToolTip(tr("新建/打开连接配置"));

    btnRefresh_ = new QPushButton(header);
    btnRefresh_->setIcon(appIcon(QStringLiteral("refresh")));
    btnRefresh_->setIconSize(QSize(14, 14));
    btnRefresh_->setFixedSize(26, 26);
    btnRefresh_->setFlat(true);
    btnRefresh_->setToolTip(tr("刷新站点与书签"));

    btnCollapse_ = new QPushButton(header);
    btnCollapse_->setIcon(appIcon(QStringLiteral("collapse")));
    btnCollapse_->setIconSize(QSize(14, 14));
    btnCollapse_->setFixedSize(26, 26);
    btnCollapse_->setFlat(true);
    btnCollapse_->setToolTip(tr("折叠浏览栏 (Ctrl+B)"));

    hbox->addWidget(title, 1);
    hbox->addWidget(btnNew_);
    hbox->addWidget(btnRefresh_);
    hbox->addWidget(btnCollapse_);
    vbox->addWidget(header);

    // ---- 分组树 ----
    tree_ = new QTreeWidget(this);
    tree_->setHeaderHidden(true);
    tree_->setUniformRowHeights(true);
    tree_->setIndentation(14);
    tree_->setContextMenuPolicy(Qt::CustomContextMenu);
    tree_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    tree_->setExpandsOnDoubleClick(false);  // 双击直连/跳转，不干扰折叠
    vbox->addWidget(tree_, 1);

    setMinimumWidth(180);

    connect(btnNew_, &QPushButton::clicked, this, &SiteSidebar::newSiteRequested);
    connect(btnRefresh_, &QPushButton::clicked, this, [this] { reload(); });
    connect(btnCollapse_, &QPushButton::clicked, this, &SiteSidebar::collapseRequested);
    connect(tree_, &QTreeWidget::itemDoubleClicked, this, &SiteSidebar::onItemActivated);
    connect(tree_, &QTreeWidget::customContextMenuRequested, this, &SiteSidebar::showContextMenu);
}

void SiteSidebar::reload() {
    reload(loadDefaultSshHosts());
}

void SiteSidebar::setBackgroundTheme(const QColor& baseColor, const QString& imagePath,
                                     int opacityPercent) {
    bgColor_ = baseColor;
    bgOpacity_ = std::clamp(opacityPercent, 0, 100);
    bgPixmap_ = imagePath.trimmed().isEmpty() ? QPixmap() : QPixmap(imagePath.trimmed());
    const bool hasImg = !bgPixmap_.isNull() && bgOpacity_ > 0;
    if (tree_ != nullptr) {
        tree_->setStyleSheet(hasImg ? QStringLiteral("QTreeWidget { background: transparent; }")
                                    : QString());
        tree_->viewport()->setAutoFillBackground(!hasImg);
    }
    update();
}

void SiteSidebar::paintEvent(QPaintEvent* event) {
    if (!bgPixmap_.isNull() && bgOpacity_ > 0) {
        QPainter p(this);
        paintCoverBackground(p, rect(),
                             bgColor_.isValid() ? bgColor_ : palette().color(QPalette::Base),
                             bgPixmap_, bgOpacity_);
        return;
    }
    QWidget::paintEvent(event);
}

void SiteSidebar::reload(const std::vector<core::ssh::SshConfigHost>& sshHosts) {
    sshHosts_ = sshHosts;
    tree_->clear();

    // ---- 1. 已保存站点 ----
    auto* savedGroup = new QTreeWidgetItem(tree_, {tr("已保存站点")});
    savedGroup->setData(0, kRoleKind, static_cast<int>(ItemKind::Group));
    savedGroup->setIcon(0, appIcon(QStringLiteral("folder-group")));
    QFont gf = savedGroup->font(0);
    gf.setBold(true);
    savedGroup->setFont(0, gf);

    std::string autoErr;
    const std::string autoName =
        (store_ != nullptr) ? store_->getAutoConnectProfile(autoErr) : std::string();

    if (store_ != nullptr) {
        std::vector<core::profile::Profile> profiles;
        std::string err;
        if (store_->loadAll(profiles, err)) {
            for (const auto& p : profiles) {
                const QString qName = QString::fromStdString(p.name);
                const QString label =
                    (p.name == autoName) ? tr("★ %1").arg(qName) : qName;
                auto* item = new QTreeWidgetItem(savedGroup, {label});
                item->setData(0, kRoleKind, static_cast<int>(ItemKind::Profile));
                item->setData(0, kRoleValue, qName);
                item->setIcon(0, appIcon(QStringLiteral("server")));
                QString tip = QStringLiteral("%1@%2:%3")
                                  .arg(QString::fromStdString(p.username),
                                       QString::fromStdString(p.host))
                                  .arg(p.port);
                if (!p.proxyJump.empty()) {
                    tip += QStringLiteral("\nProxyJump: ") + QString::fromStdString(p.proxyJump);
                }
                if (p.name == autoName) {
                    tip += tr("\n（启动时自动连接）");
                }
                item->setToolTip(0, tip);
            }
        }
    }
    savedGroup->setExpanded(true);

    // ---- 2. 常用书签 ----
    auto* bmGroup = new QTreeWidgetItem(tree_, {tr("常用书签")});
    bmGroup->setData(0, kRoleKind, static_cast<int>(ItemKind::Group));
    bmGroup->setIcon(0, appIcon(QStringLiteral("folder-group")));
    bmGroup->setFont(0, gf);

    if (store_ != nullptr) {
        std::vector<core::profile::RemoteBookmark> bms;
        std::string err;
        if (store_->listBookmarks(std::string(), bms, err)) {
            for (const auto& b : bms) {
                const QString label = QString::fromStdString(b.label);
                const QString path = QString::fromStdString(b.remotePath);
                auto* item = new QTreeWidgetItem(bmGroup, {label});
                item->setData(0, kRoleKind, static_cast<int>(ItemKind::Bookmark));
                item->setData(0, kRoleValue, path);
                item->setData(0, kRoleExtraId, b.id);
                item->setIcon(0, appIcon(QStringLiteral("bookmark")));
                QString tip = path;
                if (!b.profileName.empty()) {
                    tip += tr("（站点：%1）").arg(QString::fromStdString(b.profileName));
                }
                item->setToolTip(0, tip);
            }
        }
    }
    bmGroup->setExpanded(true);

    // ---- 3. ~/.ssh/config 导入 ----
    auto* sshGroup = new QTreeWidgetItem(tree_, {tr("SSH Config")});
    sshGroup->setData(0, kRoleKind, static_cast<int>(ItemKind::Group));
    sshGroup->setIcon(0, appIcon(QStringLiteral("folder-group")));
    sshGroup->setFont(0, gf);

    for (const auto& h : sshHosts_) {
        const QString alias = QString::fromStdString(h.alias);
        QString label = alias;
        if (!h.proxyJump.empty()) {
            label += QStringLiteral("  via %1").arg(QString::fromStdString(h.proxyJump));
        }
        auto* item = new QTreeWidgetItem(sshGroup, {label});
        item->setData(0, kRoleKind, static_cast<int>(ItemKind::SshHost));
        item->setData(0, kRoleValue, alias);
        item->setIcon(0, appIcon(QStringLiteral("ssh-host")));
        QString tip = QStringLiteral("%1@%2:%3")
                          .arg(QString::fromStdString(h.user),
                               QString::fromStdString(h.hostName))
                          .arg(h.port);
        if (!h.proxyJump.empty()) {
            tip += QStringLiteral("\nProxyJump: ") + QString::fromStdString(h.proxyJump);
        }
        item->setToolTip(0, tip);
    }
    sshGroup->setExpanded(true);
}

void SiteSidebar::onItemActivated(QTreeWidgetItem* item, int) {
    if (item == nullptr) {
        return;
    }
    const auto kind = static_cast<ItemKind>(item->data(0, kRoleKind).toInt());
    const QString value = item->data(0, kRoleValue).toString();
    switch (kind) {
    case ItemKind::Group:
        item->setExpanded(!item->isExpanded());
        break;
    case ItemKind::Profile:
        if (!value.isEmpty()) {
            emit connectProfileRequested(value);
        }
        break;
    case ItemKind::SshHost:
        if (!value.isEmpty()) {
            emit connectSshHostRequested(value);
        }
        break;
    case ItemKind::Bookmark:
        if (!value.isEmpty()) {
            emit navigateBookmarkRequested(value);
        }
        break;
    }
}

void SiteSidebar::showContextMenu(const QPoint& pos) {
    QTreeWidgetItem* item = tree_->itemAt(pos);
    QMenu menu(this);
    if (item == nullptr) {
        QAction* actNew = menu.addAction(tr("新建/打开连接..."));
        QAction* actReload = menu.addAction(tr("刷新"));
        QAction* chosen = menu.exec(tree_->viewport()->mapToGlobal(pos));
        if (chosen == actNew) {
            emit newSiteRequested();
        } else if (chosen == actReload) {
            reload();
        }
        return;
    }

    tree_->setCurrentItem(item);
    const auto kind = static_cast<ItemKind>(item->data(0, kRoleKind).toInt());
    const QString value = item->data(0, kRoleValue).toString();

    if (kind == ItemKind::Profile) {
        std::string autoErr;
        const bool isAuto = (store_ != nullptr &&
                             store_->getAutoConnectProfile(autoErr) == value.toStdString());
        QAction* actConn = menu.addAction(tr("连接"));
        QAction* actEdit = menu.addAction(tr("编辑..."));
        QAction* actAuto = menu.addAction(isAuto ? tr("取消启动自动连接") : tr("设为启动自动连接"));
        menu.addSeparator();
        QAction* actDel = menu.addAction(tr("删除"));
        QAction* chosen = menu.exec(tree_->viewport()->mapToGlobal(pos));
        if (chosen == actConn) {
            emit connectProfileRequested(value);
        } else if (chosen == actEdit) {
            emit editProfileRequested(value);
        } else if (chosen == actAuto) {
            toggleAutoConnect(value, !isAuto);
        } else if (chosen == actDel) {
            deleteProfile(value);
        }
        return;
    }

    if (kind == ItemKind::SshHost) {
        QAction* actConn = menu.addAction(tr("连接"));
        QAction* actEdit = menu.addAction(tr("在连接框中编辑..."));
        QAction* chosen = menu.exec(tree_->viewport()->mapToGlobal(pos));
        if (chosen == actConn) {
            emit connectSshHostRequested(value);
        } else if (chosen == actEdit) {
            emit editSshHostRequested(value);
        }
        return;
    }

    if (kind == ItemKind::Bookmark) {
        const int bmId = item->data(0, kRoleExtraId).toInt();
        QAction* actGo = menu.addAction(tr("跳转到此路径"));
        menu.addSeparator();
        QAction* actDel = menu.addAction(tr("删除书签"));
        QAction* chosen = menu.exec(tree_->viewport()->mapToGlobal(pos));
        if (chosen == actGo) {
            emit navigateBookmarkRequested(value);
        } else if (chosen == actDel) {
            deleteBookmark(bmId);
        }
        return;
    }
}

void SiteSidebar::toggleAutoConnect(const QString& profileName, bool enable) {
    if (store_ == nullptr) {
        return;
    }
    std::string err;
    const auto r = store_->setAutoConnectProfile(enable ? profileName.toStdString() : std::string(),
                                                 err);
    if (!r.ok) {
        QMessageBox::warning(this, tr("站点管理"),
                             tr("更新启动自动连接失败：%1").arg(QString::fromStdString(err)));
        return;
    }
    reload(sshHosts_);
}

void SiteSidebar::deleteProfile(const QString& profileName) {
    if (store_ == nullptr) {
        return;
    }
    const auto answer = QMessageBox::question(
        this, tr("删除配置"),
        tr("删除配置「%1」？（关联书签与 Credential Manager 中的密码将一并删除）")
            .arg(profileName));
    if (answer != QMessageBox::Yes) {
        return;
    }
    std::string err;
    const auto removed = store_->removeByName(profileName.toStdString(), err);
    if (!removed.ok) {
        QMessageBox::warning(this, tr("站点管理"),
                             tr("删除失败：%1").arg(QString::fromStdString(err)));
        return;
    }
    if (creds_ != nullptr) {
        std::string credErr;
        (void)creds_->deleteSecret(profileName.toStdString(), credErr);
    }
    reload(sshHosts_);
}

void SiteSidebar::deleteBookmark(int bookmarkId) {
    if (store_ == nullptr || bookmarkId <= 0) {
        return;
    }
    std::string err;
    const auto r = store_->removeBookmarkById(bookmarkId, err);
    if (!r.ok) {
        QMessageBox::warning(this, tr("常用书签"),
                             tr("删除书签失败：%1").arg(QString::fromStdString(err)));
        return;
    }
    reload(sshHosts_);
}

} // namespace sshfm::ui
