// aios-shellctl: one line to the running desktop over its private socket.
#include "local.h"
#include <QCoreApplication>
#include <QTextStream>
int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    const QStringList a = app.arguments().mid(1);
    if (a.isEmpty() || a[0].startsWith('-')) {
        QTextStream(stderr) << "usage: aios-shellctl start | menu | metro [PAGE] | search | show-desktop | terminal |\n"
                               "                     reload | state | help WINDOW | logout\n";
        return 2;
    }
    QString answer;
    switch (aios::tellShell(a.join(' '), &answer)) {
    case aios::Told::NobodyListens: QTextStream(stderr) << "no desktop is running here\n"; return 3;
    case aios::Told::NoAnswer: QTextStream(stderr) << "the desktop did not answer\n"; return 1;
    case aios::Told::Answered: break;
    }
    if (answer != "ok") QTextStream(answer.startsWith("error") ? stderr : stdout) << answer << '\n';
    return answer.startsWith("error") ? 1 : 0;
}
