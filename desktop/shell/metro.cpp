#include "metro.h"
#include "../config/config.h"
#include "../config/local.h"
#include "../ui/apps.h"
#include "../ui/icons.h"
#include "x11.h"
#include <QApplication>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QProcess>
#include <QScrollArea>
#include <QStackedWidget>
#include <QUrl>
using namespace aios;

Metro::Metro() {
    setWindowFlags(Qt::FramelessWindowHint);
    setWindowTitle("Metro"); setObjectName("metro"); setAttribute(Qt::WA_OpaquePaintEvent);
    auto *l = new QVBoxLayout(this);
    l->setContentsMargins(0, 0, 0, 0); l->setSizeConstraint(QLayout::SetNoConstraint);     // the display decides, not the content
    timer_.setSingleShot(true); leave_.setSingleShot(true);
    connect(&leave_, &QTimer::timeout, this, [this] { if (!QApplication::activeModalWidget() && !QApplication::activePopupWidget() && !isActiveWindow()) hide(); });
    connect(&timer_, &QTimer::timeout, this, &Metro::tick);
    connect(&Telemetry::get(), &Telemetry::sampled, this, [this] {
        if (isVisible()) for (auto *t : pages_.value(page_) ? pages_[page_]->list() : QList<Tile *>()) if (t->kind && t->kind->telemetry) t->refresh();
    });
    connect(qApp, &QGuiApplication::screenRemoved, this, [this](QScreen *s) { if (isVisible() && s == screen_) { fit(); build(); } });
    clock_.start();
    X11::get().place(winId(), "aios-metro", "NORMAL");
}
void Metro::paintEvent(QPaintEvent *e) { QPainter(this).fillRect(e->rect(), Theme::current().desktop); }
// The one that was asked for: where the pointer is, unless the configuration names another.
QScreen *Metro::display() const {
    const QString wanted = config_["display"].toString();
    QScreen *s = nullptr;
    if (wanted == "primary") s = qApp->primaryScreen();
    else for (auto *o : qApp->screens()) if (o->name() == wanted) s = o;
    if (!s) s = QGuiApplication::screenAt(QCursor::pos());
    return s ? s : qApp->primaryScreen();
}
void Metro::fit() {
    if (screen_) screen_->disconnect(this);
    screen_ = display();
    // It changes its size, or is taken away, while Metro is there.
    connect(screen_, &QScreen::geometryChanged, this, [this] { if (isVisible()) { fit(); build(); } });
    const QRect g = screen_->geometry(); const QJsonObject t = config_["tile"].toObject();
    const double by = t["adapt"].toBool() ? std::min(g.width() / 1024.0, g.height() / 768.0) : 1;
    grid_ = Squares::crisp(std::clamp(t["size"].toInt() * by, 48.0, 480.0), t["gap"].toInt() * by, screen_->devicePixelRatio());
    columns_ = config_["columns"].toInt();
    setGeometry(g);
}
void Metro::configure(const QJsonObject &c, const QIcon &mark) { config_ = c; mark_ = mark; if (isVisible()) { fit(); build(); } }
QScrollArea *Metro::scroll(TileArea *area) {
    auto *s = new QScrollArea; s->setWidgetResizable(true); s->setFrameShape(QFrame::NoFrame); s->setFocusPolicy(Qt::NoFocus);
    s->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    s->setWidget(area);
    const int some = grid_.side / 4;
    connect(area, &TileArea::wantVisible, s, [s, some](const QRect &r) { s->ensureVisible(r.center().x(), r.top(), 0, some); s->ensureVisible(r.center().x(), r.bottom(), 0, some); });
    return s;
}
void Metro::build() {
    const int page = page_;
    if (frame_) { layout()->removeWidget(frame_); frame_->hide(); frame_->deleteLater(); }      // the reason may be a click within it
    pages_.clear(); tabs_.clear();
    frame_ = new QWidget(this);
    layout()->addWidget(frame_);
    auto *all = new QVBoxLayout(frame_);
    all->setContentsMargins(0, 0, 0, 0); all->setSpacing(0);
    auto bar = [&] { auto *s = new Surface(Relief::Raised, nullptr, ReliefLines, 4); auto *l = new QHBoxLayout(s); l->setContentsMargins(0, 0, 0, 0); l->setSpacing(4); all->addWidget(s); return l; };
    auto *top = bar();
    auto *mark = new QLabel; mark->setObjectName("metro-logo"); mark->setPixmap(mark_.pixmap(QSize(24, 24), devicePixelRatio())); top->addWidget(mark);
    auto *name = new QLabel("Metro"); name->setFont(Theme::current().font(true, Theme::current().pixels + 3)); top->addWidget(name); top->addSpacing(8);
    auto tab = [&](const QString &name, int index) {
        auto *b = new ReliefButton(name);
        b->setCheckable(true); b->setObjectName("page:" + name); b->setFocusPolicy(Qt::StrongFocus); b->setToolTip(name);
        connect(b, &QAbstractButton::clicked, this, [this, index] { search_->clear(); choose(index); });
        tabs_ << b; top->addWidget(b);
    };
    const QJsonArray list = config_["pages"].toArray();
    stack_ = new QStackedWidget;
    for (int i = 0; i < list.size(); i++) {
        tab(list[i].toObject()["name"].toString(), i);
        auto *area = new TileArea(list[i].toObject()["tiles"].toArray(), grid_, columns_, true);
        connect(area, &TileArea::changed, this, &Metro::save);
        connect(area, &TileArea::launch, this, [this](const QString &id) { hide(); emit launch(id); });
        connect(area, &TileArea::menuFor, this, &Metro::tileMenu);
        connect(area, &TileArea::menuBeside, this, &Metro::pageMenu);
        pages_ << area; stack_->addWidget(scroll(area));
    }
    tab("All applications", int(list.size()));
    top->addStretch(1);
    search_ = new QLineEdit; search_->setObjectName("metro-search"); search_->setPlaceholderText("Search"); search_->setAccessibleName("Search applications"); search_->setMaximumWidth(220); search_->setMinimumWidth(100); search_->setClearButtonEnabled(false);
    connect(search_, &QLineEdit::textChanged, this, &Metro::find);
    connect(search_, &QLineEdit::returnPressed, this, [this] {
        const auto hits = Applications::get().search(search_->text());
        if (!hits.isEmpty() && !search_->text().trimmed().isEmpty()) { const QString id = hits[0]->id; hide(); emit launch(id); }
    });
    top->addWidget(search_, 1);
    all->addWidget(stack_, 1);
    auto *bottom = bar();
    auto action = [&](const QString &text, const QString &name, auto what) { auto *b = new ReliefButton(text); b->setObjectName(name); b->setFocusPolicy(Qt::StrongFocus); connect(b, &QAbstractButton::clicked, this, what); bottom->addWidget(b); };
    action("Start menu", "metro-menu", [this] { hide(); emit startMenuRequested(); });
    action("Tiles and widgets...", "metro-configure", [this] { hide(); emit configureRequested(); });
    action("Restore factory layout", "metro-restore", [this] { restore(); });
    bottom->addStretch(1);
    action("Return to desktop", "metro-close", [this] { hide(); });
    choose(std::min<int>(page, int(list.size())));
}
void Metro::drop() { while (stack_->count() > pages_.size()) { auto *w = stack_->widget(stack_->count() - 1); stack_->removeWidget(w); w->deleteLater(); } }
void Metro::choose(int page) {
    page_ = page;
    for (qsizetype i = 0; i < tabs_.size(); i++) tabs_[i]->setChecked(i == page);
    drop();
    if (page < pages_.size()) stack_->setCurrentIndex(page);
    else fillApplications(category_);
    bool wanted = false;
    if (isVisible() && page < pages_.size()) for (auto *t : pages_[page]->list()) { t->due = 0; wanted |= t->kind && t->kind->telemetry; }
    if (!wanted) Telemetry::get().unsubscribe(this);
    if (isVisible()) tick();
}
// Applications are tiles here too, of the same size as on the pages.
QWidget *Metro::results(const QList<QString> &ids, const QString &none) {
    if (ids.isEmpty()) {
        auto *w = new QWidget; auto *l = new QVBoxLayout(w); auto *s = new Surface(Relief::Raised, nullptr, ReliefLines, 6); auto *in = new QHBoxLayout(s);
        in->setContentsMargins(0, 0, 0, 0); in->addWidget(new QLabel(none)); l->addWidget(s, 0, Qt::AlignTop | Qt::AlignHCenter);
        return w;
    }
    QJsonArray tiles;
    for (const QString &id : ids) tiles << QJsonObject{{"app", id}, {"size", QJsonArray{1, 1}}};
    auto *area = new TileArea(tiles, grid_, 100, false);
    for (auto *t : area->list()) t->setObjectName("result:" + t->opens());
    connect(area, &TileArea::launch, this, [this](const QString &id) { hide(); emit launch(id); });
    connect(area, &TileArea::menuFor, this, [this](Tile *t, const QPoint &p) { applicationMenu(t->opens(), p); });
    return scroll(area);
}
void Metro::fillApplications(const QString &category) {
    const auto groups = Applications::get().byCategory();
    category_ = category;
    auto *w = new QWidget; auto *row = new QHBoxLayout(w);
    row->setContentsMargins(0, 0, 0, 0); row->setSpacing(0);
    auto *side = new Surface(Relief::Raised, nullptr, ReliefLines, 4); auto *names = new QVBoxLayout(side); names->setContentsMargins(0, 0, 0, 0); names->setSpacing(2);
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
    row->addWidget(side); row->addWidget(results(ids, "Nothing here"), 1);
    stack_->addWidget(w); stack_->setCurrentWidget(w);
}
void Metro::find(const QString &words) {
    if (words.trimmed().isEmpty()) return choose(page_);
    drop();
    QList<QString> ids;
    for (auto *e : Applications::get().search(words)) ids << e->id;
    auto *w = results(ids, "No application matches");
    stack_->addWidget(w); stack_->setCurrentWidget(w);
}
void Metro::open(const QString &page, bool search) {
    Applications::fresh();
    fit();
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
        if (t->due <= now) { if (!qstrcmp(t->kind->name, "service")) askService(t); t->refresh(); t->due = now + t->interval; }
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
    const QJsonObject before = config_;
    QJsonArray list = config_["pages"].toArray();
    for (qsizetype i = 0; i < pages_.size(); i++) { QJsonObject p = list[i].toObject(); p["tiles"] = pages_[i]->tiles(); list[i] = p; }
    config_["pages"] = list;
    if (Config::factory()) return;           // applies to this session only
    QString error;
    if (Config::setUser("metro", "pages", list, &error)) { Config::markGood("metro"); return; }
    config_ = before;                        // what is seen is what is in the file
    QTimer::singleShot(0, this, [this] { if (isVisible()) build(); });
    emit failed(error);
}
// The tiles of one page, changed from outside of it.
void Metro::change(int page, const std::function<void(QJsonArray &)> &how) {
    QJsonArray list = config_["pages"].toArray(); QJsonObject p = list[page].toObject(); QJsonArray tiles = p["tiles"].toArray();
    how(tiles);
    p["tiles"] = tiles; list[page] = p; config_["pages"] = list;
    build(); save();
}
void Metro::restore() {
    QMessageBox q(QMessageBox::NoIcon, "Metro", "Put the factory tiles and pages back?\nYour layout is kept as a backup.", QMessageBox::Yes | QMessageBox::No, this);
    q.setDefaultButton(QMessageBox::No);
    if (q.exec() != QMessageBox::Yes) return;
    QString kept, error;
    if (!Config::factory() && !Config::reset("metro", &kept, &error)) { emit failed(error); return; }
    page_ = 0;
    configure(Config::load("metro").value, mark_);
    Config::markGood("metro");
}
void Metro::tileMenu(Tile *t, const QPoint &p) {
    TileArea *area = pages_[page_];
    const int index = int(area->list().indexOf(t));
    QMenu m(this);
    if (!t->opens().isEmpty()) { m.addAction("&Open", [this, t] { const QString id = t->opens(); hide(); emit launch(id); }); m.addSeparator(); }
    QMenu *size = m.addMenu("&Size");
    for (const QSize &s : {QSize(1, 1), QSize(2, 1), QSize(1, 2), QSize(2, 2), QSize(3, 2), QSize(4, 2)}) {
        if (s.width() > columns_) continue;
        QAction *a = size->addAction(QString("%1 by %2").arg(s.width()).arg(s.height()), this, [this, area, t, s] {
            area->put(t, QRect(area->cellsOf(t).topLeft(), s)); build();        // another picture, other letters
        });
        a->setCheckable(true); a->setChecked(t->cells() == s);
    }
    if (!area->own()) {
        m.addAction("Move &back", [area, t] { area->order(t, -1); });
        m.addAction("Move &forward", [area, t] { area->order(t, 1); });
    } else m.addAction("&Line up all tiles", [area] { area->lineUp(); });
    QMenu *to = m.addMenu("Move to &page");
    for (qsizetype i = 0; i < pages_.size(); i++) if (i != page_) to->addAction(tabs_[i]->text(), this, [this, index, i] {
        QJsonArray list = config_["pages"].toArray();
        QJsonObject from = list[page_].toObject(); QJsonArray a = from["tiles"].toArray(); QJsonObject tile = a[index].toObject();
        tile.remove("at"); a.removeAt(index); from["tiles"] = a; list[page_] = from; config_["pages"] = list;
        change(int(i), [&](QJsonArray &b) { b << tile; });
    });
    to->setEnabled(pages_.size() > 1);
    m.addSeparator();
    m.addAction(t->kind ? "&Remove widget" : "&Unpin", this, [this, index] { change(page_, [index](QJsonArray &a) { a.removeAt(index); }); });
    m.exec(p);
}
// On the background of a page.
void Metro::pageMenu(const QPoint &p) {
    QMenu m(this); m.setObjectName("metro-page-menu");
    QMenu *add = m.addMenu("&Add widget");
    for (const auto &k : widgetKinds()) add->addAction(k.title, this, [this, &k] {
        const QSize s = usualSize(k);
        change(page_, [&](QJsonArray &a) { a << QJsonObject{{"widget", k.name}, {"size", QJsonArray{std::min(s.width(), columns_), s.height()}}, {"interval_ms", std::max(k.shortest, 2000)}}; });
    });
    m.addAction("&Line up all tiles", [this] { pages_[page_]->lineUp(); })->setEnabled(pages_[page_]->own());
    m.addSeparator();
    m.addAction("&Tiles and widgets...", [this] { hide(); emit configureRequested(); });
    m.addAction("&Return to desktop", [this] { hide(); });
    m.exec(p);
}
void Metro::applicationMenu(const QString &id, const QPoint &p) {
    QMenu m(this);
    m.addAction("&Open", [this, id] { hide(); emit launch(id); });
    QMenu *pin = m.addMenu("&Pin to page");
    const QJsonArray list = config_["pages"].toArray();
    for (int i = 0; i < list.size(); i++) pin->addAction(list[i].toObject()["name"].toString(), this, [this, id, i] {
        const QString words = search_->text();
        change(i, [&](QJsonArray &a) { a << QJsonObject{{"app", id}, {"size", QJsonArray{1, 1}}}; });
        if (!words.isEmpty()) search_->setText(words);
    });
    m.exec(p);
}
