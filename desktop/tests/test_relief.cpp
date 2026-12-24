// The relief language, checked pixel by pixel at several scales and depths.
#include "../config/config.h"
#include "../ui/style.h"
#include "../ui/surface.h"
#include "check.h"
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QRadioButton>
#include <QScrollBar>
#include <QSet>
#include <QSlider>
#include <QSpinBox>
#include <QTabBar>
#include <QToolButton>
#include <QtTest/QTest>
using namespace aios;
static int device(double v, double scale) { return int(std::lround(v * scale)); }
static QRgb colour(const QColor &c) { return c.rgb(); }
struct Edge { QRgb light, dark; };
static Edge edge(Relief r, int line) {
    const Theme &t = Theme::current();
    const bool out = r != Relief::Recessed;
    if (line == 0) return out ? Edge{colour(t.light), colour(t.dark)} : Edge{colour(t.dark), colour(t.light)};
    return out ? Edge{colour(t.highlight), colour(t.shadow)} : Edge{colour(t.shadow), colour(t.highlight)};
}
// The border of r is exactly what the relief says: whole lines, equal on all sides.
static bool bordered(const QImage &i, const QRect &r, Relief relief, int w) {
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
static QImage shot(QWidget *w, double scale) {
    QImage i(QSize(device(w->width(), scale), device(w->height(), scale)), QImage::Format_RGB32);
    i.setDevicePixelRatio(scale); i.fill(Theme::current().desktop);
    w->render(&i);
    return i;
}
static bool gray(const QImage &i) {
    for (int y = 0; y < i.height(); y++) for (int x = 0; x < i.width(); x++) { const QRgb c = i.pixel(x, y); if (qRed(c) != qGreen(c) || qGreen(c) != qBlue(c)) return false; }
    return true;
}
static void hover(QWidget *w, bool on) {
    // As the window system would tell it.
    w->setAttribute(Qt::WA_UnderMouse, on);
    QHoverEvent h(on ? QEvent::HoverEnter : QEvent::HoverLeave, on ? QPointF(3, 3) : QPointF(-1, -1), QPointF(), on ? QPointF(-1, -1) : QPointF(3, 3));
    QCoreApplication::sendEvent(w, &h);
}
static void nesting(int depth, double scale) {
    const int w = std::max(1, int(scale));
    QWidget top; auto *l = new QVBoxLayout(&top); l->setContentsMargins(0, 0, 0, 0);
    QList<Surface *> all; QWidget *in = &top;
    for (int i = 0; i < depth; i++) {
        auto *s = new Surface(i % 2 ? Relief::Recessed : Relief::Raised, nullptr, ReliefLines, 2);
        in->layout()->addWidget(s); auto *n = new QHBoxLayout(s); n->setContentsMargins(s->contentsMargins().isNull() ? QMargins(4, 4, 4, 4) : QMargins(0, 0, 0, 0)); n->setSpacing(0); all << s; in = s;
    }
    auto *leaf = new ReliefButton("Leaf"), *other = new ReliefButton("Other"); in->layout()->addWidget(leaf); in->layout()->addWidget(other);
    top.resize(top.sizeHint() + QSize(10, 6)); top.show();
    CHECK(QTest::qWaitForWindowExposed(&top));
    hover(leaf, false); hover(other, false);
    const QImage at = shot(&top, scale);
    QRect before = top.rect();
    for (int i = 0; i < depth; i++) {
        const QRect g(all[i]->mapTo(&top, QPoint()), all[i]->size());
        CHECK(before.contains(g));                                         // inside the content of what surrounds it
        const QRect d(QPoint(device(g.left(), scale), device(g.top(), scale)), QPoint(device(g.left() + g.width(), scale) - 1, device(g.top() + g.height(), scale) - 1));
        CHECK(bordered(at, d, all[i]->relief(), w));                      // whole, neither clipped nor covered
        if (i) CHECK(g.left() - before.left() == 0 && g.top() - before.top() == 0 && g.right() == before.right() && g.bottom() == before.bottom());   // no offset builds up
        before = all[i]->content().translated(g.topLeft());
        CHECK(all[i]->contentsRect() == all[i]->content());
    }
    // Under the pointer and pressed: nothing moves, and nothing else changes.
    const QRect a = leaf->geometry(), b = other->geometry(); const QSize hint = leaf->sizeHint();
    const QPoint at0 = leaf->mapTo(&top, QPoint());
    const QRect own(device(at0.x(), scale), device(at0.y(), scale), device(at0.x() + a.width(), scale) - device(at0.x(), scale), device(at0.y() + a.height(), scale) - device(at0.y(), scale));
    auto elsewhere = [&](const QImage &i) { for (int y = 0; y < i.height(); y++) for (int x = 0; x < i.width(); x++) if (!own.contains(x, y) && i.pixel(x, y) != at.pixel(x, y)) return false; return true; };
    CHECK(bordered(at, own, Relief::Raised, w));
    hover(leaf, true); QImage h = shot(&top, scale); CHECK(leaf->shown() == Relief::Hovered); CHECK(h != at); CHECK(elsewhere(h)); CHECK(bordered(h, own, Relief::Raised, w));
    leaf->setDown(true); QImage p = shot(&top, scale); CHECK(leaf->shown() == Relief::Recessed); CHECK(elsewhere(p)); CHECK(bordered(p, own, Relief::Recessed, w));
    CHECK(leaf->geometry() == a && other->geometry() == b && leaf->sizeHint() == hint);
    leaf->setDown(false); hover(leaf, false); CHECK(shot(&top, scale) == at);
    CHECK(gray(at) && gray(h) && gray(p));                                // no colour, whatever the state
}
int main(int argc, char **argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen"); qputenv("AIOS_FACTORY", "1");
    QApplication app(argc, argv);
    applyStyle(app);
    const Theme &t = Theme::current();
    for (double scale : {1.0, 1.25, 1.5, 2.0, 3.0}) for (int depth : {1, 2, 4, 8}) nesting(depth, scale);

    // Only plain colours: no gradient, no blur, no rounded corner.
    for (double scale : {1.0, 1.5, 2.0}) for (Relief r : {Relief::Flat, Relief::Raised, Relief::Hovered, Relief::Recessed}) {
        QImage i(QSize(80, 60), QImage::Format_RGB32); i.setDevicePixelRatio(scale); i.fill(Qt::red);
        { QPainter p(&i); paintRelief(&p, QRect(4, 4, 20, 14), r); }
        const QSet<QRgb> allowed{qRgb(255, 0, 0), colour(t.surface), colour(t.light), colour(t.highlight), colour(t.shadow), colour(t.dark)};
        bool plain = true;
        for (int y = 0; y < i.height(); y++) for (int x = 0; x < i.width(); x++) plain &= allowed.contains(i.pixel(x, y));
        CHECK(plain);
        const QRect d(device(4, scale), device(4, scale), device(24, scale) - device(4, scale), device(18, scale) - device(4, scale));
        CHECK(i.pixel(d.topLeft()) != qRgb(255, 0, 0) && i.pixel(d.bottomRight()) != qRgb(255, 0, 0) && i.pixel(d.topRight()) != qRgb(255, 0, 0) && i.pixel(d.bottomLeft()) != qRgb(255, 0, 0));
        CHECK(i.pixel(d.right() + 1, d.top()) == qRgb(255, 0, 0) && i.pixel(d.left() - 1, d.top()) == qRgb(255, 0, 0));
        if (r != Relief::Flat) CHECK(bordered(i, d, r, std::max(1, int(scale))));
    }
    // The palette of the specification.
    CHECK(t.desktop == QColor("#008080") && t.surface == QColor("#C0C0C0") && t.light == QColor("#FFFFFF") && t.highlight == QColor("#DFDFDF") && t.shadow == QColor("#808080") && t.dark == QColor("#404040") && t.text == QColor("#000000"));

    // Focus is seen at rest and under the pointer, and is not the look of either.
    ReliefButton b("Focus"); b.resize(80, 24); b.show(); b.activateWindow(); CHECK(QTest::qWaitForWindowActive(&b));
    b.clearFocus(); const QImage rest = shot(&b, 1); hover(&b, true); const QImage under = shot(&b, 1);
    b.setFocus(Qt::TabFocusReason); const QImage both = shot(&b, 1); hover(&b, false); const QImage focus = shot(&b, 1);
    CHECK(rest != focus && under != both && focus != both && focus != under);
    b.setEnabled(false); hover(&b, true); CHECK(b.shown() == Relief::Raised); CHECK(shot(&b, 1) != rest); hover(&b, false); b.hide();
    ReliefButton f("Entry", nullptr, Relief::Flat); f.resize(80, 24); f.show(); CHECK(f.shown() == Relief::Flat); hover(&f, true); CHECK(f.shown() == Relief::Raised); f.setDown(true); CHECK(f.shown() == Relief::Recessed); f.hide();

    // Menus: flat, raised under the pointer, recessed while pressed.
    QMenu m; QAction *one = m.addAction("&One"), *two = m.addAction("&Two"); m.addSeparator(); QMenu *more = m.addMenu("&More"); more->addAction("Three"); m.addAction("Off")->setEnabled(false);
    m.popup(QPoint(20, 20)); CHECK(QTest::qWaitForWindowExposed(&m));
    const QRect r1 = m.actionGeometry(one), r2 = m.actionGeometry(two), r3 = m.actionGeometry(more->menuAction());
    const QImage flat = shot(&m, 1); CHECK(!bordered(flat, r1, Relief::Raised, 1) && !bordered(flat, r1, Relief::Recessed, 1)); CHECK(bordered(flat, m.rect(), Relief::Raised, 1));
    QTest::mouseMove(&m, r1.center()); QTest::mouseMove(&m, r1.center() + QPoint(1, 0)); QImage i = shot(&m, 1); CHECK(m.activeAction() == one); CHECK(bordered(i, r1, Relief::Raised, 1)); CHECK(gray(i)); CHECK(i.copy(r2) == flat.copy(r2));
    QTest::mousePress(&m, Qt::LeftButton, {}, r1.center()); i = shot(&m, 1); CHECK(bordered(i, r1, Relief::Recessed, 1)); CHECK(i.copy(r2) == flat.copy(r2)); CHECK(m.actionGeometry(two) == r2);
    QTest::mouseRelease(&m, Qt::LeftButton, {}, r1.center());
    m.popup(QPoint(20, 20)); QTest::keyClick(&m, Qt::Key_Down); QTest::keyClick(&m, Qt::Key_Down); QTest::keyClick(&m, Qt::Key_Down); i = shot(&m, 1); CHECK(m.activeAction() == more->menuAction()); CHECK(bordered(i, r3, Relief::Raised, 1));
    QTest::keyClick(&m, Qt::Key_Right); CHECK(within(2000, [&] { return more->isVisible(); })); CHECK(gray(shot(more, 1))); more->close(); m.close();

    // Every ordinary control of Qt has the same language: gray in all states, and as large.
    QWidget w; auto *l = new QVBoxLayout(&w);
    auto *push = new QPushButton("Push"); auto *tick = new QCheckBox("Tick"); tick->setChecked(true); auto *radio = new QRadioButton("Radio"); radio->setChecked(true); auto *combo = new QComboBox; combo->addItems({"a", "b"});
    auto *edit = new QLineEdit("text"); edit->selectAll(); auto *spin = new QSpinBox; auto *slider = new QSlider(Qt::Horizontal); auto *progress = new QProgressBar; progress->setValue(40); auto *bar = new QScrollBar(Qt::Horizontal); auto *tool = new QToolButton; tool->setText("Tool"); tool->setAutoRaise(true);
    auto *tabs = new QTabBar; tabs->addTab("One"); tabs->addTab("Two"); auto *list = new QListWidget; list->addItems({"first", "second"}); list->setCurrentRow(0); list->setFixedHeight(60);
    const QList<QWidget *> controls{push, tick, radio, combo, edit, spin, slider, progress, bar, tool, tabs, list};
    for (auto *c : controls) l->addWidget(c);
    w.show(); CHECK(QTest::qWaitForWindowExposed(&w));
    for (auto *c : controls) {
        const QRect g = c->geometry(); const QSize hint = c->sizeHint();
        for (double scale : {1.0, 1.5, 2.0}) {
            CHECK(gray(shot(c, scale)));
            hover(c, true); CHECK(gray(shot(c, scale))); hover(c, false);
            c->setFocus(Qt::TabFocusReason); CHECK(gray(shot(c, scale)));
            c->setEnabled(false); CHECK(gray(shot(c, scale))); c->setEnabled(true);
        }
        CHECK(c->geometry() == g && c->sizeHint() == hint);
    }
    CHECK(bordered(shot(push, 1), push->rect(), Relief::Raised, 1)); push->setDown(true); CHECK(bordered(shot(push, 1), push->rect(), Relief::Recessed, 1)); push->setDown(false);
    CHECK(bordered(shot(edit, 1), edit->rect(), Relief::Recessed, 1));
    CHECK(!bordered(shot(tool, 1), tool->rect(), Relief::Raised, 1)); hover(tool, true); CHECK(bordered(shot(tool, 1), tool->rect(), Relief::Raised, 1)); hover(tool, false);
    const QRect chosen = list->visualItemRect(list->item(0)).translated(list->viewport()->pos()), otherRow = list->visualItemRect(list->item(1)).translated(list->viewport()->pos());
    i = shot(list, 1); CHECK(i.copy(chosen).pixel(1, 1) != i.copy(otherRow).pixel(1, 1));       // a selection is a surface, not a blue bar
    return report("desktop_relief");
}
