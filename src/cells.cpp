#include "cells.h"

#include <QHash>
#include <QTextBoundaryFinder>
#include <climits>
#include <cwchar>

namespace {

int distance(QRgb a, QRgb b) {
    const int r = qRed(a) - qRed(b), g = qGreen(a) - qGreen(b), bl = qBlue(a) - qBlue(b);
    return r * r + g * g + bl * bl;
}

// The nearest of xterm's 256 colors, from the 6×6×6 cube and the grays. The
// first 16 are the terminal's to change, so they're left out.
int nearest256(QRgb color) {
    static const QVector<QRgb> table = [] {
        const int levels[] = {0, 95, 135, 175, 215, 255};
        QVector<QRgb> colors;
        for (int r : levels)
            for (int g : levels)
                for (int b : levels)
                    colors << qRgb(r, g, b);
        for (int i = 0; i < 24; ++i)
            colors << qRgb(8 + 10 * i, 8 + 10 * i, 8 + 10 * i);
        return colors;
    }();
    int best = 0;
    for (int i = 1; i < table.size(); ++i)
        if (distance(color, table.at(i)) < distance(color, table.at(best)))
            best = i;
    return 16 + best;
}

// The code that sets a color, for text or for the paper under it.
QByteArray colorCode(QRgb color, bool paper, const Shades &shades) {
    if (paper && shades.page && color == *shades.page)
        return "49";
    switch (shades.depth) {
    case Shades::Full:
        return (paper ? "48;2;" : "38;2;") + QByteArray::number(qRed(color)) + ';' + QByteArray::number(qGreen(color))
             + ';' + QByteArray::number(qBlue(color));
    case Shades::TwoFiftySix:
        return (paper ? "48;5;" : "38;5;") + QByteArray::number(nearest256(color));
    case Shades::Sixteen:
        break;
    }
    int best = INT_MAX, code = paper ? 49 : 39;
    for (const auto &[known, itsCode] : paper ? shades.papers : shades.inks)
        if (const int d = distance(color, known); d < best)
            best = d, code = itsCode;
    return QByteArray::number(code);
}

bool isBlank(char32_t c) { return c == U' ' || c == U'\t'; }

// Characters every terminal agrees take one cell: Latin text, box lines and
// blocks. After any other, the cursor is placed again, so a terminal that
// gives one more or fewer cells doesn't shift the rest of the row.
bool isCertain(const Cells::Cell &cell) {
    return cell.width == 1 && cell.marks.isEmpty()
        && (cell.character < 0x300 || (cell.character >= 0x2500 && cell.character < 0x25A0));
}

} // namespace

bool Cells::Cell::operator==(const Cell &other) const {
    return character == other.character && width == other.width && ink == other.ink && paper == other.paper
        && bold == other.bold && italic == other.italic && underline == other.underline && marks == other.marks;
}

Cells::Cells(const QSize &size, const QColor &paper) : m_size(size.expandedTo({0, 0})) {
    Cell blank;
    blank.paper = paper.rgb();
    blank.ink = blank.paper;
    m_cells.fill(blank, qsizetype(m_size.width()) * m_size.height());
}

QString Cells::row(int y) const {
    QString text;
    for (int x = 0; x < m_size.width(); ++x)
        if (const Cell &cell = at(x, y); cell.width > 0)
            text += QString::fromUcs4(&cell.character, 1) + cell.marks;
    return text;
}

void Cells::fill(const QRect &area, QRgb color) {
    const QRect inside = area & rect();
    for (int y = inside.top(); y <= inside.bottom(); ++y)
        for (int x = inside.left(); x <= inside.right(); ++x)
            cell(x, y).paper = mixed(color, at(x, y).paper);
}

void Cells::clear(const QRect &area, const QColor &paper) {
    Cell blank;
    blank.paper = blank.ink = paper.rgb();
    const QRect inside = area & rect();
    for (int y = inside.top(); y <= inside.bottom(); ++y) {
        // Half of a wide character can't stay behind on either side.
        if (inside.left() > 0 && at(inside.left(), y).width == 0)
            cell(inside.left() - 1, y).character = U' ', cell(inside.left() - 1, y).width = 1;
        if (inside.right() + 1 < m_size.width() && at(inside.right() + 1, y).width == 0)
            cell(inside.right() + 1, y).character = U' ', cell(inside.right() + 1, y).width = 1;
        for (int x = inside.left(); x <= inside.right(); ++x)
            cell(x, y) = blank;
    }
}

void Cells::shade(const QRect &area, QRgb color) {
    const QRect inside = area & rect();
    for (int y = inside.top(); y <= inside.bottom(); ++y)
        for (int x = inside.left(); x <= inside.right(); ++x) {
            Cell &c = cell(x, y);
            c.paper = mixed(color, c.paper);
            c.ink = mixed(color, c.ink);
        }
}

