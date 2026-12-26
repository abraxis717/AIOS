// aios-config: the desktop's configuration from a terminal.
#include "config.h"
#include "local.h"
#include <QCoreApplication>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTextStream>
using namespace aios;

static QTextStream out(stdout), err(stderr);
static int usage() {
    err << "usage: aios-config COMMAND\n\n"
           "  validate [NAME | NAME FILE]   check what is configured, or a file before using it\n"
           "  show NAME [KEY]               the values in force\n"
           "  diff [NAME]                   what differs from the defaults\n"
           "  set NAME KEY VALUE            change one value; VALUE is JSON or plain text\n"
           "  unset NAME KEY                back to the default for one value\n"
           "  paths [NAME]                  files, from weakest to strongest\n"
           "  reload                        tell the running desktop to read its files again\n"
           "  backup                        copy your files\n"
           "  backups                       list the copies\n"
           "  restore BACKUP                put a copy back\n"
           "  restore last-known-good NAME  put the last version back that worked\n"
           "  reset NAME                    factory defaults; your file is kept as a backup\n"
           "  preset                        sets of values that belong together\n"
           "  preset SET [off]              use one; off takes back what is still as the set had it\n\n"
           "NAME is desktop, metro or chat. KEY is dotted, for example taskbar.height.\n";
    return 2;
}
static int fail(const QString &e) { err << e << '\n'; return 1; }
static QByteArray json(const QJsonValue &v) {
    if (v.isObject()) return QJsonDocument(v.toObject()).toJson();
    if (v.isArray()) return QJsonDocument(v.toArray()).toJson();
    const QByteArray b = QJsonDocument(QJsonArray{v}).toJson(QJsonDocument::Compact);
    return b.mid(1, b.size() - 2) + '\n';
}
static void differ(const QJsonObject &a, const QJsonObject &b, const QString &where) {
    for (auto it = b.begin(); it != b.end(); ++it) {
        const QString k = where + it.key();
        if (it->isObject() && a[it.key()].isObject()) differ(a[it.key()].toObject(), it->toObject(), k + '.');
        else if (a[it.key()] != it.value())
            out << k << "\n  - " << QString::fromUtf8(json(a[it.key()])).trimmed() << "\n  + " << QString::fromUtf8(json(it.value())).trimmed() << '\n';
    }
}
static int reload() {
    QString answer;
    switch (tellShell("reload", &answer)) {
    case Told::NobodyListens: err << "no desktop is running here; the files apply at its next start\n"; return 3;
    case Told::NoAnswer: return fail("the desktop did not answer");
    case Told::Answered: break;
    }
    (answer == "ok" ? out : err) << answer << '\n';
    return answer == "ok" ? 0 : 1;
}
int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    QStringList a = app.arguments().mid(1);
    if (a.isEmpty()) return usage();
    const QString c = a.takeFirst(), name = a.value(0);
    QString error;
    auto one = [&](int least, int most) { return a.size() >= least && a.size() <= most && (a.isEmpty() || Config::domains().contains(name)); };
    const QStringList chosen = a.isEmpty() ? Config::domains() : QStringList{name};
    if (c == "validate" && one(0, 2)) {
        bool ok = true;
        for (const QString &d : chosen) {
            QStringList p;
            if (a.size() == 2) {
                QJsonObject o;
                if (!QFile::exists(a[1])) p << a[1] + ": no such file";
                else if (!Config::readLayer(d, a[1], &o, &error)) p << error;
                else p = Config::check(d, o);
            } else {
                const auto l = Config::load(d);
                p = l.problems;
                if (!p.isEmpty()) p << QString(l.recovered ? "in force instead: the last working version" : "in force instead: the layers below");
            }
            out << d << ": " << (p.isEmpty() ? "valid" : "not valid") << '\n';
            for (const QString &s : p) out << "  " << s << '\n';
            ok &= p.isEmpty();
        }
        return ok ? 0 : 1;
    }
    if (c == "show" && one(1, 2)) {
        const QJsonObject v = Config::load(name).value;
        const QJsonValue w = a.size() == 2 ? at(v, a[1]) : QJsonValue(v);
        if (w.isUndefined()) return fail("no setting \"" + a[1] + '"');
        out << json(w);
        return 0;
    }
    if (c == "diff" && one(0, 1)) {
        for (const QString &d : chosen) {
            if (a.isEmpty()) out << "# " << d << '\n';
            differ(Config::defaults(d), Config::load(d).value, {});
        }
        return 0;
    }
    if ((c == "set" && one(3, 3)) || (c == "unset" && one(2, 2))) {
        QJsonValue v = QJsonValue::Undefined;
        if (c == "set") {
            const auto d = QJsonDocument::fromJson('[' + a[2].toUtf8() + ']');
            v = d.isArray() && d.array().size() == 1 ? d.array()[0] : QJsonValue(a[2]);
            // Text that happens to look like a number, where text is wanted.
            if (at(Config::defaults(name), a[1]).isString() && !v.isString()) v = a[2];
        }
        return Config::setUser(name, a[1], v, &error) ? 0 : fail(error);
    }
    if (c == "paths" && one(0, 1)) {
        for (const QString &d : chosen) for (auto l : {Config::Defaults, Config::System, Config::User, Config::Session}) {
            const QString p = Config::path(d, l);
            if (!p.isEmpty()) out << QString("%1 %2 %3\n").arg(d, -8).arg(QFile::exists(p) ? "   " : "(-)").arg(p);
        }
        return 0;
    }
    if (c == "reload" && a.isEmpty()) return reload();
    if (c == "backup" && a.isEmpty()) { const QString b = Config::backup(&error); if (b.isEmpty()) return fail(error); out << b << '\n'; return 0; }
    if (c == "backups" && a.isEmpty()) { for (const QString &b : Config::backups()) out << b << '\n'; return 0; }
    if (c == "restore" && a.size() == 1) return Config::restore(name, &error) ? 0 : fail(error);
    if (c == "restore" && a.size() == 2 && name == "last-known-good") return Config::restoreLastGood(a[1], &error) ? 0 : fail(error);
    if (c == "reset" && a.size() == 1) {
        QString kept;
        if (!Config::reset(name, &kept, &error)) return fail(error);
        out << name << " has its factory defaults" << (kept.isEmpty() ? "" : "; your file is kept in " + kept) << '\n';
        return 0;
    }
    if (c == "preset" && a.isEmpty()) { for (const QString &p : Config::presets()) out << p << ": " << Config::describePreset(p) << '\n'; return 0; }
    if (c == "preset" && (a.size() == 1 || (a.size() == 2 && a[1] == "off"))) {
        QString kept; QStringList own;
        if (a.size() == 1 ? !Config::usePreset(name, &kept, &error) : !Config::leavePreset(name, &own, &error)) return fail(error);
        if (!kept.isEmpty()) out << "your files as they were: aios-config restore " << kept << '\n';
        if (!own.isEmpty()) out << "changed since, and left alone: " << own.join(", ") << '\n';
        out << "aios-config reload applies it now; the X server follows with the next session\n";
        return 0;
    }
    return usage();
}
