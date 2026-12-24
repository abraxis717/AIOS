#include "../ui/icons.h"
#include "../ui/style.h"
#include "window.h"
#include <QApplication>
int main(int argc, char **argv) {
    QApplication app(argc, argv);
    app.setApplicationName("aios-chat"); app.setApplicationVersion(AIOS_DESKTOP_VERSION); app.setDesktopFileName("aios-chat");
    aios::applyStyle(app);
    app.setWindowIcon(aios::icon("aios-chat"));
    ChatWindow w;
    w.show();
    return app.exec();
}
