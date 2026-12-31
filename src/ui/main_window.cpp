#include "ui/main_window.hpp"

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QCloseEvent>
#include <QDate>
#include <QDir>
#include <QDrag>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QListWidget>
#include <QMimeData>
#include <QPoint>
#include <QPushButton>
#include <QSplitter>
#include <QStandardPaths>
#include <QFrame>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QItemSelectionModel>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPropertyAnimation>
#include <QResizeEvent>
#include <QSaveFile>
#include <QScrollArea>
#include <QScrollBar>
#include <QStyle>
#include <QStatusBar>
#include <QStyledItemDelegate>
#include <QTabWidget>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QTreeView>
#include <QUrl>
#include <QVBoxLayout>

#include <spdlog/spdlog.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

#include "core/app_info.hpp"
#include "core/sftp/sftp_client.hpp"
#include "core/sftp/sftp_pipeline.hpp"
#include "core/sftp/transfer.hpp"
#include "core/ssh/ssh_config.hpp"
#include "ui/auto_updater.hpp"
#include "ui/config_backup.hpp"
#include "ui/dialogs/backup_dialog.hpp"
#include "ui/dialogs/chmod_dialog.hpp"
#include "ui/dialogs/connect_dialog.hpp"
#include "ui/dialogs/settings_dialog.hpp"
#include "ui/dialogs/tunnel_dialog.hpp"
#include "ui/scp_transfer.hpp"
#include "ui/icon_theme.hpp"
#include "ui/local_file_panel.hpp"
#include "ui/preview_editor_panel.hpp"
#include "ui/terminal_launcher.hpp"
#include "ui/theme.hpp"
#include "ui/models/remote_fs_model.hpp"
#include "ui/models/remote_fs_proxy_model.hpp"
#include "ui/session_controller.hpp"
#include "ui/site_sidebar.hpp"
#include "ui/transfer_queue_panel.hpp"
#include "ui/tunnel_manager.hpp"

namespace sshfm::ui {

using core::sftp::RemoteFileEntry;
using core::ssh::TaskStatus;

namespace {

/// T1.6 / T2.1：远端树视图——接收本地面板/外部资源管理器拖入（file:// URLs），
/// 并支持将选中远端条目按 kRemoteItemsMimeType 拖出至本地面板（rawName 字节保真）。
class DropTreeView : public QTreeView {
public:
    using QTreeView::QTreeView;
    std::function<void(const QList<QUrl>&)> onDropUrls;
    std::function<QByteArray()> buildRemoteDragPayload;

protected:
    void startDrag(Qt::DropActions) override {
        if (!buildRemoteDragPayload) {
            return;
        }
        const QByteArray payload = buildRemoteDragPayload();
        if (payload.isEmpty()) {
            return;
        }
        auto* mime = new QMimeData();
        mime->setData(QLatin1String(kRemoteItemsMimeType), payload);
        auto* drag = new QDrag(this);
        drag->setMimeData(mime);
        drag->exec(Qt::CopyAction);
    }
    public:
    void applyCompactColumns() {
        setColumnHidden(RemoteFsModel::ColMtime, true);
        setColumnHidden(RemoteFsModel::ColPermissions, true);
        setColumnHidden(RemoteFsModel::ColOwnerGroup, true);
        const int totalW = viewport() != nullptr ? viewport()->width() : width();
        if (totalW > 40) {
            const int nameW = static_cast<int>(totalW * 0.8);
            const int sizeW = std::max(1, totalW - nameW);
            header()->resizeSection(RemoteFsModel::ColName, nameW);
            header()->resizeSection(RemoteFsModel::ColSize, sizeW);
        }
    }

protected:
    void resizeEvent(QResizeEvent* event) override {
        QTreeView::resizeEvent(event);
        applyCompactColumns();
    }
    void dragEnterEvent(QDragEnterEvent* event) override {
        if (event->mimeData() != nullptr && event->mimeData()->hasUrls()) {
            event->acceptProposedAction();
            return;
        }
        QTreeView::dragEnterEvent(event);
    }
    void dragMoveEvent(QDragMoveEvent* event) override {
        if (event->mimeData() != nullptr && event->mimeData()->hasUrls()) {
            event->acceptProposedAction();
            return;
        }
        QTreeView::dragMoveEvent(event);
    }
    void dropEvent(QDropEvent* event) override {
        if (event->mimeData() != nullptr && event->mimeData()->hasUrls()) {
            if (onDropUrls) {
                onDropUrls(event->mimeData()->urls());
            }
            event->acceptProposedAction();
            return;
        }
        QTreeView::dropEvent(event);
    }
};

/// T1.4 建议批大小 1,000~2,000：listDir 结果分批投喂模型（增量 rowsInserted，
/// 大目录主线程零卡顿——T1.4 十万条目 19ms 实证）。
constexpr std::size_t kLoadBatch = 1000;

/// 确认框/状态栏展示的路径列表截断上限（超长列表仅列前 N 条）。
constexpr int kConfirmListMax = 5;

// ------------------------------ 图标映射 ------------------------------

/// DecorationRole 返回主题图标**名**（模型只产 Qt6::Core，T1.4 红线）→ 视图层
/// 映射 QIcon。Windows 通常无图标主题（QIcon::fromTheme 返回空）→ 回退
/// QStyle 标准图标，保证可见性。
QIcon iconForThemeName(const QString& name, const QString& fileName) {
    if (name == QLatin1String("file")) {
        return appIcon(fileIconNameForFileName(fileName));
    }
    return appIcon(name);
}

/// initStyleOption 是 QStyledItemDelegate 的官方扩展点：基类先按模型数据填充
/// option（QString 的 DecorationRole 无法经 qvariant_cast<QIcon> 转换 → 空图标），
/// 此处再按内置高分矢量图标集映射覆盖。委托无信号槽 → 不需要 Q_OBJECT（免 moc）。
class ThemeIconDelegate : public QStyledItemDelegate {
public:
    explicit ThemeIconDelegate(QObject* parent = nullptr)
        : QStyledItemDelegate(parent) {}

    void initStyleOption(QStyleOptionViewItem* option, const QModelIndex& index) const override {
        QStyledItemDelegate::initStyleOption(option, index);
        const QString iconName = index.data(Qt::DecorationRole).toString();
        if (!iconName.isEmpty()) {
            option->icon = iconForThemeName(iconName, index.data(Qt::DisplayRole).toString());
        }
    }
};

} // namespace

// ============================================================================
// 构造 / 析构
// ============================================================================

MainWindow::MainWindow(QWidget* parent) : QMainWindow(parent) {
    // controller_ 唯一所有权；析构（~SessionController → enterDisconnected）
    // 落实 P0 顺序：stop 循环线程 → sftp_free → ssh_disconnect → event_free → ssh_free。
    controller_ = std::make_unique<SessionController>(this);

    // T1.6：站点配置持久化（SQLite 元数据 + Credential Manager 秘密）。
    // init 失败不阻断主流程（连接对话框站点列表降级为空 + warn 日志）
    profileStore_ = std::make_unique<core::profile::ProfileStore>(
        QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation))
            .filePath(QStringLiteral("profiles.db"))
            .toStdString());
    {
        std::string dbErr;
        if (!profileStore_->init(dbErr).ok) {
            spdlog::warn("[ui] ProfileStore 初始化失败（站点配置不可用）: {}", dbErr);
        }
    }

    tunnelManager_ = new TunnelManager(profileStore_.get(), &winCredStore_, this);
    autoUpdater_ = new AutoUpdater(this, this);
    reconnectTimer_ = new QTimer(this);
    connect(reconnectTimer_, &QTimer::timeout, this, &MainWindow::onReconnectTimerTick);

    setupUi();
    restoreLocalFolder();
    setupActions();
    setupConnections();
    applyGlobalTheme(loadThemeSettings(profileStore_.get()));
    applyAutoReconnectSettings(loadAutoReconnectSettings(profileStore_.get()));
    rebuildBreadcrumb();  // 初始：根 "/"
    updateActionStates();

    connect(tunnelManager_, &TunnelManager::autoStartFailed, this,
            [this](const QStringList& failures) {
                QMessageBox::warning(
                    this, tr("SSH 隧道自动创建失败"),
                    tr("以下自动启动的 SSH 隧道创建失败：\n\n%1").arg(failures.join(QLatin1Char('\n'))));
            });
    connect(autoUpdater_, &AutoUpdater::readyToRestart, this, [this](bool* allowQuit) {
        if (previewPanel_ != nullptr && !previewPanel_->confirmDiscardAllIfDirty(this)) {
            *allowQuit = false;
            return;
        }
        saveWorkspaceFolders();
        if (tunnelManager_ != nullptr) {
            tunnelManager_->stopAll();
        }
        *allowQuit = true;
    });

    // 冒烟模式跳过启动自动连接/隧道/联网检查（避免 headless 测试触网或弹框）
    if (!qEnvironmentVariableIsSet("SSH_GUI_FM_SMOKE") && profileStore_ != nullptr) {
        QTimer::singleShot(0, this, &MainWindow::tryAutoConnect);
        QTimer::singleShot(600, tunnelManager_, &TunnelManager::startAllAutoTunnels);
        QTimer::singleShot(2500, autoUpdater_, [this] {
            autoUpdater_->checkForUpdates(true);
        });
    }
}

MainWindow::~MainWindow() = default;

bool MainWindow::isConnected() const {
    return controller_->state() == ConnState::Connected && controller_->isSftpReady();
}

// ============================================================================
// UI 装配
// ============================================================================

void MainWindow::setupUi() {
    setWindowTitle(tr("%1 %2")
                       .arg(QString::fromLatin1(core::kAppDisplayName),
                            QString::fromLatin1(core::kAppVersion)));
    resize(1280, 720);

    // ---- 左侧：可折叠常驻站点管理栏（Phase 2 T2.1）----
    siteSidebar_ = new SiteSidebar(profileStore_.get(), &winCredStore_, this);

    // ---- 中间：本地文件系统面板（Phase 2 T2.1）----
    localPanel_ = new LocalFilePanel(this);

    // ---- 右侧：远端 SFTP 文件视图（RemoteFsModel → RemoteFsProxyModel → QTreeView）----
    model_ = new RemoteFsModel(this);
    proxy_ = new RemoteFsProxyModel(this);
    proxy_->setSourceModel(model_);

    auto* dropView = new DropTreeView(this);
    dropView->onDropUrls = [this](const QList<QUrl>& urls) {
        handleDroppedUrls(urls);
    };
    dropView->buildRemoteDragPayload = [this] {
        return buildSelectedRemoteDragPayload();
    };
    view_ = dropView;
    view_->setModel(proxy_);
    view_->setDragEnabled(true);
    view_->setAcceptDrops(true);
    view_->setDropIndicatorShown(true);
    view_->setDragDropMode(QAbstractItemView::DragDrop);
    view_->setSelectionBehavior(QAbstractItemView::SelectRows);
    view_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    view_->setEditTriggers(QAbstractItemView::NoEditTriggers);  // 重命名走 F2 菜单（QInputDialog）
    view_->setUniformRowHeights(true);
    view_->setAlternatingRowColors(true);
    view_->setItemDelegate(new ThemeIconDelegate(view_));
    view_->setSortingEnabled(true);  // 表头排序 UX；实际排序经 setSortColumn（见 setupConnections）
    view_->header()->setStretchLastSection(false);
    view_->header()->setSectionResizeMode(RemoteFsModel::ColName, QHeaderView::Interactive);
    view_->header()->setSectionResizeMode(RemoteFsModel::ColSize, QHeaderView::Interactive);
    dropView->applyCompactColumns();
    view_->header()->setSortIndicator(RemoteFsModel::ColName, Qt::AscendingOrder);

    // 双击 / Enter → 激活（进入目录；".." 回上一级）
    connect(view_, &QAbstractItemView::activated, this, &MainWindow::onActivated);

    // T1.6：右键菜单（自定义——默认空菜单无意义）
    view_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(view_, &QTreeView::customContextMenuRequested, this, &MainWindow::showViewContextMenu);

    // ---- 远端面包屑路径栏 ----
    auto* remoteHeader = new QWidget(this);
    auto* rhbox = new QHBoxLayout(remoteHeader);
    rhbox->setContentsMargins(6, 4, 6, 2);
    auto* remoteTitle = new QLabel(tr("远端"), remoteHeader);
    QFont rtf = remoteTitle->font();
    rtf.setBold(true);
    remoteTitle->setFont(rtf);
    rhbox->addWidget(remoteTitle);
    rhbox->addStretch(1);

    breadcrumbScroll_ = new QScrollArea(this);
    breadcrumbScroll_->setObjectName(QStringLiteral("BreadcrumbScroll"));
    breadcrumbScroll_->setWidgetResizable(true);
    breadcrumbScroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    breadcrumbScroll_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    breadcrumbScroll_->setFrameShape(QFrame::NoFrame);
    breadcrumbScroll_->setFixedHeight(44);
    breadcrumbBar_ = new QWidget(breadcrumbScroll_);
    breadcrumbBar_->setObjectName(QStringLiteral("BreadcrumbBar"));
    breadcrumbLayout_ = new QHBoxLayout(breadcrumbBar_);
    breadcrumbLayout_->setContentsMargins(6, 2, 6, 8);
    breadcrumbLayout_->setSpacing(2);
    breadcrumbScroll_->setWidget(breadcrumbBar_);

    auto* filterRow = new QWidget(this);
    auto* fhbox = new QHBoxLayout(filterRow);
    fhbox->setContentsMargins(6, 4, 6, 4);
    fhbox->setSpacing(4);
    remoteFilterEdit_ = new QLineEdit(filterRow);
    remoteFilterEdit_->setPlaceholderText(tr("过滤当前目录；回车或点「递归」调用 find..."));
    remoteFilterEdit_->setClearButtonEnabled(true);
    remoteFilterEdit_->addAction(appIcon(QStringLiteral("search")), QLineEdit::LeadingPosition);
    btnRemoteFind_ = new QPushButton(tr("递归"), filterRow);
    btnRemoteFind_->setToolTip(tr("在当前远端目录下递归执行 find 检索（Enter）"));
    btnRemoteFind_->setFixedHeight(26);
    fhbox->addWidget(remoteFilterEdit_, 1);
    fhbox->addWidget(btnRemoteFind_);
    connect(remoteFilterEdit_, &QLineEdit::textChanged, this, [this](const QString& text) {
        proxy_->setFilterText(text.trimmed());
        if (text.trimmed().isEmpty() && remoteSearchPanel_ != nullptr) {
            remoteSearchPanel_->setVisible(false);
            remoteSearchList_->clear();
        }
    });
    connect(remoteFilterEdit_, &QLineEdit::returnPressed, this,
            &MainWindow::runRemoteRecursiveSearch);
    connect(btnRemoteFind_, &QPushButton::clicked, this,
            &MainWindow::runRemoteRecursiveSearch);

    // 递归检索结果面板（调用远端 find，双击跳转目录或打开文件预览）
    remoteSearchPanel_ = new QWidget(this);
    auto* srVBox = new QVBoxLayout(remoteSearchPanel_);
    srVBox->setContentsMargins(6, 2, 6, 4);
    srVBox->setSpacing(2);
    auto* srHeaderRow = new QHBoxLayout();
    srHeaderRow->setContentsMargins(0, 0, 0, 0);
    remoteSearchHeader_ = new QLabel(remoteSearchPanel_);
    remoteSearchHeader_->setStyleSheet(QStringLiteral("color: #475569; font-size: 11px;"));
    auto* btnCloseSr = new QPushButton(remoteSearchPanel_);
    btnCloseSr->setIcon(appIcon(QStringLiteral("close")));
    btnCloseSr->setIconSize(QSize(12, 12));
    btnCloseSr->setFixedSize(20, 20);
    btnCloseSr->setFlat(true);
    btnCloseSr->setToolTip(tr("关闭递归检索结果"));
    srHeaderRow->addWidget(remoteSearchHeader_, 1);
    srHeaderRow->addWidget(btnCloseSr);
    srVBox->addLayout(srHeaderRow);
    remoteSearchList_ = new QListWidget(remoteSearchPanel_);
    remoteSearchList_->setUniformItemSizes(true);
    remoteSearchList_->setMaximumHeight(180);
    srVBox->addWidget(remoteSearchList_);
    remoteSearchPanel_->setVisible(false);
    connect(btnCloseSr, &QPushButton::clicked, this, [this] {
        ++remoteSearchGen_;
        remoteSearchPanel_->setVisible(false);
        remoteSearchList_->clear();
    });
    connect(remoteSearchList_, &QListWidget::itemActivated, this,
            &MainWindow::onRemoteSearchResultActivated);

    remotePanel_ = new ThemedBgWidget(this);
    remotePanel_->setObjectName(QStringLiteral("RemoteFilePanel"));
    auto* remoteVBox = new QVBoxLayout(remotePanel_);
    remoteVBox->setContentsMargins(0, 0, 0, 0);
    remoteVBox->setSpacing(0);
    remoteVBox->addWidget(remoteHeader);
    remoteVBox->addWidget(breadcrumbScroll_);
    remoteVBox->addWidget(filterRow);
    remoteVBox->addWidget(remoteSearchPanel_);
    remoteVBox->addWidget(view_, 1);

    // ---- 左侧折叠栏：整合站点管理 / 本地 / 远端三个标签页 ----
    leftTabs_ = new QTabWidget(this);
    leftTabs_->setObjectName(QStringLiteral("LeftBrowserTabs"));
    leftTabs_->setMinimumWidth(260);
    leftTabs_->addTab(siteSidebar_, tr("站点管理"));
    leftTabs_->addTab(localPanel_, tr("本地"));
    leftTabs_->addTab(remotePanel_, tr("远端"));
    leftTabs_->setCurrentWidget(siteSidebar_);

    // ---- 右侧：文本编辑 / 图片阅览栏 ----
    previewPanel_ = new PreviewEditorPanel(this);

    // ---- 两栏 QSplitter（左折叠浏览栏 | 右编辑/预览栏）----
    mainSplitter_ = new QSplitter(Qt::Horizontal, this);
    mainSplitter_->setChildrenCollapsible(false);
    mainSplitter_->addWidget(leftTabs_);
    mainSplitter_->addWidget(previewPanel_);
    mainSplitter_->setStretchFactor(0, 0);
    mainSplitter_->setStretchFactor(1, 1);
    mainSplitter_->setSizes({440, 840});

    auto* central = new QWidget(this);
    auto* vbox = new QVBoxLayout(central);
    vbox->setContentsMargins(0, 0, 0, 0);
    vbox->setSpacing(0);
    vbox->addWidget(mainSplitter_, 1);
    // T1.6：底部传输队列面板（可折叠，初始折叠）
    transferPanel_ = new TransferQueuePanel(this);
    vbox->addWidget(transferPanel_);
    setCentralWidget(central);

    // ---- 状态栏 ----
    stateLabel_ = new QLabel(this);
    statusBar()->addWidget(stateLabel_, 1);
    statusBar()->showMessage(tr("就绪"));
}

