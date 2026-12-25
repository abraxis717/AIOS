#include "metro.h"
#include "../config/config.h"
#include "../config/local.h"
#include "../ui/apps.h"
#include "../ui/icons.h"
#include "x11.h"
#include <QApplication>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QProcess>
#include <QScreen>
#include <QScrollArea>
#include <QStackedWidget>
#include <QUrl>
using namespace aios;

Tile::Tile(const QJsonObject &v, QWidget *parent) : ReliefButton({}, parent, Relief::Raised), value(v) {
    setFocusPolicy(Qt::StrongFocus);
    if (v.contains("widget")) {
        kind = widgetKind(v["widget"].toString());
        interval = std::max(kind ? kind->shortest : 1000, v["interval_ms"].toInt());
        setObjectName("tile:" + v["widget"].toString()); setAccessibleName(kind ? kind->title : v["widget"].toString());
        return;
    }
    const QString id = v["app"].toString();
    const DesktopEntry *e = Applications::get().find(id);
    setText(e ? e->name : id.chopped(8)); setAccessibleName(text());
    setEnabled(e); setToolTip(e ? e->comment : "Not installed");
    setIcon(aios::icon(e ? e->icon : QString())); setObjectName("tile:" + id);
    const int side = std::min(cells().width(), cells().height()) > 1 ? 48 : 24;
    setIconSize(QSize(side, side)); setStacked(true);
}
QSize Tile::cells() const { const QJsonArray a = value["size"].toArray(); return a.size() == 2 ? QSize(a[0].toInt(), a[1].toInt()) : QSize(1, 1); }
QString Tile::opens() const { return kind ? QString(kind->opens) : value["app"].toString(); }
void Tile::paintContent(QPainter &p, const QRect &in) {
    if (!kind) return ReliefButton::paintContent(p, in);
    // What a widget shows lies in a recessed surface within the raised tile.
    paintRelief(&p, in, Relief::Recessed, 1);
    p.save(); p.setClipRect(contentRect(in, 1), Qt::IntersectClip);
    kind->paint(p, contentRect(in, 1, 3), Telemetry::get().last(), service);
    p.restore();
}

