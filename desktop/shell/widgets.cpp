#include "widgets.h"
#include "../config/config.h"
#include "../ui/calendar.h"
#include "../ui/compute.h"
#include <QDateTime>
#include <QLocale>
using namespace aios;
namespace {
// Lines from the top, as many as there is room for, each no longer than its place.
int lines(QPainter &p, const QRect &r, const WidgetView &v, const QStringList &text) {
    const QFont f = Theme::current().font(false, v.pixels); const QFontMetrics m(f);
    p.setPen(Theme::current().text); p.setFont(f);
    int y = r.top();
    for (const QString &s : text) {
        if (y > r.top() && y + m.height() > r.bottom() + 3) break;
        p.drawText(QRect(r.left(), y, r.width(), m.height()), Qt::AlignLeft | Qt::AlignVCenter, m.elidedText(s, Qt::ElideRight, r.width()));
        y += m.height() + 1;
    }
    return y;
}
// part: 0 to 1; less: not known, and then the bar is empty and says so by its text.
void bar(QPainter &p, const QRect &g, double part) {
    const QRect in = contentRect(g, 1, 1);
    paintRelief(&p, g, Relief::Recessed, 1);
    const int width = int(std::clamp(part, 0.0, 1.0) * in.width() + 0.5), step = std::max(6, in.height() * 3 / 4);
    for (int x = 0; x < width; x += step) paintRelief(&p, QRect(in.left() + x, in.top(), std::min(step - 1, width - x), in.height()), Relief::Raised, 1, Theme::current().shadow);
}
void gauge(QPainter &p, const QRect &r, const WidgetView &v, const QString &value, double part) {
    const int high = std::clamp(r.height() / 3, 8, 24);
    lines(p, r.adjusted(0, 0, 0, -high), v, {value});
    bar(p, QRect(r.left(), r.bottom() - high + 1, r.width(), high), part);
}
QString who(const QJsonObject &i) { return i["name"].toString() + "." + QString::number(i["pid"].toInt()); }
QStringList attached(const WidgetView &v, QString (*say)(const QJsonObject &)) {
    QStringList l;
    for (const auto &i : v.sample.instances) l << who(i) + ": " + say(i);
    return l.isEmpty() ? QStringList{"No runtime attached"} : l;
}
}
const QList<WidgetKind> &widgetKinds() {
    using V = const WidgetView &;
    static const QList<WidgetKind> k{
        {"clock", "Clock", "", 1000, false, [](QPainter &p, const QRect &r, V v) {
            const QDateTime n = QDateTime::currentDateTime();
            const Theme &t = Theme::current();
            QFont f = t.font(true); f.setPixelSize(std::clamp(r.height() / 2, t.pixels, 160));
            const QJsonObject c = Config::load("desktop").value["clock"].toObject();
            const QString time = QLocale().toString(n, c["hours"].toInt() == 12 ? "h:mm AP" : "HH:mm");
            while (QFontMetrics(f).horizontalAdvance(time) > r.width() && f.pixelSize() > t.pixels) f.setPixelSize(f.pixelSize() - 1);
            p.setPen(t.text); p.setFont(f);
            p.drawText(r.adjusted(0, 0, 0, -r.height() / 3), Qt::AlignCenter, time);
            const QFont small = t.font(false, v.pixels); const QFontMetrics m(small); QString day;
            for (const char *form : {"dddd d MMMM", "ddd d MMM", "d MMM"}) if (day = QLocale().toString(n.date(), form); m.horizontalAdvance(day) <= r.width()) break;
            p.setFont(small);
            p.drawText(r.adjusted(0, r.height() * 2 / 3, 0, 0), Qt::AlignCenter, m.elidedText(day, Qt::ElideRight, r.width()));
        }, nullptr, nullptr},
        {"calendar", "Calendar", "", 60000, false, [](QPainter &p, const QRect &r, V v) { paintMonth(p, r, QDate::currentDate().addMonths(v.at), QDate::currentDate(), false, v.pixels); },
         [](V v) { return QLocale().toString(QDate::currentDate().addMonths(v.at), "MMMM yyyy"); }, [](V) { return qMakePair(-1200, 1200); }},
        {"cpu", "Processors", "aios-properties.desktop", 1000, true, [](QPainter &p, const QRect &r, V v) {
            const auto &s = v.sample;
            gauge(p, r, v, s.cpu >= 0 ? QString("%1 % busy").arg(s.cpu * 100, 0, 'f', 0) : "measuring...", s.cpu);
        }, [](V) { return QString("Processors"); }, nullptr},
        {"memory", "Memory", "aios-properties.desktop", 1000, true, [](QPainter &p, const QRect &r, V v) {
            const auto &s = v.sample; const double used = double(s.memoryTotal - s.memoryAvailable);
            gauge(p, r, v, s.valid ? sizeText(used) + " of " + sizeText(double(s.memoryTotal)) : "not measured", s.valid ? used / double(s.memoryTotal) : -1);
        }, [](V) { return QString("Memory"); }, nullptr},
        {"devices", "Computing devices", "aios-properties.desktop", 1000, true, [](QPainter &p, const QRect &r, V v) {
            const auto all = compute(v.sample); const Compute &c = all[std::clamp<qsizetype>(v.at, 0, all.size() - 1)];
            const int high = std::clamp(r.height() / 5, 8, 24);
            const int y = lines(p, r.adjusted(0, 0, 0, -high - 2), v, c.brief);
            bar(p, QRect(r.left(), std::min(y + 1, r.bottom() - high + 1), r.width(), high), c.used);
        }, [](V v) {
            const auto all = compute(v.sample); const auto at = std::clamp<qsizetype>(v.at, 0, all.size() - 1);
            return all.size() > 1 ? QString("%1 of %2: %3").arg(at + 1).arg(all.size()).arg(all[at].name) : all[at].name;
        }, [](V v) { return qMakePair(0, int(compute(v.sample).size()) - 1); }},
        {"entitlement", "Runtime entitlement", "aios-properties.desktop", 1000, true, [](QPainter &p, const QRect &r, V v) {
            lines(p, r, v, attached(v, [](const QJsonObject &i) { return (at(i, "entitlement.permitted").toInt() ? "may run, " : "stopped, ") + at(i, "entitlement.reason").toString("no reason given"); }));
        }, [](V) { return QString("Runtime entitlement"); }, nullptr},
        {"lanes", "Runtime lanes", "aios-properties.desktop", 1000, true, [](QPainter &p, const QRect &r, V v) {
            lines(p, r, v, attached(v, [](const QJsonObject &i) { return QString("%1 of %2 busy").arg(at(i, "lanes.executing").toInt()).arg(at(i, "entitlement.lanes").toInt()); }));
        }, [](V) { return QString("Runtime lanes"); }, nullptr},
        {"service", "Chat service", "aios-chat.desktop", 5000, false, [](QPainter &p, const QRect &r, V v) { lines(p, r, v, {v.service}); }, [](V) { return QString("Chat service"); }, nullptr},
    };
    return k;
}
const WidgetKind *widgetKind(const QString &name) {
    for (const auto &k : widgetKinds()) if (name == k.name) return &k;
    return nullptr;
}
QSize usualSize(const WidgetKind &k) { return !qstrcmp(k.name, "calendar") || !qstrcmp(k.name, "devices") ? QSize(2, 2) : QSize(2, 1); }
