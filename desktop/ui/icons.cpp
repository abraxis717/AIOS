#include "icons.h"
#include "cube.h"
#include <QDir>
#include <QFile>
#include <QHash>
#include <QIconEngine>
#include <cmath>

namespace aios {
namespace {
struct Canvas {                              // a grid of 16 by 16, whatever the size
    QPainter *p; QRect r; const Theme &t; int w;
    int m(double v) const { return int(std::lround(v * r.width() / 16)); }
    QRect box(double x0, double y0, double x1, double y1) const { return QRect(r.x() + m(x0), r.y() + m(y0), m(x1) - m(x0), m(y1) - m(y0)); }
    void raised(double x0, double y0, double x1, double y1, const QColor &c) { edge(x0, y0, x1, y1); paintReliefPixels(p, inside(box(x0, y0, x1, y1)), Relief::Raised, 1, w, c, t); }
    void raised(double x0, double y0, double x1, double y1) { raised(x0, y0, x1, y1, t.surface); }
    void recessed(double x0, double y0, double x1, double y1, const QColor &c) { paintReliefPixels(p, box(x0, y0, x1, y1), Relief::Recessed, 1, w, c, t); }
    void fill(double x0, double y0, double x1, double y1, const QColor &c) { p->fillRect(box(x0, y0, x1, y1), c); }
    void edge(double x0, double y0, double x1, double y1) { fill(x0, y0, x1, y1, t.dark); }   // legible on any background
    QRect inside(const QRect &b) const { const int e = std::max(1, w / 2); return b.adjusted(e, e, -e, -e); }
};
void monitor(Canvas &c, double x, double y, double s) {
    c.raised(x, y, x + 14 * s, y + 11 * s);
    c.recessed(x + 2 * s, y + 2 * s, x + 12 * s, y + 9 * s, c.t.desktop);
    c.fill(x + 5 * s, y + 11 * s, x + 9 * s, y + 12 * s, c.t.dark);
    c.raised(x + 2 * s, y + 12 * s, x + 12 * s, y + 14 * s);
}
void window(Canvas &c, double x0, double y0, double x1, double y1) {
    c.raised(x0, y0, x1, y1);
    c.fill(x0 + 1.5, y0 + 1.5, x1 - 1.5, y0 + 3.5, c.t.shadow);
    c.fill(x1 - 3.5, y0 + 1.5, x1 - 1.5, y0 + 3.5, c.t.dark);
    c.recessed(x0 + 1.5, y0 + 4.5, x1 - 1.5, y1 - 1.5, c.t.field);
}
using Draw = void (*)(Canvas &);
const QMap<QString, Draw> &all() {
    static const QMap<QString, Draw> icons{
        {"aios-computer", [](Canvas &c) { monitor(c, 1, 1, 1); }},
        {"aios-network", [](Canvas &c) { c.fill(4, 8, 5, 14, c.t.dark); c.fill(4, 13, 11, 14, c.t.dark); monitor(c, 1, 0, .55); monitor(c, 7.5, 7, .55); }},
        {"aios-folder", [](Canvas &c) { c.raised(1, 2, 8, 6); c.raised(1, 4, 15, 14); c.fill(3, 7, 13, 8, c.t.highlight); }},
        {"aios-file", [](Canvas &c) { c.raised(3, 1, 13, 15, c.t.field); for (int y = 4; y < 13; y += 2) c.fill(5, y, y == 12 ? 9 : 11, y + 1, c.t.shadow); }},
        {"aios-terminal", [](Canvas &c) { c.raised(1, 1, 15, 14); c.recessed(2.5, 2.5, 13.5, 12.5, c.t.text); c.fill(4, 5, 5, 6, c.t.light); c.fill(5, 6, 6, 7, c.t.light); c.fill(4, 7, 5, 8, c.t.light); c.fill(7, 9, 11, 10, c.t.light); }},
        {"aios-settings", [](Canvas &c) { c.raised(1, 1, 15, 15); const double at[] = {9, 4, 7}; for (int i = 0; i < 3; i++) { const double y = 3.5 + i * 4; c.fill(3, y, 13, y + 1, c.t.dark); c.raised(at[i], y - 1.5, at[i] + 3, y + 2.5); } }},
        {"aios-chat", [](Canvas &c) { c.raised(1, 1, 12, 8); c.fill(3, 8, 5, 9, c.t.dark); c.fill(3, 9, 4, 10, c.t.dark); c.fill(3, 3, 10, 4, c.t.dark); c.fill(3, 5, 8, 6, c.t.dark); c.raised(5, 8, 15, 14, c.t.highlight); c.fill(11, 14, 13, 15, c.t.dark); c.fill(12, 15, 13, 16, c.t.dark); c.fill(7, 10.5, 13, 11.5, c.t.dark); }},
        {"aios-metro", [](Canvas &c) { c.raised(1, 1, 9, 8); c.raised(10, 1, 15, 8, c.t.desktop); c.raised(1, 9, 6, 15, c.t.shadow); c.raised(7, 9, 15, 15); }},
        {"aios-applications", [](Canvas &c) { window(c, 1, 1, 12, 10); window(c, 4, 5, 15, 15); }},
        {"aios-application", [](Canvas &c) { window(c, 1, 2, 15, 14); }},
        {"aios-tools", [](Canvas &c) { c.raised(1, 5, 15, 14); c.raised(5, 2, 11, 5); c.fill(1.5, 8.5, 14.5, 9.5, c.t.dark); c.raised(6.5, 7, 9.5, 11, c.t.highlight); }},
        {"aios-search", [](Canvas &c) { c.raised(1, 1, 11, 11); c.recessed(3, 3, 9, 9, c.t.field); for (int i = 0; i < 4; i++) c.fill(10 + i, 10 + i, 12 + i, 12 + i, c.t.dark); }},
        {"aios-session", [](Canvas &c) { c.raised(1, 1, 15, 15); c.recessed(4, 4, 12, 12, c.t.surface); c.fill(7, 2.5, 9, 8, c.t.dark); }},
        {"aios-help", [](Canvas &c) { c.raised(1, 1, 15, 15, c.t.field); paintGlyphPixels(c.p, c.box(1, 1, 15, 15), Glyph::Help, std::max(1, c.r.width() / 16), c.t.text); }},
        {"aios-sound", [](Canvas &c) { c.raised(1, 5, 5, 11); c.raised(4, 3, 8, 13); c.fill(10, 6, 11, 10, c.t.dark); c.fill(12, 4, 13, 12, c.t.dark); }},
        {"aios-properties", [](Canvas &c) { monitor(c, 1, 0, .85); c.raised(8, 6, 15, 15, c.t.field); c.fill(9.5, 8, 13.5, 9, c.t.dark); c.fill(9.5, 10, 13.5, 11, c.t.dark); c.fill(9.5, 12, 12, 13, c.t.dark); }},
    };
    return icons;
}
class Engine : public QIconEngine {
public:
    explicit Engine(QString n) : name(std::move(n)) {}
    QIconEngine *clone() const override { return new Engine(name); }
    QString key() const override { return "aios"; }
    bool isNull() override { return false; }
    void paint(QPainter *p, const QRect &r, QIcon::Mode mode, QIcon::State) override {
        const QRect d = devicePixels(*p, r);
        const QTransform before = p->worldTransform();
        p->setWorldTransform(p->deviceTransform().inverted() * before);
        if (mode == QIcon::Disabled) p->setOpacity(0.45);
        paintIcon(p, d, name, Theme::current());
        p->setOpacity(1);
        p->setWorldTransform(before);
    }
    QPixmap pixmap(const QSize &s, QIcon::Mode m, QIcon::State st) override {
        QPixmap x(s); x.fill(Qt::transparent);
        QPainter p(&x); paint(&p, QRect(QPoint(), s), m, st);
        return x;
    }
private:
    QString name;
};
}
QStringList iconNames() { return all().keys(); }
bool paintIcon(QPainter *p, const QRect &r, const QString &name, const Theme &t) {
    const auto i = all().find(name);
    if (i == all().end()) return false;
    const int side = std::min(r.width(), r.height());
    Canvas c{p, QRect(r.x() + (r.width() - side) / 2, r.y() + (r.height() - side) / 2, side, side), t, std::max(1, side / 24)};
    (*i)(c);
    return true;
}
QImage startLogo(int size) {
    using namespace cube;
    static constexpr struct { int side; const char *const *rows; } drawn[] = {{40, of40}, {32, of32}, {24, of24}, {16, of16}};
    // The most detailed drawing that fills four fifths of the place in whole steps; or the one that fills most.
    int side = 0, times = 0; const char *const *rows = nullptr;
    for (const auto &d : drawn) {
        const int n = size / d.side;
        if (n * d.side > side * times) { side = d.side; times = n; rows = d.rows; }
        if (5 * side * times >= 4 * size) break;
    }
    QImage i(size, size, QImage::Format_ARGB32); i.fill(Qt::transparent);
    const int margin = (size - side * times) / 2;
    for (int y = 0; y < side * times; y++) for (int x = 0; x < side * times; x++)
        for (const auto &k : keys) if (k.letter == rows[y / times][x / times]) i.setPixel(margin + x, margin + y, 0xFF000000 | k.color);
    return i;
}
QIcon icon(const QString &name) {
    // Names that common programs use for what we have an icon of our own for.
    static const QHash<QString, QString> same{
        {"utilities-terminal", "aios-terminal"}, {"xterm-color_48x48", "aios-terminal"}, {"system-file-manager", "aios-folder"},
        {"pcmanfm-qt", "aios-folder"}, {"multimedia-volume-control", "aios-sound"}, {"accessories-text-editor", "aios-file"}, {"featherpad", "aios-file"}};
    if (all().contains(name)) return QIcon(new Engine(name));
    if (same.contains(name)) return QIcon(new Engine(same[name]));
    QIcon i;
    if (name.startsWith('/')) { if (QFile::exists(name)) i = QIcon(name); }
    else if (!name.isEmpty()) i = QIcon::fromTheme(name);
    return i.isNull() || i.availableSizes().isEmpty() ? QIcon(new Engine("aios-application")) : i;
}
QIcon crispIcon(const QImage &i, int size) {
    if (i.isNull()) return {};
    const bool ours = i.convertToFormat(QImage::Format_ARGB32) == startLogo(i.width());     // it has drawings for small sizes
    QIcon r;
    for (const qreal scale : {1.0, 1.25, 1.5, 2.0, 3.0, 4.0}) {
        const int side = int(std::lround(size * scale));
        r.addPixmap(QPixmap::fromImage(ours ? startLogo(side) : i.scaled(side, side, Qt::KeepAspectRatio, Qt::FastTransformation)));
    }
    return r;
}
QIcon markIcon(const QString &name, int size) {
    const QString home = qEnvironmentVariable("XDG_DATA_HOME", QDir::homePath() + "/.local/share");
    QString file = name.startsWith('/') ? name : QString();
    if (file.isEmpty() && !name.isEmpty()) for (const QString &d : {home + "/aios/", qEnvironmentVariable("AIOS_DATA_DIR", "/usr/share/aios") + "/desktop/"})
        if (QFile::exists(d + name)) { file = d + name; break; }
    const QImage i(file);
    return crispIcon(i.isNull() ? startLogo(40) : i, size);
}
}
