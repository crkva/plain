#include "tui.h"

#include "document.h"
#include "editing.h"
#include "terminal.h"
#include "theme.h"

#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QLocale>
#include <QSettings>
#include <QStandardPaths>
#include <QStyleHints>
#include <QUrl>
#include <algorithm>

Tui::Tui(Theme *theme, Document *document, Editing *editing, FileTree *files, QObject *parent)
    : QObject(parent), m_theme(theme), m_document(document), m_editing(editing), m_files(files), m_text(&m_textDocument),
      m_console(Terminal::isConsole()),
      m_remote(!qEnvironmentVariableIsEmpty("SSH_CONNECTION") || !qEnvironmentVariableIsEmpty("SSH_TTY")) {
    m_document->attachDocument(&m_textDocument);
    m_text.setWrap(settings().value("wrap", true).toBool());

    for (QTimer *timer : {&m_painter, &m_patience, &m_waiting, &m_recount, &m_typingPause})
        timer->setSingleShot(true);
    connect(&m_painter, &QTimer::timeout, this, &Tui::paint);
    connect(&m_patience, &QTimer::timeout, this, [this] { take(m_input.expire()); });
    m_recount.setInterval(150);
    connect(&m_recount, &QTimer::timeout, this, [this] {
        recount();
        refresh();
    });
    m_typingPause.setInterval(800);
    connect(&m_typingPause, &QTimer::timeout, this, [this] { m_typed.clear(); });
    connect(&m_waiting, &QTimer::timeout, this, [this] {
        // Some never answer: Plain starts in the colors it has, and pastes
        // what was copied in it.
        m_ready = true;
        while (!m_copied.isEmpty() && !m_pastes.isEmpty())
            insert(m_pastes.takeFirst(), m_copied);
        for (Paste &paste : m_pastes)
            paste.late = true;
        refresh();
    });

    connect(theme, &Theme::changed, this, [this] {
        refresh();
        // The terminal takes on a new theme a moment before or after Plain.
        if (m_ready && !m_remote)
            QTimer::singleShot(1000, this, [this] { query(Question::Colors); });
    });
    connect(document, &Document::modifiedChanged, this, &Tui::refresh);
    connect(document, &Document::problemChanged, this, &Tui::refresh);
    connect(document, &Document::fileChanged, this, [this] {
        m_replaced.clear();
        // Only when it's another file: a reload from disk mustn't reopen
        // folders or move the keys.
        if (m_document->path() != m_shownPath && m_filesShown)
            reveal(m_document->path());
        m_shownPath = m_document->path();
        refresh();
    });
    // A reload from disk keeps the cursor on the same line.
    connect(document, &Document::aboutToReload, this, [this] { m_reloadLine = m_editing->lineOf(m_text.cursor().position()); });
    connect(document, &Document::reloaded, this, [this] {
        m_text.cursor().setPosition(m_editing->positionOfLine(m_reloadLine));
        refresh();
    });
    connect(&m_textDocument, &QTextDocument::contentsChanged, this, [this] {
        if (m_findShown)
            m_recount.start();
    });
    connect(&m_text, &TextPane::moved, this, &Tui::refresh);
    connect(files, &FileTree::refreshed, this, [this] {
        // A drag whose file has gone has nothing left to drop.
        if (m_files->indexOf(m_dragged) < 0)
            m_dragged.clear();
        const int row = m_files->indexOf(m_rowPath);
        m_row = row >= 0 ? row : qMin(m_row, m_files->rowCount() - 1);
        m_rowPath = m_files->pathAt(m_row);
        refresh();
    });
}

// Beside the window's own settings, in the same file: word wrap is one
// setting for both.
QSettings Tui::settings() {
    return QSettings(QStandardPaths::writableLocation(QStandardPaths::ConfigLocation) + "/plain/settings.conf",
                     QSettings::IniFormat);
}

void Tui::start(const QString &path, const QString &folder, int line) {
    if (m_console)
        m_ready = true;
    else
        query(Question::Colors);
    if (!path.isEmpty())
        m_document->open(path);
    arrange();
    goToLine(qMax(1, line));
    if (!folder.isEmpty()) {
        m_openedFolder = true;
        m_files->setRoot(folder);
        showFiles(true);
    }
    refresh();
}

void Tui::resize(const QSize &size) {
    m_size = size;
    refresh();
}

void Tui::refresh() {
    arrange();
    if (!m_painter.isActive())
        m_painter.start();
}

// The window's own flows, from Main.qml.

QString Tui::folderOf(const QString &path) {
    const QString folder = path.left(path.lastIndexOf('/'));
    return folder.isEmpty() ? "/" : folder;
}

QString Tui::displayPath(const QString &path) {
    const QString home = QDir::homePath();
    return path == home || path.startsWith(home + "/") ? "~" + path.mid(home.size()) : path;
}

QString Tui::typedPath(const QString &path, const QString &from) {
    if (path == "~" || path.startsWith("~/"))
        return QDir::homePath() + path.mid(1);
    return QDir::isAbsolutePath(path) ? path : from + "/" + path;
}

void Tui::focusText() {
    m_focus = Focus::Text;
    m_helpShown = false;
}

void Tui::goToLine(int line) {
    m_text.cursor().setPosition(m_editing->positionOfLine(line));
    m_text.showCursor();
    focusText();
}

void Tui::save() {
    if (m_document->path().isEmpty())
        chooseFile(true);
    else
        afterSave(m_document->save());
}

// A save asked for while closing or opening another file goes on to do that
// once it succeeds. Whatever happened, nothing waits on it after.
void Tui::afterSave(bool saved) {
    const auto then = std::exchange(m_afterSave, nullptr);
    if (saved && then)
        then();
}

void Tui::saveAs() {
    if (m_document->editable() || m_document->locked())
        chooseFile(true);
}

// Goes on, asking first about unsaved changes.
void Tui::request(const QString &question, const std::function<void()> &then) {
    if (!m_document->modified()) {
        then();
        return;
    }
    auto dialog = std::make_unique<Dialog>();
    dialog->title = tr("Unsaved changes");
    dialog->message = question;
    dialog->buttons = {{tr("<u>C</u>ancel"), [this] { cancelDialog(); }, Qt::Key_C},
                       {tr("<u>D</u>iscard"), [this, then] {
                            dismiss();
                            then();
                        }, Qt::Key_D},
                       {tr("<u>S</u>ave"), [this, then] {
                            // A failed save leaves the banner up, and Plain open.
                            dismiss();
                            m_afterSave = then;
                            save();
                        }, Qt::Key_S}};
    dialog->focus = 2;
    ask(std::move(dialog));
}

void Tui::close() {
    request(tr("Save changes to %1 before closing?").arg(m_document->fileName()), [this] { emit closed(); });
}

