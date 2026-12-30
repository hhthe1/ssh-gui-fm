#include "ui/local_file_panel.hpp"

#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QDirIterator>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFileInfo>
#include <QFileSystemModel>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMimeData>
#include <QPainter>
#include <QPushButton>
#include <QResizeEvent>
#include <QStandardPaths>
#include <QStyle>
#include <QTreeView>
#include <QUrl>
#include <QVBoxLayout>

#include <functional>
#include <set>

#include "ui/icon_theme.hpp"
#include "ui/models/remote_fs_model.hpp"
#include "ui/theme.hpp"

namespace sshfm::ui {

namespace {

/// 统一左栏语言与格式（与右侧 RemoteFsModel 完全对齐）：
///   - 表头：名称 / 大小 / 类型 / 修改时间；
///   - 大小：目录显示 "-"，文件复用 RemoteFsModel::formatSize（1024 进制，B/KB/MB/GB/TB）；
///   - 类型：文件夹 / 文件 / "<EXT> 文件"；
///   - 修改时间：yyyy-MM-dd hh:mm；
///   - 大小/时间右对齐。
class LocalizedFileSystemModel final : public QFileSystemModel {
public:
    using QFileSystemModel::QFileSystemModel;

    QVariant headerData(int section, Qt::Orientation orientation,
                        int role = Qt::DisplayRole) const override {
        if (orientation == Qt::Horizontal && role == Qt::DisplayRole) {
            switch (section) {
            case 0: return QCoreApplication::translate("sshfm::ui::LocalFilePanel", "名称");
            case 1: return QCoreApplication::translate("sshfm::ui::LocalFilePanel", "大小");
            case 2: return QCoreApplication::translate("sshfm::ui::LocalFilePanel", "类型");
            case 3: return QCoreApplication::translate("sshfm::ui::LocalFilePanel", "修改时间");
            default: break;
            }
        }
        return QFileSystemModel::headerData(section, orientation, role);
    }

    QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override {
        if (index.isValid()) {
            if (role == Qt::DecorationRole && index.column() == 0) {
                const QFileInfo fi = fileInfo(index);
                if (fi.isSymLink()) {
                    return appIcon(fi.exists() ? QStringLiteral("symlink")
                                               : QStringLiteral("symlink-dangling"));
                }
                if (fi.isDir()) {
                    return appIcon(QStringLiteral("folder"));
                }
                return appIcon(fileIconNameForFileName(fi.fileName()));
            }
            if (role == Qt::TextAlignmentRole && (index.column() == 1 || index.column() == 3)) {
                return int(Qt::AlignRight | Qt::AlignVCenter);
            }
            if (role == Qt::ToolTipRole) {
                const QFileInfo fi = fileInfo(index);
                QStringList lines;
                lines << (QCoreApplication::translate("sshfm::ui::LocalFilePanel", "名称：") + fi.fileName());
                if (fi.isDir()) {
                    lines << QCoreApplication::translate("sshfm::ui::LocalFilePanel", "类型：文件夹");
                } else {
                    const std::uint64_t sz =
                        static_cast<std::uint64_t>(std::max<qint64>(0, fi.size()));
                    lines << QCoreApplication::translate("sshfm::ui::LocalFilePanel", "大小：%1（%2 字节）")
                                 .arg(RemoteFsModel::formatSize(sz))
                                 .arg(sz);
                    const QString ext = fi.suffix().toUpper();
                    lines << (QCoreApplication::translate("sshfm::ui::LocalFilePanel", "类型：") +
                              (ext.isEmpty()
                                   ? QCoreApplication::translate("sshfm::ui::LocalFilePanel", "文件")
                                   : (ext + QCoreApplication::translate("sshfm::ui::LocalFilePanel", " 文件"))));
                }
                const QDateTime dt = fi.lastModified();
                if (dt.isValid()) {
                    lines << (QCoreApplication::translate("sshfm::ui::LocalFilePanel", "修改时间：") +
                              dt.toString(QStringLiteral("yyyy-MM-dd hh:mm")));
                }
                return lines.join(QLatin1Char('\n'));
            }
            if (role == Qt::DisplayRole) {
                const QFileInfo fi = fileInfo(index);
                switch (index.column()) {
                case 1:
                    if (fi.isDir()) {
                        return QStringLiteral("-");
                    }
                    return RemoteFsModel::formatSize(static_cast<std::uint64_t>(std::max<qint64>(0, fi.size())));
                case 2: {
                    if (fi.isDir()) {
                        return QCoreApplication::translate("sshfm::ui::LocalFilePanel", "文件夹");
                    }
                    const QString ext = fi.suffix().toUpper();
                    if (ext.isEmpty()) {
                        return QCoreApplication::translate("sshfm::ui::LocalFilePanel", "文件");
                    }
                    return ext + QCoreApplication::translate("sshfm::ui::LocalFilePanel", " 文件");
                }
                case 3: {
                    const QDateTime dt = fi.lastModified();
                    return dt.isValid() ? dt.toString(QStringLiteral("yyyy-MM-dd hh:mm"))
                                        : QVariant();
                }
                default:
                    break;
                }
            }
        }
        return QFileSystemModel::data(index, role);
    }
};

/// 接收远端面板拖入的本地树视图；向外拖出时直接使用 QFileSystemModel::mimeData
/// 产出的标准 file:// URLs。
class LocalDropTreeView : public QTreeView {
public:
    using QTreeView::QTreeView;
    std::function<void(const QByteArray& payload)> onRemoteDrop;

