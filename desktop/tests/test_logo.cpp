// The cube: its outline, colors and shine at every size, and the way to replace it.
#include "../ui/icons.h"
#include "check.h"
#include <QApplication>
#include <QDir>
#include <QHash>
#include <QSet>
#include <QTemporaryDir>
using namespace aios;
static constexpr QRgb Black = 0xFF000000, White = 0xFFFFFFFF, Lime = 0xFFBFFF00, Brunswick = 0xFF1B4D3E;
static QHash<QRgb, int> colours(const QImage &i) {
    QHash<QRgb, int> n;
    for (int y = 0; y < i.height(); y++) for (int x = 0; x < i.width(); x++) n[qAlpha(i.pixel(x, y)) ? i.pixel(x, y) : 0]++;
    return n;
}
static void drawing(int side) {
    const QImage i = startLogo(side);
    CHECK(i.size() == QSize(side, side) && i.hasAlphaChannel());
    // Every row and column begins and ends with the outline, and nothing in between is transparent.
    for (const bool across : {true, false}) for (int a = 0; a < side; a++) {
        int first = -1, last = -1;
        auto at = [&](int b) { return across ? i.pixel(b, a) : i.pixel(a, b); };
        for (int b = 0; b < side; b++) if (qAlpha(at(b))) { if (first < 0) first = b; last = b; }
        CHECK(first >= 0 && at(first) == Black && at(last) == Black); CHECK(first == side - 1 - last);
        for (int b = first; b <= last; b++) if (qAlpha(at(b)) != 255) check(false, "a hole in the cube", __FILE__, __LINE__);
    }
    CHECK(!qAlpha(i.pixel(0, 0)) && !qAlpha(i.pixel(side - 1, 0)) && !qAlpha(i.pixel(0, side - 1)) && !qAlpha(i.pixel(side - 1, side - 1)));
    // Symmetrical, one pixel thick, and closed: going around it, each pixel touches the next.
    int outline = 0;
    for (int y = 0; y < side; y++) for (int x = 0; x < side; x++) {
        CHECK((i.pixel(x, y) == Black) == (i.pixel(side - 1 - x, y) == Black) && (i.pixel(x, y) == Black) == (i.pixel(x, side - 1 - y) == Black));
        if (i.pixel(x, y) != Black) continue;
        int touching = 0; outline++;
        for (int v = -1; v <= 1; v++) for (int u = -1; u <= 1; u++) touching += (u || v) && i.valid(x + u, y + v) && i.pixel(x + u, y + v) == Black;
        CHECK(touching == 2);
    }
    // Every color is one of the palette; the faces, and the light on the upper left corner, are there.
    static const QSet<QRgb> palette{0, Black, White, 0xFFEEFFD5, 0xFFDCFFAA, 0xFFCEFF55, Lime, 0xFFA0E419, 0xFF80C832, 0xFF87C26B, 0xFF32852D, 0xFF225A3B, Brunswick};
    const auto n = colours(i); const int inside = side * side - n[0] - outline;
    for (auto c = n.begin(); c != n.end(); ++c) CHECK(palette.contains(c.key()));
    CHECK(n[Lime] * 12 > inside && n[Brunswick] * 12 > inside && n[White] * 40 > inside);
    int shine = 0; for (int y = 0; y < side / 2; y++) for (int x = 0; x < side / 2; x++) shine += i.pixel(x, y) == White;
    CHECK(shine * 4 >= n[White] * 3);
    // Right of the middle and below, it is dark; above, light.
    CHECK(i.pixel(side * 3 / 4, side * 3 / 5) == Brunswick || i.pixel(side * 3 / 4, side * 3 / 5) == 0xFF225A3B); CHECK(i.pixel(side / 2, side / 5) == Lime);
}
int main(int argc, char **argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QTemporaryDir t; qputenv("XDG_DATA_HOME", t.path().toUtf8()); qputenv("AIOS_DATA_DIR", (t.path() + "/shipped").toUtf8());
    QApplication app(argc, argv);
    for (int side : {16, 24, 32, 40}) drawing(side);
    // Larger ones are whole multiples of a drawing, in the middle of a transparent square.
    for (auto [size, side, times] : {std::array{48, 40, 1}, {64, 32, 2}, {80, 40, 2}, {96, 40, 2}, {128, 40, 3}, {20, 16, 1}, {30, 24, 1}, {36, 32, 1}, {72, 32, 2}, {256, 40, 6}}) {
        const QImage big = startLogo(size), one = startLogo(side); const int margin = (size - side * times) / 2;
        CHECK(big.size() == QSize(size, size)); bool same = true;
        for (int y = 0; y < size; y++) for (int x = 0; x < size; x++) {
            const int u = x - margin, v = y - margin; const bool in = u >= 0 && v >= 0 && u < side * times && v < side * times;
            same &= big.pixel(x, y) == (in ? one.pixel(u / times, v / times) : 0);
        }
        CHECK(same);
    }
    // The file in the repository is the drawing; as an icon it uses the small ones at small sizes.
    QImage file(SOURCE_LOGO); CHECK(!file.isNull() && file.convertToFormat(QImage::Format_ARGB32) == startLogo(40));
    auto image = [](const QIcon &i, int size) { return i.pixmap(QSize(size, size), 1.0).toImage().convertToFormat(QImage::Format_ARGB32); };
    for (int size : {16, 24}) for (double scale : {1.0, 1.25, 1.5, 2.0, 3.0, 4.0}) { const int side = qRound(size * scale); CHECK(image(crispIcon(file, size), side) == startLogo(side)); }
    // In order: yours, the one of the system, the one in the program.
    auto save = [&](const QString &where, const QColor &c) { QDir().mkpath(QFileInfo(where).path()); QImage i(2, 2, QImage::Format_ARGB32); i.fill(c); i.setPixelColor(1, 1, Qt::transparent); CHECK(i.save(where)); };
    CHECK(image(markIcon("start-logo.png", 16), 16) == startLogo(16)); CHECK(image(markIcon("", 16), 16) == startLogo(16)); CHECK(image(markIcon("/none.png", 16), 16) == startLogo(16));
    save(t.path() + "/shipped/desktop/start-logo.png", Qt::blue); CHECK(image(markIcon("start-logo.png", 16), 16).pixel(0, 0) == 0xFF0000FF);
    save(t.path() + "/aios/start-logo.png", Qt::red); const QImage own = image(markIcon("start-logo.png", 16), 16);
    CHECK(own.pixel(0, 0) == 0xFFFF0000 && own.pixel(7, 7) == 0xFFFF0000 && own.pixel(8, 7) == 0xFFFF0000 && !qAlpha(own.pixel(8, 8)));
    QFile bad(t.path() + "/aios/start-logo.png"); CHECK(bad.open(QIODevice::WriteOnly)); bad.write("no picture"); bad.close(); CHECK(image(markIcon("start-logo.png", 16), 16) == startLogo(16));
    return report("desktop_logo");
}
