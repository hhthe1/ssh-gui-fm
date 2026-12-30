#include "ui/syntax_highlighter.hpp"

#include <QCoreApplication>

#include <QFileInfo>
#include <QRegularExpression>

#include <algorithm>

namespace sshfm::ui {

namespace {

bool isIdentStart(QChar ch) {
    return ch.isLetter() || ch == QLatin1Char('_');
}

bool isIdentChar(QChar ch) {
    return ch.isLetterOrNumber() || ch == QLatin1Char('_');
}

bool isHexDigit(QChar ch) {
    return (ch >= QLatin1Char('0') && ch <= QLatin1Char('9')) ||
           (ch >= QLatin1Char('a') && ch <= QLatin1Char('f')) ||
           (ch >= QLatin1Char('A') && ch <= QLatin1Char('F')) ||
           ch == QLatin1Char('_');
}

bool isOpenBracket(QChar ch) {
    return ch == QLatin1Char('(') || ch == QLatin1Char('[') || ch == QLatin1Char('{');
}

bool isCloseBracket(QChar ch) {
    return ch == QLatin1Char(')') || ch == QLatin1Char(']') || ch == QLatin1Char('}');
}

QSet<QString> makeSet(std::initializer_list<const char*> words) {
    QSet<QString> s;
    s.reserve(static_cast<qsizetype>(words.size()));
    for (const char* w : words) {
        s.insert(QString::fromLatin1(w));
    }
    return s;
}

} // namespace

const EditorPalette& editorPalette(bool dark) {
    static const EditorPalette kLight = {
        /* background      */ QColor(QStringLiteral("#FFFFFF")),
        /* foreground      */ QColor(QStringLiteral("#1E293B")),
        /* gutterBg        */ QColor(QStringLiteral("#F8FAFC")),
        /* gutterFg        */ QColor(QStringLiteral("#94A3B8")),
        /* gutterActiveFg  */ QColor(QStringLiteral("#1E293B")),
        /* gutterBorder    */ QColor(QStringLiteral("#E2E8F0")),
        /* currentLineBg   */ QColor(QStringLiteral("#F1F5F9")),
        /* selectionBg     */ QColor(QStringLiteral("#BFDBFE")),
        /* selectionFg     */ QColor(QStringLiteral("#0F172A")),
        /* matchBracketBg  */ QColor(QStringLiteral("#DBEAFE")),
        /* matchBracketFg  */ QColor(QStringLiteral("#1D4ED8")),
        /* badBracketBg    */ QColor(QStringLiteral("#FEE2E2")),
        /* badBracketFg    */ QColor(QStringLiteral("#DC2626")),
        /* findAllBg       */ QColor(QStringLiteral("#FEF08A")),
        /* findAllFg       */ QColor(QStringLiteral("#0F172A")),
        /* findCurrentBg   */ QColor(QStringLiteral("#FDBA74")),
        /* findCurrentFg   */ QColor(QStringLiteral("#0F172A")),
        /* keyword         */ QColor(QStringLiteral("#A626A4")),
        /* type            */ QColor(QStringLiteral("#0E7490")),
        /* function        */ QColor(QStringLiteral("#2563EB")),
        /* string          */ QColor(QStringLiteral("#16A34A")),
        /* number          */ QColor(QStringLiteral("#B45309")),
        /* comment         */ QColor(QStringLiteral("#94A3B8")),
        /* preprocessor    */ QColor(QStringLiteral("#BE185D")),
        /* property        */ QColor(QStringLiteral("#0369A1")),
        /* heading         */ QColor(QStringLiteral("#1D4ED8")),
        /* rainbowBrackets */ {
            QColor(QStringLiteral("#2563EB")),
            QColor(QStringLiteral("#7C3AED")),
            QColor(QStringLiteral("#059669")),
            QColor(QStringLiteral("#D97706")),
        },
    };
    static const EditorPalette kDark = {
        /* background      */ QColor(QStringLiteral("#1E222A")),
        /* foreground      */ QColor(QStringLiteral("#D4DAE3")),
        /* gutterBg        */ QColor(QStringLiteral("#191C24")),
        /* gutterFg        */ QColor(QStringLiteral("#565E70")),
        /* gutterActiveFg  */ QColor(QStringLiteral("#E2E8F0")),
        /* gutterBorder    */ QColor(QStringLiteral("#2A2F3A")),
        /* currentLineBg   */ QColor(QStringLiteral("#262B36")),
        /* selectionBg     */ QColor(QStringLiteral("#334E73")),
        /* selectionFg     */ QColor(QStringLiteral("#F8FAFC")),
        /* matchBracketBg  */ QColor(QStringLiteral("#2E4A6B")),
        /* matchBracketFg  */ QColor(QStringLiteral("#93C5FD")),
        /* badBracketBg    */ QColor(QStringLiteral("#5C242B")),
        /* badBracketFg    */ QColor(QStringLiteral("#FCA5A5")),
        /* findAllBg       */ QColor(QStringLiteral("#5C4B1D")),
        /* findAllFg       */ QColor(QStringLiteral("#FEF3C7")),
        /* findCurrentBg   */ QColor(QStringLiteral("#B45309")),
        /* findCurrentFg   */ QColor(QStringLiteral("#FFFFFF")),
        /* keyword         */ QColor(QStringLiteral("#C678DD")),
        /* type            */ QColor(QStringLiteral("#E5C07B")),
        /* function        */ QColor(QStringLiteral("#61AFEF")),
        /* string          */ QColor(QStringLiteral("#98C379")),
        /* number          */ QColor(QStringLiteral("#D19A66")),
        /* comment         */ QColor(QStringLiteral("#6B7280")),
        /* preprocessor    */ QColor(QStringLiteral("#E06C75")),
        /* property        */ QColor(QStringLiteral("#56B6C2")),
        /* heading         */ QColor(QStringLiteral("#61AFEF")),
        /* rainbowBrackets */ {
            QColor(QStringLiteral("#FFD700")),
            QColor(QStringLiteral("#DA70D6")),
            QColor(QStringLiteral("#56B6C2")),
            QColor(QStringLiteral("#98C379")),
        },
    };
    return dark ? kDark : kLight;
}

CodeLanguage detectCodeLanguage(const QString& fileName, const QString& firstLine) {
    const QString base = QFileInfo(fileName).fileName();
    const QString lower = base.toLower();

    if (lower == QLatin1String("cmakelists.txt")) return CodeLanguage::CMake;
    if (lower == QLatin1String("makefile") || lower == QLatin1String("gnumakefile")) {
        return CodeLanguage::Shell;
    }
    if (lower == QLatin1String("dockerfile") || lower.startsWith(QLatin1String("dockerfile."))) {
        return CodeLanguage::Shell;
    }
    if (lower == QLatin1String(".bashrc") || lower == QLatin1String(".zshrc") ||
        lower == QLatin1String(".profile") || lower == QLatin1String(".bash_profile")) {
        return CodeLanguage::Shell;
    }

    const int dot = lower.lastIndexOf(QLatin1Char('.'));
    if (dot >= 0 && dot + 1 < lower.size()) {
        const QString ext = lower.mid(dot + 1);
        if (ext == QLatin1String("c") || ext == QLatin1String("h") || ext == QLatin1String("cc") ||
            ext == QLatin1String("cpp") || ext == QLatin1String("cxx") ||
            ext == QLatin1String("hpp") || ext == QLatin1String("hxx") ||
            ext == QLatin1String("hh") || ext == QLatin1String("inl") ||
            ext == QLatin1String("cu") || ext == QLatin1String("cuh") ||
            ext == QLatin1String("ipp")) {
            return CodeLanguage::Cpp;
        }
        if (ext == QLatin1String("java")) return CodeLanguage::Java;
        if (ext == QLatin1String("py") || ext == QLatin1String("pyw") || ext == QLatin1String("pyi")) {
            return CodeLanguage::Python;
        }
        if (ext == QLatin1String("js") || ext == QLatin1String("mjs") ||
            ext == QLatin1String("cjs") || ext == QLatin1String("jsx")) {
            return CodeLanguage::JavaScript;
        }
        if (ext == QLatin1String("ts") || ext == QLatin1String("tsx") ||
            ext == QLatin1String("mts") || ext == QLatin1String("cts")) {
            return CodeLanguage::TypeScript;
        }
        if (ext == QLatin1String("go")) return CodeLanguage::Go;
        if (ext == QLatin1String("rs")) return CodeLanguage::Rust;
        if (ext == QLatin1String("cs")) return CodeLanguage::CSharp;
        if (ext == QLatin1String("kt") || ext == QLatin1String("kts")) return CodeLanguage::Kotlin;
        if (ext == QLatin1String("swift")) return CodeLanguage::Swift;
        if (ext == QLatin1String("php")) return CodeLanguage::Php;
        if (ext == QLatin1String("rb")) return CodeLanguage::Ruby;
        if (ext == QLatin1String("lua")) return CodeLanguage::Lua;
        if (ext == QLatin1String("sh") || ext == QLatin1String("bash") ||
            ext == QLatin1String("zsh") || ext == QLatin1String("fish")) {
            return CodeLanguage::Shell;
        }
        if (ext == QLatin1String("ps1") || ext == QLatin1String("psm1") ||
            ext == QLatin1String("psd1")) {
            return CodeLanguage::PowerShell;
        }
        if (ext == QLatin1String("cmake")) return CodeLanguage::CMake;
        if (ext == QLatin1String("json") || ext == QLatin1String("jsonc") ||
            ext == QLatin1String("geojson")) {
            return CodeLanguage::Json;
        }
        if (ext == QLatin1String("yml") || ext == QLatin1String("yaml")) return CodeLanguage::Yaml;
        if (ext == QLatin1String("toml") || ext == QLatin1String("ini") ||
            ext == QLatin1String("cfg") || ext == QLatin1String("conf")) {
            return CodeLanguage::TomlIni;
        }
        if (ext == QLatin1String("html") || ext == QLatin1String("htm") ||
            ext == QLatin1String("xml") || ext == QLatin1String("svg") ||
            ext == QLatin1String("ui") || ext == QLatin1String("qrc") ||
            ext == QLatin1String("csproj") || ext == QLatin1String("xhtml")) {
            return CodeLanguage::XmlHtml;
        }
        if (ext == QLatin1String("css") || ext == QLatin1String("scss") ||
            ext == QLatin1String("less") || ext == QLatin1String("qss")) {
            return CodeLanguage::Css;
        }
        if (ext == QLatin1String("sql")) return CodeLanguage::Sql;
        if (ext == QLatin1String("md") || ext == QLatin1String("markdown")) {
            return CodeLanguage::Markdown;
        }
    }

    // Shebang 回退识别（无扩展名脚本）
    if (firstLine.startsWith(QStringLiteral("#!"))) {
        const QString sh = firstLine.toLower();
        if (sh.contains(QLatin1String("python"))) return CodeLanguage::Python;
        if (sh.contains(QLatin1String("node")) || sh.contains(QLatin1String("deno")) ||
            sh.contains(QLatin1String("bun"))) {
            return CodeLanguage::JavaScript;
        }
        if (sh.contains(QLatin1String("bash")) || sh.contains(QLatin1String("/sh")) ||
            sh.contains(QLatin1String("zsh")) || sh.contains(QLatin1String("fish"))) {
            return CodeLanguage::Shell;
        }
        if (sh.contains(QLatin1String("pwsh")) || sh.contains(QLatin1String("powershell"))) {
            return CodeLanguage::PowerShell;
        }
        if (sh.contains(QLatin1String("ruby"))) return CodeLanguage::Ruby;
        if (sh.contains(QLatin1String("lua"))) return CodeLanguage::Lua;
    }

    return CodeLanguage::PlainText;
}

QString codeLanguageDisplayName(CodeLanguage lang) {
    switch (lang) {
    case CodeLanguage::PlainText:  return QCoreApplication::translate("sshfm::ui", "纯文本");
    case CodeLanguage::Cpp:        return QStringLiteral("C / C++");
    case CodeLanguage::Java:       return QStringLiteral("Java");
    case CodeLanguage::Python:     return QStringLiteral("Python");
    case CodeLanguage::JavaScript: return QStringLiteral("JavaScript");
    case CodeLanguage::TypeScript: return QStringLiteral("TypeScript");
    case CodeLanguage::Go:         return QStringLiteral("Go");
    case CodeLanguage::Rust:       return QStringLiteral("Rust");
    case CodeLanguage::CSharp:     return QStringLiteral("C#");
    case CodeLanguage::Kotlin:     return QStringLiteral("Kotlin");
    case CodeLanguage::Swift:      return QStringLiteral("Swift");
    case CodeLanguage::Php:        return QStringLiteral("PHP");
    case CodeLanguage::Ruby:       return QStringLiteral("Ruby");
    case CodeLanguage::Lua:        return QStringLiteral("Lua");
    case CodeLanguage::Shell:      return QStringLiteral("Shell");
    case CodeLanguage::PowerShell: return QStringLiteral("PowerShell");
    case CodeLanguage::CMake:      return QStringLiteral("CMake");
    case CodeLanguage::Json:       return QStringLiteral("JSON");
    case CodeLanguage::Yaml:       return QStringLiteral("YAML");
    case CodeLanguage::TomlIni:    return QStringLiteral("TOML / INI");
    case CodeLanguage::XmlHtml:    return QStringLiteral("HTML / XML");
    case CodeLanguage::Css:        return QStringLiteral("CSS / QSS");
    case CodeLanguage::Sql:        return QStringLiteral("SQL");
    case CodeLanguage::Markdown:   return QStringLiteral("Markdown");
    }
    return QCoreApplication::translate("sshfm::ui", "纯文本");
}

SyntaxHighlighter::SyntaxHighlighter(QTextDocument* parent) : QSyntaxHighlighter(parent) {
    rebuildFormats();
    rebuildLanguageSpec();
}

void SyntaxHighlighter::setLanguage(CodeLanguage lang) {
    if (language_ == lang) {
        return;
    }
    language_ = lang;
    rebuildLanguageSpec();
    rehighlight();
}

void SyntaxHighlighter::setDarkTheme(bool dark) {
    if (dark_ == dark) {
        return;
    }
    dark_ = dark;
    rebuildFormats();
    rehighlight();
}

void SyntaxHighlighter::rebuildFormats() {
    const EditorPalette& p = editorPalette(dark_);

    fmtKeyword_ = QTextCharFormat();
    fmtKeyword_.setForeground(p.keyword);
    fmtKeyword_.setFontWeight(QFont::DemiBold);

    fmtType_ = QTextCharFormat();
    fmtType_.setForeground(p.type);

    fmtFunction_ = QTextCharFormat();
    fmtFunction_.setForeground(p.function);

    fmtString_ = QTextCharFormat();
    fmtString_.setForeground(p.string);

    fmtNumber_ = QTextCharFormat();
    fmtNumber_.setForeground(p.number);

    fmtComment_ = QTextCharFormat();
    fmtComment_.setForeground(p.comment);
    fmtComment_.setFontItalic(true);

    fmtPreprocessor_ = QTextCharFormat();
    fmtPreprocessor_.setForeground(p.preprocessor);

    fmtProperty_ = QTextCharFormat();
    fmtProperty_.setForeground(p.property);

    fmtHeading_ = QTextCharFormat();
    fmtHeading_.setForeground(p.heading);
    fmtHeading_.setFontWeight(QFont::Bold);

    for (std::size_t i = 0; i < fmtBrackets_.size(); ++i) {
        fmtBrackets_[i] = QTextCharFormat();
        fmtBrackets_[i].setForeground(p.rainbowBrackets[i]);
        fmtBrackets_[i].setFontWeight(QFont::DemiBold);
    }
}

void SyntaxHighlighter::rebuildLanguageSpec() {
    keywords_.clear();
    types_.clear();
    slashSlashComment_ = false;
    slashStarComment_ = false;
    hashComment_ = false;
    dashDashComment_ = false;
    tripleQuote_ = false;
    singleQuoteString_ = true;
    backtickString_ = false;
    preprocessorHash_ = false;
    decoratorAt_ = false;
    dollarVar_ = false;
    caseInsensitive_ = false;

    switch (language_) {
    case CodeLanguage::Cpp:
        slashSlashComment_ = true;
        slashStarComment_ = true;
        preprocessorHash_ = true;
        keywords_ = makeSet({
            "alignas", "alignof", "and", "asm", "auto", "break", "case", "catch",
            "class", "co_await", "co_return", "co_yield", "concept", "const",
            "consteval", "constexpr", "constinit", "const_cast", "continue",
            "default", "delete", "do", "dynamic_cast", "else", "enum", "explicit",
            "export", "extern", "false", "for", "friend", "goto", "if", "inline",
            "mutable", "namespace", "new", "noexcept", "not", "nullptr", "operator",
            "or", "override", "final", "private", "protected", "public",
            "reinterpret_cast", "requires", "return", "sizeof", "static",
            "static_assert", "static_cast", "struct", "switch", "template", "this",
            "thread_local", "throw", "true", "try", "typedef", "typeid", "typename",
            "union", "using", "virtual", "volatile", "while", "NULL"});
        types_ = makeSet({
            "bool", "char", "char8_t", "char16_t", "char32_t", "double", "float",
            "int", "long", "short", "signed", "unsigned", "void", "wchar_t",
            "size_t", "ssize_t", "ptrdiff_t", "int8_t", "int16_t", "int32_t",
            "int64_t", "uint8_t", "uint16_t", "uint32_t", "uint64_t", "string",
            "wstring", "string_view", "vector", "map", "unordered_map", "set",
            "unordered_set", "array", "deque", "list", "pair", "tuple", "optional",
            "variant", "unique_ptr", "shared_ptr", "weak_ptr", "std",
            "QString", "QByteArray", "QList", "QVector", "QMap", "QHash", "QSet",
            "QObject", "QWidget", "QColor", "QFont", "QRect", "QSize", "QPoint"});
        break;
    case CodeLanguage::Java:
        slashSlashComment_ = true;
        slashStarComment_ = true;
        decoratorAt_ = true;
        keywords_ = makeSet({
            "abstract", "assert", "break", "case", "catch", "class", "continue",
            "default", "do", "else", "enum", "extends", "false", "final", "finally",
            "for", "if", "implements", "import", "instanceof", "interface", "native",
            "new", "null", "package", "private", "protected", "public", "record",
            "return", "sealed", "static", "strictfp", "super", "switch",
            "synchronized", "this", "throw", "throws", "transient", "true", "try",
            "var", "volatile", "while", "yield"});
        types_ = makeSet({
            "boolean", "byte", "char", "double", "float", "int", "long", "short",
            "void", "String", "Object", "Integer", "Long", "Double", "Float",
            "Boolean", "Character", "Byte", "Short", "List", "ArrayList", "Map",
            "HashMap", "Set", "HashSet", "Optional", "Stream", "Exception",
            "RuntimeException", "Override", "Nullable", "NonNull"});
        break;
    case CodeLanguage::Python:
        hashComment_ = true;
        tripleQuote_ = true;
        decoratorAt_ = true;
        keywords_ = makeSet({
            "and", "as", "assert", "async", "await", "break", "class", "continue",
            "def", "del", "elif", "else", "except", "False", "finally", "for",
            "from", "global", "if", "import", "in", "is", "lambda", "match", "case",
            "None", "nonlocal", "not", "or", "pass", "raise", "return", "True",
            "try", "while", "with", "yield", "self", "cls"});
        types_ = makeSet({
            "int", "float", "complex", "str", "bytes", "bytearray", "bool", "list",
            "tuple", "dict", "set", "frozenset", "object", "type", "range", "slice",
            "Exception", "ValueError", "TypeError", "KeyError", "RuntimeError",
            "Optional", "Union", "Any", "List", "Dict", "Tuple", "Set", "Callable",
            "print", "len", "enumerate", "zip", "map", "filter", "sorted", "sum",
            "min", "max", "open", "isinstance", "issubclass", "super", "property"});
        break;
    case CodeLanguage::JavaScript:
    case CodeLanguage::TypeScript:
        slashSlashComment_ = true;
        slashStarComment_ = true;
        backtickString_ = true;
        decoratorAt_ = true;
        keywords_ = makeSet({
            "as", "async", "await", "break", "case", "catch", "class", "const",
            "continue", "debugger", "default", "delete", "do", "else", "enum",
            "export", "extends", "false", "finally", "for", "from", "function",
            "get", "if", "implements", "import", "in", "instanceof", "interface",
            "let", "namespace", "new", "null", "of", "package", "private",
            "protected", "public", "readonly", "return", "set", "static", "super",
            "switch", "this", "throw", "true", "try", "type", "typeof", "undefined",
            "var", "void", "while", "with", "yield", "declare", "keyof", "infer"});
        types_ = makeSet({
            "any", "bigint", "boolean", "never", "number", "object", "string",
            "symbol", "unknown", "Array", "Promise", "Map", "Set", "Record",
            "Partial", "Required", "Readonly", "Pick", "Omit", "Date", "RegExp",
            "Error", "console", "window", "document", "Math", "JSON"});
        break;
    case CodeLanguage::Go:
        slashSlashComment_ = true;
        slashStarComment_ = true;
        backtickString_ = true;
        keywords_ = makeSet({
            "break", "case", "chan", "const", "continue", "default", "defer",
            "else", "fallthrough", "false", "for", "func", "go", "goto", "if",
            "import", "interface", "map", "nil", "package", "range", "return",
            "select", "struct", "switch", "true", "type", "var"});
        types_ = makeSet({
            "any", "bool", "byte", "comparable", "complex64", "complex128", "error",
            "float32", "float64", "int", "int8", "int16", "int32", "int64", "rune",
            "string", "uint", "uint8", "uint16", "uint32", "uint64", "uintptr",
            "make", "len", "cap", "new", "append", "copy", "delete", "panic", "recover"});
        break;
    case CodeLanguage::Rust:
        slashSlashComment_ = true;
        slashStarComment_ = true;
        singleQuoteString_ = false;  // 避免生命周期 'a 被误染成未闭合字符串
        keywords_ = makeSet({
            "as", "async", "await", "break", "const", "continue", "crate", "dyn",
            "else", "enum", "extern", "false", "fn", "for", "if", "impl", "in",
            "let", "loop", "match", "mod", "move", "mut", "pub", "ref", "return",
            "self", "Self", "static", "struct", "super", "trait", "true", "type",
            "unsafe", "use", "where", "while"});
        types_ = makeSet({
            "bool", "char", "str", "i8", "i16", "i32", "i64", "i128", "isize",
            "u8", "u16", "u32", "u64", "u128", "usize", "f32", "f64", "String",
            "Vec", "Option", "Some", "None", "Result", "Ok", "Err", "Box", "Rc",
            "Arc", "HashMap", "HashSet", "BTreeMap"});
        break;
    case CodeLanguage::CSharp:
        slashSlashComment_ = true;
        slashStarComment_ = true;
        preprocessorHash_ = true;
        keywords_ = makeSet({
            "abstract", "as", "async", "await", "base", "break", "case", "catch",
            "class", "const", "continue", "default", "delegate", "do", "else",
            "enum", "event", "explicit", "extern", "false", "finally", "for",
            "foreach", "get", "if", "implicit", "in", "interface", "internal", "is",
            "lock", "namespace", "new", "null", "out", "override", "params",
            "partial", "private", "protected", "public", "readonly", "record", "ref",
            "return", "sealed", "set", "static", "struct", "switch", "this", "throw",
            "true", "try", "typeof", "using", "var", "virtual", "volatile", "while"});
        types_ = makeSet({
            "bool", "byte", "char", "decimal", "double", "dynamic", "float", "int",
            "long", "object", "sbyte", "short", "string", "uint", "ulong", "ushort",
            "void", "Task", "List", "Dictionary", "HashSet", "IEnumerable"});
        break;
    case CodeLanguage::Kotlin:
        slashSlashComment_ = true;
        slashStarComment_ = true;
        decoratorAt_ = true;
        keywords_ = makeSet({
            "abstract", "as", "break", "class", "companion", "const", "continue",
            "data", "do", "else", "enum", "false", "for", "fun", "if", "import",
            "in", "infix", "init", "interface", "internal", "is", "lateinit", "null",
            "object", "open", "operator", "override", "package", "private",
            "protected", "public", "return", "sealed", "super", "suspend", "this",
            "throw", "true", "try", "typealias", "val", "var", "when", "while"});
        types_ = makeSet({
            "Any", "Boolean", "Byte", "Char", "Double", "Float", "Int", "List",
            "Long", "Map", "MutableList", "MutableMap", "Set", "Short", "String", "Unit"});
        break;
    case CodeLanguage::Swift:
        slashSlashComment_ = true;
        slashStarComment_ = true;
        decoratorAt_ = true;
        keywords_ = makeSet({
            "actor", "as", "async", "await", "break", "case", "catch", "class",
            "continue", "default", "defer", "do", "else", "enum", "extension",
            "false", "for", "func", "guard", "if", "import", "in", "init", "inout",
            "internal", "is", "let", "mutating", "nil", "open", "override",
            "private", "protocol", "public", "return", "self", "Self", "static",
            "struct", "super", "switch", "throw", "throws", "true", "try",
            "typealias", "var", "where", "while"});
        types_ = makeSet({
            "Any", "Array", "Bool", "Character", "Dictionary", "Double", "Float",
            "Int", "Optional", "Set", "String", "Void"});
        break;
    case CodeLanguage::Php:
        slashSlashComment_ = true;
        slashStarComment_ = true;
        hashComment_ = true;
        dollarVar_ = true;
        keywords_ = makeSet({
            "abstract", "and", "array", "as", "break", "case", "catch", "class",
            "const", "continue", "declare", "default", "do", "echo", "else",
            "elseif", "empty", "enum", "extends", "false", "final", "finally",
            "fn", "for", "foreach", "function", "global", "if", "implements",
            "include", "instanceof", "interface", "isset", "match", "namespace",
            "new", "null", "or", "private", "protected", "public", "readonly",
            "require", "require_once", "return", "static", "switch", "throw",
            "trait", "true", "try", "use", "var", "while"});
        types_ = makeSet({"bool", "float", "int", "iterable", "mixed", "object", "string", "void"});
        break;
    case CodeLanguage::Ruby:
        hashComment_ = true;
        keywords_ = makeSet({
            "alias", "and", "begin", "break", "case", "class", "def", "defined?",
            "do", "else", "elsif", "end", "ensure", "false", "for", "if", "in",
            "module", "next", "nil", "not", "or", "redo", "rescue", "retry",
            "return", "self", "super", "then", "true", "undef", "unless", "until",
            "when", "while", "yield", "require", "include", "attr_accessor"});
        break;
    case CodeLanguage::Lua:
        dashDashComment_ = true;
        keywords_ = makeSet({
            "and", "break", "do", "else", "elseif", "end", "false", "for",
            "function", "goto", "if", "in", "local", "nil", "not", "or", "repeat",
            "return", "then", "true", "until", "while"});
        break;
    case CodeLanguage::Shell:
        hashComment_ = true;
        backtickString_ = true;
        dollarVar_ = true;
        keywords_ = makeSet({
            "case", "do", "done", "elif", "else", "esac", "export", "fi", "for",
            "function", "if", "in", "local", "readonly", "return", "select", "set",
            "shift", "source", "then", "unset", "until", "while", "exit", "eval",
            "exec", "trap", "true", "false"});
        types_ = makeSet({
            "echo", "printf", "cd", "pwd", "ls", "cp", "mv", "rm", "mkdir", "chmod",
            "chown", "cat", "grep", "sed", "awk", "find", "xargs", "sort", "uniq",
            "head", "tail", "curl", "wget", "tar", "zip", "unzip", "git", "docker",
            "sudo", "systemctl", "ssh", "scp", "python", "python3"});
        break;
    case CodeLanguage::PowerShell:
        hashComment_ = true;
        dollarVar_ = true;
        caseInsensitive_ = true;
        keywords_ = makeSet({
            "begin", "break", "catch", "class", "continue", "do", "else", "elseif",
            "end", "enum", "exit", "filter", "finally", "for", "foreach", "from",
            "function", "if", "in", "param", "process", "return", "switch", "throw",
            "trap", "try", "until", "using", "while"});
        types_ = makeSet({
            "string", "int", "bool", "double", "array", "hashtable", "psobject",
            "write-host", "write-output", "get-item", "set-item", "get-childitem",
            "copy-item", "remove-item", "new-item", "start-process", "test-path",
            "select-string", "select-object", "where-object", "foreach-object"});
        break;
    case CodeLanguage::CMake:
        hashComment_ = true;
        dollarVar_ = true;
        caseInsensitive_ = true;
        keywords_ = makeSet({
            "if", "elseif", "else", "endif", "foreach", "endforeach", "while",
            "endwhile", "function", "endfunction", "macro", "endmacro", "return",
            "break", "continue", "option", "set", "unset", "message", "include",
            "project", "cmake_minimum_required", "add_executable", "add_library",
            "add_subdirectory", "target_link_libraries", "target_include_directories",
            "target_compile_definitions", "target_compile_options", "find_package",
            "install", "add_test", "enable_testing"});
        types_ = makeSet({
            "public", "private", "interface", "static", "shared", "module", "alias",
            "required", "quiet", "on", "off", "true", "false", "fatal_error",
            "status", "warning"});
        break;
    case CodeLanguage::Json:
        slashSlashComment_ = true;  // 兼容 JSONC
        slashStarComment_ = true;
        singleQuoteString_ = false;
        keywords_ = makeSet({"true", "false", "null"});
        break;
    case CodeLanguage::Css:
        slashStarComment_ = true;
        keywords_ = makeSet({
            "important", "inherit", "initial", "unset", "none", "auto", "solid",
            "dashed", "dotted", "transparent", "flex", "grid", "block", "inline",
            "absolute", "relative", "fixed", "sticky", "center", "left", "right",
            "bold", "italic", "normal", "pointer", "hidden", "visible"});
        break;
    case CodeLanguage::Sql:
        dashDashComment_ = true;
        slashStarComment_ = true;
        caseInsensitive_ = true;
        keywords_ = makeSet({
            "select", "from", "where", "insert", "into", "values", "update", "set",
            "delete", "create", "table", "drop", "alter", "index", "primary", "key",
            "foreign", "references", "join", "inner", "left", "right", "outer", "on",
            "group", "by", "order", "asc", "desc", "having", "limit", "offset",
            "union", "all", "distinct", "as", "and", "or", "not", "null", "is",
            "in", "like", "between", "exists", "case", "when", "then", "else", "end",
            "begin", "commit", "rollback", "transaction", "if", "unique", "default",
            "autoincrement", "conflict", "replace", "true", "false"});
        types_ = makeSet({
            "int", "integer", "bigint", "smallint", "text", "varchar", "char",
            "blob", "real", "float", "double", "decimal", "numeric", "boolean",
            "date", "datetime", "timestamp", "json", "uuid"});
        break;
    default:
        break;
    }
}

void SyntaxHighlighter::applyBracketColor(int pos, QChar ch, int& depth) {
    if (isOpenBracket(ch)) {
        const int idx = ((depth % 4) + 4) % 4;
        setFormat(pos, 1, fmtBrackets_[static_cast<std::size_t>(idx)]);
        ++depth;
    } else if (isCloseBracket(ch)) {
        depth = std::max(0, depth - 1);
        const int idx = ((depth % 4) + 4) % 4;
        setFormat(pos, 1, fmtBrackets_[static_cast<std::size_t>(idx)]);
    }
}

void SyntaxHighlighter::highlightBlock(const QString& text) {
    switch (language_) {
    case CodeLanguage::PlainText:
        setCurrentBlockState(0);
        return;
    case CodeLanguage::XmlHtml:
        highlightXmlBlock(text);
        return;
    case CodeLanguage::Yaml:
        highlightYamlBlock(text);
        return;
    case CodeLanguage::TomlIni:
        highlightIniBlock(text);
        return;
    case CodeLanguage::Markdown:
        highlightMarkdownBlock(text);
        return;
    default:
        highlightCodeBlock(text);
        return;
    }
}

void SyntaxHighlighter::highlightCodeBlock(const QString& text) {
    const int n = static_cast<int>(text.size());
    const int prevRaw = previousBlockState();
    int state = (prevRaw >= 0) ? (prevRaw & StateMask) : StateNone;
    int depth = (prevRaw >= 0) ? (prevRaw >> DepthShift) : 0;

    int i = 0;

    // 续接多行块注释 / Python 三引号
    if (state == StateBlockComment) {
        const int endIdx = text.indexOf(QLatin1String("*/"), i);
        if (endIdx < 0) {
            setFormat(0, n, fmtComment_);
            setCurrentBlockState(StateBlockComment | (depth << DepthShift));
            return;
        }
        setFormat(0, endIdx + 2, fmtComment_);
        i = endIdx + 2;
        state = StateNone;
    } else if (state == StateTripleDouble || state == StateTripleSingle) {
        const QString delim = (state == StateTripleDouble) ? QStringLiteral("\"\"\"")
                                                           : QStringLiteral("'''");
        const int endIdx = text.indexOf(delim, i);
        if (endIdx < 0) {
            setFormat(0, n, fmtString_);
            setCurrentBlockState(state | (depth << DepthShift));
            return;
        }
        setFormat(0, endIdx + 3, fmtString_);
        i = endIdx + 3;
        state = StateNone;
    }

    // 检查 C/C++/C# 行首预处理指令 (#include / #pragma / #define / #region)
    if (preprocessorHash_) {
        int lead = 0;
        while (lead < n && text[lead].isSpace()) ++lead;
        if (lead < n && text[lead] == QLatin1Char('#')) {
            int j = lead + 1;
            while (j < n && text[j].isSpace()) ++j;
            while (j < n && isIdentChar(text[j])) ++j;
            setFormat(lead, j - lead, fmtPreprocessor_);
            i = j;
        }
    }

    while (i < n) {
        const QChar ch = text[i];

        // ---- 注释 ----
        if (slashSlashComment_ && ch == QLatin1Char('/') && i + 1 < n &&
            text[i + 1] == QLatin1Char('/')) {
            setFormat(i, n - i, fmtComment_);
            break;
        }
        if (slashStarComment_ && ch == QLatin1Char('/') && i + 1 < n &&
            text[i + 1] == QLatin1Char('*')) {
            const int endIdx = text.indexOf(QLatin1String("*/"), i + 2);
            if (endIdx < 0) {
                setFormat(i, n - i, fmtComment_);
                state = StateBlockComment;
                break;
            }
            setFormat(i, endIdx + 2 - i, fmtComment_);
            i = endIdx + 2;
            continue;
        }
        if (hashComment_ && ch == QLatin1Char('#')) {
            setFormat(i, n - i, fmtComment_);
            break;
        }
        if (dashDashComment_ && ch == QLatin1Char('-') && i + 1 < n &&
            text[i + 1] == QLatin1Char('-')) {
            setFormat(i, n - i, fmtComment_);
            break;
        }

        // ---- Python 三引号 ----
        if (tripleQuote_ && (ch == QLatin1Char('"') || ch == QLatin1Char('\'')) &&
            i + 2 < n && text[i + 1] == ch && text[i + 2] == ch) {
            const QString delim(3, ch);
            const int endIdx = text.indexOf(delim, i + 3);
            if (endIdx < 0) {
                setFormat(i, n - i, fmtString_);
                state = (ch == QLatin1Char('"')) ? StateTripleDouble : StateTripleSingle;
                break;
            }
            setFormat(i, endIdx + 3 - i, fmtString_);
            i = endIdx + 3;
            continue;
        }

        // ---- 字符串 / 字符字面量 ----
        if (ch == QLatin1Char('"') || (singleQuoteString_ && ch == QLatin1Char('\'')) ||
            (backtickString_ && ch == QLatin1Char('`'))) {
            const QChar q = ch;
            int j = i + 1;
            while (j < n) {
                if (q != QLatin1Char('`') && text[j] == QLatin1Char('\\') && j + 1 < n) {
                    j += 2;
                    continue;
                }
                if (text[j] == q) {
                    ++j;
                    break;
                }
                ++j;
            }
            // JSON 属性键（"key":）单独着色，层次更清晰
            if (language_ == CodeLanguage::Json && q == QLatin1Char('"')) {
                int k = j;
                while (k < n && text[k].isSpace()) ++k;
                if (k < n && text[k] == QLatin1Char(':')) {
                    setFormat(i, j - i, fmtProperty_);
                    i = j;
                    continue;
                }
            }
            setFormat(i, j - i, fmtString_);
            i = j;
            continue;
        }

        // ---- 装饰器 / 注解 (@Override, @pytest.fixture) ----
        if (decoratorAt_ && ch == QLatin1Char('@') && i + 1 < n && isIdentStart(text[i + 1])) {
            int j = i + 1;
            while (j < n && (isIdentChar(text[j]) || text[j] == QLatin1Char('.'))) ++j;
            setFormat(i, j - i, fmtPreprocessor_);
            i = j;
            continue;
        }

        // ---- Shell / PHP / PowerShell / CMake 变量 ($var / ${var}) ----
        if (dollarVar_ && ch == QLatin1Char('$') && i + 1 < n &&
            (isIdentStart(text[i + 1]) || text[i + 1] == QLatin1Char('{'))) {
            int j = i + 1;
            if (text[j] == QLatin1Char('{')) {
                const int close = text.indexOf(QLatin1Char('}'), j + 1);
                j = (close >= 0) ? (close + 1) : n;
            } else {
                while (j < n && (isIdentChar(text[j]) || text[j] == QLatin1Char(':'))) ++j;
            }
            setFormat(i, j - i, fmtProperty_);
            i = j;
            continue;
        }

        // ---- 数字字面量 ----
        if (ch.isDigit() && (i == 0 || !isIdentChar(text[i - 1]))) {
            int j = i + 1;
            if (ch == QLatin1Char('0') && j < n &&
                (text[j] == QLatin1Char('x') || text[j] == QLatin1Char('X'))) {
                ++j;
                while (j < n && isHexDigit(text[j])) ++j;
            } else if (ch == QLatin1Char('0') && j < n &&
                       (text[j] == QLatin1Char('b') || text[j] == QLatin1Char('B'))) {
                ++j;
                while (j < n && (text[j] == QLatin1Char('0') || text[j] == QLatin1Char('1') ||
                                 text[j] == QLatin1Char('_'))) {
                    ++j;
                }
            } else {
                while (j < n && (text[j].isDigit() || text[j] == QLatin1Char('_') ||
                                 text[j] == QLatin1Char('.'))) {
                    ++j;
                }
                if (j < n && (text[j] == QLatin1Char('e') || text[j] == QLatin1Char('E'))) {
                    ++j;
                    if (j < n && (text[j] == QLatin1Char('+') || text[j] == QLatin1Char('-'))) {
                        ++j;
                    }
                    while (j < n && text[j].isDigit()) ++j;
                }
                while (j < n && (text[j] == QLatin1Char('u') || text[j] == QLatin1Char('U') ||
                                 text[j] == QLatin1Char('l') || text[j] == QLatin1Char('L') ||
                                 text[j] == QLatin1Char('f') || text[j] == QLatin1Char('F'))) {
                    ++j;
                }
            }
            setFormat(i, j - i, fmtNumber_);
            i = j;
            continue;
        }

        // ---- 彩虹括号 ----
        if (isOpenBracket(ch) || isCloseBracket(ch)) {
            applyBracketColor(i, ch, depth);
            ++i;
            continue;
        }

        // ---- CSS 属性名（color:）----
        if (language_ == CodeLanguage::Css && (isIdentStart(ch) || ch == QLatin1Char('-'))) {
            int j = i + 1;
            while (j < n && (isIdentChar(text[j]) || text[j] == QLatin1Char('-'))) ++j;
            const QString word = text.mid(i, j - i);
            int k = j;
            while (k < n && text[k].isSpace()) ++k;
            if (depth > 0 && k < n && text[k] == QLatin1Char(':')) {
                setFormat(i, j - i, fmtProperty_);
            } else if (keywords_.contains(word.toLower())) {
                setFormat(i, j - i, fmtKeyword_);
            }
            i = j;
            continue;
        }

        // ---- 标识符：关键字 / 类型 / 函数调用 ----
        if (isIdentStart(ch)) {
            int j = i + 1;
            while (j < n && (isIdentChar(text[j]) ||
                             (language_ == CodeLanguage::PowerShell && text[j] == QLatin1Char('-')))) {
                ++j;
            }
            const QString word = text.mid(i, j - i);
            const QString lookup = caseInsensitive_ ? word.toLower() : word;
            if (keywords_.contains(lookup)) {
                setFormat(i, j - i, fmtKeyword_);
            } else if (types_.contains(lookup)) {
                setFormat(i, j - i, fmtType_);
            } else {
                int k = j;
                while (k < n && text[k].isSpace()) ++k;
                if (k < n && text[k] == QLatin1Char('(')) {
                    setFormat(i, j - i, fmtFunction_);
                }
            }
            i = j;
            continue;
        }

        ++i;
    }

    setCurrentBlockState(state | (depth << DepthShift));
}

void SyntaxHighlighter::highlightXmlBlock(const QString& text) {
    const int n = static_cast<int>(text.size());
    const int prevRaw = previousBlockState();
    int state = (prevRaw >= 0) ? (prevRaw & StateMask) : StateNone;
    int i = 0;

    if (state == StateHtmlComment) {
        const int endIdx = text.indexOf(QLatin1String("-->"), 0);
        if (endIdx < 0) {
            setFormat(0, n, fmtComment_);
            setCurrentBlockState(StateHtmlComment);
            return;
        }
        setFormat(0, endIdx + 3, fmtComment_);
        i = endIdx + 3;
        state = StateNone;
    }

    while (i < n) {
        if (text.mid(i, 4) == QLatin1String("<!--")) {
            const int endIdx = text.indexOf(QLatin1String("-->"), i + 4);
            if (endIdx < 0) {
                setFormat(i, n - i, fmtComment_);
                state = StateHtmlComment;
                break;
            }
            setFormat(i, endIdx + 3 - i, fmtComment_);
            i = endIdx + 3;
            continue;
        }
        if (text[i] == QLatin1Char('<')) {
            int j = i + 1;
            setFormat(i, 1, fmtBrackets_[0]);
            if (j < n && (text[j] == QLatin1Char('/') || text[j] == QLatin1Char('?') ||
                          text[j] == QLatin1Char('!'))) {
                setFormat(j, 1, fmtBrackets_[0]);
                ++j;
            }
            const int nameStart = j;
            while (j < n && (isIdentChar(text[j]) || text[j] == QLatin1Char('-') ||
                             text[j] == QLatin1Char(':'))) {
                ++j;
            }
            if (j > nameStart) {
                setFormat(nameStart, j - nameStart, fmtKeyword_);
            }
            // 标签属性与属性值
            while (j < n && text[j] != QLatin1Char('>')) {
                if (text[j] == QLatin1Char('"') || text[j] == QLatin1Char('\'')) {
                    const QChar q = text[j];
                    int k = j + 1;
                    while (k < n && text[k] != q) ++k;
                    if (k < n) ++k;
                    setFormat(j, k - j, fmtString_);
                    j = k;
                    continue;
                }
                if (isIdentStart(text[j])) {
                    const int attrStart = j;
                    while (j < n && (isIdentChar(text[j]) || text[j] == QLatin1Char('-') ||
                                     text[j] == QLatin1Char(':'))) {
                        ++j;
                    }
                    setFormat(attrStart, j - attrStart, fmtProperty_);
                    continue;
                }
                if (text[j] == QLatin1Char('/') || text[j] == QLatin1Char('?')) {
                    setFormat(j, 1, fmtBrackets_[0]);
                }
                ++j;
            }
            if (j < n && text[j] == QLatin1Char('>')) {
                setFormat(j, 1, fmtBrackets_[0]);
                ++j;
            }
            i = j;
            continue;
        }
        ++i;
    }

    setCurrentBlockState(state);
}

void SyntaxHighlighter::highlightYamlBlock(const QString& text) {
    const int n = static_cast<int>(text.size());
    int i = 0;
    while (i < n && text[i].isSpace()) ++i;
    if (i < n && text[i] == QLatin1Char('#')) {
        setFormat(i, n - i, fmtComment_);
        return;
    }
    if (i < n && text[i] == QLatin1Char('-') && (i + 1 == n || text[i + 1].isSpace())) {
        setFormat(i, 1, fmtKeyword_);
        ++i;
        while (i < n && text[i].isSpace()) ++i;
    }
    const int colon = text.indexOf(QLatin1Char(':'), i);
    if (colon > i) {
        const QString key = text.mid(i, colon - i);
        if (!key.contains(QLatin1Char('"')) && !key.contains(QLatin1Char('\''))) {
            setFormat(i, colon - i, fmtProperty_);
            i = colon + 1;
        }
    }
    int depth = 0;
    while (i < n) {
        const QChar ch = text[i];
        if (ch == QLatin1Char('#') && (i == 0 || text[i - 1].isSpace())) {
            setFormat(i, n - i, fmtComment_);
            break;
        }
        if (ch == QLatin1Char('"') || ch == QLatin1Char('\'')) {
            int j = i + 1;
            while (j < n && text[j] != ch) {
                if (text[j] == QLatin1Char('\\') && j + 1 < n) j += 2;
                else ++j;
            }
            if (j < n) ++j;
            setFormat(i, j - i, fmtString_);
            i = j;
            continue;
        }
        if (isOpenBracket(ch) || isCloseBracket(ch)) {
            applyBracketColor(i, ch, depth);
            ++i;
            continue;
        }
        if (ch.isDigit() && (i == 0 || !isIdentChar(text[i - 1]))) {
            int j = i + 1;
            while (j < n && (text[j].isDigit() || text[j] == QLatin1Char('.'))) ++j;
            setFormat(i, j - i, fmtNumber_);
            i = j;
            continue;
        }
        if (isIdentStart(ch)) {
            int j = i + 1;
            while (j < n && isIdentChar(text[j])) ++j;
            const QString w = text.mid(i, j - i).toLower();
            if (w == QLatin1String("true") || w == QLatin1String("false") ||
                w == QLatin1String("null") || w == QLatin1String("yes") ||
                w == QLatin1String("no")) {
                setFormat(i, j - i, fmtKeyword_);
            }
            i = j;
            continue;
        }
        ++i;
    }
}

void SyntaxHighlighter::highlightIniBlock(const QString& text) {
    const int n = static_cast<int>(text.size());
    int i = 0;
    while (i < n && text[i].isSpace()) ++i;
    if (i >= n) return;
    if (text[i] == QLatin1Char('#') || text[i] == QLatin1Char(';')) {
        setFormat(i, n - i, fmtComment_);
        return;
    }
    if (text[i] == QLatin1Char('[')) {
        const int close = text.indexOf(QLatin1Char(']'), i + 1);
        if (close > i) {
            setFormat(i, close - i + 1, fmtHeading_);
            return;
        }
    }
    const int eq = text.indexOf(QLatin1Char('='), i);
    if (eq > i) {
        setFormat(i, eq - i, fmtProperty_);
        i = eq + 1;
        while (i < n) {
            if (text[i] == QLatin1Char('"') || text[i] == QLatin1Char('\'')) {
                const QChar q = text[i];
                int j = i + 1;
                while (j < n && text[j] != q) ++j;
                if (j < n) ++j;
                setFormat(i, j - i, fmtString_);
                i = j;
                continue;
            }
            if (text[i] == QLatin1Char('#') && text[i - 1].isSpace()) {
                setFormat(i, n - i, fmtComment_);
                break;
            }
            ++i;
        }
    }
}

void SyntaxHighlighter::highlightMarkdownBlock(const QString& text) {
    const int n = static_cast<int>(text.size());
    if (text.startsWith(QLatin1String("```"))) {
        setFormat(0, n, fmtPreprocessor_);
        setCurrentBlockState(previousBlockState() == StateBlockComment ? StateNone
                                                                       : StateBlockComment);
        return;
    }
    if (previousBlockState() == StateBlockComment) {
        setFormat(0, n, fmtString_);
        setCurrentBlockState(StateBlockComment);
        return;
    }
    setCurrentBlockState(StateNone);

    // 标题
    if (text.startsWith(QLatin1Char('#'))) {
        int h = 0;
        while (h < n && text[h] == QLatin1Char('#')) ++h;
        if (h < n && text[h] == QLatin1Char(' ')) {
            setFormat(0, n, fmtHeading_);
            return;
        }
    }
    // 引用
    if (text.startsWith(QLatin1Char('>'))) {
        setFormat(0, n, fmtComment_);
        return;
    }
    // 行内代码 `...`
    int i = 0;
    while (i < n) {
        if (text[i] == QLatin1Char('`')) {
            const int end = text.indexOf(QLatin1Char('`'), i + 1);
            if (end > i) {
                setFormat(i, end - i + 1, fmtPreprocessor_);
                i = end + 1;
                continue;
            }
        }
        ++i;
    }
    // 粗体 **...**
    static const QRegularExpression kBold(QStringLiteral("\\*\\*[^*]+\\*\\*"));
    auto it = kBold.globalMatch(text);
    while (it.hasNext()) {
        const auto m = it.next();
        QTextCharFormat f;
        f.setFontWeight(QFont::Bold);
        f.setForeground(editorPalette(dark_).number);
        setFormat(static_cast<int>(m.capturedStart()), static_cast<int>(m.capturedLength()), f);
    }
    // 链接 [text](url)
    static const QRegularExpression kLink(QStringLiteral("\\[([^\\]]+)\\]\\(([^)]+)\\)"));
    auto lit = kLink.globalMatch(text);
    while (lit.hasNext()) {
        const auto m = lit.next();
        setFormat(static_cast<int>(m.capturedStart(1)), static_cast<int>(m.capturedLength(1)),
                  fmtFunction_);
        setFormat(static_cast<int>(m.capturedStart(2)), static_cast<int>(m.capturedLength(2)),
                  fmtProperty_);
    }
}

} // namespace sshfm::ui
