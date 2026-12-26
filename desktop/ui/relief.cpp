#include "relief.h"
#include "../config/config.h"
#include <QGuiApplication>
#include <QScreen>
#include <cmath>

namespace aios {
Theme Theme::from(const QJsonObject &c) {
    Theme t;
    auto color = [&](const char *name) { return QColor(at(c, QString("theme.palette.") + name).toString()); };
    t.desktop = color("desktop_background"); t.surface = color("surface"); t.light = color("surface_light");
    t.highlight = color("surface_highlight"); t.shadow = color("surface_shadow"); t.dark = color("surface_dark");
    t.text = color("text"); t.field = color("field");
    t.family = at(c, "theme.font.family").toString(); t.monospace = at(c, "theme.font.monospace").toString();
    t.pixels = at(c, "theme.font.pixels").toInt(); t.scale = at(c, "theme.scale").toDouble();
    return t;
}
Theme &Theme::current() {
    static Theme t = from(Config::load("desktop").value);
    return t;
}
QPalette Theme::palette() const {
    QPalette p(surface, surface);
    for (auto r : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText, QPalette::ToolTipText}) p.setColor(r, text);
    p.setColor(QPalette::Window, surface); p.setColor(QPalette::Button, surface); p.setColor(QPalette::Base, field);
    p.setColor(QPalette::AlternateBase, highlight); p.setColor(QPalette::ToolTipBase, highlight);
    p.setColor(QPalette::Light, light); p.setColor(QPalette::Midlight, highlight); p.setColor(QPalette::Mid, shadow);
    p.setColor(QPalette::Dark, shadow); p.setColor(QPalette::Shadow, dark); p.setColor(QPalette::BrightText, light);
    p.setColor(QPalette::Highlight, dark); p.setColor(QPalette::HighlightedText, light); p.setColor(QPalette::Accent, dark);
    p.setColor(QPalette::Link, text); p.setColor(QPalette::LinkVisited, dark); p.setColor(QPalette::PlaceholderText, shadow);
    for (auto r : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText}) p.setColor(QPalette::Disabled, r, shadow);
    p.setColor(QPalette::Disabled, QPalette::Base, surface); p.setColor(QPalette::Disabled, QPalette::Highlight, shadow);
    return p;
}
static QFont make(const QString &family, int pixels, bool bold) {
    QFont f(family);
    f.setPixelSize(pixels); f.setBold(bold);
    // Small type on a grid is sharpest without. On 16 bit displays Qt puts such letters in
    // the wrong place (seen with 6.12), so there they are smooth.
    const QScreen *screen = QGuiApplication::primaryScreen();
    f.setStyleStrategy(screen && screen->depth() < 24 ? QFont::PreferAntialias : QFont::NoAntialias);
    f.setHintingPreference(QFont::PreferFullHinting);
    return f;
}
QFont Theme::font(bool bold, int size) const { return make(family, size ? size : pixels, bold); }
QFont Theme::fixedFont() const { return make(monospace, pixels + 1, false); }

