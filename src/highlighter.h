#pragma once

#include <QObject>
#include <QPointer>
#include <QTextCharFormat>

#include "language.h"
#include "theme.h"

class QTextBlock;
class QTextDocument;

// The text's colors. One small scanner reads every language, told by
// language.cpp what each has, a line at a time: what a line ends inside of,
// from a comment to a script in a page, is carried to the next, so the rest
// comes out right where regular expressions alone would overlap.
class Highlighter : public QObject {
    Q_OBJECT

public:
    // Lines longer than this stay uncolored. Qt lays out a line's color ranges
    // in quadratic time: measured on Qt 6.12, a keystroke in a colored line of
    // 2,000 characters costs 10 ms, of 9,000 characters 140 ms. Config lines
    // are far shorter; a minified file's one line just shows as plain text.
    static constexpr int LongLine = 2000;

    Highlighter(QTextDocument *document, Theme *theme);

    void setLanguage(const QString &language, bool recolor = true);
    void rehighlight();
    // What Ctrl+/ puts in front of each of these lines, by what it's inside of:
    // nothing where there are no comments, or a comment would break it.
    QStringList commentPrefixes(const QList<QTextBlock> &lines) const;

    // The token at each position of the lines in a language, for tests: one
    // character per position, '.' for none, otherwise "csnkwxthber"[token - 1].
    static QString tokens(const QString &language, const QStringList &lines);

private:
    void highlight(int from, int to);
    bool updateFormats();

    QTextDocument *m_document;
    QPointer<Theme> m_theme;
    QString m_language = "text";
    QTextCharFormat m_formats[int(Token::Count)];
    bool m_marking = false;
};
