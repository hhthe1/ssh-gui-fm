#pragma once

// ============================================================================
// 右侧代码编辑 / 图片阅览面板（PreviewEditorPanel）
//
// 支持打开本地或远端文件：
//   - 文本 / 代码模式：增强型 CodeEditor（行号栏、当前行高亮、括号配对与彩虹括号、
//     20+ 语言自动语法高亮、智能缩进、浅/深双主题切换），保留原始 UTF-8 BOM 与
//     CRLF/LF 行尾，支持 Ctrl+S 保存、Ctrl+F 查找与自动换行切换；
//   - 底部状态栏（VS Code 风格）：实时显示行列号、总行数、选中字符数、语言标签、
//     编码与换行符格式；
//   - 图片模式：QScrollArea + QLabel 缩放阅览（适应窗口 / 100% / 放大 / 缩小），
//     棋盘格衬底透明 PNG/SVG，支持 PNG/JPG/GIF/BMP/WebP/ICO/TIFF/SVG；
//   - 提示页：美观的空状态引导页、加载中或不支持预览提示。
// ============================================================================

#include <QByteArray>
#include <QImage>
#include <QString>
#include <QWidget>

#include <cstdint>
#include <string>

class QFrame;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QScrollArea;
class QStackedWidget;
class QToolButton;

namespace sshfm::ui {

class CodeEditor;

enum class PreviewSource { None, Local, Remote };
enum class PreviewMode { Empty, Message, Text, Image };

struct PreviewTarget {
    PreviewSource source = PreviewSource::None;
    QString displayPath;      // UI 展示路径
    QString localPath;        // source == Local 时有效
    std::string remotePath;   // source == Remote 时原始字节路径（rawName 保真红线）
    std::uint32_t remoteMode = 0644u;  // 远端保存时保留权限
};

class PreviewEditorPanel : public QWidget {
    Q_OBJECT
public:
    static constexpr std::uint64_t kMaxTextBytes = 2ull * 1024ull * 1024ull;   // 2 MB
    static constexpr std::uint64_t kMaxImageBytes = 15ull * 1024ull * 1024ull; // 15 MB

    explicit PreviewEditorPanel(QWidget* parent = nullptr);

    /// 判断文件名是否为图片扩展名（png/jpg/jpeg/gif/bmp/webp/ico/tif/tiff/svg）。
    static bool isImageFileName(const QString& fileName);
    /// 检测原始字节是否疑似二进制（前 8 KB 含 NUL 字节）。
    static bool looksBinary(const QByteArray& bytes);

    PreviewMode mode() const noexcept { return mode_; }
    const PreviewTarget& currentTarget() const noexcept { return target_; }
    bool hasOpenFile() const noexcept { return target_.source != PreviewSource::None; }
    bool isTextEditable() const noexcept { return mode_ == PreviewMode::Text; }
    bool isDirty() const noexcept;

    /// 代码编辑器浅色 / 深色主题（One Light / One Dark）
    bool isDarkTheme() const noexcept { return darkTheme_; }
    void setDarkTheme(bool dark);

    /// 显示加载中提示（不改变 dirty，调用方应在切换前先 confirmDiscardIfDirty）。
    void showLoading(const QString& displayPath);
    /// 显示空状态或错误/提示信息。
    void showMessage(const QString& message, const PreviewTarget& target = {});
    /// 加载文本内容（自动探测 UTF-8 BOM、CRLF 行尾与编程语言高亮）。
    bool openText(const PreviewTarget& target, const QByteArray& rawBytes, QString& errorOut);
    /// 加载图片内容。
    bool openImage(const PreviewTarget& target, const QByteArray& rawBytes, QString& errorOut);
    /// 清空并回到默认空页。
    void clear();

    /// 返回按原始 BOM / CRLF 风格编码后的待保存字节。
    QByteArray encodedTextBytes() const;
    /// 保存成功后调用，清除未保存标记。
    void markSaved();

    /// 如果存在未保存修改则弹确认框；返回 true 表示可以继续切换/关闭。
    bool confirmDiscardIfDirty(QWidget* parent);

    /// 测试访问器
    QPlainTextEdit* textEditForTest() const noexcept;
    QLabel* imageLabelForTest() const noexcept { return imageLabel_; }
    QPushButton* saveButtonForTest() const noexcept { return btnSave_; }

signals:
    void saveRequested();
    void reloadRequested();
    void stateChanged();
    void themeChanged(bool dark);

protected:
    void resizeEvent(QResizeEvent* event) override;

private:
    void setupUi();
    void updateHeader();
    void updateStatusBar(int line, int column, int selectedChars);
    void updateSaveButtonStyle();
    void updateChromeTheme();
    void updateImageDisplay();
    void setMode(PreviewMode mode);
    void toggleFindBar(bool show);
    void updateFindHighlights(bool jumpToNearest = false);
    void findNext(bool forward);
    void redetectLanguage();

    PreviewMode mode_ = PreviewMode::Empty;
    PreviewTarget target_;
    bool hadUtf8Bom_ = false;
    bool hadCrlf_ = false;
    bool darkTheme_ = false;
    bool fitToWindow_ = true;
    double zoomFactor_ = 1.0;
    QImage image_;

    // 头部栏
    QWidget* headerWidget_ = nullptr;
    QFrame* headerDivider_ = nullptr;
    QLabel* fileIconLabel_ = nullptr;
    QLabel* sourceBadge_ = nullptr;
    QLabel* pathLabel_ = nullptr;
    QLabel* dirtyLabel_ = nullptr;
    QLabel* metaLabel_ = nullptr;
    QToolButton* btnWrap_ = nullptr;
    QToolButton* btnFind_ = nullptr;
    QToolButton* btnTheme_ = nullptr;
    QToolButton* btnFit_ = nullptr;
    QToolButton* btnZoomOut_ = nullptr;
    QToolButton* btnZoomIn_ = nullptr;
    QToolButton* btnZoom100_ = nullptr;
    QPushButton* btnSave_ = nullptr;
    QPushButton* btnReload_ = nullptr;
    QPushButton* btnClose_ = nullptr;

    // 查找条（Ctrl+F）
    QWidget* findBar_ = nullptr;
    QLineEdit* findEdit_ = nullptr;
    QLabel* findCountLabel_ = nullptr;
    QToolButton* btnFindCase_ = nullptr;
    QToolButton* btnFindPrev_ = nullptr;
    QToolButton* btnFindNext_ = nullptr;
    QToolButton* btnFindClose_ = nullptr;
    int findCurrentIndex_ = -1;
    int findTotalCount_ = 0;

    // 内容区
    QStackedWidget* stack_ = nullptr;
    QWidget* emptyPage_ = nullptr;
    QLabel* emptyIconLabel_ = nullptr;
    QLabel* emptyTitleLabel_ = nullptr;
    QLabel* emptyHintsLabel_ = nullptr;
    QLabel* messageLabel_ = nullptr;
    CodeEditor* textEdit_ = nullptr;
    QScrollArea* imageScroll_ = nullptr;
    QLabel* imageLabel_ = nullptr;

    // 编辑器底部状态栏
    QWidget* editorStatusBar_ = nullptr;
    QLabel* statusCursorLabel_ = nullptr;
    QLabel* statusLinesLabel_ = nullptr;
    QLabel* statusSelectionLabel_ = nullptr;
    QLabel* statusLangBadge_ = nullptr;
    QLabel* statusEncodingLabel_ = nullptr;
    QLabel* statusEolLabel_ = nullptr;
    QLabel* statusIndentLabel_ = nullptr;
};

} // namespace sshfm::ui
