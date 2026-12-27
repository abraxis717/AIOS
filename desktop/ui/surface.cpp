#include "surface.h"
#include <QContextMenuEvent>
#include <QKeyEvent>

namespace aios {
QStringList wrapped(const QString &text, const QFontMetrics &m, int width, int lines) {
    const QStringList words = text.simplified().split(' ', Qt::SkipEmptyParts);
    QStringList r;
    for (qsizetype i = 0; i < words.size();) {
        QString line = words[i++];
        if (r.size() + 1 < lines) while (i < words.size() && m.horizontalAdvance(line + ' ' + words[i]) <= width) line += ' ' + words[i++];
        else line = (QStringList{line} + words.mid(i)).join(' '), i = words.size();
        r << m.elidedText(line, Qt::ElideRight, width);
    }
    return r;
}
Surface::Surface(Relief r, QWidget *parent, int lines, int padding) : QWidget(parent), relief_(r), lines_(lines), padding_(padding) {
    const int m = lines + padding;
    setContentsMargins(m, m, m, m);
}
void Surface::setRelief(Relief r) { if (r != relief_) { relief_ = r; update(); } }
void Surface::setFill(const QColor &c) { fill_ = c; update(); }
void Surface::paintEvent(QPaintEvent *) {
    QPainter p(this);
    paintRelief(&p, rect(), relief_, lines_, fill_.isValid() ? fill_ : Theme::current().surface);
}
ReliefButton::ReliefButton(const QString &text, QWidget *parent, Relief rest) : QAbstractButton(parent), rest_(rest) {
    setText(text);
    setIconSize(QSize(16, 16));
    setAttribute(Qt::WA_Hover);
    setFocusPolicy(Qt::TabFocus);
}
Relief ReliefButton::shown() const {
    if (isEnabled() && (isDown() || isChecked() || latched_)) return Relief::Recessed;
    if (isEnabled() && underMouse()) return rest_ == Relief::Flat ? Relief::Raised : Relief::Hovered;
    return rest_;
}
QSize ReliefButton::sizeHint() const {
    const QFontMetrics m(textFont());
    const QSize i = icon().isNull() ? QSize(0, 0) : iconSize();
    const int words = text().isEmpty() ? 0 : m.horizontalAdvance(text());
    const QSize in = stacked_ ? QSize(std::max(i.width(), words), i.height() + 2 + (words ? m.height() : 0))
                              : QSize(i.width() + (i.width() && words ? 4 : 0) + words, std::max(i.height(), m.height()));
    return in + QSize(2 * (lines_ + 3), 2 * (lines_ + 1));
}
QSize ReliefButton::minimumSizeHint() const { return QSize(iconSize().width() + 2 * (lines_ + 3), sizeHint().height()); }
void ReliefButton::paintEvent(QPaintEvent *) {
    QPainter p(this);
    paintRelief(&p, rect(), shown(), lines_);
    paintContent(p, contentRect(rect(), lines_, 1).translated(shown() == Relief::Recessed ? 1 : 0, shown() == Relief::Recessed ? 1 : 0));
    if (hasFocus() && objectName() != QStringLiteral("start"))
        paintFocus(&p, contentRect(rect(), lines_, 1));
}
void ReliefButton::paintContent(QPainter &p, const QRect &in) {
    const Theme &t = Theme::current();
    const QFont f = textFont();
    const QFontMetrics m(f);
    p.setFont(f);
    p.setPen(isEnabled() ? t.text : t.shadow);
    const QSize i = icon().isNull() ? QSize(0, 0) : iconSize();
    const auto mode = isEnabled() ? QIcon::Normal : QIcon::Disabled;
    if (stacked_) {
        const QStringList words = wrapped(text(), m, in.width(), std::clamp((in.height() - i.height() - 2) / m.height(), 1, 3));
        const int all = i.height() + 2 + int(words.size()) * m.height();
        int y = in.top() + std::max(0, (in.height() - all) / 2);
        icon().paint(&p, QRect(in.left() + (in.width() - i.width()) / 2, y, i.width(), i.height()), Qt::AlignCenter, mode);
        y += i.height() + 2;
        for (const QString &line : words) { p.drawText(QRect(in.left(), y, in.width(), m.height()), Qt::AlignCenter, line); y += m.height(); }
        return;
    }
    const int gap = i.width() && !text().isEmpty() ? 4 : 0, room = in.width() - i.width() - gap - 4;
    const QString words = m.elidedText(text(), Qt::ElideRight, room);
    int x = in.left() + 2;
    if (align_ & Qt::AlignHCenter || text().isEmpty()) x = in.left() + (in.width() - i.width() - gap - m.horizontalAdvance(words)) / 2;
    if (i.width()) icon().paint(&p, QRect(x, in.top() + (in.height() - i.height()) / 2, i.width(), i.height()), Qt::AlignCenter, mode);
    p.drawText(QRect(x + i.width() + gap, in.top(), in.right() - x - i.width() - gap + 1, in.height()), Qt::AlignLeft | Qt::AlignVCenter, words);
}
void ReliefButton::contextMenuEvent(QContextMenuEvent *e) { emit menuRequested(e->globalPos()); }
void ReliefButton::keyPressEvent(QKeyEvent *e) {
    if (e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) click(); else QAbstractButton::keyPressEvent(e);
}
}
