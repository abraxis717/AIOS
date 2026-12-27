// The tiles of Metro and the grid they lie on.
#pragma once
#include "../ui/grid.h"
#include "../ui/surface.h"
#include "widgets.h"
#include <QJsonArray>
#include <QJsonObject>
#include <optional>

// One tile: an application, or a widget with a title bar and controls of its own. How
// large it is, is the grid's business alone.
class Tile : public aios::ReliefButton {
    Q_OBJECT
public:
    Tile(const QJsonObject &, const aios::Squares &, QWidget *parent);
    QJsonObject value;                       // as in the configuration
    const WidgetKind *kind = nullptr;
    QString service = "not configured";
    int interval = 0; qint64 due = 0;
    static std::optional<QDateTime> moment;  // what all tiles take for the present; nothing: the present
    QSize cells() const;
    QString opens() const;
    void refresh();                          // what the widget shows may have changed
protected:
    void paintContent(QPainter &, const QRect &) override;
    void resizeEvent(QResizeEvent *) override;
private:
    WidgetView view() const;
    QRect bar() const;                       // the title bar within the tile; empty: none
    void step(int by);
    int pixels_, at_ = 0;
    aios::ReliefButton *back_ = nullptr, *on_ = nullptr;
};
// Tiles on the grid, as many squares side by side as wanted and possible.
class TileArea : public QWidget {
    Q_OBJECT
public:
    TileArea(const QJsonArray &tiles, const aios::Squares &, int columns, bool editable);
    QJsonArray tiles() const;
    QList<Tile *> list() const { return tiles_; }
    bool own() const;                        // whether any tile has a place of its own
    // Puts it there. Where every tile follows the one before, a tile on that place is
    // followed or preceded; otherwise nothing moves but what would be covered.
    void put(Tile *, const QRect &cells);
    QRect cellsOf(Tile *t) const { return cells_.value(tiles_.indexOf(t)); }
    void order(Tile *, int by);
    void lineUp();                           // nobody has a place of their own any more
    void focusNear(Tile *, int dx, int dy);
signals:
    void changed();
    void launch(const QString &entry);
    void menuFor(Tile *, const QPoint &);
    void menuBeside(const QPoint &);
    void wantVisible(const QRect &);
protected:
    void resizeEvent(QResizeEvent *) override { top_ = -1; arrange(); }
    void paintEvent(QPaintEvent *) override;
    void contextMenuEvent(QContextMenuEvent *) override;
    bool eventFilter(QObject *, QEvent *) override;
private:
    void arrange();
    QRect at(const QRect &cells) const { return grid_.at(cells).translated(origin_); }
    QRect under(const Tile *) const;         // the cells that a dragged tile would get
    aios::Squares grid_; int wanted_, columns_ = 1, rows_ = 0; bool editable_;
    QPoint origin_; int top_ = -1;           // -1: not chosen yet
    QList<Tile *> tiles_; QList<QRect> cells_;
    Tile *dragged_ = nullptr; QPoint grip_; bool moving_ = false;
};
