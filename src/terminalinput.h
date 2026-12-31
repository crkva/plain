#pragma once

#include <QByteArray>
#include <QKeySequence>
#include <QList>
#include <QPoint>
#include <QRgb>
#include <QString>

// Something a terminal said: a key, the mouse, pasted text, or the answer to
// a question it was asked.
struct TerminalEvent {
    enum Kind {
        Key,           // key and modifiers as Qt names them, and in text what it types
        Press,         // the mouse, at a cell: button and modifiers; Tui counts
                       // the clicks in number
        Release,
        Move,
        Wheel,         // steps, right and down
        Paste,         // text
        Focused,       // the terminal came forward
        Color,         // number is this color: 0 to 15, or one of the two below
        Clipboard,     // text
        ExtendedKeys,  // it can tell every key apart (kitty's keyboard protocol)
        Name,          // text: which terminal, and its version
        Recolored,     // its colors changed
        Answered,      // the end of a question's answers: what hasn't come by now won't
    };
    static constexpr int TextColor = 16, PageColor = 17;

    Kind kind = Key;
    int key = 0;
    Qt::KeyboardModifiers modifiers;
    QString text;
    QPoint at;
    Qt::MouseButton button = Qt::NoButton;
    QPoint steps;
    int number = 0;
    QRgb color = 0;

    bool isMouse() const { return kind == Press || kind == Release || kind == Move || kind == Wheel; }
    // Whether it's this key, exactly.
    bool is(QKeyCombination combination) const {
        return kind == Key && QKeyCombination(modifiers, Qt::Key(key)) == combination;
    }
    // Whether the desktop's text fields take it for this, so the terminal's
    // move, select and delete by the same keys.
    bool is(QKeySequence::StandardKey standard) const;
};

// Turns the bytes a terminal sends into events. A key comes in one of three
// ways: as terminals always sent it, where Ctrl+Shift+S is Ctrl+S; in xterm's
// modifyOtherKeys form; or in kitty's, which leaves nothing out.
class TerminalInput {
public:
    // What the terminal sends for Backspace, as the tty has it. Ctrl+H is the
    // other one, in terminals that can't tell the two apart otherwise.
    void setErase(char erase) { m_erase = erase; }

    QList<TerminalEvent> read(const QByteArray &bytes);

    // An Escape could be the key, or the start of something still on its way.
    // How long to wait for the rest, in ms, or 0 with nothing pending; and
    // what it was once nothing more came.
    int patience() const;
    QList<TerminalEvent> expire();

private:
    // One event from the front, or nothing taken when it's incomplete.
    qsizetype take(QByteArrayView bytes, QList<TerminalEvent> *events);
    qsizetype takeControl(QByteArrayView bytes, QList<TerminalEvent> *events);
    qsizetype takeString(QByteArrayView bytes, QList<TerminalEvent> *events);
    qsizetype takeCharacter(QByteArrayView bytes, Qt::KeyboardModifiers modifiers, QList<TerminalEvent> *events);

    QByteArray m_buffer;
    bool m_pasting = false;
    bool m_extended = false;  // it has sent a key in one of the longer forms
    char m_erase = 0x7F;
};
