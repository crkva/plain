#include "highlighter.h"

#include "language.h"
#include "theme.h"

#include <QHash>
#include <QTextBlock>
#include <QTextDocument>
#include <QTextLayout>
#include <algorithm>
#include <functional>
#include <iterator>

namespace {
// What a point in a file is inside of, outermost first: the file itself, then
// each region open there.
struct Region {
    const Language *language = nullptr;
    const Rule *rule = nullptr; // what opened it; the file itself has none
    QString close;
    int depth = 0;              // pairs open in it, or the indentation its lines are past

    bool is(int how) const { return rule && (rule->how & how); }
    // The color of what's in it and isn't anything else.
    Token text() const { return rule && rule->inside.isEmpty() ? rule->token : language->text; }
    bool operator==(const Region &other) const {
        return language == other.language && rule == other.rule && depth == other.depth && close == other.close;
    }
};
using Regions = QVector<Region>;

size_t qHash(const Region &region, size_t seed = 0) {
    return qHashMulti(seed, region.language, region.rule, region.close, region.depth);
}

// A line hands the next one a single number, so each way for a line to end
// gets its own. 0 is the start of a file.
struct Endings {
    QVector<Regions> all{Regions()};
    QHash<Regions, int> numbers{{Regions(), 0}};

    static Endings &known() {
        static Endings endings;
        return endings;
    }
    int number(const Regions &regions) {
        const auto known = numbers.constFind(regions);
        if (known != numbers.constEnd())
            return *known;
        numbers.insert(regions, int(all.size()));
        all.append(regions);
        return int(all.size()) - 1;
    }
};

using Emit = std::function<void(qsizetype start, qsizetype length, Token token)>;

bool isBracket(QChar c) { return QStringView(u"()[]{}<>").contains(c); }
QChar turned(QChar bracket) {
    static const QStringView all = u"()[]{}<>";
    const qsizetype i = all.indexOf(bracket);
    return i < 0 ? bracket : all.at(i ^ 1);
}

// Colors one line, from what it starts inside of to what it ends inside of.
class LineScan {
public:
    LineScan(const QString &text, Regions *regions, const Emit &emitToken)
        : m_text(text), m_size(text.size()), m_regions(*regions), m_emit(emitToken) {}

    void run(const Language &file) {
        start(file);
        const QString &lead = m_regions.last().language->lead;
        while (m_lead < m_size && (m_text.at(m_lead).isSpace() || lead.contains(m_text.at(m_lead))))
            ++m_lead;
        bound();
        while (i < m_size) {
            if (i >= m_end)
                close(m_bounding);
            else
                step();
        }
        flush();
        send();

        // Only some regions go on over lines, and none outlives what it's in.
        for (int r = 1; r < m_regions.size(); ++r) {
            if (m_regions.at(r).is(Rule::Lines | Rule::Alone | Rule::Deeper | Rule::Paragraph)
                || (m_regions.at(r).is(Rule::Carried) && endsInBackslash()))
                continue;
            m_regions.resize(r);
            break;
        }
        // Of two heredocs the first comes first, so it's the one inside.
        std::copy(m_below.crbegin(), m_below.crend(), std::back_inserter(m_regions));
    }

    // Leaves only what the line's text is in, for Ctrl+/. True if the text
    // starts by closing something: ``` or </script>.
    bool runToText(const Language &file) {
        if (start(file))
            return true;
        i = m_indent;
        bound();
        const Region &last = m_regions.constLast();
        if (m_bounding > 0 && m_end == i)
            m_regions.resize(m_bounding);
        else if (!last.close.isEmpty() && !last.is(Rule::Alone) && last.depth == 0 && isAt(last.close))
            m_regions.removeLast();
        else
            return false;
        return true;
    }

private:
    bool start(const Language &file) {
        m_top = m_regions.isEmpty();
        if (m_top)
            m_regions.append({&file, nullptr, {}, 0});
        m_indent = pastSpace(0);
        m_end = m_size;
        return closeWholeLines();
    }

