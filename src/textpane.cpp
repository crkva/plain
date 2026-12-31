#include "textpane.h"

#include "canvas.h"
#include "terminalinput.h"
#include "theme.h"

#include <QAbstractTextDocumentLayout>
#include <QTextBlock>
#include <QTextDocument>
#include <QTextLayout>
#include <algorithm>
#include <climits>

namespace {

// Lays nothing out: a terminal needs no fonts, and may be on a machine that
// has none. Without any layout, though, a QTextDocument doesn't say what
// changed, which the colors and the rows here follow.
class NoLayout : public QAbstractTextDocumentLayout {
public:
    using QAbstractTextDocumentLayout::QAbstractTextDocumentLayout;

    void draw(QPainter *, const PaintContext &) override {}
    int hitTest(const QPointF &, Qt::HitTestAccuracy) const override { return -1; }
    int pageCount() const override { return 1; }
    QSizeF documentSize() const override { return {}; }
    QRectF frameBoundingRect(QTextFrame *) const override { return {}; }
    QRectF blockBoundingRect(const QTextBlock &) const override { return {}; }

protected:
    void documentChanged(int, int, int) override {}
};

int cellsOf(const Glyph &glyph, int column) {
    return glyph.character == U'\t' ? Cells::tabWidth(column) : glyph.width;
}

} // namespace

TextPane::TextPane(QTextDocument *document, QObject *parent) : QObject(parent), m_document(document) {
    m_document->setDocumentLayout(new NoLayout(m_document));
    m_cursor = QTextCursor(m_document);
    measureAll();
    connect(m_document, &QTextDocument::contentsChange, this, [this](int from, int, int added) { remeasure(from, added); });
}

void TextPane::select(int start, int end) {
    m_cursor.setPosition(start);
    m_cursor.setPosition(end, QTextCursor::KeepAnchor);
}

// Measuring.

QVector<TextPane::Row> TextPane::rowsOf(const QTextBlock &line) const {
    if (!m_wrap || m_measures.value(line.blockNumber()) == 1)
        return {{0, line.length() - 1}};
    const auto known = m_breaks.constFind(line.blockNumber());
    if (known != m_breaks.constEnd())
        return *known;
    return *m_breaks.insert(line.blockNumber(), Cells::wrap(line.text(), m_width));
}

int TextPane::measure(const QTextBlock &line) const {
    return m_wrap ? int(Cells::wrap(line.text(), m_width).size()) : Cells::lineWidth(line.text());
}

void TextPane::measureAll() {
    m_measures.clear();
    m_measures.reserve(m_document->blockCount());
    for (QTextBlock line = m_document->begin(); line.isValid(); line = line.next())
        m_measures << measure(line);
    m_before.clear();
    m_breaks.clear();
    m_widest = -1;
}

// Only the lines an edit touched, however long the text.
void TextPane::remeasure(int from, int added) {
    const QTextBlock first = m_document->findBlock(from);
    QTextBlock last = m_document->findBlock(from + added);
    if (!last.isValid())
        last = m_document->lastBlock();
    const int number = first.blockNumber(), now = last.blockNumber() - number + 1;
    const int before = now - (m_document->blockCount() - int(m_measures.size()));
    if (!first.isValid() || now < 1 || before < 0 || number + before > m_measures.size()) {
        measureAll();
        return;
    }
    QVector<int> measures;
    for (QTextBlock line = first; line.isValid() && measures.size() < now; line = line.next())
        measures << measure(line);
    if (now == before) {
        std::copy(measures.cbegin(), measures.cend(), m_measures.begin() + number);
    } else {
        m_measures = m_measures.mid(0, number) + measures + m_measures.mid(number + before);
    }
    m_before.clear();
    m_breaks.clear();
    m_widest = -1;
}

int TextPane::rowCount() const {
    if (!m_wrap)
        return int(m_measures.size());
    if (m_before.isEmpty()) {
        m_before.reserve(m_measures.size() + 1);
        m_before << 0;
        for (int rows : m_measures)
            m_before << m_before.last() + rows;
    }
    return m_before.last();
}

int TextPane::firstRowOf(const QTextBlock &line) const {
    rowCount();
    return 1 + (m_wrap ? m_before.at(line.blockNumber()) : line.blockNumber());
}

