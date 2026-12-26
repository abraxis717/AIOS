// A month, painted from the same surfaces as everything else.
#pragma once
#include "surface.h"
#include <QDate>
namespace aios {
// pixels: at most, for the letters; 0: as the theme has them.
void paintMonth(QPainter &, const QRect &, const QDate &month, const QDate &today, bool title, int pixels = 0);
class Calendar : public Surface {
    Q_OBJECT
public:
    explicit Calendar(QWidget *parent = nullptr);
    void show(const QDate &);
    QDate month() const { return month_; }
private:
    QDate month_; QWidget *days_; ReliefButton *title_;
};
}