    QChar at(qsizetype position) const { return position < m_size ? m_text.at(position) : QChar(); }
    bool isAt(const QString &text) const { return QStringView(m_text).sliced(i).startsWith(text); }
    qsizetype pastSpace(qsizetype from) const {
        while (from < m_size && m_text.at(from).isSpace())
            ++from;
        return from;
    }
    bool endsInBackslash() const {
        qsizetype backslashes = 0;
        while (backslashes < m_size && m_text.at(m_size - 1 - backslashes) == '\\')
            ++backslashes;
        return backslashes % 2;
    }

    void send() {
        if (m_token != Token::None && m_tokenEnd > m_tokenStart)
            m_emit(m_tokenStart, m_tokenEnd - m_tokenStart, m_token);
    }
    // Tokens of one color that touch go out as one: Qt lays a line's color
    // ranges out in quadratic time.
    void put(qsizetype start, qsizetype end, Token token) {
        if (token == m_token && start == m_tokenEnd) {
            m_tokenEnd = end;
            return;
        }
        send();
        m_tokenStart = start;
        m_tokenEnd = end;
        m_token = token;
    }
    // Colors what's been passed over with its region's own color.
    void flush() {
        if (i > m_done)
            put(m_done, i, m_regions.last().text());
        m_done = i;
    }
    void take(qsizetype end, Token token) {
        if (token == Token::None) {
            i = end;
            return;
        }
        flush();
        put(i, end, token);
        m_done = i = end;
    }

    // Heredocs and fences end at a line of their own, a YAML block at a line
    // that isn't as far in, and a paragraph at a blank one. True if there's
    // nothing more to the line.
    bool closeWholeLines() {
        for (int r = 1; r < m_regions.size(); ++r) {
            const Region region = m_regions.at(r);
            const bool blank = m_indent == m_size;
            if (blank ? region.is(Rule::Paragraph) : region.is(Rule::Deeper) && m_indent <= region.depth) {
                m_regions.resize(r);
                return false;
            }
            // Of two heredocs, the second waits for the first to end.
            const bool waits = region.is(Rule::Below) && r + 1 < m_regions.size() && m_regions.at(r + 1).is(Rule::Below);
            // Front matter ends only at the margin.
            if (!region.is(Rule::Alone) || waits || (region.is(Rule::Top) && m_indent > 0))
                continue;
            qsizetype from = m_indent;
            while (from < m_size && m_text.at(from) == '>') // a fence in a quote
                from = pastSpace(from + 1);
            // Any of its lines will do.
            QStringView close;
            for (const QStringView one : QStringView(region.close).split(u'\n'))
                if (QStringView(m_text).sliced(from).startsWith(one))
                    close = one;
            if (close.isEmpty())
                continue;
            qsizetype end = from + close.size();
            const QChar last = close.back();
            while ((last == '`' || last == '~') && at(end) == last) // a fence can be longer than it has to
                ++end;
            if (region.is(Rule::Shared) ? at(end).isLetterOrNumber() || at(end) == '_' : pastSpace(end) < m_size)
                continue;
            m_regions.resize(r);
            i = m_done = m_indent;
            take(end, region.rule->token);
            return true;
        }
        return false;
    }

    // What </script> or %> ends, it ends inside a string too. So the outermost
    // of those that closes on this line is where all that's in it has to stop.
    void bound() {
        for (int r = 1; r < m_regions.size() && m_bounding == 0; ++r) {
            if (!m_regions.at(r).is(Rule::Outright) || m_regions.at(r).is(Rule::Alone))
                continue;
            const qsizetype end = m_text.indexOf(m_regions.at(r).close, i, Qt::CaseInsensitive);
            if (end >= 0) {
                m_end = end;
                m_bounding = r;
            }
        }
    }

