// The tile launcher: a surface of its own over one whole display, while it is open.
// Its tiles and pages are the user's metro.json; every change made here is a checked,
// atomic replacement of that file.
#pragma once
#include "tiles.h"
#include <QElapsedTimer>
#include <QPointer>
#include <QScreen>
#include <QTimer>
#include <functional>
class QLineEdit;
class QScrollArea;
class QStackedWidget;

class Metro : public QWidget {
    Q_OBJECT
public:
    Metro();
    void configure(const QJsonObject &metroConfig, const QIcon &mark);
    void open(const QString &page = {}, bool search = false);
    bool isOpen() const { return isVisible(); }
signals:
    void launch(const QString &entry);
    void opened();
    void closed();
    void failed(const QString &);
    void configureRequested();
    void startMenuRequested();
protected:
    void keyPressEvent(QKeyEvent *) override;
    void hideEvent(QHideEvent *) override;
    void showEvent(QShowEvent *) override;
    bool event(QEvent *) override;
    void paintEvent(QPaintEvent *) override;
private:
    QScreen *display() const;
    void fit();
    void build();
    void choose(int page);
    void fillApplications(const QString &category);
    void find(const QString &words);
    void tileMenu(Tile *, const QPoint &);
    void pageMenu(const QPoint &);
    void applicationMenu(const QString &id, const QPoint &);
    void save();
    void restore();
    void tick();
    void askService(Tile *);
    void drop();
    QScrollArea *scroll(TileArea *);
    QWidget *results(const QList<QString> &ids, const QString &none);
    void change(int page, const std::function<void(QJsonArray &)> &);
    QJsonObject config_; QIcon mark_;
    QPointer<QScreen> screen_;
    aios::Squares grid_; int columns_ = 1;
    QWidget *frame_ = nullptr;
    QLineEdit *search_ = nullptr;
    QStackedWidget *stack_ = nullptr;
    QList<TileArea *> pages_;
    QList<aios::ReliefButton *> tabs_;
    // Where one was. Kept although the window is not.
    static inline QString category_;
    static inline int page_ = 0;
    QTimer timer_, leave_; QElapsedTimer clock_;
};
