// Plain in a terminal: driven by the bytes a terminal sends, and read back
// from the ones it's sent.

#include <QDir>
#include <QFile>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QStyleHints>
#include <QTemporaryDir>
#include <QTextLayout>
#include <QtTest>

#include <pty.h>
#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#include <utmp.h>

#include "cells.h"
#include "document.h"
#include "editing.h"
#include "filetree.h"
#include "terminalinput.h"
#include "theme.h"
#include "tui.h"

namespace {

QByteArray read(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray("<unreadable>");
}

void write(const QString &path, const QByteArray &bytes) {
    QFile file(path);
    QVERIFY2(file.open(QIODevice::WriteOnly), qPrintable(path));
    file.write(bytes);
}

const QByteArray Up("\x1b[A"), Down("\x1b[B"), Right("\x1b[C"), Left("\x1b[D"), Home("\x1b[H"), End("\x1b[F");
const QByteArray PageUp("\x1b[5~"), PageDown("\x1b[6~"), Delete("\x1b[3~"), Backspace("\x7f"), Enter("\r"), Escape("\x1b[27u");
const QByteArray F1("\x1b[P"), F2("\x1b[Q"), ShiftTab("\x1b[Z"), CtrlTab("\x1b[9;5u"), CtrlHome("\x1b[1;5H"), CtrlEnd("\x1b[1;5F");
const QByteArray CtrlShiftS("\x1b[115;6u"), CtrlShiftN("\x1b[110;6u"), AltEnter("\x1b[13;3u"), CtrlEnter("\x1b[13;5u");

QByteArray ctrl(char letter) { return QByteArray(1, char(letter & 0x1F)); }
QByteArray alt(char letter) { return QByteArray("\x1b") + letter; }
QByteArray shift(const QByteArray &arrow) { return "\x1b[1;2" + arrow.last(1); }

// A terminal, as far as Plain uses one: it shows what it's sent, and hands
// back what it was asked to keep.
class FakeTerminal {
public:
    struct Cell {
        QString text = " ";
        QByteArray ink = "39", paper = "49";
        bool bold = false, italic = false, underline = false;
    };

    explicit FakeTerminal(const QSize &size) { resize(size); }

    void resize(const QSize &size) {
        m_size = size;
        m_cells.fill({}, size.width() * size.height());
    }
    const Cell &at(int x, int y) const { return m_cells.at(y * m_size.width() + x); }
    QString row(int y) const {
        QString text;
        for (int x = 0; x < m_size.width(); ++x)
            text += at(x, y).text;
        return text;
    }
    // Where a text is on screen, or -1, -1.
    QPoint find(const QString &text, int from = 0) const {
        for (int y = from; y < m_size.height(); ++y)
            if (const qsizetype x = row(y).indexOf(text); x >= 0)
                return {int(x), y};
        return {-1, -1};
    }
    bool shows(const QString &text) const { return find(text).y() >= 0; }
    QString dump() const {
        QStringList rows;
        for (int y = 0; y < m_size.height(); ++y)
            rows << row(y);
        return "\n" + rows.join('\n');
    }

    void write(const QByteArray &bytes) {
        const QString text = QString::fromUtf8(bytes);
        for (qsizetype i = 0; i < text.size();) {
            if (text.at(i) == u'\x1b' && i + 1 < text.size() && text.at(i + 1) == '[') {
                qsizetype end = i + 2;
                while (end < text.size() && (text.at(end) < '@' || text.at(end) > '~'))
                    ++end;
                control(text.mid(i + 2, end - i - 2), text.at(end));
                i = end + 1;
            } else if (text.at(i) == u'\x1b' && text.at(i + 1) == ']') {
                const qsizetype end = text.indexOf(QStringLiteral("\x1b\\"), i);
                command(text.mid(i + 2, end - i - 2));
                i = end + 2;
            } else {
                // Nothing in a file may reach the terminal as a command.
                QVERIFY2(text.at(i).category() != QChar::Other_Control, qPrintable("raw control in: " + text.mid(i, 20)));
                const qsizetype length = text.at(i).isHighSurrogate() ? 2 : 1;
                put(text.mid(i, length));
                i += length;
            }
        }
    }

    QPoint cursor;
    bool cursorShown = true;
    QString title, clipboard, pointer;
    int questions = 0;  // that end in the one every terminal answers

private:
    void put(const QString &character) {
        const int width = Cells::width("x" + character) - 1;
        if (width == 0) {
            m_cells[cursor.y() * m_size.width() + qMax(0, cursor.x() - 1)].text += character;
            return;
        }
        QVERIFY2(cursor.x() + width <= m_size.width(), qPrintable("past the edge: " + character));
        Cell cell = m_style;
        cell.text = character;
        m_cells[cursor.y() * m_size.width() + cursor.x()] = cell;
        if (width == 2) {
            cell.text.clear();
            m_cells[cursor.y() * m_size.width() + cursor.x() + 1] = cell;
        }
        cursor.rx() += width;
    }

    void control(const QString &parameters, QChar final) {
        const QStringList numbers = parameters.split(';');
        if (final == 'H') {
            cursor = {numbers.value(1).toInt() - 1, numbers.value(0).toInt() - 1};
        } else if (final == 'J') {
            m_cells.fill({}, m_cells.size());
        } else if (final == 'm') {
            for (qsizetype i = 0; i < numbers.size(); ++i) {
                const int code = numbers.at(i).toInt();
                if (code == 0) {
                    m_style = {};
                } else if (code == 1) {
                    m_style.bold = true;
                } else if (code == 3) {
                    m_style.italic = true;
                } else if (code == 4) {
                    m_style.underline = true;
                } else if (code == 38 || code == 48) {
                    const int length = numbers.value(i + 1) == "2" ? 5 : 3;
                    (code == 38 ? m_style.ink : m_style.paper) = numbers.mid(i, length).join(';').toLatin1();
                    i += length - 1;
                } else if ((code >= 40 && code <= 49) || code >= 100) {
                    m_style.paper = QByteArray::number(code);
                } else {
                    m_style.ink = QByteArray::number(code);
                }
            }
        } else if (final == 'c') {
            ++questions;
        } else if (parameters == "?25" ) {
            cursorShown = final == 'h';
        }
    }

    void command(const QString &text) {
        if (text.startsWith("2;"))
            title = text.mid(2);
        else if (text.startsWith("22;"))
            pointer = text.mid(3);
        else if (text.startsWith("52;c;") && text != "52;c;?")
            clipboard = QString::fromUtf8(QByteArray::fromBase64(text.mid(5).toLatin1()));
    }

    QSize m_size;
    QVector<Cell> m_cells;
    Cell m_style;
};

// Plain with a home of its own, on a terminal of a size.
class Plain {
public:
    explicit Plain(const QString &file = {}, const QByteArray &text = {}, const QSize &size = {80, 24})
        : terminal(size), theme(home.filePath("theme")), tui(&theme, themed(&document, &theme), &editing, &files) {
        QObject::connect(&tui, &Tui::output, &tui, [this](const QByteArray &bytes) {
            sent += bytes;
            terminal.write(bytes);
        });
        QObject::connect(&tui, &Tui::closed, &tui, [this] { closed = true; });
        tui.resize(size);
        if (!file.isEmpty()) {
            path = home.filePath(file);
            QDir().mkpath(QFileInfo(path).path());
            write(path, text);
        }
    }

    // Its colors are set up as the text is handed over.
    static Document *themed(Document *document, Theme *theme) {
        document->setTheme(theme);
        return document;
    }

    // The home folder, and a clean environment, before anything reads them.
    struct Home : QTemporaryDir {
        Home() {
            qputenv("HOME", path().toUtf8());
            for (const char *name : {"XDG_CONFIG_HOME", "XDG_DATA_HOME", "COLORTERM", "SSH_CONNECTION", "SSH_TTY", "OMARCHY_UI_COLORS",
                                     "HYPRLAND_INSTANCE_SIGNATURE"})
                qunsetenv(name);
            qputenv("TERM", "xterm-256color");
        }
    };

    Plain &start(int line = 0) {
        tui.start(path, {}, line);
        show();
        return *this;
    }
    Plain &startOn(const QString &folder) {
        tui.start({}, home.filePath(folder), 0);
        show();
        return *this;
    }
    // Each is a key, or some text, on its own.
    Plain &send(const QByteArrayList &keys) {
        for (const QByteArray &key : keys) {
            tui.input(key);
            show();
        }
        return *this;
    }
    Plain &send(const QByteArray &key) { return send(QByteArrayList{key}); }
    void show() { tui.screen(); }

    void mouse(int code, const QPoint &at, char final = 'M') {
        send("\x1b[<" + QByteArray::number(code) + ';' + QByteArray::number(at.x() + 1) + ';' + QByteArray::number(at.y() + 1) + final);
    }
    void press(const QPoint &at) { mouse(0, at); }
    void drag(const QPoint &at) { mouse(32, at); }
    void release(const QPoint &at) { mouse(0, at, 'm'); }
    void hover(const QPoint &at) { mouse(35, at); }
    void click(const QPoint &at) {
        press(at);
        release(at);
    }
    void click(const QString &text) {
        const QPoint at = terminal.find(text);
        QVERIFY2(at.y() >= 0, qPrintable("no " + text + " in:" + terminal.dump()));
        click(at + QPoint(1, 0));
    }

    QString text() const { return document.textDocument()->toPlainText(); }
    QByteArray saved() const { return read(path); }
    int row(const QString &text) const { return terminal.find(text).y(); }

    Home home;
    QString path;
    FakeTerminal terminal;
    Theme theme;
    Document document;
    Editing editing{&document};
    FileTree files;
    Tui tui;
    QByteArray sent;
    bool closed = false;
};

QString sourceFolder() { return QFileInfo(QFINDTESTDATA("../src/main.cpp")).absolutePath(); }

// The texts a source file marks for translation.
QSet<QString> translated(const QStringList &files) {
    QSet<QString> texts;
    // Not a raw string, which moc would lose its way in.
    static const QRegularExpression call("\\b(?:qsTr|tr)\\(\\s*\"((?:\\\\.|[^\"\\\\])*)\"");
    for (const QString &file : files)
        for (auto it = call.globalMatch(QString::fromUtf8(read(sourceFolder() + "/" + file))); it.hasNext();)
            texts << it.next().captured(1);
    return texts;
}

} // namespace

class TuiTests : public QObject {
    Q_OBJECT

private slots:
    // The cells.

    void colorsMixOverTheCell()
    {
        Cells cells({3, 1}, QColor("#1a1b26"));
        cells.fill({0, 0, 2, 1}, tint(QColor("#a9b1d6"), .5));
        QCOMPARE(QColor(cells.at(0, 0).paper).name(), "#62667e");
        QCOMPARE(QColor(cells.at(2, 0).paper).name(), "#1a1b26");
        cells.text(0, 0, "a", QColor("#ffffff"));
        QCOMPARE(QColor(cells.at(0, 0).ink).name(), "#ffffff");
        // A shade takes the words along with what's under them.
        cells.shade(cells.rect(), tint(Qt::black, .5));
        QCOMPARE(QColor(cells.at(0, 0).ink).name(), "#7f7f7f");
        QCOMPARE(QColor(cells.at(2, 0).paper).name(), "#0d0d13");
    }