    void applyCompactColumns() {
        setColumnHidden(2, true);
        setColumnHidden(3, true);
        const int totalW = viewport() != nullptr ? viewport()->width() : width();
        if (totalW > 40) {
            const int nameW = static_cast<int>(totalW * 0.8);
            const int sizeW = std::max(1, totalW - nameW);
            header()->resizeSection(0, nameW);
            header()->resizeSection(1, sizeW);
        }
    }

protected:
    void resizeEvent(QResizeEvent* event) override {
        QTreeView::resizeEvent(event);
        applyCompactColumns();
    }
    void dragEnterEvent(QDragEnterEvent* event) override {
        if (event->mimeData() != nullptr &&
            event->mimeData()->hasFormat(QLatin1String(kRemoteItemsMimeType))) {
            event->acceptProposedAction();
            return;
        }
        QTreeView::dragEnterEvent(event);
    }
    void dragMoveEvent(QDragMoveEvent* event) override {
        if (event->mimeData() != nullptr &&
            event->mimeData()->hasFormat(QLatin1String(kRemoteItemsMimeType))) {
            event->acceptProposedAction();
            return;
        }
        QTreeView::dragMoveEvent(event);
    }
    void dropEvent(QDropEvent* event) override {
        if (event->mimeData() != nullptr &&
            event->mimeData()->hasFormat(QLatin1String(kRemoteItemsMimeType))) {
            if (onRemoteDrop) {
                onRemoteDrop(event->mimeData()->data(QLatin1String(kRemoteItemsMimeType)));
            }
            event->acceptProposedAction();
            return;
        }
        QTreeView::dropEvent(event);
    }
};

QString initialLocalDirectory() {
    const QStandardPaths::StandardLocation candidates[] = {
        QStandardPaths::DownloadLocation,
        QStandardPaths::DesktopLocation,
        QStandardPaths::DocumentsLocation,
        QStandardPaths::HomeLocation,
    };
    for (const auto loc : candidates) {
        const QString dir = QStandardPaths::writableLocation(loc);
        if (!dir.isEmpty() && QDir(dir).exists()) {
            return QDir::cleanPath(dir);
        }
    }
    return QDir::cleanPath(QDir::homePath());
}

} // namespace

LocalFilePanel::LocalFilePanel(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("LocalFilePanel"));
    setupUi();
    setCurrentPath(initialLocalDirectory());
}

