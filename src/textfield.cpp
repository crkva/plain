#include "textfield.h"

#include "terminalinput.h"
#include "textpane.h"
#include "theme.h"

#include <QTextBlock>

QString TextField::text() const { return m_document.firstBlock().text(); }

void TextField::setText(const QString &text) {
    m_document.setPlainText(text);
    m_cursor.movePosition(QTextCursor::End);
    m_left = 0;
}

void TextField::select(int start, int end) {
    m_cursor.setPosition(start);
    m_cursor.setPosition(end, QTextCursor::KeepAnchor);
}

bool TextField::key(const TerminalEvent &key) { return TextPane::edit(m_cursor, key, true); }

void TextField::paint(Canvas &canvas, const QRect &area, const QString &name, const Look &look,
                      const std::function<void()> &focus) {
    const Theme &theme = canvas.theme;
    const double strength = look.enabled ? 1 : .5;
    const int pad = area.height() > 1 ? 2 : 1;
    canvas.cells.clear(area, theme.background());
    canvas.outline(area, look.focused ? tint(theme.accent(), 1) : tint(theme.foreground(), .2 * strength));

    const QString text = this->text();
    const int hint = look.hint.isEmpty() ? 0 : Cells::width(look.hint) + 2;
    const int width = qMax(1, area.width() - 2 * pad - hint);
    const int caret = Cells::width(text.left(m_cursor.position()));
    m_left = qBound(caret - width + 1, qMin(m_left, qMax(0, Cells::width(text) + 1 - width)), caret);
    const QPoint start(area.x() + pad, area.y() + area.height() / 2);

    if (text.isEmpty())
        canvas.cells.text(start.x(), start.y(), Cells::elided(look.placeholder, width), tint(theme.secondaryForeground(), strength));
    int column = -m_left;
    for (const Glyph &glyph : Cells::glyphs(text)) {
        const QPoint cell = start + QPoint(column, 0);
        column += glyph.width;
        if (column - glyph.width < 0 || column > width)
            continue;
        const bool selected = glyph.start >= m_cursor.selectionStart() && glyph.start < m_cursor.selectionEnd();
        if (selected)
            canvas.cells.fill(QRect(cell, QSize(glyph.width, 1)), tint(theme.accent(), .35));
        canvas.cells.put(cell.x(), cell.y(), glyph, tint(selected ? theme.brightForeground() : theme.foreground(), strength));
    }
    if (hint > 0)
        canvas.cells.text(area.right() + 2 - pad - hint, start.y(), look.hint, look.hintColor);
    if (look.focused)
        canvas.caret = start + QPoint(qMin(caret - m_left, width - 1), 0);

    if (!look.enabled)
        return;
    const auto positionAt = [this, start, left = m_left](const QPoint &at) {
        int column = start.x() - left;
        for (const Glyph &glyph : Cells::glyphs(this->text())) {
            column += glyph.width;
            if (at.x() < column)
                return glyph.start;
        }
        return int(this->text().size());
    };
    Spot spot;
    spot.area = area;
    spot.name = name;
    spot.shape = "text";
    // A click puts the cursor there, a second one takes the word, and a drag
    // selects.
    spot.press = [=](const TerminalEvent &event) {
        focus();
        m_cursor.setPosition(positionAt(event.at), event.modifiers & Qt::ShiftModifier ? QTextCursor::KeepAnchor
                                                                                       : QTextCursor::MoveAnchor);
        if (event.number == 2)
            m_cursor.select(QTextCursor::WordUnderCursor);
        else if (event.number > 2)
            selectAll();
    };
    spot.drag = [=](const TerminalEvent &event) {
        if (event.kind == TerminalEvent::Move)
            m_cursor.setPosition(positionAt(event.at), QTextCursor::KeepAnchor);
    };
    canvas.spots << spot;
}
