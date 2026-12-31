// How Tui looks: the QML components' layouts in cells. A pixel there is about
// a seventh of a column or a sixteenth of a row here.

#include "document.h"
#include "theme.h"
#include "tui.h"

// Where everything goes, top to bottom beside the files, as Main.qml has it.
void Tui::arrange() {
    const int files = filesWidth(), width = m_size.width() - files, bottom = m_size.height() - 1;
    int y = 0;
    const auto take = [&](int rows) {
        const QRect area(files, y, width, qBound(0, rows, qMax(0, bottom - y)));
        y += area.height();
        return area;
    };
    int bannerHeight = 0;
    if (const Banner banner = this->banner(); !banner.message.isEmpty()) {
        const BannerRows rows = bannerRows(banner, width);
        // Under the words, buttons have a blank row above and below them, or
        // the halves of their own boxes.
        const int tall = Canvas::heightOfControls(m_size), controls = tall * int(rows.buttons.size());
        bannerHeight = rows.pad + int(rows.message.size());
        bannerHeight = rows.beside ? qMax(bannerHeight + rows.pad, controls) : bannerHeight + controls + (tall > 1 ? 0 : 2 * rows.pad);
    }
    m_filesArea = QRect(0, 0, files, m_size.height());
    m_bannerArea = take(bannerHeight);
    m_errorArea = take(m_error.isEmpty() ? 0 : int(Cells::wrapped(m_error, width - 4).size()));
    m_findArea = take(!m_findShown ? 0 : Canvas::heightOfControls(m_size) * (m_replacing ? 2 : 1));
    m_text.setArea(QRect(files, y, width, qMax(1, bottom - y)));
    m_footerArea = QRect(files, bottom, width, 1);
}

// The rows of files a dialog has room for, with 14 for the rest of it.
int Tui::listHeight() const { return qBound(3, m_size.height() - 14, 14); }

const Cells &Tui::screen() {
    m_ready = true;
    arrange();
    paint();
    return m_shown;
}

void Tui::paint() {
    if (!m_ready)
        return;
    std::optional<Canvas> canvas(draw());
    m_spots = canvas->spots;
    // What's under the pointer can have moved from there: a list scrolled, or
    // a dialog came up.
    if (const QString hovered = nameAt(m_pointer); hovered != m_hovered) {
        m_hovered = hovered;
        canvas.emplace(draw());
        m_spots = canvas->spots;
    }

    const Shades shades = this->shades();
    if (!(shades == m_shades))
        m_shown = {};
    m_shades = shades;
    const QByteArray changes = canvas->cells.changes(m_shown, shades), dressed = dress();
    m_shown = canvas->cells;
    QByteArray caret = "\x1b[?25l";
    if (canvas->caret)
        caret = "\x1b[" + QByteArray::number(canvas->caret->y() + 1) + ';' + QByteArray::number(canvas->caret->x() + 1) + "H\x1b[?25h";
    if (changes.isEmpty() && dressed.isEmpty() && caret == m_caret)
        return;
    m_caret = caret;
    // Shown all at once, where the terminal can, so nothing flickers.
    const QByteArray begin = m_console ? "" : "\x1b[?2026h", end = m_console ? "" : "\x1b[?2026l";
    emit output(begin + (changes.isEmpty() ? QByteArray() : "\x1b[?25l" + changes) + dressed + caret + end);
}

// What isn't in the cells: the title, a cursor like the window's, a thin
// blinking bar in the accent, and the pointer's shape.
QByteArray Tui::dress() {
    if (m_console)
        return {};
    QString title = (m_document->modified() ? "● " : "") + m_document->fileName() + " — " + tr("Text Editor");
    // A file's name can hold anything, an Escape too.
    for (QChar &c : title)
        if (c.category() == QChar::Other_Control)
            c = ' ';
    const Spot *spot = m_held ? &*m_held : spotAt(m_pointer, [](const Spot &spot) { return !spot.name.isEmpty(); });
    const QString shape = spot && !spot->shape.isEmpty() ? spot->shape : QStringLiteral("default");
    const QByteArrayList wanted{"\x1b]2;" + title.toUtf8() + "\x1b\\",
                                "\x1b[5 q\x1b]12;" + m_theme->accent().name().toLatin1() + "\x1b\\",
                                "\x1b]22;" + shape.toLatin1() + "\x1b\\"};
    QByteArray dressed;
    for (int i = 0; i < wanted.size(); ++i)
        if (wanted.at(i) != m_dressed.value(i))
            dressed += wanted.at(i);
    m_dressed = wanted;
    return dressed;
}

