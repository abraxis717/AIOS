// aios-chat-mock: a service that always gives the same answers, to try the chat
// window and to test it. It understands nothing and is no part of a conversation.
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QPointer>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTextStream>
#include <QTimer>

static int delay = 40;
static QByteArray json(const QJsonObject &o) { return QJsonDocument(o).toJson(QJsonDocument::Compact); }
class Conversation : public QObject {
public:
    explicit Conversation(QIODevice *d) : QObject(d), io(d) {
        connect(d, &QIODevice::readyRead, this, [this] { read(); });
        connect(&timer, &QTimer::timeout, this, [this] { next(); });
    }
private:
    void read() {
        in += io->readAll();
        const qsizetype head = in.indexOf("\r\n\r\n");
        if (head < 0 || started) return;
        qsizetype length = 0;
        for (const QByteArray &l : in.left(head).split('\n')) if (l.toLower().startsWith("content-length:")) length = l.mid(15).trimmed().toLongLong();
        if (in.size() < head + 4 + length) return;
        started = true;
        const QJsonObject o = QJsonDocument::fromJson(in.mid(head + 4, length)).object();
        const QJsonArray m = o["messages"].toArray();
        simple = o.contains("text");
        const QString text = simple ? o["text"].toString() : m.isEmpty() ? QString() : m.last().toObject()["content"].toString();
        if (text == "/silent") return;                       // accepts and never answers
        if (text == "/error") return whole("500 Internal Server Error", json({{"error", QJsonObject{{"message", "refused as asked"}}}}));
        if (text == "/garbage") return whole("200 OK", "{this is not json");
        drop = text == "/drop";
        if (text == "/slow") { for (int i = 1; i <= 200; i++) pieces << QString("piece %1 ").arg(i); }
        else {
            const qsizetype turns = simple ? 1 : std::count_if(m.begin(), m.end(), [](const auto &x) { return x.toObject()["role"] == "user"; });
            pieces = QString("This is message %1 with %2 characters: %3").arg(turns).arg(text.size()).arg(text).split(' ');
            for (qsizetype i = 0; i + 1 < pieces.size(); i++) pieces[i] += ' ';
        }
        if (o["stream"].toBool()) {
            io->write("HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n");
            timer.start(delay);
        } else {
            const QString all = pieces.join("");
            whole("200 OK", simple ? json({{"text", all}}) : json({{"choices", QJsonArray{QJsonObject{{"message", QJsonObject{{"role", "assistant"}, {"content", all}}}}}}}));
        }
    }
    void whole(const QByteArray &status, const QByteArray &body) {
        io->write("HTTP/1.1 " + status + "\r\nContent-Type: application/json\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
        io->close();
    }
    void chunk(const QByteArray &b) { io->write(QByteArray::number(b.size(), 16) + "\r\n" + b + "\r\n"); }
    void next() {
        if (at == pieces.size()) { chunk("data: [DONE]\n\n"); io->write("0\r\n\r\n"); io->close(); timer.stop(); return; }
        const QString p = pieces[at++];
        chunk("data: " + (simple ? json({{"text", p}}) : json({{"choices", QJsonArray{QJsonObject{{"delta", QJsonObject{{"content", p}}}}}}})) + "\n\n");
        if (drop && at == 3) { timer.stop(); if (auto *t = qobject_cast<QTcpSocket *>(io)) { t->flush(); t->abort(); } else io->close(); }
    }
    QIODevice *io; QByteArray in; QTimer timer; QStringList pieces; qsizetype at = 0;
    bool started = false, simple = false, drop = false;
};
int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    QTextStream out(stdout), err(stderr);
    QString port, path;
    const QStringList a = app.arguments();
    for (int i = 1; i < a.size(); i++) {
        if (a[i] == "--port" && i + 1 < a.size()) port = a[++i];
        else if (a[i] == "--unix" && i + 1 < a.size()) path = a[++i];
        else if (a[i] == "--delay" && i + 1 < a.size()) delay = a[++i].toInt();
        else { port.clear(); path.clear(); break; }
    }
    QTcpServer tcp; QLocalServer local;
    if (!port.isEmpty()) {                                   // this computer only
        if (!tcp.listen(QHostAddress::LocalHost, port.toUShort())) { err << tcp.errorString() << '\n'; return 1; }
        QObject::connect(&tcp, &QTcpServer::newConnection, [&] { while (auto *s = tcp.nextPendingConnection()) { new Conversation(s); QObject::connect(s, &QTcpSocket::disconnected, s, &QObject::deleteLater); } });
        out << "http://127.0.0.1:" << tcp.serverPort() << "/v1/chat/completions" << Qt::endl;
    } else if (path.startsWith('/')) {
        local.setSocketOptions(QLocalServer::UserAccessOption);
        QLocalServer::removeServer(path);
        if (!local.listen(path)) { err << local.errorString() << '\n'; return 1; }
        QObject::connect(&local, &QLocalServer::newConnection, [&] { while (auto *s = local.nextPendingConnection()) { new Conversation(s); QObject::connect(s, &QLocalSocket::disconnected, s, &QObject::deleteLater); } });
        out << "unix:" << path << ":/v1/chat/completions" << Qt::endl;
    } else {
        err << "usage: aios-chat-mock --port N | --unix /PATH  [--delay MS]\n\n"
               "Prints the address to configure. Port 0 takes a free one. These messages make it\n"
               "misbehave: /slow /silent /error /garbage /drop\n";
        return 2;
    }
    return app.exec();
}