void Tui::open() {
    request(tr("Save changes to %1 before opening another file?").arg(m_document->fileName()), [this] { chooseFile(false); });
}

void Tui::openPath(const QString &path) {
    if (path == m_document->path()) {
        focusText();
        return;
    }
    request(tr("Save changes to %1 before opening another file?").arg(m_document->fileName()), [this, path] { openNow(path); });
}

void Tui::openNow(const QString &path) {
    m_document->open(path);
    goToLine(1);
}

// The window opens another one; a terminal has only itself to open it in.
void Tui::newFile() {
    request(tr("Save changes to %1 before opening another file?").arg(m_document->fileName()), [this] {
        m_document->close();
        goToLine(1);
    });
}

void Tui::showFiles(bool withKeys) {
    if (m_files->root().isEmpty())
        m_files->setRoot(m_document->path().isEmpty() ? QDir::currentPath() : folderOf(m_document->path()));
    m_filesShown = true;
    arrange();
    reveal(m_document->path());
    if (withKeys)
        focusFiles();
}

void Tui::hideFiles() {
    m_filesShown = false;
    m_dragged.clear();
    focusText();
}

void Tui::toggleWrap() {
    m_text.setWrap(!m_text.wrap());
    settings().setValue("wrap", m_text.wrap());
}

void Tui::askLine() {
    auto dialog = std::make_unique<Dialog>();
    dialog->title = tr("Go to line");
    dialog->placeholder = tr("1 to %1").arg(m_editing->lineCount());
    dialog->width = 35;
    dialog->field = std::make_unique<TextField>();
    dialog->accepts = [](const QString &text) {
        return std::all_of(text.begin(), text.end(), [](QChar c) { return c.isDigit() || QLocale().groupSeparator() == c; });
    };
    dialog->entered = [this, field = dialog->field.get()] {
        // In the language's own digits and grouping, so 1,000 is line 1000.
        bool ok = false;
        const int line = QLocale().toInt(field->text(), &ok);
        if (!ok || line < 1)
            return;
        dismiss();
        goToLine(line);
    };
    dialog->cancelled = [this] { focusText(); };
    ask(std::move(dialog));
}

// The files, from Sidebar.qml.

int Tui::filesWidth() const {
    return m_filesShown ? qMin(qBound(20, m_filesWidth, qMax(20, m_size.width() - 36)), m_size.width() / 2) : 0;
}

void Tui::focusFiles() {
    if (m_row < 0 && m_files->rowCount() > 0)
        moveInFiles(0);
    m_focus = Focus::Files;
    m_helpShown = false;
}

void Tui::moveInFiles(int row) {
    m_row = row;
    m_rowPath = m_files->pathAt(row);
    if (row < 0)
        return;
    // Into view, one row down from the top for the blank one above the first.
    const int at = row + 1, height = m_size.height() - 1;
    if (row == 0)
        m_filesTop = 0;
    else if (at < m_filesTop)
        m_filesTop = at;
    else if (at >= m_filesTop + height)
        m_filesTop = at - height + 1;
}

// Opens the folders down to a path and puts the keys on it.
void Tui::reveal(const QString &path) {
    if (const int row = m_files->reveal(path); row >= 0)
        moveInFiles(row);
}

// A folder folds open or closed; a file opens.
void Tui::activate(const QString &path) {
    const int row = m_files->indexOf(path);
    if (row < 0)
        return;
    moveInFiles(row);
    if (m_files->isFolder(row)) {
        m_files->toggle(row);
        focusFiles();
    } else {
        openPath(path);
    }
}

void Tui::duplicate(const QString &path) {
    const QVariantMap made = m_files->duplicate(path);
    if (made.contains("error"))
        m_error = made.value("error").toString();
    else
        reveal(made.value("path").toString());
}

// The open file follows a move, edits and all.
void Tui::moveInto(const QString &path, const QString &folder) {
    const QVariantMap moved = m_files->move(path, folder);
    if (moved.contains("error")) {
        m_error = moved.value("error").toString();
        return;
    }
    const QString to = moved.value("path").toString();
    if (to != path)
        m_document->relocate(path, to);
    reveal(to);
}

void Tui::jumpTo(const QString &text) {
    const QString letter = text.toLower();
    // The same letter again steps to the next name it starts, rather than
    // looking for a name starting with it twice.
    m_typed = m_typed == letter ? letter : m_typed + letter;
    m_typingPause.start();
    // A first letter looks past the row the keys are on.
    if (const int row = m_files->find(m_typed, m_typed.size() == 1 ? m_row + 1 : m_row); row >= 0)
        moveInFiles(row);
}

// A new file or folder's name, for where the keys are in the files, or
// another name for one of them.
void Tui::askName(bool folder, const QString &renaming) {
    const bool renames = !renaming.isEmpty();
    const QString in = renames ? folderOf(renaming) : m_files->folderAt(m_row);
    auto dialog = std::make_unique<Dialog>();
    dialog->title = renames ? tr("Rename") : folder ? tr("New folder") : tr("New file");
    dialog->note = tr("In %1").arg(displayPath(in));
    dialog->placeholder = folder ? tr("Folder name") : tr("File name");
    dialog->field = std::make_unique<TextField>();
    TextField *field = dialog->field.get();
    // The name, with its part before the extension selected.
    const QString name = renames ? renaming.mid(renaming.lastIndexOf('/') + 1) : QString();
    const int dot = folder ? -1 : int(name.lastIndexOf('.'));
    field->setText(name);
    field->select(0, dot > 0 ? dot : int(name.size()));

    const auto create = [=] {
        const QVariantMap made = renames ? m_files->rename(renaming, field->text()) : m_files->create(in, field->text(), folder);
        if (made.contains("error")) {
            m_dialogs.back()->error = made.value("error").toString();
            m_dialogs.back()->focus = -1;
            return;
        }
        const QString path = made.value("path").toString();
        if (renames && path != renaming)
            m_document->relocate(renaming, path);
        dismiss();
        reveal(path);
        focusFiles();
        if (!folder && !renames)
            openPath(path);
    };
    dialog->entered = create;
    dialog->buttons = {{tr("Cancel"), [this] { cancelDialog(); }}, {renames ? tr("Rename") : tr("Create"), create}};
    ask(std::move(dialog));
}