TileArea::TileArea(const QJsonObject &c, int page, QWidget *parent) : QWidget(parent) {
    const QJsonObject t = c["tile"].toObject();
    cellWidth_ = t["width"].toInt(); cellHeight_ = t["height"].toInt(); gap_ = t["gap"].toInt();
    for (const auto &v : c["pages"].toArray()[page].toObject()["tiles"].toArray()) {
        auto *tile = new Tile(v.toObject(), this);
        tile->installEventFilter(this);
        connect(tile, &QAbstractButton::clicked, this, [this, tile] { if (!moving_ && !tile->opens().isEmpty()) emit launch(tile->opens()); });
        connect(tile, &ReliefButton::menuRequested, this, [this, tile](const QPoint &p) { emit menuFor(tile, p); });
        tiles_ << tile;
    }
}
QJsonArray TileArea::tiles() const { QJsonArray a; for (auto *t : tiles_) a << t->value; return a; }
QList<QRect> TileArea::flow(int width, int *rows) const {
    // In order, each at the first free place.
    int columns = std::max(1, (width - gap_ + gap_) / (cellWidth_ + gap_)), last = 0;
    for (auto *t : tiles_) columns = std::max(columns, t->cells().width());
    QSet<QPair<int, int>> used; QList<QRect> r;
    for (auto *t : tiles_) {
        const QSize s = t->cells();
        for (int i = 0;; i++) {
            const int x = i % columns, y = i / columns;
            bool free = x + s.width() <= columns;
            for (int dy = 0; free && dy < s.height(); dy++) for (int dx = 0; free && dx < s.width(); dx++) free = !used.contains({x + dx, y + dy});
            if (!free) continue;
            for (int dy = 0; dy < s.height(); dy++) for (int dx = 0; dx < s.width(); dx++) used.insert({x + dx, y + dy});
            r << QRect(gap_ + x * (cellWidth_ + gap_), gap_ + y * (cellHeight_ + gap_), s.width() * (cellWidth_ + gap_) - gap_, s.height() * (cellHeight_ + gap_) - gap_);
            last = std::max(last, y + s.height());
            break;
        }
    }
    *rows = last;
    return r;
}
int TileArea::heightFor(int width) const { int rows; flow(width - gap_, &rows); return gap_ + rows * (cellHeight_ + gap_); }
void TileArea::arrange() {
    int rows; const QList<QRect> r = flow(width() - gap_, &rows);
    for (qsizetype i = 0; i < tiles_.size(); i++) if (!(moving_ && tiles_[i] == dragged_)) tiles_[i]->setGeometry(r[i]);
    setMinimumHeight(gap_ + rows * (cellHeight_ + gap_));
}
void TileArea::moveTile(Tile *t, qsizetype to) {
    const qsizetype from = tiles_.indexOf(t);
    to = std::clamp<qsizetype>(to, 0, tiles_.size() - 1);
    if (from == to || from < 0) return;
    tiles_.move(from, to);
    arrange();
}
void TileArea::focusNear(Tile *t, int dx, int dy) {
    const QPoint c = t->geometry().center();
    Tile *best = nullptr; int distance = INT_MAX;
    for (auto *o : tiles_) {
        const QPoint d = o->geometry().center() - c;
        const int along = d.x() * dx + d.y() * dy, across = std::abs(d.x() * dy) + std::abs(d.y() * dx);
        if (o != t && o->isEnabled() && along > cellHeight_ / 3 && along + 2 * across < distance) { distance = along + 2 * across; best = o; }
    }
    if (best) best->setFocus(Qt::TabFocusReason);
}
bool TileArea::eventFilter(QObject *o, QEvent *e) {
    auto *t = qobject_cast<Tile *>(o);
    if (!t) return false;
    if (e->type() == QEvent::MouseButtonPress && static_cast<QMouseEvent *>(e)->button() == Qt::LeftButton) { dragged_ = t; grip_ = static_cast<QMouseEvent *>(e)->position().toPoint(); moving_ = false; }
    else if (e->type() == QEvent::MouseMove && dragged_ == t) {
        const QPoint at = static_cast<QMouseEvent *>(e)->position().toPoint();
        if (!moving_ && (at - grip_).manhattanLength() < 8) return false;
        moving_ = true;
        t->raise();
        const QPoint place = t->mapToParent(at);
        t->move(place - grip_);
        for (qsizetype i = 0; i < tiles_.size(); i++) if (tiles_[i] != t && tiles_[i]->geometry().contains(place)) { moveTile(t, i); break; }
        return true;
    } else if (e->type() == QEvent::MouseButtonRelease && dragged_ == t) {
        dragged_ = nullptr;
        if (moving_) { t->setDown(false); arrange(); moving_ = false; arrange(); emit changed(); return true; }
    } else if (e->type() == QEvent::KeyPress) {
        const auto *k = static_cast<QKeyEvent *>(e);
        const int dx = (k->key() == Qt::Key_Right) - (k->key() == Qt::Key_Left), dy = (k->key() == Qt::Key_Down) - (k->key() == Qt::Key_Up);
        if (dx || dy) {
            if (k->modifiers() & Qt::ControlModifier) { moveTile(t, tiles_.indexOf(t) + dx + dy); emit changed(); }
            else focusNear(t, dx, dy);
            return true;
        }
        if (k->key() == Qt::Key_Return || k->key() == Qt::Key_Enter) { t->click(); return true; }
        if (k->key() == Qt::Key_Menu) { emit menuFor(t, t->mapToGlobal(t->rect().center())); return true; }
    }
    return false;
}

