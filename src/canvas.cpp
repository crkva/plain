#include "canvas.h"

#include "terminalinput.h"
#include "theme.h"

#include <memory>

Label::Label(const QString &markup) : text(markup) {
    letter = int(text.indexOf(QStringLiteral("<u>")));
    if (letter >= 0)
        text.remove(QStringLiteral("<u>")).remove(QStringLiteral("</u>"));
}

QColor Canvas::page(const Theme &theme) { return theme.background(); }

// Outlines, like LineIcon's, from the Nerd Font every Omarchy terminal has.
QString Canvas::icon(Icon icon) const {
    switch (icon) {
    case Icon::Save: return console ? "S" : QString::fromUcs4(U"\U000F0818");
    case Icon::Open: return console ? "O" : QString::fromUcs4(U"\U000F0256");
    case Icon::Help: return console ? "?" : QString::fromUcs4(U"\U000F0625");
    case Icon::Lock: return console ? "!" : QString::fromUcs4(U"\U000F0341");
    case Icon::Files: return console ? QStringLiteral("»") : QStringLiteral("\uEC02");
    case Icon::FilesShown: return console ? QStringLiteral("«") : QStringLiteral("\uEBF3");
    case Icon::Folder: return console ? "/" : QString::fromUcs4(U"\U000F0256");
    case Icon::File: return console ? " " : QString::fromUcs4(U"\U000F0224");
    case Icon::Closed: return console ? ">" : QString::fromUcs4(U"\U000F0142");
    case Icon::Opened: return console ? "v" : QString::fromUcs4(U"\U000F0140");
    case Icon::Dismiss: return console ? "x" : QStringLiteral("✕");
    }
    return {};
}

void Canvas::cover(double strength) {
    cells.shade(cells.rect(), tint(Qt::black, strength));
    spots.clear();
    caret.reset();
}

void Canvas::edges(const QRect &row, const Ink &ink) {
    for (int y = row.top(); y <= row.bottom(); ++y) {
        cells.text(row.left(), y, console ? "[" : QStringLiteral("▏"), ink);
        cells.text(row.right(), y, console ? "]" : QStringLiteral("▕"), ink);
    }
}

void Canvas::outline(const QRect &area, const Ink &ink) {
    if (area.height() > 1)
        cells.box(area, ink, theme.radius() > 0);
    else
        edges(area, ink);
}

void Canvas::panel(const QRect &area) {
    cells.clear(area, theme.background());
    cells.box(area, tint(theme.foreground(), .16), theme.radius() > 0);
}

void Canvas::barButton(const QPoint &at, const QString &text, Spot spot, bool enabled, bool checked) {
    spot.area = QRect(at, QSize(barButtonWidth(text), 1));
    if (checked)
        cells.fill(spot.area, tint(theme.accent(), .25));
    else if (enabled && held == spot.name)
        cells.fill(spot.area, tint(theme.foreground(), .14));
    else if (enabled && hovered == spot.name)
        cells.fill(spot.area, tint(theme.foreground(), .08));
    cells.text(at.x() + 1, at.y(), text, tint(checked ? theme.brightForeground() : theme.foreground(), enabled ? 1 : .4));
    if (!enabled)
        spot.click = [] {};
    else
        spot.shape = "pointer";
    spots << spot;
}