QTextBlock TextPane::lineAt(int row, int *within) const {
    const int index = qBound(1, row, rowCount()) - 1;
    int number = index;
    if (m_wrap)
        number = int(std::upper_bound(m_before.cbegin(), m_before.cend(), index) - m_before.cbegin()) - 1;
    *within = m_wrap ? index - m_before.at(number) : 0;
    return m_document->findBlockByNumber(number);
}

int TextPane::contentWidth() const {
    if (m_wrap)
        return m_width;
    if (m_widest < 0)
        m_widest = *std::max_element(m_measures.cbegin(), m_measures.cend());
    // One more, for the cursor after the longest line.
    return m_widest + 1;
}

QPoint TextPane::cellOf(int position) const {
    const QTextBlock line = m_document->findBlock(position);
    const int offset = position - line.position();
    const QVector<Row> rows = rowsOf(line);
    qsizetype row = rows.size() - 1;
    while (row > 0 && rows.at(row).first > offset)
        --row;
    const int from = rows.at(row).first;
    return {Cells::lineWidth(line.text().mid(from, offset - from)), firstRowOf(line) + int(row)};
}

int TextPane::positionAt(const QPoint &cell) const {
    int within = 0;
    const QTextBlock line = lineAt(cell.y(), &within);
    const QVector<Row> rows = rowsOf(line);
    const auto [from, to] = rows.at(within);
    const int start = line.position() + from;
    int column = 0, last = 0;
    for (const Glyph &glyph : Cells::glyphs(line.text().mid(from, to - from))) {
        const int width = cellsOf(glyph, column);
        if (cell.x() < column + width) {
            // Before the character, or after a wide one by its far half.
            const bool after = width > 1 && 2 * (cell.x() - column) >= width;
            return start + glyph.start + (after ? glyph.length : 0);
        }
        column += width;
        last = glyph.start;
    }
    // Past the end of a row that goes on below: before the space it broke at,
    // since after it is the next row's start.
    return within + 1 < rows.size() ? start + last : line.position() + to;
}

// Scrolling.

void TextPane::scrollTo(const QPoint &corner) {
    m_corner.setX(qBound(0, corner.x(), qMax(0, contentWidth() - m_width)));
    m_corner.setY(qBound(0, corner.y(), qMax(0, contentHeight() - m_height)));
}

void TextPane::scroll(const QPoint &steps) { scrollTo(m_corner + steps); }

void TextPane::showCursor(bool withContext) {
    const QPoint at = cellOf(m_cursor.position());
    const int rows = withContext ? qMin(1, (m_height - 1) / 2) : 0, columns = withContext ? qMin(3, (m_width - 1) / 2) : 0;
    QPoint corner = m_corner;
    if (at.y() - rows < corner.y())
        corner.setY(at.y() - rows);
    else if (at.y() + rows >= corner.y() + m_height)
        corner.setY(at.y() + rows - m_height + 1);
    if (at.x() - columns < corner.x())
        corner.setX(at.x() - columns);
    else if (at.x() + columns >= corner.x() + m_width)
        corner.setX(at.x() + columns - m_width + 1);
    scrollTo(corner);
}

void TextPane::keepPlace(const std::function<void()> &change) {
    const int row = cellOf(m_cursor.position()).y();
    const bool inView = row >= m_corner.y() && row < m_corner.y() + m_height;
    const int top = m_corner.y() > 0 ? positionAt({0, m_corner.y()}) : -1;
    change();
    scrollTo({m_corner.x(), top < 0 ? 0 : cellOf(top).y()});
    if (inView)
        showCursor();
}

void TextPane::setWrap(bool wrap) {
    if (wrap == m_wrap)
        return;
    keepPlace([&] {
        m_wrap = wrap;
        measureAll();
    });
}

void TextPane::setArea(const QRect &area) {
    // A blank column, the numbers, and two more to the text; after it, one for
    // a cursor at the end of a full row, and one for the scrollbar.
    const int gutter = qMax(3, int(QString::number(m_document->blockCount()).size())) + 3;
    const int width = qMax(1, area.width() - gutter - 2);
    const bool sideways = !m_wrap && contentWidth() > width;
    const int height = qMax(1, area.height() - (sideways ? 1 : 0));
    m_area = area;
    m_gutter = gutter;
    if (width == m_width && height == m_height) {
        scrollTo(m_corner);
        return;
    }
    keepPlace([&] {
        const bool rewraps = m_wrap && width != m_width;
        m_width = width;
        m_height = height;
        if (rewraps)
            measureAll();
    });
}

