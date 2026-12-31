#pragma once

#include <QObject>
#include <QSize>

class QSocketNotifier;

// The terminal Plain was started in, while Plain has the screen: every key
// and the mouse come to it, and the shell's screen comes back as it was, on
// a crash or a closed connection too.
class Terminal : public QObject {
    Q_OBJECT

public:
    explicit Terminal(QObject *parent = nullptr) : QObject(parent) {}
    ~Terminal() override { close(); }

    // Whether there's one that can show Plain: not from the launcher or cron,
    // nor in a dumb one.
    static bool available();
    // The Linux console: sixteen colors, few characters, and no answers to
    // what other terminals are asked.
    static bool isConsole();

    bool open();
    // `answering` while the terminal still owes an answer, which would
    // otherwise end up at the shell's prompt.
    void close(bool answering = false);

    QSize size() const;
    // What the Backspace key sends here.
    char erase() const;

public slots:
    void write(const QByteArray &bytes);

signals:
    void received(const QByteArray &bytes);
    void resized(const QSize &size);
    // The terminal went away, as when a connection drops.
    void lost();

private:
    void read();

    int m_fd = -1;
    QSocketNotifier *m_reader = nullptr;
    QSocketNotifier *m_resizer = nullptr;
};
