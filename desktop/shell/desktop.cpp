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
DesktopIcons::DesktopIcons() {
    setWindowFlags(Qt::FramelessWindowHint);
    setWindowTitle("Desktop"); setObjectName("desktop");
    setAttribute(Qt::WA_OpaquePaintEvent);
}
void DesktopIcons::paintEvent(QPaintEvent *e) { QPainter(this).fillRect(e->rect(), Theme::current().desktop); }
void DesktopIcons::contextMenuEvent(QContextMenuEvent *e) { emit menuRequested(e->globalPos()); }
void DesktopIcons::deselect() {
    for (auto *i : all) { i->setAutoExclusive(false); i->setChecked(false); i->setAutoExclusive(true); }
    setFocus();                              // not to nobody: the next activation would choose the first icon
}
Desktop::Desktop(const QJsonObject &config, int taskbarHeight) : bottom_(taskbarHeight), background_(X11::get().sheet("Desktop", Theme::current().desktop)),
    frame_(QWindow::fromWinId(background_)), icons_(std::make_unique<DesktopIcons>()) {
    for (const auto &v : config["desktop"].toObject()["icons"].toArray()) {
        const QJsonObject o = v.toObject();
        const QString id = o["open"].toString();
        if (!Applications::get().find(id)) continue;     // not installed
        auto *i = new DesktopIcon(o["name"].toString(), icons_.get(), Relief::Flat);
        i->setStacked(true); i->setCheckable(true); i->setAutoExclusive(true);
        i->setIcon(aios::icon(o["icon"].toString())); i->setIconSize(QSize(32, 32));
        i->setObjectName("icon:" + id); i->setFocusPolicy(Qt::StrongFocus);
        connect(i, &DesktopIcon::opened, this, [this, id] { emit launch(id); });
        icons_->all << i;
    }
    connect(icons_.get(), &DesktopIcons::menuRequested, this, &Desktop::menuRequested);
    connect(&X11::get(), &X11::pressed, this, [this](WId w, int button) {
        if (w != background_) return;
        icons_->deselect();
        if (button == 3) emit menuRequested(QCursor::pos());
    }, Qt::QueuedConnection);
    connect(qApp->primaryScreen(), &QScreen::virtualGeometryChanged, this, &Desktop::place);
    connect(qApp->primaryScreen(), &QScreen::geometryChanged, this, &Desktop::place);
    X11::get().place(background_, "aios-desktop", "DESKTOP");
    icons_->winId();
    icons_->windowHandle()->setParent(frame_.get());
    place();
    icons_->show();
    X11::get().passKeyboard(background_, icons_->winId());
}
Desktop::~Desktop() {
    icons_.reset(); frame_.reset();
    X11::get().destroy(background_);
}
void Desktop::show() { X11::get().map(background_); }
QRect Desktop::geometry() const { return qApp->primaryScreen()->virtualGeometry(); }
void Desktop::place() {
    X11::get().cover(background_);
    const QRect g = qApp->primaryScreen()->geometry().translated(-geometry().topLeft());
    const int w = 96, h = 64, gap = 8, rows = std::max(1, (g.height() - bottom_ - gap) / (h + gap)), n = int(icons_->all.size());
    for (int i = 0; i < n; i++) icons_->all[i]->setGeometry(gap + i / rows * (w + gap), gap + i % rows * (h + gap), w, h);
    // From the very corner, with the margin inside: Qt takes a distance from the parent for
    // the frame of a window, and would place every dialog of the shell by it.
    icons_->setGeometry(g.left(), g.top(), n ? gap + (n - 1) / rows * (w + gap) + w : 1, n ? std::min(n, rows) * (h + gap) : 1);
}