void LocalFilePanel::setupUi() {
    auto* vbox = new QVBoxLayout(this);
    vbox->setContentsMargins(0, 0, 0, 0);
    vbox->setSpacing(0);

    // ---- 标题 + 快捷入口 ----
    auto* header = new QWidget(this);
    auto* hbox = new QHBoxLayout(header);
    hbox->setContentsMargins(6, 4, 6, 2);
    hbox->setSpacing(4);

    auto* title = new QLabel(tr("本地"), header);
    QFont tf = title->font();
    tf.setBold(true);
    title->setFont(tf);

    auto* btnDesktop = new QPushButton(tr("桌面"), header);
    btnDesktop->setFlat(true);
    auto* btnDownload = new QPushButton(tr("下载"), header);
    btnDownload->setFlat(true);
    auto* btnHome = new QPushButton(tr("主目录"), header);
    btnHome->setFlat(true);

    hbox->addWidget(title);
    hbox->addStretch(1);
    hbox->addWidget(btnDesktop);
    hbox->addWidget(btnDownload);
    hbox->addWidget(btnHome);
    vbox->addWidget(header);

    // ---- 路径栏 ----
    auto* navRow = new QWidget(this);
    auto* nhbox = new QHBoxLayout(navRow);
    nhbox->setContentsMargins(4, 2, 4, 4);
    nhbox->setSpacing(2);

    btnUp_ = new QPushButton(navRow);
    btnUp_->setIcon(appIcon(QStringLiteral("go-up")));
    btnUp_->setIconSize(QSize(14, 14));
    btnUp_->setFixedSize(26, 26);
    btnUp_->setToolTip(tr("上一级本地目录"));

    pathEdit_ = new QLineEdit(navRow);
    pathEdit_->setPlaceholderText(tr("输入本地路径并按回车"));

    btnRefresh_ = new QPushButton(navRow);
    btnRefresh_->setIcon(appIcon(QStringLiteral("refresh")));
    btnRefresh_->setIconSize(QSize(14, 14));
    btnRefresh_->setFixedSize(26, 26);
    btnRefresh_->setToolTip(tr("刷新本地目录"));

    nhbox->addWidget(btnUp_);
    nhbox->addWidget(pathEdit_, 1);
    nhbox->addWidget(btnRefresh_);
    vbox->addWidget(navRow);

    // ---- 文件检索栏 ----
    auto* filterRow = new QWidget(this);
    auto* fhbox = new QHBoxLayout(filterRow);
    fhbox->setContentsMargins(4, 0, 4, 4);
    fhbox->setSpacing(4);
    filterEdit_ = new QLineEdit(filterRow);
    filterEdit_->setPlaceholderText(tr("过滤当前目录；回车或点「递归」搜索子目录..."));
    filterEdit_->setClearButtonEnabled(true);
    filterEdit_->addAction(appIcon(QStringLiteral("search")), QLineEdit::LeadingPosition);
    btnFind_ = new QPushButton(tr("递归"), filterRow);
    btnFind_->setToolTip(tr("递归检索当前本地目录及其子目录（Enter）"));
    btnFind_->setFixedHeight(26);
    fhbox->addWidget(filterEdit_, 1);
    fhbox->addWidget(btnFind_);
    vbox->addWidget(filterRow);
    connect(filterEdit_, &QLineEdit::textChanged, this, [this](const QString& text) {
        applyNameFilter();
        if (text.trimmed().isEmpty() && searchPanel_ != nullptr) {
            searchPanel_->setVisible(false);
            searchList_->clear();
        }
    });
    connect(filterEdit_, &QLineEdit::returnPressed, this, &LocalFilePanel::runRecursiveSearch);
    connect(btnFind_, &QPushButton::clicked, this, &LocalFilePanel::runRecursiveSearch);

    // ---- 递归检索结果面板 ----
    searchPanel_ = new QWidget(this);
    auto* srVBox = new QVBoxLayout(searchPanel_);
    srVBox->setContentsMargins(4, 0, 4, 4);
    srVBox->setSpacing(2);
    auto* srHeaderRow = new QHBoxLayout();
    srHeaderRow->setContentsMargins(0, 0, 0, 0);
    searchHeader_ = new QLabel(searchPanel_);
    searchHeader_->setStyleSheet(QStringLiteral("color: #475569; font-size: 11px;"));
    auto* btnCloseSr = new QPushButton(searchPanel_);
    btnCloseSr->setIcon(appIcon(QStringLiteral("close")));
    btnCloseSr->setIconSize(QSize(12, 12));
    btnCloseSr->setFixedSize(20, 20);
    btnCloseSr->setFlat(true);
    btnCloseSr->setToolTip(tr("关闭递归检索结果"));
    srHeaderRow->addWidget(searchHeader_, 1);
    srHeaderRow->addWidget(btnCloseSr);
    srVBox->addLayout(srHeaderRow);
    searchList_ = new QListWidget(searchPanel_);
    searchList_->setUniformItemSizes(true);
    searchList_->setMaximumHeight(180);
    srVBox->addWidget(searchList_);
    searchPanel_->setVisible(false);
    vbox->addWidget(searchPanel_);
    connect(btnCloseSr, &QPushButton::clicked, this, [this] {
        searchPanel_->setVisible(false);
        searchList_->clear();
    });
    connect(searchList_, &QListWidget::itemActivated, this,
            &LocalFilePanel::onSearchResultActivated);

    // ---- QFileSystemModel（中文化 + 与右栏统一格式）+ 视图 ----
    model_ = new LocalizedFileSystemModel(this);
    model_->setFilter(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::AllDirs | QDir::Hidden);
    model_->setReadOnly(true);
    model_->setNameFilterDisables(false);
    model_->setRootPath(QString());

    auto* dropView = new LocalDropTreeView(this);
    dropView->onRemoteDrop = [this](const QByteArray& payload) {
        emit remoteItemsDropped(payload, currentPath_);
    };
    view_ = dropView;
    view_->setModel(model_);
    view_->setSelectionBehavior(QAbstractItemView::SelectRows);
    view_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    view_->setUniformRowHeights(true);
    view_->setAlternatingRowColors(true);
    view_->setSortingEnabled(true);
    view_->sortByColumn(0, Qt::AscendingOrder);
    view_->setDragEnabled(true);
    view_->setAcceptDrops(true);
    view_->setDropIndicatorShown(true);
    view_->setDragDropMode(QAbstractItemView::DragDrop);
    view_->setDefaultDropAction(Qt::CopyAction);
    view_->setContextMenuPolicy(Qt::CustomContextMenu);
    view_->header()->setStretchLastSection(false);
    view_->header()->setSectionResizeMode(0, QHeaderView::Interactive);
    view_->header()->setSectionResizeMode(1, QHeaderView::Interactive);
    view_->setColumnHidden(2, true);
    view_->setColumnHidden(3, true);
    dropView->applyCompactColumns();
    vbox->addWidget(view_, 1);

    connect(btnUp_, &QPushButton::clicked, this, &LocalFilePanel::goUp);
    connect(btnRefresh_, &QPushButton::clicked, this, &LocalFilePanel::refresh);
    connect(pathEdit_, &QLineEdit::returnPressed, this, &LocalFilePanel::onPathEntered);
    connect(btnDesktop, &QPushButton::clicked, this, [this] {
        setCurrentPath(QStandardPaths::writableLocation(QStandardPaths::DesktopLocation));
    });
    connect(btnDownload, &QPushButton::clicked, this, [this] {
        setCurrentPath(QStandardPaths::writableLocation(QStandardPaths::DownloadLocation));
    });
    connect(btnHome, &QPushButton::clicked, this, [this] {
        setCurrentPath(QStandardPaths::writableLocation(QStandardPaths::HomeLocation));
    });
    connect(view_, &QAbstractItemView::activated, this, &LocalFilePanel::onActivated);
    connect(view_, &QTreeView::customContextMenuRequested, this, &LocalFilePanel::showContextMenu);
}

