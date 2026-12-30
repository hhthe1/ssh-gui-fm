#pragma once

// ============================================================================
// 右侧多标签代码编辑 / 图片阅览面板（PreviewEditorPanel — VS Code 风格）
//
// 支持同时打开多个本地或远端文件（每个标签页独立状态）：
//   - 独立的 CodeEditor（撤销/重做栈、光标/滚动位置、语法高亮与未保存标记）；
//   - 独立的图片阅览器（适应窗口 / 100% / 放大 / 缩小，棋盘格衬底透明图）；
//   - 重复打开同一文件自动切换至已有标签，不产生重复标签；
//   - 标签页支持拖拽排序、关闭按钮、中键关闭、右键菜单（关闭其他/右侧/全部）、
//     Ctrl+W 关闭当前、Ctrl+Tab / Ctrl+Shift+Tab 切换；
//   - 保留单文件兼容 API（均作用于当前活动标签），确保现有测试平滑兼容。
// ============================================================================

#include <QByteArray>
#include <QImage>
#include <QString>
#include <QWidget>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

class QFrame;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QScrollArea;
class QStackedWidget;
class QTabBar;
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

    PreviewMode mode() const noexcept;
    const PreviewTarget& currentTarget() const noexcept;
    bool hasOpenFile() const noexcept;
    bool isTextEditable() const noexcept;
    bool isDirty() const noexcept;

    /// 多标签管理
    int tabCount() const noexcept { return static_cast<int>(tabs_.size()); }
    std::uint64_t activeTabId() const noexcept;
    std::uint64_t findTabForTarget(const PreviewTarget& target) const;
    bool activateTab(std::uint64_t tabId);
    /// 显示或新建加载中标签页，返回其 tabId（异步远端读取按 tabId 回填，互不干扰）。
    std::uint64_t showLoadingTab(const PreviewTarget& target);
    /// 在指定标签（tabId==0 则匹配已有或新建）中显示提示信息。
    std::uint64_t showMessageInTab(std::uint64_t tabId, const QString& message,
                                   const PreviewTarget& target = {});
    /// 在指定标签（tabId==0 则匹配已有或新建）中打开文本文件。
    bool openTextInTab(std::uint64_t tabId, const PreviewTarget& target,
                       const QByteArray& rawBytes, QString& errorOut);
    /// 在指定标签（tabId==0 则匹配已有或新建）中打开图片文件。
    bool openImageInTab(std::uint64_t tabId, const PreviewTarget& target,
                        const QByteArray& rawBytes, QString& errorOut);
    /// 标记指定标签已保存。
    void markTabSaved(std::uint64_t tabId);
    /// 关闭指定标签（askDiscard=true 时若未保存会弹出确认）。
    bool closeTab(std::uint64_t tabId, bool askDiscard = true);
    /// 退出前检查全部未保存标签；全部可放弃/未修改返回 true。
    bool confirmDiscardAllIfDirty(QWidget* parent);

    /// 代码编辑器浅色 / 深色主题（One Light / One Dark）——同步应用至全部标签。
    bool isDarkTheme() const noexcept { return darkTheme_; }
    void setDarkTheme(bool dark);
    /// 应用全局 ThemeSettings（含自定义表面色/文字色/强调色及编辑区背景图与透明度）。
    void applyThemeSettings(const struct ThemeSettings& settings);

    // ---- 兼容单标签 API（作用于当前活动标签）----
    void showLoading(const QString& displayPath);
    void showMessage(const QString& message, const PreviewTarget& target = {});
    bool openText(const PreviewTarget& target, const QByteArray& rawBytes, QString& errorOut);
    bool openImage(const PreviewTarget& target, const QByteArray& rawBytes, QString& errorOut);
    void clear();
    QByteArray encodedTextBytes() const;
    void markSaved();
    bool confirmDiscardIfDirty(QWidget* parent);

    /// 测试访问器
    QPlainTextEdit* textEditForTest() const noexcept;
    QLabel* imageLabelForTest() const noexcept;
    QPushButton* saveButtonForTest() const noexcept { return btnSave_; }
    QTabBar* tabBarForTest() const noexcept { return tabBar_; }

signals:
    void saveRequested();
    void reloadRequested();
    void stateChanged();
    void themeChanged(bool dark);

protected:
    void resizeEvent(QResizeEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    struct TabEntry {
        std::uint64_t id = 0;
        PreviewMode mode = PreviewMode::Message;
        PreviewTarget target;
        bool hadUtf8Bom = false;
        bool hadCrlf = false;
        bool fitToWindow = true;
        double zoomFactor = 1.0;
        QImage image;

        QStackedWidget* page = nullptr;   // 0=message, 1=text, 2=image
        QLabel* messageLabel = nullptr;
        CodeEditor* textEdit = nullptr;
        QScrollArea* imageScroll = nullptr;
        QLabel* imageLabel = nullptr;
    };

    void setupUi();
    TabEntry* activeTab() const noexcept;
    TabEntry* findTab(std::uint64_t tabId) const noexcept;
    int tabIndexById(std::uint64_t tabId) const noexcept;
    TabEntry* ensureTab(std::uint64_t tabId, const PreviewTarget& target);
    TabEntry* createTab(const PreviewTarget& target);
    void switchToTabIndex(int index);
    void syncTabLabel(const TabEntry& tab);
    void syncTabOrderFromBar(int from, int to);
    void showTabContextMenu(const QPoint& pos);
    void closeOtherTabs(std::uint64_t keepId);
    void closeTabsToRight(std::uint64_t anchorId);
    void closeAllTabs();
    void cycleTab(int delta);
    bool confirmDiscardTab(const TabEntry& tab, QWidget* parent);
    static bool targetsMatch(const PreviewTarget& a, const PreviewTarget& b);

    void updateHeader();
    void updateStatusBar(int line, int column, int selectedChars);
    void updateSaveButtonStyle();
    void updateChromeTheme();
    void updateImageDisplay(TabEntry* tab);
    void setTabMode(TabEntry& tab, PreviewMode mode);
    void toggleFindBar(bool show);
    void updateFindHighlights(bool jumpToNearest = false);
    void findNext(bool forward);
    void redetectLanguage(TabEntry& tab);

    std::uint64_t nextTabId_ = 1;
    std::vector<std::unique_ptr<TabEntry>> tabs_;
    bool darkTheme_ = false;
    QColor customSurface_;
    QColor customWindow_;
    QColor customText_;
    QColor customAccent_;
    QString editorBgImage_;
    int editorBgOpacity_ = 0;
    PreviewTarget emptyTarget_;

    // 顶部标签栏
    QTabBar* tabBar_ = nullptr;
    QFrame* tabDivider_ = nullptr;

    // 头部工具栏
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

    // 查找条（Ctrl+F，作用于当前活动标签）
    QWidget* findBar_ = nullptr;
    QLineEdit* findEdit_ = nullptr;
    QLabel* findCountLabel_ = nullptr;
    QToolButton* btnFindCase_ = nullptr;
    QToolButton* btnFindPrev_ = nullptr;
    QToolButton* btnFindNext_ = nullptr;
    QToolButton* btnFindClose_ = nullptr;
    int findCurrentIndex_ = -1;
    int findTotalCount_ = 0;

    // 内容堆栈（0=空状态页，1..N=各标签页的 page）
    QStackedWidget* stack_ = nullptr;
    QWidget* emptyPage_ = nullptr;
    QLabel* emptyIconLabel_ = nullptr;
    QLabel* emptyTitleLabel_ = nullptr;
    QLabel* emptyHintsLabel_ = nullptr;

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
