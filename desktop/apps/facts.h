// What the operating system says about this computer. Reads only.
#pragma once
#include <QList>
#include <QPair>
#include <QString>
#include <QStringList>
namespace facts {
using Pairs = QList<QPair<QString, QString>>;
struct Device { QString kind, name, detail; };
QString read(const QString &file);           // first 64 KiB, trimmed; "" if unreadable
Pairs general();
QList<Device> devices();
Pairs resources();                           // what is not in the shared telemetry
struct Output { QString name, size; QStringList modes; bool connected = false; };
QList<Output> outputs();                     // from xrandr
QString run(const QString &program, const QStringList &, bool *ok = nullptr);   // at most 5 s
}
