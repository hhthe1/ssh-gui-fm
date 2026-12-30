#include "ui/code_editor.hpp"
#include "ui/theme.hpp"

#include <QFontDatabase>
#include <QFontMetricsF>
#include <QKeyEvent>
#include <QPainter>
#include <QPalette>
#include <QTextBlock>
#include <QTextCursor>

#include <algorithm>
#include <cmath>

namespace sshfm::ui {

class LineNumberArea : public QWidget {
public:
    explicit LineNumberArea(CodeEditor* editor) : QWidget(editor), editor_(editor) {}
    QSize sizeHint() const override { return QSize(editor_->lineNumberAreaWidth(), 0); }

protected:
    void paintEvent(QPaintEvent* event) override { editor_->lineNumberAreaPaintEvent(event); }

private:
    CodeEditor* editor_;
};

namespace {

bool isOpenParen(QChar c) {
    return c == QLatin1Char('(') || c == QLatin1Char('[') || c == QLatin1Char('{');
}

bool isCloseParen(QChar c) {
    return c == QLatin1Char(')') || c == QLatin1Char(']') || c == QLatin1Char('}');
}

QChar matchingParen(QChar c) {
    switch (c.unicode()) {
    case '(': return QLatin1Char(')');
    case '[': return QLatin1Char(']');
    case '{': return QLatin1Char('}');
    case ')': return QLatin1Char('(');
    case ']': return QLatin1Char('[');
    case '}': return QLatin1Char('{');
    default:  return QChar();
    }
}

QFont pickEditorFont() {
    const QStringList preferred = {
        QStringLiteral("Cascadia Code"),
        QStringLiteral("JetBrains Mono"),
        QStringLiteral("Fira Code"),
        QStringLiteral("Source Code Pro"),
        QStringLiteral("Consolas"),
    };
    const QStringList installed = QFontDatabase::families();
    QFont font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    for (const QString& name : preferred) {
        if (installed.contains(name, Qt::CaseInsensitive)) {
            font.setFamily(name);
            break;
        }
    }
    font.setPointSize(10);
    font.setStyleHint(QFont::Monospace);
    return font;
}

} // namespace

CodeEditor::CodeEditor(QWidget* parent) : QPlainTextEdit(parent) {
    lineNumberArea_ = new LineNumberArea(this);
    highlighter_ = new SyntaxHighlighter(document());

    const QFont mono = pickEditorFont();
    setFont(mono);
    setLineWrapMode(QPlainTextEdit::NoWrap);
    setTabStopDistance(QFontMetricsF(mono).horizontalAdvance(QLatin1Char(' ')) * 4.0);
    setFrameShape(QFrame::NoFrame);

    connect(this, &QPlainTextEdit::blockCountChanged, this,
            &CodeEditor::updateLineNumberAreaWidth);
    connect(this, &QPlainTextEdit::updateRequest, this, &CodeEditor::updateLineNumberArea);
    connect(this, &QPlainTextEdit::cursorPositionChanged, this, [this] {
        rebuildExtraSelections();
        const QTextCursor c = textCursor();
        const int line = c.blockNumber() + 1;
        const int col = c.positionInBlock() + 1;
        const int sel = std::abs(c.selectionEnd() - c.selectionStart());
        emit cursorPositionInfoChanged(line, col, sel);
    });
    connect(this, &QPlainTextEdit::selectionChanged, this, [this] {
        const QTextCursor c = textCursor();
        emit cursorPositionInfoChanged(c.blockNumber() + 1, c.positionInBlock() + 1,
                                       std::abs(c.selectionEnd() - c.selectionStart()));
    });

    applyThemePalette();
    updateLineNumberAreaWidth(0);
    rebuildExtraSelections();
}

void CodeEditor::setLanguage(CodeLanguage lang) {
    highlighter_->setLanguage(lang);
    rebuildExtraSelections();
}

void CodeEditor::setDarkTheme(bool dark) {
    if (dark_ == dark) {
        return;
    }
    dark_ = dark;
    highlighter_->setDarkTheme(dark);
    applyThemePalette();
    rebuildExtraSelections();
    lineNumberArea_->update();
}

void CodeEditor::setCustomSurfaceColors(const QColor& bg, const QColor& fg,
                                        const QColor& accent) {
    customBg_ = bg;
    customFg_ = fg;
    customAccent_ = accent;
    applyThemePalette();
    rebuildExtraSelections();
    lineNumberArea_->update();
}

void CodeEditor::setBackgroundImage(const QString& imagePath, int opacityPercent) {
    bgOpacity_ = std::clamp(opacityPercent, 0, 100);
    bgPixmap_ = imagePath.trimmed().isEmpty() ? QPixmap() : QPixmap(imagePath.trimmed());
    applyThemePalette();
    viewport()->update();
}

void CodeEditor::applyThemePalette() {
    const EditorPalette& p = editorPalette(dark_);
    const QColor bg = customBg_.isValid() ? customBg_ : p.background;
    const QColor fg = customFg_.isValid() ? customFg_ : p.foreground;
    const bool hasImg = !bgPixmap_.isNull() && bgOpacity_ > 0;
    viewport()->setAutoFillBackground(!hasImg);
    // 使用高优先级对象级样式覆盖全局 QPlainTextEdit QSS，保证深/浅/自定义主题即时生效
    setStyleSheet(QStringLiteral(
                      "QPlainTextEdit { background-color: %1; color: %2; "
                      "selection-background-color: %3; selection-color: %4; "
                      "border: none; padding: 0px; }")
                      .arg(hasImg ? QStringLiteral("transparent") : bg.name(), fg.name(),
                           p.selectionBg.name(), p.selectionFg.name()));
    viewport()->update();
}

void CodeEditor::paintEvent(QPaintEvent* event) {
    if (!bgPixmap_.isNull() && bgOpacity_ > 0) {
        const EditorPalette& p = editorPalette(dark_);
        const QColor bg = customBg_.isValid() ? customBg_ : p.background;
        QPainter painter(viewport());
        paintCoverBackground(painter, viewport()->rect(), bg, bgPixmap_, bgOpacity_);
    }
    QPlainTextEdit::paintEvent(event);
}

int CodeEditor::lineNumberAreaWidth() const {
    int digits = 2;
    int max = std::max(1, blockCount());
    while (max >= 10) {
        max /= 10;
        ++digits;
    }
    digits = std::max(digits, 3);
    const int charW = fontMetrics().horizontalAdvance(QLatin1Char('9'));
    return 14 + charW * digits + 10;
}

void CodeEditor::updateLineNumberAreaWidth(int /*newBlockCount*/) {
    setViewportMargins(lineNumberAreaWidth(), 0, 0, 0);
}

void CodeEditor::updateLineNumberArea(const QRect& rect, int dy) {
    if (dy != 0) {
        lineNumberArea_->scroll(0, dy);
    } else {
        lineNumberArea_->update(0, rect.y(), lineNumberArea_->width(), rect.height());
    }
    if (rect.contains(viewport()->rect())) {
        updateLineNumberAreaWidth(0);
    }
}

void CodeEditor::resizeEvent(QResizeEvent* event) {
    QPlainTextEdit::resizeEvent(event);
    const QRect cr = contentsRect();
    lineNumberArea_->setGeometry(QRect(cr.left(), cr.top(), lineNumberAreaWidth(), cr.height()));
}

void CodeEditor::lineNumberAreaPaintEvent(QPaintEvent* event) {
    const EditorPalette& p = editorPalette(dark_);
    QPainter painter(lineNumberArea_);
    painter.fillRect(event->rect(), p.gutterBg);

    // 右侧细分隔线
    painter.setPen(p.gutterBorder);
    painter.drawLine(lineNumberArea_->width() - 1, event->rect().top(),
                     lineNumberArea_->width() - 1, event->rect().bottom());

    QTextBlock block = firstVisibleBlock();
    int blockNumber = block.blockNumber();
    const int curBlock = textCursor().blockNumber();
    int top = qRound(blockBoundingGeometry(block).translated(contentOffset()).top());
    int bottom = top + qRound(blockBoundingRect(block).height());

    const QFont normalFont = font();
    QFont boldFont = normalFont;
    boldFont.setBold(true);

    while (block.isValid() && top <= event->rect().bottom()) {
        if (block.isVisible() && bottom >= event->rect().top()) {
            const bool active = (blockNumber == curBlock);
            if (active) {
                painter.fillRect(0, top, lineNumberArea_->width() - 1,
                                 fontMetrics().height(), p.currentLineBg);
            }
            painter.setFont(active ? boldFont : normalFont);
            painter.setPen(active ? p.gutterActiveFg : p.gutterFg);
            painter.drawText(0, top, lineNumberArea_->width() - 10, fontMetrics().height(),
                             Qt::AlignRight | Qt::AlignVCenter, QString::number(blockNumber + 1));
        }
        block = block.next();
        top = bottom;
        bottom = top + qRound(blockBoundingRect(block).height());
        ++blockNumber;
    }
}

void CodeEditor::setSearchHighlights(const QList<QTextEdit::ExtraSelection>& selections) {
    searchSelections_ = selections;
    rebuildExtraSelections();
}

void CodeEditor::rebuildExtraSelections() {
    const EditorPalette& p = editorPalette(dark_);
    QList<QTextEdit::ExtraSelection> all;

    // 1) 当前行高亮（最低层级）
    if (!isReadOnly()) {
        QTextEdit::ExtraSelection lineSel;
        QColor curLine = p.currentLineBg;
        if (!bgPixmap_.isNull() && bgOpacity_ > 0) {
            curLine.setAlpha(dark_ ? 95 : 110);
        }
        lineSel.format.setBackground(curLine);
        lineSel.format.setProperty(QTextFormat::FullWidthSelection, true);
        lineSel.cursor = textCursor();
        lineSel.cursor.clearSelection();
        all.push_back(lineSel);
    }

    // 2) 查找匹配高亮（中间层）
    all.append(searchSelections_);

    // 3) 光标相邻括号配对高亮（最高层）
    all.append(buildBracketMatchSelections());

    setExtraSelections(all);
    lineNumberArea_->update();
}

QList<QTextEdit::ExtraSelection> CodeEditor::buildBracketMatchSelections() const {
    QList<QTextEdit::ExtraSelection> result;
    QTextDocument* doc = document();
    const int pos = textCursor().position();
    const int maxPos = std::max(0, doc->characterCount() - 1);

    int checkPos = -1;
    QChar ch;
    if (pos < maxPos) {
        const QChar right = doc->characterAt(pos);
        if (isOpenParen(right) || isCloseParen(right)) {
            checkPos = pos;
            ch = right;
        }
    }
    if (checkPos < 0 && pos > 0) {
        const QChar left = doc->characterAt(pos - 1);
        if (isOpenParen(left) || isCloseParen(left)) {
            checkPos = pos - 1;
            ch = left;
        }
    }
    if (checkPos < 0) {
        return result;
    }

    const QChar target = matchingParen(ch);
    const int step = isOpenParen(ch) ? 1 : -1;
    int depth = 0;
    int matchPos = -1;
    constexpr int kScanLimit = 8000;

    for (int p = checkPos, scanned = 0; p >= 0 && p < maxPos && scanned < kScanLimit;
         p += step, ++scanned) {
        const QChar c = doc->characterAt(p);
        if (c == ch) {
            ++depth;
        } else if (c == target) {
            --depth;
            if (depth == 0) {
                matchPos = p;
                break;
            }
        }
    }

    const EditorPalette& pal = editorPalette(dark_);
    auto makeSel = [&](int index, bool matched) {
        QTextEdit::ExtraSelection sel;
        QTextCursor cur(doc);
        cur.setPosition(index);
        cur.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor);
        sel.cursor = cur;
        sel.format.setBackground(matched ? pal.matchBracketBg : pal.badBracketBg);
        sel.format.setForeground(matched ? pal.matchBracketFg : pal.badBracketFg);
        sel.format.setFontWeight(QFont::Bold);
        return sel;
    };