QRect devicePixels(const QPainter &p, const QRectF &r) {
    const QRectF d = p.deviceTransform().mapRect(r);
    const int x = std::lround(d.left()), y = std::lround(d.top());
    return QRect(x, y, std::lround(d.right()) - x, std::lround(d.bottom()) - y);
}
namespace {
// Until it goes out of scope the painter's unit is one device pixel.
struct Pixels {
    QPainter *p; QTransform before;
    explicit Pixels(QPainter *painter) : p(painter), before(painter->worldTransform()) {
        p->setWorldTransform(p->deviceTransform().inverted() * before);
    }
    ~Pixels() { p->setWorldTransform(before); }
};
int lineWidth(const QPainter &p) { return std::max(1, int(std::floor(p.deviceTransform().m22() + 0.001))); }
void frame(QPainter *p, const QRect &r, int w, const QColor &topLeft, const QColor &bottomRight) {
    if (r.width() < 2 * w || r.height() < 2 * w) return;
    p->fillRect(r.x(), r.y(), r.width() - w, w, topLeft);
    p->fillRect(r.x(), r.y() + w, w, r.height() - 2 * w, topLeft);
    p->fillRect(r.x(), r.y() + r.height() - w, r.width(), w, bottomRight);
    p->fillRect(r.x() + r.width() - w, r.y(), w, r.height() - w, bottomRight);
}
}
void paintReliefPixels(QPainter *p, const QRect &r, Relief relief, int lines, int w, const QColor &fill, const Theme &t) {
    if (fill.isValid()) p->fillRect(r, relief == Relief::Hovered ? t.highlight : fill);
    if (relief == Relief::Flat || lines < 1) return;
    const QRect inner = r.adjusted(w, w, -w, -w);
    const bool out = relief != Relief::Recessed;
    if (lines == 1) return frame(p, r, w, out ? t.light : t.shadow, out ? t.shadow : t.light);
    frame(p, r, w, out ? t.light : t.dark, out ? t.dark : t.light);
    frame(p, inner, w, out ? t.highlight : t.shadow, out ? t.shadow : t.highlight);
}
void paintRelief(QPainter *p, const QRect &r, Relief relief, int lines, QColor fill) {
    const QRect d = devicePixels(*p, r); const int w = lineWidth(*p);
    Pixels unit(p);
    paintReliefPixels(p, d, relief, lines, w, fill, Theme::current());
}
void paintFocus(QPainter *p, const QRect &r) {
    const QRect d = devicePixels(*p, r); const int w = lineWidth(*p);
    Pixels unit(p);
    const QColor c = Theme::current().text;
    for (int x = 0; x < d.width(); x += 2 * w) {
        p->fillRect(d.x() + x, d.y(), w, w, c);
        p->fillRect(d.x() + x, d.y() + d.height() - w, w, w, c);
    }
    for (int y = 0; y < d.height(); y += 2 * w) {
        p->fillRect(d.x(), d.y() + y, w, w, c);
        p->fillRect(d.x() + d.width() - w, d.y() + y, w, w, c);
    }
}
void paintGlyphPixels(QPainter *p, const QRect &r, Glyph g, int w, const QColor &c) {
    auto box = [&](int x, int y, int width, int height) { p->fillRect(x, y, width, height, c); };
    const int cx = r.x() + r.width() / 2, cy = r.y() + r.height() / 2;
    // A square of 2*n+1 units around the middle, as large as fits.
    const int n = std::clamp((std::min(r.width(), r.height()) / w - 1) / 2, 1, 4);
    const int x0 = cx - n * w - w / 2, y0 = cy - n * w - w / 2, side = (2 * n + 1) * w;
    switch (g) {
    case Glyph::Up: case Glyph::Down: case Glyph::Left: case Glyph::Right: {
        const int k = std::min(n, 3);
        for (int i = 0; i <= k; i++) {
            const int length = (2 * i + 1) * w, across = -i * w - w / 2, along = (g == Glyph::Up || g == Glyph::Left ? i - k / 2 - 1 : k / 2 - i) * w;
            if (g == Glyph::Up || g == Glyph::Down) box(cx + across, cy + along, length, w); else box(cx + along, cy + across, w, length);
        }
        break;
    }
    case Glyph::Check:
        for (int i = 0; i < 2 * n; i++) box(x0 + (i + 1) * w, cy + (i < n - 1 ? i - n + 2 : n - i) * w, w, 3 * w);
        break;
    case Glyph::Dot: box(cx - 2 * w, cy - w, 4 * w, 2 * w); box(cx - w, cy - 2 * w, 2 * w, 4 * w); break;
    case Glyph::Minimize: box(x0, y0 + side - 2 * w, side - 2 * w, 2 * w); break;
    case Glyph::Maximize:
        box(x0, y0, side, 2 * w); box(x0, y0, w, side); box(x0 + side - w, y0, w, side); box(x0, y0 + side - w, side, w);
        break;
    case Glyph::Restore: {
        const int s = side - 3 * w;
        for (int i = 0; i < 2; i++) {
            const int x = i ? x0 : x0 + 3 * w, y = i ? y0 + 3 * w : y0;
            if (i) p->fillRect(x, y, s, s, Theme::current().surface);
            box(x, y, s, 2 * w); box(x, y, w, s); box(x + s - w, y, w, s); box(x, y + s - w, s, w);
        }
        break;
    }
    case Glyph::Close:
        for (int i = 0; i < 2 * n; i++) { box(x0 + i * w, y0 + i * w, 2 * w, w); box(x0 + (2 * n - 1 - i) * w, y0 + i * w, 2 * w, w); }
        break;
    case Glyph::Help: {
        static const char *const rows[] = {" ##### ", "##   ##", "     ##", "   ### ", "   ##  ", "       ", "   ##  ", "   ##  "};
        for (int y = 0; y < 8; y++) for (int x = 0; x < 7; x++) if (rows[y][x] == '#') box(cx + (x - 4) * w, cy + (y - 4) * w, w, w);
        break;
    }
    }
}
void paintGlyph(QPainter *p, const QRect &r, Glyph g, const QColor &c) {
    const QRect d = devicePixels(*p, r); const int w = lineWidth(*p);
    Pixels unit(p);
    paintGlyphPixels(p, d, g, w, c);
}
}
