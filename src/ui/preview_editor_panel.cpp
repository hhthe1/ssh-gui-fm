#include "ui/preview_editor_panel.hpp"
#include "ui/code_editor.hpp"
#include "ui/icon_theme.hpp"
#include "ui/theme.hpp"
#include "ui/syntax_highlighter.hpp"

#include <QApplication>
#include <QBuffer>
#include <QEvent>
#include <QFileInfo>
#include <QFont>
#include <QFrame>
#include <QHBoxLayout>
#include <QImageReader>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollArea>
#include <QShortcut>
#include <QStackedWidget>
#include <QTabBar>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextEdit>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace sshfm::ui {

namespace {

constexpr int kTabPageMessage = 0;
constexpr int kTabPageText = 1;
constexpr int kTabPageImage = 2;

QPixmap makeCheckerboardTile() {
    QPixmap pm(16, 16);
    pm.fill(QColor(QStringLiteral("#FFFFFF")));
    QPainter p(&pm);
    const QColor grey(QStringLiteral("#E2E8F0"));
    p.fillRect(0, 0, 8, 8, grey);
    p.fillRect(8, 8, 8, 8, grey);
    return pm;
}

QString tabShortName(const PreviewTarget& target) {
    const QString base = QFileInfo(target.displayPath).fileName();
    return base.isEmpty() ? target.displayPath : base;
}

} // namespace

PreviewEditorPanel::PreviewEditorPanel(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("PreviewEditorPanel"));
    setupUi();
    updateChromeTheme();
    updateHeader();
    updateStatusBar(1, 1, 0);
}