    // Leaves a region, and all that's still open in it.
    void leave(int r) {
        flush();
        m_regions.resize(r);
        if (r <= m_bounding) {
            m_bounding = 0;
            m_end = m_size;
        }
    }

    void close(int r) {
        const Region region = m_regions.at(r);
        leave(r);
        put(i, i + region.close.size(), region.rule->token);
        m_done = i += region.close.size();
        m_last = region.close.back();
        if (region.rule->then)
            enter(*region.rule->then, {});
    }

    void enter(const Rule &rule, const QStringList &captured) {
        flush();
        Region region;
        region.rule = &rule;
        region.close = QString(rule.close).replace("\\1", captured.value(1));
        if (rule.close == "\\1" && region.close.size() == 1 && !(rule.how & Rule::Alone))
            region.close = turned(region.close.at(0));
        // A fence can name a language Plain doesn't have, or none at all.
        const QString named = captured.value(2);
        region.language = &Language::named(rule.inside.isEmpty() ? "text" : rule.inside != "\\2" ? rule.inside
                                           : Language::isKnown(named) ? named : "string");
        if (rule.how & Rule::Deeper) // than its key, or than the dash it's right after
            region.depth = int(i > m_lead + 2 ? m_lead : m_text.lastIndexOf('-', i));
        if (rule.how & Rule::Below) {
            m_below.append(region);
            return;
        }
        m_regions.append(region);
        m_last = QChar();
        if (rule.how & Rule::Outright)
            bound();
    }

    bool opens(const Rule &rule) const {
        return (!(rule.how & Rule::First) || i == m_indent || i == m_lead)
            && (!(rule.how & Rule::Top) || (m_top && i == 0))
            && (!(rule.how & Rule::Ends) || m_regions.size() > 1)
            && (!(rule.how & Rule::Value) || !isValue(m_last));
    }
    static bool isValue(QChar c) { return c.isLetterOrNumber() || QStringView(u"_)]}\"'`$").contains(c); }

    QRegularExpressionMatch matches(const Rule &rule) const {
        return rule.open.matchView(m_text, i, QRegularExpression::NormalMatch, Anchored);
    }
    bool passes(const Language &language, QChar c) const {
        for (quint64 some = language.rulesAt(c); some; some &= some - 1)
            if (const Rule &rule = language.rules.at(qCountTrailingZeroBits(some));
                rule.token == Token::None && rule.close.isEmpty() && opens(rule) && matches(rule).hasMatch())
                return true;
        return false;
    }

    void step() {
        const QChar c = m_text.at(i);
        const Region &region = m_regions.constLast();
        const Language &language = *region.language;

        if (region.is(Rule::Escapes) && c == '\\') {
            i = qMin(i + 2, m_end);
            return;
        }
        if (!region.close.isEmpty() && !region.is(Rule::Alone)) {
            const bool closes = isAt(region.close);
            if (region.is(Rule::Pairs) && isBracket(region.close.back())) {
                const bool opening = c == turned(region.close.back());
                if (opening || (region.depth > 0 && c == region.close.back())) {
                    m_regions.last().depth += opening ? 1 : -1;
                    pass(c);
                    return;
                }
            } else if (region.is(Rule::Nests)) {
                const auto again = matches(*region.rule);
                if (again.hasMatch() || (closes && region.depth > 0)) {
                    i = qMin(i + (again.hasMatch() ? again.capturedLength() : region.close.size()), m_end);
                    m_regions.last().depth += again.hasMatch() ? 1 : -1;
                    return;
                }
            }
            // Unless a rule says it only looks like it, as ''${ in Nix's ''...''.
            if (closes && !passes(language, c)) {
                close(int(m_regions.size()) - 1);
                return;
            }
        }

        for (quint64 some = language.rulesAt(c); some; some &= some - 1) {
            const Rule &rule = language.rules.at(qCountTrailingZeroBits(some));
            if (!opens(rule))
                continue;
            const auto match = matches(rule);
            if (!match.hasMatch())
                continue;
            const bool region = !rule.close.isEmpty() || !rule.inside.isEmpty() || (rule.how & Rule::Deeper);
            if (!region && match.capturedLength() == 0 && !(rule.how & Rule::Ends))
                continue;
            const qsizetype start = i;
            take(qMin(match.capturedEnd(), m_end), rule.token);
            if (rule.token == Token::Keyword)
                m_last = QChar();
            else if (rule.token != Token::Comment && i > start)
                m_last = '_'; // a value, whatever it's written with
            if (rule.how & Rule::Names)
                m_naming = Token::Key;
            if (rule.how & Rule::Ends)
                leave(int(m_regions.size()) - 1);
            else if (region)
                enter(rule, match.capturedTexts());
            return;
        }
        if (!language.words) {
            ++i;
            return;
        }

        const QChar before = i > 0 ? m_text.at(i - 1) : QChar();
        const bool wordStart = !isWord(language, before);
        if (wordStart && (c.isDigit() || ((c == '-' || (c == '.' && before != '.')) && at(i + 1).isDigit())))
            number(language);
        else if (wordStart && (c.isLetter() || c == '_' || (c != '-' && c != '.' && language.marks.contains(c))))
            word(language);
        else
            pass(c);
    }

