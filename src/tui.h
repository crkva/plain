#pragma once

#include "canvas.h"
#include "filetree.h"
#include "terminalinput.h"
#include "textfield.h"
#include "textpane.h"

#include <QElapsedTimer>
#include <QHash>
#include <QTextDocument>
#include <QTimer>
#include <memory>
#include <vector>

class Document;
class Editing;
class QSettings;
class Theme;

// Plain in a terminal: Main.qml, and the components in it, drawn in cells and
// driven by what the terminal sends. The same Document, Editing, FileTree and
// Theme are behind it, so a file is treated with the same care, and it looks
// and answers to the keys and the mouse as the window does. What a terminal
// hasn't got, it does for itself: the open and save dialogs, a clipboard, and
// asking what colors are on screen.
class Tui : public QObject {
    Q_OBJECT

public:
    Tui(Theme *theme, Document *document, Editing *editing, FileTree *files, QObject *parent = nullptr);

    // What the terminal sends for Backspace.
    void setErase(char erase) { m_input.setErase(erase); }
    // Opens on a file, at a line, or on a folder with its files shown.
    void start(const QString &path, const QString &folder, int line);
    // Whether the terminal still owes an answer.
    bool answering() const { return !m_questions.isEmpty(); }
    // What's on screen, drawn up to date.
    const Cells &screen();

public slots:
    void resize(const QSize &size);
    void input(const QByteArray &bytes);
    // Something it shows changed.
    void refresh();

signals:
    // For the terminal.
    void output(const QByteArray &bytes);
    void closed();

private:
    enum class Focus { Text, Files, Find, Replace };
    enum class Question { Colors, Clipboard };

    struct Button {
        QString label;  // with its letter underlined: "<u>S</u>ave"
        std::function<void()> chosen;
        int letter = 0;
    };
    // Any of the window's dialogs. The last button is the primary one.
    struct Dialog {
        QString title;
        QString message;
        QString note;  // dimmer: where a new file goes
        QString error;
        std::unique_ptr<TextField> field;
        QString placeholder, hint;
        std::function<bool(const QString &)> accepts;  // what may be typed
        std::function<void()> edited, entered, cancelled;
        QVector<Button> buttons;
        int focus = -1;  // the button with the keys, or the field
        int width = 61;
        // The open and save dialogs: the files where the field's path is.
        std::unique_ptr<FileTree> folder;
        QString base;  // where a name typed without a folder goes
        QVector<int> rows;  // the tree's that show, and -1 for the folder above
        int row = -1;       // the one with the keys, among those
        int top = 0;
        bool saving = false;
        bool listing = false;
    };
    struct Choice {
        QString text, shortcut;
        std::function<void()> chosen;
        bool enabled = true;
        bool apart = false;  // from those above it
    };
    struct Menu {
        QPoint at;
        QVector<Choice> choices;
        int current = -1;
        int width = 25;
    };
    struct Paste {
        QTextCursor at;
        int revision;      // of the text it was asked for in
        bool late = false; // nothing came for it, though it still may
    };
    struct Banner {
        QString message;
        QVector<Button> buttons;
        bool warning = true;
    };

    // Main.qml
    void focusText();
    void goToLine(int line);
    void save();
    void afterSave(bool saved);
    void saveAs();
    void open();
    void openPath(const QString &path);
    void openNow(const QString &path);
    void newFile();
    void close();
    void request(const QString &question, const std::function<void()> &then);
    void showFiles(bool withKeys);
    void hideFiles();
    void toggleWrap();
    void askLine();
    static QString folderOf(const QString &path);
    static QString displayPath(const QString &path);
    // A path as typed, with ~ for the home folder.
    static QString typedPath(const QString &path, const QString &from);

    // Sidebar.qml
    int filesWidth() const;
    void focusFiles();
    void moveInFiles(int row);
    void reveal(const QString &path);
    void activate(const QString &path);
    void duplicate(const QString &path);
    void moveInto(const QString &path, const QString &folder);
    void jumpTo(const QString &text);
    void askName(bool folder, const QString &renaming = {});
    void askDelete(const QString &path);
    void fileMenu(const QString &path, const QPoint &at, bool fromKeys);
    void dragFile(const QString &path, const TerminalEvent &event);
    QString dropFolderAt(const QPoint &at) const;

    // FindBar.qml
    void showFind(bool replace);
    void toggleFind(bool replace);
    void hideFind();
    void recount();
    void findTyped();
    void findNext(bool backward);
    void showMatch(int from, bool backward);
    void replaceOne(bool backward);
    void replaceAll();

    // The desktop's file chooser.
    void chooseFile(bool saving);
    void listFolder(Dialog &dialog);
    void chooseRow(int row);
    bool chooserKey(Dialog &dialog, const TerminalEvent &key);
    void showRow(Dialog &dialog);
    int listHeight() const;
    void saveTyped();

    Dialog &ask(std::unique_ptr<Dialog> dialog);
    void dismiss();
    void cancelDialog();
    void textMenu(const QPoint &at);
    void choose(int choice);
    Banner banner();
    void copySudoedit();

