#include "widgets.h"
#include "../config/config.h"
#include "../ui/calendar.h"
#include <QDateTime>
#include <QLocale>
using namespace aios;
namespace {
void lines(QPainter &p, const QRect &r, const QString &title, const QStringList &rest) {
    const Theme &t = Theme::current();
    const QFontMetrics m(t.font());
    p.setPen(t.text);
    p.setFont(t.font(true));
    p.drawText(QRect(r.left(), r.top(), r.width(), m.height()), Qt::AlignLeft | Qt::AlignVCenter, QFontMetrics(t.font(true)).elidedText(title, Qt::ElideRight, r.width()));
    p.setFont(t.font());
    int y = r.top() + m.height() + 2;
    for (const QString &s : rest) {
        if (y + m.height() > r.bottom() + 2) break;
        p.drawText(QRect(r.left(), y, r.width(), m.height()), Qt::AlignLeft | Qt::AlignVCenter, m.elidedText(s, Qt::ElideRight, r.width()));
        y += m.height() + 1;
    }
}
void gauge(QPainter &p, const QRect &r, const QString &title, const QString &value, double part) {
    lines(p, r, title, {value});
    const QRect g(r.left(), r.bottom() - 9, r.width(), 10), in = contentRect(g, 1, 1);
    paintRelief(&p, g, Relief::Recessed, 1);
    const int width = int(std::clamp(part, 0.0, 1.0) * in.width() + 0.5);
    for (int x = 0; x < width; x += 6) paintRelief(&p, QRect(in.left() + x, in.top(), std::min(5, width - x), in.height()), Relief::Raised, 1, Theme::current().shadow);
}
QString who(const QJsonObject &i) { return i["name"].toString() + "." + QString::number(i["pid"].toInt()); }
}
const QList<WidgetKind> &widgetKinds() {
    using S = const Telemetry::Sample &;
    static const QList<WidgetKind> k{
        {"clock", "Clock", "", 1000, false, [](QPainter &p, const QRect &r, S, const QString &) {
            const QDateTime n = QDateTime::currentDateTime();
            const Theme &t = Theme::current();
            QFont f = t.font(true); f.setPixelSize(std::clamp(r.height() / 2, t.pixels, 40));
            const QJsonObject c = Config::load("desktop").value["clock"].toObject();
            const QString time = QLocale().toString(n, c["hours"].toInt() == 12 ? "h:mm AP" : "HH:mm");
            while (QFontMetrics(f).horizontalAdvance(time) > r.width() && f.pixelSize() > t.pixels) f.setPixelSize(f.pixelSize() - 1);
            p.setPen(t.text); p.setFont(f);
            p.drawText(r.adjusted(0, 0, 0, -r.height() / 3), Qt::AlignCenter, time);
            p.setFont(t.font());
            p.drawText(r.adjusted(0, r.height() * 2 / 3, 0, 0), Qt::AlignCenter, QFontMetrics(t.font()).elidedText(QLocale().toString(n.date(), "dddd d MMMM"), Qt::ElideRight, r.width()));
        }},
        {"calendar", "Calendar", "", 60000, false, [](QPainter &p, const QRect &r, S, const QString &) { paintMonth(p, r, QDate::currentDate(), QDate::currentDate(), true); }},
        {"cpu", "Processors", "aios-properties.desktop", 1000, true, [](QPainter &p, const QRect &r, S s, const QString &) {
            gauge(p, r, "Processors", s.valid ? QString("%1 % busy").arg(s.cpu * 100, 0, 'f', 0) : "not measured", s.cpu);
        }},
        {"memory", "Memory", "aios-properties.desktop", 1000, true, [](QPainter &p, const QRect &r, S s, const QString &) {
            const double used = double(s.memoryTotal - s.memoryAvailable);
            gauge(p, r, "Memory", s.valid ? sizeText(used) + " of " + sizeText(double(s.memoryTotal)) : "not measured", s.valid ? used / double(s.memoryTotal) : 0);
        }},
        {"entitlement", "Runtime entitlement", "aios-properties.desktop", 1000, true, [](QPainter &p, const QRect &r, S s, const QString &) {
            QStringList l;
            for (const auto &i : s.instances) l << who(i) + ": " + (at(i, "entitlement.permitted").toInt() ? "may run, " : "stopped, ") + at(i, "entitlement.reason").toString("no reason given");
            lines(p, r, "Runtime entitlement", l.isEmpty() ? QStringList{"No runtime attached"} : l);
        }},
        {"lanes", "Runtime lanes", "aios-properties.desktop", 1000, true, [](QPainter &p, const QRect &r, S s, const QString &) {
            QStringList l;
            for (const auto &i : s.instances) l << QString("%1: %2 of %3 busy").arg(who(i)).arg(at(i, "lanes.executing").toInt()).arg(at(i, "entitlement.lanes").toInt());
            lines(p, r, "Runtime lanes", l.isEmpty() ? QStringList{"No runtime attached"} : l);
        }},
        {"service", "Chat service", "aios-chat.desktop", 5000, false, [](QPainter &p, const QRect &r, S, const QString &service) { lines(p, r, "Chat service", {service}); }},
    };
    return k;
}
const WidgetKind *widgetKind(const QString &name) {
    for (const auto &k : widgetKinds()) if (name == k.name) return &k;
    return nullptr;
}