Shades Tui::shades() const {
    const Theme &theme = *m_theme;
    Shades shades;
    // The same variable Omarchy UI's terminal kits take, to try the others.
    const QByteArray wanted = qgetenv("OMARCHY_UI_COLORS"), known = qgetenv("COLORTERM");
    // SSH doesn't carry COLORTERM along, but every terminal new enough to say
    // who it is has 24-bit color, and tmux makes do for one that hasn't.
    if (wanted == "16" || m_console)
        shades.depth = Shades::Sixteen;
    else if (wanted == "256")
        shades.depth = Shades::TwoFiftySix;
    else if (!wanted.isEmpty() || m_modern || known == "truecolor" || known == "24bit")
        shades.depth = Shades::Full;
    else
        shades.depth = qgetenv("TERM").contains("256color") ? Shades::TwoFiftySix : Shades::Sixteen;

    const QRgb page = theme.background().rgb();
    if (shades.depth != Shades::Sixteen) {
        if (m_page == page)
            shades.page = page;
        return shades;
    }
    // The terminal's own sixteen are the theme's, by these names.
    shades.page = page;
    shades.accent = 44;
    shades.onAccent = theme.accentForeground() == Qt::black ? 30 : 97;
    shades.inks = {{theme.foreground().rgb(), 39}, {theme.brightForeground().rgb(), 97}, {theme.secondaryForeground().rgb(), 90},
                   {theme.accent().rgb(), 34}, {theme.red().rgb(), 31}, {theme.green().rgb(), 32}, {theme.yellow().rgb(), 33},
                   {theme.orange().rgb(), 33}, {theme.blue().rgb(), 34}, {theme.magenta().rgb(), 35}, {theme.cyan().rgb(), 36},
                   {mixed(tint(theme.secondaryForeground(), .5), page), 90}, {mixed(tint(theme.foreground(), .16), page), 90}};
    shades.papers = {{page, 49}, {theme.darkBackground().rgb(), 49}, {mixed(tint(theme.foreground(), .05), page), 49},
                     {mixed(tint(theme.foreground(), .1), page), 100}, {mixed(tint(theme.foreground(), .25), page), 100},
                     {mixed(tint(theme.red(), .14), page), 100}, {mixed(tint(theme.accent(), .14), page), 100},
                     {mixed(tint(theme.accent(), .22), page), 44}, {mixed(tint(theme.accent(), .35), page), 44},
                     {theme.accent().rgb(), 44}};
    return shades;
}

Canvas Tui::draw() {
    Canvas canvas(m_size, *m_theme, m_console);
    canvas.hovered = m_hovered;
    if (m_held)
        canvas.held = m_held->name;

    Spot text;
    text.press = [this](const TerminalEvent &event) {
        focusText();
        m_text.press(event);
    };
    text.drag = [this](const TerminalEvent &event) { m_text.drag(event); };
    text.menu = [this](const QPoint &at) { textMenu(at); };
    text.wheel = [this](const QPoint &steps) { m_text.scroll(steps); };
    m_text.paint(canvas, m_focus == Focus::Text, text);
    // Opened on a folder, nothing is open until a file is picked.
    if (m_openedFolder && m_filesShown && m_document->path().isEmpty() && m_textDocument.isEmpty()) {
        const QString pick = tr("Pick a file");
        const QRect area(m_footerArea.x(), m_findArea.bottom() + 1, m_footerArea.width(), m_footerArea.y() - m_findArea.bottom() - 1);
        canvas.cells.text(area.center().x() - Cells::width(pick) / 2, area.center().y(), pick, tint(m_theme->secondaryForeground(), .7));
    }
    drawBanner(canvas);
    drawError(canvas);
    drawFind(canvas);
    drawFooter(canvas);
    drawFiles(canvas);
    if (m_helpShown)
        drawHelp(canvas);
    if (m_menu)
        drawMenu(canvas);
    for (const auto &dialog : m_dialogs)
        drawDialog(canvas, *dialog);

    // Over it all, what's under the pointer, once nothing is held.
    if (!m_held)
        for (auto spot = canvas.spots.crbegin(); spot != canvas.spots.crend(); ++spot)
            if (spot->name == m_hovered && !spot->tip.isEmpty()) {
                canvas.tip(spot->tip, spot->area);
                break;
            }
    return canvas;
}

// Sidebar.qml.

