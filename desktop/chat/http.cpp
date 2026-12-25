// The module aioshttp: HTTP on a TCP port or a Unix socket.
#include "transport.h"
#include <QLocalSocket>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QPointer>
#include <QTcpSocket>
#include <QTimer>
#include <memory>
#include <utility>
namespace {
class Http : public ChatTransport {
public:
    explicit Http(QObject *parent) : ChatTransport(parent) {
        net_.setProxy(QNetworkProxy::NoProxy);   // a local service is never asked through somebody else
        net_.setRedirectPolicy(QNetworkRequest::ManualRedirectPolicy);
    }
    int status() const override { return status_; }
    bool json() const override { return json_; }
    bool refused() const override { return refused_; }
    void abort() override { if (reply_) reply_->abort(); }
    void post(const QUrl &url, const QString &socket, const QByteArray &body) override {
        QNetworkRequest r(url);
        r.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
        r.setHeader(QNetworkRequest::UserAgentHeader, "aios-chat");
        if (!socket.isEmpty()) r.setAttribute(QNetworkRequest::FullLocalServerNameAttribute, socket);
        r.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
        r.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
        r.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
        status_ = 0; json_ = refused_ = false;
        QNetworkReply *reply = reply_ = net_.post(r, body);
        connect(reply, &QNetworkReply::requestSent, this, &ChatTransport::accepted);
        connect(reply, &QNetworkReply::readyRead, this, [this, reply] { read(reply); });
        connect(reply, &QNetworkReply::finished, this, [this, reply] {
            read(reply);
            refused_ = reply->error() == QNetworkReply::ConnectionRefusedError;
            const bool ok = reply->error() == QNetworkReply::NoError;
            reply_ = nullptr;                // the next request may start from the signal
            reply->disconnect(this); reply->deleteLater();
            emit finished(ok);
        });
    }
    void test(const QUrl &url, const QString &socket, int ms) override {
        auto over = std::make_shared<bool>(false);
        auto watch = [this, over, ms](auto *s) {
            using S = std::remove_pointer_t<decltype(s)>;
            auto tell = [this, over, s](bool ok) {
                if (std::exchange(*over, true)) return;
                s->deleteLater();
                emit tested(ok);
            };
            connect(s, &S::connected, this, [tell] { tell(true); });
            connect(s, &S::errorOccurred, this, [tell] { tell(false); }, Qt::QueuedConnection);
            QTimer::singleShot(ms, s, [tell] { tell(false); });
        };
        if (!socket.isEmpty()) { auto *s = new QLocalSocket(this); watch(s); s->connectToServer(socket); }
        else { auto *s = new QTcpSocket(this); s->setProxy(QNetworkProxy::NoProxy); watch(s); s->connectToHost(url.host(), quint16(url.port(url.scheme() == "https" ? 443 : 80))); }
    }
private:
    void read(QNetworkReply *r) {
        status_ = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        json_ = r->header(QNetworkRequest::ContentTypeHeader).toByteArray().startsWith("application/json");
        if (const QByteArray b = r->readAll(); !b.isEmpty()) emit received(b);
    }
    QNetworkAccessManager net_;
    QPointer<QNetworkReply> reply_;
    int status_ = 0;
    bool json_ = false, refused_ = false;
};
class Factory : public QObject, public ChatTransportFactory {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.aios.ChatTransportFactory/1")
    Q_INTERFACES(ChatTransportFactory)
public:
    ChatTransport *create(QObject *parent) override { return new Http(parent); }
};
}
#include "http.moc"