    // Punctuation, and whatever else means nothing by itself.
    void pass(QChar c) {
        ++i;
        if (c.isSpace())
            return;
        m_last = c;
        if (c == ':')
            m_case = false;
        if (!QStringView(u"*&~!@.:<").contains(c))
            m_naming = Token::None;
    }

    static bool isWord(const Language &language, QChar c) { return c.isLetterOrNumber() || language.marks.contains(c); }

    void number(const Language &language) {
        // In config, 1.x and 10.0.0.1 are one; in code, 3.times isn't.
        const bool dotted = language.marks.contains('.');
        qsizetype j = i + 1;
        for (; j < m_end; ++j) {
            const QChar c = m_text.at(j);
            const bool exponent = (c == '-' || c == '+') && m_text.at(j - 1).toLower() == 'e' && at(j + 1).isDigit()
                                  && !QStringView(m_text).sliced(i, j - i).contains('x');
            if (!c.isLetterOrNumber() && c != '_' && !(c == '.' && (dotted || at(j + 1).isDigit())) && !exponent)
                break;
        }
        take(j, Token::Number);
        m_last = '0';
        m_naming = Token::None;
    }

    void word(const Language &language) {
        qsizetype j = i + 1;
        while (j < m_end && isWord(language, m_text.at(j)))
            ++j;
        if (j < m_end && language.tails.contains(m_text.at(j)) && at(j + 1) != '=')
            ++j;
        const QString word = m_text.sliced(i, j - i);
        const QString name = language.anyCase ? word.toLower() : word;
        // b in a.b, though not in a..b.
        const bool member = i > 0 && m_text.at(i - 1) == '.' && !(i > 1 && m_text.at(i - 2) == '.');
        if (!member)
            m_chain = i;

        const qsizetype after = pastSpace(j);
        const QChar next = at(after), follow = at(after + 1);
        const bool against = after == j;
        const bool key = isKey(language, next, follow, against);

        const bool command = language.starts.isEmpty() || m_last.isNull() || language.starts.contains(m_last);
        const bool keyword = command && language.keywords.contains(name);
        bool reserved = !member && (keyword || language.constants.contains(name));
        // Where a : is right against it, almost any word can be a key.
        static const QSet<QString> labels{"default", "else", "public", "private", "protected"};
        if (key && reserved && next == ':' && language.colons == Language::Hugged && !labels.contains(name))
            reserved = false;
        const bool isNamed = !against && (next.isLetter() || QStringView(u"_${*[(\"'#@`").contains(next));

        Token token = Token::None;
        if (reserved)
            token = keyword ? Token::Keyword : Token::Constant;
        else if (!member && !key && isNamed && language.contextual.contains(name))
            token = Token::Keyword;
        else if (!member && !against && i == m_indent && next != '=' && language.openers.contains(name)
                 && QStringView(u":({[").contains(QStringView(m_text).trimmed().back()))
            token = Token::Keyword;
        else if (language.blocks && next == '{')
            token = Token::Keyword;
        else if (key)
            token = Token::Key;
        else if ((!member && language.types.contains(name)) || isType(language, word, member, next))
            token = Token::Type;
        else if (m_naming != Token::None)
            token = m_naming;

        // The name can be further on: fn in "const fn x", after a type, or
        // last in Foo::Bar, a.b and Lua's a:b.
        const bool goesOn = m_naming != Token::None
            && (token == Token::Keyword || (token == Token::Type && !against && next.isLetter())
                || (against && (next == '.' || (next == ':' && (follow == ':' || language.colons == Language::Never)))));
        if (token == Token::Keyword && language.definers.contains(name))
            m_naming = Token::Key;
        else if (token == Token::Keyword && language.typers.contains(name))
            m_naming = Token::Type;
        else if (!goesOn)
            m_naming = Token::None;
        m_case |= token == Token::Keyword && name == QLatin1String("case");
        m_wasType = token == Token::Type;

        take(j, token);
        m_last = token == Token::Keyword ? QChar() : '_';
    }

