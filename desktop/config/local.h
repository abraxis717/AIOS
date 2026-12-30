// Local sockets with Qt Core alone. QtNetwork would bring some thirty libraries for
// TLS, Kerberos and proxies into every program that asks a neighbour one question.
#pragma once
#include <QObject>
#include <QString>
#include <functional>

namespace aios {
// Everything the listener at a Unix socket says until it closes. Calls back exactly
// once, with ok false if nobody listens or it takes longer than ms; not at all if
// context is gone by then.
void localRead(const QString &path, int ms, QObject *context, std::function<void(bool ok, const QByteArray &all)> done);

// The same after having said one line: its answer without the line with a dot that ends it.
void localAsk(const QString &path, const QString &line, int ms, QObject *context, std::function<void(bool ok, const QByteArray &answer)> done);

// Whether something accepts a connection at a Unix path or a numeric TCP address or
// "localhost". Nothing is sent. False if the host is another name: finding its address
// can take long, and is not done here.
bool localProbe(const QString &host, int port, int ms, QObject *context, std::function<void(bool listens)> done);
bool localProbe(const QString &path, int ms, QObject *context, std::function<void(bool listens)> done);
bool isLoopback(const QString &host);        // "localhost", 127.0.0.0/8, ::1

// The running desktop: one line, and its answer. Blocks; for command line tools.
enum class Told { Answered, NobodyListens, NoAnswer };
Told tellShell(const QString &line, QString *answer, int ms = 10000);

// Where the session keeper answers, if there is one (docs/sessions.md).
QString keeperPath();

// The other end of tellShell. Only this person can connect.
class LocalServer : public QObject {
    Q_OBJECT
public:
    using Answer = std::function<QString(const QString &line)>;
    LocalServer(Answer a, QObject *parent = nullptr) : QObject(parent), answer_(std::move(a)) {}
    ~LocalServer() override;
    bool listen(const QString &path, QString *error);
private:
    void accept();
    Answer answer_;
    int fd_ = -1;
    QByteArray path_;
};
}