void Tui::askDelete(const QString &path) {
    const QString name = path.mid(path.lastIndexOf('/') + 1);
    // The open file goes with it, so its unsaved changes would too.
    const bool holdsOpenFile = m_document->path() == path || m_document->path().startsWith(path + "/");
    auto dialog = std::make_unique<Dialog>();
    dialog->title = tr("Delete %1?").arg(name);
    dialog->message = m_files->isFolder(m_files->indexOf(path))
                          ? tr("The folder and everything in it will be moved to the trash.")
                          : tr("The file will be moved to the trash.");
    if (holdsOpenFile && m_document->modified())
        dialog->message += " " + tr("Unsaved changes to %1 will be lost.").arg(m_document->fileName());
    dialog->cancelled = [this] { focusFiles(); };
    dialog->buttons = {{tr("<u>C</u>ancel"), [this] { cancelDialog(); }, Qt::Key_C},
                       {tr("<u>D</u>elete"), [=] {
                            dismiss();
                            const QString error = m_files->trash(path);
                            if (!error.isEmpty())
                                m_error = tr("Couldn't delete %1: %2").arg(name, error);
                            else if (holdsOpenFile)
                                m_document->close();
                            focusFiles();
                        }, Qt::Key_D}};
    dialog->focus = 1;
    ask(std::move(dialog));
}

void Tui::fileMenu(const QString &path, const QPoint &at, bool fromKeys) {
    const int row = m_files->indexOf(path);
    if (row < 0)
        return;
    moveInFiles(row);
    focusFiles();
    m_menu = Menu{at,
                  {{tr("Rename"), "F2", [this, path] { askName(m_files->isFolder(m_files->indexOf(path)), path); }},
                   {tr("Duplicate"), {}, [this, path] { duplicate(path); }},
                   {tr("Delete"), tr("Delete"), [this, path] { askDelete(path); }}},
                  fromKeys ? 0 : -1};
}

// Dragged onto a folder, or a file in one, to move there; below them all,
// into the top folder. Let go where it was pressed, it's a click.
void Tui::dragFile(const QString &path, const TerminalEvent &event) {
    if (event.kind != TerminalEvent::Release) {
        if (event.at != m_dragFrom)
            m_dragged = path;
        return;
    }
    const QString folder = dropFolderAt(event.at);
    if (std::exchange(m_dragged, {}).isEmpty())
        activate(path);
    else if (!folder.isEmpty())
        moveInto(path, folder);
}

QString Tui::dropFolderAt(const QPoint &at) const {
    if (!m_filesArea.contains(at) || at.y() == m_filesArea.bottom())
        return {};
    const int row = at.y() + m_filesTop - 1;
    return m_files->folderAt(row < m_files->rowCount() ? row : -1);
}

// Finding and replacing, from FindBar.qml.

void Tui::showFind(bool replace) {
    m_replacing = replace;
    m_replaced.clear();
    const QTextCursor &cursor = m_text.cursor();
    if (cursor.hasSelection() && !cursor.selectedText().contains(QChar::ParagraphSeparator))
        m_find.setText(cursor.selectedText());
    m_findShown = true;
    m_helpShown = false;
    m_focus = Focus::Find;
    m_find.selectAll();
    recount();
}

// Ctrl+F and Ctrl+H: open in that mode, or switch to it, or close when it's
// already what's open.
void Tui::toggleFind(bool replace) {
    if (m_findShown && m_replacing == replace)
        hideFind();
    else
        showFind(replace);
}

void Tui::hideFind() {
    m_recount.stop();
    m_findShown = false;
    focusText();
}

void Tui::recount() { m_matches = m_findShown ? m_editing->matchCount(m_find.text(), m_caseSensitive) : 0; }

// Finds as it's typed, from where the current match starts.
void Tui::findTyped() {
    m_replaced.clear();
    recount();
    showMatch(m_text.cursor().selectionStart(), false);
}

void Tui::showMatch(int from, bool backward) {
    const QVariantList found = m_editing->find(m_find.text(), from, backward, m_caseSensitive);
    if (found.size() == 2) {
        m_text.select(found.at(0).toInt(), found.at(1).toInt());
        m_text.showCursor();
    }
}

void Tui::findNext(bool backward) {
    if (m_find.text().isEmpty()) {
        showFind(m_replacing);
        return;
    }
    const QTextCursor &cursor = m_text.cursor();
    showMatch(backward ? cursor.selectionStart() : cursor.selectionEnd(), backward);
}

// Backward leaves the cursor before the replacement, so the search back
// doesn't find the match inside what was just put in.
void Tui::replaceOne(bool backward) {
    if (!m_document->editable())
        return;
    m_replaced.clear();
    QTextCursor &cursor = m_text.cursor();
    const QString wanted = m_find.text();
    if (!wanted.isEmpty()
        && cursor.selectedText().compare(wanted, m_caseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive) == 0) {
        const int start = cursor.selectionStart();
        const int end = m_editing->replace(start, cursor.selectionEnd(), m_replace.text());
        cursor.setPosition(backward ? start : end);
    }
    findNext(backward);
}

void Tui::replaceAll() {
    if (!m_document->editable() || m_find.text().isEmpty())
        return;
    const int count = m_editing->replaceAll(m_find.text(), m_replace.text(), m_caseSensitive);
    m_replaced = tr("Replaced %n", nullptr, count);
}

// The file chooser: a path to type, and the files where it leads to pick from.

void Tui::chooseFile(bool saving) {
    const QString path = m_document->path();
    auto dialog = std::make_unique<Dialog>();
    dialog->title = saving ? tr("Save As") : tr("Open File");
    dialog->placeholder = tr("File name");
    dialog->width = 74;
    dialog->saving = saving;
    dialog->base = !path.isEmpty() ? folderOf(path) : !m_files->root().isEmpty() ? m_files->root() : QDir::currentPath();
    dialog->folder = std::make_unique<FileTree>();
    dialog->field = std::make_unique<TextField>();
    const QString start = displayPath(dialog->base == "/" ? "/" : dialog->base + "/");
    const QString name = !saving ? QString() : path.isEmpty() ? QStringLiteral("untitled.txt") : m_document->fileName();
    dialog->field->setText(start + name);
    if (saving) {
        const int dot = int(name.lastIndexOf('.'));
        dialog->field->select(int(start.size()), int(start.size()) + (dot > 0 ? dot : int(name.size())));
    }

    const auto accept = [this] {
        if (const Dialog &dialog = *m_dialogs.back(); dialog.row >= 0)
            chooseRow(dialog.row);
        else if (dialog.saving)
            saveTyped();
    };
    dialog->edited = [this] { listFolder(*m_dialogs.back()); };
    dialog->entered = accept;
    dialog->cancelled = [this] { afterSave(false); };
    dialog->buttons = {{tr("Cancel"), [this] { cancelDialog(); }}, {saving ? tr("Save") : tr("Open"), accept}};

    Dialog &shown = ask(std::move(dialog));
    connect(shown.folder.get(), &FileTree::refreshed, this, [this, &shown] {
        if (!shown.listing)
            listFolder(shown);
        refresh();
    });
    listFolder(shown);
}