void Cells::put(int x, int y, const Glyph &glyph, const Ink &ink) {
    if (y < 0 || y >= m_size.height() || x < 0 || x + glyph.width > m_size.width())
        return;
    for (int i = x; i < x + glyph.width; ++i) {
        // Writing over half of a wide character blanks the other half.
        if (at(i, y).width == 0 && i > 0 && i == x)
            cell(i - 1, y).character = U' ', cell(i - 1, y).width = 1;
        if (at(i, y).width == 2 && i + 1 < m_size.width())
            cell(i + 1, y).character = U' ', cell(i + 1, y).width = 1;
    }
    Cell &c = cell(x, y);
    // A real tab would move all that's after it. The text has its own stops.
    c.character = glyph.character == U'\t' ? U' ' : glyph.character;
    c.marks = glyph.marks;
    c.width = glyph.width;
    c.ink = mixed(ink.color, c.paper);
    c.bold = ink.bold;
    c.italic = ink.italic;
    c.underline = ink.underline;
    if (glyph.width == 2) {
        Cell &covered = cell(x + 1, y);
        covered.character = U' ';
        covered.marks.clear();
        covered.width = 0;
        covered.ink = c.ink;
    }
}

int Cells::text(int x, int y, const QString &text, const Ink &ink, int width) {
    int used = 0;
    for (const Glyph &glyph : glyphs(text)) {
        if (used + glyph.width > width)
            break;
        put(x + used, y, glyph, ink);
        used += glyph.width;
    }
    return used;
}

void Cells::box(const QRect &area, const Ink &ink, bool rounded) {
    if (area.width() < 2 || area.height() < 2)
        return;
    const char32_t *corners = rounded ? U"╭╮╰╯" : U"┌┐└┘";
    auto line = [&](int x, int y, char32_t character) {
        Glyph glyph;
        glyph.character = character;
        put(x, y, glyph, ink);
    };
    for (int x = area.left() + 1; x < area.right(); ++x)
        line(x, area.top(), U'─'), line(x, area.bottom(), U'─');
    for (int y = area.top() + 1; y < area.bottom(); ++y)
        line(area.left(), y, U'│'), line(area.right(), y, U'│');
    line(area.left(), area.top(), corners[0]);
    line(area.right(), area.top(), corners[1]);
    line(area.left(), area.bottom(), corners[2]);
    line(area.right(), area.bottom(), corners[3]);
}

QByteArray Cells::changes(const Cells &shown, const Shades &shades) const {
    QByteArray out;
    QHash<QRgb, QByteArray> inkCodes, paperCodes;
    auto code = [&](QHash<QRgb, QByteArray> &known, QRgb color, bool paper) {
        auto it = known.find(color);
        if (it == known.end())
            it = known.insert(color, colorCode(color, paper, shades));
        return *it;
    };

    // A cleared screen is blank in the terminal's own colors.
    const bool cleared = shown.m_size != m_size;
    if (cleared)
        out += "\x1b[m\x1b[2J";
    auto unchanged = [&](int x, int y) {
        const Cell &cell = at(x, y);
        if (!cleared)
            return cell == shown.at(x, y);
        return cell.character == U' ' && cell.width == 1 && code(paperCodes, cell.paper, true) == "49";
    };

    // What the terminal is writing with, once anything has been written.
    bool styled = false;
    Cell style;
    QByteArray styleInk, stylePaper;
    for (int y = 0; y < m_size.height(); ++y) {
        bool placed = false;
        for (int x = 0; x < m_size.width(); ++x) {
            if (unchanged(x, y)) {
                placed = false;
                continue;
            }
            // The second half of a wide character changes with the first.
            if (at(x, y).width == 0 && x > 0) {
                --x;
                placed = false;
            }
            const Cell &cell = at(x, y);
            if (!placed)
                out += "\x1b[" + QByteArray::number(y + 1) + ';' + QByteArray::number(x + 1) + 'H';

            const QByteArray paper = code(paperCodes, cell.paper, true);
            const QByteArray ink = shades.depth == Shades::Sixteen && paper == QByteArray::number(shades.accent)
                                       ? QByteArray::number(shades.onAccent) : code(inkCodes, cell.ink, false);
            // A space shows only its paper, so its ink is left as it was.
            const bool blank = cell.character == U' ' && !cell.underline;
            QByteArray codes;
            if (!styled || (!blank && (cell.bold != style.bold || cell.italic != style.italic))
                || cell.underline != style.underline) {
                codes = "0";
                if (cell.bold)
                    codes += ";1";
                if (cell.italic)
                    codes += ";3";
                if (cell.underline)
                    codes += ";4";
                style.bold = cell.bold;
                style.italic = cell.italic;
                style.underline = cell.underline;
                styleInk = "39";
                stylePaper = "49";
            }
            if (!blank && ink != styleInk) {
                codes += (codes.isEmpty() ? "" : ";") + ink;
                styleInk = ink;
            }
            if (paper != stylePaper) {
                codes += (codes.isEmpty() ? "" : ";") + paper;
                stylePaper = paper;
            }
            if (!codes.isEmpty())
                out += "\x1b[" + codes + 'm';
            styled = true;

            out += (QString::fromUcs4(&cell.character, 1) + cell.marks).toUtf8();
            placed = isCertain(cell);
            x += qMax(1, cell.width) - 1;
        }
    }
    return out;
}

