#include "tiles.h"
#include "../ui/apps.h"
#include "../ui/icons.h"
#include <QContextMenuEvent>
#include <QKeyEvent>
#include <QTimer>
#include <climits>
using namespace aios;

namespace {
// Pictures are made of 16 by 16 squares; one of these sizes keeps them sharp.
int pictureFor(int side) { int best = 16; for (int s : {24, 32, 48, 64, 96, 128}) if (s <= side * 46 / 100) best = s; return best; }
int lettersFor(int side) { const int p = Theme::current().pixels; return std::clamp(side * p / 104, p, 3 * p); }
class Step : public ReliefButton {           // a small arrow in a title bar
public:
    Step(Glyph g, const QString &name, QWidget *parent) : ReliefButton({}, parent), glyph_(g) { setLines(1); setAccessibleName(name); setToolTip(name); }
protected:
    void paintContent(QPainter &p, const QRect &in) override { paintGlyph(&p, in, glyph_, isEnabled() ? Theme::current().text : Theme::current().shadow); }
private:
    Glyph glyph_;
};
}
Tile::Tile(const QJsonObject &v, const Squares &grid, QWidget *parent) : ReliefButton({}, parent, Relief::Raised), value(v), pixels_(lettersFor(grid.side)) {
    setFocusPolicy(Qt::StrongFocus); setPixels(pixels_);
    if (v.contains("widget")) {
        kind = widgetKind(v["widget"].toString());
        interval = std::max(kind ? kind->shortest : 1000, v["interval_ms"].toInt());
        setObjectName("tile:" + v["widget"].toString()); setAccessibleName(kind ? kind->title : v["widget"].toString());
        if (kind && kind->sheets) {
            back_ = new Step(Glyph::Left, "Previous", this); on_ = new Step(Glyph::Right, "Next", this);
            back_->setObjectName("back:" + v["widget"].toString()); on_->setObjectName("on:" + v["widget"].toString());
            connect(back_, &QAbstractButton::clicked, this, [this] { step(-1); });
            connect(on_, &QAbstractButton::clicked, this, [this] { step(1); });
        }
        return;
    }
    const QString id = v["app"].toString();
    const DesktopEntry *e = Applications::get().find(id);
    setText(e ? e->name : id.chopped(8)); setAccessibleName(text());
    setEnabled(e); setToolTip(e ? e->comment : "Not installed");
    setIcon(aios::icon(e ? e->icon : QString())); setObjectName("tile:" + id);
    const int side = pictureFor(grid.span(std::min(cells().width(), cells().height())));
    setIconSize(QSize(side, side)); setStacked(true);
}
QSize Tile::cells() const { const QJsonArray a = value["size"].toArray(); return a.size() == 2 ? QSize(a[0].toInt(), a[1].toInt()) : QSize(1, 1); }
QString Tile::opens() const { return kind ? QString(kind->opens) : value["app"].toString(); }
std::optional<QDateTime> Tile::moment;
WidgetView Tile::view() const { return {Telemetry::get().last(), service, at_, pixels_, moment ? *moment : QDateTime::currentDateTime()}; }
QRect Tile::bar() const {
    if (!kind || !kind->heading) return {};
    const QRect in = contentRect(rect(), ReliefLines, 1);
    return QRect(in.left(), in.top(), in.width(), std::min(in.height() / 2, QFontMetrics(Theme::current().font(true, pixels_)).height() + 6));
}
void Tile::resizeEvent(QResizeEvent *) {
    if (!back_) return;
    // Raised buttons in a raised title bar in a raised tile, each within the border of the other.
    const QRect in = contentRect(bar(), 1, 1);
    on_->setGeometry(in.right() - in.height() + 1, in.top(), in.height(), in.height());
    back_->setGeometry(on_->x() - in.height(), in.top(), in.height(), in.height());
    refresh();
}
void Tile::refresh() {
    if (back_) {
        const auto [first, last] = kind->sheets(view());
        at_ = std::clamp(at_, first, std::max(first, last));
        back_->setEnabled(at_ > first); on_->setEnabled(at_ < last);
    }
    update();
}
void Tile::step(int by) { at_ += by; refresh(); }
void Tile::paintContent(QPainter &p, const QRect &moved) {
    if (!kind) return ReliefButton::paintContent(p, moved);
    // What a widget shows lies in a recessed surface within the raised tile. It has controls
    // of its own there, so nothing of it moves when the tile is pressed.
    QRect in = contentRect(rect(), ReliefLines, 1); const QRect top = bar();
    if (!top.isEmpty()) {
        const QFont f = Theme::current().font(true, pixels_); const QRect words = contentRect(top, 1, 1).adjusted(2, 0, back_ ? back_->x() - top.right() : 0, 0);
        paintRelief(&p, top, Relief::Raised, 1);
        p.setFont(f); p.setPen(Theme::current().text);
        p.drawText(words, Qt::AlignLeft | Qt::AlignVCenter, QFontMetrics(f).elidedText(kind->heading(view()), Qt::ElideRight, words.width()));
        in.setTop(top.bottom() + 2);
    }
    paintRelief(&p, in, Relief::Recessed, 1);
    p.save(); p.setClipRect(contentRect(in, 1), Qt::IntersectClip);
    kind->paint(p, contentRect(in, 1, 3), view());
    p.restore();
}

