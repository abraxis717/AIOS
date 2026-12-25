#include "telemetry.h"
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QLocalSocket>
#include <algorithm>
#include <memory>
#include <utility>

namespace aios {
Telemetry &Telemetry::get() { static Telemetry t; return t; }
Telemetry::Telemetry() { connect(&timer_, &QTimer::timeout, this, &Telemetry::measure); }
void Telemetry::setShortest(int ms) { shortest_ = std::max(500, ms); adjust(); }
void Telemetry::subscribe(QObject *who, int ms) {
    if (!wants_.contains(who)) connect(who, &QObject::destroyed, this, [this, who] { unsubscribe(who); });
    wants_[who] = ms;
    const bool first = !timer_.isActive();
    adjust();
    if (first) measure();
}
void Telemetry::unsubscribe(QObject *who) {
    if (wants_.remove(who)) disconnect(who, nullptr, this, nullptr);
    adjust();
}
void Telemetry::adjust() {
    if (wants_.isEmpty()) return timer_.stop();
    const int ms = std::max(shortest_, *std::min_element(wants_.cbegin(), wants_.cend()));
    if (!timer_.isActive() || timer_.interval() != ms) timer_.start(ms);
}
void Telemetry::measure() {
    if (waiting_) return;                    // the last one is not finished
    next_ = {};
    QFile cpu("/proc/stat"), memory("/proc/meminfo");
    if (cpu.open(QIODevice::ReadOnly)) {
        const QList<QByteArray> v = cpu.readLine().simplified().split(' ');
        quint64 all = 0;
        for (int i = 1; i < std::min<int>(v.size(), 9); i++) all += v[i].toULongLong();
        const quint64 busy = v.size() > 5 ? all - v[4].toULongLong() - v[5].toULongLong() : 0;
        next_.cpu = all_ && all > all_ ? std::clamp(double(busy - busy_) / double(all - all_), 0.0, 1.0) : last_.cpu;
        busy_ = busy; all_ = all;
    }
    if (memory.open(QIODevice::ReadOnly))
        for (const QByteArray &l : memory.readAll().split('\n')) {
            const quint64 bytes = l.simplified().split(' ').value(1).toULongLong() * 1024;
            if (l.startsWith("MemTotal:")) next_.memoryTotal = bytes;
            if (l.startsWith("MemAvailable:")) next_.memoryAvailable = bytes;
        }
    next_.valid = next_.memoryTotal > 0;
    const QDir d(qEnvironmentVariable("XDG_RUNTIME_DIR", "/nonexistent") + "/aios");
    const QStringList sockets = d.entryList({"*.sock"}, QDir::System, QDir::Name).mid(0, 16);
    waiting_ = 1;
    for (const QString &name : sockets) {
        auto *s = new QLocalSocket(this);
        waiting_++;
        auto over = std::make_shared<bool>(false);       // both signals can come
        auto done = [this, s, over] {
            if (std::exchange(*over, true)) return;
            const QJsonObject o = QJsonDocument::fromJson(s->readAll()).object();
            if (o["format"].toInt() == 1) next_.instances << o;
            s->disconnect(this); s->deleteLater();
            finish();
        };
        connect(s, &QLocalSocket::disconnected, this, done);
        connect(s, &QLocalSocket::errorOccurred, this, done, Qt::QueuedConnection);
        QTimer::singleShot(1000, s, [s] { s->abort(); emit s->errorOccurred(QLocalSocket::SocketTimeoutError); });
        s->connectToServer(d.filePath(name));
    }
    finish();
}
void Telemetry::finish() {
    if (--waiting_) return;
    std::sort(next_.instances.begin(), next_.instances.end(), [](const auto &a, const auto &b) { return a["pid"].toInt() < b["pid"].toInt(); });
    last_ = next_;
    count_++;
    emit sampled();
}
QString sizeText(double b) {
    static const char *const unit[] = {"B", "KiB", "MiB", "GiB", "TiB"};
    int i = 0;
    while (b >= 1024 && i < 4) { b /= 1024; i++; }
    return QString::number(b, 'f', i ? 1 : 0) + ' ' + unit[i];
}
}
