#pragma once

#include <QBasicTimer>
#include <QHash>
#include <QObject>
#include <QPair>
#include <QRect>
#include <QTextCursor>
#include <QVector>
#include <functional>

class Canvas;
class QTextDocument;
struct Spot;
struct TerminalEvent;

// The text, its line numbers and its scrollbars in cells: EditorView.qml for
// a terminal. The QTextDocument is the one Document and Editing work on, with
// the colors Highlighter gave it; what's worked out here is only which row and
// column each character lands in.
//
// Rows count from the top of the text's padding, which scrolls with it: row 0
// is blank, 1 is the first line's first, and another blank one ends it.
class TextPane : public QObject {
    Q_OBJECT

public:
    explicit TextPane(QTextDocument *document, QObject *parent = nullptr);

    QTextCursor &cursor() { return m_cursor; }
    void select(int start, int end);

    bool wrap() const { return m_wrap; }
    void setWrap(bool wrap);
    // Where it goes on screen. A cursor in view stays in view when that
    // changes, and a text scrolled away from it keeps its top line.
    void setArea(const QRect &area);

    // Moves, selects, deletes and types, by the desktop's own keys; false for
    // a key that does none of it.
    bool key(const TerminalEvent &key, bool editable);
    // The same for any text, by its characters, words and lines: the find
    // bar's fields use it too.
    static bool edit(QTextCursor &cursor, const TerminalEvent &key, bool editable);

    // The mouse: a click puts the cursor there, two take the word, three the
    // line, and a drag selects by what it started with.
    void press(const TerminalEvent &event);
    void drag(const TerminalEvent &event);
    void scroll(const QPoint &steps);

    // Scrolls as little as shows the cursor, and a row past it.
    void showCursor(bool withContext = true);
    // `spot` says what the mouse does here; where it is, is filled in.
    void paint(Canvas &canvas, bool focused, Spot spot);

signals:
    // It scrolled or selected by itself, while a drag is held past an edge.
    void moved();

protected:
    void timerEvent(QTimerEvent *event) override;

private:
    using Row = QPair<int, int>;  // from and to, in its line's text
    enum class Unit { Character, Word, Line };

    QVector<Row> rowsOf(const QTextBlock &line) const;
    int measure(const QTextBlock &line) const;
    void measureAll();
    void remeasure(int from, int added);
    void keepPlace(const std::function<void()> &change);

    int rowCount() const;  // the text's own, without the blank ones around it
    int firstRowOf(const QTextBlock &line) const;
    QTextBlock lineAt(int row, int *within) const;
    QPoint cellOf(int position) const;
    int positionAt(const QPoint &cell) const;
    QPoint underPointer(const QPoint &at) const;

    int contentHeight() const { return rowCount() + 2; }
    int contentWidth() const;
    void scrollTo(const QPoint &corner);
    void moveTo(int position, bool select);
    void page(int direction, bool select);
    void extendTo(int position);

    QTextDocument *m_document;
    QTextCursor m_cursor;
    bool m_wrap = true;

    QRect m_area;
    int m_gutter = 0;
    int m_width = 1;   // the text's own columns
    int m_height = 1;  // and rows, less a scrollbar's
    QPoint m_corner;   // the column and row at the top left

    // Each line's rows when wrapping, or else its width, kept up as it's
    // edited, and the rows before each line.
    QVector<int> m_measures;
    mutable QVector<int> m_before;
    mutable int m_widest = -1;
    // How the lines longer than a row break, until something changes.
    mutable QHash<int, QVector<Row>> m_breaks;

    // The column moving up and down keeps to, across shorter lines, until the
    // cursor moves some other way.
    int m_column = 0;
    int m_columnFor = -1;

    // What a drag started with, and where it is now.
    Unit m_unit = Unit::Character;
    QTextCursor m_origin;
    QPoint m_pointer;
    int m_pull = 0;
    QBasicTimer m_puller;
};