void PreviewEditorPanel::setupUi() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    // ---- 顶部 VS Code 风格标签栏 ----
    tabBar_ = new QTabBar(this);
    tabBar_->setObjectName(QStringLiteral("EditorTabBar"));
    tabBar_->setTabsClosable(true);
    tabBar_->setMovable(true);
    tabBar_->setExpanding(false);
    tabBar_->setDocumentMode(true);
    tabBar_->setUsesScrollButtons(true);
    tabBar_->setElideMode(Qt::ElideMiddle);
    tabBar_->setIconSize(QSize(14, 14));
    tabBar_->setContextMenuPolicy(Qt::CustomContextMenu);
    tabBar_->installEventFilter(this);
    tabBar_->setVisible(false);
    root->addWidget(tabBar_);

    tabDivider_ = new QFrame(this);
    tabDivider_->setFixedHeight(1);
    tabDivider_->setFrameShape(QFrame::NoFrame);
    tabDivider_->setVisible(false);
    root->addWidget(tabDivider_);

    // ---- 头部栏 ----
    headerWidget_ = new QWidget(this);
    headerWidget_->setFixedHeight(40);
    auto* hbox = new QHBoxLayout(headerWidget_);
    hbox->setContentsMargins(12, 4, 10, 4);
    hbox->setSpacing(6);

    fileIconLabel_ = new QLabel(headerWidget_);
    fileIconLabel_->setFixedSize(18, 18);
    fileIconLabel_->setAlignment(Qt::AlignCenter);
    fileIconLabel_->setVisible(false);
    hbox->addWidget(fileIconLabel_);

    sourceBadge_ = new QLabel(headerWidget_);
    sourceBadge_->setVisible(false);
    hbox->addWidget(sourceBadge_);

    pathLabel_ = new QLabel(tr("代码编辑 / 预览"), headerWidget_);
    QFont pf = pathLabel_->font();
    pf.setPointSize(9);
    pf.setWeight(QFont::DemiBold);
    pathLabel_->setFont(pf);
    pathLabel_->setMinimumWidth(60);
    pathLabel_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    hbox->addWidget(pathLabel_, 1);

    dirtyLabel_ = new QLabel(tr("● 未保存"), headerWidget_);
    dirtyLabel_->setVisible(false);
    hbox->addWidget(dirtyLabel_);

    metaLabel_ = new QLabel(headerWidget_);
    metaLabel_->setVisible(false);
    hbox->addWidget(metaLabel_);

    btnWrap_ = new QToolButton(headerWidget_);
    btnWrap_->setIcon(appIcon(QStringLiteral("wrap")));
    btnWrap_->setIconSize(QSize(15, 15));
    btnWrap_->setCheckable(true);
    btnWrap_->setChecked(false);
    btnWrap_->setToolTip(tr("切换自动换行"));
    hbox->addWidget(btnWrap_);

    btnFind_ = new QToolButton(headerWidget_);
    btnFind_->setIcon(appIcon(QStringLiteral("search")));
    btnFind_->setIconSize(QSize(15, 15));
    btnFind_->setToolTip(tr("在当前标签中查找 (Ctrl+F)"));
    hbox->addWidget(btnFind_);

    btnTheme_ = new QToolButton(headerWidget_);
    btnTheme_->setIcon(appIcon(QStringLiteral("moon")));
    btnTheme_->setIconSize(QSize(15, 15));
    btnTheme_->setCheckable(true);
    btnTheme_->setChecked(false);
    btnTheme_->setToolTip(tr("切换编辑器深色 / 浅色主题"));
    hbox->addWidget(btnTheme_);

    btnFit_ = new QToolButton(headerWidget_);
    btnFit_->setText(tr("适应"));
    btnFit_->setCheckable(true);
    btnFit_->setChecked(true);
    btnFit_->setToolTip(tr("适应窗口大小"));
    hbox->addWidget(btnFit_);

    btnZoomOut_ = new QToolButton(headerWidget_);
    btnZoomOut_->setText(QStringLiteral("−"));
    btnZoomOut_->setToolTip(tr("缩小"));
    hbox->addWidget(btnZoomOut_);

    btnZoomIn_ = new QToolButton(headerWidget_);
    btnZoomIn_->setText(QStringLiteral("+"));
    btnZoomIn_->setToolTip(tr("放大"));
    hbox->addWidget(btnZoomIn_);

    btnZoom100_ = new QToolButton(headerWidget_);
    btnZoom100_->setText(QStringLiteral("100%"));
    btnZoom100_->setToolTip(tr("原始尺寸"));
    hbox->addWidget(btnZoom100_);

    btnSave_ = new QPushButton(tr("保存"), headerWidget_);
    btnSave_->setIcon(appIcon(QStringLiteral("save")));
    btnSave_->setIconSize(QSize(14, 14));
    btnSave_->setToolTip(tr("保存当前文件 (Ctrl+S)"));
    hbox->addWidget(btnSave_);

    btnReload_ = new QPushButton(tr("重载"), headerWidget_);
    btnReload_->setIcon(appIcon(QStringLiteral("refresh")));
    btnReload_->setIconSize(QSize(14, 14));
    btnReload_->setToolTip(tr("重新读取当前文件"));
    hbox->addWidget(btnReload_);

    btnClose_ = new QPushButton(headerWidget_);
    btnClose_->setIcon(appIcon(QStringLiteral("close")));
    btnClose_->setIconSize(QSize(14, 14));
    btnClose_->setFlat(true);
    btnClose_->setToolTip(tr("关闭当前标签 (Ctrl+W)"));
    hbox->addWidget(btnClose_);

    root->addWidget(headerWidget_);

    headerDivider_ = new QFrame(this);
    headerDivider_->setFixedHeight(1);
    headerDivider_->setFrameShape(QFrame::NoFrame);
    root->addWidget(headerDivider_);

    // ---- 可折叠文本查找栏（Ctrl+F）----
    findBar_ = new QWidget(this);
    auto* fbox = new QHBoxLayout(findBar_);
    fbox->setContentsMargins(10, 5, 10, 5);
    fbox->setSpacing(4);
    findEdit_ = new QLineEdit(findBar_);
    findEdit_->setPlaceholderText(tr("查找文本（Enter 下一个 / Shift+Enter 上一个 / Esc 关闭）"));
    findEdit_->setClearButtonEnabled(true);
    findEdit_->addAction(appIcon(QStringLiteral("search")), QLineEdit::LeadingPosition);
    fbox->addWidget(findEdit_, 1);

    findCountLabel_ = new QLabel(findBar_);
    findCountLabel_->setMinimumWidth(52);
    findCountLabel_->setAlignment(Qt::AlignCenter);
    fbox->addWidget(findCountLabel_);

    btnFindCase_ = new QToolButton(findBar_);
    btnFindCase_->setText(QStringLiteral("Aa"));
    btnFindCase_->setCheckable(true);
    btnFindCase_->setToolTip(tr("区分大小写"));
    fbox->addWidget(btnFindCase_);

    btnFindPrev_ = new QToolButton(findBar_);
    btnFindPrev_->setIcon(appIcon(QStringLiteral("chevron-up")));
    btnFindPrev_->setToolTip(tr("上一个 (Shift+Enter)"));
    fbox->addWidget(btnFindPrev_);

    btnFindNext_ = new QToolButton(findBar_);
    btnFindNext_->setIcon(appIcon(QStringLiteral("chevron-down")));
    btnFindNext_->setToolTip(tr("下一个 (Enter)"));
    fbox->addWidget(btnFindNext_);

    btnFindClose_ = new QToolButton(findBar_);
    btnFindClose_->setIcon(appIcon(QStringLiteral("close")));
    btnFindClose_->setToolTip(tr("关闭查找栏 (Esc)"));
    fbox->addWidget(btnFindClose_);

    findBar_->setVisible(false);
    root->addWidget(findBar_);

    // ---- 内容堆栈 ----
    stack_ = new QStackedWidget(this);

    emptyPage_ = new QWidget(stack_);
    auto* ebox = new QVBoxLayout(emptyPage_);
    ebox->setAlignment(Qt::AlignCenter);
    ebox->setSpacing(10);
    emptyIconLabel_ = new QLabel(emptyPage_);
    emptyIconLabel_->setPixmap(appIcon(QStringLiteral("file-code")).pixmap(48, 48));
    emptyIconLabel_->setAlignment(Qt::AlignCenter);
    ebox->addWidget(emptyIconLabel_);
    emptyTitleLabel_ = new QLabel(tr("选择左侧文件即可在多标签页中编辑或预览"), emptyPage_);
    QFont ef = emptyTitleLabel_->font();
    ef.setPointSize(11);
    ef.setWeight(QFont::DemiBold);
    emptyTitleLabel_->setFont(ef);
    emptyTitleLabel_->setAlignment(Qt::AlignCenter);
    ebox->addWidget(emptyTitleLabel_);
    emptyHintsLabel_ = new QLabel(
        tr("支持 C/C++、Java、Python、JS/TS、Go、Rust、Shell、JSON、YAML、Markdown 等 20+ 语言语法高亮与彩虹括号\n"
           "Ctrl+S 保存  ·  Ctrl+F 查找  ·  Ctrl+W 关闭标签  ·  Ctrl+Tab 切换标签  ·  右上角切换深色 / 浅色主题"),
        emptyPage_);
    emptyHintsLabel_->setAlignment(Qt::AlignCenter);
    emptyHintsLabel_->setWordWrap(true);
    ebox->addWidget(emptyHintsLabel_);
    stack_->addWidget(emptyPage_);

    root->addWidget(stack_, 1);

    // ---- VS Code 风格底部状态栏 ----
    editorStatusBar_ = new QWidget(this);
    editorStatusBar_->setFixedHeight(24);
    auto* sbox = new QHBoxLayout(editorStatusBar_);
    sbox->setContentsMargins(12, 0, 12, 0);
    sbox->setSpacing(12);

    statusCursorLabel_ = new QLabel(editorStatusBar_);
    statusLinesLabel_ = new QLabel(editorStatusBar_);
    statusSelectionLabel_ = new QLabel(editorStatusBar_);
    statusSelectionLabel_->setVisible(false);
    sbox->addWidget(statusCursorLabel_);
    sbox->addWidget(statusLinesLabel_);
    sbox->addWidget(statusSelectionLabel_);
    sbox->addStretch(1);

    statusLangBadge_ = new QLabel(editorStatusBar_);
    statusEncodingLabel_ = new QLabel(QStringLiteral("UTF-8"), editorStatusBar_);
    statusEolLabel_ = new QLabel(QStringLiteral("LF"), editorStatusBar_);
    statusIndentLabel_ = new QLabel(tr("4 空格"), editorStatusBar_);
    sbox->addWidget(statusLangBadge_);
    sbox->addWidget(statusEncodingLabel_);
    sbox->addWidget(statusEolLabel_);
    sbox->addWidget(statusIndentLabel_);

    editorStatusBar_->setVisible(false);
    root->addWidget(editorStatusBar_);

    // ---- 信号 ----
    connect(tabBar_, &QTabBar::currentChanged, this, &PreviewEditorPanel::switchToTabIndex);
    connect(tabBar_, &QTabBar::tabCloseRequested, this, [this](int idx) {
        if (idx >= 0 && idx < static_cast<int>(tabs_.size())) {
            closeTab(tabs_[static_cast<std::size_t>(idx)]->id, true);
        }
    });
    connect(tabBar_, &QTabBar::tabMoved, this, &PreviewEditorPanel::syncTabOrderFromBar);
    connect(tabBar_, &QTabBar::customContextMenuRequested, this,
            &PreviewEditorPanel::showTabContextMenu);

    connect(btnWrap_, &QToolButton::toggled, this, [this](bool on) {
        if (TabEntry* tab = activeTab()) {
            tab->textEdit->setLineWrapMode(on ? QPlainTextEdit::WidgetWidth
                                              : QPlainTextEdit::NoWrap);
        }
    });
    connect(btnTheme_, &QToolButton::toggled, this, [this](bool dark) {
        setDarkTheme(dark);
        emit themeChanged(dark);
    });
    connect(btnFit_, &QToolButton::toggled, this, [this](bool on) {
        if (TabEntry* tab = activeTab()) {
            tab->fitToWindow = on;
            if (on) {
                tab->zoomFactor = 1.0;
            }
            updateImageDisplay(tab);
        }
    });
    connect(btnZoomOut_, &QToolButton::clicked, this, [this] {
        if (TabEntry* tab = activeTab()) {
            tab->fitToWindow = false;
            btnFit_->setChecked(false);
            tab->zoomFactor = std::max(0.1, tab->zoomFactor * 0.8);
            updateImageDisplay(tab);
        }
    });
    connect(btnZoomIn_, &QToolButton::clicked, this, [this] {
        if (TabEntry* tab = activeTab()) {
            tab->fitToWindow = false;
            btnFit_->setChecked(false);
            tab->zoomFactor = std::min(8.0, tab->zoomFactor * 1.25);
            updateImageDisplay(tab);
        }
    });
    connect(btnZoom100_, &QToolButton::clicked, this, [this] {
        if (TabEntry* tab = activeTab()) {
            tab->fitToWindow = false;
            btnFit_->setChecked(false);
            tab->zoomFactor = 1.0;
            updateImageDisplay(tab);
        }
    });
    connect(btnSave_, &QPushButton::clicked, this, &PreviewEditorPanel::saveRequested);
    connect(btnReload_, &QPushButton::clicked, this, &PreviewEditorPanel::reloadRequested);
    connect(btnClose_, &QPushButton::clicked, this, [this] {
        if (TabEntry* tab = activeTab()) {
            closeTab(tab->id, true);
        }
    });

    // 快捷键（作用域为本面板及其子控件）
    auto* saveSc = new QShortcut(QKeySequence::Save, this);
    saveSc->setContext(Qt::WidgetWithChildrenShortcut);
    connect(saveSc, &QShortcut::activated, this, [this] {
        if (isTextEditable()) {
            emit saveRequested();
        }
    });
    auto* findSc = new QShortcut(QKeySequence::Find, this);
    findSc->setContext(Qt::WidgetWithChildrenShortcut);
    connect(findSc, &QShortcut::activated, this, [this] {
        if (isTextEditable()) {
            toggleFindBar(true);
        }
    });
    auto* closeTabSc = new QShortcut(QKeySequence(QStringLiteral("Ctrl+W")), this);
    closeTabSc->setContext(Qt::WidgetWithChildrenShortcut);
    connect(closeTabSc, &QShortcut::activated, this, [this] {
        if (TabEntry* tab = activeTab()) {
            closeTab(tab->id, true);
        }
    });
    auto* nextTabSc = new QShortcut(QKeySequence(QStringLiteral("Ctrl+Tab")), this);
    nextTabSc->setContext(Qt::WidgetWithChildrenShortcut);
    connect(nextTabSc, &QShortcut::activated, this, [this] { cycleTab(1); });
    auto* prevTabSc = new QShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+Tab")), this);
    prevTabSc->setContext(Qt::WidgetWithChildrenShortcut);
    connect(prevTabSc, &QShortcut::activated, this, [this] { cycleTab(-1); });

    auto* escSc = new QShortcut(QKeySequence(Qt::Key_Escape), findBar_);
    escSc->setContext(Qt::WidgetWithChildrenShortcut);
    connect(escSc, &QShortcut::activated, this, [this] { toggleFindBar(false); });
    auto* prevFindSc = new QShortcut(QKeySequence(QStringLiteral("Shift+Return")), findEdit_);
    prevFindSc->setContext(Qt::WidgetShortcut);
    connect(prevFindSc, &QShortcut::activated, this, [this] { findNext(false); });

    connect(btnFind_, &QToolButton::clicked, this, [this] {
        toggleFindBar(!findBar_->isVisible());
    });
    connect(findEdit_, &QLineEdit::textChanged, this, [this] { updateFindHighlights(true); });
    connect(findEdit_, &QLineEdit::returnPressed, this, [this] { findNext(true); });
    connect(btnFindCase_, &QToolButton::toggled, this, [this] { updateFindHighlights(true); });
    connect(btnFindPrev_, &QToolButton::clicked, this, [this] { findNext(false); });
    connect(btnFindNext_, &QToolButton::clicked, this, [this] { findNext(true); });
    connect(btnFindClose_, &QToolButton::clicked, this, [this] { toggleFindBar(false); });
}