// Moving.

void TextPane::moveTo(int position, bool select) {
    m_cursor.setPosition(position, select ? QTextCursor::KeepAnchor : QTextCursor::MoveAnchor);
}

// A screenful in whole rows, less one to keep its place: the view and the
// cursor move by the same, so it stays where it was on screen; past the first
// or last screenful, it goes to the start or end.
void TextPane::page(int direction, bool select) {
    const int step = direction * qMax(1, m_height - 1);
    const int row = cellOf(m_cursor.position()).y() + step;
    scrollTo(m_corner + QPoint(0, step));
    moveTo(row < 0 ? 0 : row >= contentHeight() ? m_document->characterCount() - 1 : positionAt({m_column, row}), select);
}

bool TextPane::key(const TerminalEvent &key, bool editable) {
    if (m_cursor.position() != m_columnFor)
        m_column = cellOf(m_cursor.position()).x();
    const int row = cellOf(m_cursor.position()).y();
    const bool shift = key.modifiers & Qt::ShiftModifier;
    const bool plain = !(key.modifiers & ~Qt::ShiftModifier);

    if (key.is(QKeySequence::MoveToPreviousLine) || key.is(QKeySequence::SelectPreviousLine)) {
        if (row > 1)
            moveTo(positionAt({m_column, row - 1}), shift);
    } else if (key.is(QKeySequence::MoveToNextLine) || key.is(QKeySequence::SelectNextLine)) {
        if (row < rowCount())
            moveTo(positionAt({m_column, row + 1}), shift);
    } else if (plain && (key.key == Qt::Key_PageUp || key.key == Qt::Key_PageDown)) {
        page(key.key == Qt::Key_PageDown ? 1 : -1, shift);
    } else {
        if (key.is(QKeySequence::MoveToStartOfLine) || key.is(QKeySequence::SelectStartOfLine))
            moveTo(positionAt({0, row}), shift);
        else if (key.is(QKeySequence::MoveToEndOfLine) || key.is(QKeySequence::SelectEndOfLine))
            moveTo(positionAt({INT_MAX, row}), shift);
        else if (!edit(m_cursor, key, editable))
            return false;
        showCursor();
        return true;
    }
    m_columnFor = m_cursor.position();
    showCursor();
    return true;
}

bool TextPane::edit(QTextCursor &cursor, const TerminalEvent &key, bool editable) {
    static const struct {
        QKeySequence::StandardKey move, select;
        QTextCursor::MoveOperation operation;
    } moves[] = {
        {QKeySequence::MoveToPreviousChar, QKeySequence::SelectPreviousChar, QTextCursor::PreviousCharacter},
        {QKeySequence::MoveToNextChar, QKeySequence::SelectNextChar, QTextCursor::NextCharacter},
        {QKeySequence::MoveToPreviousWord, QKeySequence::SelectPreviousWord, QTextCursor::PreviousWord},
        {QKeySequence::MoveToNextWord, QKeySequence::SelectNextWord, QTextCursor::NextWord},
        {QKeySequence::MoveToStartOfLine, QKeySequence::SelectStartOfLine, QTextCursor::StartOfBlock},
        {QKeySequence::MoveToEndOfLine, QKeySequence::SelectEndOfLine, QTextCursor::EndOfBlock},
        {QKeySequence::MoveToStartOfBlock, QKeySequence::SelectStartOfBlock, QTextCursor::StartOfBlock},
        {QKeySequence::MoveToEndOfBlock, QKeySequence::SelectEndOfBlock, QTextCursor::EndOfBlock},
        {QKeySequence::MoveToStartOfDocument, QKeySequence::SelectStartOfDocument, QTextCursor::Start},
        {QKeySequence::MoveToEndOfDocument, QKeySequence::SelectEndOfDocument, QTextCursor::End},
    };
    for (const auto &[move, select, operation] : moves) {
        if (key.is(select)) {
            cursor.movePosition(operation, QTextCursor::KeepAnchor);
            return true;
        }
        if (key.is(move)) {
            // Left and Right out of a selection go to that end of it.
            if (cursor.hasSelection() && operation == QTextCursor::PreviousCharacter)
                cursor.setPosition(cursor.selectionStart());
            else if (cursor.hasSelection() && operation == QTextCursor::NextCharacter)
                cursor.setPosition(cursor.selectionEnd());
            else
                cursor.movePosition(operation);
            return true;
        }
    }
    if (key.is(QKeySequence::SelectAll)) {
        cursor.select(QTextCursor::Document);
        return true;
    }
    if (!editable)
        return false;

    const auto erase = [&](QTextCursor::MoveOperation operation) {
        if (!cursor.hasSelection())
            cursor.movePosition(operation, QTextCursor::KeepAnchor);
        cursor.removeSelectedText();
    };
    if (key.key == Qt::Key_Backspace && !(key.modifiers & ~Qt::ShiftModifier)) {
        cursor.deletePreviousChar();
    } else if (key.is(QKeySequence::Delete)) {
        cursor.deleteChar();
    } else if (key.is(QKeySequence::DeleteStartOfWord)) {
        erase(QTextCursor::PreviousWord);
    } else if (key.is(QKeySequence::DeleteEndOfWord)) {
        erase(QTextCursor::NextWord);
    } else if (key.is(QKeySequence::DeleteEndOfLine)) {
        erase(QTextCursor::EndOfBlock);
    } else if (key.is(QKeySequence::Undo)) {
        cursor.document()->undo(&cursor);
    } else if (key.is(QKeySequence::Redo) || key.is(Qt::CTRL | Qt::Key_Y)) {
        // Ctrl+Y too: many terminals send Ctrl+Shift+Z as Ctrl+Z.
        cursor.document()->redo(&cursor);
    } else if (!key.text.isEmpty() && key.text.at(0).unicode() >= 32) {
        cursor.insertText(key.text);
    } else {
        return false;
    }
    return true;
}

