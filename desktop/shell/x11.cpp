#include "x11.h"
#include "../ui/relief.h"
#include <QGuiApplication>
#include <QPainter>
#include <QScreen>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <unistd.h>
#include <xcb/screensaver.h>

namespace {
template <class T> std::unique_ptr<T, decltype(&std::free)> own(T *p) { return {p, &std::free}; }
template <class T> QList<T> list(const QByteArray &b) {
    QList<T> r(b.size() / qsizetype(sizeof(T)));
    std::memcpy(r.data(), b.constData(), size_t(r.size()) * sizeof(T));
    return r;
}
}
X11 &X11::get() { static X11 x; return x; }
X11::X11() {
    c = qApp->nativeInterface<QNativeInterface::QX11Application>()->connection();
    root = xcb_setup_roots_iterator(xcb_get_setup(c)).data->root;
    watch(root, XCB_EVENT_MASK_PROPERTY_CHANGE);
    qApp->installNativeEventFilter(this);
    settle_.setSingleShot(true);
    settle_.setInterval(20);                 // several changes come together
    connect(&settle_, &QTimer::timeout, this, &X11::read);
    read();
}
xcb_atom_t X11::atom(const char *name) {
    auto &a = atoms_[name];
    if (!a) if (auto r = own(xcb_intern_atom_reply(c, xcb_intern_atom(c, 0, quint16(strlen(name)), name), nullptr))) a = r->atom;
    return a;
}
QByteArray X11::property(xcb_window_t w, const char *name, quint32 most) {
    auto r = own(xcb_get_property_reply(c, xcb_get_property(c, 0, w, atom(name), XCB_GET_PROPERTY_TYPE_ANY, 0, most), nullptr));
    return r ? QByteArray(static_cast<const char *>(xcb_get_property_value(r.get())), xcb_get_property_value_length(r.get())) : QByteArray();
}
void X11::watch(xcb_window_t w, quint32 events) {
    // Qt has its own interest in some windows; add to it.
    auto r = own(xcb_get_window_attributes_reply(c, xcb_get_window_attributes(c, w), nullptr));
    if (!r) return;
    const quint32 v = r->your_event_mask | events;
    if (v != r->your_event_mask) xcb_change_window_attributes(c, w, XCB_CW_EVENT_MASK, &v);
}
void X11::tell(xcb_window_t about, const char *message, quint32 a, quint32 b, quint32 d) {
    xcb_client_message_event_t e{};
    e.response_type = XCB_CLIENT_MESSAGE; e.format = 32; e.window = about; e.type = atom(message);
    e.data.data32[0] = a; e.data.data32[1] = b; e.data.data32[2] = d;
    xcb_send_event(c, 0, root, XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY | XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT, reinterpret_cast<const char *>(&e));
    xcb_flush(c);
}
void X11::read() {
    const auto ids = list<xcb_window_t>(property(root, "_NET_CLIENT_LIST"));
    const xcb_window_t active = list<xcb_window_t>(property(root, "_NET_ACTIVE_WINDOW")).value(0);
    QList<OtherWindow> now;
    for (const xcb_window_t w : ids) {
        const auto types = list<xcb_atom_t>(property(w, "_NET_WM_WINDOW_TYPE")), states = list<xcb_atom_t>(property(w, "_NET_WM_STATE"));
        if (types.contains(atom("_NET_WM_WINDOW_TYPE_DOCK")) || types.contains(atom("_NET_WM_WINDOW_TYPE_DESKTOP")) || states.contains(atom("_NET_WM_STATE_SKIP_TASKBAR"))) continue;
        watch(w, XCB_EVENT_MASK_PROPERTY_CHANGE);
        QByteArray title = property(w, "_NET_WM_NAME");
        const QString text = title.isEmpty() ? QString::fromLatin1(property(w, "WM_NAME")) : QString::fromUtf8(title);
        const auto hints = list<quint32>(property(w, "WM_HINTS"));
        const auto names = property(w, "WM_CLASS").split('\0');
        // What a program on another computer says about its process means nothing here.
        char here[256] = "";
        ::gethostname(here, sizeof here - 1);
        const QByteArray machine = property(w, "WM_CLIENT_MACHINE");
        const qint64 pid = machine.isEmpty() || machine == here || machine.startsWith("localhost") ? qint64(list<quint32>(property(w, "_NET_WM_PID")).value(0)) : 0;
        now << OtherWindow{w, text, QString::fromLatin1(names.value(0)), QString::fromLatin1(names.value(1).isEmpty() ? names.value(0) : names.value(1)), pid, w == active,
                           states.contains(atom("_NET_WM_STATE_HIDDEN")), states.contains(atom("_NET_WM_STATE_DEMANDS_ATTENTION")) || (hints.value(0) & 256)};
    }
    // In the order they appeared, for as long as they are there. fvwm lists the newest first.
    std::reverse(now.begin(), now.end());
    auto place = [this](const OtherWindow &w) {
        for (qsizetype i = 0; i < windows_.size(); i++) if (windows_[i].id == w.id) return i;
        return windows_.size();
    };
    std::stable_sort(now.begin(), now.end(), [&](const auto &a, const auto &b) { return place(a) < place(b); });
    for (auto it = icons_.begin(); it != icons_.end();) it = ids.contains(it.key()) ? ++it : icons_.erase(it);
    if (now != windows_) { windows_ = now; emit windowsChanged(); }
}
QIcon X11::icon(xcb_window_t w) {
    if (icons_.contains(w)) return icons_[w];
    const auto v = list<quint32>(property(w, "_NET_WM_ICON", 200000));
    QIcon i;
    for (qsizetype at = 0; at + 2 < v.size();) {
        const qsizetype width = v[at], height = v[at + 1];
        if (width < 1 || height < 1 || width > 512 || height > 512 || at + 2 + width * height > v.size()) break;
        i.addPixmap(QPixmap::fromImage(QImage(reinterpret_cast<const uchar *>(v.constData() + at + 2), int(width), int(height), QImage::Format_ARGB32).copy()));
        at += 2 + width * height;
    }
    return icons_[w] = i;
}
void X11::activate(xcb_window_t w) { tell(w, "_NET_ACTIVE_WINDOW", 2, XCB_CURRENT_TIME); }
void X11::minimize(xcb_window_t w) { tell(w, "WM_CHANGE_STATE", 3); }
void X11::close(xcb_window_t w) { tell(w, "_NET_CLOSE_WINDOW", XCB_CURRENT_TIME, 2); }
qint64 X11::idle() {
    if (canIdle_ < 0) { const auto *e = xcb_get_extension_data(c, &xcb_screensaver_id); canIdle_ = e && e->present; }
    if (!canIdle_) return -1;
    const auto r = own(xcb_screensaver_query_info_reply(c, xcb_screensaver_query_info(c, root), nullptr));
    return r ? qint64(r->ms_since_user_input) : -1;
}
void X11::askForHelp(xcb_window_t w) {
    if (!list<xcb_atom_t>(property(w, "WM_PROTOCOLS")).contains(atom("_NET_WM_CONTEXT_HELP"))) return;
    xcb_client_message_event_t e{};
    e.response_type = XCB_CLIENT_MESSAGE; e.format = 32; e.window = w; e.type = atom("WM_PROTOCOLS");
    e.data.data32[0] = atom("_NET_WM_CONTEXT_HELP");
    xcb_send_event(c, 0, w, 0, reinterpret_cast<const char *>(&e));
    xcb_flush(c);
}
void X11::toggleDesktop() {
    read();                                  // as it is now, not as last heard
    QList<xcb_window_t> open;
    for (const auto &w : windows_) if (!w.minimized) open << w.id;
    if (open.isEmpty()) { for (const auto w : hidden_) activate(w); hidden_.clear(); }
    else { hidden_ = open; for (const auto w : open) minimize(w); }
}
void X11::whenKeyboardIsFree(std::function<void()> then) {
    auto left = std::make_shared<int>(50);
    auto *timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, [this, left, timer, then] {
        auto *r = xcb_grab_keyboard_reply(c, xcb_grab_keyboard(c, 0, root, XCB_CURRENT_TIME, XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC), nullptr);
        const bool free_ = r && r->status == XCB_GRAB_STATUS_SUCCESS;
        ::free(r);
        if (free_) { xcb_ungrab_keyboard(c, XCB_CURRENT_TIME); xcb_flush(c); }
        if (!free_ && --*left) return;
        timer->deleteLater(); timer->stop();
        then();
    });
    timer->start(20);
}
WId X11::sheet(const char *title, const QColor &colour) {
    const auto *s = xcb_setup_roots_iterator(xcb_get_setup(c)).data;
    const auto r = own(xcb_alloc_color_reply(c, xcb_alloc_color(c, s->default_colormap, quint16(colour.red() * 257), quint16(colour.green() * 257), quint16(colour.blue() * 257)), nullptr));
    const quint32 v[] = {r ? r->pixel : s->black_pixel, XCB_EVENT_MASK_BUTTON_PRESS | XCB_EVENT_MASK_FOCUS_CHANGE};
    const xcb_window_t w = xcb_generate_id(c);
    xcb_create_window(c, XCB_COPY_FROM_PARENT, w, root, 0, 0, 1, 1, 0, XCB_WINDOW_CLASS_INPUT_OUTPUT, XCB_COPY_FROM_PARENT, XCB_CW_BACK_PIXEL | XCB_CW_EVENT_MASK, v);
    for (const char *n : {"WM_NAME", "_NET_WM_NAME"}) xcb_change_property(c, XCB_PROP_MODE_REPLACE, w, atom(n), *n == 'W' ? xcb_atom_t(XCB_ATOM_STRING) : atom("UTF8_STRING"), 8, quint32(strlen(title)), title);
    const quint32 hints[9] = {1, 1};         // wants the keyboard
    xcb_change_property(c, XCB_PROP_MODE_REPLACE, w, atom("WM_HINTS"), atom("WM_HINTS"), 32, 9, hints);
    const xcb_atom_t takes = atom("WM_TAKE_FOCUS");      // and wants to hear when it is given
    xcb_change_property(c, XCB_PROP_MODE_REPLACE, w, atom("WM_PROTOCOLS"), XCB_ATOM_ATOM, 32, 1, &takes);
    return w;
}
void X11::cover(WId w) {
    const auto g = own(xcb_get_geometry_reply(c, xcb_get_geometry(c, root), nullptr));
    if (!g) return;
    const quint32 v[] = {0, 0, g->width, g->height};
    const quint32 hints[18] = {1 | 2 | 4 | 8, 0, 0, g->width, g->height};       // position and size as asked for
    xcb_change_property(c, XCB_PROP_MODE_REPLACE, xcb_window_t(w), atom("WM_NORMAL_HINTS"), atom("WM_SIZE_HINTS"), 32, 18, hints);
    xcb_configure_window(c, xcb_window_t(w), XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y | XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT, v);
    xcb_flush(c);
}
void X11::map(WId w) { xcb_map_window(c, xcb_window_t(w)); xcb_flush(c); }
void X11::destroy(WId w) { if (outer_ == w) outer_ = 0; xcb_destroy_window(c, xcb_window_t(w)); xcb_flush(c); }
void X11::place(WId w, const char *name, const char *type) {
    const xcb_window_t id = xcb_window_t(w);
    const QByteArray both = QByteArray(name) + '\0' + name + '\0';
    xcb_change_property(c, XCB_PROP_MODE_REPLACE, id, atom("WM_CLASS"), XCB_ATOM_STRING, 8, quint32(both.size()), both.constData());
    const xcb_atom_t kind = atom(QByteArray("_NET_WM_WINDOW_TYPE_").append(type).constData());
    xcb_change_property(c, XCB_PROP_MODE_REPLACE, id, atom("_NET_WM_WINDOW_TYPE"), XCB_ATOM_ATOM, 32, 1, &kind);
    const xcb_atom_t states[] = {atom("_NET_WM_STATE_SKIP_TASKBAR"), atom("_NET_WM_STATE_SKIP_PAGER"), atom("_NET_WM_STATE_ABOVE")};
    xcb_change_property(c, XCB_PROP_MODE_REPLACE, id, atom("_NET_WM_STATE"), XCB_ATOM_ATOM, 32, strcmp(type, "NORMAL") ? 2 : 3, states);
}
void X11::passKeyboard(WId from, WId to) { outer_ = xcb_window_t(from); inner_ = xcb_window_t(to); given_.reset(); }
// With the time at which the window manager gave it, not the present one: the server ignores
// requests older than the last, and the window manager may just be giving it to a new window.
void X11::passOn() {
    if (!given_) return;
    xcb_grab_server(c);                      // nobody takes it between the question and the answer
    const auto r = own(xcb_get_input_focus_reply(c, xcb_get_input_focus(c), nullptr));
    if (r && r->focus == outer_) xcb_set_input_focus(c, XCB_INPUT_FOCUS_PARENT, inner_, *given_);
    xcb_ungrab_server(c);
    xcb_flush(c);
}
void X11::reserveBottom(QWidget *w, int height) {
    quint32 v[12] = {};
    v[3] = quint32(height);
    v[10] = 0; v[11] = quint32(std::lround(w->screen()->geometry().width() * w->devicePixelRatioF())) - 1;
    const xcb_window_t id = xcb_window_t(w->winId());
    xcb_change_property(c, XCB_PROP_MODE_REPLACE, id, atom("_NET_WM_STRUT_PARTIAL"), XCB_ATOM_CARDINAL, 32, 12, v);
    xcb_change_property(c, XCB_PROP_MODE_REPLACE, id, atom("_NET_WM_STRUT"), XCB_ATOM_CARDINAL, 32, 4, v);
    xcb_flush(c);
}
bool X11::nativeEventFilter(const QByteArray &type, void *message, qintptr *) {
    if (type != "xcb_generic_event_t") return false;
    const auto *e = static_cast<const xcb_generic_event_t *>(message);
    switch (e->response_type & 0x7f) {
    case XCB_PROPERTY_NOTIFY: {
        const auto *p = reinterpret_cast<const xcb_property_notify_event_t *>(e);
        if (p->atom == atom("_NET_WM_ICON")) icons_.remove(p->window);
        for (const char *n : {"_NET_CLIENT_LIST", "_NET_ACTIVE_WINDOW", "_NET_WM_NAME", "WM_NAME", "_NET_WM_STATE", "WM_HINTS", "_NET_WM_ICON"})
            if (p->atom == atom(n)) { settle_.start(); break; }
        break;
    }
    case XCB_CLIENT_MESSAGE: {
        const auto *m = reinterpret_cast<const xcb_client_message_event_t *>(e);
        if (outer_ && m->window == outer_ && m->type == atom("WM_PROTOCOLS") && m->data.data32[0] == atom("WM_TAKE_FOCUS")) { given_ = m->data.data32[1]; passOn(); return true; }
        if (tray_ && m->window == tray_->owner_ && m->type == atom("_NET_SYSTEM_TRAY_OPCODE") && m->data.data32[1] == 0) { tray_->dock(m->data.data32[2]); return true; }
        break;
    }
    case XCB_BUTTON_PRESS: {
        const auto *b = reinterpret_cast<const xcb_button_press_event_t *>(e);
        if (outer_ && b->event == outer_) { emit pressed(outer_, b->detail); return true; }
        break;
    }
    case XCB_FOCUS_IN: {
        const auto *f = reinterpret_cast<const xcb_focus_in_event_t *>(e);
        if (!outer_ || f->event != outer_) break;
        // The sheet also hears of what happens inside it and of grabs. Only when it is given
        // the keyboard itself, and still has it, is that passed on.
        const bool itself = f->detail == XCB_NOTIFY_DETAIL_ANCESTOR || f->detail == XCB_NOTIFY_DETAIL_INFERIOR || f->detail == XCB_NOTIFY_DETAIL_NONLINEAR;
        if (!itself || f->mode == XCB_NOTIFY_MODE_GRAB || f->mode == XCB_NOTIFY_MODE_UNGRAB) return true;
        passOn();
        return true;
    }
    case XCB_DESTROY_NOTIFY: if (tray_) tray_->gone(reinterpret_cast<const xcb_destroy_notify_event_t *>(e)->window); break;
    case XCB_REPARENT_NOTIFY: {
        const auto *r = reinterpret_cast<const xcb_reparent_notify_event_t *>(e);
        if (tray_ && r->parent != xcb_window_t(tray_->winId())) tray_->gone(r->window);
        break;
    }
    default: break;
    }
    return false;
}

