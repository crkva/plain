#pragma once

#include "canvas.h"

#include <QTextCursor>
#include <QTextDocument>

// A line of text to type into: FindField.qml for a terminal.
class TextField {
public:
    TextField() : m_cursor(&m_document) {}

    QString text() const;
    // Starts over with a text, the cursor at its end and nothing to undo.
    void setText(const QString &text);
    void select(int start, int end);
    void selectAll() { select(0, int(text().size())); }
    QTextCursor &cursor() { return m_cursor; }

    // Moves, selects, deletes and types; false for a key that does none of it.
    bool key(const TerminalEvent &key);

    struct Look {
        QString placeholder;
        // Dim text at the right end, like "2 matches", that typing stops short of.
        QString hint;
        QColor hintColor;
        bool focused = false;
        bool enabled = true;
    };
    // A box, or in one row its edges; `focus` takes the keys when it's clicked.
    void paint(Canvas &canvas, const QRect &area, const QString &name, const Look &look, const std::function<void()> &focus);

private:
    QTextDocument m_document;
    QTextCursor m_cursor;
    int m_left = 0;  // columns scrolled past
};
