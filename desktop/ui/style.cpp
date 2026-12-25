#include "style.h"
#include <QAbstractItemView>
#include <QAbstractScrollArea>
#include <QApplication>
#include <QComboBox>
#include <QKeyEvent>
#include <QMenu>
#include <QMenuBar>
#include <QStyleOption>
#include <QTabBar>
#include <QToolTip>

namespace aios {
namespace {
const Theme &theme() { return Theme::current(); }
bool on(const QStyleOption *o, QStyle::StateFlag f) { return o->state & f; }
// Pressed or switched on: recessed; under the pointer: hovered; else as at rest.
Relief reliefOf(const QStyleOption *o, Relief rest) {
    if (!on(o, QStyle::State_Enabled)) return on(o, QStyle::State_On) ? Relief::Recessed : rest;
    if (on(o, QStyle::State_Sunken) || on(o, QStyle::State_On)) return Relief::Recessed;
    if (on(o, QStyle::State_MouseOver)) return rest == Relief::Flat ? Relief::Raised : Relief::Hovered;
    return rest;
}
QColor textOf(const QStyleOption *o) { return on(o, QStyle::State_Enabled) ? theme().text : theme().shadow; }
void field(QPainter *p, const QStyleOption *o) { paintRelief(p, o->rect, Relief::Recessed, ReliefLines, on(o, QStyle::State_Enabled) ? theme().field : theme().surface); }
}

Style::Style() : QProxyStyle("Windows") { setObjectName("aios"); }
void Style::polish(QPalette &p) { p = theme().palette(); }
void Style::polish(QApplication *a) {
    QProxyStyle::polish(a);
    QToolTip::setPalette(theme().palette());
    a->installEventFilter(this);
}
void Style::polish(QWidget *w) {
    QProxyStyle::polish(w);
    w->setAttribute(Qt::WA_Hover);           // without it Qt does not report the pointer
    if (auto *v = qobject_cast<QAbstractItemView *>(w)) v->viewport()->setAttribute(Qt::WA_Hover);
    if (auto *m = qobject_cast<QMenu *>(w)) m->setMouseTracking(true);
}
bool Style::eventFilter(QObject *o, QEvent *e) {
    if (e->type() == QEvent::KeyPress) keyboard = true;
    else if (e->type() == QEvent::MouseMove || e->type() == QEvent::MouseButtonPress) keyboard = false;
    return QProxyStyle::eventFilter(o, e);
}

void Style::drawPrimitive(PrimitiveElement e, const QStyleOption *o, QPainter *p, const QWidget *w) const {
    const QRect r = o->rect;
    switch (e) {
    case PE_PanelButtonCommand: case PE_PanelButtonBevel: case PE_FrameButtonBevel:
        paintRelief(p, r, reliefOf(o, Relief::Raised)); return;
    case PE_PanelButtonTool: case PE_FrameButtonTool: case PE_IndicatorButtonDropDown:
        paintRelief(p, r, reliefOf(o, on(o, State_AutoRaise) || !on(o, State_Raised) ? Relief::Flat : Relief::Raised)); return;
    case PE_FrameDefaultButton: return;
    case PE_PanelLineEdit:
        if (auto *f = qstyleoption_cast<const QStyleOptionFrame *>(o); f && f->lineWidth <= 0) p->fillRect(r, o->palette.base());
        else field(p, o);
        return;
    case PE_FrameLineEdit: paintRelief(p, r, Relief::Recessed, ReliefLines, {}); return;
    case PE_Frame:
        // Scroll areas are recessed; other frames say themselves what they are.
        paintRelief(p, r, on(o, State_Raised) ? Relief::Raised : on(o, State_Sunken) || qobject_cast<const QAbstractScrollArea *>(w) ? Relief::Recessed : Relief::Flat, ReliefLines, {});
        return;
    case PE_FrameGroupBox: {                 // a groove: recessed with a raised surface in it
        paintRelief(p, r, Relief::Recessed, 1, {});
        paintRelief(p, r.adjusted(1, 1, -1, -1), Relief::Raised, 1, {});
        return;
    }
    case PE_FrameTabWidget: case PE_FrameWindow: case PE_FrameDockWidget: paintRelief(p, r, Relief::Raised); return;
    case PE_PanelMenu: case PE_FrameMenu: paintRelief(p, r, Relief::Raised, ReliefLines, e == PE_PanelMenu ? theme().surface : QColor()); return;
    case PE_PanelMenuBar: case PE_PanelToolBar: p->fillRect(r, theme().surface); return;
    case PE_FrameStatusBarItem: paintRelief(p, r, Relief::Recessed, 1, {}); return;
    case PE_PanelTipLabel: paintRelief(p, r, Relief::Raised, 1, theme().highlight); return;
    case PE_FrameTabBarBase: return;
    case PE_FrameFocusRect: paintFocus(p, r); return;
    case PE_IndicatorCheckBox: case PE_IndicatorItemViewItemCheck: {
        field(p, o);
        if (on(o, State_On)) paintGlyph(p, contentRect(r), Glyph::Check, textOf(o));
        else if (on(o, State_NoChange)) p->fillRect(contentRect(r, ReliefLines, 2), theme().shadow);
        return;
    }
    case PE_IndicatorRadioButton:            // rectangular like everything; the dot tells the difference
        paintRelief(p, r, on(o, State_On) ? Relief::Recessed : reliefOf(o, Relief::Raised), ReliefLines, on(o, State_On) ? theme().field : theme().surface);
        if (on(o, State_On)) paintGlyph(p, contentRect(r), Glyph::Dot, textOf(o));
        return;
    case PE_IndicatorArrowUp: case PE_IndicatorSpinUp: paintGlyph(p, r, Glyph::Up, textOf(o)); return;
    case PE_IndicatorArrowDown: case PE_IndicatorSpinDown: paintGlyph(p, r, Glyph::Down, textOf(o)); return;
    case PE_IndicatorArrowLeft: paintGlyph(p, r, Glyph::Left, textOf(o)); return;
    case PE_IndicatorArrowRight: paintGlyph(p, r, Glyph::Right, textOf(o)); return;
    case PE_IndicatorTabClose: paintRelief(p, r, reliefOf(o, Relief::Flat)); paintGlyph(p, r, Glyph::Close, textOf(o)); return;
    case PE_IndicatorHeaderArrow:
        if (auto *h = qstyleoption_cast<const QStyleOptionHeader *>(o)) paintGlyph(p, r, h->sortIndicator == QStyleOptionHeader::SortUp ? Glyph::Up : Glyph::Down, textOf(o));
        return;
    case PE_PanelItemViewRow: return;        // each item has its own surface
    case PE_PanelItemViewItem: {
        const bool chosen = on(o, State_Selected), under = on(o, State_MouseOver) && on(o, State_Enabled);
        if (auto *v = qstyleoption_cast<const QStyleOptionViewItem *>(o); v && v->backgroundBrush.style() != Qt::NoBrush && !chosen && !under) p->fillRect(r, v->backgroundBrush);
        if (chosen) paintRelief(p, r, Relief::Recessed, 1);
        else if (under) paintRelief(p, r, Relief::Raised, 1);
        return;
    }
    default: QProxyStyle::drawPrimitive(e, o, p, w);
    }
}

void Style::drawControl(ControlElement e, const QStyleOption *o, QPainter *p, const QWidget *w) const {
    const QRect r = o->rect;
    switch (e) {
    case CE_PushButton: {
        const auto *b = qstyleoption_cast<const QStyleOptionButton *>(o);
        if (!b) break;
        paintRelief(p, r, reliefOf(o, b->features & QStyleOptionButton::Flat ? Relief::Flat : Relief::Raised));
        QStyleOptionButton label = *b;
        label.rect = contentRect(r);
        drawControl(CE_PushButtonLabel, &label, p, w);
        if (on(o, State_HasFocus)) paintFocus(p, contentRect(r, ReliefLines, 1));
        return;
    }
    case CE_MenuBarEmptyArea: p->fillRect(r, theme().surface); return;
    case CE_MenuBarItem: {
        const auto *m = qstyleoption_cast<const QStyleOptionMenuItem *>(o);
        if (!m) break;
        p->fillRect(r, theme().surface);
        const bool chosen = on(o, State_Selected) && on(o, State_Enabled);
        paintRelief(p, r, chosen ? (on(o, State_Sunken) ? Relief::Recessed : Relief::Raised) : Relief::Flat, 1);
        drawItemText(p, r, Qt::AlignCenter | Qt::TextShowMnemonic | Qt::TextSingleLine, m->palette, on(o, State_Enabled), m->text, QPalette::ButtonText);
        if (chosen && keyboard) paintFocus(p, contentRect(r, 1, 1));
        return;
    }
    case CE_MenuItem: {
        const auto *m = qstyleoption_cast<const QStyleOptionMenuItem *>(o);
        if (!m) break;
        if (m->menuItemType == QStyleOptionMenuItem::Separator) {
            const int y = r.center().y();
            if (!m->text.isEmpty()) { drawItemText(p, r.adjusted(6, 0, -6, 0), Qt::AlignLeft | Qt::AlignVCenter, m->palette, false, m->text, QPalette::ButtonText); return; }
            paintRelief(p, QRect(r.left() + 2, y, r.width() - 4, 2), Relief::Recessed, 1, {});
            return;
        }
        const bool enabled = on(o, State_Enabled), chosen = on(o, State_Selected) && enabled;
        paintRelief(p, r, !chosen ? Relief::Flat : on(o, State_Sunken) ? Relief::Recessed : Relief::Raised);
        const int icon = std::max(m->maxIconWidth, 18), pad = ReliefLines + 2;
        const QRect in = contentRect(r), left(in.left() + 2, in.top(), icon, in.height());
        if (m->checkType != QStyleOptionMenuItem::NotCheckable) {
            if (m->checked) paintGlyph(p, left, m->checkType == QStyleOptionMenuItem::Exclusive ? Glyph::Dot : Glyph::Check, textOf(o));
        } else if (!m->icon.isNull()) {
            const int size = w && w->property("iconSize").isValid() ? w->property("iconSize").toInt() : pixelMetric(PM_SmallIconSize, o, w);
            m->icon.paint(p, QRect(left.center().x() - size / 2 + 1, left.center().y() - size / 2 + 1, size, size), Qt::AlignCenter, enabled ? QIcon::Normal : QIcon::Disabled);
        }
        QRect t(left.right() + 6, in.top(), in.right() - pad - 12 - left.right() - 6, in.height());
        const QStringList parts = m->text.split('\t');
        p->save();
        p->setFont(m->font);
        const int flags = Qt::AlignVCenter | Qt::TextSingleLine | Qt::TextShowMnemonic;
        if (!enabled) drawItemText(p, t.translated(1, 1), Qt::AlignLeft | flags, theme().palette(), true, parts[0], QPalette::Light);
        drawItemText(p, t, Qt::AlignLeft | flags, m->palette, enabled, parts[0], QPalette::ButtonText);
        if (parts.size() > 1) drawItemText(p, t, Qt::AlignRight | flags, m->palette, enabled, parts[1], QPalette::ButtonText);
        p->restore();
        if (m->menuItemType == QStyleOptionMenuItem::SubMenu) paintGlyph(p, QRect(in.right() - 11, in.top(), 10, in.height()), Glyph::Right, textOf(o));
        if (chosen && keyboard) paintFocus(p, contentRect(r, ReliefLines, 1));
        return;
    }
    case CE_MenuEmptyArea: case CE_MenuHMargin: case CE_MenuVMargin: return;
    case CE_TabBarTabShape: {
        const auto *t = qstyleoption_cast<const QStyleOptionTab *>(o);
        if (!t) break;
        // A raised surface that is open towards its page. The chosen one has no line there.
        const bool chosen = on(o, State_Selected), south = t->shape == QTabBar::RoundedSouth || t->shape == QTabBar::TriangularSouth;
        const bool side = t->shape == QTabBar::RoundedWest || t->shape == QTabBar::RoundedEast || t->shape == QTabBar::TriangularWest || t->shape == QTabBar::TriangularEast;
        if (side) { paintRelief(p, r, chosen ? Relief::Recessed : reliefOf(o, Relief::Raised)); return; }
        const QRect visible = chosen ? r : south ? r.adjusted(0, 0, 0, -2) : r.adjusted(0, 2, 0, 0);
        p->save();
        p->setClipRect(visible.adjusted(0, 0, 0, 0), Qt::IntersectClip);
        QStyleOption s = *o;
        s.state &= ~(State_Sunken | State_On | State_Selected);
        paintRelief(p, south ? visible.adjusted(0, -4, 0, 0) : visible.adjusted(0, 0, 0, 4), chosen ? Relief::Raised : reliefOf(&s, Relief::Raised));
        p->restore();
        return;
    }
    case CE_TabBarTabLabel: {
        const auto *t = qstyleoption_cast<const QStyleOptionTab *>(o);
        if (!t) break;
        QStyleOptionTab n = *t;
        n.state &= ~State_HasFocus;
        QProxyStyle::drawControl(e, &n, p, w);
        if (on(o, State_HasFocus)) paintFocus(p, contentRect(r, ReliefLines, 2));
        return;
    }
    case CE_ProgressBarGroove: paintRelief(p, r, Relief::Recessed, 1); return;
    case CE_ProgressBarContents: {
        const auto *b = qstyleoption_cast<const QStyleOptionProgressBar *>(o);
        if (!b) break;
        const QRect in = contentRect(r, 1, 1);
        if (b->maximum <= b->minimum) return;
        const double part = double(b->progress - b->minimum) / (double(b->maximum) - b->minimum);
        // Raised blocks; the last one shows the rest.
        const int width = int(std::clamp(part, 0.0, 1.0) * in.width() + 0.5), step = std::max(6, in.height() * 2 / 3);
        for (int x = 0; x < width; x += step) paintRelief(p, QRect(in.left() + x, in.top(), std::min(step - 1, width - x), in.height()), Relief::Raised, 1, theme().shadow);
        return;
    }
    case CE_ScrollBarAddLine: case CE_ScrollBarSubLine: {
        paintRelief(p, r, reliefOf(o, Relief::Raised));
        const bool h = on(o, State_Horizontal), add = e == CE_ScrollBarAddLine;
        paintGlyph(p, r, h ? (add ? Glyph::Right : Glyph::Left) : add ? Glyph::Down : Glyph::Up, textOf(o));
        return;
    }
    case CE_ScrollBarSlider: paintRelief(p, r, on(o, State_Enabled) ? (on(o, State_MouseOver) ? Relief::Hovered : Relief::Raised) : Relief::Flat); return;
    case CE_ScrollBarAddPage: case CE_ScrollBarSubPage: p->fillRect(r, theme().highlight); return;
    case CE_HeaderSection: paintRelief(p, r, reliefOf(o, Relief::Raised), 1); return;
    case CE_HeaderEmptyArea: paintRelief(p, r, Relief::Raised, 1); return;
    case CE_Splitter: p->fillRect(r, theme().surface); return;
    case CE_ShapedFrame:
        if (const auto *f = qstyleoption_cast<const QStyleOptionFrame *>(o)) {
            if (f->frameShape == QFrame::HLine || f->frameShape == QFrame::VLine) {
                const QPoint c = r.center();
                paintRelief(p, f->frameShape == QFrame::HLine ? QRect(r.left(), c.y(), r.width(), 2) : QRect(c.x(), r.top(), 2, r.height()), Relief::Recessed, 1, {});
                return;
            }
            if (f->frameShape == QFrame::StyledPanel || f->frameShape == QFrame::Panel || f->frameShape == QFrame::WinPanel || f->frameShape == QFrame::Box) {
                paintRelief(p, r, on(o, State_Sunken) ? Relief::Recessed : on(o, State_Raised) ? Relief::Raised : qobject_cast<const QAbstractScrollArea *>(w) ? Relief::Recessed : Relief::Flat, std::clamp(f->lineWidth, 1, 2), {});
                return;
            }
        }
        break;
    case CE_ItemViewItem:
        if (const auto *v = qstyleoption_cast<const QStyleOptionViewItem *>(o)) {
            QStyleOptionViewItem n = *v;     // the surface shows the choice, not the colour of the text
            for (auto g : {QPalette::Active, QPalette::Inactive, QPalette::Disabled}) n.palette.setBrush(g, QPalette::HighlightedText, n.palette.brush(g, QPalette::Text));
            QProxyStyle::drawControl(e, &n, p, w);
            return;
        }
        break;
    case CE_ComboBoxLabel:
        if (const auto *c = qstyleoption_cast<const QStyleOptionComboBox *>(o)) {
            QStyleOptionComboBox n = *c;
            n.state &= ~(State_HasFocus | State_Selected);
            QProxyStyle::drawControl(e, &n, p, w);
            return;
        }
        break;
    case CE_RubberBand: paintRelief(p, r, Relief::Recessed, 1, {}); return;
    default: break;
    }
    QProxyStyle::drawControl(e, o, p, w);
}

void Style::drawComplexControl(ComplexControl c, const QStyleOptionComplex *o, QPainter *p, const QWidget *w) const {
    auto sub = [&](SubControl s) { return subControlRect(c, o, s, w); };
    auto part = [&](SubControl s) {          // the state of one button within the control
        QStyleOption n = *o;
        if (!(o->activeSubControls & s)) n.state &= ~(State_Sunken | State_MouseOver);
        n.state &= ~State_On;
        return reliefOf(&n, Relief::Raised);
    };
    switch (c) {
    case CC_ComboBox: {
        const auto *b = qstyleoption_cast<const QStyleOptionComboBox *>(o);
        if (!b) break;
        field(p, o);
        const QRect a = sub(SC_ComboBoxArrow);
        QStyleOption n = *o;
        n.state &= ~State_On;
        paintRelief(p, a, reliefOf(&n, Relief::Raised));
        paintGlyph(p, a, Glyph::Down, textOf(o));
        if (on(o, State_HasFocus) && !b->editable) paintFocus(p, sub(SC_ComboBoxEditField).adjusted(-1, 0, -1, 0));
        return;
    }
    case CC_SpinBox: {
        field(p, o);
        for (auto s : {SC_SpinBoxUp, SC_SpinBoxDown}) {
            const QRect b = sub(s);
            if (b.isEmpty()) continue;
            paintRelief(p, b, part(s), 1);
            paintGlyph(p, contentRect(b, 1), s == SC_SpinBoxUp ? Glyph::Up : Glyph::Down, textOf(o));
        }
        return;
    }
    case CC_Slider: {
        const auto *s = qstyleoption_cast<const QStyleOptionSlider *>(o);
        if (!s) break;
        const QRect g = sub(SC_SliderGroove), h = sub(SC_SliderHandle);
        paintRelief(p, s->orientation == Qt::Horizontal ? QRect(g.left(), h.center().y() - 1, g.width(), 4) : QRect(h.center().x() - 1, g.top(), 4, g.height()), Relief::Recessed);
        if (o->subControls & SC_SliderTickmarks) {
            QStyleOptionSlider n = *s;
            n.subControls = SC_SliderTickmarks;
            QProxyStyle::drawComplexControl(c, &n, p, w);
        }
        paintRelief(p, h, on(o, State_MouseOver) && on(o, State_Enabled) ? Relief::Hovered : Relief::Raised);
        if (on(o, State_HasFocus)) paintFocus(p, o->rect);
        return;
    }
    case CC_ToolButton: {
        const auto *b = qstyleoption_cast<const QStyleOptionToolButton *>(o);
        if (!b) break;
        const QRect main = sub(SC_ToolButton), menu = sub(SC_ToolButtonMenu);
        const Relief rest = on(o, State_AutoRaise) ? Relief::Flat : Relief::Raised;
        paintRelief(p, main, reliefOf(o, rest));
        QStyleOptionToolButton label = *b;
        label.rect = contentRect(main);
        if (b->features & QStyleOptionToolButton::HasMenu && !(b->features & QStyleOptionToolButton::MenuButtonPopup)) label.rect.adjust(0, 0, -7, 0);
        drawControl(CE_ToolButtonLabel, &label, p, w);
        if (b->features & QStyleOptionToolButton::MenuButtonPopup) { paintRelief(p, menu, reliefOf(o, rest)); paintGlyph(p, menu, Glyph::Down, textOf(o)); }
        else if (b->features & QStyleOptionToolButton::HasMenu) paintGlyph(p, QRect(main.right() - 10, main.top(), 8, main.height()), Glyph::Down, textOf(o));
        if (on(o, State_HasFocus)) paintFocus(p, contentRect(main, ReliefLines, 1));
        return;
    }
    default: break;
    }
    QProxyStyle::drawComplexControl(c, o, p, w);
}

int Style::pixelMetric(PixelMetric m, const QStyleOption *o, const QWidget *w) const {
    switch (m) {
    case PM_DefaultFrameWidth: case PM_SpinBoxFrameWidth: case PM_ComboBoxFrameWidth: case PM_ToolTipLabelFrameWidth: case PM_MenuPanelWidth: return ReliefLines;
    case PM_ButtonMargin: return 8;
    case PM_ButtonDefaultIndicator: case PM_MenuHMargin: case PM_MenuVMargin: case PM_MenuBarPanelWidth: case PM_TabBarTabShiftHorizontal: return 0;
    case PM_ButtonShiftHorizontal: case PM_ButtonShiftVertical: return 1;
    case PM_ScrollBarExtent: return 16;
    case PM_ScrollBarSliderMin: return 12;
    case PM_IndicatorWidth: case PM_IndicatorHeight: case PM_ExclusiveIndicatorWidth: case PM_ExclusiveIndicatorHeight: return 13;
    case PM_SmallIconSize: case PM_ButtonIconSize: case PM_TabBarIconSize: case PM_ListViewIconSize: return 16;
    case PM_ToolBarIconSize: return 16;
    case PM_LayoutLeftMargin: case PM_LayoutTopMargin: case PM_LayoutRightMargin: case PM_LayoutBottomMargin: return 8;
    case PM_LayoutHorizontalSpacing: case PM_LayoutVerticalSpacing: return 6;
    case PM_MenuBarHMargin: case PM_MenuBarVMargin: case PM_MenuBarItemSpacing: return 1;
    case PM_TabBarTabHSpace: return 18;
    case PM_TabBarTabVSpace: return 8;
    case PM_TabBarBaseOverlap: case PM_TabBarTabOverlap: return 2;
    case PM_TabBarTabShiftVertical: return 0;
    case PM_SplitterWidth: return 5;
    case PM_SliderThickness: case PM_SliderControlThickness: return 21;
    case PM_SliderLength: return 11;
    default: return QProxyStyle::pixelMetric(m, o, w);
    }
}
int Style::styleHint(StyleHint h, const QStyleOption *o, const QWidget *w, QStyleHintReturn *d) const {
    switch (h) {
    case SH_EtchDisabledText: case SH_MenuBar_MouseTracking: case SH_Menu_MouseTracking: case SH_ComboBox_ListMouseTracking: return 1;
    case SH_ItemView_ShowDecorationSelected: return 1;
    case SH_UnderlineShortcut: return 1;
    case SH_DialogButtonBox_ButtonsHaveIcons: case SH_DialogButtonLayout: return 0;
    case SH_ScrollBar_LeftClickAbsolutePosition: case SH_Menu_FlashTriggeredItem: case SH_Widget_Animate: case SH_Widget_Animation_Duration: return 0;
    case SH_Menu_SubMenuPopupDelay: return 150;
    default: return QProxyStyle::styleHint(h, o, w, d);
    }
}
QSize Style::sizeFromContents(ContentsType t, const QStyleOption *o, const QSize &s, const QWidget *w) const {
    switch (t) {
    case CT_PushButton: {
        const auto *b = qstyleoption_cast<const QStyleOptionButton *>(o);
        const bool words = b && !b->text.isEmpty();
        return QSize(std::max(s.width() + 2 * ReliefLines + 12, words ? 72 : 0), std::max(s.height() + 2 * ReliefLines + 4, 22));
    }
    case CT_MenuBarItem: return s + QSize(12, 6);
    case CT_MenuItem: {
        const auto *m = qstyleoption_cast<const QStyleOptionMenuItem *>(o);
        if (!m) break;
        if (m->menuItemType == QStyleOptionMenuItem::Separator) return QSize(10, m->text.isEmpty() ? 6 : s.height() + 4);
        const int size = w && w->property("iconSize").isValid() ? w->property("iconSize").toInt() : 16;
        return QSize(s.width() + std::max(m->maxIconWidth, 18) + 2 * ReliefLines + 36, std::max(m->fontMetrics.height(), size) + 2 * ReliefLines + 2);
    }
    case CT_ItemViewItem: return QProxyStyle::sizeFromContents(t, o, s, w) + QSize(4, 4);
    case CT_LineEdit: return s + QSize(2 * ReliefLines, 2 * ReliefLines + 1);
    case CT_ComboBox: return s + QSize(2 * ReliefLines + 20, 2 * ReliefLines + 1);
    case CT_HeaderSection: return QProxyStyle::sizeFromContents(t, o, s, w) + QSize(4, 2);
    default: break;
    }
    return QProxyStyle::sizeFromContents(t, o, s, w);
}
QRect Style::subControlRect(ComplexControl c, const QStyleOptionComplex *o, SubControl s, const QWidget *w) const {
    if (c == CC_ComboBox) {
        const QRect in = contentRect(o->rect), arrow(in.right() - 15, in.top(), 16, in.height());
        if (s == SC_ComboBoxArrow) return visualRect(o->direction, o->rect, arrow);
        if (s == SC_ComboBoxEditField) return visualRect(o->direction, o->rect, QRect(in.left() + 1, in.top(), in.width() - 18, in.height()));
    }
    if (c == CC_SpinBox) {
        const auto *b = qstyleoption_cast<const QStyleOptionSpinBox *>(o);
        const QRect in = contentRect(o->rect);
        const int width = b && b->buttonSymbols == QAbstractSpinBox::NoButtons ? 0 : 16, half = in.height() / 2;
        if (s == SC_SpinBoxUp) return width ? visualRect(o->direction, o->rect, QRect(in.right() - width + 1, in.top(), width, half)) : QRect();
        if (s == SC_SpinBoxDown) return width ? visualRect(o->direction, o->rect, QRect(in.right() - width + 1, in.top() + half, width, in.height() - half)) : QRect();
        if (s == SC_SpinBoxEditField) return visualRect(o->direction, o->rect, in.adjusted(1, 0, -width, 0));
    }
    return QProxyStyle::subControlRect(c, o, s, w);
}
void applyStyle(QApplication &a) {
    a.setStyle(new Style);
    a.setPalette(Theme::current().palette());
    a.setFont(Theme::current().font());
}
}
