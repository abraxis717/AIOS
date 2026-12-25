// Talks to one conversational service: over HTTP, on a local TCP port or a Unix socket,
// or to a local service of AIOS by its name. Knows no window. Nothing is kept, logged or sent anywhere else.
#pragma once
#include <QHash>
#include <QJsonObject>
#include <QTimer>
#include <QUrl>

class ChatTransport;
class ChatTransportDetail;
struct ChatMessage { bool mine; QString text; };
class ChatAdapter : public QObject {
    Q_OBJECT
public:
    explicit ChatAdapter(const QJsonObject &chatConfig, QObject *parent = nullptr);
    void configure(const QJsonObject &chatConfig);
    // Why nothing can be sent, or "". Unconfigured is one reason.
    QString problem() const { return problem_; }
    bool configured() const { return !service_["endpoint"].toString().isEmpty(); }
    QString place() const;                   // the service in words
    bool busy() const { return busy_; }
    // The conversation up to and including the new message. One at a time.
    void send(const QList<ChatMessage> &);
    void stop();
    void test();                             // connects without sending a message
    // As sent, for documentation and tests.
    QByteArray body(const QList<ChatMessage> &) const;
signals:
    void piece(const QString &text);
    void progress(const QString &words);     // what the service is doing meanwhile; one line
    void finished();
    void failed(const QString &why);         // pieces that came before stay valid
    void stopped();
    void tested(bool reachable, const QString &detail);
private:
    bool ready();                            // loads the transport; false with failure_ set
    void received(const QByteArray &);
    void done(bool ok);
    void end(const QString &error);
    bool line(const QByteArray &);           // one JSON document of a stream; false ends it with failure_
    QJsonObject service_;
    QString problem_, failure_, socket_, module_;
    QUrl url_;
    ChatTransport *transport_ = nullptr;     // of the module in use
    ChatTransportDetail *detail_ = nullptr;
    QHash<QString, ChatTransport *> loaded_;
    quint64 turn_ = 0;
    QTimer limit_;
    QByteArray buffer_;
    bool busy_ = false, any_ = false, stopping_ = false, complete_ = false;
};
QJsonValue pointer(const QJsonValue &, const QString &jsonPointer);