QString LocalFilePanel::currentPath() const { return currentPath_; }

void LocalFilePanel::applyNameFilter() {
    if (model_ == nullptr || filterEdit_ == nullptr) {
        return;
    }
    const QString query = filterEdit_->text().trimmed();
    if (query.isEmpty()) {
        model_->setNameFilters({});
    } else {
        model_->setNameFilters({QStringLiteral("*%1*").arg(query)});
    }
    model_->setNameFilterDisables(false);
}

void LocalFilePanel::runRecursiveSearch() {
    if (currentPath_.isEmpty() || filterEdit_ == nullptr || searchList_ == nullptr) {
        return;
    }
    const QString keyword = filterEdit_->text().trimmed();
    if (keyword.isEmpty()) {
        searchPanel_->setVisible(false);
        searchList_->clear();
        return;
    }

    searchList_->clear();
    const QDir baseDir(currentPath_);
    constexpr int kMaxResults = 300;
    constexpr int kMaxDepth = 8;
    int count = 0;

    QDirIterator it(currentPath_,
                    QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::NoSymLinks,
                    QDirIterator::Subdirectories);
    while (it.hasNext() && count < kMaxResults) {
        const QString fullPath = it.next();
        const QString rel = baseDir.relativeFilePath(fullPath);
        if (rel.count(QLatin1Char('/')) >= kMaxDepth) {
            continue;
        }
        const QFileInfo fi = it.fileInfo();
        if (!fi.fileName().contains(keyword, Qt::CaseInsensitive)) {
            continue;
        }
        const QIcon icon = fi.isDir() ? appIcon(QStringLiteral("folder"))
                                      : appIcon(fileIconNameForFileName(fi.fileName()));
        auto* item = new QListWidgetItem(icon, rel, searchList_);
        item->setData(Qt::UserRole, fullPath);
        item->setData(Qt::UserRole + 1, fi.isDir());
        item->setToolTip(QDir::toNativeSeparators(fullPath));
        ++count;
    }

    if (count == 0) {
        searchHeader_->setText(tr("未找到匹配「%1」的本地条目").arg(keyword));
    } else {
        const QString suffix = (count >= kMaxResults) ? tr("（已达 300 条上限）") : QString();
        searchHeader_->setText(
            tr("递归检索「%1」：%2 条%3 — 双击跳转/打开").arg(keyword).arg(count).arg(suffix));
    }
    searchPanel_->setVisible(true);
}