// The mouse.

QPoint TextPane::underPointer(const QPoint &at) const {
    return QPoint(qMax(0, at.x() - m_area.x() - m_gutter), at.y() - m_area.y()) + m_corner;
}

// The line with its end, so what's cut and pasted is whole lines. The last one
// has none.
static void selectLine(QTextCursor &cursor) {
    cursor.movePosition(QTextCursor::StartOfBlock);
    if (!cursor.movePosition(QTextCursor::NextBlock, QTextCursor::KeepAnchor))
        cursor.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
}

void TextPane::press(const TerminalEvent &event) {
    const int position = positionAt(underPointer(event.at));
    m_unit = event.number == 2 ? Unit::Word : event.number == 3 ? Unit::Line : Unit::Character;
    if (event.modifiers & Qt::ShiftModifier) {
        moveTo(position, true);
        m_unit = Unit::Character;
    } else if (m_unit == Unit::Character) {
        moveTo(position, false);
    }
    m_origin = m_cursor;
    if (m_unit != Unit::Character) {
        m_origin.setPosition(position);
        if (m_unit == Unit::Word)
            m_origin.select(QTextCursor::WordUnderCursor);
        else
            selectLine(m_origin);
        m_cursor = m_origin;
    }
    // Not a row past it as well: the text would move from under the pointer,
    // and a second click land on another line.
    showCursor(false);
}

void TextPane::extendTo(int position) {
    if (m_unit == Unit::Character) {
        moveTo(position, true);
        return;
    }
    // By whole words or lines, on either side of the first.
    QTextCursor there(m_document);
    there.setPosition(position);
    if (m_unit == Unit::Word)
        there.select(QTextCursor::WordUnderCursor);
    else
        selectLine(there);
    if (position < m_origin.selectionStart())
        select(m_origin.selectionEnd(), qMin(position, there.selectionStart()));
    else
        select(m_origin.selectionStart(), qMax(m_origin.selectionEnd(), there.selectionEnd()));
}

void TextPane::drag(const TerminalEvent &event) {
    if (event.kind == TerminalEvent::Release) {
        m_puller.stop();
        return;
    }
    m_pointer = event.at;
    extendTo(positionAt(underPointer(m_pointer)));
    // Past an edge it keeps going. The top row counts as past it when there's
    // nothing above to drag over.
    const int top = m_area.top();
    m_pull = m_pointer.y() < top || (top == 0 && m_pointer.y() == 0) ? -1 : m_pointer.y() >= top + m_height ? 1 : 0;
    if (m_pull == 0)
        m_puller.stop();
    else if (!m_puller.isActive())
        m_puller.start(50, this);
    if (!m_wrap)
        showCursor(false);
}