    void charactersTakeTheirCells()
    {
        QCOMPARE(Cells::width("plain"), 5);
        QCOMPARE(Cells::width(QStringLiteral("日本")), 4);
        QCOMPARE(Cells::width(QStringLiteral("e\u0301")), 1);          // an accent of its own
        QCOMPARE(Cells::width(QString::fromUcs4(U"\U0001F600")), 2);
        QCOMPARE(Cells::width(QString::fromUcs4(U"\U000F0256")), 1);   // a Nerd Font icon
        QCOMPARE(Cells::glyphs(QStringLiteral("e\u0301")).first().marks, QStringLiteral("\u0301"));
        // Tabs go on to the next stop.
        QCOMPARE(Cells::lineWidth("\t"), 4);
        QCOMPARE(Cells::lineWidth("ab\tc"), 5);
        QCOMPARE(Cells::lineWidth(QStringLiteral("日\tc")), 5);
    }

    // Written over half of a wide character, the other half goes too.
    void wideCharactersNeverHalfShow()
    {
        Cells cells({4, 1}, Qt::black);
        cells.text(0, 0, QStringLiteral("日本"), QColor(Qt::white));
        cells.text(1, 0, "x", QColor(Qt::white));
        QCOMPARE(cells.row(0), QStringLiteral(" x本"));
        cells.text(2, 0, "y", QColor(Qt::white));
        QCOMPARE(cells.row(0), " xy ");
        // One that doesn't fit at the edge isn't written at all.
        QCOMPARE(cells.text(3, 0, QStringLiteral("日"), QColor(Qt::white)), 2);
        QCOMPARE(cells.row(0), " xy ");
    }

    void controlCharactersBecomePictures()
    {
        Cells cells({12, 1}, Qt::black);
        cells.text(0, 0, QStringLiteral("a\x1b[31m\u009b\x7f\u202e."), QColor(Qt::white));
        QCOMPARE(cells.row(0).trimmed(), QStringLiteral("a␛[31m\uFFFD␡."));
    }

    void elidesToFit()
    {
        QCOMPARE(Cells::elided("plain", 5), "plain");
        QCOMPARE(Cells::elided("bindings.lua", 6), QStringLiteral("bindi…"));
        QCOMPARE(Cells::elided("~/.config/hypr", 9, Qt::ElideMiddle), QStringLiteral("~/.c…hypr"));
        QCOMPARE(Cells::elided(QStringLiteral("日本語"), 4), QStringLiteral("日…"));
        QCOMPARE(Cells::elided("plain", 0), "");
    }

    // Lines break where the window's do: the same characters, laid out by Qt
    // in a fixed-width font, break at the same places.
    void breaksLinesWhereTheWindowDoes()
    {
        QFont font("monospace");
        font.setStyleHint(QFont::TypeWriter);
        font.setPixelSize(20);
        const double cell = QFontMetricsF(font).horizontalAdvance('m');
        if (!qFuzzyCompare(QFontMetricsF(font).horizontalAdvance("mmmm.... iiii") / 13, cell))
            QSKIP("no fixed-width font");
        const QStringList lines{
            "o.bind(\"SUPER SHIFT, A\", \"ChatGPT\", \"exec\", \"omarchy-launch-webapp https://chatgpt.com\")",
            "one two  three   four     five", "averyveryverylongwordwithoutanyspacesinitatall and more", "a/b/c-d-e_f.g,h;i:j", "    indented by four and going on",
            "trailing spaces          ", "x"};
        for (const QString &line : lines)
            for (int width : {5, 11, 20, 33}) {
                QTextLayout layout(line, font);
                QTextOption option;
                option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
                layout.setTextOption(option);
                QVector<QPair<int, int>> expected;
                layout.beginLayout();
                for (QTextLine row = layout.createLine(); row.isValid(); row = layout.createLine()) {
                    row.setLineWidth(cell * width + .5);
                    expected << qMakePair(row.textStart(), row.textStart() + row.textLength());
                }
                layout.endLayout();
                const auto wrapped = Cells::wrap(line, width);
                QVERIFY2(wrapped == expected, qPrintable(QString("%1 in %2: %3 rows, not %4").arg(line).arg(width).arg(wrapped.size()).arg(expected.size())));
            }
    }

    void sendsOnlyWhatChanged()
    {
        Cells before({80, 24}, Qt::black), after({80, 24}, Qt::black);
        QVERIFY(after.changes(before, {}).isEmpty());
        after.text(10, 5, "x", QColor(Qt::white));
        const QByteArray bytes = after.changes(before, {});
        QVERIFY(bytes.startsWith("\x1b[6;11H"));
        QVERIFY(bytes.endsWith("x"));
        QVERIFY2(bytes.size() < 60, bytes.toHex(' '));
    }

    // Whatever changes to whatever, the terminal ends up showing it.
    void changesAddUpToTheScreen()
    {
        QRandomGenerator random(7);
        const QStringList texts{"plain", QStringLiteral("日本語"), QStringLiteral("e\u0301a"), QStringLiteral("─│"), " ", QString::fromUcs4(U"\U0001F600\U000F0256")};
        const QColor colors[] = {Qt::red, Qt::green, QColor("#1a1b26"), Qt::white};
        const QSize size(20, 6);
        FakeTerminal terminal(size);
        Shades shades;
        shades.page = QColor("#1a1b26").rgb();
        Cells shown;
        for (int round = 0; round < 300; ++round) {
            Cells cells = shown.size() == size ? shown : Cells(size, QColor("#1a1b26"));
            for (int i = 0; i < 4; ++i) {
                const QPoint at(random.bounded(20), random.bounded(6));
                if (random.bounded(3) == 0)
                    cells.clear({at, QSize(random.bounded(8), 2)}, colors[random.bounded(4)]);
                cells.text(at.x(), at.y(), texts.at(random.bounded(6)),
                           Ink(colors[random.bounded(4)], random.bounded(2), random.bounded(2), random.bounded(2)));
            }
            terminal.write(cells.changes(shown, shades));
            shown = cells;
            for (int y = 0; y < size.height(); ++y) {
                QCOMPARE(terminal.row(y), cells.row(y));
                for (int x = 0; x < size.width(); ++x) {
                    const Cells::Cell &cell = cells.at(x, y);
                    if (cell.width == 0)
                        continue;
                    const QColor paper(cell.paper), ink(cell.ink);
                    const QByteArray code = cell.paper == *shades.page ? QByteArray("49")
                        : "48;2;" + QByteArray::number(paper.red()) + ';' + QByteArray::number(paper.green()) + ';' + QByteArray::number(paper.blue());
                    QCOMPARE(terminal.at(x, y).paper, code);
                    if (cell.character == U' ' && !cell.underline)
                        continue;
                    QCOMPARE(terminal.at(x, y).ink, "38;2;" + QByteArray::number(ink.red()) + ';' + QByteArray::number(ink.green()) + ';' + QByteArray::number(ink.blue()));
                    QCOMPARE(terminal.at(x, y).bold, cell.bold);
                    QCOMPARE(terminal.at(x, y).italic, cell.italic);
                    QCOMPARE(terminal.at(x, y).underline, cell.underline);
                }
            }
        }
    }

    // What the terminal sends.

    void readsKeys_data()
    {
        QTest::addColumn<QByteArray>("bytes");
        QTest::addColumn<int>("key");
        QTest::addColumn<QString>("text");
        const int C = Qt::ControlModifier, S = Qt::ShiftModifier, A = Qt::AltModifier;
        QTest::newRow("letter") << QByteArray("a") << int(Qt::Key_A) << "a";
        QTest::newRow("capital") << QByteArray("A") << int(Qt::Key_A) << "A";
        QTest::newRow("é") << QByteArray("\xc3\xa9") << 0xC9 << QStringLiteral("é");
        QTest::newRow("emoji") << QByteArray("\xf0\x9f\x98\x80") << 0x1F600 << QString::fromUcs4(U"\U0001F600");
        QTest::newRow("Enter") << QByteArray("\r") << int(Qt::Key_Return) << "";
        QTest::newRow("Tab") << QByteArray("\t") << int(Qt::Key_Tab) << "";
        QTest::newRow("Shift+Tab") << QByteArray("\x1b[Z") << (S | Qt::Key_Backtab) << "";
        QTest::newRow("Shift+Tab, kitty") << QByteArray("\x1b[9;2u") << (S | Qt::Key_Backtab) << "";
        QTest::newRow("Backspace") << QByteArray("\x7f") << int(Qt::Key_Backspace) << "";
        QTest::newRow("Ctrl+Backspace, kitty") << QByteArray("\x1b[127;5u") << (C | Qt::Key_Backspace) << "";
        QTest::newRow("Escape, kitty") << QByteArray("\x1b[27u") << int(Qt::Key_Escape) << "";
        QTest::newRow("Ctrl+S") << QByteArray("\x13") << (C | Qt::Key_S) << "";
        QTest::newRow("Ctrl+H") << QByteArray("\x08") << (C | Qt::Key_H) << "";
        QTest::newRow("Ctrl+H, tmux") << QByteArray("\x1b[104;5u") << (C | Qt::Key_H) << "";
        QTest::newRow("Ctrl+/") << QByteArray("\x1f") << (C | Qt::Key_Slash) << "";
        QTest::newRow("Ctrl+/, kitty") << QByteArray("\x1b[47;5u") << (C | Qt::Key_Slash) << "";
        QTest::newRow("Ctrl+/ on a German keyboard") << QByteArray("\x1b[55:47;6u") << (C | Qt::Key_Slash) << "";
        QTest::newRow("Ctrl+?") << QByteArray("\x1b[47:63;6u") << (C | Qt::Key_Question) << "";
        QTest::newRow("Ctrl+?, xterm") << QByteArray("\x1b[27;6;63~") << (C | Qt::Key_Question) << "";
        QTest::newRow("Ctrl+S on a Russian keyboard") << QByteArray("\x1b[1099::115;5u") << (C | Qt::Key_S) << "";
        QTest::newRow("Ctrl+Shift+S, kitty") << QByteArray("\x1b[115;6u") << (C | S | Qt::Key_S) << "";
        QTest::newRow("Ctrl+Shift+S, kitty with its capital") << QByteArray("\x1b[115:83;6u") << (C | S | Qt::Key_S) << "";
        QTest::newRow("Ctrl+Shift+S, xterm") << QByteArray("\x1b[27;6;83~") << (C | S | Qt::Key_S) << "";
        QTest::newRow("Ctrl+S with Caps Lock") << QByteArray("\x1b[115;69u") << (C | Qt::Key_S) << "";
        QTest::newRow("Ctrl+Enter") << QByteArray("\x1b[13;5u") << (C | Qt::Key_Return) << "";
        QTest::newRow("Shift+Enter") << QByteArray("\x1b[13;2u") << (S | Qt::Key_Return) << "";
        QTest::newRow("Alt+Enter") << QByteArray("\x1b\r") << (A | Qt::Key_Return) << "";
        QTest::newRow("Alt+Z") << QByteArray("\x1bz") << (A | Qt::Key_Z) << "";
        QTest::newRow("Alt+Shift+Z") << QByteArray("\x1bZ") << (A | S | Qt::Key_Z) << "";
        QTest::newRow("Alt+Z, kitty") << QByteArray("\x1b[122;3u") << (A | Qt::Key_Z) << "";
        QTest::newRow("Ctrl+Tab") << QByteArray("\x1b[9;5u") << (C | Qt::Key_Tab) << "";
        QTest::newRow("Shift+Space") << QByteArray("\x1b[32;2u") << int(Qt::Key_Space) << " ";
        QTest::newRow("Up") << QByteArray("\x1b[A") << int(Qt::Key_Up) << "";
        QTest::newRow("Up, application mode") << QByteArray("\x1bOA") << int(Qt::Key_Up) << "";
        QTest::newRow("Up on the keypad") << QByteArray("\x1b[57419u") << int(Qt::Key_Up) << "";
        QTest::newRow("5 on the keypad") << QByteArray("\x1b[57404u") << int(Qt::Key_5) << "5";
        QTest::newRow("Enter on the keypad") << QByteArray("\x1b[57414u") << int(Qt::Key_Return) << "";
        QTest::newRow("Ctrl+Shift+Left") << QByteArray("\x1b[1;6D") << (C | S | Qt::Key_Left) << "";
        QTest::newRow("Home, console") << QByteArray("\x1b[1~") << int(Qt::Key_Home) << "";
        QTest::newRow("Delete") << QByteArray("\x1b[3~") << int(Qt::Key_Delete) << "";
        QTest::newRow("Shift+Delete") << QByteArray("\x1b[3;2~") << (S | Qt::Key_Delete) << "";
        QTest::newRow("F1") << QByteArray("\x1bOP") << int(Qt::Key_F1) << "";
        QTest::newRow("F1, kitty") << QByteArray("\x1b[P") << int(Qt::Key_F1) << "";
        QTest::newRow("F1, console") << QByteArray("\x1b[[A") << int(Qt::Key_F1) << "";
        QTest::newRow("F3, kitty") << QByteArray("\x1b[13~") << int(Qt::Key_F3) << "";
        QTest::newRow("Shift+F3") << QByteArray("\x1b[1;2R") << (S | Qt::Key_F3) << "";
        QTest::newRow("Shift+F3, kitty") << QByteArray("\x1b[13;2~") << (S | Qt::Key_F3) << "";
        QTest::newRow("Shift+F3, console") << QByteArray("\x1b[28~") << (S | Qt::Key_F3) << "";
        QTest::newRow("F12") << QByteArray("\x1b[24~") << int(Qt::Key_F12) << "";
        QTest::newRow("Menu") << QByteArray("\x1b[57363u") << int(Qt::Key_Menu) << "";
    }