void Tui::listFolder(Dialog &dialog) {
    FileTree &tree = *dialog.folder;
    const QString typed = dialog.field->text();
    const QString name = typed.mid(typed.lastIndexOf('/') + 1);
    const QString folder = typedPath(typed.left(typed.size() - name.size()), dialog.base);
    const bool there = QFileInfo(folder).isDir();
    dialog.listing = true;
    tree.setRoot(there ? folder : QString());
    if (name.startsWith('.'))
        tree.setShowHidden(true);
    dialog.listing = false;

    dialog.rows.clear();
    dialog.row = -1;
    dialog.top = 0;
    // The folder above, unless a name is being looked for.
    if (there && tree.root() != "/" && (dialog.saving || name.isEmpty()))
        dialog.rows << -1;
    // Opening, the best match is ready for Enter: the name itself, or else
    // one it starts, or else one it's in.
    int best = 0;
    for (int i = 0; i < tree.rowCount(); ++i) {
        const QString its = tree.data(tree.index(i), FileTree::NameRole).toString();
        if (!dialog.saving && !name.isEmpty()) {
            const int match = its == name ? 3 : its.startsWith(name, Qt::CaseInsensitive) ? 2
                              : its.contains(name, Qt::CaseInsensitive) ? 1 : 0;
            if (match == 0)
                continue;
            if (match > best) {
                best = match;
                dialog.row = int(dialog.rows.size());
            }
        }
        dialog.rows << i;
    }
    dialog.hint = dialog.rows.isEmpty() ? tr("No matches") : QString();
    showRow(dialog);
}

void Tui::chooseRow(int row) {
    Dialog &dialog = *m_dialogs.back();
    if (!dialog.folder || row < 0 || row >= dialog.rows.size())
        return;
    const FileTree &tree = *dialog.folder;
    const int index = dialog.rows.at(row);
    const QString path = index < 0 ? folderOf(tree.root()) : tree.pathAt(index);
    const bool isFolder = index < 0 || tree.isFolder(index);
    if (!isFolder && !dialog.saving) {
        dismiss();
        openNow(path);
        return;
    }
    // Into a folder, keeping the name to save by; or a file's name to save by.
    const QString typed = dialog.field->text();
    const QString name = dialog.saving ? typed.mid(typed.lastIndexOf('/') + 1) : QString();
    dialog.field->setText(displayPath(!isFolder ? path : path == "/" ? path : path + "/") + (isFolder ? name : QString()));
    dialog.focus = -1;
    dialog.error.clear();
    listFolder(dialog);
}

bool Tui::chooserKey(Dialog &dialog, const TerminalEvent &key) {
    const int last = int(dialog.rows.size()) - 1, page = listHeight() - 1;
    if (key.is(Qt::Key_Down)) {
        dialog.row = qMin(dialog.row + 1, last);
    } else if (key.is(Qt::Key_Up)) {
        dialog.row = qMax(dialog.row - 1, -1);
    } else if (key.is(Qt::Key_PageDown)) {
        dialog.row = qMin(dialog.row + page, last);
    } else if (key.is(Qt::Key_PageUp)) {
        dialog.row = qMax(dialog.row - page, qMin(0, last));
    } else if (key.is(Qt::ALT | Qt::Key_Up)) {
        chooseRow(int(dialog.rows.indexOf(-1)));
        return true;
    } else if (key.is(Qt::CTRL | Qt::Key_H)) {
        dialog.folder->setShowHidden(!dialog.folder->showHidden());
        return true;
    } else if (key.is(Qt::Key_Tab) && dialog.row >= 0 && dialog.rows.at(dialog.row) >= 0) {
        // Fills in what's picked, as a shell would.
        const int index = dialog.rows.at(dialog.row);
        dialog.field->setText(displayPath(dialog.folder->pathAt(index)) + (dialog.folder->isFolder(index) ? "/" : ""));
        listFolder(dialog);
        return true;
    } else {
        return false;
    }
    showRow(dialog);
    return true;
}

void Tui::showRow(Dialog &dialog) {
    const int view = listHeight();
    if (dialog.row >= 0)
        dialog.top = qBound(dialog.row - view + 1, dialog.top, dialog.row);
    dialog.top = qBound(0, dialog.top, qMax(0, int(dialog.rows.size()) - view));
}

// Saves by the path typed, asking before it replaces another file, as the
// desktop's save dialog does.
void Tui::saveTyped() {
    Dialog &dialog = *m_dialogs.back();
    const QString path = typedPath(dialog.field->text(), dialog.base), name = path.mid(path.lastIndexOf('/') + 1);
    if (name.isEmpty()) {
        dialog.error = tr("Give it a name");
        return;
    }
    if (QFileInfo(path).isDir()) {
        dialog.field->setText(displayPath(path) + "/");
        listFolder(dialog);
        return;
    }
    if (!QFileInfo(folderOf(path)).isDir()) {
        dialog.error = tr("The folder for %1 doesn't exist.").arg(displayPath(path));
        return;
    }
    const auto save = [this, path] {
        while (!m_dialogs.empty())
            dismiss();
        afterSave(m_document->saveAsUrl(QUrl::fromLocalFile(path)));
    };
    if (!QFileInfo::exists(path)) {
        save();
        return;
    }
    auto question = std::make_unique<Dialog>();
    question->title = tr("Replace %1?").arg(name);
    question->message = tr("A file by that name is already there. Saving replaces it.");
    question->buttons = {{tr("<u>C</u>ancel"), [this] { cancelDialog(); }, Qt::Key_C}, {tr("Replace"), save}};
    question->focus = 1;
    ask(std::move(question));
}

// Dialogs and menus.

Tui::Dialog &Tui::ask(std::unique_ptr<Dialog> dialog) {
    m_menu.reset();
    m_helpShown = false;
    m_dialogs.push_back(std::move(dialog));
    return *m_dialogs.back();
}

void Tui::dismiss() {
    // What's held down in it goes with it.
    m_held.reset();
    if (!m_dialogs.empty())
        m_dialogs.pop_back();
}

void Tui::cancelDialog() {
    if (m_dialogs.empty())
        return;
    const auto cancelled = m_dialogs.back()->cancelled;
    dismiss();
    if (cancelled)
        cancelled();
}

// What a right click in the window's text offers.
void Tui::textMenu(const QPoint &at) {
    focusText();
    const bool editable = m_document->editable(), selected = m_text.cursor().hasSelection();
    m_menu = Menu{at,
                  {{tr("Undo"), "Ctrl+Z", [this] { m_textDocument.undo(&m_text.cursor()); }, editable && m_textDocument.isUndoAvailable()},
                   {tr("Redo"), m_everyKey ? "Ctrl+Shift+Z" : "Ctrl+Y", [this] { m_textDocument.redo(&m_text.cursor()); }, editable && m_textDocument.isRedoAvailable()},
                   {tr("Cut"), "Ctrl+X", [this] { copy(m_text.cursor(), true); }, editable && selected, true},
                   {tr("Copy"), "Ctrl+C", [this] { copy(m_text.cursor(), false); }, selected},
                   {tr("Paste"), "Ctrl+V", [this] { paste(); }, editable},
                   {tr("Delete"), tr("Delete"), [this] { m_text.cursor().removeSelectedText(); }, editable && selected},
                   {tr("Select all"), "Ctrl+A", [this] { m_text.cursor().select(QTextCursor::Document); }, true, true}},
                  -1};
}

