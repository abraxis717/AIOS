#include "adapter.h"
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QTcpSocket>
#include <memory>

QJsonValue pointer(const QJsonValue &from, const QString &path) {
    QJsonValue v = from;
    for (QString part : path.split('/').mid(1)) {
        part.replace("~1", "/").replace("~0", "~");
        if (v.isArray()) { bool number; const int i = part.toInt(&number); v = number ? v.toArray()[i] : QJsonValue(QJsonValue::Undefined); }
        else v = v.toObject().value(part);
    }
    return v;
}
static constexpr qint64 Most = 16 << 20;     // of one answer

ChatAdapter::ChatAdapter(const QJsonObject &c, QObject *parent) : QObject(parent) {
    net_.setProxy(QNetworkProxy::NoProxy);   // a local service is never asked through somebody else
    net_.setRedirectPolicy(QNetworkRequest::ManualRedirectPolicy);
    limit_.setSingleShot(true); limit_.setTimerType(Qt::PreciseTimer);
    connect(&limit_, &QTimer::timeout, this, [this] { failure_ = "the service did not answer in time"; if (reply_) reply_->abort(); });
    configure(c);
}
void ChatAdapter::configure(const QJsonObject &c) {
    stop();
    service_ = c["service"].toObject();
    const QString e = service_["endpoint"].toString();
    problem_.clear(); socket_.clear(); url_.clear();
    if (e.isEmpty()) { problem_ = "No service is configured"; return; }
    if (e.startsWith("unix:")) {
        socket_ = e.section(':', 1, 1);
        url_ = QUrl("unix+http://localhost" + (e.count(':') > 1 ? e.section(':', 2) : QString("/")));
        return;
    }
    url_ = QUrl(e);
    const QHostAddress a(url_.host());
    const bool local = url_.host() == "localhost" || (!a.isNull() && a.isLoopback());
    if (!url_.isValid() || url_.host().isEmpty()) problem_ = "The address is not valid: " + e;
    else if (!local && !service_["allow_remote"].toBool()) problem_ = "The address is not on this computer. Permit remote services in the settings to use it";
}
QString ChatAdapter::place() const { return socket_.isEmpty() ? url_.host() + (url_.port() > 0 ? ":" + QString::number(url_.port()) : QString()) : socket_; }
QNetworkRequest ChatAdapter::request() const {
    QNetworkRequest r(url_);
    r.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    r.setHeader(QNetworkRequest::UserAgentHeader, "aios-chat");
    if (!socket_.isEmpty()) r.setAttribute(QNetworkRequest::FullLocalServerNameAttribute, socket_);
    r.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    r.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    r.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
    return r;
}
QByteArray ChatAdapter::body(const QList<ChatMessage> &all) const {
    QJsonObject o = service_["extra"].toObject();
    if (!service_["model"].toString().isEmpty()) o["model"] = service_["model"];
    if (service_["request"] == "text") o["text"] = all.isEmpty() ? QString() : all.last().text;
    else {
        QJsonArray m;
        for (const auto &x : all) if (!x.text.isEmpty()) m << QJsonObject{{"role", x.mine ? "user" : "assistant"}, {"content", x.text}};
        o["messages"] = m;
    }
    o["stream"] = service_["stream"];
    return QJsonDocument(o).toJson(QJsonDocument::Compact);
}
void ChatAdapter::send(const QList<ChatMessage> &all) {
    if (busy()) return;
    if (!problem_.isEmpty()) { emit failed(problem_); return; }
    buffer_.clear(); failure_.clear(); any_ = stopping_ = complete_ = false;
    reply_ = net_.post(request(), body(all));
    limit_.start(service_["connect_timeout_ms"].toInt());
    const int idle = service_["idle_timeout_ms"].toInt();
    // Accepted: from here on the service may take its time to think.
    connect(reply_, &QNetworkReply::requestSent, this, [this, idle] { limit_.start(idle); });
    connect(reply_, &QNetworkReply::readyRead, this, [this, idle] { limit_.start(idle); received(); });
    connect(reply_, &QNetworkReply::finished, this, &ChatAdapter::done);
}
void ChatAdapter::stop() { if (reply_) { stopping_ = true; reply_->abort(); } }
bool ChatAdapter::line(const QByteArray &raw) {
    QByteArray l = raw.trimmed();
    if (l.startsWith("data:")) l = l.mid(5).trimmed();
    else if (l.isEmpty() || l.startsWith(':') || l.startsWith("event:") || l.startsWith("id:") || l.startsWith("retry:")) return true;
    if (l == "[DONE]") { complete_ = true; return true; }
    QJsonParseError e;
    const QJsonDocument d = QJsonDocument::fromJson(l, &e);
    if (e.error != QJsonParseError::NoError) { failure_ = "the service sent something that is not JSON"; return false; }
    const QString words = pointer(d.object(), service_["delta"].toString()).toString();
    if (!words.isEmpty()) { any_ = true; emit piece(words); }
    return true;
}
void ChatAdapter::received() {
    if (!reply_) return;
    buffer_ += reply_->readAll();
    if (buffer_.size() > Most) { failure_ = "the answer is too long"; reply_->abort(); return; }
    const QByteArray type = reply_->header(QNetworkRequest::ContentTypeHeader).toByteArray();
    if (reply_->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200 || type.startsWith("application/json")) return;   // complete documents wait for the end
    for (qsizetype at; (at = buffer_.indexOf('\n')) >= 0;) {
        const QByteArray l = buffer_.left(at);
        buffer_.remove(0, at + 1);
        const QPointer<QNetworkReply> same = reply_;
        if (!line(l)) { if (reply_) reply_->abort(); return; }
        if (reply_ != same) return;          // stopped by whoever got the piece
    }
}
void ChatAdapter::done() {
    if (!reply_) return;
    received();
    if (!reply_) return;
    const int status = reply_->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (stopping_ || !failure_.isEmpty()) return end(failure_);
    if (status >= 300) {
        const QString said = pointer(QJsonDocument::fromJson(buffer_).object(), "/error/message").toString().left(300);
        return end(QString("the service refused with status %1%2").arg(status).arg(said.isEmpty() ? "" : ": " + said));
    }
    if (reply_->error() != QNetworkReply::NoError)
        return end(any_ ? "the connection was lost within the answer" : reply_->error() == QNetworkReply::ConnectionRefusedError || status == 0 ? "no service answers at " + place() : "the connection was lost");
    if (reply_->header(QNetworkRequest::ContentTypeHeader).toByteArray().startsWith("application/json")) {
        const QJsonDocument d = QJsonDocument::fromJson(buffer_);
        QJsonValue words = pointer(d.object(), service_["answer"].toString());
        if (!words.isString()) words = pointer(d.object(), service_["delta"].toString());
        if (!words.isString()) return end(d.isNull() ? "the service sent something that is not JSON" : "the answer has no text at " + service_["answer"].toString());
        any_ = true;
        emit piece(words.toString());
    } else if (!buffer_.trimmed().isEmpty() && !line(buffer_)) return end(failure_);
    end(any_ || complete_ ? QString() : "the answer was empty");
}
void ChatAdapter::end(const QString &error) {
    limit_.stop();
    QNetworkReply *r = reply_;
    reply_ = nullptr;
    r->disconnect(this); r->deleteLater();
    if (stopping_) { stopping_ = false; emit stopped(); }
    else if (error.isEmpty()) emit finished();
    else emit failed(error);
}
void ChatAdapter::test() {
    if (!problem_.isEmpty()) { emit tested(false, problem_); return; }
    auto over = std::make_shared<bool>(false);
    auto watch = [this, over](auto *s) {
        using S = std::remove_pointer_t<decltype(s)>;
        auto tell = [this, over, s](bool ok) {
            if (std::exchange(*over, true)) return;
            s->deleteLater();
            emit tested(ok, ok ? "a service listens at " + place() : "no service answers at " + place());
        };
        connect(s, &S::connected, this, [tell] { tell(true); });
        connect(s, &S::errorOccurred, this, [tell] { tell(false); }, Qt::QueuedConnection);
        QTimer::singleShot(service_["connect_timeout_ms"].toInt(), s, [tell] { tell(false); });
    };
    if (!socket_.isEmpty()) { auto *s = new QLocalSocket(this); watch(s); s->connectToServer(socket_); }
    else { auto *s = new QTcpSocket(this); s->setProxy(QNetworkProxy::NoProxy); watch(s); s->connectToHost(url_.host(), quint16(url_.port(url_.scheme() == "https" ? 443 : 80))); }
}