void LocalFilePanel::onSearchResultActivated(QListWidgetItem* item) {
    if (item == nullptr) {
        return;
    }
    const QString fullPath = item->data(Qt::UserRole).toString();
    const bool isDir = item->data(Qt::UserRole + 1).toBool();
    if (fullPath.isEmpty()) {
        return;
    }
    if (isDir) {
        setCurrentPath(fullPath);
    } else {
        const QString parent = QFileInfo(fullPath).absolutePath();
        if (QDir(parent).exists()) {
            setCurrentPath(parent);
        }
        emit fileActivated(fullPath);
    }
}

void LocalFilePanel::setCurrentPath(const QString& path) {
    if (path.isEmpty()) {
        return;
    }
    const QDir dir(path);
    if (!dir.exists()) {
        return;
    }
    const QString cleaned = QDir::cleanPath(dir.absolutePath());
    currentPath_ = cleaned;
    const QModelIndex rootIdx = model_->setRootPath(cleaned);
    view_->setRootIndex(rootIdx);
    pathEdit_->setText(QDir::toNativeSeparators(cleaned));
}

void LocalFilePanel::goUp() {
    QDir dir(currentPath_);
    if (dir.cdUp()) {
        setCurrentPath(dir.absolutePath());
    }
}

void LocalFilePanel::refresh() {
    if (currentPath_.isEmpty()) {
        return;
    }
    // QFileSystemModel 对相同路径重复调用 setRootPath() 不会清缓存/重新 stat；
    // 下载文件以 trunc 创建 0 字节后写入，Windows 上常被缓存为 "0 字节 / Empty document"。
    // 重建模型确保强制重新扫描磁盘上的真实文件大小与类型。
    const int sortCol = view_->header()->sortIndicatorSection();
    const Qt::SortOrder sortOrder = view_->header()->sortIndicatorOrder();

    auto* fresh = new LocalizedFileSystemModel(this);
    fresh->setFilter(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::AllDirs | QDir::Hidden);
    fresh->setReadOnly(true);
    fresh->setNameFilterDisables(false);
    const QModelIndex rootIdx = fresh->setRootPath(currentPath_);

    QFileSystemModel* old = model_;
    model_ = fresh;
    applyNameFilter();
    view_->setModel(fresh);
    view_->setRootIndex(rootIdx);
    view_->header()->setStretchLastSection(false);
    view_->header()->setSectionResizeMode(0, QHeaderView::Interactive);
    view_->header()->setSectionResizeMode(1, QHeaderView::Interactive);
    if (auto* dropView = static_cast<LocalDropTreeView*>(view_)) {
        dropView->applyCompactColumns();
    }
    view_->sortByColumn(sortCol, sortOrder);
    if (old != nullptr) {
        old->deleteLater();
    }
}

