// What the shell needs from X11 beyond Qt: other windows, its own places on the
// screen, and the system tray.
#pragma once
#include <QAbstractNativeEventFilter>
#include <QHash>
#include <QIcon>
#include <QTimer>
#include <QWidget>
#include <functional>
#include <optional>
#include <xcb/xcb.h>

struct OtherWindow {
    xcb_window_t id;
    QString title, name;                     // name: the program's class
    QString group;                           // the more general of the two names it has
    qint64 pid;                              // as it says itself, on this computer; 0: it does not
    bool active, minimized, urgent;
    bool operator==(const OtherWindow &) const = default;
};
class X11 : public QObject, QAbstractNativeEventFilter {
    Q_OBJECT
public:
    static X11 &get();
    const QList<OtherWindow> &windows() const { return windows_; }
    QIcon icon(xcb_window_t);
    void activate(xcb_window_t);
    void minimize(xcb_window_t);
    void close(xcb_window_t);
    // Milliseconds since a key, button or the pointer was used, whatever for; -1: unknown.
    qint64 idle();
    void askForHelp(xcb_window_t);           // "What's this?" of the window
    void toggleDesktop();
    // A menu needs the keyboard. After a shortcut the window manager still has it until
    // the key is let go; then, or after a second at most, this calls back.
    void whenKeyboardIsFree(std::function<void()>);                    // minimize everything, or undo that
    // Before the widget is shown. type: DESKTOP, DOCK or NORMAL.
    void place(WId, const char *name, const char *type);
    // A window that the X server alone fills, over all screens. Not known to Qt.
    WId sheet(const char *title, const QColor &);
    void cover(WId);                         // as large as all screens are now
    void map(WId);
    void destroy(WId);
    void passKeyboard(WId from, WId to);     // to lies in from, which is a sheet
    void reserveBottom(QWidget *, int devicePixels);
signals:
    void windowsChanged();
    void pressed(WId sheet, int button);
private:
    friend class Tray;
    X11();
    bool nativeEventFilter(const QByteArray &, void *, qintptr *) override;
    xcb_atom_t atom(const char *);
    QByteArray property(xcb_window_t, const char *name, quint32 most = 4096);
    void watch(xcb_window_t, quint32 events);
    void tell(xcb_window_t about, const char *message, quint32 a, quint32 b = 0, quint32 c = 0);
    void read();
    void passOn();
    xcb_connection_t *c;
    xcb_window_t root;
    int screen = 0;
    xcb_window_t outer_ = 0, inner_ = 0;
    std::optional<quint32> given_;           // when the window manager gave outer_ the keyboard
    QHash<QByteArray, xcb_atom_t> atoms_;
    QList<OtherWindow> windows_;
    QHash<xcb_window_t, QIcon> icons_;
    QList<xcb_window_t> hidden_;
    QTimer settle_;
    int canIdle_ = -1;
    class Tray *tray_ = nullptr;
};
// Holds the icons of programs that use the X11 system tray protocol.
class Tray : public QWidget {
    Q_OBJECT
public:
    explicit Tray(int iconSize, QWidget *parent = nullptr);
    ~Tray() override;
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override { return sizeHint(); }
    int count() const { return int(icons_.size()); }
protected:
    void resizeEvent(QResizeEvent *) override { arrange(); }
    void showEvent(QShowEvent *) override { arrange(); }
    void paintEvent(QPaintEvent *) override;
private:
    friend class X11;
    void dock(xcb_window_t);
    void gone(xcb_window_t);
    void arrange();
    QList<xcb_window_t> icons_;
    xcb_window_t owner_ = 0;
    int size_;
};
