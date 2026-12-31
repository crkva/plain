#pragma once

#include <QRegularExpression>
#include <QSet>
#include <QString>
#include <QVector>
#include <memory>

// What a piece of text is, and so its color.
enum class Token : uchar {
    None, Comment, String, Number, Key, Keyword, Constant, Type,
    Heading, Strong, Emphasis, // Markdown's
    Removed,                   // a diff's; its added lines are strings
    Count
};

// Something a language has besides words and numbers: a comment, a string, a
// variable. Where `open` matches, that much is colored. A rule with a close or
// an inside opens a region there, which goes on to its close, or without one
// to the end of the line. What's in it is read as the language `inside` names,
// or without one is all the rule's own color.
struct Rule {
    enum How {
        First = 1 << 0,     // opens only as the first thing on a line,
        Top = 1 << 1,       // only on the first line of a file,
        Value = 1 << 2,     // or only where a value can come: / divides after one
        Escapes = 1 << 3,   // a backslash takes the next character with it
        Lines = 1 << 4,     // goes on over lines,
        Carried = 1 << 5,   // or only over one that ends in a backslash
        Nests = 1 << 6,     // can hold another of itself, as Rust's comments do
        Pairs = 1 << 7,     // brackets in it come in pairs: ${ {a: 1}.a }
        Alone = 1 << 8,     // closes at a line of its own: a heredoc, a fence,
        Shared = 1 << 15,   // or at the start of one with more on it: PHP's EOT;
        Below = 1 << 9,     // starts on the next line
        Deeper = 1 << 10,   // goes on while lines are indented further: YAML's |
        Outright = 1 << 11, // closes whatever is open in it: </script>
        Ends = 1 << 12,     // closes the region it's found in: />
        Names = 1 << 13,    // the word after it is a name: #define X
        Paragraph = 1 << 14, // goes on over lines, but not past a blank one
    };

    Rule(const QString &starts, const QString &open, Token token, int how = 0, const QString &close = {},
         const QString &inside = {});
    // This, and then another region where its own closes: what <script> opens.
    Rule followed(const Rule &next) const;

    QString starts; // the characters it can start with, so it costs nothing elsewhere; any, if empty
    QRegularExpression open;
    Token token;
    int how;
    QString close;  // \1 is what open's first group matched, a bracket turned around;
                    // one Alone can have several, a line each
    QString inside; // or \2, what its second group did: the language a fence names
    std::shared_ptr<const Rule> then;
};

// How a language is read: its rules, and then its words and numbers. Adding
// one is an entry in language.cpp, and a sample of what's tricky about it in
// tests/languages.txt.
struct Language {
    // Where the word before a = or a : is a key.
    enum Keys {
        Never,
        First,    // first on its line,
        Argument, // or also right against it: name=value
        Listed,   // or also after a { ( , or ;
        Hugged,   // right against it, anywhere
        Anywhere,
    };

    QVector<Rule> rules;
    Token text = Token::None; // what nothing else colors: a string, around its ${...}
    bool words = true;        // whether it has words and numbers, or only rules

    QString marks = "_-.";    // what a word can hold besides letters and digits,
    QString tails;            // and what it can end in: empty?
    bool anyCase = false;     // SELECT is select
    bool capitals = false;    // a capitalized word is a type
    bool blocks = false;      // name { opens a section
    QSet<QString> keywords, constants, types;
    QSet<QString> contextual; // keywords only before a name: type X, but not type == 1
    QSet<QString> openers;    // keywords only first on a line that opens a block: match x:
    QSet<QString> definers;   // the word after one is a name,
    QSet<QString> typers;     // or a type's
    QString starts;           // keywords only where a command starts: first, or after one of these
    Keys equals = Never;
    Keys colons = Never;
    QString notEquals = "=";  // what after a = makes it something else: ==, =>
    QString lead = "-{,";     // what can come before the first thing on a line

    QString comment;          // what Ctrl+/ puts in front of a line
    QString indent = "    ";  // a new file's

    // The rules that can start with a character, as bits.
    quint64 rulesAt(QChar c) const { return c.unicode() < 128 ? m_rulesAt[c.unicode()] : m_rulesAnywhere; }

    // By the name a file or a Markdown fence calls it; plain text if unknown.
    static const Language &named(const QString &name);
    static bool isKnown(const QString &name);
    static QStringList names();
    // By file name, then extension, then a shebang on the first line.
    static QString of(const QString &path, const QString &firstLine);

private:
    friend struct Languages;
    void index();

    quint64 m_rulesAt[128] = {};
    quint64 m_rulesAnywhere = 0;
};
