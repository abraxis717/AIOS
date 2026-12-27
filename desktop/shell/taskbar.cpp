#include <QSizePolicy>
#include "taskbar.h"
#include <QFont>
#include "../ui/apps.h"
#include "../ui/calendar.h"
#include "../ui/icons.h"
#include "x11.h"
#include <QContextMenuEvent>
#include <QDateTime>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QLocale>
#include <QMenu>
#include <QScreen>
using namespace aios;

QString Clock::format(const QJsonObject &c) {
    if (!c["format"].toString().isEmpty()) return c["format"].toString();
    const bool twelve = c["hours"].toInt() == 12;
    return QString(c["date"].toBool() ? "ddd d MMM  " : "") + (twelve ? "h:mm" : "HH:mm") + (c["seconds"].toBool() ? ":ss" : "") + (twelve ? " AP" : "");
}
Clock::Clock(const QJsonObject &c) : ReliefButton({}, nullptr, Relief::Recessed), format_(format(c)) {
    seconds_ = format_.contains('s');
    setLines(1); setAlignment(Qt::AlignHCenter); setAccessibleName("Clock");
    QFont clockFont("Liberation Sans");
    clockFont.setPixelSize(11);
    clockFont.setWeight(QFont::Normal);
    clockFont.setStyleStrategy(QFont::NoAntialias);
    clockFont.setHintingPreference(QFont::PreferFullHinting);
    setTextFont(clockFont);
    setBold(false);

    timer_.setSingleShot(true); timer_.setTimerType(Qt::PreciseTimer);
    connect(&timer_, &QTimer::timeout, this, &Clock::tick);
    tick();
}
void Clock::tick() {
    const QDateTime now = QDateTime::currentDateTime();
    const QString t = QLocale().toString(now, format_);
    if (t != text()) { setText(t); updateGeometry(); }
    setToolTip(QLocale().toString(now.date(), QLocale::LongFormat));
    // Wakes up when the shown text changes next, not more often.
    const int ms = now.time().msecsSinceStartOfDay();
    timer_.start(seconds_ ? 1000 - ms % 1000 + 1 : std::min(60000 - ms % 60000 + 1, 30000));
}
Taskbar::Taskbar(const QJsonObject &config) : config_(config["taskbar"].toObject()), height_(config_["height"].toInt()) {
    setWindowFlags(Qt::FramelessWindowHint);
    setWindowTitle("Taskbar"); setObjectName("taskbar");
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    bar_ = new Surface(Relief::Raised, this, 1, 1);
    outer->addWidget(bar_);
    auto *row = new QHBoxLayout(bar_);
    row->setContentsMargins(0, 0, 0, 0); row->setSpacing(3);
    const int side = height_ - 4, small = std::max(16, side - 8);
    bool stretched = false;
    for (const auto &v : config_["order"].toArray()) {
        const QString kind = v.toString();
        if (kind == "start") {
            const QJsonObject s = config["start"].toObject();
            start_ = new ReliefButton(s["label"].toString());
            start_->setObjectName("start"); start_->setBold(false); start_->setAccessibleName("Start");
            const int startIconSide =
                std::max(1, qRound(small * 0.95));
            start_->setIcon(
                markIcon(s["logo"].toString(), startIconSide));
            start_->setIconSize(
                QSize(startIconSide, startIconSide));
            start_->setCheckable(false);
            connect(start_, &QAbstractButton::clicked, this, &Taskbar::startRequested);
            start_->setFixedHeight(side);
            start_->setMinimumWidth(
                qMax(start_->sizeHint().width() + 16,
                     side * 3));
            start_->setSizePolicy(
                QSizePolicy::Minimum, QSizePolicy::Fixed);
            row->addWidget(start_);
        } else if (kind == "quick") {
            auto *box = new QWidget; auto *in = new QHBoxLayout(box);
            in->setContentsMargins(0, 0, 0, 0); in->setSpacing(1);
            for (const auto &e : config_["quick_launch"].toArray()) if (auto *b = quick(e.toString(), side)) { b->setRest(Relief::Flat); in->addWidget(b); }
            if (in->count()) row->addWidget(box); else delete box;
        } else if (kind == "tasks") {
            tasks_ = new QWidget; tasks_->setObjectName("tasks");
            taskRow_ = new QHBoxLayout(tasks_);
            taskRow_->setContentsMargins(0, 0, 0, 0); taskRow_->setSpacing(3); taskRow_->addStretch(0);
            row->addWidget(tasks_, 1);
            stretched = true;
        } else if (kind == "tray") {
            auto *t = new Tray(small); t->setObjectName("tray");
            row->addWidget(t, 0, Qt::AlignVCenter);
        } else if (kind == "network" || kind == "settings") {
            const QString id = kind == "network"
                ? "aios-network.desktop"
                : "aios-settings.desktop";
            if (auto *b = quick(id, side)) {
                b->setObjectName(kind);
                const QString asset = kind == "settings"
                    ? "/usr/share/icons/hicolor/24x24/apps/aios-settings.png"
                    : "/usr/share/icons/AdwaitaLegacy/24x24/places/network-workgroup.png";

                const QIcon packaged(asset);
                if (!packaged.isNull())
                    b->setIcon(packaged);

                const int iconSide = std::min(24, side - 6);
                b->setIconSize(QSize(iconSide, iconSide));

                row->addWidget(b);
            }
        } else if (kind == "clock") {
            clock_ = new Clock(config["clock"].toObject());
            clock_->setObjectName("clock"); clock_->setFixedHeight(side);
            connect(clock_, &QAbstractButton::clicked, this, &Taskbar::showCalendar);
            row->addWidget(clock_);
        } else if (kind == "chat") {
            if (auto *b = quick(config_["chat"].toString(), side)) { b->setObjectName("chat"); row->addWidget(b); }
        }
    }
    if (!stretched) row->addStretch(1);
    X11 &x = X11::get();
    connect(&x, &X11::windowsChanged, this, &Taskbar::refreshWindows);
    connect(qApp->primaryScreen(), &QScreen::geometryChanged, this, &Taskbar::place);
    connect(qApp, &QGuiApplication::primaryScreenChanged, this, &Taskbar::place);
    x.place(winId(), "aios-taskbar", "DOCK");
    place();
    refreshWindows();
}
ReliefButton *Taskbar::quick(const QString &id, int side) {
    const DesktopEntry *e = Applications::get().find(id);
    if (!e) return nullptr;                  // not installed: no button that does nothing
    auto *b = new ReliefButton;
    b->setIcon(icon(e->icon)); b->setIconSize(QSize(16, 16)); b->setFixedSize(side, side);
    b->setToolTip(e->name); b->setAccessibleName(e->name); b->setObjectName("quick:" + id);
    connect(b, &QAbstractButton::clicked, this, [this, id] { emit launch(id); });
    return b;
}
void Taskbar::place() {
    const QScreen *s = qApp->primaryScreen();
    const QRect g = s->geometry();
    setGeometry(g.left(), g.bottom() - height_ + 1, g.width(), height_);
    X11::get().reserveBottom(this, int(std::lround(height_ * s->devicePixelRatio())));
}
void Taskbar::refreshWindows() {
    if (!tasks_) return;
    X11 &x = X11::get();
    QSet<xcb_window_t> now;
    for (const OtherWindow &w : x.windows()) {
        now << w.id;
        ReliefButton *&b = buttons_[w.id];
        if (!b) {
            b = new ReliefButton;
            b->setCheckable(true); b->setMaximumWidth(160); b->setFixedHeight(height_ - 4);
            b->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
            const xcb_window_t id = w.id;
            connect(b, &QAbstractButton::clicked, this, [this, id] {
                for (const auto &o : X11::get().windows()) if (o.id == id) { if (o.active && !o.minimized) X11::get().minimize(id); else X11::get().activate(id); }
                refreshWindows();
            });
            connect(b, &ReliefButton::menuRequested, this, [id](const QPoint &at) {
                QMenu m;
                m.addAction("&Restore", [id] { X11::get().activate(id); });
                m.addAction("Mi&nimize", [id] { X11::get().minimize(id); });
                m.addSeparator();
                m.addAction("&Close", [id] { X11::get().close(id); });
                m.exec(at - QPoint(0, m.sizeHint().height()));
            });
            taskRow_->insertWidget(taskRow_->count() - 1, b, 1000);
        }
        b->setObjectName("task:" + w.name);
        b->setText(w.title); b->setToolTip(w.title); b->setChecked(w.active && !w.minimized); b->setBold(w.urgent || (w.active && !w.minimized));
        QIcon i = x.icon(w.id);
        if (const DesktopEntry *e = i.isNull() ? Applications::get().find(w.name + ".desktop") : nullptr) i = icon(e->icon);
        b->setIcon(i.isNull() ? icon({}) : i);
    }
    for (auto it = buttons_.begin(); it != buttons_.end();) if (now.contains(it.key())) ++it; else { it.value()->deleteLater(); it = buttons_.erase(it); }
}
void Taskbar::showCalendar() {
    // The click that closes the popup must not open it again.
    if (QDateTime::currentMSecsSinceEpoch() - calendarClosed_ < 200) return;
    auto *c = new Calendar;
    c->setObjectName("calendar"); c->setWindowFlags(Qt::Popup); c->setAttribute(Qt::WA_DeleteOnClose);
    connect(c, &QObject::destroyed, this, [this] { calendarClosed_ = QDateTime::currentMSecsSinceEpoch(); });
    c->adjustSize();
    const QRect g = screen()->geometry();
    const QPoint at = clock_->mapToGlobal(QPoint(clock_->width(), 0));
    c->move(std::clamp(at.x() - c->width(), g.left(), g.right() - c->width() + 1), geometry().top() - c->height());
    static_cast<QWidget *>(c)->show();
}
void Taskbar::contextMenuEvent(QContextMenuEvent *e) { emit menuRequested(e->globalPos()); }
