// The module aiosservice: a service of this user, by its name, over the protocol of
// docs/local-services.md. What a conversation looks like in it is in docs/chat.md.
#include "transport.h"
#include <aios/client.h>
#include <QSocketNotifier>
#include <functional>
#include <memory>
#include <mutex>
#include <system_error>
#include <thread>
namespace {
constexpr quint64 Conversation = 1;          // flag among the capabilities
constexpr quint32 Converse = 1;              // the operation
enum Kind : quint32 { Lines, Document, Words };                  // of a piece
using Client = std::shared_ptr<aios_client>;
using Reached = std::function<void(const Client &, int status, const QString &why)>;

class Service : public ChatTransport, public ChatTransportDetail {
    Q_OBJECT
    Q_INTERFACES(ChatTransportDetail)
public:
    explicit Service(QObject *parent) : ChatTransport(parent), link_(std::make_shared<Link>()) { link_->to = this; }
    ~Service() override { std::lock_guard hold(link_->lock); link_->to = nullptr; }
    int status() const override { return status_; }
    bool json() const override { return json_; }
    bool refused() const override { return refused_; }
    QString reason() const override { return reason_; }
    QString peer() const override {
        const QString title = QString::fromUtf8(*info_.title ? info_.title : info_.name);
        const QString state = info_.state.condition == AIOS_SERVICE_WAITING ? "waiting for capacity"
            : info_.state.condition == AIOS_SERVICE_READY ? "ready" : "closing";
        return QString("%1, %2; protocol %3, aios %4").arg(title, state).arg(info_.protocol).arg(QString::fromUtf8(info_.software));
    }
    bool waiting() const override { return info_.state.condition == AIOS_SERVICE_WAITING; }
    void setPatience(int ms) override { patience_ = ms; }

    // A connection for each request: closing it is how a request is given up.
    void post(const QUrl &url, const QString &, const QByteArray &body) override {
        status_ = 0; json_ = refused_ = false; words_.clear(); active_ = true;
        const quint64 turn = ++turn_;
        reach(url, patience_, [this, turn, body](const Client &c, int rc, const QString &why) {
            if (!active_ || turn != turn_) return;                // given up since
            if (!c) { refused_ = rc == AIOS_REFUSED; return over(false, why); }
            if (const QString no = unfit(c); !no.isEmpty()) return over(false, no);
            if (size_t(body.size()) > info_.message_bytes)
                return over(false, QString("the conversation is longer than the %1 KiB that the service takes").arg(info_.message_bytes / 1024));
            quint64 id = 0;
            // Without waiting: what the socket does not take at once goes out in read().
            if (uint64_t n = 0; aios_client_call(c.get(), Converse, body.constData(), size_t(body.size()), 0, &n) == AIOS_OK) id = n;
            int fd = -1;
            if (!id || aios_client_descriptor(c.get(), &fd) != AIOS_OK) return over(false, "the connection was lost");
            client_ = c; status_ = 200;
            notifier_ = new QSocketNotifier(fd, QSocketNotifier::Read, this);
            connect(notifier_, &QSocketNotifier::activated, this, [this] { read(); });
            emit accepted();
        });
    }
    void abort() override { if (active_) over(false, {}); }
    void test(const QUrl &url, const QString &, int ms) override {
        reach(url, ms, [this](const Client &c, int, const QString &why) { reason_ = c ? unfit(c) : why; emit tested(c && reason_.isEmpty()); });
    }
private:
    struct Link { std::mutex lock; Service *to = nullptr; };
    // Connecting waits for the greeting, and a service that hangs gives none: on a thread
    // of its own, which nobody waits for.
    void reach(const QUrl &url, int ms, Reached then) {
        try {
            std::thread([link = link_, name = url.path().toUtf8(), ms, then = std::move(then)] {
                aios_client_config config{};
                config.service = name.constData(); config.timeout_ns = uint64_t(ms) * 1000000;
                aios_client *c = nullptr; char why[240] = "";
                const int rc = aios_client_connect(&config, &c, why, sizeof why);
                const Client held = c ? Client(c, [](aios_client *x) { aios_client_close(x); }) : Client();
                std::lock_guard hold(link->lock);
                if (link->to) QMetaObject::invokeMethod(link->to, [=] { then(held, rc, QString::fromUtf8(why)); }, Qt::QueuedConnection);
            }).detach();
        } catch (const std::system_error &e) {
            QMetaObject::invokeMethod(this, [then, why = QString(e.what())] { then({}, AIOS_INTERNAL, why); }, Qt::QueuedConnection);
        }
    }
    QString unfit(const Client &c) {
        aios_client_describe(c.get(), &info_);
        return info_.capabilities & Conversation ? QString() : QString("the service %1 offers no conversation").arg(QString::fromUtf8(info_.name));
    }
    void read() {
        const Client c = client_;
        for (int i = 0; c && i < 64; i++) {
            aios_client_event e;
            const int rc = aios_client_next(c.get(), 0, &e);
            if (rc == AIOS_BUSY) return;
            if (rc != AIOS_OK) return over(false, {});
            if (e.type == AIOS_CLIENT_END) return ended(e);
            if (e.type != AIOS_CLIENT_PIECE) continue;
            const QByteArray data(static_cast<const char *>(e.data), qsizetype(e.bytes));
            if (e.kind == Words) words_ = QString::fromUtf8(data).simplified().left(300);
            else if (e.kind <= Document) { json_ = e.kind == Document; emit received(data); }
            if (client_ != c) return;        // given up by whoever got it
        }
        // More may be here already, where the notifier does not see it. The window first.
        QMetaObject::invokeMethod(this, [this, c] { if (c && client_ == c) read(); }, Qt::QueuedConnection);
    }
    void ended(const aios_client_event &e) {
        switch (e.outcome) {
        case AIOS_CALL_DONE: return over(true, {});
        case AIOS_CALL_FAILED: return over(false, words_.isEmpty() ? QString("the service failed with code %1").arg(e.code) : "the service refused: " + words_);
        case AIOS_CALL_CANCELLED: return over(false, "the service stopped the answer");
        case AIOS_CALL_EXPIRED: return over(false, "the answer took longer than the service allows");
        case AIOS_CALL_REFUSED: return over(false, "the service takes no more requests");
        default: return over(false, {});     // lost
        }
    }
    void over(bool ok, const QString &why) {
        if (notifier_) { notifier_->setEnabled(false); notifier_->deleteLater(); notifier_ = nullptr; }
        client_.reset(); active_ = false; reason_ = why;
        emit finished(ok);
    }
    std::shared_ptr<Link> link_;
    Client client_;
    QSocketNotifier *notifier_ = nullptr;
    aios_service_info info_{};
    QString reason_, words_;
    quint64 turn_ = 0;
    int status_ = 0, patience_ = 5000;
    bool active_ = false, json_ = false, refused_ = false;
};
class Factory : public QObject, public ChatTransportFactory {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.aios.ChatTransportFactory/1")
    Q_INTERFACES(ChatTransportFactory)
public:
    ChatTransport *create(QObject *parent) override { return new Service(parent); }
};
}
#include "service.moc"
