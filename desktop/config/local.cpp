#include "local.h"
#include <QElapsedTimer>
#include <QFile>
#include <QPointer>
#include <QSocketNotifier>
#include <QTimer>
#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <memory>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

namespace aios {
namespace {
constexpr qsizetype Most = 4 << 20;          // of what is read in one go
int stream(int family) { return ::socket(family, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0); }
bool address(const QString &path, sockaddr_un *a) {
    const QByteArray p = QFile::encodeName(path);
    *a = {}; a->sun_family = AF_UNIX;
    if (p.isEmpty() || size_t(p.size()) >= sizeof a->sun_path) { errno = ENAMETOOLONG; return false; }
    std::memcpy(a->sun_path, p.constData(), size_t(p.size()));
    return true;
}
int reach(const QString &path) {             // a connected descriptor, or -1
    sockaddr_un a;
    if (!address(path, &a)) return -1;
    const int fd = stream(AF_UNIX);
    if (fd >= 0 && ::connect(fd, reinterpret_cast<const sockaddr *>(&a), sizeof a)) { const int e = errno; ::close(fd); errno = e; return -1; }
    return fd;
}
bool wait(int fd, short what, int ms) { pollfd p{fd, what, 0}; return ::poll(&p, 1, std::max(0, ms)) > 0; }
bool sendAll(int fd, const QByteArray &b, int ms) {
    QElapsedTimer t; t.start();
    for (qsizetype at = 0; at < b.size();) {
        const ssize_t n = ::send(fd, b.constData() + at, size_t(b.size() - at), MSG_NOSIGNAL);
        if (n > 0) at += n;
        else if (n < 0 && errno == EINTR) continue;
        else if (n < 0 && errno == EAGAIN && wait(fd, POLLOUT, ms - int(t.elapsed()))) continue;
        else return false;
    }
    return true;
}
// 1: more may come, 0: the other side closed, -1: failed
int readSome(int fd, QByteArray *all) {
    char b[8192];
    for (;;) {
        const ssize_t n = ::read(fd, b, sizeof b);
        if (n > 0) { all->append(b, n); if (all->size() > Most) return -1; }
        else if (!n) return 0;
        else if (errno == EAGAIN) return 1;
        else if (errno != EINTR) return -1;
    }
}
// Owns a descriptor while something is expected from it, for at most ms.
class Wait : public QObject {
public:
    Wait(int fd, QSocketNotifier::Type t, int ms, QObject *parent) : QObject(parent), fd_(fd), notifier_(fd, t) {
        connect(&notifier_, &QSocketNotifier::activated, this, [this] { if (!over_) ready(); });
        limit_.setSingleShot(true); limit_.callOnTimeout(this, [this] { if (!over_) late(); }); limit_.start(ms);
    }
    ~Wait() override { notifier_.setEnabled(false); ::close(fd_); }
    std::function<void()> ready, late;
    void over() { over_ = true; notifier_.setEnabled(false); deleteLater(); }
    int fd_;
private:
    bool over_ = false;
    QSocketNotifier notifier_;
    QTimer limit_;                           // goes with it; singleShot() would stay until its time
};
template <class F> void soon(QObject *context, F f) { QTimer::singleShot(0, context, f); }
bool numeric(const QString &host, int port, sockaddr_storage *a, socklen_t *size) {
    *a = {};
    QByteArray h = host.toLatin1();
    if (h.startsWith('[') && h.endsWith(']')) h = h.mid(1, h.size() - 2);
    auto *four = reinterpret_cast<sockaddr_in *>(a); auto *six = reinterpret_cast<sockaddr_in6 *>(a);
    if (inet_pton(AF_INET, h.constData(), &four->sin_addr) == 1) { four->sin_family = AF_INET; four->sin_port = htons(quint16(port)); *size = sizeof *four; return true; }
    *a = {};
    if (inet_pton(AF_INET6, h.constData(), &six->sin6_addr) == 1) { six->sin6_family = AF_INET6; six->sin6_port = htons(quint16(port)); *size = sizeof *six; return true; }
    return false;
}
void tcp(const sockaddr_storage &a, socklen_t size, int ms, QObject *context, const std::function<void(bool)> &done) {
    const int fd = stream(a.ss_family);
    const bool now = fd >= 0 && !::connect(fd, reinterpret_cast<const sockaddr *>(&a), size);
    if (fd < 0 || now || errno != EINPROGRESS) {
        if (fd >= 0) ::close(fd);
        return soon(context, [done, now] { done(now); });
    }
    auto *w = new Wait(fd, QSocketNotifier::Write, ms, context);
    w->ready = [w, done] {
        int e = 0; socklen_t n = sizeof e;
        const bool ok = !::getsockopt(w->fd_, SOL_SOCKET, SO_ERROR, &e, &n) && !e;
        w->over(); done(ok);
    };
    w->late = [w, done] { w->over(); done(false); };
}
QString shellPath() { return qEnvironmentVariable("XDG_RUNTIME_DIR", "/nonexistent") + "/aios-shell.sock"; }
}

void localRead(const QString &path, int ms, QObject *context, std::function<void(bool, const QByteArray &)> done) {
    const int fd = reach(path);
    if (fd < 0) return soon(context, [done] { done(false, {}); });
    auto *w = new Wait(fd, QSocketNotifier::Read, ms, context);
    auto all = std::make_shared<QByteArray>();
    w->ready = [w, all, done] {
        const int more = readSome(w->fd_, all.get());
        if (more == 1) return;
        w->over(); done(!more, *all);
    };
    w->late = [w, done] { w->over(); done(false, {}); };
}
void localAsk(const QString &path, const QString &line, int ms, QObject *context, std::function<void(bool, const QByteArray &)> done) {
    const int fd = reach(path);
    // It fits into the empty buffer of a new connection, or something is wrong.
    if (fd < 0 || !sendAll(fd, line.toUtf8() + '\n', 0)) { if (fd >= 0) ::close(fd); return soon(context, [done] { done(false, {}); }); }
    auto *w = new Wait(fd, QSocketNotifier::Read, ms, context);
    auto all = std::make_shared<QByteArray>();
    w->ready = [w, all, done] {
        const int more = readSome(w->fd_, all.get());
        const bool whole = all->endsWith("\n.\n");
        if (more == 1 && !whole) return;
        w->over();
        if (whole) all->chop(3);
        done(whole, *all);
    };
    w->late = [w, done] { w->over(); done(false, {}); };
}
QString keeperPath() { return qEnvironmentVariable("XDG_RUNTIME_DIR", "/nonexistent") + "/aios-sessions.sock"; }
bool localProbe(const QString &path, int ms, QObject *context, std::function<void(bool)> done) {
    Q_UNUSED(ms);                            // a Unix socket answers at once
    const int fd = reach(path);
    const bool listens = fd >= 0 || errno == EAGAIN;     // EAGAIN: it listens, and has many waiting
    if (fd >= 0) ::close(fd);
    soon(context, [done, listens] { done(listens); });
    return true;
}
bool localProbe(const QString &host, int port, int ms, QObject *context, std::function<void(bool)> done) {
    sockaddr_storage a; socklen_t size;
    if (host == "localhost") {
        numeric("127.0.0.1", port, &a, &size);
        const QPointer<QObject> still(context);
        tcp(a, size, ms, context, [port, ms, still, done](bool ok) {
            if (ok || !still) return done(ok);
            sockaddr_storage b; socklen_t n;
            numeric("::1", port, &b, &n);
            tcp(b, n, ms, still, done);
        });
        return true;
    }
    if (!numeric(host, port, &a, &size)) return false;
    tcp(a, size, ms, context, done);
    return true;
}
bool isLoopback(const QString &host) {
    if (host == "localhost") return true;
    sockaddr_storage a; socklen_t size;
    if (!numeric(host, 0, &a, &size)) return false;
    if (a.ss_family == AF_INET) return ntohl(reinterpret_cast<const sockaddr_in *>(&a)->sin_addr.s_addr) >> 24 == 127;
    const in6_addr &six = reinterpret_cast<const sockaddr_in6 *>(&a)->sin6_addr;
    return IN6_IS_ADDR_LOOPBACK(&six) || (IN6_IS_ADDR_V4MAPPED(&six) && six.s6_addr[12] == 127);
}
Told tellShell(const QString &line, QString *answer, int ms) {
    const int fd = reach(shellPath());
    if (fd < 0) return Told::NobodyListens;
    QByteArray all;
    QElapsedTimer t; t.start();
    int more = sendAll(fd, line.toUtf8() + '\n', 1000) ? 1 : -1;
    while (more == 1 && !all.endsWith("\n.\n") && wait(fd, POLLIN, ms - int(t.elapsed()))) more = readSome(fd, &all);
    ::close(fd);
    if (!all.endsWith("\n.\n")) return Told::NoAnswer;
    all.chop(3);
    *answer = QString::fromUtf8(all);
    return Told::Answered;
}

LocalServer::~LocalServer() { if (fd_ >= 0) { ::unlink(path_.constData()); ::close(fd_); } }
bool LocalServer::listen(const QString &path, QString *error) {
    const int other = reach(path);
    if (other >= 0 || errno == EAGAIN) { if (other >= 0) ::close(other); *error = "a desktop is already running here"; return false; }
    sockaddr_un a;
    if (address(path, &a) && (fd_ = stream(AF_UNIX)) >= 0) {
        // Linux takes the mode of the new file from the descriptor: never open to others.
        ::fchmod(fd_, 0600);
        struct stat s;
        if (!::lstat(a.sun_path, &s) && S_ISSOCK(s.st_mode)) ::unlink(a.sun_path);       // left by one that is gone
        if (!::bind(fd_, reinterpret_cast<const sockaddr *>(&a), sizeof a) && !::chmod(a.sun_path, 0600) && !::listen(fd_, 16)) {
            path_ = a.sun_path;
            connect(new QSocketNotifier(fd_, QSocketNotifier::Read, this), &QSocketNotifier::activated, this, &LocalServer::accept);
            return true;
        }
    }
    *error = QString("%1: %2").arg(path, QString::fromLocal8Bit(std::strerror(errno)));
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
    return false;
}
void LocalServer::accept() {
    for (int fd; (fd = ::accept4(fd_, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC)) >= 0;) {
        auto *w = new Wait(fd, QSocketNotifier::Read, 5000, this);       // whoever connects also asks
        auto all = std::make_shared<QByteArray>();
        w->late = [w] { w->over(); };
        w->ready = [this, w, all] {
            const int more = readSome(w->fd_, all.get());
            const qsizetype end = all->indexOf('\n');
            if (end < 0 && more == 1 && all->size() <= 4096) return;
            w->over();
            if (end >= 0 && end <= 4096) sendAll(w->fd_, answer_(QString::fromUtf8(all->left(end)).trimmed()).toUtf8() + "\n.\n", 1000);
        };
    }
}
}