bool PreviewEditorPanel::eventFilter(QObject* watched, QEvent* event) {
    if (watched == tabBar_ && event->type() == QEvent::MouseButtonRelease) {
        auto* me = static_cast<QMouseEvent*>(event);
        if (me->button() == Qt::MiddleButton) {
            const int idx = tabBar_->tabAt(me->pos());
            if (idx >= 0 && idx < static_cast<int>(tabs_.size())) {
                closeTab(tabs_[static_cast<std::size_t>(idx)]->id, true);
                return true;
            }
        }
    }
    return QWidget::eventFilter(watched, event);
}

// ============================================================================
// 标签管理
// ============================================================================

PreviewEditorPanel::TabEntry* PreviewEditorPanel::activeTab() const noexcept {
    const int idx = tabBar_->currentIndex();
    if (idx < 0 || idx >= static_cast<int>(tabs_.size())) {
        return nullptr;
    }
    return tabs_[static_cast<std::size_t>(idx)].get();
}

PreviewEditorPanel::TabEntry* PreviewEditorPanel::findTab(std::uint64_t tabId) const noexcept {
    for (const auto& t : tabs_) {
        if (t->id == tabId) {
            return t.get();
        }
    }
    return nullptr;
}

int PreviewEditorPanel::tabIndexById(std::uint64_t tabId) const noexcept {
    for (int i = 0; i < static_cast<int>(tabs_.size()); ++i) {
        if (tabs_[static_cast<std::size_t>(i)]->id == tabId) {
            return i;
        }
    }
    return -1;
}

bool PreviewEditorPanel::targetsMatch(const PreviewTarget& a, const PreviewTarget& b) {
    if (a.source == PreviewSource::None || a.source != b.source) {
        return false;
    }
    if (a.source == PreviewSource::Local) {
        return !a.localPath.isEmpty() &&
               a.localPath.compare(b.localPath, Qt::CaseInsensitive) == 0;
    }
    return !a.remotePath.empty() && a.remotePath == b.remotePath;
}

std::uint64_t PreviewEditorPanel::activeTabId() const noexcept {
    const TabEntry* t = activeTab();
    return t ? t->id : 0;
}

std::uint64_t PreviewEditorPanel::findTabForTarget(const PreviewTarget& target) const {
    for (const auto& t : tabs_) {
        if (targetsMatch(t->target, target)) {
            return t->id;
        }
    }
    return 0;
}

bool PreviewEditorPanel::activateTab(std::uint64_t tabId) {
    const int idx = tabIndexById(tabId);
    if (idx < 0) {
        return false;
    }
    tabBar_->setCurrentIndex(idx);
    return true;
}