    // Whether a word with these after it is given something: a value, or a
    // type. := and ?: count too, where the language has them.
    bool isKey(const Language &language, QChar next, QChar follow, bool against) const {
        const bool first = m_chain <= m_lead;
        const bool listed = !m_last.isNull() && QStringView(u"{,(;").contains(m_last);
        if ((next == '=' && !language.notEquals.contains(follow))
            || (next == ':' && follow == '=' && language.colons != Language::Never))
            return language.equals == Language::Anywhere
                || (language.equals != Language::Never && first)
                || (language.equals >= Language::Argument && against)
                || (language.equals == Language::Listed && listed);
        const bool optional = next == '?' && follow == ':' && against;
        if (!optional && (next != ':' || follow == ':'))
            return false;
        const bool spaced = follow.isNull() || follow.isSpace();
        if (language.colons == Language::Hugged)
            return against && !m_case && (listed || spaced || optional);
        return language.colons == Language::Listed && (listed || (first && spaced));
    }

    // Path, and Repo in MyApp.Repo, but not MAX_SIZE, nor WriteLine in
    // Console.WriteLine(...).
    bool isType(const Language &language, const QString &word, bool member, QChar next) const {
        if (!language.capitals || !word.at(0).isUpper() || (member && (!m_wasType || next == '(')))
            return false;
        return word.size() == 1 || std::any_of(word.begin(), word.end(), [](QChar c) { return c.isLower(); });
    }

    // Text is checked once a line, in scan(), rather than at every match.
    static constexpr auto Anchored = QRegularExpression::AnchorAtOffsetMatchOption
                                   | QRegularExpression::DontCheckSubjectStringMatchOption;

    const QString &m_text;
    const qsizetype m_size;
    Regions &m_regions;
    Regions m_below;           // to open with the next line
    const Emit &m_emit;

    qsizetype i = 0;           // how far the scan is,
    qsizetype m_done = 0;      // how far the colors are,
    qsizetype m_end = 0;       // and where it has to stop,
    int m_bounding = 0;        // for which region; none if 0
    qsizetype m_indent = 0;    // the first thing on the line,
    qsizetype m_lead = 0;      // and the first past a list's dash
    bool m_top = false;
    qsizetype m_tokenStart = 0, m_tokenEnd = 0;
    Token m_token = Token::None;