void Canvas::dialogButton(const QPoint &at, const QString &markup, Spot spot, bool primary, bool focused) {
    const Label label(markup);
    spot.area = QRect(at, QSize(dialogButtonWidth(markup), controlHeight));
    const bool down = held == spot.name, over = hovered == spot.name, tall = controlHeight > 1;
    const QRect face = tall ? spot.area.adjusted(1, 1, -1, -1) : spot.area;
    const QColor accent = theme.accent().darker(down ? 120 : over ? 108 : 100);
    // At rest a box shows by its lines: filled, only its middle row would be.
    cells.fill(face, primary ? accent.rgb() : tint(theme.foreground(), down ? .12 : over ? .08 : tall ? 0 : .04));
    if (primary && tall && !console) {
        // As far out as another button's lines, in halves of a cell.
        const int left = spot.area.left(), right = spot.area.right(), top = spot.area.top(), bottom = spot.area.bottom();
        const QString across(face.width(), u' ');
        cells.text(left, top, "▗" + QString(across).replace(' ', "▄") + "▖", accent);
        cells.text(left, bottom, "▝" + QString(across).replace(' ', "▀") + "▘", accent);
        cells.text(left, face.top(), QStringLiteral("▐"), accent);
        cells.text(right, face.top(), QStringLiteral("▌"), accent);
    } else {
        outline(spot.area, focused ? theme.brightForeground() : primary ? theme.accent().darker(115)
                                                                        : QColor::fromRgba(tint(theme.foreground(), .2)));
    }
    // The keys' button is bold as well: its lines alone are easy to miss.
    const QColor ink = primary ? theme.accentForeground() : theme.foreground();
    const int x = at.x() + (spot.area.width() - Cells::width(label.text)) / 2;
    cells.text(x, face.top(), label.text, Ink(ink, focused));
    if (label.letter >= 0)
        cells.text(x + Cells::width(label.text.left(label.letter)), face.top(), label.text.mid(label.letter, 1),
                   Ink(ink, focused, false, true));
    spot.shape = "pointer";
    spots << spot;
}

void Canvas::iconButton(const QPoint &at, Icon which, const Ink &ink, Spot spot) {
    cells.text(at.x(), at.y(), icon(which), ink);
    // An icon is a little over a cell wide; around it counts too.
    spot.area = QRect(at.x() - 1, at.y(), 4, 1);
    spot.shape = "pointer";
    spots << spot;
}

void Canvas::scrollBar(const QRect &track, Qt::Orientation orientation, int content, int view, int offset,
                       const QString &name, const std::function<void(int)> &scrollTo) {
    const bool vertical = orientation == Qt::Vertical;
    // In halves of a cell, so it moves in smaller steps than the rows.
    const int length = 2 * (vertical ? track.height() : track.width());
    if (content <= view || length < 4)
        return;
    const int size = qBound(2, qRound(double(length) * view / content), length - 1);
    const int range = length - size;
    const int start = qRound(double(range) * offset / (content - view));

    const QRgb color = tint(theme.foreground(), held == name ? .4 : hovered == name ? .3 : .18);
    for (int i = 0; i < length / 2; ++i) {
        const bool first = 2 * i >= start && 2 * i < start + size, second = 2 * i + 1 >= start && 2 * i + 1 < start + size;
        if (!first && !second)
            continue;
        const QRect cell(vertical ? track.x() : track.x() + i, vertical ? track.y() + i : track.y(), 1, 1);
        if (vertical && first && second)
            cells.fill(cell, color);
        else if (vertical)
            cells.text(cell.x(), cell.y(), first ? QStringLiteral("▀") : QStringLiteral("▄"), color);
        else
            cells.text(cell.x(), cell.y(), (first && second) || console ? QStringLiteral("▄")
                                           : first ? QStringLiteral("▖") : QStringLiteral("▗"), color);
    }

    // Taken where it's pressed; pressed beside it, it comes there first.
    Spot spot;
    spot.area = track;
    spot.name = name;
    const auto grip = std::make_shared<int>(0);
    auto along = [=](const TerminalEvent &event) {
        return 2 * (vertical ? event.at.y() - track.y() : event.at.x() - track.x()) + 1;
    };
    auto move = [=](const TerminalEvent &event) {
        scrollTo(qRound(double(qBound(0, along(event) - *grip, range)) * (content - view) / range));
    };
    spot.press = [=](const TerminalEvent &event) {
        const int at = along(event) - start;
        *grip = at >= 0 && at <= size ? at : size / 2;
        if (*grip != at)
            move(event);
    };
    spot.drag = move;
    spots << spot;
}

void Canvas::tip(const QString &text, const QRect &about) {
    const int width = qMin(Cells::width(text) + 2, cells.size().width());
    const int x = qBound(0, about.center().x() - width / 2, cells.size().width() - width);
    const int y = about.top() > 0 ? about.top() - 1 : about.bottom() + 1;
    const QRect area(x, y, width, 1);
    cells.clear(area, theme.background());
    cells.fill(area, tint(theme.foreground(), .3));
    cells.text(x + 1, y, Cells::elided(text, width - 2), theme.brightForeground());
}
