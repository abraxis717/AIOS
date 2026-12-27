// Widgets made of nothing but a relief. Nesting needs no special care: a surface
// lays its children out in its content rectangle, whatever is around it.
#pragma once
#include "relief.h"
#include <QAbstractButton>
#include <QWidget>

namespace aios {
// The words on at most so many lines of this width. What is too much ends in "...".
QStringList wrapped(const QString &, const QFontMetrics &, int width, int lines);
class Surface : public QWidget {
    Q_OBJECT
public:
    explicit Surface(Relief, QWidget *parent = nullptr, int lines = ReliefLines, int padding = 0);
    void setRelief(Relief);
    void setFill(const QColor &);            // default: the theme's surface
    Relief relief() const { return relief_; }
    QRect content() const { return contentRect(rect(), lines_, padding_); }
protected:
    void paintEvent(QPaintEvent *) override;
private:
    Relief relief_; int lines_, padding_; QColor fill_;
};

// A button at rest is raised, or flat like a menu entry. Under the pointer it is
// lighter, or raised; pressed or switched on it is recessed. Its size never changes.
class ReliefButton : public QAbstractButton {
    Q_OBJECT
public:
    explicit ReliefButton(const QString &text = {}, QWidget *parent = nullptr, Relief rest = Relief::Raised);
    void setRest(Relief r) { rest_ = r; update(); }
    void setLines(int n) { lines_ = n; updateGeometry(); update(); }
    void setBold(bool b) { bold_ = b; updateGeometry(); update(); }
    void setAlignment(Qt::Alignment a) { align_ = a; update(); }
    void setStacked(bool s) { stacked_ = s; updateGeometry(); update(); }   // icon above text, on as many lines as there is room for
    void setPixels(int n) { pixels_ = n; updateGeometry(); update(); }      // of the text; 0: the theme's
    void setLatched(bool value) {
        latched_ = value;
        update();
    }
    void setTextFont(const QFont &f) {
        textFont_ = f;
        customTextFont_ = true;
        updateGeometry();
        update();
    }

    QFont textFont() const {
        return customTextFont_
            ? textFont_
            : Theme::current().font(bold_, pixels_);
    }

    Relief shown() const;
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;
signals:
    void menuRequested(const QPoint &global);
protected:
    void paintEvent(QPaintEvent *) override;
    void contextMenuEvent(QContextMenuEvent *) override;
    void keyPressEvent(QKeyEvent *) override;      // Return does what Space does
    void enterEvent(QEnterEvent *) override { update(); }
    void leaveEvent(QEvent *) override { update(); }
    virtual void paintContent(QPainter &, const QRect &);
private:
    Relief rest_; int lines_ = ReliefLines, pixels_ = 0; bool bold_ = false, stacked_ = false;
    bool latched_ = false;
    bool customTextFont_ = false;
    QFont textFont_;
    Qt::Alignment align_ = Qt::AlignLeft;
};
}
