#pragma once

// ============================================================================
// 增强型代码编辑器（CodeEditor）
//
// 基于 Qt 官方 CodeEditor 示例模式扩展（MIT 兼容，零外部依赖）：
//   - 左侧行号栏（当前行号加粗高亮，与文档滚动同步）；
//   - 当前行背景高亮；
//   - 括号配对高亮（光标紧邻 () [] {} 时高亮配对或标红未闭合）；
//   - 内置 SyntaxHighlighter（自动语言识别 + 彩虹括号 + 浅/深双主题）；
//   - 智能缩进（Enter 继承前导缩进并按 {/:/( 自动加 4 空格，Tab/Shift+Tab 块缩进）；
//   - 分层 ExtraSelection：查找高亮、括号匹配、当前行高亮互不覆盖。
// ============================================================================

#include "ui/syntax_highlighter.hpp"

#include <QColor>
#include <QList>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QTextEdit>

namespace sshfm::ui {

class LineNumberArea;

class CodeEditor : public QPlainTextEdit {
    Q_OBJECT
public:
    explicit CodeEditor(QWidget* parent = nullptr);

    int lineNumberAreaWidth() const;
    void lineNumberAreaPaintEvent(QPaintEvent* event);

    void setLanguage(CodeLanguage lang);
    CodeLanguage language() const noexcept { return highlighter_->language(); }

    void setDarkTheme(bool dark);
    bool isDarkTheme() const noexcept { return dark_; }

    /// 设置自定义背景/文字/强调色（invalid QColor 则使用内置主题色）。
    void setCustomSurfaceColors(const QColor& bg, const QColor& fg, const QColor& accent);
    /// 设置编辑器背景图与不透明度（0..100%，空路径清除）。
    void setBackgroundImage(const QString& imagePath, int opacityPercent);

    /// 独立设置查找高亮（与当前行/括号匹配高亮分层叠加，互不覆盖）。
    void setSearchHighlights(const QList<QTextEdit::ExtraSelection>& selections);

signals:
    void cursorPositionInfoChanged(int line, int column, int selectedChars);

protected:
    void resizeEvent(QResizeEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void paintEvent(QPaintEvent* event) override;

private:
    void applyThemePalette();
    void updateLineNumberAreaWidth(int newBlockCount);
    void updateLineNumberArea(const QRect& rect, int dy);
    void rebuildExtraSelections();
    QList<QTextEdit::ExtraSelection> buildBracketMatchSelections() const;
    void indentSelection(bool unindent);

    LineNumberArea* lineNumberArea_ = nullptr;
    SyntaxHighlighter* highlighter_ = nullptr;
    bool dark_ = false;
    QColor customBg_;
    QColor customFg_;
    QColor customAccent_;
    QPixmap bgPixmap_;
    int bgOpacity_ = 0;
    QList<QTextEdit::ExtraSelection> searchSelections_;
};

} // namespace sshfm::ui