PreviewEditorPanel::TabEntry* PreviewEditorPanel::createTab(const PreviewTarget& target) {
    auto tab = std::make_unique<TabEntry>();
    tab->id = nextTabId_++;
    tab->target = target;

    tab->page = new QStackedWidget(stack_);

    tab->messageLabel = new QLabel(tab->page);
    tab->messageLabel->setAlignment(Qt::AlignCenter);
    tab->messageLabel->setWordWrap(true);
    tab->messageLabel->setStyleSheet(
        darkTheme_ ? QStringLiteral("background: #1E222A; color: #94A3B8; padding: 24px;")
                   : QStringLiteral("background: #FFFFFF; color: #64748B; padding: 24px;"));
    tab->page->addWidget(tab->messageLabel);

    tab->textEdit = new CodeEditor(tab->page);
    tab->textEdit->setDarkTheme(darkTheme_);
    tab->textEdit->setCustomSurfaceColors(customSurface_, customText_, customAccent_);
    tab->textEdit->setBackgroundImage(editorBgImage_, editorBgOpacity_);
    tab->page->addWidget(tab->textEdit);

    tab->imageScroll = new QScrollArea(tab->page);
    tab->imageScroll->setAlignment(Qt::AlignCenter);
    QPalette imgPal = tab->imageScroll->viewport()->palette();
    imgPal.setBrush(QPalette::Window, QBrush(makeCheckerboardTile()));
    tab->imageScroll->setBackgroundRole(QPalette::Window);
    tab->imageScroll->setStyleSheet(
        QStringLiteral("QScrollArea { border: none; background: #F1F5F9; }"));
    tab->imageLabel = new QLabel(tab->imageScroll);
    tab->imageLabel->setAlignment(Qt::AlignCenter);
    tab->imageLabel->setAutoFillBackground(true);
    tab->imageLabel->setPalette(imgPal);
    tab->imageScroll->setWidget(tab->imageLabel);
    tab->imageScroll->setWidgetResizable(false);
    tab->page->addWidget(tab->imageScroll);

    TabEntry* raw = tab.get();
    const std::uint64_t id = tab->id;
    connect(tab->textEdit, &QPlainTextEdit::modificationChanged, this, [this, id](bool) {
        if (TabEntry* t = findTab(id)) {
            syncTabLabel(*t);
            if (t == activeTab()) {
                updateHeader();
                emit stateChanged();
            }
        }
    });
    connect(tab->textEdit, &CodeEditor::cursorPositionInfoChanged, this,
            [this, id](int line, int col, int sel) {
                if (const TabEntry* t = activeTab(); t && t->id == id) {
                    updateStatusBar(line, col, sel);
                }
            });
    connect(tab->textEdit, &QPlainTextEdit::blockCountChanged, this, [this, id](int) {
        if (const TabEntry* t = activeTab(); t && t->id == id) {
            const QTextCursor c = t->textEdit->textCursor();
            updateStatusBar(c.blockNumber() + 1, c.positionInBlock() + 1,
                            std::abs(c.selectionEnd() - c.selectionStart()));
        }
    });

    stack_->addWidget(tab->page);
    tabs_.push_back(std::move(tab));

    const int newIdx = tabBar_->addTab(tabShortName(target));
    tabBar_->setTabData(newIdx, QVariant::fromValue(static_cast<qulonglong>(id)));
    syncTabLabel(*raw);
    tabBar_->setVisible(true);
    tabDivider_->setVisible(true);
    tabBar_->setCurrentIndex(newIdx);
    switchToTabIndex(newIdx);
    return raw;
}

PreviewEditorPanel::TabEntry* PreviewEditorPanel::ensureTab(std::uint64_t tabId,
                                                            const PreviewTarget& target) {
    if (tabId != 0) {
        if (TabEntry* existing = findTab(tabId)) {
            existing->target = target;
            return existing;
        }
    }
    if (const std::uint64_t dupId = findTabForTarget(target); dupId != 0) {
        TabEntry* dup = findTab(dupId);
        activateTab(dupId);
        return dup;
    }
    return createTab(target);
}

void PreviewEditorPanel::switchToTabIndex(int index) {
    if (index < 0 || index >= static_cast<int>(tabs_.size())) {
        stack_->setCurrentWidget(emptyPage_);
        findBar_->setVisible(false);
        updateHeader();
        emit stateChanged();
        return;
    }
    TabEntry* tab = tabs_[static_cast<std::size_t>(index)].get();
    stack_->setCurrentWidget(tab->page);
    if (tab->mode == PreviewMode::Text) {
        btnWrap_->blockSignals(true);
        btnWrap_->setChecked(tab->textEdit->lineWrapMode() == QPlainTextEdit::WidgetWidth);
        btnWrap_->blockSignals(false);
        const QTextCursor c = tab->textEdit->textCursor();
        updateStatusBar(c.blockNumber() + 1, c.positionInBlock() + 1,
                        std::abs(c.selectionEnd() - c.selectionStart()));
        statusLangBadge_->setText(codeLanguageDisplayName(tab->textEdit->language()));
        if (findBar_->isVisible() && !findEdit_->text().isEmpty()) {
            updateFindHighlights(false);
        }
    } else if (tab->mode == PreviewMode::Image) {
        btnFit_->blockSignals(true);
        btnFit_->setChecked(tab->fitToWindow);
        btnFit_->blockSignals(false);
        updateImageDisplay(tab);
        findBar_->setVisible(false);
    } else {
        findBar_->setVisible(false);
    }
    updateHeader();
    emit stateChanged();
}

void PreviewEditorPanel::syncTabLabel(const TabEntry& tab) {
    const int idx = tabIndexById(tab.id);
    if (idx < 0) {
        return;
    }
    const QString base = tabShortName(tab.target);
    const bool dirty = (tab.mode == PreviewMode::Text && tab.textEdit->document()->isModified());
    tabBar_->setTabText(idx, dirty ? (QStringLiteral("● ") + base) : base);

    const QString iconName = (tab.mode == PreviewMode::Image) ? QStringLiteral("file-image")
                                                              : fileIconNameForFileName(base);
    tabBar_->setTabIcon(idx, appIcon(iconName));

    QString srcLabel;
    if (tab.target.source == PreviewSource::Local) {
        srcLabel = tr("[本地] ");
    } else if (tab.target.source == PreviewSource::Remote) {
        srcLabel = tr("[远端] ");
    }
    tabBar_->setTabToolTip(idx, srcLabel + tab.target.displayPath +
                                    (dirty ? tr("（未保存）") : QString()));
}

void PreviewEditorPanel::syncTabOrderFromBar(int from, int to) {
    if (from < 0 || to < 0 || from == to || from >= static_cast<int>(tabs_.size()) ||
        to >= static_cast<int>(tabs_.size())) {
        return;
    }
    auto moved = std::move(tabs_[static_cast<std::size_t>(from)]);
    tabs_.erase(tabs_.begin() + from);
    tabs_.insert(tabs_.begin() + to, std::move(moved));
}

void PreviewEditorPanel::showTabContextMenu(const QPoint& pos) {
    const int idx = tabBar_->tabAt(pos);
    if (idx < 0 || idx >= static_cast<int>(tabs_.size())) {
        return;
    }
    const std::uint64_t clickedId = tabs_[static_cast<std::size_t>(idx)]->id;
    QMenu menu(this);
    QAction* actClose = menu.addAction(tr("关闭"));
    QAction* actCloseOthers = menu.addAction(tr("关闭其他"));
    QAction* actCloseRight = menu.addAction(tr("关闭右侧"));
    menu.addSeparator();
    QAction* actCloseAll = menu.addAction(tr("全部关闭"));
    actCloseOthers->setEnabled(tabs_.size() > 1);
    actCloseRight->setEnabled(idx + 1 < static_cast<int>(tabs_.size()));

    QAction* chosen = menu.exec(tabBar_->mapToGlobal(pos));
    if (chosen == actClose) {
        closeTab(clickedId, true);
    } else if (chosen == actCloseOthers) {
        closeOtherTabs(clickedId);
    } else if (chosen == actCloseRight) {
        closeTabsToRight(clickedId);
    } else if (chosen == actCloseAll) {
        closeAllTabs();
    }
}

void PreviewEditorPanel::closeOtherTabs(std::uint64_t keepId) {
    std::vector<std::uint64_t> ids;
    for (const auto& t : tabs_) {
        if (t->id != keepId) {
            ids.push_back(t->id);
        }
    }
    for (std::uint64_t id : ids) {
        if (!closeTab(id, true)) {
            break;
        }
    }
}

void PreviewEditorPanel::closeTabsToRight(std::uint64_t anchorId) {
    const int idx = tabIndexById(anchorId);
    if (idx < 0) {
        return;
    }
    std::vector<std::uint64_t> ids;
    for (int i = idx + 1; i < static_cast<int>(tabs_.size()); ++i) {
        ids.push_back(tabs_[static_cast<std::size_t>(i)]->id);
    }
    for (std::uint64_t id : ids) {
        if (!closeTab(id, true)) {
            break;
        }
    }
}

