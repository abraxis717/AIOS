// The whole desktop in one object: puts the parts up from the configuration, and
// answers aios-shellctl.
#pragma once
#include "../config/local.h"
#include <QJsonObject>
#include <QPointer>
#include <QTimer>
#include <memory>
class Desktop;
class Taskbar;
class Metro;
class QMenu;
class Shell : public QObject {
    Q_OBJECT
public:
    Shell();
    ~Shell() override;
    bool listen(QString *error);
    QStringList reload();                    // problems; what is in force is always valid
    void showProblems(const QStringList &, bool recovered);
    void showNotice();                       // left for this session by whoever started it
private:
    void build();
    void start();                            // what Start does: the menu or Metro, as configured
    void startMenu();
    void startChoice(const QPoint &);
    void chooseStart(const QString &mode);
    void desktopMenu(const QPoint &);
    void launch(const QString &entry);
    void session(const QString &what);
    QString command(const QString &line);
    QJsonObject state() const;
    Metro *metro();
    bool metroOpen() const;
    void forget();
    QJsonObject config_, metroConfig_;
    std::unique_ptr<Desktop> desktop_;
    std::unique_ptr<Taskbar> taskbar_;
    std::unique_ptr<Metro> metro_;
    QPointer<QMenu> menu_;
    aios::LocalServer server_;
    QTimer rest_;
    std::unique_ptr<class Reporter> reporter_;
    bool recovered_ = false;
};
