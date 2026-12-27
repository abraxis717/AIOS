// What computes here, in words: this computer, and the devices that runtimes of the person
// have registered. All of it comes from the shared measurements. Nothing here loads a
// driver, and what nobody has measured is said to be unknown, never zero.
#pragma once
#include "telemetry.h"
#include <QPair>
#include <QStringList>
namespace aios {
struct Compute {
    QString name, of;                        // of: the runtime that registered it
    QStringList brief;                       // the most important first
    QList<QPair<QString, QString>> all;      // physical, estimated, granted, allocated and registered are told apart
    double used = -1;                        // share of its memory; -1: not known
};
struct Processors {                          // 0: not known
    int logical = 0, cores = 0, packages = 0, nodes = 0;
    double usable = 0;                       // by this person: what affinity and control groups leave
    QString model;
};
const Processors &processors();              // read once
QList<Compute> compute(const Telemetry::Sample &);     // this computer is always the first
// The programs that one runtime supervises, one row each after a summary. Empty: it has none.
QList<QPair<QString, QString>> supervised(const QJsonObject &instance);
}