void PreviewEditorPanel::closeAllTabs() {
    std::vector<std::uint64_t> ids;
    for (const auto& t : tabs_) {
        ids.push_back(t->id);
    }
    for (std::uint64_t id : ids) {
        if (!closeTab(id, true)) {
            break;
        }
    }
}

void PreviewEditorPanel::cycleTab(int delta) {
    const int count = static_cast<int>(tabs_.size());
    if (count <= 1) {
        return;
    }
    const int next = (tabBar_->currentIndex() + delta + count) % count;
    tabBar_->setCurrentIndex(next);
}

bool PreviewEditorPanel::confirmDiscardTab(const TabEntry& tab, QWidget* parent) {
    if (tab.mode != PreviewMode::Text || !tab.textEdit->document()->isModified()) {
        return true;
    }
    const auto btn = QMessageBox::question(
        parent, tr("未保存的修改"),
        tr("文件「%1」有未保存的修改，是否放弃这些修改？").arg(tab.target.displayPath),
        QMessageBox::Discard | QMessageBox::Cancel, QMessageBox::Cancel);
    return btn == QMessageBox::Discard;
}

bool PreviewEditorPanel::closeTab(std::uint64_t tabId, bool askDiscard) {
    const int idx = tabIndexById(tabId);
    if (idx < 0) {
        return false;
    }
    if (askDiscard && !confirmDiscardTab(*tabs_[static_cast<std::size_t>(idx)], this)) {
        return false;
    }
    QWidget* page = tabs_[static_cast<std::size_t>(idx)]->page;
    tabBar_->blockSignals(true);
    tabBar_->removeTab(idx);
    tabBar_->blockSignals(false);
    tabs_.erase(tabs_.begin() + idx);
    stack_->removeWidget(page);
    page->deleteLater();

    const bool hasAny = !tabs_.empty();
    tabBar_->setVisible(hasAny);
    tabDivider_->setVisible(hasAny);
    if (hasAny) {
        const int nextIdx = std::min(idx, static_cast<int>(tabs_.size()) - 1);
        tabBar_->blockSignals(true);
        tabBar_->setCurrentIndex(nextIdx);
        tabBar_->blockSignals(false);
        switchToTabIndex(nextIdx);
    } else {
        switchToTabIndex(-1);
    }
    return true;
}

bool PreviewEditorPanel::confirmDiscardAllIfDirty(QWidget* parent) {
    for (const auto& t : tabs_) {
        if (!confirmDiscardTab(*t, parent)) {
            return false;
        }
    }
    return true;
}

// ============================================================================
// 公共读写 API
// ============================================================================

PreviewMode PreviewEditorPanel::mode() const noexcept {
    const TabEntry* t = activeTab();
    return t ? t->mode : PreviewMode::Empty;
}

const PreviewTarget& PreviewEditorPanel::currentTarget() const noexcept {
    const TabEntry* t = activeTab();
    return t ? t->target : emptyTarget_;
}

bool PreviewEditorPanel::hasOpenFile() const noexcept {
    const TabEntry* t = activeTab();
    return t != nullptr && t->target.source != PreviewSource::None;
}

bool PreviewEditorPanel::isTextEditable() const noexcept {
    const TabEntry* t = activeTab();
    return t != nullptr && t->mode == PreviewMode::Text;
}

bool PreviewEditorPanel::isDirty() const noexcept {
    const TabEntry* t = activeTab();
    return t != nullptr && t->mode == PreviewMode::Text && t->textEdit->document()->isModified();
}

QPlainTextEdit* PreviewEditorPanel::textEditForTest() const noexcept {
    const TabEntry* t = activeTab();
    return t ? t->textEdit : nullptr;
}

QLabel* PreviewEditorPanel::imageLabelForTest() const noexcept {
    const TabEntry* t = activeTab();
    return t ? t->imageLabel : nullptr;
}

std::uint64_t PreviewEditorPanel::showLoadingTab(const PreviewTarget& target) {
    TabEntry* tab = ensureTab(0, target);
    tab->target = target;
    tab->hadUtf8Bom = false;
    tab->hadCrlf = false;
    tab->image = QImage();
    tab->textEdit->blockSignals(true);
    tab->textEdit->clear();
    tab->textEdit->document()->setModified(false);
    tab->textEdit->setSearchHighlights({});
    tab->textEdit->blockSignals(false);
    tab->messageLabel->setText(tr("正在加载 %1 ...").arg(target.displayPath));
    setTabMode(*tab, PreviewMode::Message);
    syncTabLabel(*tab);
    activateTab(tab->id);
    return tab->id;
}

std::uint64_t PreviewEditorPanel::showMessageInTab(std::uint64_t tabId,
                                                   const QString& message,
                                                   const PreviewTarget& target) {
    if (tabId == 0 && target.source == PreviewSource::None) {
        if (TabEntry* cur = activeTab()) {
            cur->messageLabel->setText(message);
            setTabMode(*cur, PreviewMode::Message);
            return cur->id;
        }
        return 0;
    }
    TabEntry* tab = ensureTab(tabId, target);
    tab->target = target;
    tab->hadUtf8Bom = false;
    tab->hadCrlf = false;
    tab->image = QImage();
    tab->textEdit->blockSignals(true);
    tab->textEdit->clear();
    tab->textEdit->document()->setModified(false);
    tab->textEdit->setSearchHighlights({});
    tab->textEdit->blockSignals(false);
    tab->messageLabel->setText(message);
    setTabMode(*tab, PreviewMode::Message);
    syncTabLabel(*tab);
    return tab->id;
}

bool PreviewEditorPanel::openTextInTab(std::uint64_t tabId, const PreviewTarget& target,
                                       const QByteArray& rawBytes, QString& errorOut) {
    if (looksBinary(rawBytes)) {
        errorOut = tr("检测到二进制文件（含 NUL 字节），不支持文本编辑。");
        showMessageInTab(tabId, errorOut, target);
        return false;
    }
    TabEntry* tab = ensureTab(tabId, target);
    QByteArray payload = rawBytes;
    tab->hadUtf8Bom = payload.startsWith("\xEF\xBB\xBF");
    if (tab->hadUtf8Bom) {
        payload.remove(0, 3);
    }
    tab->hadCrlf = payload.contains("\r\n");

    const QString text = QString::fromUtf8(payload.constData(), payload.size());
    tab->target = target;
    tab->image = QImage();

    tab->textEdit->blockSignals(true);
    tab->textEdit->setSearchHighlights({});
    tab->textEdit->setPlainText(text);
    tab->textEdit->document()->setModified(false);
    tab->textEdit->moveCursor(QTextCursor::Start);
    tab->textEdit->blockSignals(false);

    redetectLanguage(*tab);
    setTabMode(*tab, PreviewMode::Text);
    syncTabLabel(*tab);
    if (tab == activeTab()) {
        updateStatusBar(1, 1, 0);
        statusLangBadge_->setText(codeLanguageDisplayName(tab->textEdit->language()));
        updateHeader();
        emit stateChanged();
    }
    return true;
}