TileArea::TileArea(const QJsonArray &tiles, const Squares &grid, int columns, bool editable) : grid_(grid), wanted_(columns), editable_(editable) {
    for (const auto &v : tiles) {
        auto *tile = new Tile(v.toObject(), grid_, this);
        tile->installEventFilter(this);
        connect(tile, &QAbstractButton::clicked, this, [this, tile] { if (!moving_ && !tile->opens().isEmpty()) emit launch(tile->opens()); });
        connect(tile, &ReliefButton::menuRequested, this, [this, tile](const QPoint &p) { emit menuFor(tile, p); });
        tiles_ << tile;
    }
}
QJsonArray TileArea::tiles() const { QJsonArray a; for (auto *t : tiles_) a << t->value; return a; }
bool TileArea::own() const { return std::any_of(tiles_.cbegin(), tiles_.cend(), [](const Tile *t) { return t->value.contains("at"); }); }
void TileArea::arrange() {
    const int around = grid_.align(std::max(grid_.gap, 2 * grid_.step));
    columns_ = std::clamp(grid_.fit(width() - 2 * around), 1, wanted_);
    QList<Wish> w;
    for (auto *t : tiles_) { const QJsonArray p = t->value.value("at").toArray(); w << Wish{t->cells(), p.size() == 2 ? std::optional(QPoint(p[0].toInt(), p[1].toInt())) : std::nullopt}; }
    cells_ = placed(w, columns_, &rows_);
    // The block in the middle, and rather higher than lower. It stays there while tiles are
    // moved, or one that is let go in a new row would not lie where it was let go.
    const int need = 2 * around + (rows_ ? grid_.span(rows_) : 0);
    setMinimumHeight(need);
    const int room = std::max(0, height() - need);
    if (top_ < 0) top_ = editable_ ? grid_.align(room / 3) : 0;        // a list begins at the top
    origin_ = QPoint(grid_.align(std::max(around, (width() - grid_.span(columns_)) / 2)), around + std::min(top_, grid_.align(room)));
    for (qsizetype i = 0; i < tiles_.size(); i++) if (!(moving_ && tiles_[i] == dragged_)) tiles_[i]->setGeometry(at(cells_[i]));
    update();
}
void TileArea::order(Tile *t, int by) {
    const qsizetype from = tiles_.indexOf(t), to = std::clamp<qsizetype>(from + by, 0, tiles_.size() - 1);
    if (from < 0 || from == to) return;
    tiles_.move(from, to); arrange(); emit changed();
}
void TileArea::put(Tile *t, const QRect &wanted) {
    const qsizetype self = tiles_.indexOf(t);
    if (self < 0) return;
    const QSize size(std::min(wanted.width(), columns_), wanted.height());
    const QRect goal(QPoint(std::clamp(wanted.x(), 0, columns_ - size.width()), std::clamp(wanted.y(), 0, 99)), size), before = cells_[self];
    t->value["size"] = QJsonArray{wanted.width(), wanted.height()};
    QList<qsizetype> covered, others;
    for (qsizetype i = 0; i < tiles_.size(); i++) if (i != self) (cells_[i].intersects(goal) ? covered : others) << i;
    if (!own() && (goal.topLeft() == before.topLeft() || !covered.isEmpty())) {
        if (goal.topLeft() != before.topLeft()) tiles_.move(self, covered.first());
    } else {
        QList<Wish> w{{goal.size(), goal.topLeft()}}; const QList<qsizetype> who = QList<qsizetype>{self} + others + covered;
        for (qsizetype i : others) w << Wish{tiles_[i]->cells(), cells_[i].topLeft()};
        for (qsizetype i : std::as_const(covered)) w << Wish{tiles_[i]->cells(), before.topLeft()};
        const QList<QRect> r = placed(w, columns_);
        for (qsizetype i = 0; i < who.size(); i++) tiles_[who[i]]->value["at"] = QJsonArray{r[i].x(), r[i].y()};
    }
    arrange(); emit changed();
}
void TileArea::lineUp() { for (auto *t : tiles_) t->value.remove("at"); arrange(); emit changed(); }
void TileArea::focusNear(Tile *t, int dx, int dy) {
    const QPoint c = t->geometry().center();
    Tile *best = nullptr; int distance = INT_MAX;
    for (auto *o : tiles_) {
        const QPoint d = o->geometry().center() - c;
        const int along = d.x() * dx + d.y() * dy, across = std::abs(d.x() * dy) + std::abs(d.y() * dx);
        if (o != t && o->isEnabled() && along > grid_.side / 3 && along + 2 * across < distance) { distance = along + 2 * across; best = o; }
    }
    if (best) { best->setFocus(Qt::TabFocusReason); emit wantVisible(best->geometry()); }
}
QRect TileArea::under(const Tile *t) const {
    const QPoint p = t->pos() - origin_; const int half = grid_.pitch() / 2;
    const QSize c(std::min(t->cells().width(), columns_), t->cells().height());
    return QRect(QPoint(std::clamp((p.x() + half) / grid_.pitch(), 0, columns_ - c.width()), std::clamp((p.y() + half) / grid_.pitch(), 0, 99)), c);
}
void TileArea::paintEvent(QPaintEvent *e) {
    QPainter p(this); p.fillRect(e->rect(), Theme::current().desktop);
    if (moving_ && dragged_) paintRelief(&p, at(under(dragged_)), Relief::Recessed, ReliefLines, Theme::current().desktop);      // where it would go
}
void TileArea::contextMenuEvent(QContextMenuEvent *e) { if (editable_) emit menuBeside(e->globalPos()); }
bool TileArea::eventFilter(QObject *o, QEvent *e) {
    auto *t = qobject_cast<Tile *>(o);
    if (!t) return false;
    if (e->type() == QEvent::MouseButtonPress && static_cast<QMouseEvent *>(e)->button() == Qt::LeftButton && editable_) { dragged_ = t; grip_ = static_cast<QMouseEvent *>(e)->position().toPoint(); moving_ = false; }
    else if (e->type() == QEvent::MouseMove && dragged_ == t) {
        const QPoint to = static_cast<QMouseEvent *>(e)->position().toPoint();
        if (!moving_ && (to - grip_).manhattanLength() < 8) return false;
        moving_ = true;
        t->raise(); t->move(t->mapToParent(to) - grip_); update();
        emit wantVisible(t->geometry());
        return true;
    } else if (e->type() == QEvent::MouseButtonRelease && dragged_ == t) {
        dragged_ = nullptr;
        if (moving_) {
            const QRect goal = under(t); const qsizetype self = tiles_.indexOf(t);
            t->setDown(false); moving_ = false;
            if (goal.topLeft() != cells_[self].topLeft()) put(t, QRect(goal.topLeft(), t->cells())); else arrange();
            QTimer::singleShot(0, t, [t] { t->update(); });
            return true;
        }
    } else if (e->type() == QEvent::KeyPress) {
        const auto *k = static_cast<QKeyEvent *>(e);
        const int dx = (k->key() == Qt::Key_Right) - (k->key() == Qt::Key_Left), dy = (k->key() == Qt::Key_Down) - (k->key() == Qt::Key_Up);
        if (dx || dy) {
            if (k->modifiers() & Qt::ControlModifier) {
                if (editable_) put(t, QRect(cells_[tiles_.indexOf(t)].topLeft() + QPoint(dx, dy), t->cells()));
                emit wantVisible(t->geometry());
            } else focusNear(t, dx, dy);
            return true;
        }
        if (k->key() == Qt::Key_Escape && moving_) {                 // taken back
            Tile *d = dragged_; dragged_ = nullptr; moving_ = false; d->setDown(false); arrange();
            return true;
        }
        if (k->key() == Qt::Key_PageUp || k->key() == Qt::Key_PageDown) { QCoreApplication::sendEvent(window(), e); return true; }     // what scrolls would take them
        if (k->key() == Qt::Key_Menu) { emit menuFor(t, t->mapToGlobal(t->rect().center())); return true; }
    }
    return false;
}