void Tui::drawFiles(Canvas &canvas) {
    const Theme &theme = canvas.theme;
    const QRect area = m_filesArea;
    if (area.isEmpty())
        return;
    canvas.cells.clear(area, theme.darkBackground());
    // A blank row before the first, and one after the last, that scroll along.
    const int view = area.height() - 1, content = m_files->rowCount() + 2;
    const bool scrolls = content > view;
    m_filesTop = qBound(0, m_filesTop, qMax(0, content - view));

    Spot below;
    below.area = QRect(0, 0, area.width(), view);
    below.name = "files";
    below.wheel = [this](const QPoint &steps) { m_filesTop += steps.y(); };
    canvas.spots << below;

    const bool keys = m_focus == Focus::Files && m_dialogs.empty() && !m_menu && !m_helpShown;
    for (int y = 0; y < view; ++y) {
        const int index = y + m_filesTop - 1;
        if (index < 0 || index >= m_files->rowCount())
            continue;
        const QString path = m_files->pathAt(index);
        const bool folder = m_files->isFolder(index);
        const QRect row(1, y, area.width() - (scrolls ? 4 : 2), 1);
        const int x = row.x() + 1 + 2 * m_files->data(m_files->index(index), FileTree::DepthRole).toInt();

        Spot spot;
        spot.area = QRect(0, y, row.right() + 2, 1);
        spot.name = "file:" + path;
        spot.press = [this](const TerminalEvent &event) { m_dragFrom = event.at; };
        spot.drag = [this, path](const TerminalEvent &event) { dragFile(path, event); };
        spot.menu = [this, path](const QPoint &at) { fileMenu(path, at, false); };
        canvas.spots << spot;

        const bool open = !folder && path == m_document->path();
        const bool target = !m_dragged.isEmpty() && spot.area.contains(m_pointer);
        if (target)
            canvas.cells.fill(row, tint(theme.accent(), .3));
        else if (open)
            canvas.cells.fill(row, tint(theme.accent(), .22));
        else if (keys && index == m_row)
            canvas.cells.fill(row, tint(theme.foreground(), .08));
        else if (canvas.hovered == spot.name && m_dragged.isEmpty())
            canvas.cells.fill(row, tint(theme.foreground(), .04));
        if (keys && index == m_row)
            canvas.edges(row, theme.accent());
        // The open file's edge, thicker, in the accent.
        if (open)
            canvas.cells.text(row.x(), y, m_console ? QStringLiteral("▌") : QStringLiteral("▎"), theme.accent());
        if (folder)
            canvas.cells.text(x, y, canvas.icon(m_files->isExpanded(index) ? Canvas::Icon::Opened : Canvas::Icon::Closed),
                              theme.secondaryForeground());
        drawFile(canvas, QRect(QPoint(x + 2, y), QPoint(row.right() - 1, y)), *m_files, index, open);
    }
    canvas.scrollBar(QRect(area.right() - 1, 0, 1, view), Qt::Vertical, content, view, m_filesTop, "files-down",
                     [this](int top) { m_filesTop = top; });

    // The line between them and the text, which is also how they're made
    // wider or narrower.
    Spot edge;
    edge.area = QRect(area.right(), 0, 2, area.height());
    edge.name = "files-edge";
    edge.shape = "col-resize";
    edge.press = [](const TerminalEvent &) {};
    edge.drag = [this](const TerminalEvent &event) { m_filesWidth = event.at.x() + 1; };
    const bool hot = canvas.hovered == edge.name || canvas.held == edge.name;
    for (int y = 0; y < area.height(); ++y)
        canvas.cells.text(area.right(), y, m_console ? QStringLiteral("│") : QStringLiteral("▕"), tint(theme.foreground(), hot ? .4 : .08));
    canvas.spots << edge;

    Spot hide;
    hide.name = "hide-files";
    hide.tip = tr("Hide files (Ctrl+B)");
    hide.click = [this] { hideFiles(); };
    canvas.iconButton({area.right() - 3, area.bottom()}, Canvas::Icon::FilesShown, tint(theme.secondaryForeground(), .7), hide);

    // What's being dragged, following the pointer, a row below what it's over.
    if (!m_dragged.isEmpty()) {
        const QString name = canvas.icon(m_files->isFolder(m_files->indexOf(m_dragged)) ? Canvas::Icon::Folder : Canvas::Icon::File)
                           + "  " + m_dragged.mid(m_dragged.lastIndexOf('/') + 1);
        const QRect proxy(m_pointer + QPoint(1, m_pointer.y() < area.bottom() ? 1 : -1), QSize(Cells::width(name) + 2, 1));
        canvas.cells.clear(proxy, theme.darkBackground());
        canvas.cells.fill(proxy, tint(theme.accent(), .3));
        canvas.cells.text(proxy.x() + 1, proxy.y(), name, theme.brightForeground());
    }
}