bool PreviewEditorPanel::openImageInTab(std::uint64_t tabId, const PreviewTarget& target,
                                        const QByteArray& rawBytes, QString& errorOut) {
    QByteArray copy = rawBytes;
    QBuffer buf(&copy);
    buf.open(QIODevice::ReadOnly);
    QImageReader reader(&buf);
    reader.setAutoTransform(true);
    QImage img = reader.read();
    if (img.isNull()) {
        errorOut = tr("无法解析图片：%1").arg(reader.errorString());
        showMessageInTab(tabId, errorOut, target);
        return false;
    }

    TabEntry* tab = ensureTab(tabId, target);
    tab->target = target;
    tab->image = std::move(img);
    tab->hadUtf8Bom = false;
    tab->hadCrlf = false;
    tab->fitToWindow = true;
    tab->zoomFactor = 1.0;

    tab->textEdit->blockSignals(true);
    tab->textEdit->clear();
    tab->textEdit->document()->setModified(false);
    tab->textEdit->setSearchHighlights({});
    tab->textEdit->blockSignals(false);

    setTabMode(*tab, PreviewMode::Image);
    updateImageDisplay(tab);
    syncTabLabel(*tab);
    if (tab == activeTab()) {
        btnFit_->blockSignals(true);
        btnFit_->setChecked(true);
        btnFit_->blockSignals(false);
        updateHeader();
        emit stateChanged();
    }
    return true;
}

void PreviewEditorPanel::markTabSaved(std::uint64_t tabId) {
    if (TabEntry* tab = findTab(tabId)) {
        tab->textEdit->document()->setModified(false);
        syncTabLabel(*tab);
        if (tab == activeTab()) {
            updateHeader();
            emit stateChanged();
        }
    }
}

void PreviewEditorPanel::showLoading(const QString& displayPath) {
    PreviewTarget t;
    t.displayPath = displayPath;
    showLoadingTab(t);
}

void PreviewEditorPanel::showMessage(const QString& message, const PreviewTarget& target) {
    showMessageInTab(0, message, target);
}

bool PreviewEditorPanel::openText(const PreviewTarget& target, const QByteArray& rawBytes,
                                  QString& errorOut) {
    return openTextInTab(0, target, rawBytes, errorOut);
}

bool PreviewEditorPanel::openImage(const PreviewTarget& target, const QByteArray& rawBytes,
                                   QString& errorOut) {
    return openImageInTab(0, target, rawBytes, errorOut);
}

void PreviewEditorPanel::clear() {
    while (!tabs_.empty()) {
        (void)closeTab(tabs_.back()->id, false);
    }
}

QByteArray PreviewEditorPanel::encodedTextBytes() const {
    const TabEntry* tab = activeTab();
    if (tab == nullptr || tab->mode != PreviewMode::Text) {
        return {};
    }
    QString text = tab->textEdit->toPlainText();
    if (tab->hadCrlf) {
        text.replace(QLatin1Char('\n'), QStringLiteral("\r\n"));
    }
    QByteArray out = text.toUtf8();
    if (tab->hadUtf8Bom) {
        out.prepend("\xEF\xBB\xBF");
    }
    return out;
}

void PreviewEditorPanel::markSaved() {
    if (TabEntry* tab = activeTab()) {
        markTabSaved(tab->id);
    }
}

bool PreviewEditorPanel::confirmDiscardIfDirty(QWidget* parent) {
    const TabEntry* tab = activeTab();
    return tab ? confirmDiscardTab(*tab, parent) : true;
}

bool PreviewEditorPanel::isImageFileName(const QString& fileName) {
    const int dot = fileName.lastIndexOf(QLatin1Char('.'));
    if (dot < 0 || dot + 1 >= fileName.size()) {
        return false;
    }
    const QString ext = fileName.mid(dot + 1).toLower();
    static const QStringList kExts = {
        QStringLiteral("png"),  QStringLiteral("jpg"),  QStringLiteral("jpeg"),
        QStringLiteral("gif"),  QStringLiteral("bmp"),  QStringLiteral("webp"),
        QStringLiteral("ico"),  QStringLiteral("tif"),  QStringLiteral("tiff"),
        QStringLiteral("svg")};
    return kExts.contains(ext);
}

bool PreviewEditorPanel::looksBinary(const QByteArray& bytes) {
    const qsizetype limit = std::min<qsizetype>(bytes.size(), 8192);
    for (qsizetype i = 0; i < limit; ++i) {
        if (bytes.at(i) == '\0') {
            return true;
        }
    }
    return false;
}

// ============================================================================
// 主题与 UI 更新
// ============================================================================

void PreviewEditorPanel::setDarkTheme(bool dark) {
    darkTheme_ = dark;
    btnTheme_->blockSignals(true);
    btnTheme_->setChecked(dark);
    btnTheme_->setIcon(appIcon(dark ? QStringLiteral("sun") : QStringLiteral("moon")));
    btnTheme_->setToolTip(dark ? tr("切换为浅色主题") : tr("切换为深色主题"));
    btnTheme_->blockSignals(false);
    for (const auto& t : tabs_) {
        t->textEdit->setDarkTheme(dark);
        t->textEdit->setCustomSurfaceColors(customSurface_, customText_, customAccent_);
        t->textEdit->setBackgroundImage(editorBgImage_, editorBgOpacity_);
        t->messageLabel->setStyleSheet(
            dark ? QStringLiteral("background: %1; color: #94A3B8; padding: 24px;")
                       .arg(customSurface_.isValid() ? customSurface_.name()
                                                     : QStringLiteral("#1E222A"))
                 : QStringLiteral("background: %1; color: #64748B; padding: 24px;")
                       .arg(customSurface_.isValid() ? customSurface_.name()
                                                     : QStringLiteral("#FFFFFF")));
    }
    updateChromeTheme();
    if (findBar_->isVisible() && !findEdit_->text().isEmpty()) {
        updateFindHighlights(false);
    }
}

void PreviewEditorPanel::applyThemeSettings(const ThemeSettings& settings) {
    customSurface_ = QColor(settings.surfaceBg);
    customWindow_ = QColor(settings.windowBg);
    customText_ = QColor(settings.textColor);
    customAccent_ = QColor(settings.accentColor);
    editorBgImage_ = settings.editorBgImage;
    editorBgOpacity_ = settings.editorBgOpacity;
    setDarkTheme(isThemeDark(settings));
}

