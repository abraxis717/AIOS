// aios-shellctl: one line to the running desktop over its private socket.
#include <QCoreApplication>
#include <QLocalSocket>
#include <QTextStream>
int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    const QStringList a = app.arguments().mid(1);
    if (a.isEmpty() || a[0].startsWith('-')) {
        QTextStream(stderr) << "usage: aios-shellctl start | metro [PAGE] | search | show-desktop | terminal | reload |\n"
                               "                     state | help WINDOW | logout\n";
        return 2;
    }
    QLocalSocket s;
    s.connectToServer(qEnvironmentVariable("XDG_RUNTIME_DIR", "/nonexistent") + "/aios-shell.sock");
    if (!s.waitForConnected(1000)) { QTextStream(stderr) << "no desktop is running here\n"; return 3; }
    s.write(a.join(' ').toUtf8() + '\n');
    QByteArray answer;
    while (!answer.endsWith("\n.\n") && s.waitForReadyRead(10000)) answer += s.readAll();
    if (!answer.endsWith("\n.\n")) { QTextStream(stderr) << "the desktop did not answer\n"; return 1; }
    answer.chop(3);
    if (answer != "ok") QTextStream(answer.startsWith("error") ? stderr : stdout) << QString::fromUtf8(answer) << '\n';
    return answer.startsWith("error") ? 1 : 0;
}