    void readsKeys()
    {
        QFETCH(QByteArray, bytes);
        QFETCH(int, key);
        QFETCH(QString, text);
        // In one piece, and a byte at a time, as over a slow connection.
        for (bool whole : {true, false}) {
            TerminalInput input;
            QList<TerminalEvent> events;
            if (whole)
                events = input.read(bytes);
            else
                for (char byte : bytes)
                    events += input.read(QByteArray(1, byte));
            events.removeIf([](const TerminalEvent &event) { return event.kind == TerminalEvent::ExtendedKeys; });
            QCOMPARE(events.size(), 1);
            QCOMPARE(int(events.first().kind), int(TerminalEvent::Key));
            QCOMPARE(QKeyCombination(events.first().modifiers, Qt::Key(events.first().key)).toCombined(), key);
            QCOMPARE(events.first().text, text);
            QCOMPARE(input.patience(), 0);
        }
    }

    void backspaceIsWhatTheTerminalSays()
    {
        TerminalInput input;
        input.setErase(8);
        QCOMPARE(input.read("\x08").first().key, int(Qt::Key_Backspace));
    }

    // Alone it's the key, but it takes a moment to know.
    void aLoneEscapeIsTheKey()
    {
        TerminalInput input;
        QVERIFY(input.read("\x1b").isEmpty());
        QVERIFY(input.patience() > 0 && input.patience() < 100);
        QCOMPARE(input.expire().first().key, int(Qt::Key_Escape));
        QCOMPARE(input.patience(), 0);
        // And with a [ that starts nothing, Alt+[.
        input.read("\x1b[");
        const TerminalEvent bracket = input.expire().value(0);
        QCOMPARE(bracket.key, int(Qt::Key_BracketLeft));
        QCOMPARE(bracket.modifiers, Qt::AltModifier);
    }

    void readsTheMouse()
    {
        TerminalInput input;
        const auto press = input.read("\x1b[<2;11;5M").first();
        QCOMPARE(int(press.kind), int(TerminalEvent::Press));
        QCOMPARE(press.button, Qt::RightButton);
        QCOMPARE(press.at, QPoint(10, 4));
        QCOMPARE(int(input.read("\x1b[<0;1;1m").first().kind), int(TerminalEvent::Release));
        QCOMPARE(int(input.read("\x1b[<35;200;100M").first().kind), int(TerminalEvent::Move));
        QCOMPARE(input.read("\x1b[<64;1;1M").first().steps, QPoint(0, -1));
        QCOMPARE(input.read("\x1b[<67;1;1M").first().steps, QPoint(1, 0));
        // As older terminals send it, in bytes that would be text elsewhere.
        const auto old = input.read(QByteArray("\x1b[M +%", 6));
        QCOMPARE(old.size(), 1);
        QCOMPARE(old.first().at, QPoint(10, 4));
        QVERIFY(input.read("\x1b[<128;1;1M").isEmpty());
    }

    void readsPastesWhole()
    {
        TerminalInput input;
        QVERIFY(input.read("\x1b[200~one\rtw").isEmpty());
        QVERIFY(input.read("o\x1b[31m\x1b[20").isEmpty());
        const auto events = input.read("1~x");
        QCOMPARE(events.size(), 2);
        QCOMPARE(int(events.first().kind), int(TerminalEvent::Paste));
        QCOMPARE(events.first().text, "one\rtwo\x1b[31m");
        QCOMPARE(events.last().text, "x");
    }

    void readsAnswers()
    {
        TerminalInput input;
        const auto events = input.read("\x1b]11;rgb:1a1a/1b1b/2626\x1b\\\x1b]4;4;rgb:7a/a2/f7\x07\x1b]10;#a9b1d6\x1b\\"
                                       "\x1b[?5u\x1bP>|foot(1.29.0)\x1b\\\x1b]52;c;aGk=\x1b\\\x1b[?997;1n\x1b[I\x1b[O\x1b[?62;4c");
        QCOMPARE(events.size(), 9);
        QCOMPARE(events.at(0).number, TerminalEvent::PageColor);
        QCOMPARE(QColor(events.at(0).color).name(), "#1a1b26");
        QCOMPARE(events.at(1).number, 4);
        QCOMPARE(QColor(events.at(1).color).name(), "#7aa2f7");
        QCOMPARE(QColor(events.at(2).color).name(), "#a9b1d6");
        QCOMPARE(int(events.at(3).kind), int(TerminalEvent::ExtendedKeys));
        QCOMPARE(events.at(4).text, "foot(1.29.0)");
        QCOMPARE(events.at(5).text, "hi");
        QCOMPARE(int(events.at(6).kind), int(TerminalEvent::Recolored));
        QCOMPARE(int(events.at(7).kind), int(TerminalEvent::Focused));
        QCOMPARE(int(events.at(8).kind), int(TerminalEvent::Answered));
    }

    // An answer that stalls halfway mustn't end up typed into the file.
    void aSlowAnswerIsNeverTyped()
    {
        TerminalInput input;
        QVERIFY(input.read("\x1b]52;c;aGVsbG8").isEmpty());
        QVERIFY(input.patience() >= 5000);
        QVERIFY(input.expire().isEmpty());
        // Nor what isn't text at all.
        QVERIFY(input.read("\x80\xbf").isEmpty());
    }

    // Looking like the terminal.

    void takesTheTerminalsColors()
    {
        const auto rgb = [](const char *name) { return QColor(name).rgb(); };
        QHash<int, QRgb> colors{{TerminalEvent::TextColor, rgb("#a9b1d6")}, {TerminalEvent::PageColor, rgb("#1a1b26")},
                                {1, rgb("#f7768e")}, {2, rgb("#9ece6a")}, {3, rgb("#e0af68")}, {4, rgb("#7aa2f7")},
                                {5, rgb("#ad8ee6")}, {6, rgb("#449dab")}, {15, rgb("#c0caf5")}};
        // What Tokyo Night's own file says for the ones a terminal doesn't have.
        const Theme::Palette dark = Theme::terminalPalette(colors);
        QVERIFY(!dark.light);
        QCOMPARE(dark.colors.value("dark_background").name(), "#13141c");
        QCOMPARE(dark.colors.value("orange").name(), "#eb927b");
        QCOMPARE(dark.colors.value("accent").name(), "#7aa2f7");
        QCOMPARE(dark.colors.value("cyan").name(), "#449dab");
        QCOMPARE(dark.colors.value("bright_foreground").name(), "#c0caf5");

        // On a light page, bright white isn't the bright text.
        colors[TerminalEvent::TextColor] = rgb("#4c4f69");
        colors[TerminalEvent::PageColor] = rgb("#eff1f5");
        colors[15] = rgb("#ffffff");
        const Theme::Palette light = Theme::terminalPalette(colors);
        QVERIFY(light.light);
        QCOMPARE(light.colors.value("dark_background").name(), "#e3e4e8");
        QCOMPARE(light.colors.value("bright_foreground").name(), "#4c4f69");

        // One that says nothing changes nothing.
        QVERIFY(Theme::terminalPalette({}).colors.isEmpty());
    }

    void overSshItLooksLikeTheTerminal()
    {
        const QByteArray answers = "\x1b]10;rgb:4c/4f/69\x1b\\\x1b]11;rgb:ef/f1/f5\x1b\\\x1b]4;4;rgb:1e/66/f5\x1b\\\x1b[?0u\x1b[?62c";
        for (bool remote : {true, false}) {
            Plain plain("a.toml", "a = 1\n");
            // This machine has a theme too, and it's another one.
            QDir().mkpath(plain.home.filePath("theme/theme"));
            write(plain.home.filePath("theme/theme/colors.toml"), "background = \"#1a1b26\"\nforeground = \"#a9b1d6\"\n");
            if (remote)
                qputenv("SSH_CONNECTION", "10.0.0.2 50000 10.0.0.1 22");
            Theme theme(plain.home.filePath("theme"));
            Document document;
            document.setTheme(&theme);
            Editing editing(&document);
            FileTree files;
            Tui tui(&theme, &document, &editing, &files);
            FakeTerminal terminal({80, 24});
            connect(&tui, &Tui::output, &tui, [&](const QByteArray &bytes) { terminal.write(bytes); });
            tui.start(plain.path, {}, 1);
            tui.input(answers);
            tui.screen();
            QCOMPARE(theme.background().name(), remote ? "#eff1f5" : "#1a1b26");
            // In the terminal's own colors the page is left to it, see-through
            // as it may be; in others it's painted. It knows 24-bit color,
            // which SSH says nothing about.
            QCOMPARE(terminal.at(0, 10).paper, remote ? "49" : "48;2;26;27;38");
            QCOMPARE(terminal.at(terminal.find("a = 1").x(), 1).ink, remote ? "38;2;30;102;245" : "38;2;122;162;247");
        }
        qunsetenv("SSH_CONNECTION");
    }