Tray::Tray(int iconSize, QWidget *parent) : QWidget(parent), size_(iconSize) {
    setAttribute(Qt::WA_DontCreateNativeAncestors);
    setAttribute(Qt::WA_NativeWindow);
    X11 &x = X11::get();
    owner_ = xcb_generate_id(x.c);
    xcb_create_window(x.c, XCB_COPY_FROM_PARENT, owner_, x.root, -1, -1, 1, 1, 0, XCB_WINDOW_CLASS_INPUT_ONLY, XCB_COPY_FROM_PARENT, 0, nullptr);
    const QByteArray name = "_NET_SYSTEM_TRAY_S" + QByteArray::number(x.screen);
    auto r = own(xcb_get_selection_owner_reply(x.c, xcb_get_selection_owner(x.c, x.atom(name)), nullptr));
    if (r && r->owner && !x.tray_) return;   // another tray is there; leave it alone
    xcb_set_selection_owner(x.c, owner_, x.atom(name), XCB_CURRENT_TIME);
    x.tray_ = this;
    xcb_client_message_event_t e{};
    e.response_type = XCB_CLIENT_MESSAGE; e.format = 32; e.window = x.root; e.type = x.atom("MANAGER");
    e.data.data32[0] = XCB_CURRENT_TIME; e.data.data32[1] = x.atom(name); e.data.data32[2] = owner_;
    xcb_send_event(x.c, 0, x.root, XCB_EVENT_MASK_STRUCTURE_NOTIFY, reinterpret_cast<const char *>(&e));
    xcb_flush(x.c);
}
Tray::~Tray() {
    X11 &x = X11::get();
    if (x.tray_ == this) x.tray_ = nullptr;
    // The icons belong to other programs, which dock again with the next tray.
    for (const auto w : icons_) { xcb_unmap_window(x.c, w); xcb_reparent_window(x.c, w, x.root, 0, 0); }
    xcb_destroy_window(x.c, owner_);
    xcb_flush(x.c);
}
QSize Tray::sizeHint() const { return QSize(icons_.isEmpty() ? 0 : int(icons_.size()) * (size_ + 2), size_); }
void Tray::paintEvent(QPaintEvent *) { QPainter(this).fillRect(rect(), aios::Theme::current().surface); }
void Tray::dock(xcb_window_t w) {
    if (icons_.contains(w) || icons_.size() >= 32) return;
    X11 &x = X11::get();
    x.watch(w, XCB_EVENT_MASK_STRUCTURE_NOTIFY | XCB_EVENT_MASK_PROPERTY_CHANGE);
    xcb_change_save_set(x.c, XCB_SET_MODE_INSERT, w);
    xcb_reparent_window(x.c, w, xcb_window_t(winId()), 0, 0);
    xcb_client_message_event_t e{};          // XEMBED_EMBEDDED_NOTIFY
    e.response_type = XCB_CLIENT_MESSAGE; e.format = 32; e.window = w; e.type = x.atom("_XEMBED");
    e.data.data32[0] = XCB_CURRENT_TIME; e.data.data32[3] = quint32(winId());
    xcb_send_event(x.c, 0, w, 0, reinterpret_cast<const char *>(&e));
    xcb_map_window(x.c, w);
    icons_ << w;
    updateGeometry(); arrange();
}
void Tray::gone(xcb_window_t w) { if (icons_.removeAll(w)) { updateGeometry(); arrange(); } }
void Tray::arrange() {
    X11 &x = X11::get();
    const qreal s = devicePixelRatioF();
    const quint32 side = quint32(std::lround(size_ * s));
    for (qsizetype i = 0; i < icons_.size(); i++) {
        const quint32 v[] = {quint32(std::lround(i * (size_ + 2) * s)), quint32(std::lround((height() - size_) * s / 2)), side, side};
        xcb_configure_window(x.c, icons_[i], XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y | XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT, v);
    }
    xcb_flush(x.c);
}
