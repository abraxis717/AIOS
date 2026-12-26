// What a relief must look like, and pictures of widgets to look for it in.
#pragma once
#include "../ui/relief.h"
#include <QCoreApplication>
#include <QHoverEvent>
#include <QImage>
#include <QWidget>
#include <cmath>
using namespace aios;
inline int device(double v, double scale) { return int(std::lround(v * scale)); }
inline QRgb colour(const QColor &c) { return c.rgb(); }
struct Edge { QRgb light, dark; };
inline Edge edge(Relief r, int line) {
    const Theme &t = Theme::current();
    const bool out = r != Relief::Recessed;
    if (line == 0) return out ? Edge{colour(t.light), colour(t.dark)} : Edge{colour(t.dark), colour(t.light)};
    return out ? Edge{colour(t.highlight), colour(t.shadow)} : Edge{colour(t.shadow), colour(t.highlight)};
}
// The border of r is exactly what the relief says: whole lines, equal on all sides.
inline bool bordered(const QImage &i, const QRect &r, Relief relief, int w) {
    for (int line = 0; line < 2; line++) {
        const Edge e = edge(relief, line);
        const QRect o = r.adjusted(line * w, line * w, -line * w, -line * w);
        for (int n = 0; n < w; n++) {
            for (int x = o.left() + w; x <= o.right() - w; x++) if (i.pixel(x, o.top() + n) != e.light || i.pixel(x, o.bottom() - n) != e.dark) return false;
            for (int y = o.top() + w; y <= o.bottom() - w; y++) if (i.pixel(o.left() + n, y) != e.light || i.pixel(o.right() - n, y) != e.dark) return false;
        }
    }
    return true;
}
inline QImage shot(QWidget *w, double scale) {
    QImage i(QSize(device(w->width(), scale), device(w->height(), scale)), QImage::Format_RGB32);
    i.setDevicePixelRatio(scale); i.fill(Theme::current().desktop);
    w->render(&i);
    return i;
}
inline bool gray(const QImage &i) {
    for (int y = 0; y < i.height(); y++) for (int x = 0; x < i.width(); x++) { const QRgb c = i.pixel(x, y); if (qRed(c) != qGreen(c) || qGreen(c) != qBlue(c)) return false; }
    return true;
}
inline void hover(QWidget *w, bool on) {
    // As the window system would tell it.
    w->setAttribute(Qt::WA_UnderMouse, on);
    QHoverEvent h(on ? QEvent::HoverEnter : QEvent::HoverLeave, on ? QPointF(3, 3) : QPointF(-1, -1), QPointF(), on ? QPointF(-1, -1) : QPointF(3, 3));
    QCoreApplication::sendEvent(w, &h);
}