    void followsAThemeSwitch()
    {
        Plain plain("a.toml", "a = 1\n");
        plain.start();
        const QPoint key = plain.terminal.find("a = 1");
        const QByteArray before = plain.terminal.at(key.x(), key.y()).ink;
        QDir().mkpath(plain.home.filePath("theme/theme"));
        write(plain.home.filePath("theme/theme/colors.toml"), "background = \"#eff1f5\"\nforeground = \"#4c4f69\"\nblue = \"#1e66f5\"\n");
        QTRY_VERIFY_WITH_TIMEOUT((plain.show(), plain.terminal.at(key.x(), key.y()).ink == "38;5;27"), 3000);
        QVERIFY(before != "38;5;27");
        // The terminal hasn't said its page is that color too, so it's painted.
        QCOMPARE(plain.terminal.at(40, 10).paper, "48;5;255");
    }

    void makesDoWithFewerColors()
    {
        for (const QByteArray &colors : {QByteArray("256"), QByteArray("16")}) {
            Plain plain("a.toml", "a = 1 # b\n");
            qputenv("OMARCHY_UI_COLORS", colors);
            plain.start();
            plain.send({ctrl('b')});
            // The open file's row is all accent in sixteen, and still reads.
            if (colors == "16") {
                const QPoint name = plain.terminal.find("a.toml");
                QCOMPARE(plain.terminal.at(name.x(), name.y()).paper, "44");
                QCOMPARE(plain.terminal.at(name.x(), name.y()).ink, "30");
            }
            for (int y = 0; y < 24; ++y)
                for (int x = 0; x < 80; ++x) {
                    const FakeTerminal::Cell &cell = plain.terminal.at(x, y);
                    QVERIFY2(!cell.ink.contains(";2;") && !cell.paper.contains(";2;"), cell.ink + ' ' + cell.paper);
                    if (colors == "16")
                        QVERIFY2(!cell.ink.contains(';') && !cell.paper.contains(';'), cell.ink + ' ' + cell.paper);
                }
        }
        qunsetenv("OMARCHY_UI_COLORS");
    }

    // The text.

    void opensAtALineAndShowsIt()
    {
        QByteArray text;
        for (int i = 1; i <= 200; ++i)
            text += "line " + QByteArray::number(i) + "\n";
        Plain plain("a.txt", text);
        plain.start(120);
        QVERIFY(plain.terminal.shows("line 120 "));
        QVERIFY(plain.terminal.shows("120  line 120"));
        QCOMPARE(plain.terminal.cursor, plain.terminal.find("line 120"));
        QVERIFY(plain.terminal.cursorShown);
        QCOMPARE(plain.terminal.title, QStringLiteral("a.txt — Text Editor"));
        QVERIFY(plain.terminal.shows("~/a.txt"));
    }

    void typesAndSaves()
    {
        Plain plain("a.lua", "local a = {\n    1,\n}\n");
        plain.start(2).send({End, Enter, "2,", ctrl('s')});
        // A new line starts under the last one's indentation.
        QCOMPARE(plain.saved(), QByteArray("local a = {\n    1,\n    2,\n}\n"));
        plain.send({Down, "\t", "x"});
        QCOMPARE(plain.text(), "local a = {\n    1,\n    2,\n}    x\n");
        QVERIFY(plain.document.modified());
        QCOMPARE(plain.terminal.title, QStringLiteral("● a.lua — Text Editor"));
        // As one step each.
        plain.send({ctrl('z')});
        QCOMPARE(plain.text(), "local a = {\n    1,\n    2,\n}\n");
        QVERIFY(!plain.document.modified());
        plain.send({ctrl('y')});
        QCOMPARE(plain.text(), "local a = {\n    1,\n    2,\n}    x\n");
        plain.send({ctrl('z'), "\x1b[122;6u"});
        QCOMPARE(plain.text(), "local a = {\n    1,\n    2,\n}    x\n");
    }

    void movesByWhatsOnScreen()
    {
        // 72 columns of text in 80, so the first line takes two rows.
        const QByteArray first = QByteArray("word ").repeated(20) + "end";
        Plain plain("a.txt", first + "\nshort\n" + QByteArray(40, 'x') + "\n");
        plain.start();
        QCOMPARE(plain.terminal.row(1).mid(6).trimmed(), QString("word ").repeated(14).trimmed());
        QCOMPARE(plain.terminal.row(2).mid(6).trimmed(), QString("word ").repeated(6) + "end");
        QCOMPARE(plain.terminal.row(3).trimmed(), "2  short");
        const auto at = [&] { return plain.terminal.cursor - QPoint(6, 1); };
        plain.send(End);
        QCOMPARE(at(), QPoint(69, 0));
        plain.send(Down);
        QCOMPARE(at(), QPoint(33, 1));
        // The column is kept across a shorter line.
        plain.send(Down);
        QCOMPARE(at(), QPoint(5, 2));
        plain.send(Down);
        QCOMPARE(at(), QPoint(40, 3));
        plain.send({Up, Up, Up});
        QCOMPARE(at(), QPoint(69, 0));
        plain.send({Down, Home});
        QCOMPARE(at(), QPoint(0, 1));
        plain.send({Left});
        QCOMPARE(at(), QPoint(69, 0));
        plain.send({CtrlEnd});
        QCOMPARE(at(), QPoint(0, 4));
        plain.send({CtrlHome, "\x1b[1;5C"});
        QCOMPARE(at(), QPoint(5, 0));
    }

    void pagesKeepTheirPlace()
    {
        QByteArray text;
        for (int i = 1; i <= 100; ++i)
            text += "line " + QByteArray::number(i) + "\n";
        Plain plain("a.txt", text);
        plain.start(5).send("\x1b[1;5C");
        const QPoint before = plain.terminal.cursor;
        plain.send(PageDown);
        // 23 rows of text: a screenful is 22 of them.
        QCOMPARE(plain.terminal.cursor, before);
        QVERIFY(plain.terminal.row(before.y()).contains("line 27"));
        plain.send(PageUp);
        QCOMPARE(plain.terminal.cursor, before);
        QVERIFY(plain.terminal.row(before.y()).contains("line 5 "));
        plain.send({PageUp});
        QCOMPARE(plain.editing.lineOf(0), 1);
        plain.send({PageDown, PageDown, PageDown, PageDown, PageDown, PageDown});
        QVERIFY(plain.terminal.shows("101 "));
        // And with Shift they select.
        plain.send({CtrlHome, "\x1b[6;2~", ctrl('c')});
        QCOMPARE(plain.terminal.clipboard.count('\n'), 22);
    }

    void selectsWithTheKeysAndTheMouse()
    {
        Plain plain("a.conf", "font size = 9\npad = 14\nlast\n");
        plain.start();
        const QPoint text(6, 1);
        plain.send({shift(Right), shift(Right), ctrl('c')});
        QCOMPARE(plain.terminal.clipboard, "fo");
        // The window's colors for what's selected.
        QVERIFY(plain.terminal.at(6, 1).paper != "49" && plain.terminal.at(7, 1).paper == plain.terminal.at(6, 1).paper);
        QVERIFY(plain.terminal.at(8, 1).paper != plain.terminal.at(7, 1).paper);
        // Left and Right go to an end of it.
        plain.send({Right, "|"});
        QCOMPARE(plain.text().left(4), "fo|n");
        plain.send(ctrl('z'));

        // A drag, over a line's end.
        plain.press(text + QPoint(5, 0));
        plain.drag(text + QPoint(8, 0));
        plain.drag(text + QPoint(3, 1));
        plain.release(text + QPoint(3, 1));
        plain.send(ctrl('c'));
        QCOMPARE(plain.terminal.clipboard, "size = 9\npad");
        // A word, then words; its line, then lines.
        plain.click(text + QPoint(6, 0));
        plain.press(text + QPoint(6, 0));
        plain.send(ctrl('c'));
        QCOMPARE(plain.terminal.clipboard, "size");
        plain.drag(text + QPoint(12, 0));
        plain.send(ctrl('c'));
        QCOMPARE(plain.terminal.clipboard, "size = 9");
        plain.drag(text + QPoint(1, 0));
        plain.release(text + QPoint(1, 0));
        plain.send(ctrl('c'));
        QCOMPARE(plain.terminal.clipboard, "font size");
        QTest::qWait(QGuiApplication::styleHints()->mouseDoubleClickInterval() + 50);
        for (int i = 0; i < 3; ++i)
            plain.click(text + QPoint(1, 1));
        plain.send(ctrl('c'));
        QCOMPARE(plain.terminal.clipboard, "pad = 14\n");
        // Past the end of a line is its end, and below them all the last.
        plain.click(text + QPoint(40, 0));
        plain.send("!");
        QVERIFY(plain.text().startsWith("font size = 9!\n"));
        plain.click(text + QPoint(3, 15));
        plain.send("end");
        QVERIFY(plain.text().endsWith("last\nend"));
        // By lines down to the last, which has no end to take along.
        QTest::qWait(QGuiApplication::styleHints()->mouseDoubleClickInterval() + 50);
        plain.click(text + QPoint(1, 1));
        plain.click(text + QPoint(1, 1));
        plain.press(text + QPoint(1, 1));
        plain.drag(text + QPoint(1, 3));
        plain.release(text + QPoint(1, 3));
        plain.send(ctrl('c'));
        QCOMPARE(plain.terminal.clipboard, "pad = 14\nlast\nend");
    }

    void draggingPastTheEdgeScrolls()
    {
        QByteArray text;
        for (int i = 1; i <= 100; ++i)
            text += "line " + QByteArray::number(i) + "\n";
        Plain plain("a.txt", text);
        plain.start();
        plain.press({6, 5});
        plain.drag({10, 23});
        QTRY_VERIFY_WITH_TIMEOUT((plain.show(), plain.terminal.shows("line 30")), 3000);
        plain.release({10, 23});
        plain.send(ctrl('c'));
        QVERIFY(plain.terminal.clipboard.count('\n') > 22);
        const QString there = plain.terminal.row(3);
        QTest::qWait(150);
        plain.show();
        QCOMPARE(plain.terminal.row(3), there);
    }

    void wheelsAndScrollbars()
    {
        QByteArray text;
        for (int i = 1; i <= 100; ++i)
            text += "line " + QByteArray::number(i) + " " + QByteArray(100, 'x') + "end\n";
        Plain plain("a.txt", text);
        plain.start();
        const QString fourth = plain.terminal.row(3).left(79);
        plain.mouse(65, {20, 10});
        QCOMPARE(plain.terminal.row(0).left(79), fourth);
        plain.mouse(64, {20, 10});
        QVERIFY(plain.terminal.row(0).trimmed().isEmpty());
        // Dragged to its end, the last line shows.
        plain.press({79, 0});
        plain.drag({79, 23});
        plain.release({79, 23});
        QVERIFY(plain.terminal.shows("101 "));
        plain.click({79, 0});
        QVERIFY(plain.terminal.shows("line 1 "));

        // Without wrapping, across as well; and that's remembered.
        plain.send(alt('z'));
        QVERIFY(plain.terminal.row(2).contains("line 2 "));
        QVERIFY(!plain.terminal.shows("end"));
        QVERIFY(plain.terminal.row(22).contains(u'▄'));
        plain.mouse(67, {20, 10});
        QVERIFY(!plain.terminal.shows("line 1 "));
        plain.send(End);
        QVERIFY(plain.terminal.shows("end"));
        QCOMPARE(QSettings(plain.home.filePath(".config/plain/settings.conf"), QSettings::IniFormat).value("wrap").toBool(), false);
        plain.send({alt('z'), Home});
        QVERIFY(plain.terminal.shows("line 1 "));
    }

