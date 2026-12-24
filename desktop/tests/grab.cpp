// grab FILE [X Y W H]: the screen, or a part of it, in device pixels, as PNG.
#include <QGuiApplication>
#include <QPixmap>
#include <QScreen>
int main(int argc, char **argv) {
    qunsetenv("QT_SCALE_FACTOR");
    QGuiApplication app(argc, argv);
    QImage i = app.primaryScreen()->grabWindow(0, 0, 0, app.primaryScreen()->geometry().width(), app.primaryScreen()->geometry().height()).toImage().convertToFormat(QImage::Format_RGB32);
    if (argc == 6) i = i.copy(atoi(argv[2]), atoi(argv[3]), atoi(argv[4]), atoi(argv[5]));
    return argc >= 2 && i.save(argv[1]) ? 0 : 1;
}
