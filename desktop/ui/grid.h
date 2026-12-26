// The square grid that Metro and the icons on the desktop are laid out in. It alone says
// how large something is: c columns and r rows of it are
//     c * side + (c - 1) * gap    by    r * side + (r - 1) * gap
// so 2 by 1 is exactly two squares and the gutter between them. What is inside has no say.
#pragma once
#include <QList>
#include <QPoint>
#include <QRect>
#include <QSet>
#include <QSize>
#include <algorithm>
#include <cmath>
#include <optional>

namespace aios {
struct Squares {
    int side = 96, gap = 8;
    int step = 1;                            // positions that are multiples of it lie on whole device pixels

    int span(int n) const { return n * side + (n - 1) * gap; }
    int pitch() const { return side + gap; }
    int fit(int pixels) const { return std::max(0, (pixels + gap) / pitch()); }          // whole squares
    QSize size(const QSize &cells) const { return {span(cells.width()), span(cells.height())}; }
    QRect at(const QRect &cells) const { return {QPoint(cells.x() * pitch(), cells.y() * pitch()), size(cells.size())}; }
    int align(int v) const { return v >= 0 ? v / step * step : -((-v + step - 1) / step * step); }

    // Side and gutter as near as possible to those wanted, and so that both are a whole
    // number of device pixels. Then equal spans are equal on the screen too, wherever they
    // are. At a scale like 1.1 that is not possible with small steps; edges are rounded one
    // by one there, from where they belong, so an error is below one pixel and never adds up.
    static Squares crisp(double side, double gap, double scale) {
        Squares s;
        for (int q = 1; q <= 8; q++) if (std::abs(q * scale - std::round(q * scale)) < 1e-6) { s.step = q; break; }
        auto near = [&](double v) { return std::max(s.step, int(std::lround(v / s.step)) * s.step); };
        s.side = near(side); s.gap = near(gap);
        return s;
    }
};
// Cells for each tile, none on another: those with a place of their own get it, the others
// follow in order, each at the first free one. A place that is taken, or not on a page of
// so few columns, is no place; a tile that is wider than the page is made as wide as it.
struct Wish { QSize cells; std::optional<QPoint> at; };
inline QList<QRect> placed(const QList<Wish> &wishes, int columns, int *rows = nullptr) {
    columns = std::max(1, columns);
    QSet<QPoint> used; QList<QRect> r(wishes.size()); int last = 0;
    auto take = [&](qsizetype i, const QPoint &p) {
        const QSize c(std::clamp(wishes[i].cells.width(), 1, columns), std::max(1, wishes[i].cells.height()));
        if (p.x() < 0 || p.y() < 0 || p.x() + c.width() > columns) return false;
        for (int y = 0; y < c.height(); y++) for (int x = 0; x < c.width(); x++) if (used.contains(p + QPoint(x, y))) return false;
        for (int y = 0; y < c.height(); y++) for (int x = 0; x < c.width(); x++) used.insert(p + QPoint(x, y));
        r[i] = QRect(p, c); last = std::max(last, p.y() + c.height());
        return true;
    };
    for (qsizetype i = 0; i < wishes.size(); i++) if (wishes[i].at) take(i, *wishes[i].at);
    for (qsizetype i = 0; i < wishes.size(); i++) if (r[i].isNull()) for (int n = 0; !take(i, {n % columns, n / columns}); n++) {}
    if (rows) *rows = last;
    return r;
}
}