void Tui::choose(int choice) {
    if (!m_menu || choice < 0 || choice >= m_menu->choices.size() || !m_menu->choices.at(choice).enabled)
        return;
    const auto chosen = m_menu->choices.at(choice).chosen;
    m_menu.reset();
    chosen();
    if (m_focus == Focus::Text)
        m_text.showCursor();
}

// What's wrong with the file, and the way forward, in Banner.qml's words.
Tui::Banner Tui::banner() {
    const QString problem = m_document->problem(), detail = m_document->problemDetail();
    Banner banner;
    const auto offer = [&](const QString &label, const std::function<void()> &action) {
        banner.buttons << Button{label, [this, action] {
                                     action();
                                     m_text.showCursor();
                                     focusText();
                                 }};
    };
    const auto offerSaveAs = [&] { banner.buttons << Button{tr("Save as…"), [this] { saveAs(); }}; };

    if (problem == "NotFound") {
        banner.message = tr("The folder for %1 doesn't exist.").arg(detail);
    } else if (problem == "NotRegular") {
        banner.message = tr("%1 isn't a file Text Editor can open.").arg(detail);
    } else if (problem == "NotReadable") {
        banner.message = tr("You don't have permission to read %1. To edit it as administrator, run sudoedit in a terminal.").arg(detail);
        offer(tr("Copy command"), [this] { copySudoedit(); });
    } else if (problem == "NotText") {
        banner.message = tr("%1 isn't a UTF-8 text file, so Text Editor didn't open it.").arg(detail);
    } else if (problem == "TooLarge") {
        banner.message = tr("%1 is large or has very long lines. Text Editor is made for config files and may be slow with it.").arg(detail);
        offer(tr("Open anyway"), [this] { m_document->openAnyway(); });
    } else if (problem == "MixedEndings") {
        banner.message = tr("This file mixes Windows and Unix line endings. Saving will use %1 throughout.").arg(m_document->lineEnding());
        banner.warning = false;
    } else if (problem == "ChangedOnDisk") {
        banner.message = tr("%1 changed on disk.").arg(detail);
        banner.warning = false;
        offer(tr("Reload"), [this] { m_document->reload(); });
        offer(tr("Keep mine"), [this] { m_document->keepMine(); });
    } else if (problem == "DeletedOnDisk") {
        banner.message = tr("%1 was deleted on disk.").arg(detail);
        offer(tr("Save again"), [this] { m_document->overwrite(); });
    } else if (problem == "Conflict") {
        banner.message = tr("%1 changed on disk since you opened it. Saving would overwrite those changes.").arg(detail);
        offer(tr("Reload"), [this] { m_document->reload(); });
        offer(tr("Overwrite"), [this] { m_document->overwrite(); });
    } else if (problem == "Retargeted") {
        banner.message = tr("This link now points to %1.").arg(detail);
        offer(tr("Save there"), [this] { m_document->overwrite(); });
        offerSaveAs();
    } else if (problem == "NotWritable") {
        banner.message = tr("You don't have permission to change %1. To edit it as administrator, run sudoedit in a terminal.").arg(detail);
        offer(tr("Copy command"), [this] { copySudoedit(); });
        offerSaveAs();
    } else if (problem == "NeedsInPlace") {
        banner.message = tr("Text Editor can't replace this file safely because %1. Overwriting it in place is safe unless the save is interrupted.").arg(detail);
        offer(tr("Overwrite in place"), [this] { m_document->overwriteInPlace(); });
        offerSaveAs();
    } else if (problem == "SaveFailed") {
        banner.message = tr("Couldn't save: %1").arg(detail);
        offerSaveAs();
    } else if (problem == "ModeLost") {
        banner.message = tr("Saved %1, but couldn't restore its special permission bits.").arg(detail);
    }

    // Alt and a letter presses each, underlined as in the dialogs: there may
    // be no mouse here. Alt+Z is taken by word wrap.
    QString taken = "Z";
    for (Button &button : banner.buttons) {
        for (int i = 0; i < button.label.size(); ++i) {
            const QChar letter = button.label.at(i).toUpper();
            if (!letter.isLetter() || taken.contains(letter))
                continue;
            taken += letter;
            button.letter = letter.unicode();
            button.label = button.label.left(i) + "<u>" + button.label.at(i) + "</u>" + button.label.mid(i + 1);
            break;
        }
    }
    return banner;
}

void Tui::copySudoedit() { toClipboard("sudoedit '" + m_document->path().replace("'", "'\\''") + "'"); }

// The clipboard. Copying hands the text to the terminal, which puts it on the
// desktop's, from the other end of an SSH connection too. Pasting asks it for
// what's there; a terminal that keeps that to itself has a paste key of its
// own, and what was copied here is always at hand.

void Tui::toClipboard(const QString &text) {
    m_copied = text;
    if (!m_console)
        emit output("\x1b]52;c;" + text.toUtf8().toBase64() + "\x1b\\");
}

void Tui::copy(QTextCursor &cursor, bool cut) {
    if (!cursor.hasSelection())
        return;
    toClipboard(cursor.selectedText().replace(QChar::ParagraphSeparator, '\n'));
    if (cut) {
        cursor.removeSelectedText();
        edited();
    }
}

void Tui::paste() {
    QTextCursor *at = typing();
    if (!at)
        return;
    if (m_console) {
        insert(*at, m_copied);
        return;
    }
    // One that nothing came for is over, now there's a newer one.
    m_pastes.removeIf([](const Paste &paste) { return paste.late; });
    // Where it was asked for, whatever is typed before the answer comes.
    m_pastes << Paste{*at, at->document()->revision()};
    m_pastes.last().at.setKeepPositionOnInsert(true);
    query(Question::Clipboard);
}

void Tui::insert(QTextCursor at, QString text) {
    // A dialog's field can be gone by the time the answer is here.
    if (at.isNull())
        return;
    if (at.document() == &m_textDocument) {
        if (m_document->editable())
            at.insertText(text);
        m_text.showCursor();
        return;
    }
    // A field has one line.
    while (text.endsWith('\n') || text.endsWith('\r'))
        text.chop(1);
    text.replace("\r\n", " ").replace('\n', ' ').replace('\r', ' ');
    if (!m_dialogs.empty() && m_dialogs.back()->accepts && !m_dialogs.back()->accepts(text))
        return;
    at.insertText(text);
    edited();
}

