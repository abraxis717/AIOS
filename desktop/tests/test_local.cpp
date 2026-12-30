// Local sockets: against the sockets of the system, and against themselves.
#include "../config/local.h"
#include "check.h"
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QLocalServer>
#include <QLocalSocket>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QThread>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
using namespace aios;
static int descriptors() { return int(QDir("/proc/self/fd").entryList(QDir::NoDotAndDotDot | QDir::AllEntries | QDir::System).size()); }
int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    QTemporaryDir t;
    qputenv("XDG_RUNTIME_DIR", t.path().toUtf8());
    const QString shell = t.path() + "/aios-shell.sock";
    QObject here;
    const int before = descriptors();
    { // Reading what a neighbour says.
        QLocalServer s; int asked = 0; QByteArray say(300000, 'x'); QList<QLocalSocket *> kept; bool hold = false;
        QObject::connect(&s, &QLocalServer::newConnection, [&] { auto *c = s.nextPendingConnection(); asked++; c->write(say); if (hold) kept << c; else c->disconnectFromServer(); });
        CHECK(s.listen(t.path() + "/s"));
        int called = 0; bool ok = false; QByteArray got;
        auto note = [&](bool o, const QByteArray &a) { called++; ok = o; got = a; };
        localRead(t.path() + "/s", 2000, &here, note);
        CHECK(!called); CHECK(within(3000, [&] { return called; })); CHECK(ok && got == say && asked == 1);
        localRead(t.path() + "/none", 2000, &here, note); CHECK(called == 1);
        CHECK(within(1000, [&] { return called == 2; })); CHECK(!ok && got.isEmpty());
        localRead(t.path() + "/" + QString(200, 'n'), 2000, &here, note); CHECK(within(1000, [&] { return called == 3; }) && !ok);
        hold = true; QElapsedTimer c; c.start();                                   // says something, but never ends
        localRead(t.path() + "/s", 150, &here, note); CHECK(within(2000, [&] { return called == 4; })); CHECK(!ok && got.isEmpty() && c.elapsed() >= 140 && c.elapsed() < 1500);
        say = QByteArray(6 << 20, 'y'); hold = false;                              // more than anybody has to say
        localRead(t.path() + "/s", 3000, &here, note); CHECK(within(4000, [&] { return called == 5; })); CHECK(!ok);
        { QObject gone; hold = true; localRead(t.path() + "/s", 100, &gone, note); localRead(t.path() + "/none", 100, &gone, note); }
        within(250, [] { return false; }); CHECK(called == 5);                     // nobody is left to be told
        CHECK(localProbe(t.path() + "/s", 500, &here, [&](bool l) { ok = l; called++; })); CHECK(called == 5); CHECK(within(500, [&] { return called == 6; }) && ok);
        CHECK(localProbe(t.path() + "/none", 500, &here, [&](bool l) { ok = l; called++; })); CHECK(within(500, [&] { return called == 7; }) && !ok);
        qDeleteAll(kept);
    }
    { // A question and its answer.
        QByteArray heard; int called = 0; bool ok = false; QByteArray got; QByteArray say = "one\ntwo\n.\n";
        QLocalServer s; QObject::connect(&s, &QLocalServer::newConnection, [&] { auto *c = s.nextPendingConnection(); QObject::connect(c, &QLocalSocket::readyRead, c, [&, c] { heard += c->readAll(); if (heard.endsWith('\n')) { c->write(say); if (!say.endsWith(".\n")) c->disconnectFromServer(); } }); });
        CHECK(s.listen(t.path() + "/q")); auto note = [&](bool o, const QByteArray &a) { called++; ok = o; got = a; };
        localAsk(t.path() + "/q", "what \u00e4", 2000, &here, note); CHECK(!called); CHECK(within(3000, [&] { return called == 1; })); CHECK(ok && got == "one\ntwo" && heard == "what \xc3\xa4\n");
        say = "half"; heard.clear(); localAsk(t.path() + "/q", "x", 2000, &here, note); CHECK(within(3000, [&] { return called == 2; }) && !ok);
        localAsk(t.path() + "/none", "x", 2000, &here, note); CHECK(within(1000, [&] { return called == 3; }) && !ok);
        CHECK(keeperPath() == t.path() + "/aios-sessions.sock");
    }
    { // TCP, by number or as localhost, on either family.
        QTcpServer four, six; CHECK(four.listen(QHostAddress::LocalHost)); const bool has6 = six.listen(QHostAddress::LocalHostIPv6);
        int called = 0; bool ok = false; auto note = [&](bool l) { called++; ok = l; };
        auto listens = [&](const QString &h, int port) { const int n = called; ok = false; CHECK(localProbe(h, port, 1000, &here, note)); CHECK(within(3000, [&] { return called == n + 1; })); return ok; };
        CHECK(listens("127.0.0.1", four.serverPort())); CHECK(listens("localhost", four.serverPort()));
        if (has6) { CHECK(listens("::1", six.serverPort())); CHECK(listens("[::1]", six.serverPort())); CHECK(listens("localhost", six.serverPort())); }
        const int port = four.serverPort(); four.close(); CHECK(!listens("127.0.0.1", port)); CHECK(!listens("localhost", port));
        const int n = called; CHECK(!localProbe("example.com", 80, 100, &here, note)); CHECK(!localProbe("", 80, 100, &here, note)); within(50, [] { return false; }); CHECK(called == n);
    }
    for (const char *h : {"localhost", "127.0.0.1", "127.9.9.9", "::1", "::ffff:127.0.0.1"}) CHECK(isLoopback(h));
    for (const char *h : {"", "localhost.example.com", "128.0.0.1", "192.0.2.7", "::2", "::ffff:10.0.0.1", "0.0.0.0", "127.0.0.1.example.com"}) CHECK(!isLoopback(h));
    { // The desktop's own socket.
        QString answer, error; CHECK(tellShell("x", &answer) == Told::NobodyListens);
        auto s = std::make_unique<LocalServer>([](const QString &l) { return l == "big" ? QString(2000000, 'b') : "you said " + l; });
        { QLocalServer stale; CHECK(stale.listen(t.path() + "/other")); }
        CHECK(s->listen(shell, &error));
        struct stat st; CHECK(!stat(QFile::encodeName(shell).constData(), &st) && S_ISSOCK(st.st_mode) && (st.st_mode & 0777) == 0600);
        LocalServer second([](const QString &) { return QString(); }); CHECK(!second.listen(shell, &error) && error.contains("already running"));
        LocalServer nowhere([](const QString &) { return QString(); }); CHECK(!nowhere.listen("/nonexistent/x", &error) && error.contains("/nonexistent/x"));
        auto ask = [&](const QString &what) { Told r = Told::NoAnswer; auto *th = QThread::create([&] { r = tellShell(what, &answer, 3000); }); th->start(); CHECK(within(5000, [&] { return th->isFinished(); })); th->wait(); delete th; return r; };
        CHECK(ask("hello there") == Told::Answered && answer == "you said hello there"); CHECK(ask("gr\u00fc\u00dfe") == Told::Answered && answer == QString::fromUtf8("you said gr\u00fc\u00dfe"));
        CHECK(ask("big") == Told::Answered && answer.size() == 2000000);
        CHECK(ask(QString(5000, 'l')) == Told::NoAnswer);                          // longer than any request
        { // In pieces, without an end, and leaving early.
            QLocalSocket a; a.connectToServer(shell); CHECK(a.waitForConnected(1000)); a.write("in pie"); a.flush(); within(30, [] { return false; }); a.write("ces\nignored\n"); CHECK(within(2000, [&] { return a.state() == QLocalSocket::UnconnectedState; })); CHECK(a.readAll() == "you said in pieces\n.\n");
            QLocalSocket b; b.connectToServer(shell); CHECK(b.waitForConnected(1000)); b.write("no end"); b.flush(); within(20, [] { return false; }); b.abort(); within(20, [] { return false; });
            CHECK(ask("still here") == Told::Answered);
        }
        s.reset(); CHECK(!QFile::exists(shell)); CHECK(ask("x") == Told::NobodyListens);
        // A socket left by one that is gone is replaced; another file is not.
        const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0); sockaddr_un a{}; a.sun_family = AF_UNIX; qstrncpy(a.sun_path, QFile::encodeName(shell).constData(), sizeof a.sun_path); CHECK(!::bind(fd, reinterpret_cast<sockaddr *>(&a), sizeof a)); ::close(fd); CHECK(QFile::exists(shell));
        LocalServer again([](const QString &) { return QString("ok"); }); CHECK(again.listen(shell, &error)); CHECK(ask("x") == Told::Answered && answer == "ok");
        QFile f(t.path() + "/file"); CHECK(f.open(QIODevice::WriteOnly)); f.write("mine"); f.close(); LocalServer no([](const QString &) { return QString(); }); CHECK(!no.listen(f.fileName(), &error)); CHECK(f.open(QIODevice::ReadOnly) && f.readAll() == "mine");
    }
    within(50, [] { return false; });
    CHECK(descriptors() <= before + 1);
    return report("desktop_local");
}
