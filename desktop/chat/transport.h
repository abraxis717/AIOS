// The network side of the chat. It lives in a module that is loaded with the first
// message: QtNetwork comes with TLS, Kerberos and proxy libraries, which a window that
// waits for somebody to type has no use for.
#pragma once
#include <QObject>
#include <QString>
#include <QUrl>
#include <QtPlugin>

class ChatTransport : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
    // To url, over the Unix socket if one is named, or to the service of url service:NAME.
    // One request at a time.
    virtual void post(const QUrl &url, const QString &socket, const QByteArray &body) = 0;
    virtual void abort() = 0;                // finished() comes before this returns
    virtual void test(const QUrl &url, const QString &socket, int ms) = 0;
    virtual int status() const = 0;          // of the last request; 0 without an answer
    virtual bool json() const = 0;           // the answer is one document, not a stream
    virtual bool refused() const = 0;        // nobody listens
signals:
    void accepted();                         // the request is with the service
    void received(const QByteArray &);
    void finished(bool ok);
    void tested(bool reachable);
};
class ChatTransportFactory {
public:
    virtual ~ChatTransportFactory() = default;
    virtual ChatTransport *create(QObject *parent) = 0;
};
Q_DECLARE_INTERFACE(ChatTransportFactory, "org.aios.ChatTransportFactory/1")
// What a transport may know besides; whoever has one asks with qobject_cast.
class ChatTransportDetail {
public:
    virtual ~ChatTransportDetail() = default;
    virtual void setPatience(int ms) = 0;    // for reaching the service, from the next post() on
    virtual QString reason() const = 0;      // why finished() or tested() was not good, in words, or empty
    virtual QString peer() const = 0;        // what the service said about itself
    virtual bool waiting() const = 0;        // it takes the request, but has no capacity at present
};
Q_DECLARE_INTERFACE(ChatTransportDetail, "org.aios.ChatTransportDetail/1")
