// Background and icons.
#pragma once
#include "../ui/surface.h"
#include <QJsonObject>
#include <QWindow>
#include <memory>
class DesktopIcon : public aios::ReliefButton {
    Q_OBJECT
public:
    using ReliefButton::ReliefButton;
signals:
    void opened();
protected:
    void paintEvent(QPaintEvent *) override;
    void mouseDoubleClickEvent(QMouseEvent *) override;
    void keyPressEvent(QKeyEvent *) override;
};
// Full desktop wallpaper surface with transparent shortcut children.
class DesktopIcons : public QWidget {
    Q_OBJECT
public:
    DesktopIcons();
    void deselect();
    QList<DesktopIcon *> all;
signals:
    void menuRequested(const QPoint &);
protected:
    void paintEvent(QPaintEvent *) override;
    void contextMenuEvent(QContextMenuEvent *) override;
    void mousePressEvent(QMouseEvent *) override { deselect(); }
};
// The background covers every screen. It is a window of the X server alone, filled with
// a colour; nothing here holds a picture of it, which would take four bytes for each pixel.
class Desktop : public QObject {
    Q_OBJECT
public:
    explicit Desktop(const QJsonObject &desktopConfig, int taskbarHeight);
    ~Desktop() override;
    void show();
    QRect geometry() const;
signals:
    void launch(const QString &entry);
    void menuRequested(const QPoint &);
private:
    void place();
    int bottom_, side_, gap_;                // of the squares, as configured
    WId background_;
    std::unique_ptr<QWindow> frame_;         // the background as Qt sees it, for the icons to lie in
    std::unique_ptr<DesktopIcons> icons_;
};