QVector<Glyph> Cells::glyphs(const QString &text) {
    QVector<Glyph> glyphs;
    glyphs.reserve(text.size());
    for (int i = 0; i < text.size();) {
        Glyph glyph;
        glyph.start = i;
        const QChar c = text.at(i);
        if (c.isHighSurrogate() && i + 1 < text.size() && text.at(i + 1).isLowSurrogate()) {
            glyph.character = QChar::surrogateToUcs4(c, text.at(i + 1));
            glyph.length = 2;
        } else {
            glyph.character = c.isSurrogate() ? char32_t(0xFFFD) : char32_t(c.unicode());
        }
        i += glyph.length;

        if (glyph.character < 0x20 && glyph.character != U'\t') {
            glyph.character += 0x2400;
        } else if (glyph.character == 0x7F) {
            glyph.character = 0x2421;
        } else if (glyph.character >= 0x80) {
            const int width = ::wcwidth(wchar_t(glyph.character));
            if (width == 0) {
                // An accent joins the character before it. Joiners, variation
                // selectors and direction marks are left out: terminals don't
                // agree on what they do to a row.
                const bool accent = QChar::isMark(glyph.character) && !(glyph.character >= 0xFE00 && glyph.character <= 0xFE0F);
                if (!glyphs.isEmpty()) {
                    if (accent)
                        glyphs.last().marks += QString::fromUcs4(&glyph.character, 1);
                    glyphs.last().length += glyph.length;
                    continue;
                }
                glyph.character = U' ';
            } else if (width < 0) {
                glyph.character = 0xFFFD;
            } else {
                glyph.width = width;
            }
        }
        glyphs << glyph;
    }
    return glyphs;
}

int Cells::width(const QString &text) {
    int width = 0;
    for (const Glyph &glyph : glyphs(text))
        width += glyph.width;
    return width;
}

int Cells::lineWidth(const QString &text) {
    int width = 0;
    for (qsizetype i = 0; i < text.size(); ++i) {
        const ushort c = text.at(i).unicode();
        if (c == '\t') {
            width += tabWidth(width);
        } else if (c < 0x7F) {
            ++width;
        } else {
            // Past ASCII, the characters have to be told apart one by one.
            width = 0;
            for (const Glyph &glyph : glyphs(text))
                width += glyph.character == U'\t' ? tabWidth(width) : glyph.width;
            break;
        }
    }
    return width;
}

QString Cells::elided(const QString &text, int width, Qt::TextElideMode mode) {
    if (Cells::width(text) <= width)
        return text;
    if (width <= 0)
        return {};
    const QVector<Glyph> all = glyphs(text);
    const int tail = mode == Qt::ElideMiddle ? (width - 1) / 2 : 0;
    int from = int(text.size()), used = 0;
    for (qsizetype i = all.size() - 1; i >= 0 && used + all.at(i).width <= tail; --i) {
        used += all.at(i).width;
        from = all.at(i).start;
    }
    int to = 0;
    used = 0;
    for (const Glyph &glyph : all) {
        if (used + glyph.width > width - 1 - tail)
            break;
        used += glyph.width;
        to = glyph.start + glyph.length;
    }
    return text.left(to) + QStringLiteral("…") + text.mid(from);
}

QVector<QPair<int, int>> Cells::wrap(const QString &text, int width) {
    if (lineWidth(text) <= width)
        return {{0, int(text.size())}};
    const QVector<Glyph> all = glyphs(text);
    QTextBoundaryFinder breaks(QTextBoundaryFinder::Line, text);
    QVector<QPair<int, int>> rows;
    int start = 0, column = 0, breakAt = -1;
    // Spaces a row starts with, like a line's indentation, stay with the word
    // after them, even one that has to break further on.
    bool words = false;
    for (int i = 0; i < all.size(); ++i) {
        const Glyph &glyph = all.at(i);
        breaks.setPosition(glyph.start);
        if (words && breaks.isAtBoundary())
            breakAt = i;
        const int cells = glyph.character == U'\t' ? tabWidth(column) : glyph.width;
        if (i > start && !isBlank(glyph.character) && column + cells > width) {
            const int next = breakAt > start ? breakAt : i;
            rows << qMakePair(all.at(start).start, all.at(next).start);
            start = next;
            i = next - 1;
            column = 0;
            breakAt = -1;
            words = false;
            continue;
        }
        column += cells;
        words = words || !isBlank(glyph.character);
    }
    rows << qMakePair(all.at(start).start, int(text.size()));
    return rows;
}

QStringList Cells::wrapped(const QString &text, int width) {
    QStringList rows;
    for (const auto &[start, end] : wrap(text, qMax(1, width)))
        rows << text.mid(start, end - start).trimmed();
    return rows;
}