    if (matchPos >= 0) {
        result.push_back(makeSel(checkPos, true));
        result.push_back(makeSel(matchPos, true));
    } else {
        result.push_back(makeSel(checkPos, false));
    }
    return result;
}

void CodeEditor::indentSelection(bool unindent) {
    QTextCursor cur = textCursor();
    const int startPos = cur.selectionStart();
    const int endPos = cur.selectionEnd();

    if (startPos == endPos && !unindent) {
        cur.insertText(QStringLiteral("    "));
        return;
    }

    QTextBlock first = document()->findBlock(startPos);
    QTextBlock last = document()->findBlock(endPos);
    if (endPos > startPos && last.position() == endPos) {
        last = last.previous();
    }

    cur.beginEditBlock();
    for (QTextBlock b = first; b.isValid() && b.blockNumber() <= last.blockNumber();
         b = b.next()) {
        QTextCursor lineCur(b);
        if (unindent) {
            const QString t = b.text();
            int removeCount = 0;
            if (!t.isEmpty() && t[0] == QLatin1Char('\t')) {
                removeCount = 1;
            } else {
                while (removeCount < 4 && removeCount < t.size() &&
                       t[removeCount] == QLatin1Char(' ')) {
                    ++removeCount;
                }
            }
            if (removeCount > 0) {
                lineCur.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor,
                                     removeCount);
                lineCur.removeSelectedText();
            }
        } else {
            lineCur.insertText(QStringLiteral("    "));
        }
    }
    cur.endEditBlock();
}

void CodeEditor::keyPressEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_Tab && event->modifiers() == Qt::NoModifier) {
        indentSelection(false);
        return;
    }
    if (event->key() == Qt::Key_Backtab ||
        (event->key() == Qt::Key_Tab && (event->modifiers() & Qt::ShiftModifier))) {
        indentSelection(true);
        return;
    }
    if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
        QTextCursor cur = textCursor();
        const QString lineText = cur.block().text();
        const int col = cur.positionInBlock();
        QString indent;
        for (QChar ch : lineText) {
            if (ch == QLatin1Char(' ') || ch == QLatin1Char('\t')) {
                indent.push_back(ch);
            } else {
                break;
            }
        }
        const QString beforeCursor = lineText.left(col).trimmed();
        if (!beforeCursor.isEmpty()) {
            const QChar last = beforeCursor.back();
            if (last == QLatin1Char('{') || last == QLatin1Char(':') || last == QLatin1Char('(') ||
                last == QLatin1Char('[')) {
                indent.append(QStringLiteral("    "));
            }
        }
        cur.insertText(QLatin1Char('\n') + indent);
        ensureCursorVisible();
        return;
    }
    QPlainTextEdit::keyPressEvent(event);
}

} // namespace sshfm::ui
