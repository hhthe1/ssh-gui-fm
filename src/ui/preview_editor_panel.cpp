#include "ui/preview_editor_panel.hpp"
#include "ui/code_editor.hpp"
#include "ui/icon_theme.hpp"
#include "ui/syntax_highlighter.hpp"

#include <QApplication>
#include <QBuffer>
#include <QFileInfo>
#include <QFont>
#include <QFrame>
#include <QGraphicsOpacityEffect>
#include <QHBoxLayout>
#include <QImageReader>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPainter>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPropertyAnimation>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollArea>
#include <QShortcut>
#include <QStackedWidget>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextEdit>
#include <QTextOption>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>

namespace sshfm::ui {

namespace {

constexpr int kPageEmpty = 0;
constexpr int kPageMessage = 1;
constexpr int kPageText = 2;
constexpr int kPageImage = 3;

QPixmap makeCheckerboardTile() {
    QPixmap pm(16, 16);
    pm.fill(QColor(QStringLiteral("#FFFFFF")));
    QPainter p(&pm);
    const QColor grey(QStringLiteral("#E2E8F0"));
    p.fillRect(0, 0, 8, 8, grey);
    p.fillRect(8, 8, 8, 8, grey);
    return pm;
}

} // namespace

PreviewEditorPanel::PreviewEditorPanel(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("PreviewEditorPanel"));
    setupUi();
    updateChromeTheme();
    updateHeader();
    updateStatusBar(1, 1, 0);
}

QPlainTextEdit* PreviewEditorPanel::textEditForTest() const noexcept {
    return textEdit_;
}

