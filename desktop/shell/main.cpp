#include "../ui/style.h"
#include "shell.h"
#include <QApplication>
#include <QPixmapCache>
#include <QTextStream>
int main(int argc, char **argv) {
    QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QCoreApplication::setAttribute(Qt::AA_DontCreateNativeWidgetSiblings);
    QApplication app(argc, argv);
    app.setApplicationName("aios-shell"); app.setApplicationVersion(AIOS_DESKTOP_VERSION);
    app.setQuitOnLastWindowClosed(false);
    QTextStream err(stderr);
    if (app.platformName() != "xcb") { err << "aios-shell needs an X11 display\n"; return 1; }
    if (!qEnvironmentVariable("XDG_RUNTIME_DIR").startsWith('/')) { err << "aios-shell needs XDG_RUNTIME_DIR\n"; return 1; }
    aios::applyStyle(app);
    // Every window brings an icon of its own, and Qt keeps them for up to 10 MiB. What is
    // seen at a time needs a tenth of it, in the size of this display.
    QPixmapCache::setCacheLimit(int(1024 * app.devicePixelRatio() * app.devicePixelRatio()));
    Shell shell;
    QString error;
    if (!shell.listen(&error)) { err << "aios-shell: " << error << '\n'; return 2; }
    return app.exec();
}
