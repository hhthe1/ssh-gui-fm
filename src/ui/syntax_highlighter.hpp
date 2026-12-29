#pragma once

// ============================================================================
// 多语言代码语法高亮器（SyntaxHighlighter）
//
// 开源合规说明：
//   零外部依赖、基于 Qt 6 QSyntaxHighlighter 从零实现，设计风格参考
//   Qt Creator CodeEditor 与 VS Code One Light / One Dark 配色方案，
//   完全兼容 MIT / BSD / Apache-2.0 等主流开源协议。
//
// 支持特性：
//   - 按文件名/扩展名及 shebang（#!）自动识别 20+ 种语言与配置文件格式；
//   - 跨行状态机（块注释 /* */、Python 三引号、HTML 注释 <!-- --> 与括号深度）；
//   - 彩色高亮：关键字、类型/内置、函数调用、字符串/字符、数字、注释、
//     预处理/装饰器、键值对（JSON/YAML/TOML/CSS）、Markdown 标题与代码块；
//   - 彩虹括号（() [] {}）：按嵌套层级循环着色（跳过字符串与注释内部）；
//   - 一键切换浅色（One Light）与深色（One Dark）两套高对比度配色。
// ============================================================================

#include <QColor>
#include <QSet>
#include <QString>
#include <QSyntaxHighlighter>
#include <QTextCharFormat>

#include <array>

namespace sshfm::ui {

enum class CodeLanguage {
    PlainText,
    Cpp,
    Java,
    Python,
    JavaScript,
    TypeScript,
    Go,
    Rust,
    CSharp,
    Kotlin,
    Swift,
    Php,
    Ruby,
    Lua,
    Shell,
    PowerShell,
    CMake,
    Json,
    Yaml,
    TomlIni,
    XmlHtml,
    Css,
    Sql,
    Markdown,
};

struct EditorPalette {
    QColor background;
    QColor foreground;
    QColor gutterBg;
    QColor gutterFg;
    QColor gutterActiveFg;
    QColor gutterBorder;
    QColor currentLineBg;
    QColor selectionBg;
    QColor selectionFg;
    QColor matchBracketBg;
    QColor matchBracketFg;
    QColor badBracketBg;
    QColor badBracketFg;
    QColor findAllBg;
    QColor findAllFg;
    QColor findCurrentBg;
    QColor findCurrentFg;

    QColor keyword;
    QColor type;
    QColor function;
    QColor string;
    QColor number;
    QColor comment;
    QColor preprocessor;
    QColor property;
    QColor heading;
    std::array<QColor, 4> rainbowBrackets;
};

/// 浅色（One Light 风格）与深色（One Dark 风格）编辑器配色方案
const EditorPalette& editorPalette(bool dark);

/// 根据文件名或首行 shebang 自动识别语言类型
CodeLanguage detectCodeLanguage(const QString& fileName, const QString& firstLine = {});

/// 语言显示名称（如 "C++" / "Python" / "Java" / "纯文本"）
QString codeLanguageDisplayName(CodeLanguage lang);

class SyntaxHighlighter : public QSyntaxHighlighter {
    Q_OBJECT
public:
    explicit SyntaxHighlighter(QTextDocument* parent = nullptr);

    void setLanguage(CodeLanguage lang);
    CodeLanguage language() const noexcept { return language_; }

    void setDarkTheme(bool dark);
    bool isDarkTheme() const noexcept { return dark_; }

protected:
    void highlightBlock(const QString& text) override;

private:
    enum BlockStateFlag : int {
        StateNone = 0,
        StateBlockComment = 1,   // /* ... */
        StateTripleDouble = 2,   // """ ... """
        StateTripleSingle = 3,   // ''' ... '''
        StateHtmlComment = 4,    // <!-- ... -->
        StateMask = 0x07,
        DepthShift = 4,
    };

    void rebuildFormats();
    void rebuildLanguageSpec();

    void highlightCodeBlock(const QString& text);
    void highlightXmlBlock(const QString& text);
    void highlightYamlBlock(const QString& text);
    void highlightIniBlock(const QString& text);
    void highlightMarkdownBlock(const QString& text);

    void applyBracketColor(int pos, QChar ch, int& depth);

    CodeLanguage language_ = CodeLanguage::PlainText;
    bool dark_ = false;

    // 字符格式
    QTextCharFormat fmtKeyword_;
    QTextCharFormat fmtType_;
    QTextCharFormat fmtFunction_;
    QTextCharFormat fmtString_;
    QTextCharFormat fmtNumber_;
    QTextCharFormat fmtComment_;
    QTextCharFormat fmtPreprocessor_;
    QTextCharFormat fmtProperty_;
    QTextCharFormat fmtHeading_;
    std::array<QTextCharFormat, 4> fmtBrackets_;

    // 语言词法特征
    QSet<QString> keywords_;
    QSet<QString> types_;
    bool slashSlashComment_ = false;
    bool slashStarComment_ = false;
    bool hashComment_ = false;
    bool dashDashComment_ = false;
    bool tripleQuote_ = false;
    bool singleQuoteString_ = true;
    bool backtickString_ = false;
    bool preprocessorHash_ = false;
    bool decoratorAt_ = false;
    bool dollarVar_ = false;
    bool caseInsensitive_ = false;
};

} // namespace sshfm::ui