void Tui::insert(const Paste &paste, const QString &text) {
    QTextCursor at = paste.at;
    // It replaces what was selected, but not what's been typed since, which
    // Qt counts into the selection.
    if (!at.isNull() && at.document()->revision() != paste.revision)
        at.setPosition(at.position());
    // Those asked for after it, at the same place, come after it.
    for (Paste &later : m_pastes)
        later.at.setKeepPositionOnInsert(false);
    insert(at, text);
    for (Paste &later : m_pastes)
        later.at.setKeepPositionOnInsert(true);
}

QTextCursor *Tui::typing() {
    if (!m_dialogs.empty())
        return m_dialogs.back()->field && m_dialogs.back()->focus < 0 ? &m_dialogs.back()->field->cursor() : nullptr;
    if (m_helpShown || m_menu)
        return nullptr;
    switch (m_focus) {
    case Focus::Text: return m_document->editable() ? &m_text.cursor() : nullptr;
    case Focus::Find: return &m_find.cursor();
    case Focus::Replace: return m_document->editable() ? &m_replace.cursor() : nullptr;
    case Focus::Files: break;
    }
    return nullptr;
}

void Tui::edited() {
    if (!m_dialogs.empty()) {
        Dialog &dialog = *m_dialogs.back();
        dialog.error.clear();
        if (const auto itsEdited = dialog.edited)
            itsEdited();
    } else if (m_focus == Focus::Find) {
        findTyped();
    } else if (m_focus == Focus::Text) {
        m_text.showCursor();
    }
}

// What the terminal sends.

void Tui::input(const QByteArray &bytes) { take(m_input.read(bytes)); }

void Tui::take(const QList<TerminalEvent> &events) {
    bool drawn = !m_painter.isActive();
    for (const TerminalEvent &event : events) {
        // Several can come at once, and what's drawn wait for the last. The
        // mouse still has to find things where those before it put them.
        if (event.isMouse() && !drawn)
            m_spots = draw().spots;
        handle(event);
        arrange();
        drawn = false;
    }
    if (const int patience = m_input.patience())
        m_patience.start(patience);
    else
        m_patience.stop();
    if (!events.isEmpty())
        refresh();
}

void Tui::handle(const TerminalEvent &event) {
    switch (event.kind) {
    case TerminalEvent::Key:
        key(event);
        break;
    case TerminalEvent::Press:
    case TerminalEvent::Release:
    case TerminalEvent::Move:
    case TerminalEvent::Wheel:
        mouse(event);
        break;
    case TerminalEvent::Paste:
        if (QTextCursor *at = typing())
            insert(*at, event.text);
        break;
    case TerminalEvent::Focused:
    case TerminalEvent::Recolored:
        // Its theme may have changed meanwhile.
        query(Question::Colors);
        break;
    case TerminalEvent::Color:
        m_answers.insert(event.number, event.color);
        break;
    case TerminalEvent::Clipboard:
        m_pasteAnswered = true;
        if (!m_pastes.isEmpty())
            insert(m_pastes.takeFirst(), event.text.isEmpty() ? m_copied : event.text);
        break;
    case TerminalEvent::ExtendedKeys:
        m_everyKey = true;
        m_modern = true;
        break;
    case TerminalEvent::Name:
        m_modern = true;
        m_tmux = event.text.startsWith("tmux");
        break;
    case TerminalEvent::Answered:
        answered();
        break;
    }
}

// Asks, then asks for something every terminal answers: once that's here,
// what else was coming is too.
void Tui::query(Question question) {
    // Its colors only once, unless the answer never came.
    if (m_console || (question == Question::Colors && m_waiting.isActive() && m_questions.contains(question)))
        return;
    QByteArray asked;
    if (question == Question::Colors) {
        m_questions.removeAll(question);
        asked = "\x1b]10;?\x1b\\\x1b]11;?\x1b\\";
        for (int color : {1, 2, 3, 4, 5, 6, 15})
            asked += "\x1b]4;" + QByteArray::number(color) + ";?\x1b\\";
        if (!m_modern)
            asked += "\x1b[?u\x1b[>q";
    } else {
        // What an earlier paste got late says nothing about this one.
        if (!m_questions.contains(question))
            m_pasteAnswered = false;
        asked = "\x1b]52;c;?\x1b\\";
    }
    m_questions << question;
    m_waiting.start(m_ready ? 1000 : 300);
    emit output(asked + "\x1b[c");
}

void Tui::answered() {
    // What came with it says which question this is for, and any older than
    // that got lost. With nothing, it's for the first: a terminal can keep its
    // colors and its clipboard to itself.
    Question question = m_questions.value(0, Question::Colors);
    if (!m_answers.isEmpty())
        question = Question::Colors;
    else if (m_pasteAnswered && m_questions.contains(Question::Clipboard))
        question = Question::Clipboard;
    m_questions.remove(0, m_questions.indexOf(question) + 1);
    if (question == Question::Clipboard) {
        // It keeps its clipboard to itself, or is asking the user about it
        // first: then what was copied here, or else what it may still say.
        const auto paste = std::find_if(m_pastes.begin(), m_pastes.end(), [](const Paste &one) { return !one.late; });
        if (!std::exchange(m_pasteAnswered, false) && paste != m_pastes.end()) {
            paste->late = m_copied.isEmpty();
            if (!paste->late)
                insert(m_pastes.takeAt(paste - m_pastes.begin()), m_copied);
        }
    } else {
        if (m_answers.contains(TerminalEvent::PageColor))
            m_page = m_answers.value(TerminalEvent::PageColor);
        // Here, the theme's own files say more than the terminal can.
        if (!m_answers.isEmpty() && m_answers != m_told && (m_remote || !m_theme->installed())) {
            m_told = m_answers;
            m_theme->followTerminal(m_answers);
        }
        m_answers.clear();
        m_ready = true;
    }
    if (m_questions.isEmpty())
        m_waiting.stop();
}

// Keys.

void Tui::key(const TerminalEvent &key) {
    if (!m_dialogs.empty())
        dialogKey(key);
    else if (m_menu)
        menuKey(key);
    else if (shortcut(key) || helpKey(key) || bannerKey(key) || clipboardKey(key))
        return;
    else if (m_focus == Focus::Text)
        textKey(key);
    else if (m_focus == Focus::Files)
        filesKey(key);
    else
        findKey(key);
}

