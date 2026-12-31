#pragma once

#include <QByteArray>
#include <QColor>
#include <QPair>
#include <QRect>
#include <QString>
#include <QStringList>
#include <QVector>
#include <optional>

// A color at part strength, to mix over what's under it, like the window's
// win.tint().
inline QRgb tint(const QColor &color, double strength) {
    return qRgba(color.red(), color.green(), color.blue(), qRound(strength * 255));
}

// A color as it shows over an opaque one, rounded per channel.
inline QRgb mixed(QRgb top, QRgb under) {
    const int a = qAlpha(top);
    auto channel = [a](int t, int u) { return (t * a + u * (255 - a) + 127) / 255; };
    return qRgb(channel(qRed(top), qRed(under)), channel(qGreen(top), qGreen(under)),
                channel(qBlue(top), qBlue(under)));
}

// How text looks: its color, mixed over the cell's own, and its weight.
struct Ink {
    QRgb color;
    bool bold = false;
    bool italic = false;
    bool underline = false;

    Ink(QRgb color, bool bold = false, bool italic = false, bool underline = false)
        : color(color), bold(bold), italic(italic), underline(underline) {}
    Ink(const QColor &color, bool bold = false, bool italic = false, bool underline = false)
        : Ink(color.rgba(), bold, italic, underline) {}
};

// One character as a terminal shows it: the cells it takes, and the accents
// that share them. Control characters become their pictures (␛), so nothing
// in a file can speak to the terminal.
struct Glyph {
    char32_t character = U' ';
    QString marks;
    int start = 0;  // in the text, in UTF-16 units; the length counts its marks
    int length = 1;
    int width = 1;  // 1 or 2; a tab's depends on where it lands, see tabWidth()
};

// What a terminal can show, and which colors are its own.
struct Shades {
    enum Depth { Sixteen, TwoFiftySix, Full };
    Depth depth = Full;
    // The page color, when the terminal's own background is the same: those
    // cells are left to it, so its opacity shows as in every Omarchy terminal.
    std::optional<QRgb> page;
    // With sixteen colors: the ones to pick from, and the codes that ask for
    // them. The nearest is used.
    QVector<QPair<QRgb, int>> inks, papers;
    // What the window tints with the accent is all accent then, and so this is
    // what's written on it, whatever its color was.
    int accent = 0, onAccent = 0;

    bool operator==(const Shades &other) const {
        return depth == other.depth && page == other.page && inks == other.inks && papers == other.papers
            && onAccent == other.onAccent;
    }
};

// A screenful of terminal cells, painted the way the window is. A cell has no
// alpha, so colors that have some are mixed as they're painted. How that, the
// depths and the controls' edges work follows Omarchy UI's spec/terminal.md.
class Cells {
public:
    struct Cell {
        char32_t character = U' ';
        QString marks;
        int width = 1;  // 2 for a wide character, 0 for the cell it covers
        QRgb ink = 0;
        QRgb paper = 0;
        bool bold = false;
        bool italic = false;
        bool underline = false;

        bool operator==(const Cell &other) const;
        bool operator!=(const Cell &other) const { return !(*this == other); }
    };

    Cells() = default;
    Cells(const QSize &size, const QColor &paper);

    QSize size() const { return m_size; }
    QRect rect() const { return QRect(QPoint(0, 0), m_size); }
    const Cell &at(int x, int y) const { return m_cells.at(y * m_size.width() + x); }
    // A row as text, for tests.
    QString row(int y) const;

    // Colors an area's paper, leaving what's written on it.
    void fill(const QRect &area, QRgb color);
    // Blanks an area, for a panel over something else.
    void clear(const QRect &area, const QColor &paper);
    // Dims an area, words and all, for what's behind a dialog.
    void shade(const QRect &area, QRgb color);
    void put(int x, int y, const Glyph &glyph, const Ink &ink);
    // Writes text on one row, in at most `width` cells; returns the cells used.
    int text(int x, int y, const QString &text, const Ink &ink, int width = 1 << 16);
    // A box in thin lines, its corners round where the theme's are.
    void box(const QRect &area, const Ink &ink, bool rounded);

    // The bytes that turn a terminal showing `shown` into this. An empty
    // `shown` (or one of another size) is a cleared screen.
    QByteArray changes(const Cells &shown, const Shades &shades) const;

    static QVector<Glyph> glyphs(const QString &text);
    static int width(const QString &text);
    // Cut to fit, with … where it was cut.
    static QString elided(const QString &text, int width, Qt::TextElideMode mode = Qt::ElideRight);
    // Tab stops are 4 cells apart, as in the window.
    static int tabWidth(int column) { return 4 - column % 4; }
    // The width of a whole line, tabs and all.
    static int lineWidth(const QString &text);
    // Where a line breaks to fit, as [start, end) in the text: between words
    // where it can, or anywhere in one too long. Spaces at a break hang past
    // the edge, as they do in the window.
    static QVector<QPair<int, int>> wrap(const QString &text, int width);
    // The same for a message, as the rows to show.
    static QStringList wrapped(const QString &text, int width);

private:
    Cell &cell(int x, int y) { return m_cells[y * m_size.width() + x]; }

    QSize m_size;
    QVector<Cell> m_cells;
};