    // What came before, for what a word or a / means. m_last is none at the
    // start of a line and after a keyword, where anything can come.
    QChar m_last;
    qsizetype m_chain = 0;     // where a.b.c began
    Token m_naming = Token::None;
    bool m_wasType = false;
    bool m_case = false;       // between a case and its :
};

// Colors a line. Takes the number the line before ended with, and returns its
// own.
int scan(const Language &language, const QString &text, int state, const Emit &emitToken) {
    Endings &endings = Endings::known();
    Regions regions = endings.all.value(state);
    if (QStringView(text).isValidUtf16()) {
        LineScan(text, &regions, emitToken).run(language);
    } else {
        // Half a character, which only an edit can leave: stand something
        // else in for it.
        QString valid = text;
        for (qsizetype i = 0; i < valid.size(); ++i) {
            if (valid.at(i).isHighSurrogate() && i + 1 < valid.size() && valid.at(i + 1).isLowSurrogate())
                ++i;
            else if (valid.at(i).isSurrogate())
                valid[i] = QChar::ReplacementCharacter;
        }
        LineScan(valid, &regions, emitToken).run(language);
    }
    return endings.number(regions);
}

// The comments of what's innermost. JSON has none, not those of the page it's
// in, and neither has a fence in a language Plain doesn't know. A string has
// those of what it's in.
QString commentIn(const Regions &regions) {
    for (auto region = regions.crbegin(); region != regions.crend(); ++region) {
        const QString inside = region->rule ? region->rule->inside : QString();
        if (!region->language->comment.isEmpty() || inside == "\\2" || (!inside.isEmpty() && Language::isKnown(inside)))
            return region->language->comment;
    }
    return {};
}

// Keeps as much of the first as the second has too, however many brackets are
// open in it by then.
void keepShared(Regions *regions, const Regions &others) {
    const auto same = [](const Region &a, const Region &b) {
        return a.language == b.language && a.rule == b.rule && a.close == b.close;
    };
    const auto end = std::mismatch(regions->begin(), regions->end(), others.begin(), others.end(), same).first;
    regions->erase(end, regions->end());
}
}

Highlighter::Highlighter(QTextDocument *document, Theme *theme)
    : QObject(document), m_document(document), m_theme(theme) {
    updateFormats();
    // Plain text has no colors, so typing in it costs nothing here.
    connect(document, &QTextDocument::contentsChange, this, [this](int from, int, int added) {
        if (!m_marking && m_language != "text")
            highlight(from, from + added);
    });
    // The theme also changes for corner rounding and text size; only new
    // colors are worth recoloring the file for.
    if (theme)
        connect(theme, &Theme::changed, this, [this] {
            if (updateFormats())
                rehighlight();
        });
}

// Without recolor, the caller is about to replace the text, which colors it
// as it arrives; recoloring the old text first would be wasted.
void Highlighter::setLanguage(const QString &language, bool recolor) {
    if (language == m_language)
        return;
    m_language = language;
    if (recolor)
        rehighlight();
}

void Highlighter::rehighlight() {
    highlight(0, m_document->characterCount());
}

QStringList Highlighter::commentPrefixes(const QList<QTextBlock> &lines) const {
    const Language &file = Language::named(m_language);
    QStringList prefixes;
    // What the first line is in, and then only as much of that as the next are
    // in too. A script whose tag is among the lines is commented as the tag
    // is, since it's no script without it.
    Regions around;
    for (const QTextBlock &line : lines) {
        const QString text = line.text();
        Regions regions = Endings::known().all.value(qMax(0, line.previous().userState()));
        if (regions.isEmpty())
            regions.append({&file, nullptr, {}, 0});
        if (prefixes.isEmpty())
            around = regions;
        else
            keepShared(&around, regions);
        const Regions before = around;
        const bool closes = LineScan(text, &regions, [](auto...) {}).runToText(file);
        keepShared(&around, regions);
        // What closes something from further up has to stay, or all that comes
        // after would be in it.
        const bool stays = closes && around.size() < before.size()
            && (before.at(around.size()).is(Rule::Alone | Rule::Outright) || commentIn(before) != commentIn(around));
        prefixes << (stays ? QString() : commentIn(around));
    }
    return prefixes;
}

