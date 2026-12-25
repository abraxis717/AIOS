// aios-chatctl: the chat's service from a terminal or a script.
#include "../config/config.h"
#include "adapter.h"
#include <QCoreApplication>
#include <QFile>
#include <QJsonDocument>
#include <QProcess>
#include <QTextStream>
using namespace aios;
static QTextStream out(stdout), err(stderr);
int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    QStringList a = app.arguments().mid(1);
    const QString c = a.isEmpty() ? QString() : a.takeFirst();
    if (c == "show" || c == "validate" || c == "set" || c == "unset" || c == "reset") {   // one implementation of these
        return QProcess::execute("aios-config", QStringList{c, "chat"} + a);
    }
    const auto l = Config::load("chat");
    for (const QString &p : l.problems) err << "configuration: " << p << '\n';
    err.flush();
    ChatAdapter adapter(l.value);
    if (c == "test" && a.isEmpty()) {
        int code = 1;
        QObject::connect(&adapter, &ChatAdapter::tested, &app, [&](bool ok, const QString &what) { (ok ? out : err) << what << '\n'; code = ok ? 0 : 1; app.quit(); }, Qt::QueuedConnection);
        adapter.test();
        app.exec();
        return code;
    }
    if (c == "status" && a.isEmpty()) {
        const QJsonObject s = l.value["service"].toObject();
        auto say = [](const char *what, const QString &how) { out << QString(what).leftJustified(15) << how << '\n'; };
        say("configuration", l.problems.isEmpty() ? "valid" : "problems, see above");
        say("endpoint", adapter.configured() ? s["endpoint"].toString() : "none");
        say("reached", s["endpoint"].toString().startsWith("service:") ? "as a local service" : s["endpoint"].toString().startsWith("unix:") ? "by HTTP over a socket" : adapter.configured() ? "by HTTP" : "-");
        say("asks for", QString(s["stream"].toBool() ? "the answer in pieces" : "the answer as a whole") + ", sends " + (s["request"] == "text" ? "the new text only" : "the conversation"));
        say("waits", QString("%1 ms to be taken, %2 ms of silence").arg(s["connect_timeout_ms"].toInt()).arg(s["idle_timeout_ms"].toInt()));
        say("transcripts", l.value["transcript"].toObject()["save"].toBool() ? "are written" : "are not written");
        int code = 1;
        QObject::connect(&adapter, &ChatAdapter::tested, &app, [&](bool ok, const QString &what) { say("service", ok ? what : "not reached: " + what); code = ok ? 0 : 1; app.quit(); }, Qt::QueuedConnection);
        adapter.test();
        app.exec();
        return code;
    }
    if (c == "send" && a.size() <= 1) {
        QString text = a.value(0);
        if (a.isEmpty() || text == "-") { QFile in; if (!in.open(stdin, QIODevice::ReadOnly)) return 1; text = QString::fromUtf8(in.readAll()).trimmed(); }
        if (text.isEmpty()) { err << "nothing to send\n"; return 2; }
        int code = 0;
        QObject::connect(&adapter, &ChatAdapter::piece, &app, [](const QString &t) { out << t; out.flush(); });
        QObject::connect(&adapter, &ChatAdapter::progress, &app, [](const QString &t) { err << '[' << t << "]\n"; err.flush(); });
        QObject::connect(&adapter, &ChatAdapter::finished, &app, [&] { out << '\n'; app.quit(); }, Qt::QueuedConnection);
        QObject::connect(&adapter, &ChatAdapter::failed, &app, [&](const QString &why) { out << '\n'; out.flush(); err << "failed: " << why << '\n'; code = 1; app.quit(); }, Qt::QueuedConnection);
        adapter.send({{true, text}});
        app.exec();
        return code;
    }
    err << "usage: aios-chatctl test                 does a service listen where one is configured?\n"
           "       aios-chatctl status               that, and what is configured\n"
           "       aios-chatctl send [TEXT | -]      one message; the answer goes to standard output\n"
           "       aios-chatctl show [KEY] | validate [FILE] | set KEY VALUE | unset KEY | reset\n\n"
           "For example: aios-chatctl set service.endpoint http://127.0.0.1:8080/v1/chat/completions\n"
           "         or: aios-chatctl set service.endpoint service:NAME        (aiosctl services lists them)\n";
    return 2;
}