void MainWindow::setupActions() {
    actConnect_ = new QAction(appIcon(QStringLiteral("connect")), tr("连接(&C)..."), this);
    actConnect_->setShortcut(QKeySequence(QStringLiteral("Ctrl+O")));
    actConnect_->setToolTip(tr("连接到 SSH 服务器（TOFU/认证弹窗经认证桥）"));
    connect(actConnect_, &QAction::triggered, this, &MainWindow::onConnectRequested);

    actDisconnect_ = new QAction(appIcon(QStringLiteral("disconnect")), tr("断开(&D)"), this);
    actDisconnect_->setToolTip(tr("断开当前会话（P0 顺序清理）"));
    connect(actDisconnect_, &QAction::triggered, this, &MainWindow::onDisconnectRequested);

    actCancelConnect_ = new QAction(appIcon(QStringLiteral("stop")), tr("停止连接(&X)"), this);
    actCancelConnect_->setToolTip(tr("取消正在进行的连接"));
    connect(actCancelConnect_, &QAction::triggered, this, [this] {
        if (controller_->state() == ConnState::Connecting) {
            controller_->disconnectSession();
            statusBar()->showMessage(tr("已停止连接"));
        }
    });

    actQuit_ = new QAction(tr("退出(&Q)"), this);
    actQuit_->setShortcut(QKeySequence::Quit);
    connect(actQuit_, &QAction::triggered, this, &MainWindow::close);

    actToggleSidebar_ = new QAction(appIcon(QStringLiteral("sidebar")), tr("浏览侧栏(&S)"), this);
    actToggleSidebar_->setCheckable(true);
    actToggleSidebar_->setChecked(true);
    actToggleSidebar_->setShortcut(QKeySequence(QStringLiteral("Ctrl+B")));
    actToggleSidebar_->setToolTip(tr("显示/隐藏左侧浏览栏（站点管理/本地/远端） (Ctrl+B)"));
    connect(actToggleSidebar_, &QAction::toggled, this, &MainWindow::toggleSiteSidebar);

    actOpenPreview_ = new QAction(appIcon(QStringLiteral("eye")), tr("打开 / 预览(&V)"), this);
    actOpenPreview_->setToolTip(tr("在右侧编辑或预览选中的文件"));
    connect(actOpenPreview_, &QAction::triggered, this, &MainWindow::openSelectedRemoteInEditor);

    actSaveEditor_ = new QAction(appIcon(QStringLiteral("save")), tr("保存(&S)"), this);
    actSaveEditor_->setShortcut(QKeySequence::Save);  // Ctrl+S
    actSaveEditor_->setToolTip(tr("保存右侧编辑器中的当前文件 (Ctrl+S)"));
    connect(actSaveEditor_, &QAction::triggered, this, &MainWindow::saveCurrentEditorFile);

    actOpenTerminal_ = new QAction(appIcon(QStringLiteral("terminal")), tr("打开终端(&T)"), this);
    actOpenTerminal_->setToolTip(tr("启动外部终端并自动 SSH 连接当前远端（可在「文件 → 设置」中切换终端）"));
    connect(actOpenTerminal_, &QAction::triggered, this, &MainWindow::openRemoteTerminal);

    actSettings_ = new QAction(appIcon(QStringLiteral("settings")), tr("设置(&,)..."), this);
    actSettings_->setShortcut(QKeySequence(QStringLiteral("Ctrl+,")));
    actSettings_->setToolTip(tr("配置外部终端、传输方式、全局主题与背景图"));
    connect(actSettings_, &QAction::triggered, this, &MainWindow::openSettingsDialog);

    actTunnels_ = new QAction(appIcon(QStringLiteral("connect")), tr("SSH 隧道(&U)..."), this);
    actTunnels_->setToolTip(tr("管理本地/远程端口转发隧道（启动时自动创建）"));
    connect(actTunnels_, &QAction::triggered, this, &MainWindow::openTunnelDialog);

    actExportBackup_ = new QAction(appIcon(QStringLiteral("upload")), tr("导出配置..."), this);
    actExportBackup_->setToolTip(tr("导出站点、隧道、主题设置，可选打包 ~/.ssh/config 与公私钥"));
    connect(actExportBackup_, &QAction::triggered, this, &MainWindow::exportConfigBackup);

    actImportBackup_ = new QAction(appIcon(QStringLiteral("download")), tr("导入配置..."), this);
    actImportBackup_->setToolTip(tr("从备份文件导入站点、隧道、主题设置及 ~/.ssh 文件"));
    connect(actImportBackup_, &QAction::triggered, this, &MainWindow::importConfigBackup);

    actCheckUpdate_ = new QAction(appIcon(QStringLiteral("refresh")), tr("检查更新(&U)..."), this);
    actCheckUpdate_->setToolTip(tr("连接 GitHub 检查是否有新版本并自动下载安装"));
    connect(actCheckUpdate_, &QAction::triggered, this, [this] {
        autoUpdater_->checkForUpdates(false);
    });

    actRefresh_ = new QAction(appIcon(QStringLiteral("refresh")), tr("刷新(&R)"), this);
    actRefresh_->setShortcut(QKeySequence::Refresh);  // F5
    connect(actRefresh_, &QAction::triggered, this, &MainWindow::refreshCurrent);

    actGoParent_ = new QAction(appIcon(QStringLiteral("go-up")), tr("上一级(&U)"), this);
    actGoParent_->setShortcut(QKeySequence(Qt::Key_Backspace));
    connect(actGoParent_, &QAction::triggered, this, &MainWindow::goToParent);

    actNewFolder_ = new QAction(appIcon(QStringLiteral("folder-plus")), tr("新建文件夹(&N)..."), this);
    actNewFolder_->setShortcut(QKeySequence(QStringLiteral("F7")));
    connect(actNewFolder_, &QAction::triggered, this, &MainWindow::newFolder);

    actRename_ = new QAction(tr("重命名(&M)..."), this);
    actRename_->setShortcut(QKeySequence(Qt::Key_F2));  // F2（QKeySequence 无 Rename 标准键）
    connect(actRename_, &QAction::triggered, this, &MainWindow::renameSelected);

    actDelete_ = new QAction(appIcon(QStringLiteral("trash")), tr("删除(&E)"), this);
    actDelete_->setShortcut(QKeySequence::Delete);
    connect(actDelete_, &QAction::triggered, this, &MainWindow::deleteSelected);

    actChmod_ = new QAction(tr("权限(chmod)(&P)..."), this);
    connect(actChmod_, &QAction::triggered, this, &MainWindow::chmodSelected);

    actZipSelected_ = new QAction(appIcon(QStringLiteral("zip")), tr("压缩为 zip...(&Z)"), this);
    actZipSelected_->setToolTip(tr("调用服务器上的 zip 命令将选中文件/文件夹打包为 .zip"));
    connect(actZipSelected_, &QAction::triggered, this, &MainWindow::zipSelected);

    actExtractArchive_ = new QAction(appIcon(QStringLiteral("extract")), tr("解压到...(&X)"), this);
    actExtractArchive_->setToolTip(tr("调用服务器上的 unzip / tar 命令解压选中的压缩包"));
    connect(actExtractArchive_, &QAction::triggered, this, &MainWindow::extractSelectedArchive);

    actCopyPath_ = new QAction(tr("复制路径"), this);
    actCopyPath_->setShortcut(QKeySequence::Copy);  // Ctrl+C（Phase 1：复制远端路径文本）
    connect(actCopyPath_, &QAction::triggered, this, &MainWindow::copySelectedPath);

    actPaste_ = new QAction(tr("粘贴"), this);
    actPaste_->setShortcut(QKeySequence::Paste);  // Ctrl+V（传输属 T2.5：状态栏提示）
    connect(actPaste_, &QAction::triggered, this, &MainWindow::onPasteRequested);

    // T1.6 / T2.1：传输与书签
    actUploadFile_ = new QAction(appIcon(QStringLiteral("upload")), tr("上传(&U)"), this);
    actUploadFile_->setShortcut(QKeySequence(QStringLiteral("Ctrl+U")));
    actUploadFile_->setToolTip(tr("上传左侧选中的本地文件/文件夹，或选择文件上传到当前远程目录 (Ctrl+U)"));
    connect(actUploadFile_, &QAction::triggered, this, &MainWindow::actUploadFile);

    actDownloadToLocalPanel_ = new QAction(appIcon(QStringLiteral("download")), tr("下载到左栏(&J)"), this);
    actDownloadToLocalPanel_->setShortcut(QKeySequence(QStringLiteral("Ctrl+D")));
    actDownloadToLocalPanel_->setToolTip(tr("下载选中的远程文件/文件夹到中间本地面板当前目录 (Ctrl+D)"));
    connect(actDownloadToLocalPanel_, &QAction::triggered, this,
            &MainWindow::actDownloadSelectedToLocalPanel);

    actDownloadLocal_ = new QAction(appIcon(QStringLiteral("download-as")), tr("下载到指定位置...(&L)"), this);
    actDownloadLocal_->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+D")));
    actDownloadLocal_->setToolTip(tr("弹窗选择保存位置并下载选中文件/文件夹 (Ctrl+Shift+D)"));
    connect(actDownloadLocal_, &QAction::triggered, this, &MainWindow::actDownloadSelected);

    actAddBookmark_ = new QAction(appIcon(QStringLiteral("bookmark")), tr("加入常用书签...(&K)"), this);
    actAddBookmark_->setToolTip(tr("将选中远程目录或当前远程目录加入常用书签"));
    connect(actAddBookmark_, &QAction::triggered, this, &MainWindow::addRemoteBookmark);

    // ---- 菜单 ----
    QMenu* fileMenu = menuBar()->addMenu(tr("文件(&F)"));
    fileMenu->addAction(actConnect_);
    fileMenu->addAction(actCancelConnect_);
    fileMenu->addAction(actDisconnect_);
    fileMenu->addSeparator();
    fileMenu->addAction(actTunnels_);
    fileMenu->addAction(actExportBackup_);
    fileMenu->addAction(actImportBackup_);
    fileMenu->addSeparator();
    fileMenu->addAction(actSaveEditor_);
    fileMenu->addAction(actSettings_);
    fileMenu->addSeparator();
    fileMenu->addAction(actQuit_);

    QMenu* viewMenu = menuBar()->addMenu(tr("视图(&V)"));
    viewMenu->addAction(actToggleSidebar_);

    QMenu* opMenu = menuBar()->addMenu(tr("操作(&O)"));
    opMenu->addAction(actRefresh_);
    opMenu->addSeparator();
    opMenu->addAction(actOpenPreview_);
    opMenu->addAction(actSaveEditor_);
    opMenu->addAction(actOpenTerminal_);
    opMenu->addSeparator();
    opMenu->addAction(actNewFolder_);
    opMenu->addAction(actRename_);
    opMenu->addAction(actDelete_);
    opMenu->addAction(actChmod_);
    opMenu->addAction(actZipSelected_);
    opMenu->addAction(actExtractArchive_);
    opMenu->addSeparator();
    opMenu->addAction(actCopyPath_);
    opMenu->addAction(actPaste_);
    opMenu->addSeparator();
    opMenu->addAction(actUploadFile_);
    opMenu->addAction(actDownloadToLocalPanel_);
    opMenu->addAction(actDownloadLocal_);
    opMenu->addSeparator();
    opMenu->addAction(actAddBookmark_);

    QMenu* navMenu = menuBar()->addMenu(tr("导航(&N)"));
    navMenu->addAction(actGoParent_);

    QMenu* helpMenu = menuBar()->addMenu(tr("帮助(&H)"));
    helpMenu->addAction(actCheckUpdate_);

    // ---- 工具栏 ----
    QToolBar* toolbar = addToolBar(tr("主工具栏"));
    toolbar->setMovable(false);
    toolbar->setIconSize(QSize(16, 16));
    toolbar->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    toolbar->addAction(actConnect_);
    toolbar->addAction(actCancelConnect_);
    toolbar->addAction(actDisconnect_);
    toolbar->addSeparator();
    toolbar->addAction(actToggleSidebar_);
    toolbar->addSeparator();
    toolbar->addAction(actGoParent_);
    toolbar->addAction(actRefresh_);
    toolbar->addSeparator();
    toolbar->addAction(actUploadFile_);
    toolbar->addAction(actDownloadToLocalPanel_);
    toolbar->addAction(actDownloadLocal_);
    toolbar->addSeparator();
    toolbar->addAction(actSaveEditor_);
    toolbar->addAction(actOpenTerminal_);
}

void MainWindow::setupConnections() {
    // 表头排序（T1.4 红线）：视图内建排序在 sortingEnabled 下会直调代理基类
    // sort()——绕过本类 sortColumn_/sortOrder_ 跟踪（".." 方向感知钉顶依赖跟踪）。
    // 处理：sortIndicatorChanged 经 singleShot(0) 延迟到事件循环末尾补 setSortColumn
    // ——无论视图内建排序先于/后于信号槽执行，最终排序与跟踪都一致（幂等重排）。
    connect(view_->header(), &QHeaderView::sortIndicatorChanged, this,
            [this](int column, Qt::SortOrder order) {
                QTimer::singleShot(0, this, [this, column, order] {
                    proxy_->setSortColumn(column, order);
                });
            });

    // 选区/当前项 → 动作状态（实机缺陷修复：此前仅连接态变化/导航时刷新，
    // selectionChanged/currentChanged 未接线 → 选中文件后 下载/重命名/删除/chmod
    // 保持灰色禁用）。必须在 setupUi 的 setModel 之后——selectionModel 由
    // setModel 创建，在此之前连接无效（nullptr）。
    connect(view_->selectionModel(), &QItemSelectionModel::selectionChanged, this,
            &MainWindow::updateActionStates);
    connect(view_->selectionModel(), &QItemSelectionModel::currentChanged, this,
            [this](const QModelIndex&, const QModelIndex&) { updateActionStates(); });

    connect(controller_.get(), &SessionController::connectionStateChanged, this,
            &MainWindow::onConnectionStateChanged);
    connect(controller_.get(), &SessionController::sftpReady, this, &MainWindow::onSftpReady);
    connect(controller_.get(), &SessionController::sessionError, this, &MainWindow::onSessionError);

    // T1.6 / T2.5：传输队列取消 / 重试 / 删除记录清理
    connect(transferPanel_, &TransferQueuePanel::cancelRequested, this,
            &MainWindow::onTransferCancelRequested);
    connect(transferPanel_, &TransferQueuePanel::retryRequested, this,
            &MainWindow::onTransferRetryRequested);
    connect(transferPanel_, &TransferQueuePanel::jobRemoved, this,
            &MainWindow::onTransferJobRemoved);

    // T2.1：站点侧栏交互
    connect(siteSidebar_, &SiteSidebar::connectProfileRequested, this,
            &MainWindow::connectToProfile);
    connect(siteSidebar_, &SiteSidebar::editProfileRequested, this, [this](const QString& name) {
        openConnectDialogWithSelection(name, QString());
    });
    connect(siteSidebar_, &SiteSidebar::newSiteRequested, this, &MainWindow::onConnectRequested);
    connect(siteSidebar_, &SiteSidebar::connectSshHostRequested, this,
            &MainWindow::connectToSshHost);
    connect(siteSidebar_, &SiteSidebar::editSshHostRequested, this, [this](const QString& alias) {
        openConnectDialogWithSelection(QString(), alias);
    });
    connect(siteSidebar_, &SiteSidebar::navigateBookmarkRequested, this,
            &MainWindow::navigateToBookmarkPath);
    connect(siteSidebar_, &SiteSidebar::collapseRequested, this, [this] {
        actToggleSidebar_->setChecked(false);
    });

    // T2.1：本地面板交互（双向拖拽 / 右键上传 / 双击打开编辑预览）
    connect(localPanel_, &LocalFilePanel::fileActivated, this,
            [this](const QString& path) { openLocalFileInEditor(path); });
    connect(localPanel_, &LocalFilePanel::uploadRequested, this,
            &MainWindow::handleLocalUploadRequested);
    connect(localPanel_, &LocalFilePanel::remoteItemsDropped, this,
            &MainWindow::handleRemoteItemsDropped);

    // 右侧文本编辑 / 图片阅览栏信号
    connect(previewPanel_, &PreviewEditorPanel::saveRequested, this,
            &MainWindow::saveCurrentEditorFile);
    connect(previewPanel_, &PreviewEditorPanel::reloadRequested, this,
            &MainWindow::reloadCurrentEditorFile);
    connect(previewPanel_, &PreviewEditorPanel::stateChanged, this,
            &MainWindow::updateActionStates);
    connect(previewPanel_, &PreviewEditorPanel::themeChanged, this, [this](bool dark) {
        ThemeSettings ts = loadThemeSettings(profileStore_.get());
        const ThemeSettings preset = dark ? darkThemePreset() : lightThemePreset();
        ts.preset = preset.preset;
        ts.accentColor = preset.accentColor;
        ts.windowBg = preset.windowBg;
        ts.surfaceBg = preset.surfaceBg;
        ts.textColor = preset.textColor;
        QString err;
        (void)saveThemeSettings(profileStore_.get(), ts, err);
        applyGlobalTheme(ts);
    });
}

// ============================================================================
// 连接流程
// ============================================================================

void MainWindow::onConnectRequested() {
    openConnectDialogWithSelection(QString(), QString());
}

void MainWindow::openConnectDialogWithSelection(const QString& profileName,
                                                const QString& sshAlias) {
    if (controller_->state() != ConnState::Disconnected) {
        return;
    }
    // T1.6：~/.ssh/config 自动导入扫描（每次打开对话框新鲜扫描——领导补充指令）
    std::vector<core::ssh::SshConfigHost> sshHosts;
    const std::string cfgPath = core::ssh::defaultSshConfigPath();
    if (!cfgPath.empty()) {
        std::ifstream in(cfgPath, std::ios::binary);
        if (in) {
            sshHosts = core::ssh::parseSshConfig(std::string(
                (std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>()));
        } else {
            spdlog::info("[ui] ~/.ssh/config 不存在或不可读: {}", cfgPath);
        }
    }
    ConnectDialog dialog(this, profileStore_.get(), &winCredStore_, sshHosts);
    if (!profileName.isEmpty()) {
        dialog.selectProfile(profileName);
    } else if (!sshAlias.isEmpty()) {
        dialog.selectSshHost(sshAlias);
    }
    const int rc = dialog.exec();
    siteSidebar_->reload(sshHosts);  // 同步对话框内的保存/删除/自动连接修改
    if (rc != QDialog::Accepted) {
        return;
    }
    const ConnectParams params = dialog.params();
    if (params.host.empty() || params.username.empty()) {
        QMessageBox::warning(this, tr("连接"), tr("主机与用户名不能为空。"));
        return;
    }
    ConnectParams resolved = params;
    activeProfileName_ = dialog.selectedProfileName();
    resolved.profileName = activeProfileName_.toStdString();
    if (resolved.password.empty()) {
        std::string savedSecret;
        std::string credErr;
        if (!activeProfileName_.isEmpty()) {
            if (winCredStore_.readSecret(activeProfileName_.toStdString(), savedSecret, credErr)) {
                resolved.password = savedSecret;
            }
        }
        if (resolved.password.empty() && !resolved.sshAlias.empty()) {
            if (winCredStore_.readSecret("alias:" + resolved.sshAlias, savedSecret, credErr)) {
                resolved.password = savedSecret;
            }
        }
        if (resolved.password.empty()) {
            const std::string hostKey =
                "host:" + resolved.username + "@" + resolved.host + ":" + std::to_string(resolved.port);
            if (winCredStore_.readSecret(hostKey, savedSecret, credErr)) {
                resolved.password = savedSecret;
            }
        }
    }
    loadJumpHopSecrets(resolved);
    resetAutoReconnectState();
    controller_->connectToHost(resolved);  // 异步；TOFU/认证弹窗经 QtAuthBridge 弹主线程
}

void MainWindow::connectToProfile(const QString& profileName) {
    if (controller_->state() != ConnState::Disconnected) {
        statusBar()->showMessage(tr("请先断开当前连接，再切换到其他站点"));
        return;
    }
    if (profileStore_ == nullptr || profileName.isEmpty()) {
        return;
    }
    core::profile::Profile p;
    std::string err;
    if (!profileStore_->findByName(profileName.toStdString(), p, err)) {
        QMessageBox::warning(this, tr("站点管理"),
                             tr("未找到配置「%1」：%2")
                                 .arg(profileName, QString::fromStdString(err)));
        return;
    }
    ConnectParams params;
    params.host = p.host;
    params.port = p.port;
    params.username = p.username;
    params.privateKeyPath = p.privateKeyPath;
    params.keepaliveIntervalSec = p.keepaliveIntervalSec;
    params.proxyJump = p.proxyJump;
    params.profileName = p.name;
    {
        std::string secret;
        std::string credErr;
        if (winCredStore_.readSecret(p.name, secret, credErr) && !secret.empty()) {
            params.password = secret;
        } else if (winCredStore_.readSecret("alias:" + p.name, secret, credErr) && !secret.empty()) {
            params.password = secret;
        }
    }
    loadJumpHopSecrets(params);
    activeProfileName_ = profileName;
    statusBar()->showMessage(tr("正在连接站点：%1...").arg(profileName));
    resetAutoReconnectState();
    controller_->connectToHost(params);
}

void MainWindow::connectToSshHost(const QString& alias) {
    if (controller_->state() != ConnState::Disconnected) {
        statusBar()->showMessage(tr("请先断开当前连接，再切换到其他主机"));
        return;
    }
    const std::string cfgPath = core::ssh::defaultSshConfigPath();
    if (cfgPath.empty()) {
        return;
    }
    std::ifstream in(cfgPath, std::ios::binary);
    if (!in) {
        return;
    }
    const auto hosts = core::ssh::parseSshConfig(
        std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>()));
    const auto it = std::find_if(hosts.begin(), hosts.end(),
                                 [&alias](const core::ssh::SshConfigHost& h) {
                                     return QString::fromStdString(h.alias) == alias;
                                 });
    if (it == hosts.end()) {
        QMessageBox::warning(this, tr("SSH Config"), tr("未找到主机别名：%1").arg(alias));
        return;
    }
    ConnectParams params;
    params.host = it->hostName;
    params.port = it->port;
    params.username = it->user;
    params.privateKeyPath = it->identityFile;
    params.proxyJump = it->proxyJump;
    params.sshAlias = alias.toStdString();
    params.hostKeyAlias = it->hostKeyAlias;
    {
        std::string savedSecret;
        std::string credErr;
        if (winCredStore_.readSecret("alias:" + params.sshAlias, savedSecret, credErr) &&
            !savedSecret.empty()) {
            params.password = savedSecret;
        }
    }
    loadJumpHopSecrets(params);
    activeProfileName_.clear();
    statusBar()->showMessage(tr("正在连接 %1...").arg(alias));
    resetAutoReconnectState();
    controller_->connectToHost(params);
}

