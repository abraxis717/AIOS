// The service adapter and the chat window against the mock service.
#include "../chat/adapter.h"
#include "../chat/window.h"
#include "../config/config.h"
#include "../ui/style.h"
#include "check.h"
#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTextEdit>
#include <QtTest/QTest>
#include <memory>
struct Mock {
    QProcess p; QString address;
    explicit Mock(const QStringList &a) { p.start(QCoreApplication::applicationDirPath() + "/aios-chat-mock", a); CHECK(p.waitForReadyRead(5000)); address = QString::fromUtf8(p.readLine()).trimmed(); }
    ~Mock() { p.kill(); p.waitForFinished(5000); }
};
struct Got {
    QString text, why; int pieces = 0, finished = 0, failed = 0, stopped = 0;
    explicit Got(ChatAdapter &a) {
        QObject::connect(&a, &ChatAdapter::piece, &here, [this](const QString &t) { text += t; pieces++; });
        QObject::connect(&a, &ChatAdapter::finished, &here, [this] { finished++; });
        QObject::connect(&a, &ChatAdapter::stopped, &here, [this] { stopped++; });
        QObject::connect(&a, &ChatAdapter::failed, &here, [this](const QString &w) { failed++; why = w; });
    }
    int over() const { return finished + failed + stopped; }
    QObject here;
};
static QJsonObject with(const QJsonObject &service) { return aios::overlay(aios::Config::defaults("chat"), {{"service", service}}); }
int main(int argc, char **argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QTemporaryDir t;
    for (const char *v : {"HOME", "XDG_CONFIG_HOME", "XDG_STATE_HOME", "XDG_RUNTIME_DIR", "XDG_CONFIG_DIRS"}) { qputenv(v, (t.path() + "/" + v).toUtf8()); QDir().mkpath(t.path() + "/" + v); }
    qputenv("AIOS_DATA_DIR", "/nonexistent"); qunsetenv("AIOS_FACTORY");
    QApplication app(argc, argv);
    aios::applyStyle(app);
    Mock tcp({"--port", "0", "--delay", "5"});
    auto local = std::make_unique<Mock>(QStringList{"--unix", t.path() + "/s", "--delay", "5"});
    // Unconfigured, or not on this computer: nothing is even tried.
    for (const QJsonObject &s : {QJsonObject{}, QJsonObject{{"endpoint", "http://192.0.2.7/x"}}, QJsonObject{{"endpoint", "http://localhost.example.com/x"}}, QJsonObject{{"endpoint", "http://127.0.0.1@192.0.2.7/x"}}}) {
        ChatAdapter a(with(s)); Got g(a); a.send({{true, "hi"}});
        CHECK(g.failed == 1 && !a.busy() && !g.why.isEmpty() && !a.problem().isEmpty());
    }
    CHECK(ChatAdapter(with({{"endpoint", "http://192.0.2.7/x"}, {"allow_remote", true}})).problem().isEmpty());
    for (const QString &e : {tcp.address, local->address}) for (bool stream : {true, false}) for (const char *form : {"messages", "text"}) {
        const bool text = !qstrcmp(form, "text");
        QJsonObject s{{"endpoint", e}, {"stream", stream}, {"request", form}};
        if (text) { s["answer"] = "/text"; s["delta"] = "/text"; }
        ChatAdapter a(with(s)); Got g(a);
        a.send({{true, "one"}, {false, "answer"}, {true, "two words"}});
        CHECK(a.busy()); a.send({{true, "twice"}});                        // one at a time
        CHECK(within(5000, [&] { return g.over(); }));
        CHECK(g.finished == 1 && g.over() == 1 && !a.busy());
        CHECK(g.text == QString("This is message %1 with 9 characters: two words").arg(text ? 1 : 2));
        CHECK(stream ? g.pieces > 3 : g.pieces == 1);
        // And again over the same adapter, after each way to fail.
        for (const auto &[message, reason] : {std::pair<QString, QString>{"/error", "status 500: refused as asked"}, {"/garbage", stream ? "JSON" : "JSON"}, {"/drop", stream ? "lost within the answer" : ""}}) {
            Got f(a); a.send({{true, message}});
            CHECK(within(5000, [&] { return f.over(); })); if (!reason.isEmpty()) { CHECK(f.failed == 1 && f.why.contains(reason)); } else CHECK(f.finished == 1);
        }
        Got again(a); a.send({{true, "back"}}); CHECK(within(5000, [&] { return again.over(); })); CHECK(again.finished == 1 && again.text.endsWith("back"));
    }
    { // Stopping within an answer keeps what came, and says so once.
        ChatAdapter a(with({{"endpoint", tcp.address}})); Got g(a); a.send({{true, "/slow"}});
        CHECK(within(5000, [&] { return g.pieces >= 5; })); a.stop(); CHECK(within(1000, [&] { return g.over(); }));
        const int had = g.pieces; QTest::qWait(50); CHECK(g.stopped == 1 && g.over() == 1 && g.pieces == had && !a.busy() && g.text.startsWith("piece 1 "));
        a.stop(); CHECK(g.over() == 1);
    }
    { // A service that never answers.
        ChatAdapter a(with({{"endpoint", tcp.address}, {"idle_timeout_ms", 300}})); Got g(a); QElapsedTimer c; c.start(); a.send({{true, "/silent"}});
        CHECK(within(5000, [&] { return g.over(); })); CHECK(g.failed == 1 && g.why.contains("in time") && c.elapsed() >= 290 && c.elapsed() < 2000);
    }
    { // Gone, and back.
        const QJsonObject s = with({{"endpoint", local->address}}); ChatAdapter a(s); bool reachable = false; int tested = 0; QObject::connect(&a, &ChatAdapter::tested, &a, [&](bool ok) { reachable = ok; tested++; });
        a.test(); CHECK(within(3000, [&] { return tested == 1; }) && reachable);
        Got g(a); a.send({{true, "/slow"}}); CHECK(within(5000, [&] { return g.pieces >= 2; })); local.reset();
        CHECK(within(5000, [&] { return g.over(); })); CHECK(g.failed == 1);
        a.test(); CHECK(within(3000, [&] { return tested == 2; }) && !reachable);
        Got none(a); a.send({{true, "x"}}); CHECK(within(5000, [&] { return none.over(); })); CHECK(none.failed == 1 && none.why.contains("no service answers"));
        local = std::make_unique<Mock>(QStringList{"--unix", t.path() + "/s", "--delay", "5"});
        Got back(a); a.send({{true, "x"}}); CHECK(within(5000, [&] { return back.over(); })); CHECK(back.finished == 1);
    }
    CHECK(pointer(QJsonObject{{"a/b", QJsonArray{1, "x"}}}, "/a~1b/1") == "x"); CHECK(pointer(QJsonObject{}, "/a/0").isUndefined());

    // The window.
    QString e;
    auto screen = [](ChatWindow &w) { return w.findChild<QTextEdit *>("transcript")->toPlainText(); };
    auto state = [](ChatWindow &w) { return w.findChild<QLabel *>("status")->text(); };
    {
        ChatWindow w; w.show(); auto *in = w.findChild<QPlainTextEdit *>("input");
        CHECK(state(w) == "No service is configured"); in->setPlainText("kept"); QTest::keyClick(in, Qt::Key_Return); CHECK(in->toPlainText() == "kept" && screen(w).isEmpty());
    }
    CHECK(aios::Config::setUser("chat", "service.endpoint", tcp.address, &e)); CHECK(aios::Config::setUser("chat", "labels.service", "Mock", &e));
    ChatWindow w; w.show(); auto *in = w.findChild<QPlainTextEdit *>("input"); auto *send = w.findChild<QPushButton *>("send"), *stop = w.findChild<QPushButton *>("stop");
    CHECK(state(w) == "Ready" && send->isEnabled() && !stop->isEnabled());
    QTest::keyClicks(in, "a"); QTest::keyClick(in, Qt::Key_Return, Qt::ShiftModifier); QTest::keyClicks(in, "b"); CHECK(in->toPlainText() == "a\nb");
    QTest::keyClick(in, Qt::Key_Return); CHECK(in->toPlainText().isEmpty() && !send->isEnabled() && stop->isEnabled());
    CHECK(within(5000, [&] { return state(w) == "Ready"; })); CHECK(screen(w) == "You: a\nb\nMock: This is message 1 with 3 characters: a\nb\n");
    in->setPlainText("<b>bold</b>"); send->click(); CHECK(within(5000, [&] { return state(w) == "Ready"; })); CHECK(screen(w).contains("message 2") && screen(w).contains("<b>bold</b>"));   // shown as text
    // It answers to the person while it waits.
    in->setPlainText("/slow"); send->click(); CHECK(within(5000, [&] { return screen(w).contains("piece 3"); })); int longest = 0; QElapsedTimer c;
    for (int i = 0; i < 20; i++) { c.start(); QTest::keyClicks(in, "x"); QCoreApplication::processEvents(); longest = std::max(longest, int(c.elapsed())); }
    CHECK(in->toPlainText() == QString(20, 'x')); CHECK(longest < 500); in->clear();
    stop->click(); CHECK(within(2000, [&] { return state(w) == "Stopped"; })); CHECK(screen(w).endsWith("[stopped]\n") && send->isEnabled() && !stop->isEnabled());
    in->setPlainText("/drop"); send->click(); CHECK(within(5000, [&] { return state(w).startsWith("Failed: the connection was lost"); })); CHECK(send->isEnabled());
    w.findChild<QPushButton *>("clear")->click(); CHECK(screen(w).isEmpty()); in->setPlainText("new"); send->click(); CHECK(within(5000, [&] { return state(w) == "Ready"; })); CHECK(screen(w).contains("message 1"));
    // Nothing of it was written anywhere.
    CHECK(QDir(t.path() + "/HOME").entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot).isEmpty());
    // Only when asked for.
    CHECK(aios::Config::setUser("chat", "transcript.save", true, &e));
    { ChatWindow s; s.findChild<QPlainTextEdit *>("input")->setPlainText("keep this"); s.findChild<QPushButton *>("send")->click(); CHECK(within(5000, [&] { return state(s) == "Ready"; }));
      const QDir d(t.path() + "/HOME/Documents/Chat"); CHECK(d.entryList(QDir::Files).size() == 1); QFile f(d.filePath(d.entryList(QDir::Files).value(0))); CHECK(f.open(QIODevice::ReadOnly) && f.readAll().contains("You: keep this")); CHECK(!(f.permissions() & (QFile::ReadGroup | QFile::ReadOther))); }
    return report("desktop_chat");
}
