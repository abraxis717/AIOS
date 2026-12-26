// What computes here, in words: this computer, and the devices that runtimes of the person
// have registered. All of it comes from the shared measurements. Nothing here loads a
// driver, and what nobody has measured is said to be unknown, never zero.
#pragma once
#include "telemetry.h"
#include <QPair>
#include <QStringList>
namespace aios {
struct Compute {
    QString name;
    QStringList brief;                       // the most important first
    QList<QPair<QString, QString>> all;
    double used = -1;                        // share of its memory; -1: not known
};
struct Processors { int logical = 0, cores = 0, packages = 0, nodes = 0; QString model; };     // 0: not known
const Processors &processors();              // read once
QList<Compute> compute(const Telemetry::Sample &);     // this computer is always the first
}
