#include "adapter.h"
#include "../config/local.h"
#include "transport.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QPluginLoader>
#include <utility>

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
    limit_.setSingleShot(true); limit_.setTimerType(Qt::PreciseTimer);
    connect(&limit_, &QTimer::timeout, this, [this] { failure_ = "the service did not answer in time"; if (busy_) transport_->abort(); });
    configure(c);
}
void ChatAdapter::configure(const QJsonObject &c) {
    stop();
    service_ = c["service"].toObject();
    const QString e = service_["endpoint"].toString();
    problem_.clear(); socket_.clear(); url_.clear(); module_ = "aioshttp"; transport_ = nullptr;
    if (e.isEmpty()) { problem_ = "No service is configured"; return; }
    if (e.startsWith("unix:")) {
        socket_ = e.section(':', 1, 1);
        url_ = QUrl("unix+http://localhost" + (e.count(':') > 1 ? e.section(':', 2) : QString("/")));
        return;
    }
    url_ = QUrl(e);
    if (url_.scheme() == "service") { module_ = "aiosservice"; return; }
    if (!url_.isValid() || url_.host().isEmpty()) problem_ = "The address is not valid: " + e;
    else if (!aios::isLoopback(url_.host()) && !service_["allow_remote"].toBool()) problem_ = "The address is not on this computer. Permit remote services in the settings to use it";
}
QString ChatAdapter::place() const { return url_.scheme() == "service" ? url_.toString() : socket_.isEmpty() ? url_.host() + (url_.port() > 0 ? ":" + QString::number(url_.port()) : QString()) : socket_; }
bool ChatAdapter::ready() {
    if (transport_) return true;
    if (!loaded_.contains(module_)) {
        QPluginLoader l("aios/" + module_);  // among the plugins of Qt; stays loaded
        auto *f = qobject_cast<ChatTransportFactory *>(l.instance());
        if (!f) { failure_ = "the network part of the chat cannot be loaded: " + l.errorString(); return false; }
        ChatTransport *t = loaded_[module_] = f->create(this);
        auto *more = qobject_cast<ChatTransportDetail *>(t);
        // Accepted: from here on the service may take its time to think.
        connect(t, &ChatTransport::accepted, this, [this, more] {
            if (!busy_) return;
            limit_.start(service_["idle_timeout_ms"].toInt());
            if (more && more->waiting()) emit progress("The service waits for capacity");
        });
        connect(t, &ChatTransport::received, this, &ChatAdapter::received);
        connect(t, &ChatTransport::finished, this, &ChatAdapter::done);
        connect(t, &ChatTransport::tested, this, [this, t, more](bool ok) {
            if (t != transport_) return;     // configured anew since
            if (more && ok) emit tested(true, place() + ": " + more->peer());
            else if (more && !more->reason().isEmpty()) emit tested(false, more->reason());
            else emit tested(ok, (ok ? "a service listens at " : "no service answers at ") + place());
        });
    }
    transport_ = loaded_[module_]; detail_ = qobject_cast<ChatTransportDetail *>(transport_);
    return true;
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
    if (!ready()) { emit failed(failure_); return; }
    busy_ = true; turn_++;
    limit_.start(service_["connect_timeout_ms"].toInt());
    if (detail_) detail_->setPatience(service_["connect_timeout_ms"].toInt());
    transport_->post(url_, socket_, body(all));
}
void ChatAdapter::stop() { if (busy_) { stopping_ = true; transport_->abort(); } }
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
    else if (const QString at = service_["progress"].toString(); !at.isEmpty())
        if (const QString doing = pointer(d.object(), at).toString().simplified().left(120); !doing.isEmpty()) emit progress(doing);
    return true;
}
void ChatAdapter::received(const QByteArray &more) {
    if (!busy_) return;
    limit_.start(service_["idle_timeout_ms"].toInt());
    qsizetype from = buffer_.size();         // up to there no line ends
    buffer_ += more;
    if (buffer_.size() > Most) { failure_ = "the answer is too long"; transport_->abort(); return; }
    if (transport_->status() != 200 || transport_->json()) return;   // complete documents wait for the end
    for (qsizetype at; (at = buffer_.indexOf('\n', from)) >= 0;) {
        const QByteArray l = buffer_.left(at);
        buffer_.remove(0, at + 1); from = 0;
        const quint64 same = turn_;
        if (!line(l)) { transport_->abort(); return; }
        if (!busy_ || turn_ != same) return;                         // stopped by whoever got the piece
    }
}
void ChatAdapter::done(bool ok) {
    if (!busy_) return;
    const int status = transport_->status();
    if (stopping_ || !failure_.isEmpty()) return end(failure_);
    if (!ok && detail_ && !detail_->reason().isEmpty()) return end(detail_->reason());
    if (status >= 300) {
        const QString said = pointer(QJsonDocument::fromJson(buffer_).object(), "/error/message").toString().left(300);
        return end(QString("the service refused with status %1%2").arg(status).arg(said.isEmpty() ? "" : ": " + said));
    }
    if (!ok) return end(any_ ? "the connection was lost within the answer" : transport_->refused() || status == 0 ? "no service answers at " + place() : "the connection was lost");
    if (transport_->json()) {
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
    busy_ = false;
    if (stopping_) { stopping_ = false; emit stopped(); }
    else if (error.isEmpty()) emit finished();
    else emit failed(error);
}
void ChatAdapter::test() {
    if (!problem_.isEmpty()) { emit tested(false, problem_); return; }
    if (!ready()) { emit tested(false, failure_); return; }
    transport_->test(url_, socket_, service_["connect_timeout_ms"].toInt());
}
