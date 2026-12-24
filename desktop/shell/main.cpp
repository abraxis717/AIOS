#include "../ui/style.h"
#include "shell.h"
#include <QApplication>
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
    Shell shell;
    QString error;
    if (!shell.listen(&error)) { err << "aios-shell: " << error << '\n'; return 2; }
    return app.exec();
}
