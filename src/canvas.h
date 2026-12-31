#pragma once

#include "cells.h"

#include <QPoint>
#include <functional>
#include <optional>

class Theme;
struct TerminalEvent;

// A place the mouse can do something, recorded as it's drawn. The name is the
// same from one frame to the next, so what's under the pointer keeps its look.
struct Spot {
    QRect area;
    QString name;
    QString tip;
    // The pointer over it, as the window's cursorShape: "pointer" for a hand,
    // "text", or "col-resize".
    QString shape;
    // Pressed and let go on it.
    std::function<void()> click;
    // Or each part by itself: the press, then its moves and its release,
    // wherever they are.
    std::function<void(const TerminalEvent &)> press, drag;
    std::function<void(const QPoint &)> menu;   // right-clicked, at a cell
    std::function<void(const QPoint &)> wheel;  // steps, right and down
};

// A button's label, with the letter that presses it in "<u>S</u>ave".
struct Label {
    explicit Label(const QString &markup);

    QString text;
    int letter = -1;
};

// One frame as it's drawn: its cells, where the mouse finds what, and the
// window's controls in cells. The colors and how strong each is are the QML
// components' own; change one there, and change it here.
class Canvas {
public:
    enum class Icon { Save, Open, Help, Lock, Files, FilesShown, Folder, File, Closed, Opened, Dismiss };

    Canvas(const QSize &size, const Theme &theme, bool console)
        : cells(size, page(theme)), theme(theme), console(console), controlHeight(heightOfControls(size)) {}

    Cells cells;
    const Theme &theme;
    // The Linux console: its font has none of the icons and thin edges.
    const bool console;
    // Fields and buttons are boxes, as in the window, their lines halfway
    // through the rows above and below; in a short terminal they're one row
    // with thin lines at its ends, as Omarchy UI's are.
    const int controlHeight;
    static int heightOfControls(const QSize &size) { return size.height() >= 30 ? 3 : 1; }
    // What's under the pointer, and what's held down, from the last frame.
    QString hovered, held;
    QVector<Spot> spots;
    std::optional<QPoint> caret;

    QString icon(Icon icon) const;
    // Everything so far goes behind a dialog: dimmed, and out of the mouse's reach.
    void cover(double strength);

    // A control's thin lines at both ends of a row (Omarchy UI's edges).
    void edges(const QRect &row, const Ink &ink);
    // A field's or a button's outline: a box, or in one row its edges.
    void outline(const QRect &area, const Ink &ink);
    // DialogBackground.qml
    void panel(const QRect &area);

    // BarButton.qml
    static int barButtonWidth(const QString &text) { return Cells::width(text) + 2; }
    void barButton(const QPoint &at, const QString &text, Spot spot, bool enabled = true, bool checked = false);
    // DialogButton.qml, controlHeight tall from `at`.
    static int dialogButtonWidth(const QString &markup) { return qMax(11, Cells::width(Label(markup).text) + 4); }
    void dialogButton(const QPoint &at, const QString &markup, Spot spot, bool primary = false, bool focused = false);
    // FooterIconButton.qml
    void iconButton(const QPoint &at, Icon which, const Ink &ink, Spot spot);
    // ThinScrollBar.qml, a column or a row; nothing when everything's in view.
    void scrollBar(const QRect &track, Qt::Orientation orientation, int content, int view, int offset, const QString &name,
                   const std::function<void(int)> &scrollTo);
    // Tip.qml, over what it's about.
    void tip(const QString &text, const QRect &about);

private:
    static QColor page(const Theme &theme);
};
