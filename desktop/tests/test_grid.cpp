// The square grid: how large things are, that nothing they contain or do changes it, and
// what a tile looks like in every state.
#include "../config/config.h"
#include "../shell/tiles.h"
#include "../ui/apps.h"
#include "../ui/style.h"
#include "check.h"
#include "pixels.h"
#include <QApplication>
#include <QDir>
#include <QFile>
#include <QRandomGenerator>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest/QTest>
static QJsonObject app(const QString &id, int w = 1, int h = 1) { return {{"app", id}, {"size", QJsonArray{w, h}}}; }
static QJsonObject widget(const QString &name, int w, int h) { return {{"widget", name}, {"size", QJsonArray{w, h}}, {"interval_ms", 1000}}; }
static QJsonObject placedAt(QJsonObject t, int x, int y) { t["at"] = QJsonArray{x, y}; return t; }
static QRect pixels(const QRect &r, double s) { return QRect(QPoint(device(r.left(), s), device(r.top(), s)), QPoint(device(r.left() + r.width(), s) - 1, device(r.top() + r.height(), s) - 1)); }

// The formulas, and what they become in pixels of the display.
static void geometry() {
    for (int side : {48, 64, 80, 96, 112, 137, 210, 240, 480}) for (int gap : {2, 7, 8, 15, 24}) for (double scale : {1.0, 1.1, 1.25, 1.3, 1.5, 1.75, 2.0, 2.5, 3.0, 4.0}) {
        const Squares s = Squares::crisp(side, gap, scale);
        CHECK(std::abs(s.side - side) <= s.step && std::abs(s.gap - gap) <= s.step && s.gap > 0);
        for (int c = 1; c <= 6; c++) for (int r = 1; r <= 6; r++) if (s.size({c, r}) != QSize(c * s.side + (c - 1) * s.gap, r * s.side + (r - 1) * s.gap)) check(false, "span", __FILE__, __LINE__);
        const QRect one = s.at({3, 2, 1, 1}), right = s.at({4, 2, 1, 1}), below = s.at({3, 3, 1, 1}), corner = s.at({4, 3, 1, 1});
        CHECK(one.width() == one.height());
        CHECK(s.at({3, 2, 2, 1}) == one.united(right)); CHECK(s.at({3, 2, 1, 2}) == one.united(below)); CHECK(s.at({3, 2, 2, 2}) == one.united(corner));
        CHECK(right.left() - one.right() - 1 == s.gap && below.top() - one.bottom() - 1 == s.gap);
        // As painted: whole steps make every square equal to the pixel; otherwise an edge is
        // less than a pixel from where it belongs, and as far down the grid as at its beginning.
        const bool whole = std::abs(s.side * scale - std::round(s.side * scale)) < 1e-6 && std::abs(s.gap * scale - std::round(s.gap * scale)) < 1e-6;
        CHECK(whole || s.step == 1);
        bool equal = true, near = true;
        for (int c = 0; c < 100; c++) {
            const QRect d = pixels(s.at({c, 0, 1, 1}), scale);
            equal &= d.width() == std::lround(s.side * scale) && d.width() == d.height(); near &= std::abs(d.left() - c * s.pitch() * scale) <= 0.5 + 1e-6 && std::abs(d.width() - s.side * scale) < 1 + 1e-6;
            if (whole) equal &= pixels(s.at({c, 0, 2, 1}), scale).width() == 2 * d.width() + std::lround(s.gap * scale);
        }
        CHECK(whole ? equal : near);
        CHECK(s.fit(s.span(5)) == 5 && s.fit(s.span(5) - 1) == 4 && s.fit(0) == 0);
        CHECK(s.align(7 * s.step + s.step - 1) == 7 * s.step && s.align(-1) == -s.step);
    }
}
// Never two on one cell, never beside the page, whatever is asked for.
static void placement() {
    QRandomGenerator random(1);
    for (int round = 0; round < 400; round++) {
        const int columns = 1 + int(random.bounded(12)); QList<Wish> w;
        for (int i = int(random.bounded(40)); i > 0; i--) w << Wish{QSize(1 + int(random.bounded(6)), 1 + int(random.bounded(4))), random.bounded(3) ? std::nullopt : std::optional(QPoint(int(random.bounded(16)) - 2, int(random.bounded(12)) - 1))};
        int rows; const QList<QRect> r = placed(w, columns, &rows); bool good = r.size() == w.size(); int last = 0;
        for (qsizetype i = 0; i < r.size(); i++) {
            good &= r[i].left() >= 0 && r[i].top() >= 0 && r[i].right() < columns && r[i].size() == QSize(std::min(w[i].cells.width(), columns), w[i].cells.height()); last = std::max(last, r[i].bottom() + 1);
            for (qsizetype j = 0; j < i; j++) good &= !r[i].intersects(r[j]);
        }
        CHECK(good && rows == last);
    }
    // In order, gaps filled; a place is given to who asks first, and the others go round it.
    CHECK((placed({{{2, 1}, {}}, {{1, 1}, {}}, {{2, 2}, {}}, {{1, 1}, {}}}, 4) == QList<QRect>{{0, 0, 2, 1}, {2, 0, 1, 1}, {0, 1, 2, 2}, {3, 0, 1, 1}}));
    CHECK((placed({{{1, 1}, {}}, {{2, 2}, QPoint(0, 0)}, {{2, 2}, QPoint(1, 1)}, {{1, 1}, QPoint(9, 0)}}, 4) == QList<QRect>{{2, 0, 1, 1}, {0, 0, 2, 2}, {2, 1, 2, 2}, {3, 0, 1, 1}}));
}
static bool apart(const TileArea &a) {
    const auto l = a.list();
    for (qsizetype i = 0; i < l.size(); i++) { if (!a.rect().contains(l[i]->geometry())) return false; for (qsizetype j = 0; j < i; j++) if (l[i]->geometry().intersects(l[j]->geometry())) return false; }
    return true;
}
// Every state of every tile of a mixed page, at one scale.
static void appearance(double scale) {
    const int w = std::max(1, int(scale)); const Squares grid = Squares::crisp(112, 8, scale);
    TileArea a({widget("clock", 2, 1), app("one.desktop"), app("long.desktop"), widget("calendar", 2, 2), app("tall.desktop", 1, 2), app("large.desktop", 2, 2), app("missing.desktop"),
                widget("devices", 2, 2), widget("cpu", 2, 1), widget("memory", 1, 1), widget("service", 1, 2)}, grid, 8, true);
    a.resize(1024, 700); a.show(); CHECK(QTest::qWaitForWindowExposed(&a)); CHECK(apart(a));
    const auto tiles = a.list(); const QRgb teal = colour(Theme::current().desktop);
    a.activateWindow(); CHECK(QTest::qWaitForWindowActive(&a)); if (auto *f = QApplication::focusWidget()) f->clearFocus();
    for (auto *t : tiles) hover(t, false);
    const QImage rest = shot(&a, scale); const QPoint origin = tiles[0]->pos();
    QList<QRect> places; for (auto *t : tiles) places << t->geometry();
    for (auto *t : tiles) {
        const QPoint off = t->pos() - origin;
        CHECK(off.x() % grid.pitch() == 0 && off.y() % grid.pitch() == 0); CHECK(t->size() == grid.size(t->cells()));
        CHECK(bordered(rest, pixels(t->geometry(), scale), Relief::Raised, w));
    }
    // Nothing of a tile is painted in the gutters, however long its name or full its widget.
    bool clean = true;
    QList<QRect> all; for (const QRect &r : places) all << pixels(r, scale);
    for (int y = 0; y < rest.height(); y++) for (int x = 0; x < rest.width(); x++) if (rest.pixel(x, y) != teal) clean &= std::any_of(all.cbegin(), all.cend(), [&](const QRect &r) { return r.contains(x, y); });
    CHECK(clean);
    // Only the picture of a computer has the colour of the desktop; there is no other colour.
    for (auto *t : tiles) {
        const QRect own = pixels(t->geometry(), scale); const bool enabled = t->isEnabled();
        auto elsewhere = [&](const QImage &i) { for (int y = 0; y < i.height(); y++) for (int x = 0; x < i.width(); x++) if (!own.contains(x, y) && i.pixel(x, y) != rest.pixel(x, y)) return false; return true; };
        hover(t, true); const QImage h = shot(&a, scale); CHECK(elsewhere(h) && bordered(h, own, Relief::Raised, w)); CHECK((h != rest) == enabled); CHECK(h.pixel(own.left() + 2 * w, own.top() + 2 * w) == colour(enabled ? Theme::current().highlight : Theme::current().surface));
        t->setDown(true); const QImage p = shot(&a, scale); CHECK(elsewhere(p) && bordered(p, own, enabled ? Relief::Recessed : Relief::Raised, w)); t->setDown(false); hover(t, false);
        CHECK(gray(rest.copy(own)) && gray(h.copy(own)) && gray(p.copy(own)));
        a.activateWindow(); t->setFocus(Qt::TabFocusReason); if (enabled) { const QImage f = shot(&a, scale); CHECK(elsewhere(f) && f != rest && bordered(f, own, Relief::Raised, w)); t->clearFocus(); }
        CHECK(shot(&a, scale) == rest);
    }
    for (qsizetype i = 0; i < tiles.size(); i++) CHECK(tiles[i]->geometry() == places[i]);
    // A minute later the words of the clock are others, and nothing else is.
    const QDateTime before = *Tile::moment; Tile::moment = before.addSecs(60); const QImage later = shot(&a, scale); Tile::moment = before;
    const int border = contentRect(tiles[0]->rect(), ReliefLines, 1).left() * w; const QRect words = pixels(tiles[0]->geometry(), scale).adjusted(border, border, -border, -border);
    bool only = true; for (int y = 0; y < rest.height(); y++) for (int x = 0; x < rest.width(); x++) only &= rest.pixel(x, y) == later.pixel(x, y) || words.contains(x, y);
    CHECK(only && later != rest && shot(&a, scale) == rest);
    // Three surfaces in each other: tile, title bar, button. Each has a border of its own.
    Tile *month = tiles[3]; auto *on = month->findChild<ReliefButton *>("on:calendar"), *back = month->findChild<ReliefButton *>("back:calendar"); CHECK(on && back);
    const QRect button = pixels(QRect(on->mapTo(&a, QPoint()), on->size()), scale), tile = pixels(month->geometry(), scale);
    auto thin = [&](const QImage &i, const QRect &r, bool raised) {
        const QRgb light = colour(Theme::current().light), dark = colour(Theme::current().shadow);
        for (int n = 0; n < w; n++) for (int x = r.left() + w; x <= r.right() - w; x++) if (i.pixel(x, r.top() + n) != (raised ? light : dark) || i.pixel(x, r.bottom() - n) != (raised ? dark : light)) return false;
        return true;
    };
    CHECK(tile.contains(button) && thin(rest, button, true)); CHECK(on->width() == on->height() && back->geometry().right() + 1 == on->x() && back->size() == on->size());
    on->setDown(true); const QImage p = shot(&a, scale); CHECK(thin(p, button, false) && bordered(p, tile, Relief::Raised, w)); on->setDown(false); CHECK(shot(&a, scale) == rest);
    QSignalSpy started(&a, &TileArea::launch); QTest::mouseClick(on, Qt::LeftButton); CHECK(started.isEmpty()); hover(on, false); hover(month, false); month->clearFocus();
    const QImage next = shot(&a, scale); CHECK(next != rest && month->geometry() == places[3]); QTest::mouseClick(back, Qt::LeftButton); hover(back, false); hover(month, false); month->clearFocus(); CHECK(shot(&a, scale) == rest);
    CHECK(!tiles[7]->findChild<ReliefButton *>("on:devices")->isEnabled());                  // one device: nothing to go to
}
// Moving, sizing, and pages that are too narrow.
static void arranging() {
    const Squares grid = Squares::crisp(96, 8, 1);
    auto page = [&](const QJsonArray &tiles, int width, int columns = 8) { auto a = std::make_unique<TileArea>(tiles, grid, columns, true); a->resize(width, 700); a->show(); return a; };
    const QJsonArray flow{app("one.desktop"), widget("clock", 2, 1), app("long.desktop"), widget("calendar", 2, 2), app("tall.desktop", 1, 2)};
    for (int width : {110, 200, 320, 640, 800, 1024, 1280, 1920, 2560, 3440}) for (int columns : {2, 6, 8, 24}) {
        auto a = page(flow, width, columns); CHECK(a->list().size() == 5); CHECK(width < grid.span(2) + 16 || apart(*a)); int left = INT_MAX, right = 0; for (auto *t : a->list()) { left = std::min(left, t->x()); right = std::max(right, t->geometry().right()); } CHECK(left >= grid.gap || width < 200); CHECK(right < width);
    }
    auto order = [](const TileArea &a) { QStringList l; for (const auto &t : a.tiles()) l << t.toObject()["app"].toString() + t.toObject()["widget"].toString(); return l; };
    auto a = page(flow, 1024); QSignalSpy changed(a.get(), &TileArea::changed);
    // Where all follow each other, a tile that is put on another takes its turn.
    a->put(a->list()[3], QRect(0, 0, 2, 2)); CHECK(changed.size() == 1 && !a->own()); CHECK(order(*a) == QStringList({"calendar", "one.desktop", "clock", "long.desktop", "tall.desktop"}));
    // On a free place it stays there, and so do all others where they are.
    QHash<Tile *, QPoint> before; for (auto *t : a->list()) before[t] = t->pos();
    Tile *one = a->list()[1]; a->put(one, QRect(6, 3, 1, 1)); CHECK(a->own() && a->cellsOf(one) == QRect(6, 3, 1, 1)); bool stay = true; for (auto *t : a->list()) stay &= t == one || t->pos() == before[t]; CHECK(stay);
    // Now one that is put on others sends only those away.
    Tile *clock = a->list()[2], *calendar = a->list()[0], *longer = a->list()[3]; const QRect kept = a->cellsOf(longer);
    a->put(clock, QRect(0, 0, 2, 1)); CHECK(a->cellsOf(clock) == QRect(0, 0, 2, 1) && a->cellsOf(longer) == kept && !a->cellsOf(calendar).intersects(a->cellsOf(clock))); CHECK(apart(*a));
    // Larger in place, and never beyond the page.
    a->put(one, QRect(6, 3, 4, 2)); CHECK(a->cellsOf(one) == QRect(4, 3, 4, 2) && apart(*a)); CHECK(one->size() == grid.size({4, 2}));
    // What came of it is a valid file, and is the same when it is read again.
    QJsonObject metro = Config::defaults("metro"); metro["pages"] = QJsonArray{QJsonObject{{"name", "x"}, {"tiles", a->tiles()}}}; CHECK(Config::check("metro", metro).isEmpty());
    auto again = page(a->tiles(), 1024); for (qsizetype i = 0; i < a->list().size(); i++) CHECK(again->cellsOf(again->list()[i]) == a->cellsOf(a->list()[i]) && again->list()[i]->size() == a->list()[i]->size());
    a->lineUp(); CHECK(!a->own() && apart(*a));
    // By mouse: the tile follows, its place is shown, and it is not started.
    QSignalSpy started(a.get(), &TileArea::launch); Tile *t = longer; const QPoint from = t->rect().center(), by(-3 * grid.pitch(), 2 * grid.pitch() + 10); const QRect cells = a->cellsOf(t);
    QTest::mousePress(t, Qt::LeftButton, {}, from); QMouseEvent move(QEvent::MouseMove, from + by, t->mapToGlobal(from + by), Qt::NoButton, Qt::LeftButton, {}); QCoreApplication::sendEvent(t, &move);
    CHECK(t->pos() != QPoint() && bordered(shot(a.get(), 1), QRect(t->geometry()), Relief::Recessed, 1)); QTest::mouseRelease(t, Qt::LeftButton, {}, t->rect().center());
    CHECK(started.isEmpty() && a->cellsOf(t) == cells.translated(-3, 2)); QTest::mouseClick(t, Qt::LeftButton); CHECK(started.size() == 1);
    // By keyboard.
    a->activateWindow(); CHECK(QTest::qWaitForWindowActive(a.get())); a->lineUp(); t = a->list()[0]; t->setFocus(Qt::TabFocusReason); QTest::keyClick(t, Qt::Key_Right); CHECK(within(1000, [&] { return !t->hasFocus(); }));
    CHECK(QApplication::focusWidget() && a->list().contains(qobject_cast<Tile *>(QApplication::focusWidget())));
    const QRect start = a->cellsOf(t); QTest::keyClick(t, Qt::Key_Down, Qt::ControlModifier); QTest::keyClick(t, Qt::Key_Down, Qt::ControlModifier); CHECK(a->cellsOf(t) != start && apart(*a)); started.clear(); a->list()[1]->setEnabled(true); QTest::keyClick(t, Qt::Key_Return); CHECK(started.size() == (t->opens().isEmpty() ? 0 : 1));
    // A list of applications cannot be rearranged.
    TileArea fixed(flow, grid, 8, false); fixed.resize(1024, 700); fixed.show(); Tile *f = fixed.list()[0]; const QPoint at0 = f->pos(); QTest::mousePress(f, Qt::LeftButton, {}, from); QCoreApplication::sendEvent(f, &move); CHECK(f->pos() == at0); QTest::mouseRelease(f, Qt::LeftButton, {}, QPoint(-5, -5));
    QTest::keyClick(f, Qt::Key_Right, Qt::ControlModifier); CHECK(f->pos() == at0);
    // Places on a page that has become narrower: they are used where they still can be.
    auto narrow = page({placedAt(app("one.desktop"), 1, 0), placedAt(app("long.desktop"), 7, 0), placedAt(widget("clock", 2, 1), 5, 1)}, 330); CHECK(narrow->cellsOf(narrow->list()[0]) == QRect(1, 0, 1, 1) && apart(*narrow));
}
// Words are broken between words, the rest is left out.
static void words() {
    const QFontMetrics m(Theme::current().font());
    CHECK(wrapped("", m, 100, 2).isEmpty()); CHECK((wrapped("One", m, 100, 2) == QStringList{"One"})); CHECK(wrapped("System Properties", m,
        m.horizontalAdvance("Properties") + 2, 2) == QStringList({"System", "Properties"})); CHECK(wrapped("System Properties", m, 300, 2).size() == 1);
    for (const char *t : {"A very long name of an application that nobody would give to one", "Donaudampfschifffahrtsgesellschaftskapitaen", "a b c d e f g h i j k l m n o p q r s t u v w x y z"}) for (int width : {20, 60, 100}) for (int n : {1, 2, 3}) {
        const QStringList l = wrapped(t, m, width, n); bool fits = !l.isEmpty() && l.size() <= n; for (const QString &s : l) fits &= m.horizontalAdvance(s) <= width; CHECK(fits);
    }
}
int main(int argc, char **argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen"); qputenv("AIOS_FACTORY", "1");
    QTemporaryDir t;
    for (const char *v : {"XDG_DATA_HOME", "XDG_DATA_DIRS", "XDG_RUNTIME_DIR"}) { qputenv(v, (t.path() + "/" + v).toUtf8()); QDir().mkpath(t.path() + "/" + v + "/applications"); }
    for (const auto &[id, name] : {std::pair{"one", "One"}, {"long", "A name that is much too long for any square Donaudampfschifffahrtsgesellschaft"}, {"tall", "Tall"}, {"large", "Large"}}) {
        QFile f(t.path() + "/XDG_DATA_DIRS/applications/" + id + ".desktop"); CHECK(f.open(QIODevice::WriteOnly)); f.write("[Desktop Entry]\nType=Application\nExec=true\nIcon=aios-file\nName=" + QByteArray(name) + "\n");
    }
    QApplication a(argc, argv);
    applyStyle(a);
    geometry(); placement(); words(); arranging();
    // The clock and the calendar are in the pictures that are compared, however long that takes.
    Tile::moment = QDateTime(QDate(2026, 3, 4), QTime(10, 8));
    for (double scale : {1.0, 1.25, 1.5, 2.0, 3.0}) appearance(scale);
    return report("desktop_grid");
}