// The window's shortcuts. Where many terminals can't send one, or tmux takes
// it, there's another key that goes by the same name elsewhere.
bool Tui::shortcut(const TerminalEvent &key) {
    const auto is = [&](std::initializer_list<QKeyCombination> keys) {
        return std::any_of(keys.begin(), keys.end(), [&](QKeyCombination one) { return key.is(one); });
    };
    if (is({Qt::CTRL | Qt::Key_S})) {
        save();
    } else if (is({Qt::CTRL | Qt::SHIFT | Qt::Key_S, Qt::Key_F12})) {
        saveAs();
    } else if (is({Qt::CTRL | Qt::Key_O})) {
        open();
    } else if (is({Qt::CTRL | Qt::Key_W, Qt::CTRL | Qt::Key_Q})) {
        close();
    } else if (is({Qt::CTRL | Qt::Key_F})) {
        toggleFind(false);
    } else if (is({Qt::CTRL | Qt::Key_H})) {
        // In the files, hidden files; in the text, find and replace.
        if (m_focus == Focus::Files)
            m_files->setShowHidden(!m_files->showHidden());
        else
            toggleFind(true);
    } else if (is({Qt::Key_F3})) {
        findNext(false);
    } else if (is({Qt::SHIFT | Qt::Key_F3})) {
        findNext(true);
    } else if (is({Qt::CTRL | Qt::Key_G})) {
        askLine();
    } else if (is({Qt::CTRL | Qt::Key_Slash})) {
        if (m_document->editable())
            m_editing->toggleComment(m_text.cursor().selectionStart(), m_text.cursor().selectionEnd());
        m_text.showCursor();
    } else if (is({Qt::ALT | Qt::Key_Z})) {
        toggleWrap();
    } else if (is({Qt::CTRL | Qt::Key_B, Qt::Key_F9})) {
        if (m_filesShown)
            hideFiles();
        else
            showFiles(true);
    } else if (is({Qt::CTRL | Qt::Key_Tab, Qt::Key_F6})) {
        if (!m_filesShown)
            return true;
        if (m_focus == Focus::Files)
            focusText();
        else
            focusFiles();
    } else if (is({Qt::CTRL | Qt::Key_N})) {
        if (m_filesShown)
            askName(false);
        else
            newFile();
    } else if (is({Qt::CTRL | Qt::SHIFT | Qt::Key_N, Qt::Key_F7})) {
        if (!m_filesShown)
            showFiles(false);
        askName(true);
    } else if (is({Qt::Key_F1, Qt::CTRL | Qt::Key_Question})) {
        m_helpShown = !m_helpShown;
        m_helpTop = 0;
    } else {
        return false;
    }
    return true;
}

// While the shortcuts show, the keys scroll them and type nothing behind them.
bool Tui::helpKey(const TerminalEvent &key) {
    if (!m_helpShown)
        return false;
    const int page = qMax(1, m_helpView - 1);
    switch (key.key) {
    case Qt::Key_Escape: m_helpShown = false; break;
    case Qt::Key_Down: ++m_helpTop; break;
    case Qt::Key_Up: --m_helpTop; break;
    case Qt::Key_PageDown: m_helpTop += page; break;
    case Qt::Key_PageUp: m_helpTop -= page; break;
    case Qt::Key_Home: m_helpTop = 0; break;
    case Qt::Key_End: m_helpTop = m_helpRows; break;
    }
    m_helpTop = qBound(0, m_helpTop, qMax(0, m_helpRows - m_helpView));
    return true;
}

bool Tui::bannerKey(const TerminalEvent &key) {
    if (key.modifiers != Qt::AltModifier)
        return false;
    const Banner shown = banner();
    for (const Button &button : shown.buttons)
        if (button.letter == key.key) {
            button.chosen();
            return true;
        }
    return false;
}

bool Tui::clipboardKey(const TerminalEvent &key) {
    QTextCursor *at = typing();
    if (key.is(QKeySequence::Paste)) {
        paste();
        return true;
    }
    const bool cut = key.is(QKeySequence::Cut);
    if (!cut && !key.is(QKeySequence::Copy))
        return false;
    // A file that can't be changed can still be copied from.
    if (!at && !cut && m_dialogs.empty() && m_focus == Focus::Text)
        at = &m_text.cursor();
    if (at)
        copy(*at, cut);
    return true;
}

// Keys the editor handles itself, from EditorView.qml, then the text's own.
void Tui::textKey(const TerminalEvent &key) {
    QTextCursor &cursor = m_text.cursor();
    const bool plain = !(key.modifiers & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier));
    const int start = cursor.selectionStart(), end = cursor.selectionEnd();
    if (key.key == Qt::Key_Escape) {
        if (m_findShown)
            hideFind();
        else if (m_document->problem() != "None")
            m_document->dismissProblem();
        else
            m_error.clear();
    } else if (!m_document->editable() || !plain) {
        m_text.key(key, m_document->editable());
    } else if (key.key == Qt::Key_Return) {
        cursor.setPosition(m_editing->newline(start, end));
        m_text.showCursor();
    } else if (key.key == Qt::Key_Tab) {
        // Across lines Tab indents them; within one it types the indentation
        // over any selection, like any other key.
        if (m_editing->lineOf(start) != m_editing->lineOf(end))
            m_editing->indent(start, end);
        else
            cursor.setPosition(m_editing->replace(start, end, m_document->indentUnit()));
        m_text.showCursor();
    } else if (key.key == Qt::Key_Backtab) {
        m_editing->outdent(start, end);
        m_text.showCursor();
    } else {
        m_text.key(key, true);
    }
}

void Tui::filesKey(const TerminalEvent &key) {
    const int count = m_files->rowCount(), row = m_row;
    const QString path = m_files->pathAt(row);
    const int page = qMax(1, m_size.height() - 2);
    switch (key.key) {
    case Qt::Key_Down:
        if (row + 1 < count)
            moveInFiles(row + 1);
        return;
    case Qt::Key_Up:
        if (row > 0)
            moveInFiles(row - 1);
        return;
    case Qt::Key_Right:
        // Opens a folder, then steps into it.
        if (m_files->isFolder(row) && !m_files->isExpanded(row))
            m_files->expand(row);
        else if (m_files->isExpanded(row) && row + 1 < count)
            moveInFiles(row + 1);
        return;
    case Qt::Key_Left:
        // Folds a folder, then steps out to the one it's in.
        if (m_files->isExpanded(row))
            m_files->collapse(row);
        else if (m_files->parentOf(row) >= 0)
            moveInFiles(m_files->parentOf(row));
        return;
    case Qt::Key_Menu:
    case Qt::Key_Return:
        if (key.key == Qt::Key_Menu || (key.modifiers & Qt::AltModifier))
            fileMenu(path, QPoint(3, row + 2 - m_filesTop), true);
        else
            activate(path);
        return;
    case Qt::Key_F2:
        if (row >= 0)
            askName(m_files->isFolder(row), path);
        return;
    case Qt::Key_Delete:
        if (row >= 0)
            askDelete(path);
        return;
    case Qt::Key_Home:
    case Qt::Key_End:
        if (count > 0)
            moveInFiles(key.key == Qt::Key_Home ? 0 : count - 1);
        return;
    case Qt::Key_PageUp:
    case Qt::Key_PageDown:
        if (count > 0)
            moveInFiles(qBound(0, row + (key.key == Qt::Key_PageUp ? -page : page), count - 1));
        return;
    case Qt::Key_Escape:
        focusText();
        return;
    }
    if (!key.text.isEmpty() && !key.text.at(0).isSpace())
        jumpTo(key.text);
}