void PreviewEditorPanel::setupUi() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    // ---- 头部栏 ----
    headerWidget_ = new QWidget(this);
    headerWidget_->setFixedHeight(40);
    auto* hbox = new QHBoxLayout(headerWidget_);
    hbox->setContentsMargins(12, 4, 10, 4);
    hbox->setSpacing(6);

    fileIconLabel_ = new QLabel(headerWidget_);
    fileIconLabel_->setFixedSize(18, 18);
    fileIconLabel_->setScaledContents(false);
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
    btnFind_->setToolTip(tr("在文本中查找 (Ctrl+F)"));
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
    btnClose_->setToolTip(tr("关闭当前文件"));
    hbox->addWidget(btnClose_);

    root->addWidget(headerWidget_);

    // 分隔线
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

    // 0: 美观空状态页
    emptyPage_ = new QWidget(stack_);
    auto* ebox = new QVBoxLayout(emptyPage_);
    ebox->setAlignment(Qt::AlignCenter);
    ebox->setSpacing(10);
    emptyIconLabel_ = new QLabel(emptyPage_);
    emptyIconLabel_->setPixmap(appIcon(QStringLiteral("file-code")).pixmap(48, 48));
    emptyIconLabel_->setAlignment(Qt::AlignCenter);
    ebox->addWidget(emptyIconLabel_);
    emptyTitleLabel_ = new QLabel(tr("选择左侧文件即可开始编辑或预览"), emptyPage_);
    QFont ef = emptyTitleLabel_->font();
    ef.setPointSize(11);
    ef.setWeight(QFont::DemiBold);
    emptyTitleLabel_->setFont(ef);
    emptyTitleLabel_->setAlignment(Qt::AlignCenter);
    ebox->addWidget(emptyTitleLabel_);
    emptyHintsLabel_ = new QLabel(
        tr("支持 C/C++、Java、Python、JS/TS、Go、Rust、Shell、JSON、YAML、Markdown 等 20+ 语言语法高亮与彩虹括号\n"
           "Ctrl+S 保存  ·  Ctrl+F 查找  ·  Tab / Shift+Tab 缩进  ·  右上角可切换浅色 / 深色主题"),
        emptyPage_);
    emptyHintsLabel_->setAlignment(Qt::AlignCenter);
    emptyHintsLabel_->setWordWrap(true);
    ebox->addWidget(emptyHintsLabel_);
    stack_->addWidget(emptyPage_);

    // 1: 提示 / 加载 / 错误页
    messageLabel_ = new QLabel(stack_);
    messageLabel_->setAlignment(Qt::AlignCenter);
    messageLabel_->setWordWrap(true);
    messageLabel_->setStyleSheet(QStringLiteral("color: #64748B; padding: 24px;"));
    stack_->addWidget(messageLabel_);

    // 2: 增强型代码编辑器
    textEdit_ = new CodeEditor(stack_);
    stack_->addWidget(textEdit_);

    // 3: 图片预览（透明棋盘格衬底）
    imageScroll_ = new QScrollArea(stack_);
    imageScroll_->setAlignment(Qt::AlignCenter);
    QPalette imgPal = imageScroll_->viewport()->palette();
    imgPal.setBrush(QPalette::Window, QBrush(makeCheckerboardTile()));
    imageScroll_->setBackgroundRole(QPalette::Window);
    imageScroll_->setStyleSheet(QStringLiteral("QScrollArea { border: none; background: #F1F5F9; }"));
    imageLabel_ = new QLabel(imageScroll_);
    imageLabel_->setAlignment(Qt::AlignCenter);
    imageLabel_->setAutoFillBackground(true);
    imageLabel_->setPalette(imgPal);
    imageScroll_->setWidget(imageLabel_);
    imageScroll_->setWidgetResizable(false);
    stack_->addWidget(imageScroll_);

    root->addWidget(stack_, 1);

    // ---- VS Code 风格编辑器底部状态栏 ----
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
    connect(textEdit_, &QPlainTextEdit::modificationChanged, this, [this](bool) {
        updateHeader();
        emit stateChanged();
    });
    connect(textEdit_, &CodeEditor::cursorPositionInfoChanged, this,
            [this](int line, int col, int sel) { updateStatusBar(line, col, sel); });
    connect(textEdit_, &QPlainTextEdit::blockCountChanged, this, [this](int) {
        const QTextCursor c = textEdit_->textCursor();
        updateStatusBar(c.blockNumber() + 1, c.positionInBlock() + 1,
                        std::abs(c.selectionEnd() - c.selectionStart()));
    });
    connect(btnWrap_, &QToolButton::toggled, this, [this](bool on) {
        textEdit_->setLineWrapMode(on ? QPlainTextEdit::WidgetWidth : QPlainTextEdit::NoWrap);
    });
    connect(btnTheme_, &QToolButton::toggled, this, [this](bool dark) {
        setDarkTheme(dark);
        emit themeChanged(dark);
    });
    connect(btnFit_, &QToolButton::toggled, this, [this](bool on) {
        fitToWindow_ = on;
        if (on) {
            zoomFactor_ = 1.0;
        }
        updateImageDisplay();
    });
    connect(btnZoomOut_, &QToolButton::clicked, this, [this] {
        fitToWindow_ = false;
        btnFit_->setChecked(false);
        zoomFactor_ = std::max(0.1, zoomFactor_ * 0.8);
        updateImageDisplay();
    });
    connect(btnZoomIn_, &QToolButton::clicked, this, [this] {
        fitToWindow_ = false;
        btnFit_->setChecked(false);
        zoomFactor_ = std::min(8.0, zoomFactor_ * 1.25);
        updateImageDisplay();
    });
    connect(btnZoom100_, &QToolButton::clicked, this, [this] {
        fitToWindow_ = false;
        btnFit_->setChecked(false);
        zoomFactor_ = 1.0;
        updateImageDisplay();
    });
    connect(btnSave_, &QPushButton::clicked, this, &PreviewEditorPanel::saveRequested);
    connect(btnReload_, &QPushButton::clicked, this, &PreviewEditorPanel::reloadRequested);
    connect(btnClose_, &QPushButton::clicked, this, [this] {
        if (confirmDiscardIfDirty(this)) {
            clear();
        }
    });

    // 面板内局部 Ctrl+S / Ctrl+F / Esc
    auto* saveSc = new QShortcut(QKeySequence::Save, textEdit_);
    saveSc->setContext(Qt::WidgetShortcut);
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
    auto* escSc = new QShortcut(QKeySequence(Qt::Key_Escape), findBar_);
    escSc->setContext(Qt::WidgetWithChildrenShortcut);
    connect(escSc, &QShortcut::activated, this, [this] { toggleFindBar(false); });
    auto* prevSc = new QShortcut(QKeySequence(QStringLiteral("Shift+Return")), findEdit_);
    prevSc->setContext(Qt::WidgetShortcut);
    connect(prevSc, &QShortcut::activated, this, [this] { findNext(false); });

    connect(btnFind_, &QToolButton::clicked, this, [this] {
        toggleFindBar(!findBar_->isVisible());
    });
    connect(findEdit_, &QLineEdit::textChanged, this, [this] {
        updateFindHighlights(true);
    });
    connect(findEdit_, &QLineEdit::returnPressed, this, [this] { findNext(true); });
    connect(btnFindCase_, &QToolButton::toggled, this, [this] {
        updateFindHighlights(true);
    });
    connect(btnFindPrev_, &QToolButton::clicked, this, [this] { findNext(false); });
    connect(btnFindNext_, &QToolButton::clicked, this, [this] { findNext(true); });
    connect(btnFindClose_, &QToolButton::clicked, this, [this] { toggleFindBar(false); });
}

