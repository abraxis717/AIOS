// window TITLE [--tray]: a plain window for the session test. Prints when it is shown.
#include <QApplication>
#include <QLabel>
#include <QPainter>
#include <QSystemTrayIcon>
#include <QTimer>
#include <cstdio>
struct Window : QLabel {
    using QLabel::QLabel;
    bool told = false;
    void paintEvent(QPaintEvent *e) override { QLabel::paintEvent(e); if (!told) { told = true; puts("shown"); fflush(stdout); } }
};
int main(int argc, char **argv) {
    QApplication app(argc, argv);
    Window w(app.arguments().value(1)); w.setWindowTitle(w.text()); w.resize(240, 120); w.setAlignment(Qt::AlignCenter); w.show();
    QSystemTrayIcon tray;
    if (argc > 2) { QPixmap p(16, 16); p.fill(Qt::red); tray.setIcon(p); tray.show(); app.setQuitOnLastWindowClosed(false); }
    return app.exec();
}
