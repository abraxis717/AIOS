// The relief language as a Qt style, so that every Qt application has it.
#pragma once
#include "relief.h"
#include <QProxyStyle>

namespace aios {
class Style : public QProxyStyle {
    Q_OBJECT
public:
    Style();
    using QProxyStyle::polish;
    using QProxyStyle::unpolish;
    void polish(QPalette &) override;
    void polish(QApplication *) override;
    void polish(QWidget *) override;
    void drawPrimitive(PrimitiveElement, const QStyleOption *, QPainter *, const QWidget *) const override;
    void drawControl(ControlElement, const QStyleOption *, QPainter *, const QWidget *) const override;
    void drawComplexControl(ComplexControl, const QStyleOptionComplex *, QPainter *, const QWidget *) const override;
    int pixelMetric(PixelMetric, const QStyleOption *, const QWidget *) const override;
    int styleHint(StyleHint, const QStyleOption *, const QWidget *, QStyleHintReturn *) const override;
    QSize sizeFromContents(ContentsType, const QStyleOption *, const QSize &, const QWidget *) const override;
    QRect subControlRect(ComplexControl, const QStyleOptionComplex *, SubControl, const QWidget *) const override;
    bool eventFilter(QObject *, QEvent *) override;
private:
    bool keyboard = false;                   // menus show the focus only when used by keyboard
};
// For the desktop's own programs: style, palette and fonts, whatever the environment says.
void applyStyle(QApplication &);
}