Metro::Metro() {
    setWindowFlags(Qt::FramelessWindowHint);
    setWindowTitle("Metro"); setObjectName("metro");
    auto *l = new QVBoxLayout(this);
    l->setContentsMargins(0, 0, 0, 0);
    timer_.setSingleShot(true); leave_.setSingleShot(true);
    connect(&leave_, &QTimer::timeout, this, [this] { if (!QApplication::activeModalWidget() && !QApplication::activePopupWidget() && !isActiveWindow()) hide(); });
    connect(&timer_, &QTimer::timeout, this, &Metro::tick);
    connect(&Telemetry::get(), &Telemetry::sampled, this, [this] {
        if (isVisible()) for (auto *t : pages_.value(page_) ? pages_[page_]->list() : QList<Tile *>()) if (t->kind && t->kind->telemetry) t->update();
    });
    clock_.start();
    X11::get().place(winId(), "aios-metro", "NORMAL");
}
void Metro::configure(const QJsonObject &c) { config_ = c; if (isVisible()) build(); }
void Metro::build() {
    const int page = page_;
    delete frame_;
    pages_.clear(); tabs_.clear();
    frame_ = new Surface(Relief::Raised, this, ReliefLines, 6);
    layout()->addWidget(frame_);
    auto *all = new QVBoxLayout(frame_);
    all->setContentsMargins(0, 0, 0, 0); all->setSpacing(6);
    auto *top = new QHBoxLayout; top->setSpacing(3);
    auto tab = [&](const QString &name, int index) {
        auto *b = new ReliefButton(name);
        b->setCheckable(true); b->setObjectName("page:" + name); b->setFocusPolicy(Qt::StrongFocus);
        connect(b, &QAbstractButton::clicked, this, [this, index] { search_->clear(); choose(index); });
        tabs_ << b; top->addWidget(b);
    };
    const QJsonArray list = config_["pages"].toArray();
    stack_ = new QStackedWidget;
    for (int i = 0; i < list.size(); i++) {
        tab(list[i].toObject()["name"].toString(), i);
        auto *scroll = new QScrollArea; scroll->setWidgetResizable(true); scroll->setFrameShape(QFrame::StyledPanel);
        scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        auto *area = new TileArea(config_, i, nullptr);
        connect(area, &TileArea::changed, this, &Metro::save);
        connect(area, &TileArea::launch, this, [this](const QString &id) { hide(); emit launch(id); });
        connect(area, &TileArea::menuFor, this, &Metro::tileMenu);
        scroll->setWidget(area); pages_ << area; stack_->addWidget(scroll);
    }
    tab("All applications", int(list.size()));
    top->addStretch(1);
    search_ = new QLineEdit; search_->setObjectName("metro-search"); search_->setPlaceholderText("Search"); search_->setFixedWidth(180); search_->setClearButtonEnabled(false);
    connect(search_, &QLineEdit::textChanged, this, &Metro::find);
    connect(search_, &QLineEdit::returnPressed, this, [this] {
        const auto hits = Applications::get().search(search_->text());
        if (!hits.isEmpty() && !search_->text().trimmed().isEmpty()) { const QString id = hits[0]->id; hide(); emit launch(id); }
    });
    top->addWidget(search_);
    all->addLayout(top); all->addWidget(stack_, 1);
    auto *bottom = new QHBoxLayout; bottom->setSpacing(6);
    auto action = [&](const QString &text, const QString &name, auto what) { auto *b = new ReliefButton(text); b->setObjectName(name); b->setFocusPolicy(Qt::StrongFocus); connect(b, &QAbstractButton::clicked, this, what); bottom->addWidget(b); };
    action("Tiles and widgets...", "metro-configure", [this] { hide(); emit configureRequested(); });
    action("Restore factory layout", "metro-restore", [this] { restore(); });
    bottom->addStretch(1);
    action("Return to desktop", "metro-close", [this] { hide(); });
    all->addLayout(bottom);
    choose(std::min<int>(page, int(list.size())));
}
void Metro::choose(int page) {
    page_ = page;
    for (qsizetype i = 0; i < tabs_.size(); i++) tabs_[i]->setChecked(i == page);
    while (stack_->count() > pages_.size()) { auto *w = stack_->widget(stack_->count() - 1); stack_->removeWidget(w); w->deleteLater(); }
    if (page < pages_.size()) stack_->setCurrentIndex(page);
    else fillApplications(category_);
    bool wanted = false;
    if (isVisible() && page < pages_.size()) for (auto *t : pages_[page]->list()) { t->due = 0; wanted |= t->kind && t->kind->telemetry; }
    if (!wanted) Telemetry::get().unsubscribe(this);
    if (isVisible()) tick();
}
QWidget *Metro::results(const QList<QString> &ids, const QString &none) {
    auto *scroll = new QScrollArea; scroll->setWidgetResizable(true); scroll->setFrameShape(QFrame::StyledPanel); scroll->setFocusPolicy(Qt::NoFocus);
    auto *box = new QWidget; auto *grid = new QGridLayout(box);
    grid->setContentsMargins(6, 6, 6, 6); grid->setSpacing(2); grid->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    const int columns = std::max(1, (width() - 190) / 210);
    for (qsizetype i = 0; i < ids.size(); i++) {
        const DesktopEntry *e = Applications::get().find(ids[i]);
        if (!e) continue;
        auto *b = new ReliefButton(e->name, nullptr, Relief::Flat);
        b->setIcon(icon(e->icon)); b->setIconSize(QSize(24, 24)); b->setFixedSize(200, 32); b->setToolTip(e->comment); b->setObjectName("result:" + e->id); b->setFocusPolicy(Qt::StrongFocus);
        const QString id = e->id;
        connect(b, &QAbstractButton::clicked, this, [this, id] { hide(); emit launch(id); });
        connect(b, &ReliefButton::menuRequested, this, [this, id](const QPoint &p) { applicationMenu(id, p); });
        grid->addWidget(b, int(i) / columns, int(i) % columns);
    }
    if (ids.isEmpty()) { auto *l = new ReliefButton(none, nullptr, Relief::Flat); l->setEnabled(false); grid->addWidget(l, 0, 0); }
    scroll->setWidget(box);
    return scroll;
}
void Metro::fillApplications(const QString &category) {
    const auto groups = Applications::get().byCategory();
    category_ = category;
    auto *w = new QWidget; auto *row = new QHBoxLayout(w);
    row->setContentsMargins(0, 0, 0, 0); row->setSpacing(6);
    auto *names = new QVBoxLayout; names->setSpacing(2);
    QList<QString> ids;
    auto add = [&](const QString &name, const QString &label) {
        auto *b = new ReliefButton(label, nullptr, Relief::Flat);
        b->setCheckable(true); b->setChecked(name == category_); b->setFixedWidth(130); b->setObjectName("category:" + label); b->setFocusPolicy(Qt::StrongFocus);
        connect(b, &QAbstractButton::clicked, this, [this, name] { category_ = name; choose(int(pages_.size())); });
        names->addWidget(b);
    };
    add({}, "Everything");
    for (const auto &g : groups) { add(g.first, g.first); if (g.first == category_) for (auto *e : g.second) ids << e->id; }
    if (category_.isEmpty()) for (auto *e : Applications::get().visible()) ids << e->id;
    names->addStretch(1);
    row->addLayout(names); row->addWidget(results(ids, "Nothing here"), 1);
    stack_->addWidget(w); stack_->setCurrentWidget(w);
}
void Metro::find(const QString &words) {
    if (words.trimmed().isEmpty()) return choose(page_);
    while (stack_->count() > pages_.size()) { auto *w = stack_->widget(stack_->count() - 1); stack_->removeWidget(w); w->deleteLater(); }
    QList<QString> ids;
    for (auto *e : Applications::get().search(words)) ids << e->id;
    auto *w = results(ids, "No application matches");
    stack_->addWidget(w); stack_->setCurrentWidget(w);
}
void Metro::open(const QString &page, bool search) {
    Applications::fresh();
    const QRect g = qApp->primaryScreen()->geometry(), free = qApp->primaryScreen()->availableGeometry();
    if (config_["mode"] == "fullscreen") setGeometry(g);
    else {                                   // above the taskbar, as wide as six cells or more
        const QJsonObject t = config_["tile"].toObject();
        const int w = std::min(free.width(), std::max(560, 7 * (t["width"].toInt() + t["gap"].toInt()) + 40)), h = std::min(free.height(), 6 * (t["height"].toInt() + t["gap"].toInt()) + 90);
        const int bottom = std::min(free.bottom(), g.bottom());
        setGeometry(g.left(), bottom - h + 1, w, h);
    }
    build();
    const QJsonArray list = config_["pages"].toArray();
    for (int i = 0; i < list.size(); i++) if (list[i].toObject()["name"].toString() == page) page_ = i;
    if (page == "All applications") page_ = int(list.size());
    show(); raise(); activateWindow();
    choose(page_);
    if (search) search_->setFocus();
    else if (page_ < pages_.size() && !pages_[page_]->list().isEmpty()) pages_[page_]->list().first()->setFocus();
    emit opened();
}
// The window manager may hide and show the window too, already when it frames it:
// that pauses the measurements, but closes nothing.
void Metro::showEvent(QShowEvent *e) {
    if (e->spontaneous()) tick();
    else X11::get().place(winId(), "aios-metro", "NORMAL");
}
void Metro::hideEvent(QHideEvent *e) {
    timer_.stop(); leave_.stop(); Telemetry::get().unsubscribe(this);
    if (!e->spontaneous()) emit closed();
}
bool Metro::event(QEvent *e) {
    // Gone when another window is chosen, but not for its own menus and questions.
    if (e->type() == QEvent::WindowActivate) leave_.stop();
    if (e->type() == QEvent::WindowDeactivate && isVisible()) leave_.start(50);
    return QWidget::event(e);
}
void Metro::keyPressEvent(QKeyEvent *e) {
    if (e->key() == Qt::Key_Escape) { if (search_->text().isEmpty()) hide(); else search_->clear(); }
    else if (e->key() == Qt::Key_PageDown || e->key() == Qt::Key_PageUp) { search_->clear(); choose(int((page_ + (e->key() == Qt::Key_PageDown ? 1 : tabs_.size() - 1)) % tabs_.size())); tabs_[page_]->setFocus(Qt::TabFocusReason); }
    else if (!e->text().isEmpty() && e->text()[0].isPrint() && !search_->hasFocus()) { search_->setFocus(); search_->setText(e->text()); }   // typing searches
    else QWidget::keyPressEvent(e);
}
void Metro::tick() {
    // One timer for all tiles of the visible page; it rests while Metro is closed.
    if (!isVisible() || page_ >= pages_.size()) return;
    const qint64 now = clock_.elapsed();
    qint64 next = now + 3600000; int telemetry = 0;
    for (auto *t : pages_[page_]->list()) {
        if (!t->kind) continue;
        if (t->kind->telemetry) { telemetry = telemetry ? std::min(telemetry, t->interval) : t->interval; continue; }
        if (t->due <= now) { if (!qstrcmp(t->kind->name, "service")) askService(t); t->update(); t->due = now + t->interval; }
        next = std::min(next, t->due);
    }
    if (telemetry) Telemetry::get().subscribe(this, telemetry);
    timer_.start(int(next - now));
}
void Metro::askService(Tile *t) {
    const QString endpoint = at(Config::load("chat").value, "service.endpoint").toString();
    if (endpoint.isEmpty()) { t->service = "not configured"; return; }
    auto show = [t](const QString &s) { if (t->service != s) { t->service = s; t->update(); } };
    if (t->service == "not configured") t->service = "asking...";
    // Only whether something listens; nothing is sent.
    auto tell = [show](bool listens) { show(listens ? "reachable" : "does not answer"); };
    if (endpoint.startsWith("unix:")) { localProbe(endpoint.section(':', 1, 1), 3000, t, tell); return; }
    if (endpoint.startsWith("service:")) { localProbe(qEnvironmentVariable("XDG_RUNTIME_DIR") + "/aios/services/" + endpoint.section(':', 1) + ".sock", 3000, t, tell); return; }
    const QUrl u(endpoint);
    if (localProbe(u.host(), u.port(u.scheme() == "https" ? 443 : 80), 3000, t, tell)) return;
    // A name of another computer: finding it is left to the chat's own tool.
    auto *p = new QProcess(t);
    connect(p, &QProcess::finished, t, [tell, p](int code) { tell(!code); p->deleteLater(); });
    connect(p, &QProcess::errorOccurred, t, [tell, p](QProcess::ProcessError e) { if (e == QProcess::FailedToStart) { tell(false); p->deleteLater(); } });
    p->start("aios-chatctl", {"test"});
}
void Metro::save() {
    QJsonArray list = config_["pages"].toArray();
    for (qsizetype i = 0; i < pages_.size(); i++) { QJsonObject p = list[i].toObject(); p["tiles"] = pages_[i]->tiles(); list[i] = p; }
    config_["pages"] = list;
    if (Config::factory()) return;           // applies to this session only
    QString error;
    if (Config::setUser("metro", "pages", list, &error)) Config::markGood("metro");
    else emit failed(error);
}
void Metro::restore() {
    QMessageBox q(QMessageBox::NoIcon, "Metro", "Put the factory tiles and pages back?\nYour layout is kept as a backup.", QMessageBox::Yes | QMessageBox::No, this);
    q.setDefaultButton(QMessageBox::No);
    if (q.exec() != QMessageBox::Yes) return;
    QString kept, error;
    if (!Config::factory() && !Config::reset("metro", &kept, &error)) { emit failed(error); return; }
    page_ = 0;
    configure(Config::load("metro").value);
    Config::markGood("metro");
}
void Metro::tileMenu(Tile *t, const QPoint &p) {
    TileArea *area = pages_[page_];
    QMenu m(this);
    if (!t->opens().isEmpty()) { m.addAction("&Open", [this, t] { const QString id = t->opens(); hide(); emit launch(id); }); m.addSeparator(); }
    QMenu *size = m.addMenu("&Size");
    for (const QSize &s : {QSize(1, 1), QSize(2, 1), QSize(2, 2), QSize(3, 2), QSize(4, 2)}) {
        QAction *a = size->addAction(QString("%1 by %2").arg(s.width()).arg(s.height()), [this, t, s] { t->value["size"] = QJsonArray{s.width(), s.height()}; save(); build(); choose(page_); });
        a->setCheckable(true); a->setChecked(t->cells() == s);
    }
    m.addAction("Move &back", [this, area, t] { area->moveTile(t, area->list().indexOf(t) - 1); save(); });
    m.addAction("Move &forward", [this, area, t] { area->moveTile(t, area->list().indexOf(t) + 1); save(); });
    QMenu *to = m.addMenu("Move to &page");
    for (qsizetype i = 0; i < pages_.size(); i++) if (i != page_) to->addAction(tabs_[i]->text(), [this, t, i] {
        QJsonArray list = config_["pages"].toArray();
        QJsonObject from = list[page_].toObject(), target = list[i].toObject(); QJsonArray a = pages_[page_]->tiles(), b = target["tiles"].toArray();
        a.removeAt(pages_[page_]->list().indexOf(t)); b << t->value;
        from["tiles"] = a; target["tiles"] = b; list[page_] = from; list[i] = target; config_["pages"] = list;
        build(); save(); choose(page_);
    });
    to->setEnabled(pages_.size() > 1);
    m.addSeparator();
    m.addAction(t->kind ? "&Remove widget" : "&Unpin", [this, area, t] {
        QJsonArray list = config_["pages"].toArray(); QJsonObject q = list[page_].toObject(); QJsonArray a = area->tiles();
        a.removeAt(area->list().indexOf(t)); q["tiles"] = a; list[page_] = q; config_["pages"] = list;
        build(); save(); choose(page_);
    });
    m.exec(p);
}
void Metro::applicationMenu(const QString &id, const QPoint &p) {
    QMenu m(this);
    m.addAction("&Open", [this, id] { hide(); emit launch(id); });
    QMenu *pin = m.addMenu("&Pin to page");
    const QJsonArray list = config_["pages"].toArray();
    for (int i = 0; i < list.size(); i++) pin->addAction(list[i].toObject()["name"].toString(), [this, id, i] {
        QJsonArray l = config_["pages"].toArray(); QJsonObject q = l[i].toObject(); QJsonArray a = q["tiles"].toArray();
        a << QJsonObject{{"app", id}, {"size", QJsonArray{1, 1}}};
        q["tiles"] = a; l[i] = q; config_["pages"] = l;
        const QString words = search_->text();
        build(); save(); choose(page_); if (!words.isEmpty()) search_->setText(words);
    });
    m.exec(p);
}
