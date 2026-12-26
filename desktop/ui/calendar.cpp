#include "calendar.h"
#include <QHBoxLayout>
#include <QLocale>
#include <algorithm>
#include <functional>
namespace aios {
namespace {
struct Days : QWidget {
    std::function<QDate()> month;
    using QWidget::QWidget;
    void paintEvent(QPaintEvent *) override { QPainter p(this); paintMonth(p, rect(), month(), QDate::currentDate(), false); }
};
}
void paintMonth(QPainter &p, const QRect &r, const QDate &month, const QDate &today, bool title, int pixels) {
    const Theme &t = Theme::current();
    const QLocale l;
    const QDate first(month.year(), month.month(), 1);
    const int before = (first.dayOfWeek() - l.firstDayOfWeek() + 7) % 7;
    const int rows = 7 + (title ? 1 : 0), h = r.height() / rows, w = r.width() / 7;
    const int left = r.left() + (r.width() - 7 * w) / 2;
    int y = r.top() + (r.height() - rows * h) / 2;
    if (pixels) pixels = std::clamp(std::min(h - 3, w / 2), 6, pixels);
    p.setPen(t.text);
    if (title) { p.setFont(t.font(true, pixels)); p.drawText(QRect(r.left(), y, r.width(), h), Qt::AlignCenter, l.toString(month, "MMMM yyyy")); y += h; }
    p.setFont(t.font(false, pixels));
    for (int d = 0; d < 7; d++) {
        p.drawText(QRect(left + d * w, y, w, h), Qt::AlignCenter, l.dayName((l.firstDayOfWeek() - 1 + d) % 7 + 1, QLocale::ShortFormat).left(2));
    }
    y += h;
    for (int d = 1; d <= first.daysInMonth(); d++) {
        const int at = before + d - 1;
        const QRect cell(left + at % 7 * w, y + at / 7 * h, w, h);
        const bool now = QDate(month.year(), month.month(), d) == today;
        if (now) paintRelief(&p, cell, Relief::Recessed, 1);
        p.setFont(t.font(now, pixels)); p.setPen(t.text);
        p.drawText(cell, Qt::AlignCenter, QString::number(d));
    }
}
Calendar::Calendar(QWidget *parent) : Surface(Relief::Raised, parent, ReliefLines, 4), month_(QDate::currentDate()) {
    auto *all = new QVBoxLayout(this);
    all->setSpacing(4); all->setContentsMargins(0, 0, 0, 0);
    auto *top = new QHBoxLayout;
    auto step = [&](const QString &label, int months) {
        auto *b = new ReliefButton(label); b->setIconSize(QSize(0, 0)); b->setAlignment(Qt::AlignHCenter);
        b->setAccessibleName(months < 0 ? "Previous month" : "Next month");
        connect(b, &ReliefButton::clicked, this, [this, months] { show(month_.addMonths(months)); });
        return b;
    };
    title_ = new ReliefButton; title_->setRest(Relief::Flat); title_->setBold(true); title_->setAlignment(Qt::AlignHCenter);
    title_->setToolTip("Back to today");
    connect(title_, &ReliefButton::clicked, this, [this] { show(QDate::currentDate()); });
    top->addWidget(step("<", -1)); top->addWidget(title_, 1); top->addWidget(step(">", 1));
    auto *field = new Surface(Relief::Recessed, nullptr, ReliefLines, 2);
    auto *in = new QVBoxLayout(field);
    in->setContentsMargins(0, 0, 0, 0);
    auto *d = new Days; d->month = [this] { return month_; };
    d->setFixedSize(7 * 26, 7 * 18);
    days_ = d;
    in->addWidget(d);
    all->addLayout(top); all->addWidget(field);
    show(month_);
}
void Calendar::show(const QDate &d) { month_ = d; title_->setText(QLocale().toString(d, "MMMM yyyy")); days_->update(); }
}
