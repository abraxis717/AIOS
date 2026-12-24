// aios-theme fvwm DIRECTORY: writes the window manager's configuration and the
// images of its title bars, painted by the same functions as everything else.
// aios-theme icons DIRECTORY: writes the desktop's icons as an icon theme directory.
// aios-theme logo FILE SIZE: writes the Start button's logo.
#include "../config/config.h"
#include "icons.h"
#include <QGuiApplication>
#include <QDir>
#include <QImage>
#include <QTextStream>
#include <cmath>
using namespace aios;

static QColor between(const QColor &a, const QColor &b) { return QColor((a.red() + b.red()) / 2, (a.green() + b.green()) / 2, (a.blue() + b.blue()) / 2); }
static int icons(const QString &dir) {
    const Theme t = Theme::from(Config::defaults("desktop"));
    for (const int size : {16, 24, 32, 48, 64, 128}) for (const QString &name : iconNames()) {
        QImage i(size, size, QImage::Format_ARGB32); i.fill(Qt::transparent);
        QPainter p(&i); paintIcon(&p, i.rect(), name, t); p.end();
        const QString where = QString("%1/%2x%2/apps").arg(dir).arg(size);
        if (!QDir().mkpath(where) || !i.save(where + '/' + name + ".png")) return 1;
    }
    return 0;
}
int main(int argc, char **argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");     // images only; also works without a display
    QGuiApplication app(argc, argv);
    const QStringList a = app.arguments();
    QTextStream err(stderr);
    if (a.size() == 3 && a[1] == "icons") return icons(a[2]);
    if (a.size() == 4 && a[1] == "logo") return startLogo(a[3].toInt()).save(a[2]) ? 0 : 1;
    if (a.size() != 3 || a[1] != "fvwm" || !QDir().mkpath(a[2])) { err << "usage: aios-theme fvwm DIRECTORY | icons DIRECTORY | logo FILE SIZE\n"; return 2; }
    const QString dir = QDir(a[2]).absolutePath();
    const QJsonObject c = Config::load("desktop").value;
    const Theme t = Theme::from(c);
    const int line = std::max(1, int(std::floor(t.scale + 0.001)));
    auto px = [&](double v) { return int(std::lround(v * t.scale)); };
    const int height = px(t.pixels + 9), button = px(t.pixels + 7);
    // The title bar is one raised surface. An active one has full contrast, an inactive
    // one is nearly flat. end: -1 left end, 1 right end, 0 between.
    auto bar = [&](QPainter &p, int width, bool active, int end) {
        Theme look = t;
        if (!active) { look.light = t.highlight; look.shadow = between(t.surface, t.shadow); }
        paintReliefPixels(&p, QRect(end < 0 ? 0 : -9 * line, 0, width + (end ? 9 : 18) * line, height), Relief::Raised, 1, line, t.surface, look);
    };
    auto save = [&](const QImage &i, const QString &name) { if (!i.save(dir + '/' + name)) { err << "cannot write " << dir << '/' << name << '\n'; exit(1); } };
    for (const bool active : {true, false}) {
        const QString state = active ? "active" : "inactive";
        QImage middle(8, height, QImage::Format_RGB32), left(line * 2, height, QImage::Format_RGB32);
        { QPainter p(&middle); bar(p, 8, active, 0); }
        { QPainter p(&left); bar(p, left.width(), active, -1); }
        save(middle, "title-" + state + ".png"); save(left, "title-left-" + state + ".png");
        static const struct { const char *name; Glyph glyph; } glyphs[] = {{"close", Glyph::Close}, {"maximize", Glyph::Maximize}, {"restore", Glyph::Restore}, {"minimize", Glyph::Minimize}, {"help", Glyph::Help}};
        for (const auto &g : glyphs) for (const bool pressed : {false, true}) {
            const bool last = !qstrcmp(g.name, "close");
            QImage i(button + (last ? 2 * line : 0), height, QImage::Format_RGB32);
            QPainter p(&i);
            bar(p, i.width(), active, last ? 1 : 0);
            // The control is a surface of its own inside the content of the bar.
            QRect r(0, 2 * line, button, height - 4 * line);
            paintReliefPixels(&p, r, pressed ? Relief::Pressed : Relief::Raised, active || pressed ? 2 : 1, line, t.surface, t);
            if (pressed) r.translate(line, line);
            paintGlyphPixels(&p, r, g.glyph, line, active || pressed ? t.text : t.shadow);
            p.end();
            save(i, QString("%1-%2-%3.png").arg(g.name, state, pressed ? "down" : "up"));
        }
    }
    QFile in(":/aios/fvwm.config");
    if (!in.open(QIODevice::ReadOnly)) return 1;
    QString text = QString::fromUtf8(in.readAll());
    const int taskbar = px(at(c, "taskbar.height").toInt());
    const QHash<QString, QString> values{{"DIR", dir}, {"HEIGHT", QString::number(height)}, {"SURFACE", t.surface.name()}, {"LIGHT", t.light.name()},
        {"SHADOW", t.shadow.name()}, {"DARK", t.dark.name()}, {"TEXT", t.text.name()}, {"DESKTOP", t.desktop.name()}, {"INACTIVE", t.shadow.name()},
        {"TASKBAR", QString::number(taskbar)}, {"BORDER", QString::number(px(4))}, {"HANDLE", QString::number(px(16))}, {"FAMILY", t.family}, {"PIXELS", QString::number(px(t.pixels))}};
    for (auto it = values.begin(); it != values.end(); ++it) text.replace('@' + it.key() + '@', it.value());
    QString error;
    if (!writeAtomically(dir + "/config", text.toUtf8(), &error)) { err << error << '\n'; return 1; }
    QTextStream(stdout) << dir << "/config\n";
    return 0;
}