// Enter steps forward through matches in the find field, and replaces one and
// steps on in the replace field, with Shift backward in both; Ctrl+Enter
// replaces all from either. Alt+Enter too, where a terminal can't tell.
void Tui::findKey(const TerminalEvent &key) {
    if (key.key == Qt::Key_Escape) {
        hideFind();
    } else if (key.key == Qt::Key_Return) {
        const bool backward = key.modifiers & Qt::ShiftModifier;
        if (m_replacing && (key.modifiers & (Qt::ControlModifier | Qt::AltModifier)))
            replaceAll();
        else if (m_focus == Focus::Replace)
            replaceOne(backward);
        else
            findNext(backward);
    } else if (key.key == Qt::Key_Tab || key.key == Qt::Key_Backtab) {
        if (m_replacing)
            m_focus = m_focus == Focus::Find ? Focus::Replace : Focus::Find;
    } else if (m_focus == Focus::Replace) {
        if (m_document->editable())
            m_replace.key(key);
    } else {
        const QString before = m_find.text();
        m_find.key(key);
        if (m_find.text() != before)
            findTyped();
    }
}

void Tui::menuKey(const TerminalEvent &key) {
    const int count = int(m_menu->choices.size());
    const auto step = [&](int from, int by) {
        for (int i = 0, at = from; i < count; ++i) {
            at = (at + by + count) % count;
            if (m_menu->choices.at(at).enabled)
                return at;
        }
        return from;
    };
    switch (key.key) {
    case Qt::Key_Down: m_menu->current = step(m_menu->current, 1); break;
    case Qt::Key_Up: m_menu->current = step(qMax(0, m_menu->current), -1); break;
    case Qt::Key_Home: m_menu->current = step(-1, 1); break;
    case Qt::Key_End: m_menu->current = step(0, -1); break;
    case Qt::Key_Return:
    case Qt::Key_Space: choose(m_menu->current); break;
    case Qt::Key_Escape: m_menu.reset(); break;
    }
}

void Tui::dialogKey(const TerminalEvent &key) {
    Dialog &dialog = *m_dialogs.back();
    const int count = int(dialog.buttons.size()), first = dialog.field ? -1 : 0;
    const auto press = [&](int button) {
        const auto chosen = dialog.buttons.at(button).chosen;
        chosen();
    };
    if (key.key == Qt::Key_Escape) {
        cancelDialog();
        return;
    }
    // A letter picks, with or without Alt, where there's nothing to type.
    if (!dialog.field && !(key.modifiers & Qt::ControlModifier)) {
        for (int i = 0; i < count; ++i)
            if (dialog.buttons.at(i).letter && dialog.buttons.at(i).letter == key.key) {
                press(i);
                return;
            }
    }
    if (dialog.folder && dialog.focus < 0 && chooserKey(dialog, key))
        return;
    const bool back = key.key == Qt::Key_Backtab || key.is(Qt::Key_Left);
    if (key.key == Qt::Key_Tab || key.key == Qt::Key_Backtab
        || (dialog.focus >= 0 && (key.is(Qt::Key_Left) || key.is(Qt::Key_Right)))) {
        // Around the buttons, and the field with them.
        const int stops = count - first;
        if (stops > 0)
            dialog.focus = first + (dialog.focus - first + (back ? stops - 1 : 1)) % stops;
    } else if (dialog.focus >= 0) {
        if (key.key == Qt::Key_Return || key.key == Qt::Key_Space)
            press(dialog.focus);
    } else if (key.key == Qt::Key_Return) {
        const auto entered = dialog.entered;
        entered();
    } else if (!clipboardKey(key)) {
        if (dialog.accepts && !key.text.isEmpty() && !dialog.accepts(key.text))
            return;
        const QString before = dialog.field->text();
        dialog.field->key(key);
        if (dialog.field->text() != before)
            edited();
    }
}

// The mouse.

const Spot *Tui::spotAt(const QPoint &at, bool (*wants)(const Spot &)) const {
    for (auto spot = m_spots.crbegin(); spot != m_spots.crend(); ++spot)
        if (spot->area.contains(at) && wants(*spot))
            return &*spot;
    return nullptr;
}

QString Tui::nameAt(const QPoint &at) const {
    const Spot *spot = spotAt(at, [](const Spot &spot) { return !spot.name.isEmpty(); });
    return spot ? spot->name : QString();
}

void Tui::mouse(const TerminalEvent &event) {
    m_pointer = event.at;
    // Let go outside the terminal, some never say so: the next press does.
    if (event.kind == TerminalEvent::Press) {
        m_held.reset();
        m_dragged.clear();
    }
    // Held down, everything goes to where it was pressed.
    if (m_held && event.kind != TerminalEvent::Wheel) {
        if (event.kind == TerminalEvent::Release && event.button == Qt::LeftButton) {
            const Spot held = *std::exchange(m_held, std::nullopt);
            if (held.drag)
                held.drag(event);
            if (held.click && held.area.contains(event.at))
                held.click();
        } else if (event.kind == TerminalEvent::Move && m_held->drag) {
            const auto drag = m_held->drag;
            drag(event);
        }
    } else if (event.kind == TerminalEvent::Wheel) {
        if (const Spot *spot = spotAt(event.at, [](const Spot &spot) { return bool(spot.wheel); })) {
            const auto wheel = spot->wheel;
            wheel(event.steps * 3);
        }
    } else if (event.kind == TerminalEvent::Press && event.button == Qt::RightButton) {
        if (const Spot *spot = spotAt(event.at, [](const Spot &spot) { return bool(spot.menu); })) {
            const auto menu = spot->menu;
            menu(event.at);
        }
    } else if (event.kind == TerminalEvent::Press && event.button == Qt::LeftButton) {
        const bool again = m_sincePress.isValid() && event.at == m_pressAt
                        && m_sincePress.elapsed() < QGuiApplication::styleHints()->mouseDoubleClickInterval();
        m_clicks = again ? m_clicks % 3 + 1 : 1;
        m_sincePress.start();
        m_pressAt = event.at;
        if (const Spot *spot = spotAt(event.at, [](const Spot &spot) { return spot.click || spot.press; })) {
            m_held = *spot;
            if (const auto press = spot->press) {
                TerminalEvent counted = event;
                counted.number = m_clicks;
                press(counted);
            }
        }
    }
    m_hovered = nameAt(m_pointer);
    if (m_menu && m_hovered.startsWith("choice:"))
        m_menu->current = m_hovered.mid(7).toInt();
}