    void resizingKeepsThePlace()
    {
        QByteArray text;
        for (int i = 1; i <= 100; ++i)
            text += "line " + QByteArray::number(i) + " " + QByteArray("word ").repeated(20) + "\n";
        Plain plain("a.txt", text);
        plain.start(40);
        const auto resize = [&](const QSize &size) {
            plain.terminal.resize(size);
            plain.tui.resize(size);
            plain.show();
        };
        // In view it stays there, however little is left.
        resize({80, 8});
        QVERIFY(plain.terminal.shows("line 40 "));
        resize({40, 12});
        QVERIFY(plain.terminal.shows("line 40 "));
        QVERIFY(plain.terminal.cursorShown);
        // Scrolled away from it, the top line stays.
        resize({80, 24});
        for (int i = 0; i < 12; ++i)
            plain.mouse(65, {20, 10});
        const QString top = plain.terminal.row(0).left(20);
        QVERIFY(!plain.terminal.cursorShown);
        resize({60, 20});
        QCOMPARE(plain.terminal.row(0).left(20), top);
        // Down to nothing and back does no harm.
        plain.send(Right);
        for (const QSize &size : {QSize(1, 1), QSize(5, 2), QSize(0, 0), QSize(80, 24)})
            resize(size);
        QVERIFY(plain.terminal.shows("line 40 "));
    }

    void showsWhatAFileHolds()
    {
        Plain plain("a.txt", "a\tb\n\x1b[31mred\xc2\x9b\n\xe6\x97\xa5\xe6\x9c\xac|\nthe end\n");
        plain.start();
        QCOMPARE(plain.terminal.row(1).mid(6).trimmed(), "a   b");
        QCOMPARE(plain.terminal.row(2).mid(6).trimmed(), QStringLiteral("␛[31mred\uFFFD"));
        QCOMPARE(plain.terminal.row(3).mid(6).trimmed(), QStringLiteral("日本|"));
        // The cursor steps over a wide character and a tab whole.
        plain.send(Right);
        QCOMPARE(plain.terminal.cursor, QPoint(7, 1));
        plain.send(Right);
        QCOMPARE(plain.terminal.cursor, QPoint(10, 1));
        plain.send({Down, Down, Home, Right});
        QCOMPARE(plain.terminal.cursor, QPoint(8, 3));
        // A click on its second half is after it.
        plain.click({9, 3});
        QCOMPARE(plain.terminal.cursor, QPoint(10, 3));
        plain.send({ctrl('s')});
        QCOMPARE(plain.saved(), QByteArray("a\tb\n\x1b[31mred\xc2\x9b\n\xe6\x97\xa5\xe6\x9c\xac|\nthe end\n"));
    }

    // The rows are measured line by line as it's edited; from scratch they
    // come out the same, whatever the edits were.
    void editingKeepsTheRowsRight()
    {
        QRandomGenerator random(3);
        Plain plain("a.txt", QByteArray(QByteArray("some words to wrap around ").repeated(6) + "\n").repeated(30));
        plain.start();
        const QByteArrayList keys{"word ", Enter, Backspace, Delete, Down, Up, End, Home, ctrl('z'), ctrl('y'), PageDown, PageUp, ctrl('k'),
                                  shift(Down), shift(Up), shift(End), ctrl('x'), "\x1b[200~one\rtwo three\rfour\x1b[201~", CtrlHome, "\t", ShiftTab,
                                  "\x1b[127;5u"};
        for (int i = 0; i < 1500; ++i) {
            plain.send(keys.at(random.bounded(int(keys.size()))));
            if (i % 50)
                continue;
            const QString shown = plain.terminal.dump();
            const QPoint cursor = plain.terminal.cursor;
            // Unwrapping and wrapping again measures everything anew.
            plain.send({alt('z'), alt('z')});
            QCOMPARE(plain.terminal.cursor.x(), cursor.x());
            const int moved = plain.terminal.cursor.y() - cursor.y();
            for (int y = qMax(0, moved); y < qMin(23, 23 + moved); ++y)
                QCOMPARE(plain.terminal.row(y).left(79), shown.split('\n').at(1 + y - moved).left(79));
        }
    }

    void readOnlyFilesCanBeReadAndCopied()
    {
        if (geteuid() == 0)
            QSKIP("root can write any file");
        Plain plain("a.conf", "a = 1\n");
        chmod(qPrintable(plain.path), 0444);
        plain.start().send({"x", Enter, Backspace, "\x1b[200~y\x1b[201~", ctrl('x')});
        QCOMPARE(plain.text(), "a = 1\n");
        QVERIFY(plain.terminal.shows("You don't have permission to change"));
        plain.send({shift(End), ctrl('c')});
        QCOMPARE(plain.terminal.clipboard, "a = 1");
        // The way forward is one key away, with no mouse.
        plain.send(alt('c'));
        QCOMPARE(plain.terminal.clipboard, "sudoedit '" + plain.path + "'");
    }

    // Finding.

    void findsAsItsTyped()
    {
        Plain plain("a.lua", "bind(1)\nBind(2)\nunbind(3)\n");
        plain.start().send({ctrl('f'), "bind"});
        QVERIFY(plain.terminal.shows("3 matches"));
        QVERIFY(plain.terminal.at(6, 2).paper != "49");
        plain.send({Enter, Enter, Enter, "\x1b[13;2u"});
        QCOMPARE(plain.terminal.row(0).trimmed().left(6), QStringLiteral("▏bind "));
        plain.click("Aa");
        QVERIFY(plain.terminal.shows("2 matches"));
        plain.send({Escape, ctrl('c')});
        QVERIFY(!plain.terminal.shows("matches"));
        QCOMPARE(plain.terminal.clipboard, "bind");
        plain.send({ctrl('f'), ctrl('a'), "nothing"});
        QVERIFY(plain.terminal.shows("No matches"));
        // The same key again closes it.
        plain.send(ctrl('f'));
        QVERIFY(!plain.terminal.shows("No matches"));
    }

    void replacesOneAndAll()
    {
        Plain plain("a.lua", "a a a a\n");
        plain.start().send({ctrl('h'), "a", "\t", "bb", Enter});
        QCOMPARE(plain.text(), "bb a a a\n");
        plain.send(Enter);
        QCOMPARE(plain.text(), "bb bb a a\n");
        plain.send(CtrlEnter);
        QCOMPARE(plain.text(), "bb bb bb bb\n");
        QVERIFY(plain.terminal.shows("Replaced 2"));
        plain.send({Escape, ctrl('z')});
        QCOMPARE(plain.text(), "bb bb a a\n");
        plain.send(ctrl('h'));
        plain.click("Replace all");
        QCOMPARE(plain.text(), "bb bb bb bb\n");
    }

    void fieldsAreEditedLikeText()
    {
        Plain plain("a.txt", "one two\n");
        plain.start().send({ctrl('f'), "one two three", "\x1b[127;5u", Backspace});
        QVERIFY(plain.terminal.shows("1 match"));
        // Click in it, drag over a word, type over it.
        const QPoint field = plain.terminal.find("one two", 0);
        plain.press(field);
        plain.drag(field + QPoint(3, 0));
        plain.release(field + QPoint(3, 0));
        plain.send("x");
        QVERIFY(plain.terminal.shows("x two"));
        plain.send({ctrl('z')});
        QVERIFY(plain.terminal.shows("one two"));
        // Pasted, several lines make one.
        plain.send({ctrl('a'), "\x1b[200~a\rb\r\x1b[201~"});
        QVERIFY(plain.terminal.shows(QStringLiteral("▏a b ")));
        // Longer than there's room for, it scrolls to the cursor.
        plain.send({QByteArray(200, 'y') + "z"});
        QVERIFY(plain.terminal.row(0).contains("yz"));
        QVERIFY(plain.terminal.cursorShown && plain.terminal.cursor.y() == 0);
    }

    void goesToALine()
    {
        Plain plain("a.txt", QByteArray("x\n").repeated(2000));
        plain.start().send({ctrl('g')});
        QVERIFY(plain.terminal.shows("1 to 2001"));
        plain.send({"no", "1500", Enter});
        QVERIFY(plain.terminal.shows("1500  x"));
        QVERIFY(!plain.terminal.shows("Go to line"));
        // Read in the language's grouping, as the window does.
        plain.send({ctrl('g'), "1,000", Enter});
        QVERIFY(plain.terminal.shows("1000  x"));
        plain.send({ctrl('g'), "7", Escape});
        QVERIFY(plain.terminal.shows("1000  x"));
    }

    // Closing, saving and opening.

    void asksBeforeLosingChanges()
    {
        Plain plain("a.txt", "a\n");
        plain.start().send({"x", ctrl('w')});
        QVERIFY(plain.terminal.shows("Save changes to a.txt before closing?"));
        QVERIFY(!plain.terminal.cursorShown);
        plain.send("c");
        QVERIFY(!plain.closed && !plain.terminal.shows("Save changes"));
        plain.send({ctrl('w'), Escape, "y"});
        QCOMPARE(plain.text(), "xya\n");
        // Tab goes around the buttons, from Save.
        plain.send({ctrl('w'), "\t", Enter});
        QVERIFY(!plain.closed);
        plain.send(ctrl('w'));
        plain.click(QPoint(1, 1));
        QVERIFY(!plain.terminal.shows("Save changes"));
        plain.send(ctrl('w'));
        plain.click(QStringLiteral("Save changes"));
        QVERIFY(plain.terminal.shows("Save changes"));
        QCOMPARE(plain.saved(), QByteArray("a\n"));
        plain.click(plain.terminal.find("Save", plain.row("Discard")));
        QVERIFY(plain.closed);
        QCOMPARE(plain.saved(), QByteArray("xya\n"));
    }

    void discardsWhenToldTo()
    {
        Plain plain("a.txt", "a\n");
        plain.start().send({"x", ctrl('q'), alt('d')});
        QVERIFY(plain.closed);
        QCOMPARE(plain.saved(), QByteArray("a\n"));
        // With nothing changed there's nothing to ask.
        Plain unchanged("a.txt", "a\n");
        unchanged.start().send(ctrl('w'));
        QVERIFY(unchanged.closed);
    }

    void savesAnUntitledFileByName()
    {
        Plain plain;
        QDir::setCurrent(plain.home.path());
        plain.start().send({"hello", ctrl('w'), "s"});
        QVERIFY(plain.terminal.shows("Save As"));
        QVERIFY(plain.terminal.shows("~/untitled.txt"));
        // Its stem is selected; and saved, what it was asked for goes on.
        plain.send({"notes", Enter});
        QVERIFY(plain.closed);
        QCOMPARE(read(plain.home.filePath("notes.txt")), QByteArray("hello"));
        QDir::setCurrent("/");
    }

