// The one visual language of the desktop: rectangular surfaces with a lit upper
// left and a shaded lower right edge. Everything that has a border is painted by
// paintRelief(), and everything that is laid out inside a border uses contentRect().
//
// A border consists of one or two lines. In layouts each line takes one logical
// pixel; painted it is floor(device pixel ratio) device pixels wide, so it is
// always whole pixels, never wider than its place, and equal on all sides.
#pragma once
#include <QColor>
#include <QFont>
#include <QJsonObject>
#include <QPainter>
#include <QPalette>

namespace aios {

struct Theme {
    QColor desktop, surface, light, highlight, shadow, dark, text, field;
    QString family, monospace;
    int pixels = 11;
    double scale = 1;
    static Theme from(const QJsonObject &desktopConfig);
    static Theme &current();                 // from the configuration in force; may be assigned
    QPalette palette() const;
    QFont font(bool bold = false, int size = 0) const;     // size: pixels; 0: the configured ones
    QFont fixedFont() const;
};

enum class Relief {
    Flat,        // no edge visible, its place is kept
    Raised,
    Hovered,     // raised, and lighter
    Recessed,    // raised with light and shade exchanged
    Pressed = Recessed
};
constexpr int ReliefLines = 2;               // the normal border; 1 is the thin one

inline QRect contentRect(const QRect &r, int lines = ReliefLines, int padding = 0) {
    const int m = lines + padding;
    return r.adjusted(m, m, -m, -m);
}
// Edges on whole device pixels, whatever the painter's scale and offset.
QRect devicePixels(const QPainter &, const QRectF &);
// fill: what is inside the border. Invalid: nothing is filled.
void paintRelief(QPainter *, const QRect &, Relief, int lines = ReliefLines, QColor fill = Theme::current().surface);
// The keyboard focus: a dotted line, visible on any relief and whether hovered or not.
void paintFocus(QPainter *, const QRect &);
enum class Glyph { Up, Down, Left, Right, Check, Dot, Minimize, Maximize, Restore, Close, Help };
void paintGlyph(QPainter *, const QRect &, Glyph, const QColor &);

// The same in plain device pixels, for images. line: width of one line.
void paintReliefPixels(QPainter *, const QRect &, Relief, int lines, int line, const QColor &fill, const Theme &);
void paintGlyphPixels(QPainter *, const QRect &, Glyph, int line, const QColor &);
}
