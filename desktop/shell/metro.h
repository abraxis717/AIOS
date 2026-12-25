// The tile launcher. Its tiles and pages are the user's metro.json; every change made
// here is a checked, atomic replacement of that file.
#pragma once
#include "../ui/surface.h"
#include "widgets.h"
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonObject>
#include <QTimer>
class QLineEdit;
class QStackedWidget;
class QBoxLayout;
class Tile;

class TileArea : public QWidget {
    Q_OBJECT
public:
    TileArea(const QJsonObject &config, int page, QWidget *parent);
    QJsonArray tiles() const;
    QList<Tile *> list() const { return tiles_; }
    void arrange();
    int heightFor(int width) const;
    void moveTile(Tile *, qsizetype to);
    void focusNear(Tile *, int dx, int dy);
signals:
    void changed();
    void launch(const QString &entry);
    void menuFor(Tile *, const QPoint &);
protected:
    void resizeEvent(QResizeEvent *) override { arrange(); }
    bool eventFilter(QObject *, QEvent *) override;
private:
    QList<QRect> flow(int width, int *rows) const;
    int cellWidth_, cellHeight_, gap_;
    QList<Tile *> tiles_;
    Tile *dragged_ = nullptr; QPoint grip_; bool moving_ = false;
};
class Tile : public aios::ReliefButton {
    Q_OBJECT
public:
    Tile(const QJsonObject &, QWidget *parent);
    QJsonObject value;                       // as in the configuration
    const WidgetKind *kind = nullptr;
    QString service = "not configured";
    int interval = 0; qint64 due = 0;
    QSize cells() const;
    QString opens() const;
protected:
    void paintContent(QPainter &, const QRect &) override;
};
class Metro : public QWidget {
    Q_OBJECT
public:
    Metro();
    void configure(const QJsonObject &metroConfig);
    void open(const QString &page = {}, bool search = false);
    bool isOpen() const { return isVisible(); }
signals:
    void launch(const QString &entry);
    void opened();
    void closed();
    void failed(const QString &);
    void configureRequested();
protected:
    void keyPressEvent(QKeyEvent *) override;
    void hideEvent(QHideEvent *) override;
    void showEvent(QShowEvent *) override;
    bool event(QEvent *) override;
private:
    void build();
    void choose(int page);
    void fillApplications(const QString &category);
    void find(const QString &words);
    void tileMenu(Tile *, const QPoint &);
    void applicationMenu(const QString &id, const QPoint &);
    void save();
    void restore();
    void tick();
    void askService(Tile *);
    QWidget *results(const QList<QString> &ids, const QString &none);
    QJsonObject config_;
    aios::Surface *frame_ = nullptr;
    QLineEdit *search_ = nullptr;
    QStackedWidget *stack_ = nullptr;
    QList<TileArea *> pages_;
    QList<aios::ReliefButton *> tabs_;
    // Where one was. Kept although the window is not.
    static inline QString category_;
    static inline int page_ = 0;
    QTimer timer_, leave_; QElapsedTimer clock_;
};