    void asksBeforeReplacingAnotherFile()
    {
        Plain plain("a.txt", "a\n");
        write(plain.home.filePath("b.txt"), "b\n");
        plain.start().send({"x", CtrlShiftS, "b", Enter});
        QVERIFY(plain.terminal.shows("Replace b.txt?"));
        plain.send("c");
        QVERIFY(plain.terminal.shows("Save As"));
        QCOMPARE(read(plain.home.filePath("b.txt")), QByteArray("b\n"));
        plain.send({Enter, Enter});
        QCOMPARE(read(plain.home.filePath("b.txt")), QByteArray("xa\n"));
        QCOMPARE(plain.saved(), QByteArray("a\n"));
        QCOMPARE(plain.document.path(), plain.home.filePath("b.txt"));
        QVERIFY(!plain.terminal.shows("Save As"));
        // A folder that isn't there says so.
        plain.send({"\x1b[24~", ctrl('a'), "~/no/c.txt", Enter});
        QVERIFY(plain.terminal.shows("The folder for ~/no/c.txt doesn't exist."));
        plain.send({Escape, "y"});
        QCOMPARE(plain.text(), "xya\n");
    }

    void opensAnotherFile()
    {
        Plain plain("hypr/a.lua", "a\n");
        write(plain.home.filePath("hypr/bindings.lua"), "bindings\n");
        write(plain.home.filePath("top.txt"), "top\n");
        QDir().mkpath(plain.home.filePath("hypr/scripts"));
        write(plain.home.filePath("hypr/scripts/run.sh"), "run\n");
        plain.start().send(ctrl('o'));
        QVERIFY(plain.terminal.shows("Open File"));
        QVERIFY(plain.terminal.shows("~/hypr/"));
        // By a part of its name, and Enter.
        plain.send("ind");
        QVERIFY(!plain.terminal.shows("scripts"));
        plain.send(Enter);
        QCOMPARE(plain.text(), "bindings\n");
        QVERIFY(!plain.terminal.shows("Open File"));
        // Down into a folder, by the arrows and by Tab.
        plain.send({ctrl('o'), Down, Down, Enter});
        QVERIFY(plain.terminal.shows("~/hypr/scripts/"));
        plain.send({Down, Down, Enter});
        QCOMPARE(plain.text(), "run\n");
        // Up out of one, by the mouse.
        plain.send(ctrl('o'));
        plain.click("..");
        plain.click("..");
        QVERIFY(plain.terminal.shows(QStringLiteral("▏~/ ")));
        plain.click("top.txt");
        QCOMPARE(plain.text(), "top\n");
        // A path typed in full, and one to nowhere.
        plain.send({ctrl('o'), ctrl('a'), (plain.home.path() + "/hypr/a.lua").toUtf8(), Enter});
        QCOMPARE(plain.text(), "a\n");
        plain.send({ctrl('o'), "nothing"});
        QVERIFY(plain.terminal.shows("No matches"));
        plain.send({Enter, Escape});
        QCOMPARE(plain.text(), "a\n");
        // Another file's edits are asked about first.
        plain.send({"x", ctrl('o')});
        QVERIFY(plain.terminal.shows("before opening another file?"));
    }

    void ctrlNStartsOverWithoutTheFiles()
    {
        Plain plain("a.txt", "a\n");
        plain.start().send({ctrl('n')});
        QCOMPARE(plain.text(), "");
        QVERIFY(plain.terminal.shows("Untitled"));
        QVERIFY(plain.document.path().isEmpty());
    }

    // Trouble with the file.

    void aConflictIsSettledWithTheKeys()
    {
        Plain plain("a.txt", "a\n");
        plain.start().send("x");
        write(plain.path, "theirs\n");
        plain.send(ctrl('s'));
        QVERIFY(plain.terminal.shows("changed on disk since you opened it"));
        QCOMPARE(plain.saved(), QByteArray("theirs\n"));
        // Overwrite's letter is underlined, and Alt presses it.
        const QPoint button = plain.terminal.find("Overwrite");
        QVERIFY(plain.terminal.at(button.x(), button.y()).underline);
        plain.send(alt('o'));
        QCOMPARE(plain.saved(), QByteArray("xa\n"));
        QVERIFY(!plain.terminal.shows("changed on disk"));
        // Or with the mouse.
        write(plain.path, "again\n");
        plain.send({"y", ctrl('s')});
        plain.click("Reload");
        QCOMPARE(plain.text(), "again\n");
    }

    void aReloadKeepsTheLine()
    {
        Plain plain("a.txt", QByteArray("line\n").repeated(50));
        plain.start(30);
        write(plain.path, QByteArray("changed\n").repeated(50));
        QTRY_COMPARE_WITH_TIMEOUT(plain.text().left(7), "changed", 3000);
        plain.show();
        QVERIFY(plain.terminal.row(plain.terminal.cursor.y()).contains("30  changed"));
    }

    void escapePutsTheBannerAway()
    {
        Plain plain("a.txt", "a\r\nb\nc\r\n");
        plain.start();
        QVERIFY(plain.terminal.shows("mixes Windows and Unix line endings"));
        plain.send(Escape);
        QVERIFY(!plain.terminal.shows("mixes"));
    }

    // The banner, dialogs, files and shortcuts say what the window's do, so
    // that a translation covers both; the words it hasn't got are its own.
    void saysWhatTheWindowSays()
    {
        const QSet<QString> here = translated({"tui.cpp", "tuipaint.cpp"});
        QSet<QString> window = translated({"Main.qml", "Banner.qml", "FindBar.qml", "Footer.qml", "GoToLine.qml", "HelpOverlay.qml", "Sidebar.qml"});
        // A terminal has no windows to open, and its own text size; and the
        // buttons' labels there all have their letter underlined.
        window -= {"New file, or new window", "Text size", "Discard"};
        window -= here;
        QVERIFY2(window.isEmpty(), qPrintable("not in the terminal: " + window.values().join(" | ")));
    }

    // The files.

    void aFolderOpensWithItsFiles()
    {
        Plain plain("hypr/a.lua", "a\n");
        QDir().mkpath(plain.home.filePath("hypr/scripts"));
        write(plain.home.filePath("hypr/scripts/run.sh"), "run\n");
        plain.startOn("hypr");
        QVERIFY(plain.terminal.shows("Pick a file"));
        QVERIFY(!plain.terminal.cursorShown);
        QCOMPARE(plain.row("scripts"), 1);
        QCOMPARE(plain.row("a.lua"), 2);
        // Into the folder and back out, then the file.
        plain.send({Right, Down});
        QVERIFY(plain.terminal.shows("run.sh"));
        plain.send({Left, Left});
        QVERIFY(!plain.terminal.shows("run.sh"));
        plain.send({"a", Enter});
        QCOMPARE(plain.text(), "a\n");
        QVERIFY(plain.terminal.cursorShown);
        QVERIFY(!plain.terminal.shows("Pick a file"));
        // Ctrl+Tab and Ctrl+B move the keys, Escape brings them back.
        plain.send({CtrlTab, Home, Enter});
        QVERIFY(plain.terminal.shows("run.sh"));
        plain.send({Escape, "x"});
        QCOMPARE(plain.text(), "xa\n");
        plain.send(ctrl('b'));
        QVERIFY(!plain.terminal.shows("run.sh"));
        plain.send("\x1b[20~");
        QVERIFY(plain.terminal.shows("run.sh"));
        QVERIFY(!plain.terminal.cursorShown);
    }

    void theMouseWorksTheFiles()
    {
        Plain plain("hypr/a.lua", "a\n");
        write(plain.home.filePath("hypr/b.lua"), "b\n");
        QDir().mkpath(plain.home.filePath("hypr/scripts"));
        plain.start();
        plain.click(QPoint(2, 23));
        QVERIFY(plain.terminal.shows("b.lua"));
        const QPoint b = plain.terminal.find("b.lua");
        const QByteArray before = plain.terminal.at(b.x(), b.y()).paper;
        plain.hover(b);
        QVERIFY(plain.terminal.at(b.x(), b.y()).paper != before);
        plain.click(b);
        QCOMPARE(plain.text(), "b\n");
        // Dragged onto the folder it moves in, the open file and all, with
        // the folder's name to be seen meanwhile.
        plain.press(plain.terminal.find("b.lua"));
        plain.drag(plain.terminal.find("scripts"));
        QCOMPARE(plain.row("scripts"), 1);
        plain.release(plain.terminal.find("scripts"));
        QVERIFY2(QFile::exists(plain.home.filePath("hypr/scripts/b.lua")), qPrintable(plain.terminal.dump()));
        QCOMPARE(plain.document.path(), plain.home.filePath("hypr/scripts/b.lua"));
        // Onto another file's row, beside that one; let go elsewhere, nowhere.
        plain.press(plain.terminal.find("b.lua"));
        plain.drag(plain.terminal.find("a.lua"));
        plain.release(plain.terminal.find("a.lua"));
        QVERIFY(QFile::exists(plain.home.filePath("hypr/b.lua")));
        plain.press(plain.terminal.find("b.lua"));
        plain.drag({60, 10});
        plain.release({60, 10});
        QVERIFY(QFile::exists(plain.home.filePath("hypr/b.lua")));
        // Its edge makes it wider; a click on that isn't one on the text.
        const int text = plain.terminal.find("1  b").x();
        plain.press({29, 5});
        plain.drag({39, 5});
        plain.release({39, 5});
        QCOMPARE(plain.terminal.find("1  b").x(), text + 10);
        // And the icon at its foot puts it away.
        plain.click(QPoint(36, 23));
        QVERIFY(!plain.terminal.shows("scripts"));
    }

    void filesOpenInTheirColors()
    {
        Plain plain("a.txt", "def a\n");
        write(plain.home.filePath("b.py"), "def b():\n    return 1  # c\n");
        plain.start();
        plain.send(ctrl('b'));
        auto at = [&](const QString &text) {
            const QPoint where = plain.terminal.find(text);
            return plain.terminal.at(where.x(), where.y());
        };
        const QByteArray uncolored = at("def").ink;
        plain.click("b.py");
        QCOMPARE(plain.text(), "def b():\n    return 1  # c\n");
        QVERIFY2(at("def").ink != uncolored, qPrintable(plain.terminal.dump()));
        QCOMPARE(at("return").ink, at("def").ink);
        QVERIFY(at("# c").italic);
        plain.click("a.txt");
        QCOMPARE(at("def").ink, uncolored);
        // Weight alone keeps the text's own color.
        write(plain.home.filePath("c.md"), "**bold** *slant*\n");
        QTRY_VERIFY((plain.show(), plain.terminal.shows("c.md")));
        plain.click("c.md");
        QVERIFY(at("bold").bold);
        QCOMPARE(at("bold").ink, uncolored);
        QVERIFY(at("slant").italic && !at("slant").bold);
        QCOMPARE(at("slant").ink, uncolored);
    }

    void namesAndRenames()
    {
        Plain plain("hypr/a.lua", "a\n");
        plain.start().send({"x", ctrl('b'), F2});
        QVERIFY(plain.terminal.shows("In ~/hypr"));
        // The name without its extension is selected.
        plain.send({"b", Enter});
        QVERIFY(QFile::exists(plain.home.filePath("hypr/b.lua")));
        QCOMPARE(plain.document.path(), plain.home.filePath("hypr/b.lua"));
        QCOMPARE(plain.text(), "xa\n");
        plain.send({ctrl('s'), ctrl('n'), "b.lua", Enter});
        QVERIFY(plain.terminal.shows("b.lua already exists here"));
        plain.send({ctrl('a'), "c.lua", Enter});
        QCOMPARE(plain.document.path(), plain.home.filePath("hypr/c.lua"));
        plain.send({CtrlShiftN, "more", Enter});
        QVERIFY(QFileInfo(plain.home.filePath("hypr/more")).isDir());
    }