// An icon and a name, hidden ones fainter, for the files and the chooser.
void Tui::drawFile(Canvas &canvas, const QRect &area, const FileTree &tree, int index, bool open, double strength) {
    const Theme &theme = canvas.theme;
    const QModelIndex at = tree.index(index);
    const bool above = index < 0, hidden = !above && tree.data(at, FileTree::HiddenRole).toBool();
    const QString name = above ? QStringLiteral("..") : tree.data(at, FileTree::NameRole).toString();
    canvas.cells.text(area.x(), area.y(), canvas.icon(above || tree.isFolder(index) ? Canvas::Icon::Folder : Canvas::Icon::File),
                      open ? tint(theme.accent(), 1) : tint(theme.secondaryForeground(), strength * (hidden ? .5 : .8)));
    const int width = area.width() - 3;
    canvas.cells.text(area.x() + 3, area.y(), Cells::elided(name, width),
                      open ? tint(theme.brightForeground(), 1) : tint(theme.foreground(), strength * (hidden ? .55 : .85)), width);
}

// Banner.qml.

Tui::BannerRows Tui::bannerRows(const Banner &banner, int width) const {
    BannerRows rows;
    rows.pad = m_size.height() >= 20 ? 1 : 0;
    // Two columns before the words, and the ✕ and a column after.
    const int room = width - 2 - Canvas::barButtonWidth("x") - 2;
    int buttons = 0;
    for (const Button &button : banner.buttons)
        buttons += Canvas::dialogButtonWidth(button.label) + 1;
    rows.beside = buttons == 0 || room - buttons >= 36;
    rows.message = Cells::wrapped(banner.message, rows.beside ? room - buttons : room);
    // Under the words where they'd leave them too little.
    int used = 0;
    for (int i = 0; i < banner.buttons.size(); ++i) {
        const int its = Canvas::dialogButtonWidth(banner.buttons.at(i).label) + 1;
        if (rows.buttons.isEmpty() || used + its > width - 3) {
            rows.buttons << QVector<int>();
            used = 0;
        }
        rows.buttons.last() << i;
        used += its;
    }
    return rows;
}

void Tui::drawBanner(Canvas &canvas) {
    const QRect area = m_bannerArea;
    if (area.isEmpty())
        return;
    const Theme &theme = canvas.theme;
    const Banner banner = this->banner();
    const BannerRows rows = bannerRows(banner, area.width());
    canvas.cells.fill(area, tint(banner.warning ? theme.red() : theme.accent(), .14));
    const int top = rows.beside ? area.y() + (area.height() - int(rows.message.size())) / 2 : area.y() + rows.pad;
    for (int i = 0; i < rows.message.size(); ++i)
        canvas.cells.text(area.x() + 2, top + i, rows.message.at(i), theme.foreground(), area.width() - 2);

    Spot dismiss;
    dismiss.name = "dismiss";
    dismiss.tip = tr("Dismiss (Escape)");
    dismiss.click = [this] {
        m_document->dismissProblem();
        focusText();
    };
    const int middle = area.y() + (area.height() - 1) / 2;
    const QString cross = canvas.icon(Canvas::Icon::Dismiss);
    int right = area.right() - Canvas::barButtonWidth(cross);
    canvas.barButton({right, rows.beside ? middle : area.y() + rows.pad}, cross, dismiss);

    int y = rows.beside ? middle - canvas.controlHeight / 2 : top + int(rows.message.size()) + (canvas.controlHeight > 1 ? 0 : rows.pad);
    for (const QVector<int> &row : rows.buttons) {
        int x = rows.beside ? right : area.right();
        for (auto i = row.crbegin(); i != row.crend(); ++i) {
            const Button &button = banner.buttons.at(*i);
            x -= Canvas::dialogButtonWidth(button.label) + 1;
            Spot spot;
            spot.name = "banner:" + QString::number(*i);
            spot.click = button.chosen;
            canvas.dialogButton({x + (rows.beside ? 0 : 1), y}, button.label, spot);
        }
        y += canvas.controlHeight;
    }
}

