// The widgets that Metro can show. Bounded: a fixed list, each with a shortest
// interval; they paint from the shared measurements and own nothing.
#pragma once
#include "../ui/relief.h"
#include "../ui/telemetry.h"
#include <QDateTime>
// What a tile gives its widget to paint from.
struct WidgetView {
    const aios::Telemetry::Sample &sample;
    QString service;
    int at = 0;                              // the sheet of it, 0 when Metro opens
    int pixels = 0;                          // size of the letters, by that of the tile
    QDateTime now;
};
struct WidgetKind {
    const char *name, *title, *opens;        // opens: a desktop entry, or ""
    int shortest;                            // ms between updates
    bool telemetry;
    void (*paint)(QPainter &, const QRect &, const WidgetView &);
    QString (*heading)(const WidgetView &);  // in the title bar; null: a widget without one
    QPair<int, int> (*sheets)(const WidgetView &);     // first and last to go through; null: only one
};
const QList<WidgetKind> &widgetKinds();
const WidgetKind *widgetKind(const QString &name);
QSize usualSize(const WidgetKind &);         // in squares