// Colors the blocks from `from` to `to`, and on past them while the state a
// block hands the next one keeps changing (an opened or closed multi-line
// comment). Like QSyntaxHighlighter, except the TextEdit hears about it once:
// QSyntaxHighlighter marks every block dirty separately, and Qt Quick's
// TextEdit relays out on each, which made a 10,000-line file take seconds.
void Highlighter::highlight(int from, int to) {
    const Language &language = Language::named(m_language);
    const bool none = m_language == "text";
    QTextBlock block = m_document->findBlock(from);
    if (!block.isValid())
        return;
    const int start = block.position();
    int end = start;
    int state = block.previous().isValid() ? qMax(0, block.previous().userState()) : 0;

    for (; block.isValid(); block = block.next()) {
        const bool inRange = block.position() <= to;
        QList<QTextLayout::FormatRange> ranges;
        int next = none ? 0 : state;
        const QString text = block.text();
        // A long line is still scanned, uncolored, so a comment or string it
        // opens or closes is carried to the lines after it.
        if (!none)
            next = scan(language, text, state, [&](qsizetype at, qsizetype length, Token token) {
                if (text.size() <= LongLine)
                    ranges.append({int(at), int(length), m_formats[int(token)]});
            });
        const int previousNext = block.userState();
        block.layout()->setFormats(ranges);
        block.setUserState(next);
        end = block.position() + block.length();
        state = next;
        if (!inRange && next == previousNext)
            break;
    }

    m_marking = true;
    m_document->markContentsDirty(start, qMin(end, m_document->characterCount()) - start);
    m_marking = false;
}

bool Highlighter::updateFormats() {
    const auto color = [this](QColor (Theme::*of)() const, const char *fallback) {
        return m_theme ? (m_theme->*of)() : QColor(fallback);
    };
    QTextCharFormat formats[int(Token::Count)];
    const auto set = [&](Token token, const QColor &color) { formats[int(token)].setForeground(color); };
    set(Token::Comment, color(&Theme::secondaryForeground, "#808080"));
    set(Token::String, color(&Theme::green, "#92a593"));
    set(Token::Number, color(&Theme::orange, "#eb8b54"));
    set(Token::Key, color(&Theme::blue, "#7d82d9"));
    set(Token::Keyword, color(&Theme::magenta, "#c89dc1"));
    set(Token::Constant, color(&Theme::yellow, "#E9BB4F"));
    set(Token::Type, color(&Theme::cyan, "#a3bfd1"));
    set(Token::Heading, color(&Theme::blue, "#7d82d9"));
    set(Token::Removed, color(&Theme::red, "#ED5B5A"));
    formats[int(Token::Comment)].setFontItalic(true);
    formats[int(Token::Emphasis)].setFontItalic(true);
    formats[int(Token::Heading)].setFontWeight(QFont::Bold);
    formats[int(Token::Strong)].setFontWeight(QFont::Bold);

    const bool changed = !std::equal(std::begin(formats), std::end(formats), std::begin(m_formats));
    std::copy(std::begin(formats), std::end(formats), std::begin(m_formats));
    return changed;
}

QString Highlighter::tokens(const QString &language, const QStringList &lines) {
    QStringList out;
    int state = 0;
    for (const QString &line : lines) {
        QString marks(line.size(), '.');
        state = scan(Language::named(language), line, state, [&](qsizetype start, qsizetype length, Token token) {
            for (qsizetype k = start; k < start + length && k < marks.size(); ++k)
                marks[k] = QLatin1String(".csnkwxthber").at(int(token));
        });
        out << marks;
    }
    return out.join('\n');
}