    void theRowMenuOpensBothWays()
    {
        Plain plain("hypr/a.lua", "a\n");
        plain.start().send({ctrl('b'), AltEnter});
        QVERIFY(plain.terminal.shows("Duplicate"));
        plain.send({Down, Enter});
        QVERIFY(QFile::exists(plain.home.filePath("hypr/a copy.lua")));
        QVERIFY(!plain.terminal.shows("Duplicate"));
        plain.mouse(2, plain.terminal.find("a copy.lua"));
        plain.click(QStringLiteral("Delete  "));
        QVERIFY(plain.terminal.shows("Delete a copy.lua?"));
        plain.send("d");
        QVERIFY2(!QFile::exists(plain.home.filePath("hypr/a copy.lua")), qPrintable(plain.terminal.dump()));
        QVERIFY(QFile::exists(plain.home.filePath(".local/share/Trash/files/a copy.lua")));
        // The open one goes too, once it's sure.
        plain.send({Home, Delete, Escape});
        QCOMPARE(plain.text(), "a\n");
        plain.send({Delete, Enter});
        QCOMPARE(plain.text(), "");
        QVERIFY(plain.terminal.shows("Untitled"));
    }

    void hiddenFilesShowOnAsking()
    {
        Plain plain("hypr/a.lua", "a\n");
        write(plain.home.filePath("hypr/.hidden"), "");
        plain.start().send(ctrl('b'));
        QVERIFY(!plain.terminal.shows(".hidden"));
        plain.send(ctrl('h'));
        QVERIFY(plain.terminal.shows(".hidden"));
        // In the text it's find and replace.
        plain.send({Escape, ctrl('h')});
        QVERIFY(plain.terminal.shows("Replace all"));
    }

    void aLongListScrolls()
    {
        Plain plain("many/00.txt", "a\n");
        for (int i = 1; i < 60; ++i)
            write(plain.home.filePath(QString("many/%1.txt").arg(i, 2, 10, QChar('0'))), "");
        plain.start().send({ctrl('b'), End});
        QVERIFY(plain.terminal.shows("59.txt"));
        QVERIFY(!plain.terminal.shows("01.txt"));
        plain.mouse(64, {5, 5});
        plain.mouse(64, {5, 5});
        QVERIFY(!plain.terminal.shows("59.txt"));
        plain.send(Home);
        QCOMPARE(plain.terminal.find("00.txt").y(), 1);
        plain.press({28, 0});
        plain.drag({28, 22});
        plain.release({28, 22});
        QVERIFY(plain.terminal.shows("59.txt"));
    }

    // The clipboard is the terminal's, at the other end of a connection.

    void pastesWhatTheTerminalHas()
    {
        Plain plain("a.txt", "[]\n");
        plain.start().send({Right, ctrl('v')});
        QVERIFY(plain.sent.endsWith("\x1b[?2026l") || plain.sent.contains("\x1b]52;c;?\x1b\\\x1b[c"));
        // What's typed before it answers stays after what it pastes.
        plain.send({"!", "\x1b]52;c;aGk=\x1b\\\x1b[?62c"});
        QCOMPARE(plain.text(), "[hi!]\n");
        // Twice in a row is twice.
        plain.send({ctrl('v'), ctrl('v'), "\x1b]52;c;YQ==\x1b\\\x1b[?62c", "\x1b]52;c;Yg==\x1b\\\x1b[?62c"});
        QCOMPARE(plain.text(), "[hi!ab]\n");
        // Over a selection.
        plain.send({ctrl('a'), ctrl('v'), "\x1b]52;c;bmV3\x1b\\\x1b[?62c"});
        QCOMPARE(plain.text(), "new");
        // Or by the terminal's own key, over several lines, as it is.
        plain.send("\x1b[200~\r\tx\ry\x1b[201~");
        QCOMPARE(plain.text(), "new\n\tx\ny");
    }

    void pastesItsOwnWhereTheTerminalWontSay()
    {
        Plain plain("a.txt", "one two\n");
        plain.start().send("\x1b[?62c");
        plain.send({"\x1b[1;6C", ctrl('x')});
        QCOMPARE(plain.terminal.clipboard, "one ");
        QCOMPARE(plain.text(), "two\n");
        plain.send({End, ctrl('v')});
        QCOMPARE(plain.text(), "two\n");
        plain.send("\x1b[?62c");
        QCOMPARE(plain.text(), "twoone \n");
        // One that answers nothing at all gets it a little later.
        plain.send(ctrl('v'));
        QTRY_COMPARE_WITH_TIMEOUT(plain.text(), "twoone one \n", 3000);
    }

    // With nothing copied, nothing's pasted, and the next paste doesn't go
    // where that one would have.
    void aPasteOfNothingIsOver()
    {
        for (const bool answers : {true, false}) {
            Plain plain("a.txt", "one two\n");
            plain.start().send(QByteArrayList{"\x1b[?62c", ctrl('v')});
            if (answers)
                plain.send("\x1b[?62c");
            else
                QTest::qWait(1100);
            QCOMPARE(plain.text(), "one two\n");
            plain.send({"\x1b[1;6C", ctrl('c'), End, "\x1b[I", ctrl('v')});
            if (answers)
                plain.send({"\x1b[?62c", "\x1b[?62c"});
            QTRY_COMPARE_WITH_TIMEOUT(plain.text(), "one twoone \n", 3000);
        }
    }

    // The first answer can get lost: nothing may be attached to a session yet
    // that Plain is started in.
    void aLostAnswerHoldsNothingUp()
    {
        Plain plain("a.txt", "one two\n");
        plain.start();
        QCOMPARE(plain.terminal.questions, 1);
        plain.send("\x1b[I");
        QCOMPARE(plain.terminal.questions, 1);
        // Given up on, it's asked again.
        QTest::qWait(400);
        plain.send("\x1b[I");
        QCOMPARE(plain.terminal.questions, 2);
        plain.send("\x1b]10;rgb:4c/4f/69\x1b\\\x1b]11;rgb:ef/f1/f5\x1b\\\x1b[?62c");
        QCOMPARE(plain.theme.background().name(), "#eff1f5");
        // An answer that was only late still counts, the latest most.
        plain.send("\x1b]10;rgb:a9/b1/d6\x1b\\\x1b]11;rgb:1a/1b/26\x1b\\\x1b[?62c");
        QCOMPARE(plain.theme.background().name(), "#1a1b26");

        // Nor does it get in the way of pasting.
        Plain other("b.txt", "one two\n");
        other.start().send({"\x1b[1;6C", ctrl('c'), End, ctrl('v'), "\x1b]52;c;aGk=\x1b\\\x1b[?62c"});
        QCOMPARE(other.text(), "one twohi\n");
        other.send({ctrl('v'), "\x1b[?62c"});
        QCOMPARE(other.text(), "one twohione \n");
    }

    // One that asks its user first can answer long after.
    void pastesALateAnswerWhereItWasAskedFor()
    {
        Plain plain("a.txt", "[]\n");
        plain.start().send({"\x1b[?62c", Right, ctrl('v'), "\x1b[?62c", End, "x", "\x1b]52;c;aGk=\x1b\\"});
        QCOMPARE(plain.text(), "[hi]x\n");
        // That was all it had to say, so the next one is answered by itself.
        plain.send({shift(Left), ctrl('c'), End, ctrl('v'), "\x1b[?62c"});
        QCOMPARE(plain.text(), "[hi]xx\n");
    }

    void theTextMenuCutsAndPastes()
    {
        Plain plain("a.txt", "one two\n");
        plain.start();
        plain.click(QPoint(7, 1));
        plain.click(QPoint(7, 1));
        plain.mouse(2, {8, 1});
        QVERIFY(plain.terminal.shows("Select all"));
        plain.click("Cut");
        QCOMPARE(plain.text(), " two\n");
        QCOMPARE(plain.terminal.clipboard, "one");
        // With nothing selected there's nothing to cut.
        plain.mouse(2, {8, 1});
        plain.click("Cut");
        QVERIFY(plain.terminal.shows("Select all"));
        plain.send({Escape});
        QCOMPARE(plain.text(), " two\n");
    }

    // Over a slow connection several arrive together: each acts on what those
    // before it left, not on what was last drawn.
    void eventsArriveTogether()
    {
        Plain plain("work/a.txt", "a\n");
        for (int i = 0; i < 40; ++i)
            write(plain.home.filePath(QString("work/%1.txt").arg(i, 2, 10, QChar('0'))), "");
        plain.start();
        const QByteArray wheel("\x1b[<65;40;10M"), click("\x1b[<0;40;10M\x1b[<0;40;10m");
        plain.send(ctrl('o') + wheel + wheel + Escape + wheel + click + "b");
        QVERIFY(!plain.terminal.shows("Open File"));
        QCOMPARE(plain.text(), "a\nb");
        // Held down on what then goes away.
        plain.send(ctrl('o') + QByteArray("\x1b[<0;40;10M") + Escape + "\x1b[<32;41;12M\x1b[<0;41;12m" + "c");
        QCOMPARE(plain.text(), "a\nbc");
        // Shown by a key, and clicked in the same breath.
        plain.send(ctrl('b') + QByteArray("\x1b[<0;8;2M\x1b[<0;8;2m"));
        QVERIFY(plain.terminal.shows("Save changes to a.txt before opening another file?"));
        // While a menu has the keys, the text's cursor doesn't blink on.
        plain.send({Escape, Escape, "\x1b[<2;40;10M"});
        QVERIFY(plain.terminal.shows("Select all") && !plain.terminal.cursorShown);
    }

    // The rest of it.

    void theShortcutsAreTheOnesThatWork()
    {
        Plain plain("a.txt", "a\n");
        plain.start().send("\x1bOP");
        QVERIFY(plain.terminal.shows("Keyboard shortcuts"));
        QVERIFY(plain.terminal.shows("F12"));
        QVERIFY(!plain.terminal.shows("Ctrl + Shift + S"));
        // They scroll, and nothing is typed behind them.
        plain.send({"x", End});
        QVERIFY(plain.terminal.shows("Show these shortcuts"));
        plain.send(Escape);
        QCOMPARE(plain.text(), "a\n");
        // Once a key has shown it can tell them apart, they're the window's.
        plain.send(F1);
        QVERIFY(plain.terminal.shows("Ctrl + Shift + S"));
        plain.click(QPoint(40, 12));
        QVERIFY(!plain.terminal.shows("Keyboard shortcuts"));
        // Taking the keys elsewhere closes them.
        plain.send({F1, ctrl('f')});
        QVERIFY(!plain.terminal.shows("Keyboard shortcuts"));
    }

    void tooltipsNameTheIcons()
    {
        Plain plain("a.txt", "a\n");
        plain.start();
        plain.hover({68, 23});
        QVERIFY(plain.terminal.shows("Save (Ctrl+S)"));
        QCOMPARE(plain.terminal.pointer, "pointer");
        plain.hover({30, 10});
        QVERIFY(!plain.terminal.shows("Save (Ctrl+S)"));
        QCOMPARE(plain.terminal.pointer, "text");
    }

