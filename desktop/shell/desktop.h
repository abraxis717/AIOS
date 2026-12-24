// Background and icons.
#pragma once
#include "../ui/surface.h"
#include <QJsonObject>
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
class Desktop : public QWidget {
    Q_OBJECT
public:
    explicit Desktop(const QJsonObject &desktopConfig, int taskbarHeight);
signals:
    void launch(const QString &entry);
    void menuRequested(const QPoint &);
protected:
    void paintEvent(QPaintEvent *) override;
    void contextMenuEvent(QContextMenuEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
private:
    void place();
    void move(int dx, int dy);
    int bottom_;
    QList<DesktopIcon *> icons_;
};