// What didn't happen, in red, until it's clicked.
void Tui::drawError(Canvas &canvas) {
    const QRect area = m_errorArea;
    if (area.isEmpty())
        return;
    canvas.cells.clear(area, canvas.theme.background());
    const QStringList rows = Cells::wrapped(m_error, area.width() - 4);
    for (int i = 0; i < area.height(); ++i)
        canvas.cells.text(area.x() + 2, area.y() + i, rows.value(i), canvas.theme.red(), area.width() - 2);
    Spot spot;
    spot.area = area;
    spot.name = "error";
    spot.click = [this] { m_error.clear(); };
    canvas.spots << spot;
}

// FindBar.qml: both fields share a width, and each row's buttons sit against
// the right edge, so ✕ lines up with Replace all.
void Tui::drawFind(Canvas &canvas) {
    const QRect area = m_findArea;
    if (area.isEmpty())
        return;
    const Theme &theme = canvas.theme;
    canvas.cells.clear(area, theme.darkBackground());
    const int margin = area.width() < 60 ? 1 : 2;

    struct Item {
        QString text, name, tip;
        std::function<void()> click;
        bool enabled = true, checked = false;
    };
    const bool replaces = m_document->editable() && !m_find.text().isEmpty();
    const QVector<Item> finding{
        {"Aa", "match-case", tr("Match case"), [this] {
             m_caseSensitive = !m_caseSensitive;
             m_replaced.clear();
             recount();
         }, true, m_caseSensitive},
        {"↑", "previous", tr("Previous (Shift + Enter)"), [this] { findNext(true); }},
        {"↓", "next", tr("Next (Enter)"), [this] { findNext(false); }},
        {canvas.icon(Canvas::Icon::Dismiss), "hide-find", tr("Close (Escape)"), [this] { hideFind(); }}};
    const QVector<Item> replacing{{tr("Replace"), "replace", {}, [this] { replaceOne(false); }, replaces},
                                  {tr("Replace all"), "replace-all", {}, [this] { replaceAll(); }, replaces}};
    const auto widthOf = [](const QVector<Item> &items) {
        int width = -1;
        for (const Item &item : items)
            width += Canvas::barButtonWidth(item.text) + 1;
        return width;
    };
    const auto place = [&](const QVector<Item> &items, int y) {
        int x = area.right() + 1 - margin - widthOf(items);
        for (const Item &item : items) {
            Spot spot;
            spot.name = item.name;
            spot.tip = item.tip;
            spot.click = item.click;
            canvas.barButton({x, y}, item.text, spot, item.enabled, item.checked);
            x += Canvas::barButtonWidth(item.text) + 1;
        }
    };
    const int buttons = qMax(widthOf(finding), m_replacing ? widthOf(replacing) : 0);
    const int tall = canvas.controlHeight, middle = tall / 2;
    const QRect field(area.x() + margin, area.y(), qMax(8, area.width() - 2 * margin - buttons - 1), tall);

    TextField::Look look;
    look.placeholder = tr("Find");
    look.focused = m_focus == Focus::Find;
    look.hint = !m_replaced.isEmpty() ? m_replaced
              : m_find.text().isEmpty() ? QString()
              : m_matches == 0 ? tr("No matches") : tr("%n matches", nullptr, m_matches);
    look.hintColor = m_replaced.isEmpty() && m_matches == 0 ? theme.red() : theme.secondaryForeground();
    m_find.paint(canvas, field, "find", look, [this] { m_focus = Focus::Find; });
    place(finding, area.y() + middle);
    if (!m_replacing || area.height() < 2 * tall)
        return;
    look = {};
    look.placeholder = tr("Replace with");
    look.focused = m_focus == Focus::Replace;
    look.enabled = m_document->editable();
    m_replace.paint(canvas, field.translated(0, tall), "replace-with", look, [this] { m_focus = Focus::Replace; });
    place(replacing, area.y() + tall + middle);
}