    void toClipboard(const QString &text);
    void copy(QTextCursor &cursor, bool cut);
    void paste();
    void insert(QTextCursor at, QString text);
    void insert(const Paste &paste, const QString &text);
    // The text with the keys, or nothing.
    QTextCursor *typing();

    void take(const QList<TerminalEvent> &events);
    void handle(const TerminalEvent &event);
    void key(const TerminalEvent &key);
    bool shortcut(const TerminalEvent &key);
    bool clipboardKey(const TerminalEvent &key);
    void textKey(const TerminalEvent &key);
    void filesKey(const TerminalEvent &key);
    void findKey(const TerminalEvent &key);
    void menuKey(const TerminalEvent &key);
    void dialogKey(const TerminalEvent &key);
    bool helpKey(const TerminalEvent &key);
    bool bannerKey(const TerminalEvent &key);
    void mouse(const TerminalEvent &event);
    const Spot *spotAt(const QPoint &at, bool (*wants)(const Spot &)) const;
    QString nameAt(const QPoint &at) const;

    // The cursor of the field with the keys was typed at: what goes with it.
    void edited();
    static QSettings settings();

    // tuipaint.cpp: where everything goes, and drawing it.
    void arrange();
    void paint();
    Canvas draw();
    void drawFiles(Canvas &canvas);
    void drawFile(Canvas &canvas, const QRect &area, const FileTree &tree, int index, bool open, double strength = 1);
    void drawBanner(Canvas &canvas);
    void drawError(Canvas &canvas);
    void drawFind(Canvas &canvas);
    void drawFooter(Canvas &canvas);
    void drawHelp(Canvas &canvas);
    void drawMenu(Canvas &canvas);
    void drawDialog(Canvas &canvas, Dialog &dialog);
    void drawFolder(Canvas &canvas, const QRect &area, Dialog &dialog);
    QVector<QPair<QString, QString>> shortcuts() const;
    // How the banner's words and buttons share its rows.
    struct BannerRows {
        QStringList message;
        QVector<QVector<int>> buttons;  // by row, their numbers
        bool beside = true;             // the message, or else under it
        int pad = 1;
    };
    BannerRows bannerRows(const Banner &banner, int width) const;

    // What the terminal is asked, and told outside of the cells.
    void query(Question question);
    void answered();
    Shades shades() const;
    QByteArray dress();

    Theme *m_theme;
    Document *m_document;
    Editing *m_editing;
    FileTree *m_files;
    QTextDocument m_textDocument;
    TextPane m_text;

    Focus m_focus = Focus::Text;
    QString m_error;  // why something didn't happen, until it's dismissed
    bool m_openedFolder = false;
    int m_reloadLine = 1;
    std::function<void()> m_afterSave;

    bool m_filesShown = false;
    int m_filesWidth = 30;
    int m_filesTop = 0;
    int m_row = -1;
    QString m_rowPath;    // kept by path across a refresh from disk
    QString m_shownPath;  // the file last revealed in them
    QString m_typed;      // letters typed in them, to jump by
    QTimer m_typingPause;
    QString m_dragged;    // the file being dragged, once it has moved
    QPoint m_dragFrom;

    bool m_findShown = false;
    bool m_replacing = false;
    bool m_caseSensitive = false;
    QString m_replaced;
    int m_matches = 0;
    TextField m_find, m_replace;
    QTimer m_recount;

    bool m_helpShown = false;
    int m_helpTop = 0;
    int m_helpRows = 0;  // how far it goes, and how much of it shows
    int m_helpView = 0;
    std::optional<Menu> m_menu;
    std::vector<std::unique_ptr<Dialog>> m_dialogs;

    // What was last cut or copied here, and where the pastes go that the
    // terminal is still being asked for.
    QString m_copied;
    QList<Paste> m_pastes;
    bool m_pasteAnswered = false;

    TerminalInput m_input;
    QTimer m_patience;
    QVector<Spot> m_spots;
    std::optional<Spot> m_held;
    QPoint m_pointer{-1, -1};
    QString m_hovered;
    QElapsedTimer m_sincePress;
    QPoint m_pressAt;
    int m_clicks = 0;

    // Nothing is drawn until the terminal has said what its colors are, or
    // didn't in time.
    bool m_ready = false;
    QTimer m_waiting;
    QTimer m_painter;
    QSize m_size{80, 24};
    QRect m_filesArea, m_bannerArea, m_errorArea, m_findArea, m_footerArea;
    Cells m_shown;
    QByteArrayList m_dressed;  // the title, cursor and pointer it was given
    QByteArray m_caret;

    const bool m_console;
    const bool m_remote;
    QVector<Question> m_questions;
    QHash<int, QRgb> m_answers, m_told;
    std::optional<QRgb> m_page;   // the terminal's own background
    bool m_modern = false;        // it says who it is, so it knows 24-bit color
    bool m_everyKey = false;      // it tells Ctrl+Shift+S from Ctrl+S
    bool m_tmux = false;          // it keeps Ctrl+B for itself
    Shades m_shades;
};