    // A file's name can hold what would be a command to the terminal.
    // In the text a tab goes to its next stop. Anywhere else a real one would
    // move all that's after it.
    void aTabIsASpaceElsewhere()
    {
        Plain plain("a\tb.txt", "x\ty\n");
        plain.start().send({ctrl('b'), ctrl('f'), "\x1b[200~x\ty\x1b[201~"});
        QVERIFY2(plain.terminal.shows("x y"), qPrintable(plain.terminal.dump()));
        QVERIFY2(plain.terminal.find("a b.txt").y() > 0 && plain.terminal.find("a b.txt", 20).y() > 0, qPrintable(plain.terminal.dump()));
        QVERIFY(plain.terminal.shows("1 match"));
    }

    void aNameCantCommandTheTerminal()
    {
        Plain plain("a\x1b]52;c;aGk=\x07.txt", "a\n");
        plain.start().send({ctrl('b')});
        QVERIFY(plain.terminal.clipboard.isEmpty());
        QCOMPARE(plain.terminal.title, QStringLiteral("a ]52;c;aGk= .txt — Text Editor"));
    }

    // The Linux console: sixteen colors, and nothing it would print instead
    // of doing.
    void theConsoleGetsWhatItKnows()
    {
        Plain::Home home;
        qputenv("TERM", "linux");
        write(home.filePath("a.txt"), "a\n");
        Theme theme(home.filePath("theme"));
        Document document;
        document.setTheme(&theme);
        Editing editing(&document);
        FileTree files;
        Tui tui(&theme, &document, &editing, &files);
        FakeTerminal terminal({80, 25});
        QByteArray sent;
        connect(&tui, &Tui::output, &tui, [&](const QByteArray &bytes) {
            sent += bytes;
            terminal.write(bytes);
        });
        tui.resize({80, 25});
        tui.start(home.filePath("a.txt"), {}, 1);
        for (const QByteArray &key : {QByteArray("x"), ctrl('b'), ctrl('c'), ctrl('f'), ctrl('w')}) {
            tui.input(key);
            tui.screen();
        }
        QVERIFY(terminal.shows("Unsaved changes"));
        QVERIFY(!sent.contains("\x1b]") && !sent.contains("\x1b[?2026") && !sent.contains("\x1b[?u"));
        QVERIFY(!sent.contains(";2;"));
        QVERIFY(!sent.contains("\xf3\xb0"));  // the icons' part of Unicode
        qputenv("TERM", "xterm-256color");
    }

    // Every key and click it can get, in no order: it never falls over, and
    // the terminal always shows what it thinks it does.
    void survivesAnything()
    {
        QRandomGenerator random(11);
        const QByteArrayList keys{"a", " ", "x", "7", Up, Down, Left, Right, Home, End, PageUp, PageDown, Delete, Backspace, Enter, Escape, "\t", ShiftTab,
                                  CtrlTab, ctrl('a'), ctrl('b'), ctrl('c'), ctrl('f'), ctrl('g'), ctrl('h'), ctrl('n'), ctrl('o'), ctrl('s'), ctrl('v'),
                                  ctrl('x'), ctrl('y'), ctrl('z'), ctrl('w'), F1, F2, AltEnter, CtrlEnter, CtrlShiftS, CtrlShiftN, alt('z'), alt('c'), alt('r'),
                                  shift(Down), shift(Right), "\x1b[?62c", "\x1b[I", "\x1b[200~p\rq\x1b[201~", "\x1b[13~", "\x1b[1;2R", "\x1f"};
        Plain plain("work/a.lua", "local a = 1 -- one\n" + QByteArray(QByteArray("word ").repeated(30) + "\n").repeated(20));
        QDir().mkpath(plain.home.filePath("work/folder"));
        write(plain.home.filePath("work/folder/b.toml"), "b = 2\n");
        QDir::setCurrent(plain.home.filePath("work"));
        plain.start();
        for (int i = 0; i < 4000; ++i) {
            const QPoint at(random.bounded(80), random.bounded(24));
            switch (random.bounded(8)) {
            case 0: plain.click(at); break;
            case 1: plain.mouse(random.bounded(2) ? 2 : 65, at); break;
            case 2: plain.press(at); break;
            case 3: random.bounded(2) ? plain.drag(at) : plain.release(at); break;
            default: plain.send(keys.at(random.bounded(int(keys.size()))));
            }
            const Cells &screen = plain.tui.screen();
            for (int y = 0; y < 24; ++y)
                QCOMPARE(plain.terminal.row(y), screen.row(y));
        }
        QDir::setCurrent("/");
    }

    // The program itself, in a terminal of its own with no display.
    void runsInARealTerminal()
    {
        QTemporaryDir home;
        const QString path = home.filePath("a.txt");
        write(path, "one\n");
        Child child = run(home.path(), {path});
        QVERIFY(child.pid > 0);
        // Asked its colors, it answers, and Plain draws.
        QVERIFY(child.waitFor("\x1b[c"));
        QVERIFY(child.output.contains("\x1b[?1049h"));
        child.type("\x1b]11;rgb:1a/1b/26\x1b\\\x1b[?62c");
        QVERIFY(child.waitFor("one"));
        child.type("two ");
        child.type("\x13");
        QTRY_COMPARE_WITH_TIMEOUT(read(path), QByteArray("two one\n"), 5000);
        // Made smaller, it draws again to fit.
        const winsize size = {10, 30, 0, 0};
        child.output.clear();
        ioctl(child.terminal, TIOCSWINSZ, &size);
        QVERIFY(child.waitFor("\x1b[10;"));
        child.type("\x17");
        QCOMPARE(child.finish(), 0);
        QVERIFY(child.output.contains("\x1b[?1049l"));
        QVERIFY(child.output.contains("\x1b[?1003l"));
        QVERIFY(child.restored());
    }

    // As git's editor, in a repository of its own: git waits for it, and takes
    // the message it saved.
    void writesACommitMessage()
    {
        if (QStandardPaths::findExecutable("git").isEmpty())
            QSKIP("no git");
        QTemporaryDir home;
        const auto git = [&](const QStringList &arguments) { return QStringList{"-C", home.path(), "-c", "user.name=a", "-c", "user.email=a@b"} + arguments; };
        QCOMPARE(QProcess::execute("git", git({"init", "-q"})), 0);
        qputenv("GIT_EDITOR", PLAIN_BINARY);
        Child child = run(home.path(), git({"commit", "--allow-empty"}), "git");
        qunsetenv("GIT_EDITOR");
        QVERIFY(child.waitFor("\x1b[c"));
        child.type("\x1b[?62c");
        QVERIFY(child.waitFor("COMMIT_EDITMSG"));
        child.type("Written in Plain\x13");
        QVERIFY(child.waitFor("Written"));
        child.type("\x17");
        QCOMPARE(child.finish(), 0);
        QProcess log;
        log.start("git", git({"log", "--format=%s"}));
        QVERIFY(log.waitForFinished());
        QCOMPARE(log.readAllStandardOutput(), QByteArray("Written in Plain\n"));
    }

    // Killed, or its connection dropped, it still puts the terminal back, and
    // doesn't pass for having been closed.
    void putsTheTerminalBackWhenKilled()
    {
        for (int signal : {SIGTERM, SIGHUP, SIGSEGV}) {
            QTemporaryDir home;
            Child child = run(home.path(), {});
            QVERIFY(child.waitFor("\x1b[c"));
            child.output.clear();
            // This crash is asked for, so it leaves no report behind: a limit
            // of 1 is how Linux knows not to hand one to systemd-coredump.
            const rlimit unreported = {1, 1};
            ::prlimit(child.pid, RLIMIT_CORE, &unreported, nullptr);
            ::kill(child.pid, signal);
            QVERIFY(child.finish() != 0);
            QVERIFY2(child.output.contains("\x1b[?1049l"), strsignal(signal));
            QVERIFY(child.restored());
        }
    }

    void refusesWithoutATerminalOrADisplay()
    {
        QProcess plain;
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        for (const char *name : {"WAYLAND_DISPLAY", "DISPLAY", "QT_QPA_PLATFORM"})
            environment.remove(name);
        environment.insert("TERM", "dumb");
        plain.setProcessEnvironment(environment);
        plain.start(PLAIN_BINARY, {"a.txt"});
        QVERIFY(plain.waitForFinished());
        QCOMPARE(plain.exitCode(), 1);
        QVERIFY(plain.readAllStandardError().contains("no terminal"));
        plain.start(PLAIN_BINARY, {"--tui"});
        QVERIFY(plain.waitForFinished());
        QCOMPARE(plain.exitCode(), 1);
    }

private:
    struct Child {
        pid_t pid = -1;
        int terminal = -1;
        termios before = {};
        QByteArray output;

        void pump(int wait) {
            pollfd waiting = {terminal, POLLIN, 0};
            char bytes[4096];
            while (::poll(&waiting, 1, wait) > 0) {
                const ssize_t count = ::read(terminal, bytes, sizeof bytes);
                if (count <= 0)
                    return;
                output.append(bytes, count);
                wait = 0;
            }
        }
        bool waitFor(const QByteArray &bytes) {
            for (int i = 0; i < 250 && !output.contains(bytes); ++i)
                pump(20);
            return output.contains(bytes);
        }
        void type(const QByteArray &bytes) { QCOMPARE(::write(terminal, bytes.constData(), bytes.size()), ssize_t(bytes.size())); }
        // Its exit code, or minus the signal that ended it.
        int finish() {
            int status = 0;
            for (int i = 0; i < 250; ++i) {
                pump(20);
                if (::waitpid(pid, &status, WNOHANG) == pid) {
                    pump(20);
                    return WIFEXITED(status) ? WEXITSTATUS(status) : -WTERMSIG(status);
                }
            }
            ::kill(pid, SIGKILL);
            ::waitpid(pid, &status, 0);
            return 1000;
        }
        // Whether the terminal takes lines and echoes again.
        bool restored() const {
            termios now;
            return ::tcgetattr(terminal, &now) == 0 && now.c_lflag == before.c_lflag && now.c_iflag == before.c_iflag;
        }
    };

    static Child run(const QString &home, const QStringList &arguments, const QByteArray &program = PLAIN_BINARY) {
        Child child;
        const winsize size = {24, 80, 0, 0};
        QList<QByteArray> kept{program};
        for (const QString &argument : arguments)
            kept << argument.toUtf8();
        QVector<char *> argv;
        for (QByteArray &argument : kept)
            argv << argument.data();
        argv << nullptr;
        int slave = -1;
        if (::openpty(&child.terminal, &slave, nullptr, nullptr, &size) != 0)
            return child;
        ::tcgetattr(slave, &child.before);
        child.pid = ::fork();
        if (child.pid == 0) {
            ::login_tty(slave);
            for (const char *name : {"WAYLAND_DISPLAY", "DISPLAY", "QT_QPA_PLATFORM", "SSH_CONNECTION", "SSH_TTY", "COLORTERM"})
                ::unsetenv(name);
            ::setenv("HOME", home.toUtf8().constData(), 1);
            ::setenv("TERM", "xterm-256color", 1);
            ::execvp(argv.first(), argv.data());
            ::_exit(127);
        }
        // Kept open here, so the terminal outlives Plain and can be looked at.
        return child;
    }
};

QTEST_MAIN(TuiTests)
#include "tui_tests.moc"
