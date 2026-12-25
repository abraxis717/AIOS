#include "facts.h"
#include "../ui/telemetry.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QProcess>
#include <QRegularExpression>
#include <QStorageInfo>
#include <QSysInfo>
#include <QThread>
using aios::sizeText;
namespace facts {
QString read(const QString &file) {
    QFile f(file);
    return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.read(65536)).trimmed() : QString();
}
QString run(const QString &program, const QStringList &arguments, bool *ok) {
    QProcess p;
    p.setStandardErrorFile(QProcess::nullDevice());
    p.start(program, arguments, QIODevice::ReadOnly);
    const bool good = p.waitForFinished(5000) && p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0;
    if (!good && p.state() != QProcess::NotRunning) { p.kill(); p.waitForFinished(1000); }
    if (ok) *ok = good;
    return QString::fromUtf8(p.readAllStandardOutput());
}
static QString cpuField(const QString &name) {
    static const QString info = read("/proc/cpuinfo");
    const auto m = QRegularExpression("^" + name + "\\s*:\\s*(.*)$", QRegularExpression::MultilineOption).match(info);
    return m.captured(1).simplified();
}
static QString driver(const QString &device) { return QFileInfo(device + "/driver").symLinkTarget().section('/', -1); }
// "Vendor device" from the PCI list of the hwdata package, or the numbers.
static QString pciName(const QString &vendor, const QString &device) {
    static QHash<QString, QString> known;
    const QString key = vendor.mid(2) + ":" + device.mid(2);
    if (!known.contains(key)) {
        QString name = "PCI " + key;
        QFile f("/usr/share/hwdata/pci.ids");
        if (f.open(QIODevice::ReadOnly)) {
            bool in = false;
            while (!f.atEnd()) {
                const QString l = QString::fromUtf8(f.readLine()).chopped(1);
                if (!l.startsWith('\t') && !l.startsWith('#')) { if (in) break; if ((in = l.startsWith(vendor.mid(2) + "  "))) name = l.mid(6) + " (" + key + ")"; }
                else if (in && l.startsWith("\t" + device.mid(2) + "  ")) { name = name.section(" (", 0, 0) + ", " + l.mid(7); break; }
            }
        }
        known[key] = name;
    }
    return known[key];
}
Pairs general() {
    Pairs p;
    const QString maker = read("/sys/class/dmi/id/sys_vendor"), product = read("/sys/class/dmi/id/product_name");
    p << qMakePair("Operating system", QSysInfo::prettyProductName())
      << qMakePair("Kernel", QSysInfo::kernelType() + " " + QSysInfo::kernelVersion())
      << qMakePair("Computer", QString(maker + " " + product).trimmed().isEmpty() ? "not reported" : QString(maker + " " + product).trimmed())
      << qMakePair("Processor", cpuField("model name").isEmpty() ? QSysInfo::currentCpuArchitecture() : cpuField("model name"))
      << qMakePair("Started by", QFile::exists("/sys/firmware/efi") ? "UEFI" : "BIOS")
      << qMakePair("Host name", QSysInfo::machineHostName());
    if (QFile::exists("/run/archiso")) {
        p << qMakePair("Session", "live system; changes are kept in memory only");
        const QString kept = read("/run/aios-persist/active").simplified();
        p << qMakePair("Persistent storage", kept.isEmpty() ? "off" : kept);
    }
    const qint64 up = qint64(read("/proc/uptime").section(' ', 0, 0).toDouble());
    p << qMakePair("Running for", QString("%1 h %2 min").arg(up / 3600).arg(up / 60 % 60));
    return p;
}
QList<Device> devices() {
    QList<Device> d;
    d << Device{"Processor", cpuField("model name").isEmpty() ? QSysInfo::currentCpuArchitecture() : cpuField("model name"), QString("%1 logical processors").arg(QThread::idealThreadCount())};
    const QStringList flags = cpuField("flags").split(' ');
    QStringList vector;
    for (const char *f : {"sse4_2", "avx", "avx2", "avx512f", "amx_tile"}) if (flags.contains(f)) vector << f;
    if (!vector.isEmpty()) d << Device{"Processor", "Vector units", vector.join(", ")};
    const QDir drm("/sys/class/drm");
    for (const QString &c : drm.entryList({"card?", "card??"}, QDir::Dirs)) {
        const QString at = drm.filePath(c) + "/device", vendor = read(at + "/vendor");
        d << Device{"Graphics", vendor.isEmpty() ? c : pciName(vendor, read(at + "/device")), "driver " + (driver(at).isEmpty() ? "unknown" : driver(at))};
    }
    const QDir block("/sys/block");
    for (const QString &b : block.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
        const QString at = block.filePath(b);
        if (!QFile::exists(at + "/device")) continue;                    // no loop, memory or mapped devices
        const QString name = (read(at + "/device/vendor").remove(QRegularExpression("^0x.*")) + " " + read(at + "/device/model")).simplified();
        d << Device{"Storage", (name.isEmpty() ? "" : name + ", ") + "/dev/" + b, sizeText(read(at + "/size").toDouble() * 512) + (read(at + "/removable") == "1" ? ", removable" : "") + (read(at + "/ro") == "1" ? ", read-only" : "")};
    }
    const QDir net("/sys/class/net");
    for (const QString &n : net.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
        const QString at = net.filePath(n);
        if (n == "lo") continue;
        const QString vendor = read(at + "/device/vendor");
        d << Device{QFile::exists(at + "/wireless") ? "Wireless network" : "Network", vendor.startsWith("0x") && !read(at + "/device/device").isEmpty() ? n + ", " + pciName(vendor, read(at + "/device/device")) : n, read(at + "/operstate") + (driver(at + "/device").isEmpty() ? "" : ", driver " + driver(at + "/device"))};
    }
    const QDir sound("/proc/asound");
    for (const QString &c : sound.entryList({"card?"}, QDir::Dirs)) d << Device{"Sound", read(sound.filePath(c) + "/id"), c};
    const QDir usb("/sys/bus/usb/devices");
    for (const QString &u : usb.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
        if (u.contains(':') || u.startsWith("usb")) continue;
        const QString name = (read(usb.filePath(u) + "/manufacturer") + " " + read(usb.filePath(u) + "/product")).simplified();
        d << Device{"USB", name.isEmpty() ? "device " + read(usb.filePath(u) + "/idVendor") + ":" + read(usb.filePath(u) + "/idProduct") : name, read(usb.filePath(u) + "/speed") + " Mbit/s"};
    }
    return d;
}
Pairs resources() {
    Pairs p;
    p << qMakePair("Load, 1 / 5 / 15 min", read("/proc/loadavg").section(' ', 0, 2).replace(' ', " / "));
    const auto some = QRegularExpression("some avg10=([0-9.]+)").match(read("/proc/pressure/memory"));
    p << qMakePair("Waiting for memory", some.hasMatch() ? some.captured(1) + " % of the last 10 s" : "not measured by this kernel");
    double swap = 0, used = 0;
    for (const QString &l : read("/proc/swaps").split('\n').mid(1)) { swap += l.simplified().section(' ', 2, 2).toDouble() * 1024; used += l.simplified().section(' ', 3, 3).toDouble() * 1024; }
    p << qMakePair("Swap", swap > 0 ? sizeText(used) + " of " + sizeText(swap) : "none");
    for (const auto &[name, path] : {std::pair<QString, QString>{"Files, whole system", "/"}, {"Files, home", QDir::homePath()}}) {
        const QStorageInfo s(path);
        if (s.isValid()) p << qMakePair(name, sizeText(double(s.bytesAvailable())) + " free of " + sizeText(double(s.bytesTotal())) + " (" + QString::fromUtf8(s.fileSystemType()) + ")");
    }
    return p;
}
QList<Output> outputs() {
    QList<Output> all;
    for (const QString &l : run("xrandr", {"--query"}).split('\n')) {
        static const QRegularExpression head("^(\\S+) (connected|disconnected)(?: primary)?(?: (\\d+x\\d+)\\+\\d+\\+\\d+)?"), mode("^ {3}(\\d+x\\d+)\\s");
        if (const auto m = head.match(l); m.hasMatch()) all << Output{m.captured(1), m.captured(3), {}, m.captured(2) == "connected"};
        else if (const auto n = mode.match(l); n.hasMatch() && !all.isEmpty() && !all.last().modes.contains(n.captured(1))) all.last().modes << n.captured(1);
    }
    return all;
}
}