void PreviewEditorPanel::setDarkTheme(bool dark) {
    darkTheme_ = dark;
    btnTheme_->blockSignals(true);
    btnTheme_->setChecked(dark);
    btnTheme_->setIcon(appIcon(dark ? QStringLiteral("sun") : QStringLiteral("moon")));
    btnTheme_->setToolTip(dark ? tr("切换为浅色主题") : tr("切换为深色主题"));
    btnTheme_->blockSignals(false);
    textEdit_->setDarkTheme(dark);
    updateChromeTheme();
    if (findBar_->isVisible() && !findEdit_->text().isEmpty()) {
        updateFindHighlights(false);
    }
}

void PreviewEditorPanel::updateChromeTheme() {
    if (darkTheme_) {
        headerWidget_->setStyleSheet(QStringLiteral("QWidget { background: #191C24; }"));
        headerDivider_->setStyleSheet(QStringLiteral("background: #2A2F3A;"));
        pathLabel_->setStyleSheet(QStringLiteral("color: #E2E8F0;"));
        dirtyLabel_->setStyleSheet(QStringLiteral("color: #FBBF24; font-weight: bold;"));
        metaLabel_->setStyleSheet(QStringLiteral("color: #94A3B8;"));
        findBar_->setStyleSheet(QStringLiteral(
            "QWidget { background: #21252F; border-bottom: 1px solid #2A2F3A; }"));
        findCountLabel_->setStyleSheet(QStringLiteral("color: #94A3B8; border: none;"));
        editorStatusBar_->setStyleSheet(QStringLiteral(
            "QWidget { background: #151820; border-top: 1px solid #2A2F3A; color: #94A3B8; font-size: 8.5pt; }"));
        statusLangBadge_->setStyleSheet(QStringLiteral(
            "background: #263147; color: #93C5FD; border-radius: 3px; padding: 1px 6px; font-weight: 600; border: none;"));
        emptyPage_->setStyleSheet(QStringLiteral("QWidget { background: #1E222A; }"));
        emptyTitleLabel_->setStyleSheet(QStringLiteral("color: #E2E8F0;"));
        emptyHintsLabel_->setStyleSheet(QStringLiteral("color: #6B7280; line-height: 1.6;"));
        messageLabel_->setStyleSheet(QStringLiteral("background: #1E222A; color: #94A3B8; padding: 24px;"));
    } else {
        headerWidget_->setStyleSheet(QStringLiteral("QWidget { background: #FFFFFF; }"));
        headerDivider_->setStyleSheet(QStringLiteral("background: #E2E8F0;"));
        pathLabel_->setStyleSheet(QStringLiteral("color: #0F172A;"));
        dirtyLabel_->setStyleSheet(QStringLiteral("color: #D97706; font-weight: bold;"));
        metaLabel_->setStyleSheet(QStringLiteral("color: #64748B;"));
        findBar_->setStyleSheet(QStringLiteral(
            "QWidget { background: #F8FAFC; border-bottom: 1px solid #E2E8F0; }"));
        findCountLabel_->setStyleSheet(QStringLiteral("color: #64748B; border: none;"));
        editorStatusBar_->setStyleSheet(QStringLiteral(
            "QWidget { background: #F8FAFC; border-top: 1px solid #E2E8F0; color: #475569; font-size: 8.5pt; }"));
        statusLangBadge_->setStyleSheet(QStringLiteral(
            "background: #EFF6FF; color: #1D4ED8; border-radius: 3px; padding: 1px 6px; font-weight: 600; border: none;"));
        emptyPage_->setStyleSheet(QStringLiteral("QWidget { background: #FFFFFF; }"));
        emptyTitleLabel_->setStyleSheet(QStringLiteral("color: #1E293B;"));
        emptyHintsLabel_->setStyleSheet(QStringLiteral("color: #64748B; line-height: 1.6;"));
        messageLabel_->setStyleSheet(QStringLiteral("background: #FFFFFF; color: #64748B; padding: 24px;"));
    }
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

void PreviewEditorPanel::redetectLanguage() {
    const QString firstLine = textEdit_->document()->firstBlock().text();
    const CodeLanguage lang = detectCodeLanguage(target_.displayPath, firstLine);
    textEdit_->setLanguage(lang);
    statusLangBadge_->setText(codeLanguageDisplayName(lang));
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

bool PreviewEditorPanel::isDirty() const noexcept {
    return mode_ == PreviewMode::Text && textEdit_ != nullptr &&
           textEdit_->document()->isModified();
}

void PreviewEditorPanel::showLoading(const QString& displayPath) {
    target_ = {};
    hadUtf8Bom_ = false;
    hadCrlf_ = false;
    image_ = QImage();
    textEdit_->blockSignals(true);
    textEdit_->clear();
    textEdit_->document()->setModified(false);
    textEdit_->setSearchHighlights({});
    textEdit_->blockSignals(false);
    messageLabel_->setText(tr("正在加载 %1 ...").arg(displayPath));
    setMode(PreviewMode::Message);
    pathLabel_->setText(QFileInfo(displayPath).fileName().isEmpty() ? displayPath
                                                                  : QFileInfo(displayPath).fileName());
    pathLabel_->setToolTip(displayPath);
}

void PreviewEditorPanel::showMessage(const QString& message, const PreviewTarget& target) {
    target_ = target;
    hadUtf8Bom_ = false;
    hadCrlf_ = false;
    image_ = QImage();
    textEdit_->blockSignals(true);
    textEdit_->clear();
    textEdit_->document()->setModified(false);
    textEdit_->setSearchHighlights({});
    textEdit_->blockSignals(false);
    messageLabel_->setText(message);
    setMode(PreviewMode::Message);
}

bool PreviewEditorPanel::openText(const PreviewTarget& target, const QByteArray& rawBytes,
                                  QString& errorOut) {
    if (looksBinary(rawBytes)) {
        errorOut = tr("检测到二进制文件（含 NUL 字节），不支持文本编辑。");
        showMessage(errorOut, target);
        return false;
    }

    QByteArray payload = rawBytes;
    hadUtf8Bom_ = payload.startsWith("\xEF\xBB\xBF");
    if (hadUtf8Bom_) {
        payload.remove(0, 3);
    }
    hadCrlf_ = payload.contains("\r\n");

    const QString text = QString::fromUtf8(payload.constData(), payload.size());
    target_ = target;
    image_ = QImage();

    textEdit_->blockSignals(true);
    textEdit_->setSearchHighlights({});
    textEdit_->setPlainText(text);
    textEdit_->document()->setModified(false);
    textEdit_->moveCursor(QTextCursor::Start);
    textEdit_->blockSignals(false);

    redetectLanguage();
    setMode(PreviewMode::Text);
    updateStatusBar(1, 1, 0);
    return true;
}

bool PreviewEditorPanel::openImage(const PreviewTarget& target, const QByteArray& rawBytes,
                                   QString& errorOut) {
    QByteArray copy = rawBytes;
    QBuffer buf(&copy);
    buf.open(QIODevice::ReadOnly);
    QImageReader reader(&buf);
    reader.setAutoTransform(true);
    QImage img = reader.read();
    if (img.isNull()) {
        errorOut = tr("无法解析图片：%1").arg(reader.errorString());
        showMessage(errorOut, target);
        return false;
    }

    target_ = target;
    image_ = std::move(img);
    hadUtf8Bom_ = false;
    hadCrlf_ = false;
    fitToWindow_ = true;
    zoomFactor_ = 1.0;
    btnFit_->blockSignals(true);
    btnFit_->setChecked(true);
    btnFit_->blockSignals(false);

    textEdit_->blockSignals(true);
    textEdit_->clear();
    textEdit_->document()->setModified(false);
    textEdit_->setSearchHighlights({});
    textEdit_->blockSignals(false);

    setMode(PreviewMode::Image);
    updateImageDisplay();
    return true;
}

void PreviewEditorPanel::clear() {
    target_ = {};
    hadUtf8Bom_ = false;
    hadCrlf_ = false;
    image_ = QImage();
    textEdit_->blockSignals(true);
    textEdit_->clear();
    textEdit_->document()->setModified(false);
    textEdit_->setSearchHighlights({});
    textEdit_->blockSignals(false);
    imageLabel_->clear();
    setMode(PreviewMode::Empty);
}

QByteArray PreviewEditorPanel::encodedTextBytes() const {
    QString text = textEdit_->toPlainText();
    if (hadCrlf_) {
        text.replace(QLatin1Char('\n'), QStringLiteral("\r\n"));
    }
    QByteArray out = text.toUtf8();
    if (hadUtf8Bom_) {
        out.prepend("\xEF\xBB\xBF");
    }
    return out;
}

void PreviewEditorPanel::markSaved() {
    textEdit_->document()->setModified(false);
    updateHeader();
    emit stateChanged();
}

bool PreviewEditorPanel::confirmDiscardIfDirty(QWidget* parent) {
    if (!isDirty()) {
        return true;
    }
    const auto btn = QMessageBox::question(
        parent, tr("未保存的修改"),
        tr("文件「%1」有未保存的修改，是否放弃这些修改？").arg(target_.displayPath),
        QMessageBox::Discard | QMessageBox::Cancel, QMessageBox::Cancel);
    return btn == QMessageBox::Discard;
}

void PreviewEditorPanel::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    if (mode_ == PreviewMode::Image && fitToWindow_) {
        updateImageDisplay();
    }
}

void PreviewEditorPanel::setMode(PreviewMode mode) {
    const bool changed = (mode_ != mode);
    mode_ = mode;
    switch (mode_) {
    case PreviewMode::Empty:
        stack_->setCurrentIndex(kPageEmpty);
        break;
    case PreviewMode::Message:
        stack_->setCurrentIndex(kPageMessage);
        break;
    case PreviewMode::Text:
        stack_->setCurrentIndex(kPageText);
        break;
    case PreviewMode::Image:
        stack_->setCurrentIndex(kPageImage);
        break;
    }
    if (changed && QApplication::platformName() != QLatin1String("offscreen")) {
        auto* effect = new QGraphicsOpacityEffect(stack_);
        effect->setOpacity(0.35);
        stack_->setGraphicsEffect(effect);
        auto* anim = new QPropertyAnimation(effect, "opacity", stack_);
        anim->setDuration(160);
        anim->setStartValue(0.35);
        anim->setEndValue(1.0);
        anim->setEasingCurve(QEasingCurve::OutCubic);
        connect(anim, &QPropertyAnimation::finished, stack_, [this] {
            stack_->setGraphicsEffect(nullptr);  // 动画结束移除 effect，保持字体锐利渲染
        });
        anim->start(QAbstractAnimation::DeleteWhenStopped);
    }
    updateHeader();
    emit stateChanged();
}

void PreviewEditorPanel::updateHeader() {
    const bool hasTarget = target_.source != PreviewSource::None;
    const bool isText = mode_ == PreviewMode::Text;
    const bool isImage = mode_ == PreviewMode::Image;

    if (hasTarget) {
        const QString base = QFileInfo(target_.displayPath).fileName();
        const QString iconName = isImage ? QStringLiteral("file-image")
                                         : fileIconNameForFileName(base);
        fileIconLabel_->setPixmap(appIcon(iconName).pixmap(16, 16));
        fileIconLabel_->setVisible(true);
        pathLabel_->setText(base.isEmpty() ? target_.displayPath : base);
        pathLabel_->setToolTip(target_.displayPath);
    } else {
        fileIconLabel_->setVisible(false);
        pathLabel_->setText(tr("代码编辑 / 预览"));
        pathLabel_->setToolTip(QString());
    }

    if (target_.source == PreviewSource::Local) {
        sourceBadge_->setText(tr("本地"));
        sourceBadge_->setStyleSheet(
            darkTheme_ ? QStringLiteral("background: #1E3A5F; color: #7DD3FC; border-radius: 4px; padding: 1px 6px; font-size: 8pt; font-weight: 600;")
                       : QStringLiteral("background: #E0F2FE; color: #0369A1; border-radius: 4px; padding: 1px 6px; font-size: 8pt; font-weight: 600;"));
        sourceBadge_->setVisible(true);
    } else if (target_.source == PreviewSource::Remote) {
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

    if (isImage && !image_.isNull()) {
        metaLabel_->setText(QStringLiteral("%1 × %2 px").arg(image_.width()).arg(image_.height()));
        metaLabel_->setVisible(true);
    } else {
        metaLabel_->setVisible(false);
    }

    btnWrap_->setVisible(isText);
    btnFind_->setVisible(isText);
    btnTheme_->setVisible(isText || mode_ == PreviewMode::Empty);
    if (!isText && findBar_ != nullptr) {
        findBar_->setVisible(false);
        textEdit_->setSearchHighlights({});
    }
    btnSave_->setVisible(isText);
    btnSave_->setEnabled(isText);
    editorStatusBar_->setVisible(isText);

    btnFit_->setVisible(isImage);
    btnZoomOut_->setVisible(isImage);
    btnZoomIn_->setVisible(isImage);
    btnZoom100_->setVisible(isImage);

    btnReload_->setVisible(hasTarget);
    btnClose_->setVisible(hasTarget);
}

void PreviewEditorPanel::updateStatusBar(int line, int column, int selectedChars) {
    if (editorStatusBar_ == nullptr) {
        return;
    }
    statusCursorLabel_->setText(tr("行 %1, 列 %2").arg(line).arg(column));
    statusLinesLabel_->setText(tr("共 %1 行").arg(std::max(1, textEdit_->blockCount())));
    if (selectedChars > 0) {
        statusSelectionLabel_->setText(tr("已选 %1 字符").arg(selectedChars));
        statusSelectionLabel_->setVisible(true);
    } else {
        statusSelectionLabel_->setVisible(false);
    }
    statusEncodingLabel_->setText(hadUtf8Bom_ ? QStringLiteral("UTF-8 BOM")
                                              : QStringLiteral("UTF-8"));
    statusEolLabel_->setText(hadCrlf_ ? QStringLiteral("CRLF") : QStringLiteral("LF"));
}

void PreviewEditorPanel::updateImageDisplay() {
    if (image_.isNull()) {
        imageLabel_->clear();
        return;
    }
    const QPixmap full = QPixmap::fromImage(image_);
    if (fitToWindow_) {
        const QSize avail = imageScroll_->viewport()->size() - QSize(12, 12);
        if (avail.width() > 10 && avail.height() > 10 &&
            (full.width() > avail.width() || full.height() > avail.height())) {
            const QPixmap scaled =
                full.scaled(avail, Qt::KeepAspectRatio, Qt::SmoothTransformation);
            imageLabel_->setPixmap(scaled);
            imageLabel_->resize(scaled.size());
            return;
        }
        imageLabel_->setPixmap(full);
        imageLabel_->resize(full.size());
        return;
    }
    const QSize targetSz(std::max(1, static_cast<int>(full.width() * zoomFactor_)),
                         std::max(1, static_cast<int>(full.height() * zoomFactor_)));
    const QPixmap scaled = full.scaled(targetSz, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    imageLabel_->setPixmap(scaled);
    imageLabel_->resize(scaled.size());
}

void PreviewEditorPanel::toggleFindBar(bool show) {
    if (findBar_ == nullptr) {
        return;
    }
    if (!show || !isTextEditable()) {
        findBar_->setVisible(false);
        textEdit_->setSearchHighlights({});
        findCountLabel_->clear();
        findCurrentIndex_ = -1;
        findTotalCount_ = 0;
        if (isTextEditable()) {
            textEdit_->setFocus();
        }
        return;
    }
    findBar_->setVisible(true);
    const QString sel = textEdit_->textCursor().selectedText();
    if (!sel.isEmpty() && !sel.contains(QChar(0x2029))) {
        findEdit_->setText(sel);
    }
    findEdit_->setFocus();
    findEdit_->selectAll();
    updateFindHighlights(true);
}

void PreviewEditorPanel::updateFindHighlights(bool jumpToNearest) {
    const QString needle = findEdit_->text();
    QList<QTextEdit::ExtraSelection> extras;
    findTotalCount_ = 0;
    findCurrentIndex_ = -1;

    if (needle.isEmpty() || !isTextEditable()) {
        textEdit_->setSearchHighlights({});
        findCountLabel_->clear();
        return;
    }

    QTextDocument::FindFlags flags;
    if (btnFindCase_->isChecked()) {
        flags |= QTextDocument::FindCaseSensitively;
    }

    QTextDocument* doc = textEdit_->document();
    QList<QTextCursor> matches;
    QTextCursor scan(doc);
    for (;;) {
        scan = doc->find(needle, scan, flags);
        if (scan.isNull()) {
            break;
        }
        matches.push_back(scan);
        if (matches.size() >= 2000) {
            break;  // 防止超大文件高频匹配卡顿
        }
    }

    findTotalCount_ = static_cast<int>(matches.size());
    if (findTotalCount_ == 0) {
        textEdit_->setSearchHighlights({});
        findCountLabel_->setText(tr("无匹配"));
        return;
    }

    if (jumpToNearest) {
        const int curPos = textEdit_->textCursor().selectionStart();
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
    textEdit_->setSearchHighlights(extras);
    textEdit_->setTextCursor(matches[findCurrentIndex_]);
    textEdit_->ensureCursorVisible();
    findCountLabel_->setText(QStringLiteral("%1 / %2").arg(findCurrentIndex_ + 1).arg(findTotalCount_));
}

void PreviewEditorPanel::findNext(bool forward) {
    if (!isTextEditable()) {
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
    QTextDocument* doc = textEdit_->document();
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
        textEdit_->setSearchHighlights({});
        findCountLabel_->setText(tr("无匹配"));
        findCurrentIndex_ = -1;
        return;
    }

    const int curPos = textEdit_->textCursor().selectionStart();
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
    textEdit_->setSearchHighlights(extras);
    textEdit_->setTextCursor(matches[findCurrentIndex_]);
    textEdit_->ensureCursorVisible();
    findCountLabel_->setText(QStringLiteral("%1 / %2").arg(findCurrentIndex_ + 1).arg(findTotalCount_));
}

} // namespace sshfm::ui
