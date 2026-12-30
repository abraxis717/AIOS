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
#include <QLocalServer>
#include <QLocalSocket>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTextEdit>
#include <QtEndian>
#include <QtTest/QTest>
#include <memory>
struct Mock {
    QProcess p; QString address;
    explicit Mock(const QStringList &a) { p.start(QCoreApplication::applicationDirPath() + "/aios-chat-mock", a); CHECK(p.waitForReadyRead(5000)); address = QString::fromUtf8(p.readLine()).trimmed(); }
    ~Mock() { p.kill(); p.waitForFinished(5000); }
};
// A local service written after docs/local-services.md and docs/chat.md, and sharing no
// code with the client. By message, it behaves in different ways.
struct Peer {
    QLocalServer server; quint32 lowest = 1, condition = 1, lanes = 2, most = 65536; quint64 capabilities = 1; bool mute = false; int calls = 0, gone = 0; QJsonObject last;
    explicit Peer(const QString &name) {
        const QString d = qEnvironmentVariable("XDG_RUNTIME_DIR") + "/aios/services"; QDir().mkpath(d); QLocalServer::removeServer(d + "/" + name + ".sock");
        CHECK(server.listen(d + "/" + name + ".sock"));
        QObject::connect(&server, &QLocalServer::newConnection, [this] {
            while (auto *s = server.nextPendingConnection()) {
                auto in = std::make_shared<QByteArray>();
                QObject::connect(s, &QLocalSocket::readyRead, s, [this, s, in] { *in += s->readAll(); while (frame(s, *in)) {} });
                QObject::connect(s, &QLocalSocket::disconnected, s, [this, s] { gone++; s->deleteLater(); });
            }
        });
    }
    ~Peer() { server.disconnect(); for (auto *s : server.findChildren<QLocalSocket *>()) { s->disconnect(); s->abort(); } }
    template <class N> static QByteArray le(N n) { QByteArray b(sizeof n, 0); qToLittleEndian(n, b.data()); return b; }
    static void put(QLocalSocket *s, quint32 type, quint64 id, quint32 value, quint32 extra, const QByteArray &b = {}) { s->write(le(quint32(b.size())) + le(type) + le(id) + le(value) + le(extra) + b); }
    static QByteArray json(const QJsonObject &o) { return QJsonDocument(o).toJson(QJsonDocument::Compact); }
    static QByteArray delta(const QString &t) { return json({{"choices", QJsonArray{QJsonObject{{"delta", QJsonObject{{"content", t}}}}}}}) + '\n'; }
    bool frame(QLocalSocket *s, QByteArray &in) {
        if (in.size() < 24) return false;
        const auto at = [&](int i) { return qFromLittleEndian<quint32>(in.constData() + i); };
        const quint32 bytes = at(0), type = at(4), value = at(16); const quint64 id = qFromLittleEndian<quint64>(in.constData() + 8);
        if (quint32(in.size()) < 24 + bytes) return false;
        const QByteArray b = in.mid(24, bytes); in.remove(0, 24 + bytes);
        if (type == 1) {
            CHECK(b.size() == 16 && b.startsWith("AIOS")); if (mute) return true;
            if (lowest > 1) { put(s, 3, 0, quint32(-3), 0, "AIOS" + le(lowest) + le(lowest + 1) + "another version is needed"); s->disconnectFromServer(); return false; }
            put(s, 2, 0, 1, 0, "AIOS" + le(1u) + le(most) + le(4096u) + le(4u) + le(0u) + le(capabilities) + le(condition) + le(lanes) + le(1u) + le(4u) + le(0u) + le(0u)
                + QByteArray("peer").leftJustified(33, 0) + QByteArray("Peer <b>of the test</b>").leftJustified(65, 0) + QByteArray("0.0.1").leftJustified(30, 0));
        } else if (type == 4) { CHECK(value == 1); calls++; last = QJsonDocument::fromJson(b).object(); CHECK(!last.isEmpty()); answer(s, id, last["messages"].toArray().last()["content"].toString(), last["stream"].toBool()); }
        return true;
    }
    void answer(QLocalSocket *s, quint64 id, const QString &t, bool stream) {
        const auto line = [&](const QByteArray &l) { for (qsizetype i = 0; i < l.size(); i += 7) put(s, 6, id, 0, 0, l.mid(i, 7)); };          // torn apart
        const auto end = [&](quint32 outcome, int code = 0) { put(s, 7, id, outcome, quint32(code)); };
        if (t == "/silent") return;
        if (t == "/error") { put(s, 6, id, 2, 0, "refused\nas <i>asked</i>"); return end(1, -5); }
        if (t == "/code") return end(1, -5);
        if (t == "/late") return end(3);
        if (t == "/closing") return end(4, -5);
        if (t == "/garbage") { line("{no json\n"); return end(0); }
        if (t == "/empty") return end(0);
        if (t == "/nonsense") { put(s, 77, id, 0, 0); return; }
        if (t == "/drop") { line(delta("some ") + delta("words")); s->flush(); s->disconnectFromServer(); return; }
        if (t == "/progress") { line(json({{"progress", "thinks\n<b>hard</b>"}}) + '\n'); return; }
        if (t == "/flood") { for (int i = 0; i < 20000; i++) put(s, 6, id, 0, 0, delta("x")); return end(0); }
        if (!stream) { const QByteArray all = json({{"choices", QJsonArray{QJsonObject{{"message", QJsonObject{{"content", "whole: " + t}}}}}}}); put(s, 6, id, 1, 0, all.left(9)); put(s, 6, id, 1, 0, all.mid(9)); return end(0); }
        for (const QString &w : QString("in pieces: " + t).split(' ')) line(delta(w + "|"));
        end(0);
    }
};
struct Got {
    QString text, why; QStringList doing; int pieces = 0, finished = 0, failed = 0, stopped = 0;
    explicit Got(ChatAdapter &a) {
        QObject::connect(&a, &ChatAdapter::piece, &here, [this](const QString &t) { text += t; pieces++; });
        QObject::connect(&a, &ChatAdapter::progress, &here, [this](const QString &t) { doing << t; });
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
    // makepkg sets it for compilers. fontconfig takes it for the age of its cache too, and
    // then writes one of its own into HOME, where the chat must leave nothing.
    qunsetenv("SOURCE_DATE_EPOCH");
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
    { // The same over the protocol of local services.
        auto peer = std::make_unique<Peer>("peer"); const QJsonObject s{{"endpoint", "service:peer"}, {"connect_timeout_ms", 400}, {"idle_timeout_ms", 700}};
        ChatAdapter a(with(s)); CHECK(a.problem().isEmpty() && a.place() == "service:peer");
        bool reachable = false; int tested = 0; QString detail; QObject::connect(&a, &ChatAdapter::tested, &a, [&](bool ok, const QString &d) { reachable = ok; tested++; detail = d; });
        const auto test = [&] { const int n = tested; a.test(); return within(3000, [&] { return tested > n; }) && reachable; };
        const auto say = [&](const QString &t) { auto g = std::make_unique<Got>(a); a.send({{true, "one"}, {false, "answer"}, {true, t}}); CHECK(a.busy()); a.send({{true, "twice"}}); CHECK(within(5000, [&] { return g->over(); })); CHECK(g->over() == 1 && !a.busy()); return g; };
        CHECK(test()); CHECK(detail == "service:peer: Peer <b>of the test</b>, ready; protocol 1, aios 0.0.1"); CHECK(peer->calls == 0);
        auto g = say("two words"); CHECK(g->finished == 1 && g->text == "in|pieces:|two|words|" && g->pieces == 4 && g->doing.isEmpty());
        CHECK(peer->last["messages"].toArray().size() == 3 && peer->last["stream"] == true); CHECK(within(1000, [&] { return peer->gone == 2; }));
        for (const auto &[t, why] : {std::pair<const char *, const char *>{"/error", "the service refused: refused as <i>asked</i>"}, {"/code", "the service failed with code -5"}, {"/late", "the answer took longer than the service allows"},
                 {"/closing", "the service takes no more requests"}, {"/garbage", "the service sent something that is not JSON"}, {"/empty", "the answer was empty"}, {"/nonsense", "the connection was lost"}, {"/drop", "the connection was lost within the answer"}, {"/silent", "the service did not answer in time"}}) {
            g = say(t); CHECK(g->failed == 1 && g->why == why); if (g->why != why) qWarning() << t << g->why;
        }
        CHECK(g->pieces == 0 && within(1000, [&] { return peer->gone == peer->calls + 1; }));             // each one closed its connection
        g = say("/progress"); CHECK(g->failed == 1 && g->doing == QStringList{"thinks <b>hard</b>"});
        { Got f(a); a.send({{true, "/flood"}}); int turns = 0; QTimer other; other.start(0); QObject::connect(&other, &QTimer::timeout, [&] { turns++; }); CHECK(within(10000, [&] { return f.over(); })); CHECK(f.finished == 1 && f.text == QString(20000, 'x')); CHECK(turns > 100); }   // others have their turn
        { Got f(a); a.send({{true, "/silent"}}); CHECK(within(1000, [&] { return peer->last["messages"].toArray().last()["content"] == "/silent"; })); const int gone = peer->gone; a.stop(); CHECK(f.stopped == 1 && !a.busy()); CHECK(within(1000, [&] { return peer->gone == gone + 1; })); }
        { Got f(a); a.send({{true, "x"}}); a.stop(); CHECK(f.stopped == 1); a.send({{true, "y"}}); CHECK(within(3000, [&] { return f.over() == 2; })); CHECK(f.finished == 1 && f.text == "in|pieces:|y|"); }     // given up before it was reached
        g = say(QString(70000, 'x')); CHECK(g->failed == 1 && g->why == "the conversation is longer than the 64 KiB that the service takes");
        peer->most = 4 << 20; g = say(QString(3000000, 'x')); CHECK(g->finished == 1 && g->text.size() == 3000000 + 12);                                   // more than a socket holds
        peer->condition = 2; peer->lanes = 0; CHECK(test() && detail.contains("waiting for capacity")); g = say("x"); CHECK(g->finished == 1 && g->doing == QStringList{"The service waits for capacity"});
        peer->condition = 1; peer->capabilities = 6; CHECK(!test() && detail == "the service peer offers no conversation"); g = say("x"); CHECK(g->failed == 1 && g->why == detail); peer->capabilities = 1;
        peer->lowest = 2; CHECK(!test()); CHECK(detail == "another version is needed (it speaks versions 2 to 3, this program 1)"); peer->lowest = 1;
        peer->mute = true; CHECK(!test()); CHECK(detail == "the service did not answer in time"); g = say("x"); CHECK(g->failed == 1 && g->why == detail); peer->mute = false;
        CHECK(test()); peer.reset(); CHECK(!test()); CHECK(detail.startsWith("no service answers at ") && detail.contains("peer.sock")); g = say("x"); CHECK(g->failed == 1 && g->why.startsWith("no service answers"));
        peer = std::make_unique<Peer>("peer"); g = say("back"); CHECK(g->finished == 1 && g->text.endsWith("back|"));
        a.configure(with({{"endpoint", "service:peer"}, {"stream", false}})); g = say("x y"); CHECK(g->finished == 1 && g->pieces == 1 && g->text == "whole: x y");
        a.configure(with({{"endpoint", tcp.address}})); g = say("by HTTP"); CHECK(g->finished == 1 && g->text.endsWith("by HTTP")); a.configure(with({{"endpoint", "service:peer"}})); g = say("and back"); CHECK(g->finished == 1 && g->text.endsWith("and|back|"));
        { ChatAdapter b(with(s)); b.send({{true, "/silent"}}); peer->mute = true; ChatAdapter c(with(s)); c.send({{true, "x"}}); QTest::qWait(20); }      // both are gone while they wait
        peer->mute = false; QTest::qWait(450); CHECK(say("still here")->finished == 1);
        // What a service says is shown as it is.
        QString e; CHECK(aios::Config::setUser("chat", "service.endpoint", "service:peer", &e)); CHECK(!aios::Config::setUser("chat", "service.endpoint", "service:../x", &e)); CHECK(!aios::Config::setUser("chat", "service.endpoint", "service:", &e));
        { ChatWindow w; w.show(); auto *l = w.findChild<QLabel *>("status"); CHECK(w.findChild<QLabel *>("place")->text() == "service:peer"); w.findChild<QPlainTextEdit *>("input")->setPlainText("/progress"); w.findChild<QPushButton *>("send")->click();
          CHECK(within(3000, [&] { return l->text() == "thinks <b>hard</b>"; })); CHECK(l->textFormat() == Qt::PlainText && l->toolTip().contains("&lt;b&gt;")); }
        CHECK(aios::Config::setUser("chat", "service.endpoint", QJsonValue(QJsonValue::Undefined), &e));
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
