#include "terminalinput.h"

#include <QHash>
#include <QKeyEvent>
#include <optional>

namespace {

constexpr QByteArrayView PasteEnd("\x1b[201~");

TerminalEvent keyEvent(int key, Qt::KeyboardModifiers modifiers = {}, const QString &text = {}) {
    TerminalEvent event;
    event.key = key;
    event.modifiers = modifiers;
    event.text = text;
    // Qt has a key of its own for Shift+Tab.
    if (key == Qt::Key_Tab && (modifiers & Qt::ShiftModifier))
        event.key = Qt::Key_Backtab;
    return event;
}

// The modifiers in a key's or the mouse's report: 1 plus a bit for each. Caps
// and Num Lock are among them, and don't change which key it is.
Qt::KeyboardModifiers modifiersFrom(int value) {
    const int bits = qMax(0, value - 1);
    Qt::KeyboardModifiers modifiers;
    modifiers.setFlag(Qt::ShiftModifier, bits & 1);
    modifiers.setFlag(Qt::AltModifier, bits & 2);
    modifiers.setFlag(Qt::ControlModifier, bits & 4);
    modifiers.setFlag(Qt::MetaModifier, bits & (8 | 16 | 32));
    return modifiers;
}

// kitty's numbers for the keys that aren't characters. The keypad's do what
// their other halves do.
int functionalKey(int number) {
    static const QHash<int, int> keys{
        {57363, Qt::Key_Menu}, {57414, Qt::Key_Return}, {57417, Qt::Key_Left}, {57418, Qt::Key_Right},
        {57419, Qt::Key_Up}, {57420, Qt::Key_Down}, {57421, Qt::Key_PageUp}, {57422, Qt::Key_PageDown},
        {57423, Qt::Key_Home}, {57424, Qt::Key_End}, {57425, Qt::Key_Insert}, {57426, Qt::Key_Delete}};
    return keys.value(number);
}

// A character's key, with modifiers. `shifted` is what Shift makes of it and
// `base` the key at its place on a Latin keyboard, where the terminal says,
// so Ctrl+/ works where / is Shift+7, and Ctrl+S where the S key types ы.
std::optional<TerminalEvent> characterKey(char32_t character, Qt::KeyboardModifiers modifiers, char32_t shifted = 0,
                                          char32_t base = 0) {
    switch (character) {
    case 8:
    case 127: return keyEvent(Qt::Key_Backspace, modifiers);
    case 9: return keyEvent(Qt::Key_Tab, modifiers);
    case 10:
    case 13: return keyEvent(Qt::Key_Return, modifiers);
    case 27: return keyEvent(Qt::Key_Escape, modifiers);
    }
    if (const int key = functionalKey(int(character)))
        return keyEvent(key, modifiers);
    // The keypad's digits and signs, from 0 on, type what they show.
    if (character >= 57399 && character <= 57416)
        character = U"0123456789./*-+\r=,"[character - 57399];
    // Other keys of kitty's, like Caps Lock and Play, type nothing.
    if (character < 32 || (character >= 57344 && character <= 63743))
        return std::nullopt;

    const bool command = modifiers & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier);
    if (command && base && character > 127)
        character = base;
    // Shift is part of a sign, like the ? it makes, but not of a letter.
    if ((modifiers & Qt::ShiftModifier) && !QChar::isLetter(character)) {
        if (shifted)
            character = shifted;
        modifiers &= ~Qt::ShiftModifier;
    }
    const char32_t upper = QChar::toUpper(character);
    QString text;
    if (!command)
        text = QString::fromUcs4(modifiers & Qt::ShiftModifier ? &upper : &character, 1);
    return keyEvent(int(upper), modifiers, text);
}

int hexChannel(QByteArrayView digits, bool *ok) {
    const int value = digits.toInt(ok, 16);
    if (!*ok || digits.isEmpty() || digits.size() > 4)
        return *ok = false, 0;
    return value * 255 / ((1 << (4 * digits.size())) - 1);
}

// rgb:7a7a/a2a2/f7f7, with one to four digits each, or #7aa2f7.
std::optional<QRgb> parseColor(QByteArrayView text) {
    QList<QByteArrayView> channels;
    if (text.startsWith("rgb:") || text.startsWith("rgba:")) {
        text = text.sliced(text.indexOf(':') + 1);
        for (qsizetype slash; (slash = text.indexOf('/')) >= 0; text = text.sliced(slash + 1))
            channels << text.first(slash);
        channels << text;
    } else if (text.startsWith('#') && text.size() == 7) {
        channels = {text.sliced(1, 2), text.sliced(3, 2), text.sliced(5, 2)};
    }
    if (channels.size() < 3)
        return std::nullopt;
    bool r, g, b;
    const QRgb color = qRgb(hexChannel(channels.at(0), &r), hexChannel(channels.at(1), &g), hexChannel(channels.at(2), &b));
    return r && g && b ? std::optional(color) : std::nullopt;
}

} // namespace

