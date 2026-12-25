// The widgets that Metro can show. Bounded: a fixed list, each with a shortest
// interval; they paint from the shared measurements and own nothing.
#pragma once
#include "../ui/relief.h"
#include "../ui/telemetry.h"
struct WidgetKind {
    const char *name, *title, *opens;        // opens: a desktop entry, or ""
    int shortest;                            // ms between updates
    bool telemetry;
    void (*paint)(QPainter &, const QRect &, const aios::Telemetry::Sample &, const QString &service);
};
const QList<WidgetKind> &widgetKinds();
const WidgetKind *widgetKind(const QString &name);