// Footer.qml: faded until needed.
void Tui::drawFooter(Canvas &canvas) {
    const Theme &theme = canvas.theme;
    const QRect area = m_footerArea;
    canvas.cells.clear(area, theme.background());
    const QRgb muted = tint(theme.secondaryForeground(), .55);
    int x = area.x() + 2;
    if (!m_filesShown) {
        Spot files;
        files.name = "show-files";
        files.tip = tr("Files (Ctrl+B)");
        files.click = [this] { showFiles(true); };
        canvas.iconButton({x, area.y()}, Canvas::Icon::Files, muted, files);
        x += 3;
    }
    // Save is brighter while there are unsaved changes, as the title's dot is.
    struct Item {
        Canvas::Icon icon;
        QString name, tip;
        QRgb color;
        std::function<void()> click;
    };
    const Item items[] = {
        {Canvas::Icon::Save, "save", tr("Save (Ctrl+S)"), m_document->modified() ? tint(theme.foreground(), .9) : muted, [this] { save(); }},
        {Canvas::Icon::Open, "open", tr("Open (Ctrl+O)"), muted, [this] { open(); }},
        {Canvas::Icon::Help, "help", tr("Keyboard shortcuts (F1)"), muted, [this] { m_helpShown = !m_helpShown; m_helpTop = 0; }}};
    int at = area.right() + 1 - 12;
    const int width = at - 2 - x - (m_document->locked() ? 2 : 0);
    for (const Item &item : items) {
        Spot spot;
        spot.name = item.name;
        spot.tip = item.tip;
        spot.click = item.click;
        canvas.iconButton({at, area.y()}, item.icon, item.color, spot);
        at += 4;
    }
    const QString path = m_document->displayPath().isEmpty() ? tr("Untitled") : m_document->displayPath();
    x += canvas.cells.text(x, area.y(), Cells::elided(path, width, Qt::ElideMiddle), muted);
    if (m_document->locked()) {
        canvas.cells.text(x + 1, area.y(), canvas.icon(Canvas::Icon::Lock), muted);
        Spot lock;
        lock.area = QRect(x, area.y(), 3, 1);
        lock.name = "lock";
        lock.tip = tr("Saving this file needs administrator rights: use sudoedit");
        canvas.spots << lock;
    }
}

// HelpOverlay.qml, with the keys that work in this terminal.
QVector<QPair<QString, QString>> Tui::shortcuts() const {
    const auto either = [this](const char *key, const char *other) { return QString::fromLatin1(m_everyKey ? key : other); };
    return {{"Ctrl + S", tr("Save")},
            {either("Ctrl + Shift + S", "F12"), tr("Save as")},
            {"Ctrl + O", tr("Open")},
            {"Ctrl + N", tr("New file")},
            {either("Ctrl + Shift + N", "F7"), tr("New folder")},
            {m_tmux ? "F9" : "Ctrl + B", tr("Show or hide files")},
            {either("Ctrl + Tab", "F6"), tr("Between files and text")},
            {"F2", tr("Rename in files")},
            {"Delete", tr("Delete from files")},
            {"Alt + Enter", tr("Rename, duplicate or delete in files")},
            {either("Ctrl + Z / Ctrl + Shift + Z", "Ctrl + Z / Ctrl + Y"), tr("Undo / redo")},
            {"Ctrl + F", tr("Find")},
            {"Ctrl + H", tr("Find and replace")},
            {"Ctrl + H " + tr("in files"), tr("Show or hide hidden files")},
            {either("Enter / Shift + Enter", "F3 / Shift + F3"), tr("Next / previous match")},
            {either("Ctrl + Enter", "Alt + Enter"), tr("Replace all")},
            {"Page Up / Page Down", tr("A screenful up or down")},
            {"Ctrl + G", tr("Go to line")},
            {"Ctrl + /", tr("Comment or uncomment")},
            {"Tab / Shift + Tab", tr("Indent / outdent")},
            {"Alt + Z", tr("Word wrap")},
            {"Ctrl + W", tr("Close")},
            {"F1", tr("Show these shortcuts")}};
}

void Tui::drawHelp(Canvas &canvas) {
    const Theme &theme = canvas.theme;
    const QRect screen = canvas.cells.rect();
    canvas.cover(.55);
    Spot anywhere;
    anywhere.area = screen;
    anywhere.name = "anywhere";
    anywhere.click = [this] { m_helpShown = false; };
    anywhere.wheel = [this](const QPoint &steps) { m_helpTop = qBound(0, m_helpTop + steps.y(), qMax(0, m_helpRows - m_helpView)); };
    canvas.spots << anywhere;

    const auto all = shortcuts();
    int keys = 0;
    for (const auto &[key, does] : all)
        keys = qMax(keys, Cells::width(key));
    // A border, three columns each side, and the keys four from what they do.
    const int width = qMin(screen.width() - 2, 78), words = qMax(10, width - 8 - keys - 4);
    QVector<QPair<QString, QString>> rows;
    for (const auto &[key, does] : all) {
        const QStringList wrapped = Cells::wrapped(does, words);
        for (int i = 0; i < wrapped.size(); ++i)
            rows << qMakePair(i == 0 ? key : QString(), wrapped.at(i));
    }
    m_helpRows = int(rows.size());
    m_helpView = qMax(1, qMin(screen.height() - 2, m_helpRows + 6) - 6);
    m_helpTop = qBound(0, m_helpTop, qMax(0, m_helpRows - m_helpView));
    const QRect panel((screen.width() - width) / 2, qMax(0, (screen.height() - m_helpView - 6) / 2), width, m_helpView + 6);
    canvas.panel(panel);
    canvas.cells.text(panel.x() + 4, panel.y() + 2, tr("Keyboard shortcuts"), Ink(theme.brightForeground(), true));
    for (int i = 0; i < m_helpView; ++i) {
        const auto [key, does] = rows.value(i + m_helpTop);
        canvas.cells.text(panel.x() + 4, panel.y() + 4 + i, key, theme.accent());
        canvas.cells.text(panel.x() + 4 + keys + 4, panel.y() + 4 + i, does, theme.foreground(), words);
    }
    canvas.scrollBar(QRect(panel.right() - 2, panel.y() + 4, 1, m_helpView), Qt::Vertical, m_helpRows, m_helpView, m_helpTop,
                     "help-down", [this](int top) { m_helpTop = top; });
}