void TextPane::timerEvent(QTimerEvent *event) {
    if (event->timerId() != m_puller.timerId())
        return QObject::timerEvent(event);
    scroll({0, m_pull});
    extendTo(positionAt(underPointer({m_pointer.x(), qBound(m_area.top(), m_pointer.y(), m_area.top() + m_height - 1)})));
    emit moved();
}

// Drawing.

void TextPane::paint(Canvas &canvas, bool focused, Spot spot) {
    const Theme &theme = canvas.theme;
    const QPoint text(m_area.x() + m_gutter, m_area.y());
    const QPoint caret = cellOf(m_cursor.position());
    const int selectionStart = m_cursor.selectionStart(), selectionEnd = m_cursor.selectionEnd();
    const int currentLine = m_cursor.blockNumber();

    // The current row, faintly, from just before the text to the scrollbar.
    if (selectionStart == selectionEnd && caret.y() >= m_corner.y() && caret.y() < m_corner.y() + m_height)
        canvas.cells.fill(QRect(text.x() - 1, text.y() + caret.y() - m_corner.y(), m_width + 2, 1), tint(theme.foreground(), .05));

    int within = 0;
    QTextBlock line = lineAt(m_corner.y(), &within);
    QVector<Row> rows = rowsOf(line);
    const int first = m_corner.y() == 0 ? 1 : 0, last = qMin(m_height, contentHeight() - 1 - m_corner.y());
    for (int y = first; y < last && line.isValid(); ++y) {
        if (within == 0) {
            const QString number = QString::number(line.blockNumber() + 1);
            const bool current = line.blockNumber() == currentLine;
            canvas.cells.text(text.x() - 2 - int(number.size()), text.y() + y, number,
                              current ? tint(theme.foreground(), 1) : tint(theme.secondaryForeground(), .6));
        }

        const auto [from, to] = rows.at(within);
        const QList<QTextLayout::FormatRange> colors = line.layout()->formats();
        qsizetype range = 0;
        int column = -m_corner.x();
        for (const Glyph &glyph : Cells::glyphs(line.text().mid(from, to - from))) {
            const int at = from + glyph.start, width = cellsOf(glyph, column + m_corner.x());
            const QPoint cell(text.x() + column, text.y() + y);
            column += width;
            if (column - width < 0 || column > m_width)
                continue;
            while (range < colors.size() && colors.at(range).start + colors.at(range).length <= at)
                ++range;
            Ink ink(theme.foreground());
            if (range < colors.size() && colors.at(range).start <= at) {
                const QTextCharFormat &format = colors.at(range).format;
                if (format.hasProperty(QTextFormat::ForegroundBrush))
                    ink = Ink(format.foreground().color());
                ink.italic = format.fontItalic();
                ink.bold = format.fontWeight() > QFont::Normal;
            }
            if (line.position() + at >= selectionStart && line.position() + at < selectionEnd) {
                canvas.cells.fill(QRect(cell, QSize(width, 1)), tint(theme.accent(), .35));
                ink.color = theme.brightForeground().rgb();
            }
            if (glyph.character != U'\t')
                canvas.cells.put(cell.x(), cell.y(), glyph, ink);
        }

        if (++within == rows.size()) {
            line = line.next();
            within = 0;
            if (line.isValid())
                rows = rowsOf(line);
        }
    }

    spot.area = QRect(text.x() - 1, text.y(), m_width + 2, m_height);
    spot.name = "text";
    spot.shape = "text";
    canvas.spots << spot;
    canvas.scrollBar(QRect(m_area.right(), m_area.y(), 1, m_height), Qt::Vertical, contentHeight(), m_height, m_corner.y(),
                     "text-down", [this](int row) { scrollTo({m_corner.x(), row}); });
    if (!m_wrap)
        canvas.scrollBar(QRect(text.x(), m_area.bottom(), m_width, 1), Qt::Horizontal, contentWidth(), m_width, m_corner.x(),
                         "text-across", [this](int column) { scrollTo({column, m_corner.y()}); });

    const QPoint at = caret - m_corner;
    if (focused && at.y() >= 0 && at.y() < m_height && at.x() >= 0 && (at.x() <= m_width || m_wrap))
        canvas.caret = text + QPoint(qMin(at.x(), m_width), at.y());
}
