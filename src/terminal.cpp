#include "terminal.h"

#include <QSocketNotifier>

#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

namespace {

// Its own screen, every movement of the mouse, pastes marked as pastes, and
// word when it comes forward. Then the keys: xterm's way of telling Ctrl+Shift+S
// from Ctrl+S, and kitty's (with the other characters on a key), which wins
// where both are known. A terminal ignores what it doesn't know.
constexpr char Enter[] = "\x1b[?1049h\x1b[22;2t\x1b[?7l\x1b[?25l"
                         "\x1b[?1000h\x1b[?1003h\x1b[?1006h\x1b[?2004h\x1b[?1004h\x1b[?2031h"
                         "\x1b[>4;2m\x1b[>5u";
// All of it back, with the cursor's own shape and color, and the pointer's.
constexpr char Leave[] = "\x1b[<u\x1b[>4m"
                         "\x1b[?2031l\x1b[?1004l\x1b[?2004l\x1b[?1006l\x1b[?1003l\x1b[?1000l"
                         "\x1b[0 q\x1b]112\x1b\\\x1b]22;\x1b\\\x1b[m\x1b[?7h\x1b[?25h\x1b[23;2t\x1b[?1049l";
// The Linux console has no second screen, and would print the rest.
constexpr char EnterConsole[] = "\x1b[?7l\x1b[?25l\x1b[m\x1b[2J\x1b[H";
constexpr char LeaveConsole[] = "\x1b[m\x1b[2J\x1b[H\x1b[?7h\x1b[?25h";

// For the signal handlers, which can reach nothing else.
int screen = -1;
termios original;
const char *leaving = "";
int wake[2] = {-1, -1};

// Only calls a signal handler may make.
void giveBack() {
    if (screen < 0)
        return;
    [[maybe_unused]] const ssize_t written = ::write(screen, leaving, std::strlen(leaving));
    ::tcsetattr(screen, TCSAFLUSH, &original);
}

// What ends Plain still does, once the terminal is itself again.
void onEnd(int signal) {
    giveBack();
    std::signal(signal, SIG_DFL);
    ::raise(signal);
}

void onResize(int) {
    const int error = errno;
    [[maybe_unused]] const ssize_t written = ::write(wake[1], "", 1);
    errno = error;
}

constexpr int Endings[] = {SIGHUP, SIGINT, SIGQUIT, SIGTERM, SIGABRT, SIGSEGV, SIGBUS, SIGFPE, SIGILL};

} // namespace

bool Terminal::available() {
    const QByteArray term = qgetenv("TERM");
    if (term.isEmpty() || term == "dumb")
        return false;
    // Not standard input and output, which can be redirected (xargs plain).
    const int fd = ::open("/dev/tty", O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (fd < 0)
        return false;
    ::close(fd);
    return true;
}

bool Terminal::isConsole() { return qgetenv("TERM") == "linux"; }

bool Terminal::open() {
    m_fd = ::open("/dev/tty", O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (m_fd < 0 || ::tcgetattr(m_fd, &original) != 0 || ::pipe2(wake, O_CLOEXEC | O_NONBLOCK) != 0) {
        if (m_fd >= 0)
            ::close(m_fd);
        m_fd = -1;
        return false;
    }

    termios raw = original;
    ::cfmakeraw(&raw);
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    ::tcsetattr(m_fd, TCSAFLUSH, &raw);
    leaving = isConsole() ? LeaveConsole : Leave;
    screen = m_fd;
    for (int signal : Endings)
        std::signal(signal, onEnd);
    struct sigaction resize = {};
    resize.sa_handler = onResize;
    resize.sa_flags = SA_RESTART;
    ::sigaction(SIGWINCH, &resize, nullptr);

    m_reader = new QSocketNotifier(m_fd, QSocketNotifier::Read, this);
    connect(m_reader, &QSocketNotifier::activated, this, &Terminal::read);
    m_resizer = new QSocketNotifier(wake[0], QSocketNotifier::Read, this);
    connect(m_resizer, &QSocketNotifier::activated, this, [this] {
        char drained[64];
        while (::read(wake[0], drained, sizeof drained) > 0) { }
        emit resized(size());
    });
    write(isConsole() ? EnterConsole : Enter);
    return true;
}

void Terminal::close(bool answering) {
    if (m_fd < 0)
        return;
    delete m_reader;
    delete m_resizer;
    m_reader = m_resizer = nullptr;
    // Answers on their way are read here and dropped.
    if (answering) {
        pollfd waiting = {m_fd, POLLIN, 0};
        char dropped[4096];
        while (::poll(&waiting, 1, 150) > 0 && ::read(m_fd, dropped, sizeof dropped) > 0) { }
    }
    giveBack();
    screen = -1;
    for (int signal : Endings)
        std::signal(signal, SIG_DFL);
    std::signal(SIGWINCH, SIG_DFL);
    ::close(m_fd);
    ::close(wake[0]);
    ::close(wake[1]);
    m_fd = -1;
}

QSize Terminal::size() const {
    winsize size = {};
    if (m_fd < 0 || ::ioctl(m_fd, TIOCGWINSZ, &size) != 0 || size.ws_col == 0 || size.ws_row == 0)
        return {80, 24};
    return {size.ws_col, size.ws_row};
}

char Terminal::erase() const { return char(original.c_cc[VERASE]); }

void Terminal::write(const QByteArray &bytes) {
    qsizetype written = 0;
    while (m_fd >= 0 && written < bytes.size()) {
        const ssize_t count = ::write(m_fd, bytes.constData() + written, bytes.size() - written);
        if (count > 0)
            written += count;
        else if (count == 0 || (errno != EINTR && errno != EAGAIN))
            return;  // the reader notices a terminal that's gone
    }
}

void Terminal::read() {
    char bytes[65536];
    const ssize_t count = ::read(m_fd, bytes, sizeof bytes);
    if (count > 0) {
        emit received(QByteArray(bytes, count));
    } else if (count == 0 || (errno != EINTR && errno != EAGAIN)) {
        m_reader->setEnabled(false);
        emit lost();
    }
}