bool TerminalEvent::is(QKeySequence::StandardKey standard) const {
    return kind == Key && QKeyEvent(QEvent::KeyPress, key, modifiers, text).matches(standard);
}

QList<TerminalEvent> TerminalInput::read(const QByteArray &bytes) {
    m_buffer += bytes;
    QList<TerminalEvent> events;
    qsizetype at = 0;
    while (at < m_buffer.size()) {
        const qsizetype taken = take(QByteArrayView(m_buffer).sliced(at), &events);
        if (taken == 0)
            break;
        at += taken;
    }
    m_buffer.remove(0, at);
    return events;
}

int TerminalInput::patience() const {
    if (m_buffer.isEmpty() && !m_pasting)
        return 0;
    // Escape, or Alt with a key that starts a sequence, is there all at once.
    // The rest of a sequence can take its time over a slow connection, and
    // given up on too soon, it would be typed into the file.
    return !m_pasting && m_buffer.size() <= 2 ? 50 : 10000;
}

QList<TerminalEvent> TerminalInput::expire() {
    QList<TerminalEvent> events;
    const QByteArray pending = std::exchange(m_buffer, {});
    if (std::exchange(m_pasting, false)) {
        TerminalEvent paste;
        paste.kind = TerminalEvent::Paste;
        paste.text = QString::fromUtf8(pending);
        if (!paste.text.isEmpty())
            events << paste;
    } else if (pending == "\x1b") {
        events << keyEvent(Qt::Key_Escape);
    } else if (pending.size() == 2 && pending.at(0) == '\x1b') {
        takeCharacter(QByteArrayView(pending).sliced(1), Qt::AltModifier, &events);
    }
    return events;
}

qsizetype TerminalInput::take(QByteArrayView bytes, QList<TerminalEvent> *events) {
    if (m_pasting) {
        const qsizetype end = bytes.indexOf(PasteEnd);
        if (end < 0)
            return 0;
        m_pasting = false;
        TerminalEvent paste;
        paste.kind = TerminalEvent::Paste;
        paste.text = QString::fromUtf8(bytes.first(end));
        *events << paste;
        return end + PasteEnd.size();
    }
    if (bytes.at(0) != '\x1b')
        return takeCharacter(bytes, {}, events);
    if (bytes.size() == 1)
        return 0;
    switch (bytes.at(1)) {
    case '[':
        return takeControl(bytes, events);
    case ']':  // answers, up to a terminator
    case 'P':
    case '_':
    case '^':
    case 'X':
        return takeString(bytes, events);
    case 'O': {
        // How arrows and F1 to F4 come in some terminals.
        if (bytes.size() < 3)
            return 0;
        static const QHash<char, int> keys{{'A', Qt::Key_Up}, {'B', Qt::Key_Down}, {'C', Qt::Key_Right},
                                           {'D', Qt::Key_Left}, {'H', Qt::Key_Home}, {'F', Qt::Key_End},
                                           {'P', Qt::Key_F1}, {'Q', Qt::Key_F2}, {'R', Qt::Key_F3},
                                           {'S', Qt::Key_F4}, {'M', Qt::Key_Return}};
        if (const int key = keys.value(bytes.at(2)))
            *events << keyEvent(key);
        return 3;
    }
    case '\x1b':
        *events << keyEvent(Qt::Key_Escape);
        return 1;
    }
    // Alt puts an Escape before the key.
    const qsizetype taken = takeCharacter(bytes.sliced(1), Qt::AltModifier, events);
    return taken > 0 ? taken + 1 : 0;
}

qsizetype TerminalInput::takeCharacter(QByteArrayView bytes, Qt::KeyboardModifiers modifiers, QList<TerminalEvent> *events) {
    const uchar first = uchar(bytes.at(0));
    if (first < 32 || first == 127) {
        std::optional<TerminalEvent> key;
        if (first == uchar(m_erase) || first == 127)
            key = keyEvent(Qt::Key_Backspace, modifiers);
        else if (first == '\t' || first == '\r' || first == '\n' || first == 27)
            key = characterKey(first, modifiers);
        else if (first == 31)
            key = keyEvent(Qt::Key_Slash, modifiers | Qt::ControlModifier);
        else if (first > 0 && first <= 26)
            key = keyEvent(Qt::Key_A + first - 1, modifiers | Qt::ControlModifier);
        if (key)
            *events << *key;
        return 1;
    }
    // The middle of a character without its start.
    if (first >= 0x80 && first < 0xC0)
        return 1;
    const qsizetype length = first < 0x80 ? 1 : first < 0xE0 ? 2 : first < 0xF0 ? 3 : 4;
    if (bytes.size() < length)
        return 0;
    const QList<uint> characters = QString::fromUtf8(bytes.first(length)).toUcs4();
    if (characters.isEmpty())
        return length;
    const char32_t character = characters.first();
    // What's typed says what it is, capitals too; with Alt, which key matters.
    if (modifiers) {
        if (QChar::isUpper(character))
            modifiers |= Qt::ShiftModifier;
        if (const auto key = characterKey(QChar::toLower(character), modifiers))
            *events << *key;
    } else {
        *events << keyEvent(int(QChar::toUpper(character)), {}, QString::fromUcs4(&character, 1));
    }
    return length;
}

