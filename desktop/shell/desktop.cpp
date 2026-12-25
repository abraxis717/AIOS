#include "desktop.h"
#include "../ui/apps.h"
#include "../ui/icons.h"
#include "x11.h"
#include <QContextMenuEvent>
#include <QGuiApplication>
#include <QJsonArray>
#include <QScreen>
using namespace aios;

void DesktopIcon::paintEvent(QPaintEvent *) {
    QPainter p(this);
    const Relief r = shown();
    // At rest there is no surface at all, only picture and words on the background.
    if (r != Relief::Flat) paintRelief(&p, rect(), r);
    paintContent(p, contentRect(rect(), ReliefLines, 1));
    if (hasFocus()) paintFocus(&p, contentRect(rect(), ReliefLines, 1));
}
void DesktopIcon::mouseDoubleClickEvent(QMouseEvent *e) { if (e->button() == Qt::LeftButton) emit opened(); }
void DesktopIcon::keyPressEvent(QKeyEvent *e) {
    if (e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) emit opened();
    else ReliefButton::keyPressEvent(e);
}
Desktop::Desktop(const QJsonObject &config, int taskbarHeight) : bottom_(taskbarHeight) {
    setWindowFlags(Qt::FramelessWindowHint);
    setWindowTitle("Desktop"); setObjectName("desktop");
    for (const auto &v : config["desktop"].toObject()["icons"].toArray()) {
        const QJsonObject o = v.toObject();
        const QString id = o["open"].toString();
        if (!Applications::get().find(id)) continue;     // not installed
        auto *i = new DesktopIcon(o["name"].toString(), this, Relief::Flat);
        i->setStacked(true); i->setCheckable(true); i->setAutoExclusive(true);
        i->setIcon(icon(o["icon"].toString())); i->setIconSize(QSize(32, 32));
        i->setObjectName("icon:" + id); i->setFocusPolicy(Qt::StrongFocus);
        connect(i, &DesktopIcon::opened, this, [this, id] { emit launch(id); });
        icons_ << i;
    }
    connect(qApp->primaryScreen(), &QScreen::virtualGeometryChanged, this, &Desktop::place);
    connect(qApp->primaryScreen(), &QScreen::geometryChanged, this, &Desktop::place);
    X11::get().place(this, "aios-desktop", "DESKTOP");
    place();
}
void Desktop::place() {
    setGeometry(qApp->primaryScreen()->virtualGeometry());
    const QRect g = qApp->primaryScreen()->geometry().translated(-geometry().topLeft());
    const int w = 96, h = 64, gap = 8, rows = std::max(1, (g.height() - bottom_ - gap) / (h + gap));
    for (qsizetype i = 0; i < icons_.size(); i++) icons_[i]->setGeometry(g.left() + gap + int(i) / rows * (w + gap), g.top() + gap + int(i) % rows * (h + gap), w, h);
}
void Desktop::paintEvent(QPaintEvent *e) { QPainter(this).fillRect(e->rect(), Theme::current().desktop); }
void Desktop::contextMenuEvent(QContextMenuEvent *e) { emit menuRequested(e->globalPos()); }
void Desktop::mousePressEvent(QMouseEvent *) {
    for (auto *i : icons_) { i->setAutoExclusive(false); i->setChecked(false); i->setAutoExclusive(true); i->clearFocus(); }
}
