// The bar at the bottom: Start, quick launch, windows, tray, clock, chat.
#pragma once
#include "../ui/surface.h"
#include <QHash>
#include <QJsonObject>
#include <QTimer>
#include <xcb/xcb.h>
class QBoxLayout;
class Tray;
namespace aios { class Calendar; }

class Clock : public aios::ReliefButton {
    Q_OBJECT
public:
    explicit Clock(const QJsonObject &clockConfig);
    static QString format(const QJsonObject &clockConfig);
private:
    void tick();
    QString format_; bool seconds_; QTimer timer_;
};
class Taskbar : public QWidget {
    Q_OBJECT
public:
    explicit Taskbar(const QJsonObject &desktopConfig);
    aios::ReliefButton *startButton() const { return start_; }
    void place();                            // to the bottom of the screen
signals:
    void startRequested();
    void menuRequested(const QPoint &);
    void launch(const QString &entry);
protected:
    void contextMenuEvent(QContextMenuEvent *) override;
private:
    aios::ReliefButton *quick(const QString &entry, int side);
    void refreshWindows();
    void showCalendar();
    QJsonObject config_;
    int height_;
    aios::Surface *bar_;
    aios::ReliefButton *start_ = nullptr;
    Clock *clock_ = nullptr;
    QWidget *tasks_ = nullptr;
    QBoxLayout *taskRow_ = nullptr;
    QHash<xcb_window_t, aios::ReliefButton *> buttons_;
    qint64 calendarClosed_ = 0;
};
QString findLogo(const QString &configured);
