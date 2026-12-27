#include "compute.h"
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QRegularExpression>
#include <QSet>
#include <QSysInfo>
#include <QThread>
namespace aios {
namespace {
QString text(const QString &file) { QFile f(file); return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.read(1 << 20)).trimmed() : QString(); }
const char unknown[] = "not known";
QString bytes(const QJsonObject &o, const char *k) { return o.contains(k) ? sizeText(o[k].toDouble()) : unknown; }
QString number(const QJsonObject &o, const char *k) { return o.contains(k) ? QString::number(o[k].toDouble(), 'f', 0) : unknown; }
QString ago(const QJsonObject &d) {
    if (!d.contains("sample_age_ms")) return "never";
    const double s = d["sample_age_ms"].toDouble() / 1000;
    return (s < 10 ? QString::number(s, 'f', 1) : QString::number(s, 'f', 0)) + " s ago";
}
QString amount(double n) { return QString::number(n, 'f', n == double(qRound64(n)) ? 0 : 1); }
// The least that a control group around this process allows, in processors; 0: no limit.
double quota() {
    double least = 0;
    QString at = text("/proc/self/cgroup").section("0::", 1).section('\n', 0, 0);
    for (; at.size() > 1; at = at.section('/', 0, -2)) {
        const QStringList v = text("/sys/fs/cgroup" + at + "/cpu.max").split(' ');
        if (v.size() == 2 && v[0] != "max" && v[1].toDouble() > 0) { const double n = v[0].toDouble() / v[1].toDouble(); least = least > 0 ? std::min(least, n) : n; }
    }
    return least;
}
QString kindOf(const QJsonObject &memory) {
    const QString k = memory["kind"].toString();
    return k == "device" ? "Own memory" : k == "unified" ? "Shared memory" : k == "pinned" ? "Pinned memory" : k == "host" ? "Computer's memory" : "Memory";
}
}
const Processors &processors() {
    static const Processors known = [] {
        Processors p; const int mine = QThread::idealThreadCount(); p.model = QSysInfo::currentCpuArchitecture();
        static const QRegularExpression model("^model name\\s*:\\s*(.*)$", QRegularExpression::MultilineOption);
        if (const auto m = model.match(text("/proc/cpuinfo")); m.hasMatch()) p.model = m.captured(1).simplified();
        const QDir d("/sys/devices/system/cpu"); QSet<QString> cores, packages;
        for (const QString &c : d.entryList({"cpu?", "cpu??", "cpu???", "cpu????"}, QDir::Dirs)) {
            const QString at = d.filePath(c) + "/topology/", package = text(at + "physical_package_id"), core = text(at + "core_id");
            if (!package.isEmpty() && !core.isEmpty()) { packages << package; cores << package + ":" + core; }
        }
        p.cores = int(cores.size()); p.packages = int(packages.size());
        p.logical = 0;
        for (const QString &part : text("/sys/devices/system/cpu/online").split(',', Qt::SkipEmptyParts)) p.logical += part.section('-', -1).toInt() - part.section('-', 0, 0).toInt() + 1;
        if (!p.logical) p.logical = mine;
        const double most = quota(); p.usable = most > 0 ? std::min(most, double(mine)) : mine;
        p.nodes = int(QDir("/sys/devices/system/node").entryList({"node?", "node??", "node???"}, QDir::Dirs).size());
        return p;
    }();
    return known;
}
QList<Compute> compute(const Telemetry::Sample &s) {
    auto count = [](int n, const char *one, const char *many) { return n ? QString("%1 %2").arg(n).arg(n == 1 ? one : many) : QString(many) + " " + unknown; };
    const Processors &p = processors();
    Compute here; here.name = "This computer";
    const QString busy = s.cpu >= 0 ? QString("%1 % busy").arg(s.cpu * 100, 0, 'f', 0) : "measuring...", available = s.valid ? sizeText(double(s.memoryAvailable)) + " available" : "not measured";
    here.brief << count(p.logical, "processor", "processors") + ", " + busy << "Memory: " + available << p.model << count(p.cores, "core", "cores") + ", " + count(p.nodes, "memory node", "memory nodes");
    here.all << qMakePair("Processor", p.model) << qMakePair("Topology", count(p.packages, "package", "packages") + ", " + count(p.cores, "core", "cores") + ", " + count(p.logical, "logical processor", "logical processors"))
             << qMakePair("Memory nodes", p.nodes ? QString::number(p.nodes) : unknown)
             << qMakePair("Processors, usable by you", amount(p.usable) + " of " + QString::number(p.logical))
             << qMakePair("Processors, estimated available", s.cpu >= 0 ? QString::number(std::min(p.usable, p.logical * (1 - s.cpu)), 'f', 1) : unknown)
             << qMakePair("Memory, physical", s.valid ? sizeText(double(s.memoryTotal)) : unknown) << qMakePair("Memory, estimated available", s.valid ? sizeText(double(s.memoryAvailable)) : unknown);
    if (s.valid) here.used = double(s.memoryTotal - s.memoryAvailable) / double(s.memoryTotal);
    QList<Compute> r{{}};
    for (const QJsonObject &i : s.instances) {
        const QString who = i["name"].toString() + "." + QString::number(i["pid"].toInt());
        const QJsonObject may = i["entitlement"].toObject(), lanes = i["lanes"].toObject(), accounts = i["accounts"].toObject();
        here.all << qMakePair(who + ", granted entitlement", may.contains("permitted") ? (may["permitted"].toInt() ? number(may, "lanes") + " lanes" : QString(may["draining"].toInt() ? "stopped" : "nothing to run")) + ", " + number(lanes, "executing") + " at work" : unknown)
                 << qMakePair(who + ", allocated by the runtime", bytes(accounts["total"].toObject(), "committed") + " of " + bytes(accounts, "budget_bytes"));
        for (const auto &v : i["devices"].toObject()["list"].toArray()) {
            const QJsonObject d = v.toObject();
            if (d["class"].toString() == "cpu") continue;          // it is the first of the list already
            Compute c; c.name = d["name"].toString(); c.of = who;
            const QString state = d["state"].toString() == "available" ? "available" : d["state"].toString() + ", " + d["reason"].toString();
            const bool live = d["live"].toInt(), may = d["permitted"].toInt();
            const QString allowed = !live ? "none in force" : may ? QString("%1 operations at a time").arg(number(d, "operations")) : QString("no new work");
            c.all << qMakePair("Used by", who + ", through " + d["backend"].toString()) << qMakePair("Kind", d["class"].toString() == "simulated" ? "simulated, no hardware" : d["class"].toString())
                  << qMakePair("State", state) << qMakePair("Measured", ago(d)) << qMakePair("Pressure", d["pressure"].toString() == "unknown" ? unknown : d["pressure"].toString())
                  << qMakePair("Load", d.contains("load_permille") ? QString("%1 %").arg(d["load_permille"].toDouble() / 10, 0, 'f', 0) : unknown)
                  << qMakePair("Entitlement", allowed) << qMakePair("Operations under way, waiting", number(d, "outstanding") + ", " + number(d, "waiting"))
                  << qMakePair("Memory is the computer's own", d.contains("unified") ? QString(d["unified"].toInt() ? "yes" : "no") : QString(unknown));
            double total = 0, used = 0; QString capacity, entitled;
            for (const auto &w : d["domains"].toArray()) {
                const QJsonObject m = w.toObject(); const QString k = kindOf(m);
                c.all << qMakePair(k + ", physical", bytes(m, "total_bytes")) << qMakePair(k + ", estimated available", bytes(m, "available_bytes"))
                      << qMakePair(k + ", granted entitlement", bytes(m, "budget_bytes")) << qMakePair(k + ", allocated by the runtime", bytes(m, "allocated_bytes"))
                      << qMakePair(k + ", registered from outside", bytes(m, "registered_bytes"));
                if (!capacity.isEmpty() || !m.contains("total_bytes")) continue;
                total = m["total_bytes"].toDouble(); used = m.contains("available_bytes") ? total - m["available_bytes"].toDouble() : -1;
                capacity = sizeText(total) + (used >= 0 ? ", " + sizeText(total - used) + " available" : ", rest " + QString(unknown)); entitled = bytes(m, "allocated_bytes") + " of " + bytes(m, "budget_bytes") + " entitled";
            }
            if (total > 0 && used >= 0) c.used = used / total;
            // An old measurement is said to be one.
            const bool old = d["sample_age_ms"].toDouble() > 5000;
            c.brief << state + (old ? ", measured " + ago(d) : ", " + number(d, "outstanding") + " under way") << "Memory: " + (capacity.isEmpty() ? QString(unknown) : capacity);
            if (!entitled.isEmpty()) c.brief << "In use: " + entitled;
            c.brief << "Entitlement: " + allowed << "Of " + who + ", " + d["backend"].toString();
            r << c;
        }
    }
    r[0] = here;
    return r;
}
QList<QPair<QString, QString>> supervised(const QJsonObject &instance) {
    QList<QPair<QString, QString>> r;
    const QJsonObject all = instance["workloads"].toObject();
    if (all.isEmpty()) return r;
    r << qMakePair("Supervised programs", number(all, "count") + " of " + number(all, "capacity") + " places, " + bytes(all, "reserved_bytes") + " reserved; " + number(all, "failed") + " of " + number(all, "starts") + " have failed");
    for (const auto &v : all["list"].toArray()) {
        const QJsonObject w = v.toObject();
        const QString state = w["state"].toString(), cause = w["cause"].toString();
        QString text = state + (w["frozen"].toInt() ? ", frozen" : "") + (cause == "none" ? "" : " (" + cause + ")");
        // Without a process there is nothing to measure; with one, what nobody measured is not zero.
        if (state == "starting" || state == "running" || state == "draining" || state == "stopping")
            text += "; memory " + (w["current_bytes"].isDouble() ? bytes(w, "current_bytes") : unknown) + (w["ceiling_bytes"].isDouble() ? " of " + bytes(w, "ceiling_bytes") : QString(", no limit enforced"));
        r << qMakePair("  " + w["name"].toString(), text);
    }
    return r;
}
}
