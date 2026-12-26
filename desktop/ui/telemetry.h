// Measurements for everything the desktop shows. One timer, only while somebody
// subscribes, and never more often than the configuration allows. No threads.
#pragma once
#include <QJsonObject>
#include <QObject>
#include <QHash>
#include <QTimer>

namespace aios {
class Telemetry : public QObject {
    Q_OBJECT
public:
    struct Sample {
        bool valid = false;
        double cpu = -1;                     // busy share of all processors, 0 to 1; less: not known yet
        quint64 memoryTotal = 0, memoryAvailable = 0;
        QList<QJsonObject> instances;        // snapshots of runtimes that serve diagnostics
    };
    static Telemetry &get();
    void setShortest(int ms);
    void subscribe(QObject *who, int ms);    // ends with unsubscribe() or with the object
    void unsubscribe(QObject *who);
    const Sample &last() const { return last_; }
    quint64 count() const { return count_; }
    bool idle() const { return !timer_.isActive(); }
signals:
    void sampled();
private:
    Telemetry();
    void adjust();
    void measure();
    void finish();
    QTimer timer_;
    QHash<QObject *, int> wants_;
    int shortest_ = 2000, waiting_ = 0;
    quint64 busy_ = 0, all_ = 0, count_ = 0;
    Sample last_, next_;
};
QString sizeText(double bytes);
}
