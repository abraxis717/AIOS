#include <algorithm>
#include <QPixmap>
#include "desktop.h"
#include "../config/config.h"
#include "../ui/apps.h"
#include "../ui/grid.h"
#include "../ui/icons.h"
#include "x11.h"
#include <QContextMenuEvent>
#include <QGuiApplication>
#include <QJsonArray>
#include <QScreen>
using namespace aios;

void DesktopIcon::paintEvent(QPaintEvent *) {
    QPainter p(this);

    const QRect in = contentRect(rect(), ReliefLines, 1);
    const QFont f = textFont();
    const QFontMetrics m(f);

    p.setFont(f);

    const QSize picture = iconSize();

    const QStringList words = wrapped(
        text(), m, in.width(),
        std::clamp(
            (in.height() - picture.height() - 2)
                / m.height(),
            1, 3));

    const int total =
        picture.height() + 2
        + int(words.size()) * m.height();

    int y = in.top()
        + std::max(0, (in.height() - total) / 2);

    icon().paint(
        &p,
        QRect(
            in.left() + (in.width() - picture.width()) / 2,
            y,
            picture.width(),
            picture.height()),
        Qt::AlignCenter,
        isEnabled() ? QIcon::Normal : QIcon::Disabled);

    y += picture.height() + 2;

    for (const QString &line : words) {
        const int width = m.horizontalAdvance(line);

        const QRect label(
            in.left() + (in.width() - width) / 2 - 2,
            y,
            width + 4,
            m.height());

        if (isChecked()) {
            p.fillRect(label, QColor("#000080"));
            p.setPen(Qt::white);
        } else {
            // A small shadow preserves readability on photographs.
            p.setPen(Qt::black);
            p.drawText(
                label.translated(1, 1),
                Qt::AlignCenter, line);
            p.setPen(Qt::white);
        }

        p.drawText(label, Qt::AlignCenter, line);
        y += m.height();
    }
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
void DesktopIcons::paintEvent(QPaintEvent *e) {
    QPainter p(this);
    p.setClipRect(e->rect());
    p.fillRect(e->rect(), Theme::current().desktop);

    const auto config = Config::load("desktop").value;

    const QString mode = at(
        config, "desktop.wallpaper.mode").toString("fill");

    const QString path = at(
        config, "desktop.wallpaper.image").toString(
            "/usr/share/aios/desktop/wallpapers/"
            "catato_sunshine.jpeg");

    if (mode == "solid" || path.isEmpty() || size().isEmpty())
        return;

    static QString loadedPath;
    static QPixmap wallpaper;

    if (loadedPath != path) {
        wallpaper = QPixmap(path);
        loadedPath = path;
    }

    if (wallpaper.isNull())
        return;

    QSize target = wallpaper.size();

    if (mode == "stretch")
        target = size();
    else if (mode == "fit")
        target.scale(size(), Qt::KeepAspectRatio);
    else if (mode != "center")
        target.scale(size(), Qt::KeepAspectRatioByExpanding);

    const QRect destination(
        (width() - target.width()) / 2,
        (height() - target.height()) / 2,
        target.width(), target.height());

    p.setRenderHint(QPainter::SmoothPixmapTransform, true);
    p.drawPixmap(destination, wallpaper);
}
void DesktopIcons::contextMenuEvent(QContextMenuEvent *e) { emit menuRequested(e->globalPos()); }
void DesktopIcons::deselect() {
    for (auto *i : all) { i->setAutoExclusive(false); i->setChecked(false); i->setAutoExclusive(true); }
    setFocus();                              // not to nobody: the next activation would choose the first icon
}
Desktop::Desktop(const QJsonObject &config, int taskbarHeight) : bottom_(taskbarHeight),
    side_(at(config, "desktop.grid.size").toInt()), gap_(at(config, "desktop.grid.gap").toInt()), background_(X11::get().sheet("Desktop", Theme::current().desktop)),
    frame_(QWindow::fromWinId(background_)), icons_(std::make_unique<DesktopIcons>()) {
    for (const auto &v : config["desktop"].toObject()["icons"].toArray()) {
        const QJsonObject o = v.toObject();
        const QString id = o["open"].toString();
        if (!Applications::get().find(id)) continue;     // not installed
        auto *i = new DesktopIcon(o["name"].toString(), icons_.get(), Relief::Flat);
        i->setStacked(true); i->setCheckable(true); i->setAutoExclusive(true);
        i->setIcon(aios::icon(o["icon"].toString())); i->setIconSize(QSize(side_ * 46 / 100 / 16 * 16, side_ * 46 / 100 / 16 * 16));
        i->setObjectName("icon:" + id);
        i->setFocusPolicy(Qt::StrongFocus);
        i->setAutoFillBackground(false);
        i->setAttribute(Qt::WA_OpaquePaintEvent, false);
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
    // One square each, column after column.
    const Squares s = Squares::crisp(side_, gap_, qApp->primaryScreen()->devicePixelRatio());
    const int rows = std::max(1, s.fit(g.height() - bottom_ - 2 * s.gap)), n = int(icons_->all.size());
    for (int i = 0; i < n; i++) icons_->all[i]->setGeometry(s.at({i / rows, i % rows, 1, 1}).translated(s.gap, s.gap));
    // From the very corner, with the margin inside: Qt takes a distance from the parent for
    // the frame of a window, and would place every dialog of the shell by it.
    icons_->setGeometry(
        QRect(QPoint(0, 0), geometry().size()));
    icons_->update();
}