// ESC [ parameters final, where parameters are numbers with ; between them
// and : inside them.
qsizetype TerminalInput::takeControl(QByteArrayView bytes, QList<TerminalEvent> *events) {
    qsizetype i = 2;
    // The Linux console's F1 to F5.
    if (bytes.size() > 2 && bytes.at(2) == '[') {
        if (bytes.size() < 4)
            return 0;
        if (bytes.at(3) >= 'A' && bytes.at(3) <= 'E')
            *events << keyEvent(Qt::Key_F1 + bytes.at(3) - 'A');
        return 4;
    }
    while (i < bytes.size() && uchar(bytes.at(i)) >= 0x20 && uchar(bytes.at(i)) < 0x40)
        ++i;
    if (i >= bytes.size())
        return 0;
    const char final = bytes.at(i);
    const qsizetype used = i + 1;
    // A control character or an Escape in it means it was cut off.
    if (uchar(final) < 0x40 || uchar(final) > 0x7E)
        return i;

    QByteArrayView body = bytes.sliced(2, i - 2);
    char prefix = 0;
    if (!body.isEmpty() && QByteArrayView("<=>?").contains(body.at(0))) {
        prefix = body.at(0);
        body = body.sliced(1);
    }
    QList<QList<int>> parameters;
    for (const QByteArray &parameter : body.toByteArray().split(';')) {
        QList<int> parts;
        for (const QByteArray &part : parameter.split(':'))
            parts << part.toInt();
        parameters << parts;
    }
    auto number = [&](int parameter, int part = 0) { return parameters.value(parameter).value(part); };

    TerminalEvent event;
    // The mouse: in numbers, or in terminals older than that, in three bytes
    // that don't say which button was let go.
    const bool bytesReport = final == 'M' && body.isEmpty() && !prefix;
    if (bytesReport || (prefix == '<' && (final == 'M' || final == 'm'))) {
        if (bytesReport && bytes.size() < used + 3)
            return 0;
        const int code = bytesReport ? uchar(bytes.at(used)) - 32 : number(0);
        event.at = bytesReport ? QPoint(uchar(bytes.at(used + 1)) - 33, uchar(bytes.at(used + 2)) - 33)
                               : QPoint(number(1) - 1, number(2) - 1);
        event.modifiers.setFlag(Qt::ShiftModifier, code & 4);
        event.modifiers.setFlag(Qt::AltModifier, code & 8);
        event.modifiers.setFlag(Qt::ControlModifier, code & 16);
        const int which = code & 3;
        if (code & 64) {
            event.kind = TerminalEvent::Wheel;
            const QPoint steps[] = {{0, -1}, {0, 1}, {-1, 0}, {1, 0}};
            event.steps = steps[which];
        } else if (code & 32) {
            event.kind = TerminalEvent::Move;
        } else {
            const Qt::MouseButton buttons[] = {Qt::LeftButton, Qt::MiddleButton, Qt::RightButton, Qt::LeftButton};
            event.kind = final == 'm' || which == 3 ? TerminalEvent::Release : TerminalEvent::Press;
            event.button = buttons[which];
        }
        // The buttons on a mouse's side have nothing to do here.
        if (!(code & 128))
            *events << event;
        return used + (bytesReport ? 3 : 0);
    }
    if (prefix == '?') {
        if (final == 'c')
            event.kind = TerminalEvent::Answered;
        else if (final == 'u')
            event.kind = TerminalEvent::ExtendedKeys;
        else if (final == 'n' && number(0) == 997)
            event.kind = TerminalEvent::Recolored;
        else
            return used;
        *events << event;
        return used;
    }
    if (prefix)
        return used;

    // A key let go, which kitty can report, isn't one pressed.
    if (number(1, 1) == 3)
        return used;
    const Qt::KeyboardModifiers modifiers = modifiersFrom(number(1));
    static const QHash<char, int> letters{
        {'A', Qt::Key_Up}, {'B', Qt::Key_Down}, {'C', Qt::Key_Right}, {'D', Qt::Key_Left}, {'H', Qt::Key_Home},
        {'F', Qt::Key_End}, {'P', Qt::Key_F1}, {'Q', Qt::Key_F2}, {'R', Qt::Key_F3}, {'S', Qt::Key_F4}};
    static const QHash<int, int> numbers{
        {1, Qt::Key_Home}, {2, Qt::Key_Insert}, {3, Qt::Key_Delete}, {4, Qt::Key_End}, {5, Qt::Key_PageUp},
        {6, Qt::Key_PageDown}, {7, Qt::Key_Home}, {8, Qt::Key_End}, {11, Qt::Key_F1}, {12, Qt::Key_F2},
        {13, Qt::Key_F3}, {14, Qt::Key_F4}, {15, Qt::Key_F5}, {17, Qt::Key_F6}, {18, Qt::Key_F7},
        {19, Qt::Key_F8}, {20, Qt::Key_F9}, {21, Qt::Key_F10}, {23, Qt::Key_F11}, {24, Qt::Key_F12},
        {29, Qt::Key_Menu}};
    std::optional<TerminalEvent> key;
    switch (final) {
    case 'u':
        key = characterKey(char32_t(number(0)), modifiers, char32_t(number(0, 1)), char32_t(number(0, 2)));
        break;
    case 'Z':
        key = keyEvent(Qt::Key_Tab, modifiers | Qt::ShiftModifier);
        break;
    case 'I':
        event.kind = TerminalEvent::Focused;
        key = event;
        break;
    case '~':
        if (number(0) == 200) {
            m_pasting = true;
        } else if (number(0) == 27) {
            // xterm's form: the character comes last, as Shift made it.
            const char32_t character = char32_t(number(2));
            key = characterKey(QChar::isLetter(character) ? QChar::toLower(character) : character, modifiers);
        } else if (number(0) == 28) {
            // Shift+F3 on the Linux console, which numbers it F15.
            key = keyEvent(Qt::Key_F3, Qt::ShiftModifier);
        } else if (const int named = numbers.value(number(0))) {
            key = keyEvent(named, modifiers);
        }
        break;
    default:
        if (const int named = letters.value(final))
            key = keyEvent(named, modifiers);
    }
    if (!m_extended && (final == 'u' || (final == '~' && number(0) == 27))) {
        m_extended = true;
        event.kind = TerminalEvent::ExtendedKeys;
        *events << event;
    }
    if (key)
        *events << *key;
    return used;
}