// The row menu, from Sidebar.qml, and the text's.
void Tui::drawMenu(Canvas &canvas) {
    const Theme &theme = canvas.theme;
    const QRect screen = canvas.cells.rect();
    canvas.caret.reset();
    // Pressing anywhere else puts it away.
    Spot anywhere;
    anywhere.area = screen;
    anywhere.name = "anywhere";
    anywhere.press = [this](const TerminalEvent &) { m_menu.reset(); };
    anywhere.menu = [this](const QPoint &) { m_menu.reset(); };
    anywhere.wheel = [](const QPoint &) {};
    canvas.spots << anywhere;

    int width = m_menu->width, height = 2;
    for (const Choice &choice : m_menu->choices) {
        width = qMax(width, Cells::width(choice.text) + Cells::width(choice.shortcut) + 7);
        height += choice.apart ? 2 : 1;
    }
    const QRect panel(qBound(0, m_menu->at.x(), qMax(0, screen.width() - width)),
                      qBound(0, m_menu->at.y(), qMax(0, screen.height() - height)), width, height);
    canvas.panel(panel);
    int y = panel.y() + 1;
    for (int i = 0; i < m_menu->choices.size(); ++i) {
        const Choice &choice = m_menu->choices.at(i);
        if (choice.apart) {
            for (int x = panel.x() + 1; x < panel.right(); ++x)
                canvas.cells.text(x, y, QStringLiteral("─"), tint(theme.foreground(), .16));
            ++y;
        }
        const QRect row(panel.x() + 1, y++, panel.width() - 2, 1);
        const bool current = i == m_menu->current && choice.enabled;
        if (current)
            canvas.cells.fill(row, tint(theme.accent(), .22));
        canvas.cells.text(row.x() + 1, row.y(), choice.text,
                          tint(current ? theme.brightForeground() : theme.foreground(), choice.enabled ? 1 : .4));
        canvas.cells.text(row.right() - Cells::width(choice.shortcut), row.y(), choice.shortcut,
                          tint(theme.secondaryForeground(), choice.enabled ? 1 : .4));
        Spot spot;
        spot.area = row;
        spot.name = "choice:" + QString::number(i);
        spot.click = [this, i] { choose(i); };
        canvas.spots << spot;
    }
}