void PreviewEditorPanel::updateChromeTheme() {
    const bool dark = darkTheme_;
    const QColor surf = customSurface_.isValid()
                            ? customSurface_
                            : QColor(dark ? QStringLiteral("#1E222A")
                                          : QStringLiteral("#FFFFFF"));
    const QColor chrome = customWindow_.isValid()
                              ? customWindow_
                              : QColor(dark ? QStringLiteral("#151820")
                                            : QStringLiteral("#F1F5F9"));
    const QColor fg = customText_.isValid()
                          ? customText_
                          : QColor(dark ? QStringLiteral("#E2E8F0")
                                        : QStringLiteral("#0F172A"));
    const QColor accent = customAccent_.isValid()
                              ? customAccent_
                              : QColor(dark ? QStringLiteral("#3B82F6")
                                            : QStringLiteral("#2563EB"));
    const QString divHex = dark ? QStringLiteral("#2A2F3A") : QStringLiteral("#E2E8F0");
    const QString mutedHex = dark ? QStringLiteral("#94A3B8") : QStringLiteral("#64748B");
    tabBar_->setStyleSheet(
        QStringLiteral(
            "QTabBar { background: %1; }"
            "QTabBar::tab { background: %1; color: %2; padding: 6px 12px; "
            "border: none; border-right: 1px solid %3; border-top: 2px solid transparent; }"
            "QTabBar::tab:hover { background: %4; color: %5; }"
            "QTabBar::tab:selected { background: %4; color: %5; "
            "border-top: 2px solid %6; font-weight: 600; }")
            .arg(chrome.name(), mutedHex, divHex, surf.name(), fg.name(), accent.name()));
    tabDivider_->setStyleSheet(QStringLiteral("background: %1;").arg(divHex));
    headerWidget_->setStyleSheet(QStringLiteral("QWidget { background: %1; }").arg(surf.name()));
    headerDivider_->setStyleSheet(QStringLiteral("background: %1;").arg(divHex));
    pathLabel_->setStyleSheet(QStringLiteral("color: %1;").arg(fg.name()));
    dirtyLabel_->setStyleSheet(
        QStringLiteral("color: %1; font-weight: bold;")
            .arg(dark ? QStringLiteral("#FBBF24") : QStringLiteral("#D97706")));
    metaLabel_->setStyleSheet(QStringLiteral("color: %1;").arg(mutedHex));
    findBar_->setStyleSheet(
        QStringLiteral("QWidget { background: %1; border-bottom: 1px solid %2; }")
            .arg(chrome.name(), divHex));
    findCountLabel_->setStyleSheet(QStringLiteral("color: %1; border: none;").arg(mutedHex));
    editorStatusBar_->setStyleSheet(
        QStringLiteral("QWidget { background: %1; border-top: 1px solid %2; color: %3; font-size: 8.5pt; }")
            .arg(chrome.name(), divHex, mutedHex));
    statusLangBadge_->setStyleSheet(
        QStringLiteral("background: %1; color: %2; border-radius: 3px; padding: 1px 6px; font-weight: 600; border: none;")
            .arg(dark ? QStringLiteral("#263147") : QStringLiteral("#EFF6FF"), accent.name()));
    emptyPage_->setStyleSheet(QStringLiteral("QWidget { background: %1; }").arg(surf.name()));
    emptyTitleLabel_->setStyleSheet(QStringLiteral("color: %1;").arg(fg.name()));
    emptyHintsLabel_->setStyleSheet(
        QStringLiteral("color: %1; line-height: 1.6;").arg(mutedHex));
    updateSaveButtonStyle();
}

void PreviewEditorPanel::updateSaveButtonStyle() {
    if (isDirty()) {
        btnSave_->setStyleSheet(QStringLiteral(
            "QPushButton { background: #2563EB; color: #FFFFFF; border: 1px solid #2563EB; "
            "border-radius: 6px; padding: 4px 12px; font-weight: 600; }"
            "QPushButton:hover { background: #1D4ED8; border-color: #1D4ED8; }"));
    } else {
        btnSave_->setStyleSheet(QString());
    }
}

void PreviewEditorPanel::redetectLanguage(TabEntry& tab) {
    const QString firstLine = tab.textEdit->document()->firstBlock().text();
    const CodeLanguage lang = detectCodeLanguage(tab.target.displayPath, firstLine);
    tab.textEdit->setLanguage(lang);
}

void PreviewEditorPanel::setTabMode(TabEntry& tab, PreviewMode mode) {
    tab.mode = mode;
    switch (mode) {
    case PreviewMode::Empty:
    case PreviewMode::Message:
        tab.page->setCurrentIndex(kTabPageMessage);
        break;
    case PreviewMode::Text:
        tab.page->setCurrentIndex(kTabPageText);
        break;
    case PreviewMode::Image:
        tab.page->setCurrentIndex(kTabPageImage);
        break;
    }
    if (&tab == activeTab()) {
        updateHeader();
        emit stateChanged();
    }
}

void PreviewEditorPanel::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    if (TabEntry* tab = activeTab(); tab && tab->mode == PreviewMode::Image && tab->fitToWindow) {
        updateImageDisplay(tab);
    }
}

void PreviewEditorPanel::updateHeader() {
    const TabEntry* tab = activeTab();
    const bool hasTab = (tab != nullptr);
    const bool hasTarget = hasTab && tab->target.source != PreviewSource::None;
    const bool isText = hasTab && tab->mode == PreviewMode::Text;
    const bool isImage = hasTab && tab->mode == PreviewMode::Image;

    if (hasTab) {
        const QString base = tabShortName(tab->target);
        const QString iconName = isImage ? QStringLiteral("file-image")
                                         : fileIconNameForFileName(base);
        fileIconLabel_->setPixmap(appIcon(iconName).pixmap(16, 16));
        fileIconLabel_->setVisible(true);
        pathLabel_->setText(base);
        pathLabel_->setToolTip(tab->target.displayPath);
    } else {
        fileIconLabel_->setVisible(false);
        pathLabel_->setText(tr("代码编辑 / 预览"));
        pathLabel_->setToolTip(QString());
    }

    if (hasTarget && tab->target.source == PreviewSource::Local) {
        sourceBadge_->setText(tr("本地"));
        sourceBadge_->setStyleSheet(
            darkTheme_ ? QStringLiteral("background: #1E3A5F; color: #7DD3FC; border-radius: 4px; padding: 1px 6px; font-size: 8pt; font-weight: 600;")
                       : QStringLiteral("background: #E0F2FE; color: #0369A1; border-radius: 4px; padding: 1px 6px; font-size: 8pt; font-weight: 600;"));
        sourceBadge_->setVisible(true);
    } else if (hasTarget && tab->target.source == PreviewSource::Remote) {
        sourceBadge_->setText(tr("远端"));
        sourceBadge_->setStyleSheet(
            darkTheme_ ? QStringLiteral("background: #14432A; color: #86EFAC; border-radius: 4px; padding: 1px 6px; font-size: 8pt; font-weight: 600;")
                       : QStringLiteral("background: #DCFCE7; color: #15803D; border-radius: 4px; padding: 1px 6px; font-size: 8pt; font-weight: 600;"));
        sourceBadge_->setVisible(true);
    } else {
        sourceBadge_->setVisible(false);
    }

    dirtyLabel_->setVisible(isDirty());
    updateSaveButtonStyle();

    if (isImage && !tab->image.isNull()) {
        metaLabel_->setText(
            QStringLiteral("%1 × %2 px").arg(tab->image.width()).arg(tab->image.height()));
        metaLabel_->setVisible(true);
    } else {
        metaLabel_->setVisible(false);
    }

    btnWrap_->setVisible(isText);
    btnFind_->setVisible(isText);
    btnTheme_->setVisible(isText || !hasTab);
    if (!isText && findBar_ != nullptr) {
        findBar_->setVisible(false);
    }
    btnSave_->setVisible(isText);
    btnSave_->setEnabled(isText);
    editorStatusBar_->setVisible(isText);

    btnFit_->setVisible(isImage);
    btnZoomOut_->setVisible(isImage);
    btnZoomIn_->setVisible(isImage);
    btnZoom100_->setVisible(isImage);

    btnReload_->setVisible(hasTarget);
    btnClose_->setVisible(hasTab);
}

void PreviewEditorPanel::updateStatusBar(int line, int column, int selectedChars) {
    const TabEntry* tab = activeTab();
    if (editorStatusBar_ == nullptr || tab == nullptr) {
        return;
    }
    statusCursorLabel_->setText(tr("行 %1, 列 %2").arg(line).arg(column));
    statusLinesLabel_->setText(tr("共 %1 行").arg(std::max(1, tab->textEdit->blockCount())));
    if (selectedChars > 0) {
        statusSelectionLabel_->setText(tr("已选 %1 字符").arg(selectedChars));
        statusSelectionLabel_->setVisible(true);
    } else {
        statusSelectionLabel_->setVisible(false);
    }
    statusEncodingLabel_->setText(tab->hadUtf8Bom ? QStringLiteral("UTF-8 BOM")
                                                 : QStringLiteral("UTF-8"));
    statusEolLabel_->setText(tab->hadCrlf ? QStringLiteral("CRLF") : QStringLiteral("LF"));
}