void MainWindow::tryAutoConnect() {
    if (controller_->state() != ConnState::Disconnected || profileStore_ == nullptr) {
        return;
    }
    std::string err;
    const std::string name = profileStore_->getAutoConnectProfile(err);
    if (name.empty()) {
        if (!err.empty()) {
            spdlog::warn("[ui] 读取启动自动连接配置失败: {}", err);
        }
        return;
    }
    core::profile::Profile p;
    std::string findErr;
    if (!profileStore_->findByName(name, p, findErr)) {
        spdlog::warn("[ui] 启动自动连接配置不存在，已清除: {} ({})", name, findErr);
        std::string clrErr;
        (void)profileStore_->setAutoConnectProfile(std::string(), clrErr);
        return;
    }
    if (p.host.empty() || p.username.empty()) {
        spdlog::warn("[ui] 启动自动连接配置缺少主机或用户名: {}", name);
        return;
    }
    ConnectParams params;
    params.host = p.host;
    params.port = p.port;
    params.username = p.username;
    params.privateKeyPath = p.privateKeyPath;
    params.keepaliveIntervalSec = p.keepaliveIntervalSec;
    params.proxyJump = p.proxyJump;
    params.profileName = p.name;
    if (p.authMethod == core::profile::AuthMethod::Password) {
        std::string secret;
        std::string credErr;
        if (winCredStore_.readSecret(name, secret, credErr) && !secret.empty()) {
            params.password = secret;
        } else if (winCredStore_.readSecret("alias:" + name, secret, credErr) && !secret.empty()) {
            params.password = secret;
        } else if (!credErr.empty()) {
            spdlog::warn("[ui] 自动连接读取凭据失败: {} ({})", name, credErr);
        }
    }
    loadJumpHopSecrets(params);
    spdlog::info("[ui] 启动自动连接配置: {} ({}@{}:{})", name, p.username, p.host, p.port);
    activeProfileName_ = QString::fromStdString(name);
    statusBar()->showMessage(tr("正在自动连接：%1...").arg(QString::fromStdString(name)));
    resetAutoReconnectState();
    controller_->connectToHost(params);
}

void MainWindow::onDisconnectRequested() {
    manualDisconnect_ = true;
    autoReconnectPending_ = false;
    autoReconnectingAttempt_ = false;
    reconnectAttempts_ = 0;
    lastKnownRemoteDir_.clear();
    controller_->disconnectSession();
}

void MainWindow::applyAutoReconnectSettings(const AutoReconnectSettings& settings) {
    autoReconnectEnabled_ = settings.enabled;
    autoReconnectIntervalSec_ = std::clamp(settings.intervalSec, 5, 300);
    if (reconnectTimer_ == nullptr) {
        return;
    }
    reconnectTimer_->setInterval(autoReconnectIntervalSec_ * 1000);
    if (autoReconnectEnabled_ && !qEnvironmentVariableIsSet("SSH_GUI_FM_SMOKE")) {
        reconnectTimer_->start();
    } else {
        reconnectTimer_->stop();
        if (!autoReconnectEnabled_) {
            autoReconnectPending_ = false;
            autoReconnectingAttempt_ = false;
        }
    }
}

void MainWindow::resetAutoReconnectState() {
    manualDisconnect_ = false;
    autoReconnectPending_ = false;
    autoReconnectingAttempt_ = false;
    reconnectAttempts_ = 0;
    lastKnownRemoteDir_.clear();
}

void MainWindow::onReconnectTimerTick() {
    if (!autoReconnectEnabled_ || manualDisconnect_ || simulatedConnected_ ||
        controller_ == nullptr) {
        return;
    }
    const ConnState st = controller_->state();
    if (st == ConnState::Connected) {
        if (!controller_->isSessionThreadAlive()) {
            handleUnexpectedDisconnect(tr("会话线程已意外退出"));
            return;
        }
        const bool deepProbe =
            (activeTransferCount_ == 0 && !loading_ && controller_->isSftpReady());
        QPointer<MainWindow> self(this);
        controller_->probeConnectionAsync(deepProbe, [self](bool alive, QString reason) {
            if (self.isNull() || alive) {
                return;
            }
            self->handleUnexpectedDisconnect(reason);
        });
    } else if (st == ConnState::Disconnected && autoReconnectPending_ &&
               lastConnectParams_ != nullptr) {
        attemptAutoReconnect();
    }
}

void MainWindow::handleUnexpectedDisconnect(const QString& reason) {
    if (!autoReconnectEnabled_ || manualDisconnect_ || controller_ == nullptr ||
        controller_->state() != ConnState::Connected) {
        return;
    }
    const std::string curDir = model_ != nullptr ? model_->currentPathRaw() : std::string();
    if (!curDir.empty()) {
        lastKnownRemoteDir_ = curDir;
    }
    saveWorkspaceFolders();

    const ConnectParams p = controller_->connectedParams();
    if (!p.host.empty() && !p.username.empty()) {
        lastConnectParams_ = std::make_unique<ConnectParams>(p);
        lastConnectProfileName_ = activeProfileName_;
    }
    autoReconnectPending_ = (lastConnectParams_ != nullptr && !lastConnectParams_->host.empty() &&
                             !lastConnectParams_->username.empty());
    autoReconnectingAttempt_ = false;
    reconnectAttempts_ = 0;

    spdlog::warn("[reconnect] 检测到连接断开 ({})，准备自动重连...", reason.toStdString());
    controller_->disconnectSession();

    if (autoReconnectPending_) {
        stateLabel_->setText(tr("连接已断开，即将自动重连..."));
        statusBar()->showMessage(
            tr("检测到连接断开（%1），正在准备自动重连...").arg(reason), 5000);
        QPointer<MainWindow> self(this);
        QTimer::singleShot(500, this, [self] {
            if (!self.isNull() && self->autoReconnectEnabled_ && !self->manualDisconnect_ &&
                self->autoReconnectPending_ &&
                self->controller_->state() == ConnState::Disconnected) {
                self->attemptAutoReconnect();
            }
        });
    }
}

void MainWindow::attemptAutoReconnect() {
    if (!autoReconnectEnabled_ || manualDisconnect_ || !autoReconnectPending_ ||
        lastConnectParams_ == nullptr || controller_ == nullptr ||
        controller_->state() != ConnState::Disconnected) {
        return;
    }
    autoReconnectingAttempt_ = true;
    ++reconnectAttempts_;
    activeProfileName_ = lastConnectProfileName_;
    stateLabel_->setText(tr("正在自动重连... (第 %1 次)").arg(reconnectAttempts_));
    statusBar()->showMessage(tr("正在自动重连 %1@%2（第 %3 次）...")
                                 .arg(QString::fromStdString(lastConnectParams_->username),
                                      QString::fromStdString(lastConnectParams_->host))
                                 .arg(reconnectAttempts_),
                             5000);
    spdlog::info("[reconnect] 发起第 {} 次自动重连: {}@{}:{}", reconnectAttempts_,
                 lastConnectParams_->username, lastConnectParams_->host,
                 lastConnectParams_->port);
    controller_->connectToHost(*lastConnectParams_);
}

void MainWindow::onConnectionStateChanged() {
    const ConnState st = controller_->state();
    switch (st) {
    case ConnState::Disconnected:
        if (autoReconnectPending_) {
            stateLabel_->setText(
                tr("连接已断开，%1 秒后自动重连...").arg(autoReconnectIntervalSec_));
        } else {
            stateLabel_->setText(tr("未连接"));
        }
        // 断开竞态防护：在飞任务的回投事件可能被丢弃（cancelled）或晚到——
        // 复位 loading_ 并清空视图，防过期结果复活已断开的目录。
        loading_ = false;
        activeProfileName_.clear();
        pendingTransfers_.clear();
        activeTransferCount_ = 0;
        for (auto& kv : activeScpProcesses_) {
            if (kv.second) {
                kv.second->kill();
            }
        }
        activeScpProcesses_.clear();
        ++remoteSearchGen_;
        if (remoteSearchPanel_ != nullptr) {
            remoteSearchPanel_->setVisible(false);
            remoteSearchList_->clear();
        }
        model_->setPath(std::string(), false);
        view_->selectionModel()->clearSelection();
        rebuildBreadcrumb();
        break;
    case ConnState::Connecting:
        stateLabel_->setText(tr("正在连接..."));
        break;
    case ConnState::Connected: {
        stateLabel_->setText(controller_->connectedDescription());
        const bool wasReconnect = autoReconnectingAttempt_ || reconnectAttempts_ > 0;
        // 连接成功后把密码安全持久化至 Windows 凭据管理器（下次自动登录 + 外部终端自动填充）
        const ConnectParams& p = controller_->connectedParams();
        if (!p.host.empty() && !p.username.empty()) {
            lastConnectParams_ = std::make_unique<ConnectParams>(p);
            lastConnectProfileName_ = activeProfileName_;
        }
        manualDisconnect_ = false;
        autoReconnectPending_ = false;
        autoReconnectingAttempt_ = false;
        reconnectAttempts_ = 0;
        if (wasReconnect) {
            statusBar()->showMessage(tr("已自动重新连接：%1").arg(controller_->connectedDescription()),
                                     5000);
            spdlog::info("[reconnect] 自动重连成功: {}",
                         controller_->connectedDescription().toStdString());
        }
        if (!p.password.empty()) {
            const std::string credKey = currentCredentialKey();
            if (!credKey.empty()) {
                std::string credErr;
                if (!winCredStore_.writeSecret(credKey, p.password, credErr).ok) {
                    spdlog::warn("[ui] 保存 SSH 凭据失败 ({}): {}", credKey, credErr);
                }
            }
        }
        // 多级跳板：逐跳保存非空密码（键 host:<user>@<host>:<port>，跨站点自动共享复用）
        for (const auto& hs : p.hopSecrets) {
            if (hs.password.empty() || hs.host.empty()) {
                continue;
            }
            const int hopPort = (hs.port > 0) ? hs.port : 22;
            const std::string hopKey =
                "host:" + hs.username + "@" + hs.host + ":" + std::to_string(hopPort);
            std::string credErr;
            if (!winCredStore_.writeSecret(hopKey, hs.password, credErr).ok) {
                spdlog::warn("[ui] 保存跳板凭据失败 ({}): {}", hopKey, credErr);
            }
        }
        break;
    }
    }
    updateActionStates();
}

void MainWindow::saveWorkspaceFolders() {
    if (profileStore_ == nullptr) {
        return;
    }
    std::string err;
    if (localPanel_ != nullptr) {
        const QString localDir = localPanel_->currentPath();
        if (!localDir.isEmpty()) {
            (void)profileStore_->setSetting("last_local_dir", localDir.toStdString(), err);
        }
    }
    if (leftTabs_ != nullptr) {
        (void)profileStore_->setSetting("last_left_tab",
                                        std::to_string(leftTabs_->currentIndex()), err);
    }
    const std::string remoteKey = currentRemoteDirSettingKey();
    const std::string remoteDir = model_->currentPathRaw();
    if (!remoteKey.empty() && !remoteDir.empty()) {
        (void)profileStore_->setSetting(remoteKey, remoteDir, err);
    }
}

void MainWindow::restoreLocalFolder() {
    if (profileStore_ == nullptr || localPanel_ == nullptr) {
        return;
    }
    std::string err;
    const std::string savedLocal = profileStore_->getSetting("last_local_dir", err);
    if (!savedLocal.empty()) {
        const QString dirPath = QString::fromStdString(savedLocal);
        if (QDir(dirPath).exists()) {
            localPanel_->setCurrentPath(dirPath);
        }
    }
    const std::string savedTab = profileStore_->getSetting("last_left_tab", err);
    if (!savedTab.empty() && leftTabs_ != nullptr) {
        bool ok = false;
        const int idx = QString::fromStdString(savedTab).toInt(&ok);
        if (ok && idx >= 0 && idx < leftTabs_->count()) {
            leftTabs_->setCurrentIndex(idx);
        }
    }
    // 主题在构造期统一经 applyGlobalTheme(loadThemeSettings(...)) 恢复
}

std::string MainWindow::currentRemoteDirSettingKey() const {
    if (!activeProfileName_.isEmpty()) {
        return "last_remote_dir:profile:" + activeProfileName_.toStdString();
    }
    const ConnectParams& p = controller_->connectedParams();
    if (!p.sshAlias.empty()) {
        return "last_remote_dir:alias:" + p.sshAlias;
    }
    if (!p.host.empty()) {
        return "last_remote_dir:host:" + p.username + "@" + p.host + ":" + std::to_string(p.port);
    }
    return {};
}

std::string MainWindow::currentCredentialKey() const {
    if (!activeProfileName_.isEmpty()) {
        return activeProfileName_.toStdString();
    }
    const ConnectParams& p = controller_->connectedParams();
    if (!p.sshAlias.empty()) {
        return "alias:" + p.sshAlias;
    }
    if (!p.host.empty()) {
        return "host:" + p.username + "@" + p.host + ":" + std::to_string(p.port);
    }
    return {};
}