QStringList LocalFilePanel::selectedPaths() const {
    QStringList result;
    const QItemSelectionModel* sel = view_->selectionModel();
    if (sel == nullptr) {
        return result;
    }
    std::set<int> seenRows;
    for (const QModelIndex& idx : sel->selectedIndexes()) {
        if (idx.column() != 0 || !seenRows.insert(idx.row()).second) {
            continue;
        }
        const QString p = model_->filePath(idx);
        if (!p.isEmpty()) {
            result.push_back(p);
        }
    }
    return result;
}

void LocalFilePanel::setBackgroundTheme(const QColor& baseColor, const QString& imagePath,
                                        int opacityPercent) {
    bgColor_ = baseColor;
    bgOpacity_ = std::clamp(opacityPercent, 0, 100);
    bgPixmap_ = imagePath.trimmed().isEmpty() ? QPixmap() : QPixmap(imagePath.trimmed());
    const bool hasImg = !bgPixmap_.isNull() && bgOpacity_ > 0;
    if (view_ != nullptr) {
        view_->setStyleSheet(hasImg ? QStringLiteral("QTreeView { background: transparent; }")
                                    : QString());
        view_->viewport()->setAutoFillBackground(!hasImg);
    }
    update();
}

void LocalFilePanel::paintEvent(QPaintEvent* event) {
    if (!bgPixmap_.isNull() && bgOpacity_ > 0) {
        QPainter p(this);
        paintCoverBackground(p, rect(),
                             bgColor_.isValid() ? bgColor_ : palette().color(QPalette::Base),
                             bgPixmap_, bgOpacity_);
        return;
    }
    QWidget::paintEvent(event);
}

void LocalFilePanel::onActivated(const QModelIndex& index) {
    if (!index.isValid()) {
        return;
    }
    const QFileInfo fi = model_->fileInfo(index);
    if (fi.isDir()) {
        setCurrentPath(fi.absoluteFilePath());
    } else if (fi.isFile()) {
        emit fileActivated(fi.absoluteFilePath());
    }
}

void LocalFilePanel::onPathEntered() {
    const QString input = pathEdit_->text().trimmed();
    if (input.isEmpty()) {
        return;
    }
    const QDir dir(input);
    if (dir.exists()) {
        setCurrentPath(dir.absolutePath());
    } else {
        pathEdit_->setText(QDir::toNativeSeparators(currentPath_));
    }
}

void LocalFilePanel::showContextMenu(const QPoint& pos) {
    const QModelIndex hit = view_->indexAt(pos);
    if (hit.isValid() && view_->selectionModel() != nullptr &&
        !view_->selectionModel()->isSelected(hit)) {
        view_->selectionModel()->select(hit, QItemSelectionModel::ClearAndSelect |
                                                 QItemSelectionModel::Rows);
    }

    const QStringList paths = selectedPaths();
    const bool singleFile = paths.size() == 1 && QFileInfo(paths.front()).isFile();
    QMenu menu(this);
    QAction* actPreview = menu.addAction(tr("在右侧打开 / 预览"));
    actPreview->setEnabled(singleFile);
    menu.addSeparator();
    QAction* actUpload = menu.addAction(tr("上传到远端当前目录 (Ctrl+U)"));
    actUpload->setEnabled(!paths.isEmpty());
    QAction* actOpenDir = menu.addAction(tr("在系统文件管理器中打开"));
    menu.addSeparator();
    QAction* actRefresh = menu.addAction(tr("刷新"));

    QAction* chosen = menu.exec(view_->viewport()->mapToGlobal(pos));
    if (chosen == actPreview && singleFile) {
        emit fileActivated(paths.front());
    } else if (chosen == actUpload) {
        emit uploadRequested(paths);
    } else if (chosen == actOpenDir) {
        QDesktopServices::openUrl(QUrl::fromLocalFile(currentPath_));
    } else if (chosen == actRefresh) {
        refresh();
    }
}

} // namespace sshfm::ui