// ESC ] or ESC P, then text up to ESC \ or, in some terminals, a BEL.
qsizetype TerminalInput::takeString(QByteArrayView bytes, QList<TerminalEvent> *events) {
    qsizetype end = -1, used = 0;
    for (qsizetype i = 2; i < bytes.size(); ++i) {
        if (bytes.at(i) == '\a') {
            end = i;
            used = i + 1;
            break;
        }
        if (bytes.at(i) == '\x1b') {
            if (i + 1 >= bytes.size())
                return 0;
            // Anything but the terminator after an Escape: it was cut off.
            end = i;
            used = bytes.at(i + 1) == '\\' ? i + 2 : i;
            break;
        }
    }
    if (end < 0)
        return 0;
    const QByteArrayView body = bytes.sliced(2, end - 2);
    TerminalEvent event;
    if (bytes.at(1) == 'P') {
        if (body.startsWith(">|")) {
            event.kind = TerminalEvent::Name;
            event.text = QString::fromUtf8(body.sliced(2));
            *events << event;
        }
        return used;
    }
    if (bytes.at(1) != ']')
        return used;

    const QList<QByteArray> parts = body.toByteArray().split(';');
    const int command = parts.first().toInt();
    if (command == 52 && parts.size() >= 3) {
        event.kind = TerminalEvent::Clipboard;
        event.text = QString::fromUtf8(QByteArray::fromBase64(parts.at(2)));
        *events << event;
    } else if ((command == 10 || command == 11) && parts.size() >= 2) {
        if (const auto color = parseColor(parts.at(1))) {
            event.kind = TerminalEvent::Color;
            event.number = command == 10 ? TerminalEvent::TextColor : TerminalEvent::PageColor;
            event.color = *color;
            *events << event;
        }
    } else if (command == 4) {
        for (qsizetype i = 1; i + 1 < parts.size(); i += 2) {
            const auto color = parseColor(parts.at(i + 1));
            const int number = parts.at(i).toInt();
            if (color && number >= 0 && number < 16) {
                event.kind = TerminalEvent::Color;
                event.number = number;
                event.color = *color;
                *events << event;
            }
        }
    }
    return used;
}