void PreviewEditorPanel::updateImageDisplay(TabEntry* tab) {
    if (tab == nullptr || tab->image.isNull()) {
        if (tab) {
            tab->imageLabel->clear();
        }
        return;
    }
    const QPixmap full = QPixmap::fromImage(tab->image);
    if (tab->fitToWindow) {
        const QSize avail = tab->imageScroll->viewport()->size() - QSize(12, 12);
        if (avail.width() > 10 && avail.height() > 10 &&
            (full.width() > avail.width() || full.height() > avail.height())) {
            const QPixmap scaled =
                full.scaled(avail, Qt::KeepAspectRatio, Qt::SmoothTransformation);
            tab->imageLabel->setPixmap(scaled);
            tab->imageLabel->resize(scaled.size());
            return;
        }
        tab->imageLabel->setPixmap(full);
        tab->imageLabel->resize(full.size());
        return;
    }
    const QSize targetSz(std::max(1, static_cast<int>(full.width() * tab->zoomFactor)),
                         std::max(1, static_cast<int>(full.height() * tab->zoomFactor)));
    const QPixmap scaled = full.scaled(targetSz, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    tab->imageLabel->setPixmap(scaled);
    tab->imageLabel->resize(scaled.size());
}

void PreviewEditorPanel::toggleFindBar(bool show) {
    TabEntry* tab = activeTab();
    if (findBar_ == nullptr) {
        return;
    }
    if (!show || tab == nullptr || tab->mode != PreviewMode::Text) {
        findBar_->setVisible(false);
        if (tab != nullptr) {
            tab->textEdit->setSearchHighlights({});
            if (tab->mode == PreviewMode::Text) {
                tab->textEdit->setFocus();
            }
        }
        findCountLabel_->clear();
        findCurrentIndex_ = -1;
        findTotalCount_ = 0;
        return;
    }
    findBar_->setVisible(true);
    const QString sel = tab->textEdit->textCursor().selectedText();
    if (!sel.isEmpty() && !sel.contains(QChar(0x2029))) {
        findEdit_->setText(sel);
    }
    findEdit_->setFocus();
    findEdit_->selectAll();
    updateFindHighlights(true);
}

void PreviewEditorPanel::updateFindHighlights(bool jumpToNearest) {
    TabEntry* tab = activeTab();
    if (tab == nullptr || tab->mode != PreviewMode::Text) {
        findCountLabel_->clear();
        return;
    }
    const QString needle = findEdit_->text();
    QList<QTextEdit::ExtraSelection> extras;
    findTotalCount_ = 0;
    findCurrentIndex_ = -1;

    if (needle.isEmpty()) {
        tab->textEdit->setSearchHighlights({});
        findCountLabel_->clear();
        return;
    }

    QTextDocument::FindFlags flags;
    if (btnFindCase_->isChecked()) {
        flags |= QTextDocument::FindCaseSensitively;
    }
    QTextDocument* doc = tab->textEdit->document();
    QList<QTextCursor> matches;
    QTextCursor scan(doc);
    for (;;) {
        scan = doc->find(needle, scan, flags);
        if (scan.isNull()) {
            break;
        }
        matches.push_back(scan);
        if (matches.size() >= 2000) {
            break;
        }
    }

    findTotalCount_ = static_cast<int>(matches.size());
    if (findTotalCount_ == 0) {
        tab->textEdit->setSearchHighlights({});
        findCountLabel_->setText(tr("无匹配"));
        return;
    }

    if (jumpToNearest) {
        const int curPos = tab->textEdit->textCursor().selectionStart();
        findCurrentIndex_ = 0;
        for (int i = 0; i < findTotalCount_; ++i) {
            if (matches[i].selectionStart() >= curPos) {
                findCurrentIndex_ = i;
                break;
            }
        }
    } else if (findCurrentIndex_ < 0 || findCurrentIndex_ >= findTotalCount_) {
        findCurrentIndex_ = 0;
    }

    const EditorPalette& pal = editorPalette(darkTheme_);
    for (int i = 0; i < findTotalCount_; ++i) {
        QTextEdit::ExtraSelection ex;
        ex.cursor = matches[i];
        ex.format.setBackground(i == findCurrentIndex_ ? pal.findCurrentBg : pal.findAllBg);
        ex.format.setForeground(i == findCurrentIndex_ ? pal.findCurrentFg : pal.findAllFg);
        extras.push_back(ex);
    }
    tab->textEdit->setSearchHighlights(extras);
    tab->textEdit->setTextCursor(matches[findCurrentIndex_]);
    tab->textEdit->ensureCursorVisible();
    findCountLabel_->setText(QStringLiteral("%1 / %2").arg(findCurrentIndex_ + 1).arg(findTotalCount_));
}

void PreviewEditorPanel::findNext(bool forward) {
    TabEntry* tab = activeTab();
    if (tab == nullptr || tab->mode != PreviewMode::Text) {
        return;
    }
    const QString needle = findEdit_->text();
    if (needle.isEmpty()) {
        return;
    }
    QTextDocument::FindFlags flags;
    if (btnFindCase_->isChecked()) {
        flags |= QTextDocument::FindCaseSensitively;
    }
    QTextDocument* doc = tab->textEdit->document();
    QList<QTextCursor> matches;
    QTextCursor scan(doc);
    for (;;) {
        scan = doc->find(needle, scan, flags);
        if (scan.isNull()) {
            break;
        }
        matches.push_back(scan);
        if (matches.size() >= 2000) {
            break;
        }
    }
    findTotalCount_ = static_cast<int>(matches.size());
    if (findTotalCount_ == 0) {
        tab->textEdit->setSearchHighlights({});
        findCountLabel_->setText(tr("无匹配"));
        findCurrentIndex_ = -1;
        return;
    }

    const int curPos = tab->textEdit->textCursor().selectionStart();
    if (findCurrentIndex_ < 0 || findCurrentIndex_ >= findTotalCount_) {
        findCurrentIndex_ = 0;
        for (int i = 0; i < findTotalCount_; ++i) {
            if (matches[i].selectionStart() >= curPos) {
                findCurrentIndex_ = i;
                break;
            }
        }
    } else {
        findCurrentIndex_ = forward ? ((findCurrentIndex_ + 1) % findTotalCount_)
                                    : ((findCurrentIndex_ - 1 + findTotalCount_) % findTotalCount_);
    }

    const EditorPalette& pal = editorPalette(darkTheme_);
    QList<QTextEdit::ExtraSelection> extras;
    for (int i = 0; i < findTotalCount_; ++i) {
        QTextEdit::ExtraSelection ex;
        ex.cursor = matches[i];
        ex.format.setBackground(i == findCurrentIndex_ ? pal.findCurrentBg : pal.findAllBg);
        ex.format.setForeground(i == findCurrentIndex_ ? pal.findCurrentFg : pal.findAllFg);
        extras.push_back(ex);
    }
    tab->textEdit->setSearchHighlights(extras);
    tab->textEdit->setTextCursor(matches[findCurrentIndex_]);
    tab->textEdit->ensureCursorVisible();
    findCountLabel_->setText(QStringLiteral("%1 / %2").arg(findCurrentIndex_ + 1).arg(findTotalCount_));
}

} // namespace sshfm::ui