void MainWindow::loadJumpHopSecrets(ConnectParams& params) {
    if (params.proxyJump.empty()) {
        return;
    }
    std::vector<core::ssh::SshConfigHost> cfgHosts;
    const std::string cfgPath = core::ssh::defaultSshConfigPath();
    if (!cfgPath.empty()) {
        std::ifstream in(cfgPath, std::ios::binary);
        if (in) {
            cfgHosts = core::ssh::parseSshConfig(std::string(
                (std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>()));
        }
    }
    std::vector<core::ssh::JumpHopSpec> specs;
    std::string resolveErr;
    if (!core::ssh::resolveProxyJumpChain(cfgHosts, params.proxyJump, specs, resolveErr)) {
        return;
    }
    for (const auto& s : specs) {
        const int hopPort = (s.port > 0) ? s.port : 22;
        const std::string hopKey =
            "host:" + s.user + "@" + s.host + ":" + std::to_string(hopPort);
        std::string secret;
        std::string credErr;
        if (winCredStore_.readSecret(hopKey, secret, credErr) && !secret.empty()) {
            bool updated = false;
            for (auto& hs : params.hopSecrets) {
                if (hs.username == s.user && hs.host == s.host && hs.port == hopPort) {
                    hs.password = secret;
                    updated = true;
                    break;
                }
            }
            if (!updated) {
                params.hopSecrets.push_back(HopSecret{s.user, s.host, hopPort, secret});
            }
        }
    }
}

void MainWindow::onSftpReady() {
    if (leftTabs_ != nullptr && remotePanel_ != nullptr) {
        leftTabs_->setCurrentWidget(remotePanel_);
    }
    std::string savedRemote = lastKnownRemoteDir_;
    lastKnownRemoteDir_.clear();
    if (savedRemote.empty() && profileStore_ != nullptr) {
        const std::string key = currentRemoteDirSettingKey();
        if (!key.empty()) {
            std::string err;
            savedRemote = profileStore_->getSetting(key, err);
        }
    }
    // 优先恢复上次打开的远端目录；未记录或目录已失效则回退 canonicalize(".") / "/"
    controller_->postSftpTask<std::string>(
        [savedRemote](core::sftp::SftpClient& client, std::string& out) {
            std::string err;
            if (!savedRemote.empty()) {
                RemoteFileEntry st;
                if (client.stat(savedRemote, st, err) && st.isDirectory()) {
                    out = savedRemote;
                    return TaskStatus::success();
                }
            }
            out = client.canonicalizePath(".", err);
            if (out.empty()) {
                return TaskStatus::error(
                    0, err.empty() ? std::string("canonicalize failed") : err);
            }
            return TaskStatus::success();
        },
        [this](TaskStatus st, std::string path) {
            if (!st.ok()) {
                statusBar()->showMessage(
                    tr("获取初始目录失败：%1").arg(QString::fromStdString(st.message)));
            }
            navigateTo((st.ok() && !path.empty()) ? path : std::string("/"));
        });
}

void MainWindow::onSessionError(const QString& message) {
    // 若在自动重连中遭遇主机密钥变更/MITM 警告或用户取消，立即停止自动重连并弹窗提示
    if (autoReconnectingAttempt_) {
        const bool securityOrCancel =
            message.contains(QLatin1String("CHANGED"), Qt::CaseInsensitive) ||
            message.contains(QLatin1String("MITM"), Qt::CaseInsensitive) ||
            message.contains(QStringLiteral("主机密钥")) ||
            message.contains(QLatin1String("HostKey"), Qt::CaseInsensitive) ||
            message.contains(QStringLiteral("取消")) ||
            message.contains(QLatin1String("cancel"), Qt::CaseInsensitive);
        autoReconnectingAttempt_ = false;
        if (!securityOrCancel && autoReconnectEnabled_ && autoReconnectPending_) {
            spdlog::warn("[reconnect] 自动重连第 {} 次失败: {}", reconnectAttempts_,
                         message.toStdString());
            stateLabel_->setText(tr("自动重连失败（第 %1 次），%2 秒后重试")
                                     .arg(reconnectAttempts_)
                                     .arg(autoReconnectIntervalSec_));
            statusBar()->showMessage(
                tr("自动重连失败（%1），%2 秒后重试")
                    .arg(message)
                    .arg(autoReconnectIntervalSec_),
                5000);
            return;
        }
        autoReconnectPending_ = false;
        manualDisconnect_ = true;
    }
    // 双通道（T1.5 实机 Bug 修复）：日志留痕 + 模态弹窗明示——
    // Disconnected 分支会把状态栏覆盖为「未连接」，失败原因禁止仅写状态栏。
    spdlog::error("[ui] 连接/会话错误: {}", message.toStdString());
    QMessageBox::warning(this, tr("连接/会话错误"), message);
}

// ============================================================================
// T1.6 传输（上传/下载 + 传输队列面板 + 拖拽）
//
// 线程模型：任务经 SessionController::postTransferTask 入 **Normal 队列**
// （领导红线：传输期间 Control 操作可插队——传输循环块间 yieldToEventLoop）；
// body 在循环线程执行（SftpDataChannel + transfer 层每块短事务）；取消标志
// shared_ptr<atomic_bool>（面板取消按钮置位，块边界生效）；进度回调经
// ≥100ms 节流 + QueuedConnection 回投主线程更新面板。
// ============================================================================

namespace {

/// 远程路径 basename（'/' 分隔；无分隔符 → 整体）。
std::string remotePathToBasename(const std::string& path) {
    const std::size_t pos = path.find_last_of('/');
    return pos == std::string::npos ? path : path.substr(pos + 1);
}

int64_t steadyNowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

QString formatDirSummary(const core::sftp::TransferResult& r) {
    QString s = QObject::tr("（%1 文件，%2 目录").arg(r.filesDone).arg(r.dirsCreated);
    if (!r.skippedNames.empty()) {
        s += QObject::tr("，跳过 %1 软链").arg(r.skippedNames.size());
    }
    s += QObject::tr("，%1）").arg(RemoteFsModel::formatSize(r.bytesTransferred));
    return s;
}
} // namespace

void MainWindow::enqueueTransferJob(int jobId, std::function<void()> starter) {
    pendingTransfers_.push_back(PendingTransfer{jobId, std::move(starter)});
    pumpTransferQueue();
}

void MainWindow::pumpTransferQueue() {
    while (activeTransferCount_ < kMaxConcurrentTransfers && !pendingTransfers_.empty()) {
        if (!isConnected()) {
            break;
        }
        PendingTransfer next = std::move(pendingTransfers_.front());
        pendingTransfers_.pop_front();
        // 排队期间可能已被用户取消
        const auto cancelIt = transferCancelFlags_.find(next.jobId);
        if (cancelIt == transferCancelFlags_.end() ||
            (cancelIt->second != nullptr &&
             cancelIt->second->load(std::memory_order_acquire))) {
            transferPanel_->setJobState(next.jobId, TransferQueuePanel::JobState::Cancelled);
            transferCancelFlags_.erase(next.jobId);
            continue;
        }
        ++activeTransferCount_;
        next.start();
    }
}

void MainWindow::onTransferRetryRequested(int jobId) {
    if (!isConnected()) {
        statusBar()->showMessage(tr("重试需要先连接服务器"));
        return;
    }
    const auto it = transferSpecs_.find(jobId);
    if (it == transferSpecs_.end()) {
        return;
    }
    const TransferJobSpec spec = it->second;
    if (spec.isUpload) {
        if (spec.isDir) {
            startUploadDirectory(spec.localPath);
        } else {
            startUploadLocal(spec.localPath);
        }
    } else {
        if (spec.isDir) {
            startDownloadDirectory(spec.remotePath, spec.remoteName, spec.localPath);
        } else {
            startDownloadFile(spec.remotePath, spec.remoteName, spec.localPath,
                              spec.expectedBytes);
        }
    }
}

void MainWindow::onTransferJobRemoved(int jobId) {
    transferSpecs_.erase(jobId);
}

void MainWindow::actUploadFile() {
    if (!isConnected()) {
        return;
    }
    // 快捷键 Ctrl+U：若本地面板当前有选中项且焦点在本地面板，直接上传选中项；
    // 否则打开文件选择框。
    if (localPanel_ != nullptr && localPanel_->isAncestorOf(QApplication::focusWidget())) {
        const QStringList selected = localPanel_->selectedPaths();
        if (!selected.isEmpty()) {
            handleLocalUploadRequested(selected);
            return;
        }
    }
    const QString path = QFileDialog::getOpenFileName(
        this, tr("上传文件"), localPanel_ ? localPanel_->currentPath() : QString(),
        tr("所有文件 (*)"));
    if (path.isEmpty()) {
        return;
    }
    startUploadLocal(path);
}

void MainWindow::runScpJob(int jobId, bool isUpload, bool isDirectory,
                           const QString& localPath, const std::string& remotePath,
                           const QString& displayLabel, std::uint64_t expectedBytes,
                           const std::shared_ptr<std::atomic_bool>& cancel) {
    enqueueTransferJob(
        jobId, [this, jobId, isUpload, isDirectory, localPath, remotePath, displayLabel,
                expectedBytes, cancel] {
            if (cancel->load(std::memory_order_acquire)) {
                transferPanel_->setJobState(jobId, TransferQueuePanel::JobState::Cancelled);
                transferCancelFlags_.erase(jobId);
                activeTransferCount_ = std::max(0, activeTransferCount_ - 1);
                pumpTransferQueue();
                return;
            }
            const int64_t startedMs = steadyNowMs();
            const ConnectParams params = controller_->connectedParams();
            const QString remotePathQ = QString::fromStdString(remotePath);
            // 立即将队列状态从「排队中」切换为「传输中 SCP」（避免 scp 运行期间始终显示排队）
            transferPanel_->setJobState(jobId, TransferQueuePanel::JobState::Running,
                                        QStringLiteral("SCP"));
            spdlog::info("[ui] SCP 传输开始: job={} dir={} isDir={} file={}",
                         jobId, isUpload ? "upload" : "download", isDirectory,
                         displayLabel.toStdString());
            QProcess* proc = startScpTransfer(
                this, params, isUpload, isDirectory, localPath, remotePathQ,
                [this, jobId, isUpload, displayLabel, expectedBytes, cancel, startedMs](
                    bool ok, int exitCode, const QString& errText) {
                    activeScpProcesses_.erase(jobId);
                    const int64_t elapsedMs = steadyNowMs() - startedMs;
                    TransferQueuePanel::JobState state;
                    QString detail;
                    if (cancel->load(std::memory_order_acquire)) {
                        state = TransferQueuePanel::JobState::Cancelled;
                    } else if (ok) {
                        state = TransferQueuePanel::JobState::Done;
                        if (expectedBytes > 0) {
                            transferPanel_->updateProgress(jobId, expectedBytes);
                        }
                        detail = QStringLiteral("SCP");
                    } else {
                        state = TransferQueuePanel::JobState::Failed;
                        detail = errText;
                    }
                    transferPanel_->setJobState(jobId, state, detail);
                    transferCancelFlags_.erase(jobId);
                    activeTransferCount_ = std::max(0, activeTransferCount_ - 1);
                    if (state == TransferQueuePanel::JobState::Done) {
                        spdlog::info("[ui] SCP 传输完成: job={} dir={} file={} elapsed={}ms",
                                     jobId, isUpload ? "upload" : "download",
                                     displayLabel.toStdString(), elapsedMs);
                        statusBar()->showMessage(
                            tr("%1完成（SCP）：%2").arg(isUpload ? tr("上传") : tr("下载"),
                                                        displayLabel));
                        if (isUpload) {
                            refreshCurrent();
                        } else if (localPanel_ != nullptr) {
                            localPanel_->refresh();
                        }
                    } else if (state == TransferQueuePanel::JobState::Cancelled) {
                        spdlog::info("[ui] SCP 传输已取消: job={} file={} elapsed={}ms",
                                     jobId, displayLabel.toStdString(), elapsedMs);
                    } else if (state == TransferQueuePanel::JobState::Failed) {
                        spdlog::error("[ui] SCP 传输失败: job={} file={} exit={} elapsed={}ms — {}",
                                      jobId, displayLabel.toStdString(), exitCode, elapsedMs,
                                      errText.toStdString());
                    }
                    pumpTransferQueue();
                });
            if (proc != nullptr) {
                activeScpProcesses_[jobId] = proc;
                // 单文件 SCP 下载：定时轮询本地文件增长量以实时更新字节数与进度条
                if (!isUpload && !isDirectory) {
                    auto* pollTimer = new QTimer(proc);
                    pollTimer->setInterval(250);
                    connect(pollTimer, &QTimer::timeout, proc,
                            [this, jobId, localPath, expectedBytes, cancel] {
                                if (cancel->load(std::memory_order_acquire) ||
                                    activeScpProcesses_.find(jobId) == activeScpProcesses_.end()) {
                                    return;
                                }
                                const QFileInfo fi(localPath);
                                if (!fi.exists()) {
                                    return;
                                }
                                std::uint64_t bytes =
                                    static_cast<std::uint64_t>(std::max<qint64>(0, fi.size()));
                                if (expectedBytes > 0) {
                                    bytes = std::min(bytes, expectedBytes);
                                }
                                if (bytes > 0) {
                                    transferPanel_->updateProgress(jobId, bytes);
                                }
                            });
                    pollTimer->start();
                }
            }
        });
}

void MainWindow::startUploadLocal(const QString& localPath) {
    if (!isConnected()) {
        return;
    }
    const QFileInfo fi(localPath);
    if (!fi.exists() || !fi.isFile()) {
        statusBar()->showMessage(tr("上传目标不存在或不是文件：%1").arg(localPath));
        return;
    }
    const std::string remoteTarget =
        core::sftp::joinRemotePath(model_->currentPathRaw(), fi.fileName().toStdString());

    const int jobId =
        transferPanel_->addJob(fi.fileName(), TransferQueuePanel::Direction::Upload, fi.size());
    auto cancel = std::make_shared<std::atomic_bool>(false);
    transferCancelFlags_[jobId] = cancel;
    transferSpecs_[jobId] = TransferJobSpec{
        true, false, remoteTarget, fi.fileName(), localPath,
        static_cast<std::uint64_t>(std::max<qint64>(0, fi.size()))};

    if (loadTransferMode(profileStore_.get()) == TransferMode::Scp) {
        runScpJob(jobId, true, false, localPath, remoteTarget, fi.fileName(),
                  static_cast<std::uint64_t>(std::max<qint64>(0, fi.size())), cancel);
        return;
    }

    auto lastPostMs = std::make_shared<std::atomic<int64_t>>(0);
    auto progressFn = [this, jobId, lastPostMs](std::uint64_t transferred, std::uint64_t) {
        const int64_t now = steadyNowMs();
        if (now - lastPostMs->load(std::memory_order_relaxed) < 100) {
            return;  // 节流：≥100ms 一次（大文件高频回调不压垮主线程）
        }
        lastPostMs->store(now, std::memory_order_relaxed);
        QMetaObject::invokeMethod(
            this, [this, jobId, transferred] { transferPanel_->updateProgress(jobId, transferred); },
            Qt::QueuedConnection);
    };

    const std::string localPathStr = localPath.toStdString();
    enqueueTransferJob(jobId, [this, jobId, cancel, localPathStr, remoteTarget, progressFn] {
        controller_->postTransferTask(
            [cancel, localPathStr, remoteTarget, progressFn](
                core::sftp::SftpClient& client,
                core::ssh::SessionContext& ctx) -> TaskStatus {
                core::sftp::SftpAioChannel aio(client);
                core::sftp::SftpDataChannel fallback(client);
                core::sftp::PipelineOptions opts;
                opts.cancel = cancel.get();
                opts.onProgress = progressFn;
                const core::sftp::TransferResult r = core::sftp::pipelineUploadFile(
                    ctx, aio, &fallback, localPathStr, remoteTarget, opts);
                if (r.cancelled) {
                    return TaskStatus::cancelled();
                }
                if (!r.ok) {
                    return TaskStatus::error(0, r.errorText);
                }
                return TaskStatus::success();
            },
            [this, jobId, remoteTarget](TaskStatus st) {
                TransferQueuePanel::JobState state;
                QString detail;
                if (st.ok()) {
                    state = TransferQueuePanel::JobState::Done;
                } else if (st.code == TaskStatus::Code::Cancelled) {
                    state = TransferQueuePanel::JobState::Cancelled;
                } else {
                    state = TransferQueuePanel::JobState::Failed;
                    detail = QString::fromStdString(st.message);
                }
                transferPanel_->setJobState(jobId, state, detail);
                transferCancelFlags_.erase(jobId);
                activeTransferCount_ = std::max(0, activeTransferCount_ - 1);
                if (st.ok()) {
                    statusBar()->showMessage(
                        tr("上传完成：%1").arg(QString::fromStdString(remoteTarget)));
                    refreshCurrent();  // 传输完成自动刷新当前远程目录
                } else if (state == TransferQueuePanel::JobState::Failed) {
                    spdlog::error("[ui] 上传失败: {} — {}", remoteTarget, st.message);
                }
                pumpTransferQueue();
            });
    });
}

void MainWindow::startUploadDirectory(const QString& localPath) {
    if (!isConnected()) {
        return;
    }
    const QFileInfo fi(localPath);
    if (!fi.exists() || !fi.isDir()) {
        statusBar()->showMessage(tr("上传目标不存在或不是目录：%1").arg(localPath));
        return;
    }
    const std::string remoteTarget =
        core::sftp::joinRemotePath(model_->currentPathRaw(), fi.fileName().toStdString());

    const int jobId = transferPanel_->addJob(fi.fileName() + tr("（目录）"),
                                             TransferQueuePanel::Direction::Upload,
                                             0);  // 总量未知
    auto cancel = std::make_shared<std::atomic_bool>(false);
    transferCancelFlags_[jobId] = cancel;
    transferSpecs_[jobId] =
        TransferJobSpec{true, true, remoteTarget, fi.fileName(), localPath, 0};

    if (loadTransferMode(profileStore_.get()) == TransferMode::Scp) {
        // scp -r <localDir> <host>:<remoteParent> 无论目标子目录是否已存在都不会双层嵌套
        runScpJob(jobId, true, true, localPath, model_->currentPathRaw(), fi.fileName(), 0,
                  cancel);
        return;
    }

    auto lastPostMs = std::make_shared<std::atomic<int64_t>>(0);
    auto progressFn = [this, jobId, lastPostMs](std::uint64_t transferred, std::uint64_t) {
        const int64_t now = steadyNowMs();
        if (now - lastPostMs->load(std::memory_order_relaxed) < 250) {
            return;
        }
        lastPostMs->store(now, std::memory_order_relaxed);
        QMetaObject::invokeMethod(
            this, [this, jobId, transferred] { transferPanel_->updateProgress(jobId, transferred); },
            Qt::QueuedConnection);
    };

    const std::string localPathStr = localPath.toStdString();
    auto summaryHolder = std::make_shared<QString>();
    enqueueTransferJob(
        jobId, [this, jobId, cancel, localPathStr, remoteTarget, progressFn, summaryHolder] {
            controller_->postTransferTask(
                [cancel, localPathStr, remoteTarget, progressFn, summaryHolder](
                    core::sftp::SftpClient& client,
                    core::ssh::SessionContext& ctx) -> TaskStatus {
                    core::sftp::SftpAioChannel aio(client);
                    core::sftp::SftpDataChannel fallback(client);
                    core::sftp::PipelineOptions opts;
                    opts.cancel = cancel.get();
                    opts.onProgress = progressFn;
                    core::sftp::DirectoryTransferOps ops;
                    ops.makeRemoteDir = [&client](const std::string& p, std::string& e) {
                        return client.mkdirAll(p, 0755u, e);
                    };
                    const core::sftp::TransferResult r = core::sftp::pipelineUploadDirectory(
                        ctx, aio, &fallback, ops, localPathStr, remoteTarget, opts);
                    *summaryHolder = formatDirSummary(r);
                    if (!r.skippedNames.empty()) {
                        spdlog::info("[ui] 目录上传跳过 {} 个软链接/特殊条目（红线：不跟随）",
                                     r.skippedNames.size());
                    }
                    if (r.cancelled) {
                        return TaskStatus::cancelled();
                    }
                    if (!r.ok) {
                        return TaskStatus::error(0, r.errorText);
                    }
                    spdlog::info("[ui] 目录上传完成: {}（{} 文件，{} 目录，{} 字节）",
                                 remoteTarget, r.filesDone, r.dirsCreated, r.bytesTransferred);
                    return TaskStatus::success();
                },
                [this, jobId, remoteTarget, summaryHolder](TaskStatus st) {
                    TransferQueuePanel::JobState state;
                    QString detail;
                    if (st.ok()) {
                        state = TransferQueuePanel::JobState::Done;
                        detail = *summaryHolder;
                    } else if (st.code == TaskStatus::Code::Cancelled) {
                        state = TransferQueuePanel::JobState::Cancelled;
                    } else {
                        state = TransferQueuePanel::JobState::Failed;
                        detail = QString::fromStdString(st.message);
                    }
                    transferPanel_->setJobState(jobId, state, detail);
                    transferCancelFlags_.erase(jobId);
                    activeTransferCount_ = std::max(0, activeTransferCount_ - 1);
                    if (st.ok()) {
                        statusBar()->showMessage(
                            tr("目录上传完成：%1 %2")
                                .arg(QString::fromStdString(remoteTarget), *summaryHolder));
                        refreshCurrent();
                    } else if (state == TransferQueuePanel::JobState::Failed) {
                        spdlog::error("[ui] 目录上传失败: {} — {}", remoteTarget, st.message);
                    }
                    pumpTransferQueue();
                });
        });
}

QString MainWindow::defaultDownloadDir() const {
    if (!lastDownloadDir_.isEmpty() && QDir(lastDownloadDir_).exists()) {
        return QDir::toNativeSeparators(lastDownloadDir_);
    }
    const QStandardPaths::StandardLocation candidates[] = {
        QStandardPaths::DownloadLocation,
        QStandardPaths::DesktopLocation,
        QStandardPaths::DocumentsLocation,
        QStandardPaths::HomeLocation,
    };
    for (const auto loc : candidates) {
        const QString dir = QStandardPaths::writableLocation(loc);
        if (!dir.isEmpty() && QDir(dir).exists()) {
            return QDir::toNativeSeparators(dir);
        }
    }
    return QDir::toNativeSeparators(QDir::homePath());
}

namespace {

/// 统一配置 Qt 自绘下载对话框（DontUseNativeDialog 避开 Windows 壳层
/// IFileSaveDialog E_ACCESSDENIED），并在左侧快捷栏前置桌面/下载/文档/主目录。
void configureDownloadDialog(QFileDialog& dlg, const QString& initialDir) {
    dlg.setOption(QFileDialog::DontUseNativeDialog, true);
    if (!initialDir.isEmpty() && QDir(initialDir).exists()) {
        dlg.setDirectory(initialDir);
    }

    QList<QUrl> sidebar = dlg.sidebarUrls();
    auto prependUniqueDir = [&sidebar](const QString& path) {
        if (path.isEmpty() || !QDir(path).exists()) {
            return;
        }
        const QUrl url = QUrl::fromLocalFile(QDir::cleanPath(path));
        if (!sidebar.contains(url)) {
            sidebar.prepend(url);
        }
    };
    // 反向前置，最终顺序：主目录 / 文档 / 桌面 / 下载（随后保留 Qt 原有条目）
    const QString home = QStandardPaths::writableLocation(QStandardPaths::HomeLocation);
    const QString docs = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    const QString desktop = QStandardPaths::writableLocation(QStandardPaths::DesktopLocation);
    const QString downloads = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    prependUniqueDir(downloads);
    prependUniqueDir(desktop);
    prependUniqueDir(docs);
    prependUniqueDir(home);
    dlg.setSidebarUrls(sidebar);
}

} // namespace

void MainWindow::actDownloadSelected() {
    if (!isConnected()) {
        return;
    }
    const QModelIndex idx = firstSelectedIndex();
    if (!idx.isValid()) {
        return;
    }
    const QByteArray raw = idx.data(RemoteFsModel::RawNameRole).toByteArray();
    if (raw.isEmpty() || raw == QByteArrayLiteral("..")) {
        return;
    }
    const bool isDir = idx.data(RemoteFsModel::IsDirRole).toBool() ||
                       idx.data(RemoteFsModel::LinkTargetIsDirRole).toBool();
    const std::string remotePath = model_->joinCurrentPath(raw.toStdString());
    const QString remoteName = QString::fromStdString(raw.toStdString());  // 展示名（有损）
    const QString initialDir = defaultDownloadDir();
    if (isDir) {
        // 实机 IFileSaveDialog E_ACCESSDENIED 修复：DontUseNativeDialog 用 Qt 内置
        // 对话框（避开 Windows 壳层跨进程 COM 拦截）；补齐桌面/下载/文档快捷入口。
        QFileDialog dlg(this, tr("选择下载目标文件夹"), initialDir);
        dlg.setFileMode(QFileDialog::Directory);
        dlg.setOption(QFileDialog::ShowDirsOnly, true);
        configureDownloadDialog(dlg, initialDir);
        if (dlg.exec() != QDialog::Accepted) {
            return;
        }
        const QStringList selected = dlg.selectedFiles();
        if (selected.isEmpty() || selected.front().isEmpty()) {
            return;
        }
        const QString localDir = selected.front();
        lastDownloadDir_ = localDir;
        startDownloadDirectory(remotePath, remoteName, localDir);
    } else {
        QFileDialog dlg(this, tr("保存文件"), initialDir);
        dlg.setAcceptMode(QFileDialog::AcceptSave);
        dlg.setFileMode(QFileDialog::AnyFile);
        configureDownloadDialog(dlg, initialDir);
        dlg.selectFile(remoteName);
        if (dlg.exec() != QDialog::Accepted) {
            return;
        }
        const QStringList selected = dlg.selectedFiles();
        if (selected.isEmpty() || selected.front().isEmpty()) {
            return;
        }
        const QString localPath = selected.front();
        lastDownloadDir_ = QFileInfo(localPath).absolutePath();
        const std::uint64_t expectedBytes =
            idx.data(RemoteFsModel::SizeBytesRole).toULongLong();
        startDownloadFile(remotePath, remoteName, localPath, expectedBytes);
    }
}

void MainWindow::startDownloadFile(const std::string& remotePath, const QString& remoteName,
                                   const QString& localPath, std::uint64_t expectedBytes) {
    if (!isConnected()) {
        return;
    }
    const int jobId = transferPanel_->addJob(remoteName, TransferQueuePanel::Direction::Download,
                                             expectedBytes);
    auto cancel = std::make_shared<std::atomic_bool>(false);
    transferCancelFlags_[jobId] = cancel;
    transferSpecs_[jobId] =
        TransferJobSpec{false, false, remotePath, remoteName, localPath, expectedBytes};

    if (loadTransferMode(profileStore_.get()) == TransferMode::Scp) {
        runScpJob(jobId, false, false, localPath, remotePath, remoteName, expectedBytes, cancel);
        return;
    }

    auto lastPostMs = std::make_shared<std::atomic<int64_t>>(0);
    auto progressFn = [this, jobId, lastPostMs](std::uint64_t transferred, std::uint64_t) {
        const int64_t now = steadyNowMs();
        if (now - lastPostMs->load(std::memory_order_relaxed) < 100) {
            return;
        }
        lastPostMs->store(now, std::memory_order_relaxed);
        QMetaObject::invokeMethod(
            this, [this, jobId, transferred] { transferPanel_->updateProgress(jobId, transferred); },
            Qt::QueuedConnection);
    };

    const std::string localPathStr = localPath.toStdString();
    enqueueTransferJob(jobId, [this, jobId, cancel, remotePath, localPathStr, remoteName,
                               progressFn] {
        controller_->postTransferTask(
            [cancel, remotePath, localPathStr, progressFn](
                core::sftp::SftpClient& client,
                core::ssh::SessionContext& ctx) -> TaskStatus {
                core::sftp::SftpAioChannel aio(client);
                core::sftp::SftpDataChannel fallback(client);
                core::sftp::PipelineOptions opts;
                opts.cancel = cancel.get();
                opts.onProgress = progressFn;
                const core::sftp::TransferResult r = core::sftp::pipelineDownloadFile(
                    ctx, aio, &fallback, remotePath, localPathStr, opts);
                if (r.cancelled) {
                    return TaskStatus::cancelled();
                }
                if (!r.ok) {
                    return TaskStatus::error(0, r.errorText);
                }
                return TaskStatus::success();
            },
            [this, jobId, remoteName](TaskStatus st) {
                TransferQueuePanel::JobState state;
                QString detail;
                if (st.ok()) {
                    state = TransferQueuePanel::JobState::Done;
                } else if (st.code == TaskStatus::Code::Cancelled) {
                    state = TransferQueuePanel::JobState::Cancelled;
                } else {
                    state = TransferQueuePanel::JobState::Failed;
                    detail = QString::fromStdString(st.message);
                }
                transferPanel_->setJobState(jobId, state, detail);
                transferCancelFlags_.erase(jobId);
                activeTransferCount_ = std::max(0, activeTransferCount_ - 1);
                if (st.ok()) {
                    statusBar()->showMessage(tr("下载完成：%1").arg(remoteName));
                    if (localPanel_ != nullptr) {
                        localPanel_->refresh();
                    }
                } else if (state == TransferQueuePanel::JobState::Failed) {
                    spdlog::error("[ui] 下载失败: {} — {}", remoteName.toStdString(), st.message);
                }
                pumpTransferQueue();
            });
    });
}

void MainWindow::startDownloadDirectory(const std::string& remotePath, const QString& remoteName,
                                        const QString& localDir) {
    if (!isConnected()) {
        return;
    }
    const int jobId = transferPanel_->addJob(remoteName + tr("（目录）"),
                                             TransferQueuePanel::Direction::Download, 0);
    auto cancel = std::make_shared<std::atomic_bool>(false);
    transferCancelFlags_[jobId] = cancel;
    transferSpecs_[jobId] =
        TransferJobSpec{false, true, remotePath, remoteName, localDir, 0};

    if (loadTransferMode(profileStore_.get()) == TransferMode::Scp) {
        runScpJob(jobId, false, true, localDir, remotePath, remoteName, 0, cancel);
        return;
    }

    auto lastPostMs = std::make_shared<std::atomic<int64_t>>(0);
    auto progressFn = [this, jobId, lastPostMs](std::uint64_t transferred, std::uint64_t) {
        const int64_t now = steadyNowMs();
        if (now - lastPostMs->load(std::memory_order_relaxed) < 250) {
            return;
        }
        lastPostMs->store(now, std::memory_order_relaxed);
        QMetaObject::invokeMethod(
            this, [this, jobId, transferred] { transferPanel_->updateProgress(jobId, transferred); },
            Qt::QueuedConnection);
    };

    std::string localRoot = localDir.toStdString();
    if (!localRoot.empty() && localRoot.back() != '/' && localRoot.back() != '\\') {
        localRoot += '/';
    }
    localRoot += remotePathToBasename(remotePath);
    auto summaryHolder = std::make_shared<QString>();
    enqueueTransferJob(
        jobId, [this, jobId, cancel, remotePath, localRoot, remoteName, progressFn,
                summaryHolder] {
            controller_->postTransferTask(
                [cancel, remotePath, localRoot, progressFn, summaryHolder](
                    core::sftp::SftpClient& client,
                    core::ssh::SessionContext& ctx) -> TaskStatus {
                    core::sftp::SftpAioChannel aio(client);
                    core::sftp::SftpDataChannel fallback(client);
                    core::sftp::PipelineOptions opts;
                    opts.cancel = cancel.get();
                    opts.onProgress = progressFn;
                    core::sftp::DirectoryTransferOps ops;
                    ops.listDir = [&client](const std::string& p, std::string& e) {
                        return client.listDir(p, e);
                    };
                    const core::sftp::TransferResult r = core::sftp::pipelineDownloadDirectory(
                        ctx, aio, &fallback, ops, remotePath, localRoot, opts);
                    *summaryHolder = formatDirSummary(r);
                    if (!r.skippedNames.empty()) {
                        spdlog::info("[ui] 目录下载跳过 {} 个软链接条目（红线：不跟随）",
                                     r.skippedNames.size());
                    }
                    if (r.cancelled) {
                        return TaskStatus::cancelled();
                    }
                    if (!r.ok) {
                        return TaskStatus::error(0, r.errorText);
                    }
                    spdlog::info("[ui] 目录下载完成: {} → {}（{} 文件，{} 目录，{} 字节）",
                                 remotePath, localRoot, r.filesDone, r.dirsCreated,
                                 r.bytesTransferred);
                    return TaskStatus::success();
                },
                [this, jobId, remoteName, summaryHolder](TaskStatus st) {
                    TransferQueuePanel::JobState state;
                    QString detail;
                    if (st.ok()) {
                        state = TransferQueuePanel::JobState::Done;
                        detail = *summaryHolder;
                    } else if (st.code == TaskStatus::Code::Cancelled) {
                        state = TransferQueuePanel::JobState::Cancelled;
                    } else {
                        state = TransferQueuePanel::JobState::Failed;
                        detail = QString::fromStdString(st.message);
                    }
                    transferPanel_->setJobState(jobId, state, detail);
                    transferCancelFlags_.erase(jobId);
                    activeTransferCount_ = std::max(0, activeTransferCount_ - 1);
                    if (st.ok()) {
                        statusBar()->showMessage(
                            tr("目录下载完成：%1 %2").arg(remoteName, *summaryHolder));
                        if (localPanel_ != nullptr) {
                            localPanel_->refresh();
                        }
                    } else if (state == TransferQueuePanel::JobState::Failed) {
                        spdlog::error("[ui] 目录下载失败: {} — {}", remoteName.toStdString(),
                                      st.message);
                    }
                    pumpTransferQueue();
                });
        });
}

void MainWindow::actDownloadSelectedToLocalPanel() {
    if (!isConnected() || localPanel_ == nullptr) {
        return;
    }
    const QString targetDir = localPanel_->currentPath();
    if (targetDir.isEmpty() || !QDir(targetDir).exists()) {
        actDownloadSelected();
        return;
    }
    const std::vector<QModelIndex> items = selectedActionableIndices();
    if (items.empty()) {
        return;
    }
    for (const QModelIndex& idx : items) {
        const QByteArray raw = idx.data(RemoteFsModel::RawNameRole).toByteArray();
        if (raw.isEmpty() || raw == QByteArrayLiteral("..")) {
            continue;
        }
        const bool isDir = idx.data(RemoteFsModel::IsDirRole).toBool() ||
                           idx.data(RemoteFsModel::LinkTargetIsDirRole).toBool();
        const std::string remotePath = model_->joinCurrentPath(raw.toStdString());
        const QString remoteName = QString::fromStdString(raw.toStdString());
        if (isDir) {
            startDownloadDirectory(remotePath, remoteName, targetDir);
        } else {
            const std::uint64_t expectedBytes =
                idx.data(RemoteFsModel::SizeBytesRole).toULongLong();
            const QString localPath = QDir(targetDir).filePath(remoteName);
            startDownloadFile(remotePath, remoteName, localPath, expectedBytes);
        }
    }
}

void MainWindow::handleLocalUploadRequested(const QStringList& localPaths) {
    if (!isConnected()) {
        statusBar()->showMessage(tr("上传需要先连接服务器"));
        return;
    }
    for (const QString& path : localPaths) {
        const QFileInfo fi(path);
        if (fi.isDir()) {
            startUploadDirectory(path);
        } else if (fi.isFile()) {
            startUploadLocal(path);
        }
    }
}

QByteArray MainWindow::buildSelectedRemoteDragPayload() const {
    const std::vector<QModelIndex> items = selectedActionableIndices();
    if (items.empty()) {
        return {};
    }
    QJsonArray arr;
    for (const QModelIndex& idx : items) {
        const QByteArray raw = idx.data(RemoteFsModel::RawNameRole).toByteArray();
        if (raw.isEmpty() || raw == QByteArrayLiteral("..")) {
            continue;
        }
        const std::string remotePath = model_->joinCurrentPath(raw.toStdString());
        const bool isDir = idx.data(RemoteFsModel::IsDirRole).toBool() ||
                           idx.data(RemoteFsModel::LinkTargetIsDirRole).toBool();
        const qint64 sizeBytes = idx.data(RemoteFsModel::SizeBytesRole).toLongLong();
        QJsonObject obj;
        obj.insert(QStringLiteral("rawNameB64"), QString::fromLatin1(raw.toBase64()));
        obj.insert(QStringLiteral("remotePathB64"),
                   QString::fromLatin1(QByteArray::fromStdString(remotePath).toBase64()));
        obj.insert(QStringLiteral("isDir"), isDir);
        obj.insert(QStringLiteral("sizeBytes"), sizeBytes);
        arr.append(obj);
    }
    return QJsonDocument(arr).toJson(QJsonDocument::Compact);
}

void MainWindow::handleRemoteItemsDropped(const QByteArray& mimePayload,
                                          const QString& targetLocalDir) {
    if (!isConnected()) {
        statusBar()->showMessage(tr("拖拽下载需要先连接服务器"));
        return;
    }
    if (targetLocalDir.isEmpty() || !QDir(targetLocalDir).exists()) {
        return;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(mimePayload);
    if (!doc.isArray()) {
        return;
    }
    for (const QJsonValue& val : doc.array()) {
        if (!val.isObject()) {
            continue;
        }
        const QJsonObject obj = val.toObject();
        const QByteArray raw =
            QByteArray::fromBase64(obj.value(QStringLiteral("rawNameB64")).toString().toLatin1());
        const QByteArray remotePathBytes = QByteArray::fromBase64(
            obj.value(QStringLiteral("remotePathB64")).toString().toLatin1());
        if (raw.isEmpty() || remotePathBytes.isEmpty()) {
            continue;
        }
        const std::string remotePath = remotePathBytes.toStdString();
        const QString remoteName = QString::fromUtf8(raw);
        const bool isDir = obj.value(QStringLiteral("isDir")).toBool();
        if (isDir) {
            startDownloadDirectory(remotePath, remoteName, targetLocalDir);
        } else {
            const std::uint64_t expectedBytes = static_cast<std::uint64_t>(
                std::max<qint64>(0, obj.value(QStringLiteral("sizeBytes")).toInteger()));
            const QString localPath = QDir(targetLocalDir).filePath(remoteName);
            startDownloadFile(remotePath, remoteName, localPath, expectedBytes);
        }
    }
}

void MainWindow::addRemoteBookmark() {
    if (profileStore_ == nullptr) {
        return;
    }
    std::string targetPath = model_->currentPathRaw();
    const QModelIndex first = firstSelectedIndex();
    if (first.isValid()) {
        const QByteArray raw = first.data(RemoteFsModel::RawNameRole).toByteArray();
        const bool isDir = first.data(RemoteFsModel::IsDirRole).toBool() ||
                           first.data(RemoteFsModel::LinkTargetIsDirRole).toBool();
        if (isDir && !raw.isEmpty() && raw != QByteArrayLiteral("..")) {
            targetPath = model_->joinCurrentPath(raw.toStdString());
        }
    }
    if (targetPath.empty()) {
        statusBar()->showMessage(tr("当前无有效远程目录可加入书签"));
        return;
    }
    const QString defaultLabel = QString::fromStdString(targetPath);
    bool ok = false;
    const QString label = QInputDialog::getText(
        this, tr("加入常用书签"), tr("书签名称（%1）:").arg(defaultLabel),
        QLineEdit::Normal, defaultLabel, &ok);
    if (!ok) {
        return;
    }
    core::profile::RemoteBookmark bm;
    bm.profileName = activeProfileName_.toStdString();
    bm.label = label.trimmed().isEmpty() ? targetPath : label.trimmed().toStdString();
    bm.remotePath = targetPath;
    std::string err;
    const auto r = profileStore_->addBookmark(bm, err);
    if (!r.ok) {
        QMessageBox::warning(this, tr("常用书签"),
                             tr("保存书签失败：%1").arg(QString::fromStdString(err)));
        return;
    }
    siteSidebar_->reload();
    statusBar()->showMessage(tr("已加入书签：%1").arg(QString::fromStdString(bm.label)));
}

void MainWindow::navigateToBookmarkPath(const QString& remotePath) {
    if (!isConnected()) {
        statusBar()->showMessage(tr("请先连接服务器后再跳转书签"));
        return;
    }
    navigateTo(remotePath.toStdString());
}

void MainWindow::toggleSiteSidebar(bool visible) {
    if (leftTabs_ == nullptr) {
        return;
    }
    sidebarTargetVisible_ = visible;

    if (sidebarAnim_ != nullptr) {
        sidebarAnim_->stop();
        sidebarAnim_->deleteLater();
        sidebarAnim_ = nullptr;
    }

    // 离屏测试模式直接切换，确保断言立即可见
    if (QApplication::platformName() == QLatin1String("offscreen")) {
        leftTabs_->setMinimumWidth(visible ? 260 : 0);
        leftTabs_->setMaximumWidth(QWIDGETSIZE_MAX);
        leftTabs_->setVisible(visible);
        return;
    }

    const int currentW = leftTabs_->isVisible() ? leftTabs_->width() : 0;
    if (visible) {
        const int targetW = std::max(260, lastLeftWidth_);
        leftTabs_->setMinimumWidth(0);
        leftTabs_->setMaximumWidth(currentW);
        leftTabs_->setVisible(true);

        auto* anim = new QPropertyAnimation(leftTabs_, "maximumWidth", this);
        anim->setDuration(220);
        anim->setStartValue(currentW);
        anim->setEndValue(targetW);
        anim->setEasingCurve(QEasingCurve::OutCubic);
        connect(anim, &QPropertyAnimation::finished, this, [this, targetW] {
            sidebarAnim_ = nullptr;
            if (sidebarTargetVisible_ && leftTabs_ != nullptr) {
                leftTabs_->setMinimumWidth(260);
                leftTabs_->setMaximumWidth(QWIDGETSIZE_MAX);
                if (mainSplitter_ != nullptr) {
                    const int total = mainSplitter_->width();
                    mainSplitter_->setSizes({targetW, std::max(200, total - targetW)});
                }
            }
        });
        sidebarAnim_ = anim;
        anim->start(QAbstractAnimation::DeleteWhenStopped);
    } else {
        if (currentW > 120) {
            lastLeftWidth_ = currentW;
        }
        leftTabs_->setMinimumWidth(0);
        leftTabs_->setMaximumWidth(currentW);

        auto* anim = new QPropertyAnimation(leftTabs_, "maximumWidth", this);
        anim->setDuration(200);
        anim->setStartValue(currentW);
        anim->setEndValue(0);
        anim->setEasingCurve(QEasingCurve::OutCubic);
        connect(anim, &QPropertyAnimation::finished, this, [this] {
            sidebarAnim_ = nullptr;
            if (!sidebarTargetVisible_ && leftTabs_ != nullptr) {
                leftTabs_->setVisible(false);
                leftTabs_->setMaximumWidth(QWIDGETSIZE_MAX);
                leftTabs_->setMinimumWidth(260);
            }
        });
        sidebarAnim_ = anim;
        anim->start(QAbstractAnimation::DeleteWhenStopped);
    }
}

void MainWindow::closeEvent(QCloseEvent* event) {
    if (previewPanel_ != nullptr && !previewPanel_->confirmDiscardAllIfDirty(this)) {
        event->ignore();
        return;
    }
    manualDisconnect_ = true;
    autoReconnectPending_ = false;
    autoReconnectingAttempt_ = false;
    if (reconnectTimer_ != nullptr) {
        reconnectTimer_->stop();
    }
    saveWorkspaceFolders();
    if (tunnelManager_ != nullptr) {
        tunnelManager_->stopAll();
    }
    QMainWindow::closeEvent(event);
}

void MainWindow::handleDroppedUrls(const QList<QUrl>& urls) {
    if (!isConnected()) {
        statusBar()->showMessage(tr("拖拽上传需要先连接服务器"));
        return;
    }
    for (const QUrl& url : urls) {
        const QString path = url.toLocalFile();
        if (path.isEmpty()) {
            continue;  // 非本地文件 URL：忽略
        }
        const QFileInfo fi(path);
        if (fi.isDir()) {
            startUploadDirectory(path);
        } else if (fi.isFile()) {
            startUploadLocal(path);
        } else {
            spdlog::warn("[ui] 拖拽忽略（非常规文件）: {}", path.toStdString());
        }
    }
}

void MainWindow::onTransferCancelRequested(int jobId) {
    const auto it = transferCancelFlags_.find(jobId);
    if (it != transferCancelFlags_.end() && it->second != nullptr) {
        it->second->store(true, std::memory_order_release);  // 块边界生效
    }
    const auto pit = activeScpProcesses_.find(jobId);
    if (pit != activeScpProcesses_.end() && pit->second) {
        pit->second->kill();
    }
}

void MainWindow::showViewContextMenu(const QPoint& pos) {
    // 实机缺陷修复：右键弹出前先命中判定——命中未选中的有效（非 ".."）条目时
    // 单选它（WinSCP 惯例；右键已选中条目保持现选区以支持多选操作），随后刷新
    // 一次动作启用态（菜单项 enabled 跟随 QAction；「下载到本地」本就在菜单中，
    // 此前因选区不刷新恒灰显——观感缺失）。
    const QModelIndex hit = view_->indexAt(pos);
    if (hit.isValid() && view_->selectionModel() != nullptr) {
        const QByteArray raw = hit.data(RemoteFsModel::RawNameRole).toByteArray();
        const bool actionable = !raw.isEmpty() && raw != QByteArrayLiteral("..");
        if (actionable && !view_->selectionModel()->isSelected(hit)) {
            view_->selectionModel()->select(hit, QItemSelectionModel::ClearAndSelect);
        }
    }
    updateActionStates();

    QMenu menu(this);
    menu.addAction(actRefresh_);
    menu.addSeparator();
    menu.addAction(actOpenPreview_);
    menu.addSeparator();
    menu.addAction(actNewFolder_);
    menu.addAction(actRename_);
    menu.addAction(actDelete_);
    menu.addAction(actChmod_);
    menu.addAction(actZipSelected_);
    menu.addAction(actExtractArchive_);
    menu.addSeparator();
    menu.addAction(actUploadFile_);
    menu.addAction(actDownloadToLocalPanel_);
    menu.addAction(actDownloadLocal_);
    menu.addSeparator();
    menu.addAction(actAddBookmark_);
    if (profileStore_ != nullptr) {
        std::vector<core::profile::RemoteBookmark> bms;
        std::string err;
        if (profileStore_->listBookmarks(activeProfileName_.toStdString(), bms, err) &&
            !bms.empty()) {
            QMenu* bmMenu = menu.addMenu(tr("常用书签"));
            for (const auto& b : bms) {
                const QString path = QString::fromStdString(b.remotePath);
                QAction* a = bmMenu->addAction(QString::fromStdString(b.label));
                a->setEnabled(isConnected() && !loading_);
                connect(a, &QAction::triggered, this, [this, path] {
                    navigateToBookmarkPath(path);
                });
            }
        }
    }
    menu.addSeparator();
    menu.addAction(actCopyPath_);
    menu.exec(view_->viewport()->mapToGlobal(pos));
}

// ============================================================================
// 导航 / 加载
// ============================================================================

void MainWindow::navigateTo(const std::string& pathRaw) {
    if (!controller_->isSftpReady() || loading_) {
        return;  // 未就绪/已有导航在飞
    }
    loading_ = true;
    updateActionStates();
    statusBar()->showMessage(
        tr("正在加载 %1 ...").arg(QString::fromStdString(pathRaw)));

    // body 捕获 pathRaw（值捕获）——异步任务只用捕获值，不读模型状态（红线）。
    controller_->postSftpTask<std::vector<RemoteFileEntry>>(
        [pathRaw](core::sftp::SftpClient& client, std::vector<RemoteFileEntry>& out) {
            std::string err;
            std::vector<RemoteFileEntry> entries = client.listDir(pathRaw, err);
            if (!err.empty()) {
                return TaskStatus::error(0, err);  // opendir 失败；空目录不算错误
            }
            out = std::move(entries);
            return TaskStatus::success();
        },
        [this, pathRaw](TaskStatus st, std::vector<RemoteFileEntry> entries) {
            loading_ = false;
            // 断开竞态：任务在 enterDisconnected join 前已跑完 → 回投事件晚于
            // connectionStateChanged 到达；丢弃过期结果。
            if (controller_->state() != ConnState::Connected) {
                updateActionStates();
                return;
            }
            if (!st.ok()) {
                statusBar()->showMessage(
                    tr("加载失败：%1").arg(QString::fromStdString(st.message)));
                updateActionStates();
                return;
            }
            // setPath 重置（含 ".." 导航项判定）+ 分批增量投喂（T1.4 批 1,000）
            model_->setPath(pathRaw, pathRaw != "/");
            if (profileStore_ != nullptr) {
                const std::string key = currentRemoteDirSettingKey();
                if (!key.empty()) {
                    std::string err;
                    (void)profileStore_->setSetting(key, pathRaw, err);
                }
            }
            for (std::size_t off = 0; off < entries.size(); off += kLoadBatch) {
                const std::size_t end = std::min(off + kLoadBatch, entries.size());
                model_->appendEntries({entries.begin() + static_cast<std::ptrdiff_t>(off),
                                       entries.begin() + static_cast<std::ptrdiff_t>(end)});
            }
            view_->selectionModel()->clearSelection();
            rebuildBreadcrumb();
            statusBar()->showMessage(
                tr("%1 — %2 个条目")
                    .arg(controller_->connectedDescription())
                    .arg(static_cast<qulonglong>(entries.size())));
            updateActionStates();
        });
}

void MainWindow::refreshCurrent() {
    const std::string cur = model_->currentPathRaw();
    if (!cur.empty()) {
        navigateTo(cur);
    }
}

void MainWindow::goToParent() {
    const std::string cur = model_->currentPathRaw();
    if (cur.empty()) {
        return;
    }
    navigateTo(core::sftp::parentPathOf(cur));
}

void MainWindow::onActivated(const QModelIndex& index) {
    if (!index.isValid() || loading_) {
        return;
    }
    // 红线：操作路径只用 RawNameRole 原始字节（FullName/展示名不承担操作语义）
    const QByteArray raw = index.data(RemoteFsModel::RawNameRole).toByteArray();
    if (raw.isEmpty()) {
        return;
    }
    if (raw == QByteArrayLiteral("..")) {
        goToParent();
        return;
    }
    const bool isDir = index.data(RemoteFsModel::IsDirRole).toBool();
    const bool targetIsDir = index.data(RemoteFsModel::LinkTargetIsDirRole).toBool();
    if (isDir || targetIsDir) {  // 目录或指向目录的软链接 → 进入
        navigateTo(model_->joinCurrentPath(raw.toStdString()));
        return;
    }
    // 普通文件：在右侧文本编辑 / 图片阅览栏打开
    const std::string remotePath = model_->joinCurrentPath(raw.toStdString());
    const QString displayName = QString::fromUtf8(raw.constData(), raw.size());
    const std::uint64_t sz = index.data(RemoteFsModel::SizeBytesRole).toULongLong();
    const std::uint32_t mode = index.data(RemoteFsModel::PermissionsRole).toUInt();
    openRemoteFileInEditor(remotePath, displayName, sz, mode);
}

void MainWindow::rebuildBreadcrumb() {
    // 清空旧段（deleteLater 在重建场景改为直接 delete：布局已脱离渲染管线）
    while (QLayoutItem* item = breadcrumbLayout_->takeAt(0)) {
        if (QWidget* w = item->widget()) {
            delete w;
        }
        delete item;
    }

    // 段序列：根 "/" + 各级目录（展示文本 UTF-8 有损清洗；导航目标用原始字节）
    const std::string path = model_->currentPathRaw();
    struct Segment {
        QString text;
        std::string raw;
    };
    std::vector<Segment> segments;
    segments.push_back({QStringLiteral("/"), std::string("/")});
    if (!path.empty() && path != "/") {
        std::string acc;  // 累积原始字节前缀（导航用）
        std::size_t start = 0;
        for (;;) {
            const std::size_t pos = path.find('/', start);
            const std::size_t end = (pos == std::string::npos) ? path.size() : pos;
            const std::string part = path.substr(start, end - start);
            if (!part.empty()) {
                acc += "/" + part;
                segments.push_back(
                    {QString::fromUtf8(part.data(), static_cast<int>(part.size())), acc});
            }
            if (pos == std::string::npos) {
                break;
            }
            start = pos + 1;
        }
    }

    for (std::size_t i = 0; i < segments.size(); ++i) {
        // 根段 "/" 后不再插 "/" 分隔符（否则 "/ / root" 重复斜杠，实机反馈）；
        // 第二级起段间照常插 "/" 分隔。
        if (i > 1) {
            auto* sep = new QLabel(QStringLiteral("/"), breadcrumbBar_);
            sep->setFocusPolicy(Qt::NoFocus);
            breadcrumbLayout_->addWidget(sep);
        }
        const bool isCurrent = (i + 1 == segments.size());
        auto* btn = new QToolButton(breadcrumbBar_);
        btn->setText(segments[i].text);
        btn->setToolButtonStyle(Qt::ToolButtonTextOnly);
        btn->setAutoRaise(true);
        btn->setFocusPolicy(Qt::NoFocus);
        btn->setCursor(Qt::PointingHandCursor);
        btn->setToolTip(segments[i].raw.empty() ? QStringLiteral("/") : QString::fromStdString(segments[i].raw));
        if (isCurrent) {
            QFont f = btn->font();
            f.setBold(true);  // 当前目录加粗
            btn->setFont(f);
        }
        const std::string targetRaw = segments[i].raw;
        connect(btn, &QToolButton::clicked, this, [this, targetRaw] { navigateTo(targetRaw); });
        breadcrumbLayout_->addWidget(btn);
    }
    breadcrumbLayout_->addStretch(1);
    QTimer::singleShot(0, breadcrumbScroll_, [this] {
        if (breadcrumbScroll_ != nullptr && breadcrumbScroll_->horizontalScrollBar() != nullptr) {
            breadcrumbScroll_->horizontalScrollBar()->setValue(
                breadcrumbScroll_->horizontalScrollBar()->maximum());
        }
    });
}

// ============================================================================
// 文件操作
// ============================================================================

QModelIndex MainWindow::firstSelectedIndex() const {
    if (view_->selectionModel() == nullptr) {
        return {};
    }
    // selectedIndexes() 而非 selectedRows(ColName)：Qt 6.11 实证——单元格程序化选区
    // （select(index)）下 selectedRows 返回空，整行选区（QTreeView 用户点击）两者皆可；
    // 取首个第 0 列条目（整行选区每列各含一个索引，第 0 列即行代表）。
    const QModelIndexList sel = view_->selectionModel()->selectedIndexes();
    for (const QModelIndex& idx : sel) {
        if (idx.column() == RemoteFsModel::ColName) {
            return idx;
        }
    }
    return {};
}

std::vector<std::string> MainWindow::selectedRawPaths() const {
    std::vector<std::string> paths;
    if (view_->selectionModel() == nullptr) {
        return paths;
    }
    // 同 firstSelectedIndex/selectedActionableIndices：selectedIndexes + 第 0 列去重
    const QModelIndexList sel = view_->selectionModel()->selectedIndexes();
    for (const QModelIndex& idx : sel) {
        if (idx.column() != RemoteFsModel::ColName) {
            continue;
        }
        const QByteArray raw = idx.data(RemoteFsModel::RawNameRole).toByteArray();
        if (raw.isEmpty() || raw == QByteArrayLiteral("..")) {
            continue;
        }
        paths.push_back(model_->joinCurrentPath(raw.toStdString()));
    }
    return paths;
}

std::vector<QModelIndex> MainWindow::selectedActionableIndices() const {
    std::vector<QModelIndex> out;
    if (view_->selectionModel() == nullptr) {
        return out;
    }
    // selectedIndexes() 而非 selectedRows(ColName)：Qt 6.11 实证——单元格程序化选区
    // 下 selectedRows 返回空、整行选区正常；selectedIndexes + 第 0 列去重两形态皆覆盖。
    const QModelIndexList sel = view_->selectionModel()->selectedIndexes();
    for (const QModelIndex& idx : sel) {
        if (idx.column() != RemoteFsModel::ColName) {
            continue;
        }
        const QByteArray raw = idx.data(RemoteFsModel::RawNameRole).toByteArray();
        if (raw.isEmpty() || raw == QByteArrayLiteral("..")) {
            continue;  // ".." 导航行与无效行不计入可操作选区
        }
        out.push_back(idx);
    }
    return out;
}

void MainWindow::newFolder() {
    bool ok = false;
    const QString name = QInputDialog::getText(
        this, tr("新建文件夹"), tr("名称:"), QLineEdit::Normal,
        tr("新建文件夹"), &ok);
    if (!ok || name.isEmpty()) {
        return;
    }
    const std::string target =
        core::sftp::joinRemotePath(model_->currentPathRaw(), name.toStdString());
    controller_->postSftpTask(
        [target](core::sftp::SftpClient& client) {
            std::string err;
            if (!client.mkdir(target, 0755u, err)) {
                return TaskStatus::error(0, err);
            }
            return TaskStatus::success();
        },
        [this](TaskStatus st) { finishOperation(st, tr("新建文件夹")); });
}

void MainWindow::renameSelected() {
    const QModelIndex idx = firstSelectedIndex();
    if (!idx.isValid()) {
        return;
    }
    const QByteArray raw = idx.data(RemoteFsModel::RawNameRole).toByteArray();
    if (raw.isEmpty() || raw == QByteArrayLiteral("..")) {
        return;
    }
    const QString oldName = QString::fromUtf8(raw);
    bool ok = false;
    const QString newName = QInputDialog::getText(
        this, tr("重命名"), tr("新名称:"), QLineEdit::Normal, oldName, &ok);
    if (!ok || newName.isEmpty() || newName == oldName) {
        return;
    }
    const std::string from = model_->joinCurrentPath(raw.toStdString());
    const std::string to =
        core::sftp::joinRemotePath(model_->currentPathRaw(), newName.toStdString());
    controller_->postSftpTask(
        [from, to](core::sftp::SftpClient& client) {
            std::string err;
            if (!client.rename(from, to, /*overwrite=*/false, err)) {
                return TaskStatus::error(0, err);  // 目标已存在 → 报错（不静默覆盖）
            }
            return TaskStatus::success();
        },
        [this](TaskStatus st) { finishOperation(st, tr("重命名")); });
}

void MainWindow::deleteSelected() {
    const std::vector<std::string> paths = selectedRawPaths();
    if (paths.empty()) {
        return;
    }
    QString detail;
    const std::size_t shown = std::min(paths.size(), static_cast<std::size_t>(kConfirmListMax));
    for (std::size_t i = 0; i < shown; ++i) {
        detail += QStringLiteral("\n  ") + QString::fromStdString(paths[i]);
    }
    if (paths.size() > shown) {
        detail += QStringLiteral("\n  ...");
    }
    const QMessageBox::StandardButton answer = QMessageBox::question(
        this, tr("删除"),
        paths.size() == 1
            ? tr("确定删除 %1 ？").arg(QString::fromStdString(paths.front()))
            : tr("确定删除选中的 %1 个条目？%2")
                  .arg(static_cast<qulonglong>(paths.size()))
                  .arg(detail));
    if (answer != QMessageBox::Yes) {
        return;
    }
    // 路径集合值捕获进 body（红线：不在回调期读模型）；目录 → 安全递归删除
    // （软链接一律 unlink，T1.3 红线）；文件/软链接/悬空链接 → unlink。
    controller_->postSftpTask(
        [paths](core::sftp::SftpClient& client) {
            std::string err;
            for (const std::string& p : paths) {
                core::sftp::RemoteFileEntry entry;
                std::string statErr;
                const bool isDir = client.lstat(p, entry, statErr) && entry.isDirectory();
                const bool okRm = isDir ? client.removeRecursive(p, err)
                                        : client.removeFile(p, err);
                if (!okRm) {
                    return TaskStatus::error(0, err);
                }
            }
            return TaskStatus::success();
        },
        [this](TaskStatus st) { finishOperation(st, tr("删除")); });
}

void MainWindow::chmodSelected() {
    const QModelIndex idx = firstSelectedIndex();
    if (!idx.isValid()) {
        return;
    }
    const QByteArray raw = idx.data(RemoteFsModel::RawNameRole).toByteArray();
    if (raw.isEmpty() || raw == QByteArrayLiteral("..")) {
        return;
    }
    const std::uint32_t currentMode = idx.data(RemoteFsModel::PermissionsRole).toUInt();
    ChmodDialog dialog(currentMode, this);
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }
    const std::string path = model_->joinCurrentPath(raw.toStdString());
    const std::uint32_t mode = dialog.selectedMode();
    controller_->postSftpTask(
        [path, mode](core::sftp::SftpClient& client) {
            std::string err;
            if (!client.chmod(path, mode, err)) {
                return TaskStatus::error(0, err);
            }
            return TaskStatus::success();
        },
        [this](TaskStatus st) { finishOperation(st, tr("修改权限")); });
}

void MainWindow::zipSelected() {
    if (!isConnected()) {
        return;
    }
    const std::string currentDir = model_->currentPathRaw();
    if (currentDir.empty()) {
        return;
    }
    const std::vector<QModelIndex> items = selectedActionableIndices();
    if (items.empty()) {
        return;
    }
    std::vector<std::string> itemNames;
    itemNames.reserve(items.size());
    for (const QModelIndex& idx : items) {
        const QByteArray raw = idx.data(RemoteFsModel::RawNameRole).toByteArray();
        if (!raw.isEmpty() && raw != QByteArrayLiteral("..")) {
            itemNames.push_back(raw.toStdString());
        }
    }
    if (itemNames.empty()) {
        return;
    }

    QString defaultName;
    if (itemNames.size() == 1) {
        const QString base = QString::fromUtf8(itemNames.front().data(),
                                               static_cast<int>(itemNames.front().size()));
        const bool isDir = items.front().data(RemoteFsModel::IsDirRole).toBool();
        const int dot = base.lastIndexOf(QLatin1Char('.'));
        if (!isDir && dot > 0) {
            defaultName = base.left(dot) + QStringLiteral(".zip");
        } else {
            defaultName = base + QStringLiteral(".zip");
        }
    } else {
        const std::string::size_type slash = currentDir.find_last_of('/');
        const std::string dirBase =
            (slash == std::string::npos) ? currentDir : currentDir.substr(slash + 1);
        defaultName = dirBase.empty() ? QStringLiteral("archive.zip")
                                      : (QString::fromStdString(dirBase) + QStringLiteral(".zip"));
    }

    bool ok = false;
    QString archiveName = QInputDialog::getText(
        this, tr("压缩为 zip"),
        tr("将 %1 个条目压缩到当前目录（%2），请输入压缩包文件名：")
            .arg(static_cast<int>(itemNames.size()))
            .arg(QString::fromStdString(currentDir)),
        QLineEdit::Normal, defaultName, &ok);
    if (!ok) {
        return;
    }
    archiveName = archiveName.trimmed();
    if (archiveName.isEmpty()) {
        return;
    }
    if (archiveName.contains(QLatin1Char('/')) || archiveName.contains(QLatin1Char('\\'))) {
        QMessageBox::warning(this, tr("文件名无效"),
                             tr("压缩包名称不能包含路径分隔符 '/' 或 '\\'。"));
        return;
    }
    if (!archiveName.endsWith(QStringLiteral(".zip"), Qt::CaseInsensitive)) {
        archiveName += QStringLiteral(".zip");
    }

    const std::string archiveUtf8 = archiveName.toUtf8().toStdString();
    const std::string cmd = core::ssh::buildRemoteZipCommand(currentDir, archiveUtf8, itemNames);
    if (cmd.empty()) {
        QMessageBox::warning(this, tr("压缩失败"), tr("无法构造有效的 zip 命令。"));
        return;
    }

    spdlog::info("[exec] remote zip: {}", cmd);
    statusBar()->showMessage(
        tr("正在远程压缩 %1 个条目 → %2 ...").arg(static_cast<int>(itemNames.size())).arg(archiveName));

    controller_->postExecTask(
        cmd, [this, archiveName, currentDir](core::ssh::RemoteExecResult r) {
            if (controller_->state() != ConnState::Connected) {
                return;
            }
            if (r.cancelled) {
                statusBar()->showMessage(tr("已取消压缩：%1").arg(archiveName), 5000);
                return;
            }
            if (!r.ok) {
                const QString err = QString::fromStdString(r.errorText);
                spdlog::error("[exec] remote zip transport error: {}", r.errorText);
                statusBar()->showMessage(tr("压缩失败：%1").arg(err), 8000);
                QMessageBox::warning(this, tr("压缩失败"),
                                     tr("执行远程 zip 命令失败：\n%1").arg(err));
                return;
            }
            if (r.exitCode != 0) {
                std::string detail = !r.stderrText.empty() ? r.stderrText : r.stdoutText;
                if (detail.size() > 1024) {
                    detail.resize(1024);
                    detail += "...";
                }
                const QString detailQ = QString::fromUtf8(detail.data(),
                                                          static_cast<int>(detail.size())).trimmed();
                spdlog::error("[exec] remote zip exit={}, detail={}", r.exitCode, detail);
                statusBar()->showMessage(
                    tr("压缩失败（退出码 %1）").arg(r.exitCode), 8000);
                QString msg = tr("服务器 zip 命令返回退出码 %1。").arg(r.exitCode);
                if (r.exitCode == 127) {
                    msg += tr("\n提示：请确认服务器已安装 zip 工具。");
                }
                if (!detailQ.isEmpty()) {
                    msg += tr("\n\n输出：\n%1").arg(detailQ);
                }
                QMessageBox::warning(this, tr("压缩失败"), msg);
                return;
            }
            statusBar()->showMessage(tr("压缩完成：%1").arg(archiveName), 6000);
            if (model_->currentPathRaw() == currentDir) {
                refreshCurrent();
            }
        });
}

void MainWindow::extractSelectedArchive() {
    if (!isConnected()) {
        return;
    }
    const std::string currentDir = model_->currentPathRaw();
    if (currentDir.empty()) {
        return;
    }
    const std::vector<QModelIndex> items = selectedActionableIndices();
    if (items.size() != 1) {
        return;
    }
    const QModelIndex& idx = items.front();
    if (idx.data(RemoteFsModel::IsDirRole).toBool() ||
        idx.data(RemoteFsModel::LinkTargetIsDirRole).toBool()) {
        return;
    }
    const QByteArray raw = idx.data(RemoteFsModel::RawNameRole).toByteArray();
    const std::string archiveName = raw.toStdString();
    if (!core::ssh::isExtractableArchiveName(archiveName)) {
        return;
    }

    const QString archiveQ = QString::fromUtf8(raw.constData(), raw.size());
    const QString defaultDir = QString::fromStdString(core::ssh::defaultExtractDirName(archiveName));
    bool ok = false;
    QString targetDir = QInputDialog::getText(
        this, tr("解压压缩包"),
        tr("解压「%1」到目标目录（输入 . 表示直接解压到当前目录 %2）：")
            .arg(archiveQ, QString::fromStdString(currentDir)),
        QLineEdit::Normal, defaultDir, &ok);
    if (!ok) {
        return;
    }
    targetDir = targetDir.trimmed();
    if (targetDir.isEmpty()) {
        return;
    }
    if (targetDir != QLatin1String(".") &&
        (targetDir.contains(QLatin1Char('/')) || targetDir.contains(QLatin1Char('\\')))) {
        QMessageBox::warning(this, tr("目录名无效"),
                             tr("目标目录名不能包含 '/' 或 '\\'（直接解压到当前目录请输入 '.'）。"));
        return;
    }

    const std::string cmd =
        core::ssh::buildRemoteExtractCommand(currentDir, archiveName, targetDir.toUtf8().toStdString());
    if (cmd.empty()) {
        QMessageBox::warning(this, tr("解压失败"), tr("不支持的压缩包格式或命令构造失败。"));
        return;
    }

    spdlog::info("[exec] remote extract: {}", cmd);
    statusBar()->showMessage(tr("正在远程解压 %1 → %2 ...").arg(archiveQ, targetDir));

    controller_->postExecTask(
        cmd, [this, archiveQ, currentDir](core::ssh::RemoteExecResult r) {
            if (controller_->state() != ConnState::Connected) {
                return;
            }
            if (r.cancelled) {
                statusBar()->showMessage(tr("已取消解压：%1").arg(archiveQ), 5000);
                return;
            }
            if (!r.ok) {
                const QString err = QString::fromStdString(r.errorText);
                spdlog::error("[exec] remote extract transport error: {}", r.errorText);
                statusBar()->showMessage(tr("解压失败：%1").arg(err), 8000);
                QMessageBox::warning(this, tr("解压失败"),
                                     tr("执行远程解压命令失败：\n%1").arg(err));
                return;
            }
            if (r.exitCode != 0) {
                std::string detail = !r.stderrText.empty() ? r.stderrText : r.stdoutText;
                if (detail.size() > 1024) {
                    detail.resize(1024);
                    detail += "...";
                }
                const QString detailQ =
                    QString::fromUtf8(detail.data(), static_cast<int>(detail.size())).trimmed();
                spdlog::error("[exec] remote extract exit={}, detail={}", r.exitCode, detail);
                statusBar()->showMessage(tr("解压失败（退出码 %1）").arg(r.exitCode), 8000);
                QString msg = tr("服务器解压命令返回退出码 %1。").arg(r.exitCode);
                if (r.exitCode == 127) {
                    msg += tr("\n提示：请确认服务器已安装 unzip 或 tar 工具。");
                }
                if (!detailQ.isEmpty()) {
                    msg += tr("\n\n输出：\n%1").arg(detailQ);
                }
                QMessageBox::warning(this, tr("解压失败"), msg);
                return;
            }
            statusBar()->showMessage(tr("解压完成：%1").arg(archiveQ), 6000);
            if (model_->currentPathRaw() == currentDir) {
                refreshCurrent();
            }
        });
}

void MainWindow::copySelectedPath() {
    const QModelIndex idx = firstSelectedIndex();
    if (!idx.isValid()) {
        return;
    }
    const QByteArray raw = idx.data(RemoteFsModel::RawNameRole).toByteArray();
    if (raw.isEmpty() || raw == QByteArrayLiteral("..")) {
        return;
    }
    // FullPathRole 仅展示语义（QString 无法承载任意字节）——剪贴板复制可接受；
    // 一切 SFTP 操作仍走 RawNameRole + joinCurrentPath（红线）。
    const QString fullPath = idx.data(RemoteFsModel::FullPathRole).toString();
    QApplication::clipboard()->setText(fullPath);
    statusBar()->showMessage(tr("已复制路径：%1").arg(fullPath));
}

void MainWindow::onPasteRequested() {
    // Phase 1 无传输流水线（SftpClient 仅 writeFile 基础支持，无读取/滑窗）——
    // 真正的复制/粘贴传输属 T2.5（aio 滑窗 + 动态块大小）。
    statusBar()->showMessage(
        tr("文件传输（复制/粘贴）属 T2.5 传输流水线范围，Phase 1 暂不支持"));
}

// ============================================================================
// 右侧文本编辑 / 图片阅览
// ============================================================================

void MainWindow::openSelectedRemoteInEditor() {
    if (!isConnected()) {
        return;
    }
    const std::vector<QModelIndex> items = selectedActionableIndices();
    if (items.size() != 1) {
        return;
    }
    const QModelIndex& idx = items.front();
    if (idx.data(RemoteFsModel::IsDirRole).toBool() ||
        idx.data(RemoteFsModel::LinkTargetIsDirRole).toBool()) {
        return;
    }
    const QByteArray raw = idx.data(RemoteFsModel::RawNameRole).toByteArray();
    if (raw.isEmpty() || raw == QByteArrayLiteral("..")) {
        return;
    }
    const std::string remotePath = model_->joinCurrentPath(raw.toStdString());
    const QString displayName = QString::fromUtf8(raw.constData(), raw.size());
    const std::uint64_t sz = idx.data(RemoteFsModel::SizeBytesRole).toULongLong();
    const std::uint32_t mode = idx.data(RemoteFsModel::PermissionsRole).toUInt();
    openRemoteFileInEditor(remotePath, displayName, sz, mode);
}

void MainWindow::openLocalFileInEditor(const QString& localPath, bool forceReload) {
    if (previewPanel_ == nullptr || localPath.isEmpty()) {
        return;
    }
    const QFileInfo fi(localPath);
    if (!fi.exists() || !fi.isFile()) {
        return;
    }
    PreviewTarget target;
    target.source = PreviewSource::Local;
    target.displayPath = QDir::toNativeSeparators(fi.absoluteFilePath());
    target.localPath = fi.absoluteFilePath();

    const std::uint64_t existingTab = previewPanel_->findTabForTarget(target);
    if (existingTab != 0 && !forceReload) {
        previewPanel_->activateTab(existingTab);
        statusBar()->showMessage(tr("已切换至标签：%1").arg(fi.fileName()), 2500);
        return;
    }

    const bool isImg = PreviewEditorPanel::isImageFileName(fi.fileName());
    const std::uint64_t limit =
        isImg ? PreviewEditorPanel::kMaxImageBytes : PreviewEditorPanel::kMaxTextBytes;
    const std::uint64_t fileSize = static_cast<std::uint64_t>(std::max<qint64>(0, fi.size()));
    if (fileSize > limit) {
        const QString msg =
            tr("文件过大（%1），超出%2上限（%3）。")
                .arg(RemoteFsModel::formatSize(fileSize),
                     isImg ? tr("图片预览") : tr("文本编辑"),
                     RemoteFsModel::formatSize(limit));
        previewPanel_->showMessageInTab(existingTab, msg, target);
        statusBar()->showMessage(msg, 6000);
        return;
    }

    QFile f(fi.absoluteFilePath());
    if (!f.open(QIODevice::ReadOnly)) {
        const QString msg = tr("无法打开本地文件：%1").arg(f.errorString());
        previewPanel_->showMessageInTab(existingTab, msg, target);
        statusBar()->showMessage(msg, 6000);
        return;
    }
    const QByteArray bytes = f.readAll();
    f.close();

    QString err;
    const bool ok = isImg ? previewPanel_->openImageInTab(existingTab, target, bytes, err)
                          : previewPanel_->openTextInTab(existingTab, target, bytes, err);
    if (!ok) {
        statusBar()->showMessage(err, 6000);
        return;
    }
    statusBar()->showMessage(tr("已打开本地文件：%1").arg(target.displayPath), 4000);
}

void MainWindow::openRemoteFileInEditor(const std::string& remotePath,
                                        const QString& displayName,
                                        std::uint64_t expectedBytes,
                                        std::uint32_t remoteMode,
                                        bool forceReload) {
    if (!isConnected() || previewPanel_ == nullptr || remotePath.empty()) {
        return;
    }

    const bool isImg = PreviewEditorPanel::isImageFileName(displayName);
    const std::uint64_t limit =
        isImg ? PreviewEditorPanel::kMaxImageBytes : PreviewEditorPanel::kMaxTextBytes;
    PreviewTarget target;
    target.source = PreviewSource::Remote;
    target.displayPath = QString::fromStdString(remotePath);
    target.remotePath = remotePath;
    target.remoteMode = (remoteMode & 07777u) != 0 ? (remoteMode & 07777u) : 0644u;

    const std::uint64_t existingTab = previewPanel_->findTabForTarget(target);
    if (existingTab != 0 && !forceReload) {
        previewPanel_->activateTab(existingTab);
        statusBar()->showMessage(tr("已切换至标签：%1").arg(displayName), 2500);
        return;
    }

    if (expectedBytes > limit) {
        const QString msg =
            tr("远端文件过大（%1），超出%2上限（%3）。")
                .arg(RemoteFsModel::formatSize(expectedBytes),
                     isImg ? tr("图片预览") : tr("文本编辑"),
                     RemoteFsModel::formatSize(limit));
        previewPanel_->showMessageInTab(existingTab, msg, target);
        statusBar()->showMessage(msg, 6000);
        return;
    }

    const std::uint64_t tabId = previewPanel_->showLoadingTab(target);
    statusBar()->showMessage(tr("正在读取远端文件：%1 ...").arg(target.displayPath));

    auto dataHolder = std::make_shared<std::string>();
    auto errHolder = std::make_shared<std::string>();
    auto tooLargeHolder = std::make_shared<bool>(false);
    auto modeHolder = std::make_shared<std::uint32_t>(target.remoteMode);

    controller_->postTransferTask(
        [remotePath, limit, dataHolder, errHolder, tooLargeHolder, modeHolder](
            core::sftp::SftpClient& client,
            core::ssh::SessionContext& ctx) -> TaskStatus {
            std::uint64_t remoteSize = 0;
            {
                RemoteFileEntry st;
                std::string statErr;
                (void)ctx.runBlocking([&] {
                    if (client.lstat(remotePath, st, statErr)) {
                        remoteSize = st.size;
                        if ((st.permissions & 07777u) != 0) {
                            *modeHolder = st.permissions & 07777u;
                        }
                    }
                    return TaskStatus::success();
                });
            }
            if (remoteSize > limit) {
                *tooLargeHolder = true;
                return TaskStatus::error(0, "file exceeds preview limit");
            }

            core::sftp::SftpFileGuard file;
            const TaskStatus openSt = ctx.runBlocking([&] {
                sftp_file f = sftp_open(client.get(), remotePath.c_str(), O_RDONLY, 0);
                if (f == nullptr) {
                    *errHolder = core::sftp::sftpErrorText(client.get());
                    return TaskStatus::error(0, *errHolder);
                }
                file = core::sftp::SftpFileGuard(f);
                return TaskStatus::success();
            });
            if (!openSt.ok()) {
                return openSt;
            }

            constexpr std::size_t kChunk = 256 * 1024;
            std::string buf;
            buf.resize(kChunk);
            bool eof = false;
            while (!eof) {
                ssize_t n = 0;
                const TaskStatus readSt = ctx.runBlocking([&] {
                    n = sftp_read(file.get(), buf.data(), buf.size());
                    if (n < 0) {
                        *errHolder = core::sftp::sftpErrorText(client.get());
                        return TaskStatus::error(0, *errHolder);
                    }
                    if (n == 0) {
                        eof = true;
                    }
                    return TaskStatus::success();
                });
                if (!readSt.ok()) {
                    (void)ctx.runBlocking([&] {
                        file.reset();
                        return TaskStatus::success();
                    });
                    return readSt;
                }
                if (n > 0) {
                    if (dataHolder->size() + static_cast<std::size_t>(n) > limit) {
                        *tooLargeHolder = true;
                        (void)ctx.runBlocking([&] {
                            file.reset();
                            return TaskStatus::success();
                        });
                        return TaskStatus::error(0, "file exceeds preview limit");
                    }
                    dataHolder->append(buf.data(), static_cast<std::size_t>(n));
                }
                ctx.yieldToEventLoop();
            }

            (void)ctx.runBlocking([&] {
                file.reset();
                return TaskStatus::success();
            });
            return TaskStatus::success();
        },
        [this, tabId, target, isImg, limit, dataHolder, errHolder, tooLargeHolder, modeHolder](
            TaskStatus st) mutable {
            if (controller_->state() != ConnState::Connected) {
                return;
            }
            if (*tooLargeHolder) {
                const QString msg =
                    tr("远端文件超出%1上限（%2）。")
                        .arg(isImg ? tr("图片预览") : tr("文本编辑"),
                             RemoteFsModel::formatSize(limit));
                previewPanel_->showMessageInTab(tabId, msg, target);
                statusBar()->showMessage(msg, 6000);
                return;
            }
            if (!st.ok()) {
                const QString err = QString::fromStdString(
                    errHolder->empty() ? st.message : *errHolder);
                const QString msg = tr("读取远端文件失败：%1").arg(err);
                previewPanel_->showMessageInTab(tabId, msg, target);
                statusBar()->showMessage(msg, 8000);
                return;
            }
            target.remoteMode = *modeHolder;
            const QByteArray bytes(dataHolder->data(),
                                   static_cast<qsizetype>(dataHolder->size()));
            QString err;
            const bool ok = isImg ? previewPanel_->openImageInTab(tabId, target, bytes, err)
                                  : previewPanel_->openTextInTab(tabId, target, bytes, err);
            if (!ok) {
                statusBar()->showMessage(err, 6000);
                return;
            }
            statusBar()->showMessage(tr("已打开远端文件：%1").arg(target.displayPath), 4000);
        });
}

void MainWindow::saveCurrentEditorFile() {
    if (previewPanel_ == nullptr || !previewPanel_->isTextEditable()) {
        return;
    }
    const std::uint64_t tabId = previewPanel_->activeTabId();
    const PreviewTarget target = previewPanel_->currentTarget();
    const QByteArray payload = previewPanel_->encodedTextBytes();

    if (target.source == PreviewSource::Local) {
        QSaveFile out(target.localPath);
        if (!out.open(QIODevice::WriteOnly)) {
            QMessageBox::warning(this, tr("保存失败"),
                                 tr("无法写入本地文件：%1").arg(out.errorString()));
            return;
        }
        if (out.write(payload) != payload.size() || !out.commit()) {
            QMessageBox::warning(this, tr("保存失败"),
                                 tr("写入本地文件失败：%1").arg(out.errorString()));
            return;
        }
        previewPanel_->markTabSaved(tabId);
        if (localPanel_ != nullptr) {
            const QString fileDir = QDir::cleanPath(QFileInfo(target.localPath).absolutePath());
            if (QDir::cleanPath(localPanel_->currentPath()).compare(fileDir, Qt::CaseInsensitive) == 0) {
                localPanel_->refresh();
            }
        }
        statusBar()->showMessage(tr("已保存本地文件：%1").arg(target.displayPath), 5000);
        return;
    }

    if (target.source == PreviewSource::Remote) {
        if (!isConnected()) {
            QMessageBox::warning(this, tr("保存失败"), tr("当前未连接服务器，无法保存远端文件。"));
            return;
        }
        statusBar()->showMessage(tr("正在保存远端文件：%1 ...").arg(target.displayPath));
        const std::string remotePath = target.remotePath;
        const std::uint32_t mode = target.remoteMode;
        const std::string rawBytes(payload.constData(), static_cast<std::size_t>(payload.size()));
        controller_->postSftpTask(
            [remotePath, rawBytes, mode](core::sftp::SftpClient& client) {
                std::string err;
                if (!client.writeFile(remotePath, rawBytes, mode, err)) {
                    return TaskStatus::error(0, err);
                }
                return TaskStatus::success();
            },
            [this, tabId, target](TaskStatus st) {
                if (controller_->state() != ConnState::Connected) {
                    return;
                }
                if (!st.ok()) {
                    const QString err = QString::fromStdString(st.message);
                    spdlog::error("[ui] 保存远端文件失败 {}: {}", target.remotePath, st.message);
                    statusBar()->showMessage(tr("保存失败：%1").arg(err), 8000);
                    QMessageBox::warning(this, tr("保存失败"),
                                         tr("保存远端文件失败：\n%1").arg(err));
                    return;
                }
                previewPanel_->markTabSaved(tabId);
                statusBar()->showMessage(tr("已保存远端文件：%1").arg(target.displayPath), 5000);
                if (model_->currentPathRaw() == core::sftp::parentPathOf(target.remotePath)) {
                    refreshCurrent();
                }
            });
    }
}

void MainWindow::reloadCurrentEditorFile() {
    if (previewPanel_ == nullptr || !previewPanel_->hasOpenFile()) {
        return;
    }
    const PreviewTarget target = previewPanel_->currentTarget();
    if (!previewPanel_->confirmDiscardIfDirty(this)) {
        return;
    }
    if (target.source == PreviewSource::Local) {
        openLocalFileInEditor(target.localPath, true);
    } else if (target.source == PreviewSource::Remote) {
        const QString name = QFileInfo(target.displayPath).fileName();
        openRemoteFileInEditor(target.remotePath, name, 0, target.remoteMode, true);
    }
}

void MainWindow::runRemoteRecursiveSearch() {
    if (!isConnected()) {
        statusBar()->showMessage(tr("请先连接服务器后再执行远程递归检索"));
        return;
    }
    const QString keyword = remoteFilterEdit_->text().trimmed();
    if (keyword.isEmpty()) {
        remoteSearchPanel_->setVisible(false);
        remoteSearchList_->clear();
        return;
    }
    const std::string baseDir = model_->currentPathRaw();
    if (baseDir.empty()) {
        return;
    }
    const std::string cmd =
        core::ssh::buildRemoteFindCommand(baseDir, keyword.toUtf8().toStdString(), 8, 300);
    if (cmd.empty()) {
        return;
    }

    const std::uint64_t gen = ++remoteSearchGen_;
    remoteSearchBaseDir_ = baseDir;
    remoteSearchList_->clear();
    remoteSearchHeader_->setText(
        tr("正在递归检索「%1」（%2）...").arg(keyword, QString::fromStdString(baseDir)));
    remoteSearchPanel_->setVisible(true);
    statusBar()->showMessage(tr("正在远端执行 find 检索：%1 ...").arg(keyword));

    controller_->postExecTask(
        cmd, [this, gen, keyword, baseDir](core::ssh::RemoteExecResult r) {
            if (gen != remoteSearchGen_ || controller_->state() != ConnState::Connected) {
                return;
            }
            if (!r.ok) {
                remoteSearchHeader_->setText(
                    tr("递归检索失败：%1").arg(QString::fromStdString(r.errorText)));
                return;
            }
            remoteSearchList_->clear();
            const QString out = QString::fromUtf8(r.stdoutText.data(),
                                                  static_cast<int>(r.stdoutText.size()));
            const QStringList lines = out.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
            int count = 0;
            for (QString line : lines) {
                line = line.trimmed();
                if (line.startsWith(QStringLiteral("./"))) {
                    line = line.mid(2);
                }
                if (line.isEmpty() || line == QLatin1String(".")) {
                    continue;
                }
                auto* item = new QListWidgetItem(
                    appIcon(fileIconNameForFileName(line)), line, remoteSearchList_);
                const std::string fullPath =
                    core::sftp::joinRemotePath(baseDir, line.toUtf8().toStdString());
                item->setData(Qt::UserRole, QByteArray(fullPath.data(), static_cast<qsizetype>(fullPath.size())));
                item->setToolTip(QString::fromStdString(fullPath));
                ++count;
            }
            if (count == 0) {
                remoteSearchHeader_->setText(tr("未找到匹配「%1」的条目").arg(keyword));
            } else {
                const QString suffix = (count >= 300) ? tr("（已达 300 条上限）") : QString();
                remoteSearchHeader_->setText(
                    tr("递归检索「%1」：%2 条%3 — 双击跳转/打开")
                        .arg(keyword)
                        .arg(count)
                        .arg(suffix));
            }
            statusBar()->showMessage(
                tr("远端 find 完成：%1 条匹配「%2」").arg(count).arg(keyword), 5000);
        });
}

void MainWindow::onRemoteSearchResultActivated(QListWidgetItem* item) {
    if (item == nullptr || !isConnected()) {
        return;
    }
    const QByteArray rawFull = item->data(Qt::UserRole).toByteArray();
    if (rawFull.isEmpty()) {
        return;
    }
    const std::string fullPath = rawFull.toStdString();
    controller_->postSftpTask<RemoteFileEntry>(
        [fullPath](core::sftp::SftpClient& client, RemoteFileEntry& out) {
            std::string err;
            if (!client.lstat(fullPath, out, err)) {
                return TaskStatus::error(0, err);
            }
            return TaskStatus::success();
        },
        [this, fullPath](TaskStatus st, RemoteFileEntry entry) {
            if (controller_->state() != ConnState::Connected) {
                return;
            }
            if (!st.ok()) {
                statusBar()->showMessage(
                    tr("打开检索结果失败：%1").arg(QString::fromStdString(st.message)), 6000);
                return;
            }
            if (entry.isDirectory()) {
                navigateTo(fullPath);
                return;
            }
            const std::string parent = core::sftp::parentPathOf(fullPath);
            if (!parent.empty() && model_->currentPathRaw() != parent) {
                navigateTo(parent);
            }
            const QString displayName = QString::fromStdString(entry.displayName);
            openRemoteFileInEditor(fullPath, displayName, entry.size, entry.permissionBits());
        });
}

void MainWindow::openRemoteTerminal() {
    if (!isConnected() && !simulatedConnected_) {
        statusBar()->showMessage(tr("请先连接服务器后再打开终端"));
        return;
    }
    const TerminalSettings settings = loadTerminalSettings(profileStore_.get());
    const ConnectParams params = controller_->connectedParams();
    const QString remoteDir = QString::fromStdString(model_->currentPathRaw());
    {
        std::string hopsDesc;
        for (const auto& hs : params.hopSecrets) {
            if (!hopsDesc.empty()) hopsDesc += ",";
            hopsDesc += hs.username + "@" + hs.host + ":" + std::to_string(hs.port) +
                        (hs.password.empty() ? "(empty)" : "(pw)");
        }
        spdlog::info(
            "[ui] 打开终端: preset={} target={}@{}:{} alias='{}' hostKeyAlias='{}' proxyJump='{}' "
            "hasTargetPw={} hopSecrets=[{}]",
            terminalPresetKey(settings.preset).toStdString(), params.username, params.host,
            params.port, params.sshAlias, params.hostKeyAlias, params.proxyJump,
            !params.password.empty(), hopsDesc);
    }
    QString err;
    if (!launchExternalTerminal(settings, params, remoteDir, err)) {
        spdlog::error("[ui] 启动外部终端失败: {}", err.toStdString());
        QMessageBox::warning(this, tr("打开终端失败"), err);
        return;
    }
    statusBar()->showMessage(
        tr("已启动 %1 连接远端").arg(terminalPresetDisplayName(settings.preset)), 5000);
}

void MainWindow::openSettingsDialog() {
    const TerminalSettings current = loadTerminalSettings(profileStore_.get());
    const TransferMode currentMode = loadTransferMode(profileStore_.get());
    const ThemeSettings currentTheme = loadThemeSettings(profileStore_.get());
    const AutoReconnectSettings currentReconnect = loadAutoReconnectSettings(profileStore_.get());
    const UiLanguage prevLang = currentTheme.language;
    SettingsDialog dialog(current, currentMode, currentTheme, currentReconnect,
                          controller_->connectedParams(), this);
    bool appliedLangChanged = false;
    connect(&dialog, &SettingsDialog::applyRequested, this,
            [this, prevLang, &appliedLangChanged](
                const TerminalSettings& term, TransferMode mode, const ThemeSettings& theme,
                const AutoReconnectSettings& reconnect) {
                QString err;
                if (saveTerminalSettings(profileStore_.get(), term, err) &&
                    saveTransferMode(profileStore_.get(), mode, err) &&
                    saveThemeSettings(profileStore_.get(), theme, err) &&
                    saveAutoReconnectSettings(profileStore_.get(), reconnect, err)) {
                    applyGlobalTheme(theme);
                    applyAutoReconnectSettings(reconnect);
                    if (theme.language != prevLang) {
                        appliedLangChanged = true;
                        if (auto* app = qobject_cast<QApplication*>(QApplication::instance())) {
                            applyAppLanguage(*app, theme.language);
                        }
                    }
                    statusBar()->showMessage(tr("设置已应用"), 3000);
                } else {
                    QMessageBox::warning(this, tr("保存设置失败"), err);
                }
            });
    if (dialog.exec() != QDialog::Accepted) {
        // 若用户点过「应用」后点取消，保持已保存状态
        applyGlobalTheme(loadThemeSettings(profileStore_.get()));
        applyAutoReconnectSettings(loadAutoReconnectSettings(profileStore_.get()));
        if (appliedLangChanged) {
            if (auto* app = qobject_cast<QApplication*>(QApplication::instance())) {
                applyAppLanguage(*app, loadUiLanguage(profileStore_.get()));
            }
        }
        return;
    }
    QString err;
    if (!saveTerminalSettings(profileStore_.get(), dialog.settings(), err)) {
        QMessageBox::warning(this, tr("保存设置失败"), err);
        return;
    }
    if (!saveTransferMode(profileStore_.get(), dialog.transferMode(), err)) {
        QMessageBox::warning(this, tr("保存设置失败"), err);
        return;
    }
    if (!saveThemeSettings(profileStore_.get(), dialog.themeSettings(), err)) {
        QMessageBox::warning(this, tr("保存设置失败"), err);
        return;
    }
    if (!saveAutoReconnectSettings(profileStore_.get(), dialog.autoReconnectSettings(), err)) {
        QMessageBox::warning(this, tr("保存设置失败"), err);
        return;
    }
    applyGlobalTheme(dialog.themeSettings());
    applyAutoReconnectSettings(dialog.autoReconnectSettings());
    statusBar()->showMessage(
        tr("已保存设置：%1 · 传输：%2 · 主题：%3")
            .arg(terminalPresetDisplayName(dialog.settings().preset),
                 transferModeDisplayName(dialog.transferMode()),
                 themePresetDisplayName(dialog.themeSettings().preset)),
        4000);

    if (dialog.themeSettings().language != prevLang) {
        const auto ans = QMessageBox::question(
            this, tr("语言已更改 / Language Changed"),
            tr("界面语言已保存为 %1。\n是否立即重启软件以完整应用新语言？\n\n"
               "Language saved as %1. Restart now to apply across the entire UI?")
                .arg(uiLanguageDisplayName(dialog.themeSettings().language)),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes);
        if (ans == QMessageBox::Yes) {
            if (previewPanel_ != nullptr && !previewPanel_->confirmDiscardAllIfDirty(this)) {
                return;
            }
            saveWorkspaceFolders();
            if (tunnelManager_ != nullptr) {
                tunnelManager_->stopAll();
            }
            QProcess::startDetached(QCoreApplication::applicationFilePath(),
                                    QCoreApplication::arguments().mid(1),
                                    QCoreApplication::applicationDirPath());
            QApplication::quit();
        }
    }
}

void MainWindow::openTunnelDialog() {
    TunnelDialog dlg(profileStore_.get(), tunnelManager_, this);
    dlg.exec();
}

void MainWindow::exportConfigBackup() {
    ExportBackupDialog dlg(profileStore_.get(), &winCredStore_, this);
    if (dlg.exec() != QDialog::Accepted) {
        return;
    }
    const QString defaultName =
        QStringLiteral("ssh-gui-fm-backup-%1.sshfm-backup")
            .arg(QDate::currentDate().toString(QStringLiteral("yyyyMMdd")));
    const QString defaultDir = QStandardPaths::writableLocation(QStandardPaths::DesktopLocation);
    const QString filePath = QFileDialog::getSaveFileName(
        this, tr("保存配置备份"),
        QDir(defaultDir.isEmpty() ? QDir::homePath() : defaultDir).filePath(defaultName),
        tr("SSH GUI FM 备份 (*.sshfm-backup);;所有文件 (*)"));
    if (filePath.isEmpty()) {
        return;
    }

    const BackupOptions opts = dlg.options();
    const ConfigBackupData backupData = collectBackupData(profileStore_.get(), &winCredStore_, opts);
    QString err;
    if (!writeBackupFile(filePath, backupData, dlg.password(), err)) {
        QMessageBox::warning(this, tr("导出失败"), err);
        return;
    }
    QMessageBox::information(
        this, tr("导出完成"),
        tr("配置已导出至：\n%1\n\n站点：%2 · 书签：%3 · 隧道：%4 · 凭据：%5 · ~/.ssh/config：%6 · 密钥：%7 个")
            .arg(QDir::toNativeSeparators(filePath))
            .arg(backupData.profiles.size())
            .arg(backupData.bookmarks.size())
            .arg(backupData.tunnels.size())
            .arg(backupData.credentials.size())
            .arg(backupData.hasSshConfig ? tr("已包含") : tr("未包含"))
            .arg(backupData.sshKeys.size()));
}

void MainWindow::importConfigBackup() {
    const QString defaultDir = QStandardPaths::writableLocation(QStandardPaths::DesktopLocation);
    const QString filePath = QFileDialog::getOpenFileName(
        this, tr("选择配置备份文件"),
        defaultDir.isEmpty() ? QDir::homePath() : defaultDir,
        tr("SSH GUI FM 备份 (*.sshfm-backup);;所有文件 (*)"));
    if (filePath.isEmpty()) {
        return;
    }

    bool encrypted = false;
    QString err;
    if (!isBackupFileEncrypted(filePath, encrypted, err)) {
        QMessageBox::warning(this, tr("导入失败"), err);
        return;
    }

    QString password;
    if (encrypted) {
        bool ok = false;
        password = QInputDialog::getText(this, tr("输入解密密码"),
                                         tr("该备份已加密，请输入解密密码："),
                                         QLineEdit::Password, QString(), &ok);
        if (!ok) {
            return;
        }
    }

    ConfigBackupData backupData;
    if (!readBackupFile(filePath, password, backupData, err)) {
        QMessageBox::warning(this, tr("导入失败"), err);
        return;
    }

    ImportBackupDialog dlg(backupData, this);
    if (dlg.exec() != QDialog::Accepted) {
        return;
    }

    ImportSummary summary;
    if (!applyBackupData(profileStore_.get(), &winCredStore_, backupData, dlg.options(), summary, err)) {
        QMessageBox::warning(this, tr("导入失败"), err);
        return;
    }

    if (siteSidebar_ != nullptr) {
        siteSidebar_->reload();
    }
    if (summary.themeChanged) {
        applyGlobalTheme(loadThemeSettings(profileStore_.get()));
    }

    QString msg = tr("配置导入完成：\n站点：%1 · 书签：%2 · 隧道：%3 · 设置：%4 · 凭据：%5")
                      .arg(summary.profilesImported)
                      .arg(summary.bookmarksImported)
                      .arg(summary.tunnelsImported)
                      .arg(summary.settingsImported)
                      .arg(summary.credentialsImported);
    if (summary.sshConfigWritten) {
        msg += tr("\n~/.ssh/config：已写入");
    } else if (summary.sshConfigSkipped) {
        msg += tr("\n~/.ssh/config：已跳过（本地已存在）");
    }
    if (summary.sshKeysWritten > 0 || summary.sshKeysSkipped > 0) {
        msg += tr("\n~/.ssh/ 密钥：已写入 %1 个，跳过 %2 个")
                   .arg(summary.sshKeysWritten)
                   .arg(summary.sshKeysSkipped);
    }
    QMessageBox::information(this, tr("导入完成"), msg);

    if (summary.languageChanged) {
        const auto ans = QMessageBox::question(
            this, tr("语言已更改 / Language Changed"),
            tr("导入的配置更改了界面语言，是否立即重启软件以完整应用？"),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes);
        if (ans == QMessageBox::Yes) {
            if (previewPanel_ != nullptr && !previewPanel_->confirmDiscardAllIfDirty(this)) {
                return;
            }
            saveWorkspaceFolders();
            if (tunnelManager_ != nullptr) {
                tunnelManager_->stopAll();
            }
            QProcess::startDetached(QCoreApplication::applicationFilePath(),
                                    QCoreApplication::arguments().mid(1),
                                    QCoreApplication::applicationDirPath());
            QApplication::quit();
        }
    }
}

void MainWindow::applyGlobalTheme(const ThemeSettings& theme) {
    if (auto* app = qobject_cast<QApplication*>(QApplication::instance())) {
        applyAppTheme(*app, theme);
    }
    setWindowOpacity(std::clamp(theme.windowOpacity, 40, 100) / 100.0);

    const QColor surfBg(theme.surfaceBg);
    if (siteSidebar_ != nullptr) {
        siteSidebar_->setBackgroundTheme(surfBg, theme.sidebarBgImage, theme.sidebarBgOpacity);
    }
    if (localPanel_ != nullptr) {
        localPanel_->setBackgroundTheme(surfBg, theme.sidebarBgImage, theme.sidebarBgOpacity);
    }
    if (remotePanel_ != nullptr) {
        remotePanel_->setBackground(surfBg, theme.sidebarBgImage, theme.sidebarBgOpacity);
        const bool hasImg = remotePanel_->hasBackgroundImage();
        if (view_ != nullptr) {
            view_->setStyleSheet(hasImg ? QStringLiteral("QTreeView { background: transparent; }")
                                        : QString());
            view_->viewport()->setAutoFillBackground(!hasImg);
        }
    }
    if (previewPanel_ != nullptr) {
        previewPanel_->applyThemeSettings(theme);
    }
}

void MainWindow::finishOperation(const TaskStatus& st, const QString& actionText) {
    if (!st.ok()) {
        statusBar()->showMessage(
            tr("%1失败：%2").arg(actionText, QString::fromStdString(st.message)), 8000);
        return;
    }
    refreshCurrent();
}

void MainWindow::updateActionStates() {
    const ConnState st = controller_->state();
    // 测试接缝：模拟连接态（Qt 自动化回归——无需真实 sshd）。
    const bool connected = simulatedConnected_ || (st == ConnState::Connected);
    actConnect_->setEnabled(st == ConnState::Disconnected);
    actCancelConnect_->setEnabled(st == ConnState::Connecting);
    actDisconnect_->setEnabled(connected);

    const bool canBrowse =
        connected && !loading_ && (simulatedConnected_ || controller_->isSftpReady());
    // 可操作选区（剔除 ".."/无效行）：实机缺陷回归——选中 ".." 不得触发文件操作；
    // 重命名/chmod 须恰好 1 项，下载/删除/复制路径须 ≥1 项。
    const std::vector<QModelIndex> actionable = selectedActionableIndices();
    const bool hasSelection = !actionable.empty();
    const bool singleSelection = actionable.size() == 1;
    actRefresh_->setEnabled(canBrowse);
    actGoParent_->setEnabled(canBrowse && model_->currentPathRaw() != "/");
    const bool singleFileSelected =
        singleSelection && !actionable.front().data(RemoteFsModel::IsDirRole).toBool() &&
        !actionable.front().data(RemoteFsModel::LinkTargetIsDirRole).toBool();
    actOpenPreview_->setEnabled(canBrowse && singleFileSelected);
    actSaveEditor_->setEnabled(previewPanel_ != nullptr && previewPanel_->isTextEditable());
    actOpenTerminal_->setEnabled(connected);
    actNewFolder_->setEnabled(canBrowse);
    actRename_->setEnabled(canBrowse && singleSelection);
    actDelete_->setEnabled(canBrowse && hasSelection);
    actChmod_->setEnabled(canBrowse && singleSelection);
    actZipSelected_->setEnabled(canBrowse && hasSelection);
    bool canExtract = false;
    if (canBrowse && singleFileSelected) {
        const QByteArray raw = actionable.front().data(RemoteFsModel::RawNameRole).toByteArray();
        canExtract = core::ssh::isExtractableArchiveName(raw.toStdString());
    }
    actExtractArchive_->setEnabled(canExtract);
    actCopyPath_->setEnabled(canBrowse && hasSelection);
    actPaste_->setEnabled(connected);  // 点击给状态栏提示（T2.5）
    actUploadFile_->setEnabled(connected);
    actDownloadToLocalPanel_->setEnabled(canBrowse && hasSelection);
    actDownloadLocal_->setEnabled(canBrowse && hasSelection);
    actAddBookmark_->setEnabled(canBrowse && !model_->currentPathRaw().empty());
}

void MainWindow::setSimulatedConnectionForTest(bool on) {
    simulatedConnected_ = on;
    updateActionStates();
}

void MainWindow::handleRemoteItemsDroppedForTest(const QByteArray& payload,
                                                 const QString& targetLocalDir) {
    handleRemoteItemsDropped(payload, targetLocalDir);
}

void MainWindow::reloadSidebarForTest() {
    if (siteSidebar_ != nullptr) {
        siteSidebar_->reload();
    }
}

} // namespace sshfm::ui