// The dialogs in Main.qml, and GoToLine.qml.
void Tui::drawDialog(Canvas &canvas, Dialog &dialog) {
    const Theme &theme = canvas.theme;
    const QRect screen = canvas.cells.rect();
    const bool simple = dialog.buttons.isEmpty();  // just a field, like Go to line
    const int width = qMin(dialog.width, qMax(20, screen.width() - 4)), inner = width - 6;
    const int view = dialog.folder ? listHeight() : 0;
    const QStringList message = dialog.message.isEmpty() ? QStringList() : Cells::wrapped(dialog.message, inner);
    const QStringList error = dialog.error.isEmpty() ? QStringList() : Cells::wrapped(dialog.error, inner);
    int across = -1;
    for (const Button &button : dialog.buttons)
        across += Canvas::dialogButtonWidth(button.label) + 1;
    const bool stacked = across > inner;

    // Each part has a blank row above it, and there's one inside the border;
    // beside a box, half of its own first or last row makes do for that.
    const int tall = canvas.controlHeight, gap = tall > 1 ? 0 : 1;
    int height = 2 + 1 + 1 + gap;  // the border, above the title, the title, and below it all
    if (!dialog.note.isEmpty())
        height += 2;
    if (!message.isEmpty())
        height += 1 + int(message.size());
    if (dialog.field)
        height += (simple ? 0 : gap) + tall;
    if (view)
        height += gap + view;
    height += int(error.size());
    // Words need more room above the buttons than another box does.
    const int above = dialog.field ? gap : 1;
    if (!simple)
        height += above + tall * (stacked ? int(dialog.buttons.size()) : 1);

    canvas.cover(.55);
    Spot outside;
    outside.area = screen;
    outside.name = "outside";
    outside.click = [this] { cancelDialog(); };
    canvas.spots << outside;
    const QRect panel((screen.width() - width) / 2, qMax(0, (screen.height() - height) / 2), width, height);
    canvas.panel(panel);
    Spot inside;
    inside.area = panel;
    inside.name = "inside";
    inside.click = [] {};
    canvas.spots << inside;

    const int x = panel.x() + 3;
    int y = panel.y() + 2;
    canvas.cells.text(x, y++, Cells::elided(dialog.title, inner, Qt::ElideMiddle), Ink(theme.brightForeground(), !simple));
    if (!dialog.note.isEmpty()) {
        canvas.cells.text(x, ++y, Cells::elided(dialog.note, inner, Qt::ElideMiddle), theme.secondaryForeground());
        ++y;
    }
    if (!message.isEmpty()) {
        ++y;
        for (const QString &row : message)
            canvas.cells.text(x, y++, row, theme.foreground(), inner);
    }
    if (dialog.field) {
        if (!simple)
            y += gap;
        TextField::Look look;
        look.placeholder = dialog.placeholder;
        look.hint = dialog.hint;
        look.hintColor = theme.red();
        look.focused = dialog.focus < 0;
        dialog.field->paint(canvas, QRect(x, y, inner, tall), "dialog-field", look, [&dialog] { dialog.focus = -1; });
        y += tall;
    }
    if (view) {
        drawFolder(canvas, QRect(x, y + gap, inner, view), dialog);
        y += view + gap;
    }
    for (const QString &row : error)
        canvas.cells.text(x, y++, row, theme.red(), inner);
    if (simple)
        return;
    y += above;
    int at = x + inner - (stacked ? 0 : across);
    for (int i = 0; i < dialog.buttons.size(); ++i) {
        const Button &button = dialog.buttons.at(i);
        const int its = Canvas::dialogButtonWidth(button.label);
        Spot spot;
        spot.name = "button:" + QString::number(i);
        spot.click = button.chosen;
        canvas.dialogButton({stacked ? at - its : at, y}, button.label, spot, i + 1 == dialog.buttons.size(), dialog.focus == i);
        if (stacked)
            y += tall;
        else
            at += its + 1;
    }
}

void Tui::drawFolder(Canvas &canvas, const QRect &area, Dialog &dialog) {
    const Theme &theme = canvas.theme;
    const int count = int(dialog.rows.size());
    dialog.top = qBound(0, dialog.top, qMax(0, count - area.height()));
    Spot list;
    list.area = area;
    list.name = "folder";
    list.wheel = [&dialog](const QPoint &steps) { dialog.top += steps.y(); };
    canvas.spots << list;
    const int width = area.width() - (count > area.height() ? 2 : 0);
    for (int y = 0; y < area.height() && y + dialog.top < count; ++y) {
        const int i = y + dialog.top, index = dialog.rows.at(i);
        Spot spot;
        spot.area = QRect(area.x(), area.y() + y, width, 1);
        spot.name = "entry:" + QString::number(i);
        spot.click = [this, i] { chooseRow(i); };
        if (i == dialog.row)
            canvas.cells.fill(spot.area, tint(theme.accent(), .22));
        else if (canvas.hovered == spot.name)
            canvas.cells.fill(spot.area, tint(theme.foreground(), .08));
        // Saving, the files are there to be seen more than picked.
        const bool faint = dialog.saving && index >= 0 && !dialog.folder->isFolder(index) && i != dialog.row;
        drawFile(canvas, spot.area.adjusted(1, 0, -1, 0), *dialog.folder, index, false, faint ? .6 : 1);
        canvas.spots << spot;
    }
    canvas.scrollBar(QRect(area.right(), area.y(), 1, area.height()), Qt::Vertical, count, area.height(), dialog.top, "folder-down",
                     [&dialog](int top) { dialog.top = top; });
}
