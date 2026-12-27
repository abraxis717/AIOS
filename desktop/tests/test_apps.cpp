// Settings and System Properties without a session: what they show and write.
#define main settings_main
#include "../apps/settings.cpp"
#undef main
#define main properties_main
#include "../apps/properties.cpp"
#undef main
#include "check.h"
#include <QDir>
#include <QLocalServer>
#include <QLocalSocket>
#include <QTemporaryDir>
#include <QtTest/QTest>
static QByteArray contents(const QString &f) { QFile x(f); return x.open(QIODevice::ReadOnly) ? x.readAll() : QByteArray("missing"); }
// What is not known is said to be, and never shown as zero.
static void computing() {
    Telemetry::Sample s; auto value = [](const Compute &c, const QString &k) { for (const auto &[a, b] : c.all) if (a == k) return b; return QString("no such row"); };
    QList<Compute> r = compute(s); CHECK(r.size() == 1 && r[0].name == "This computer" && r[0].used < 0);
    CHECK(value(r[0], "Memory, physical") == "not known" && value(r[0], "Memory, estimated available") == "not known" && value(r[0], "Processors, estimated available") == "not known"); CHECK(r[0].brief[0].endsWith("measuring...") && r[0].brief[1] == "Memory: not measured");
    s.valid = true; s.cpu = 0.25; s.memoryTotal = 4ull << 30; s.memoryAvailable = 3ull << 30;
    s.instances << QJsonDocument::fromJson(R"({"format":1,"name":"a","pid":7,"entitlement":{"permitted":1,"lanes":2},"lanes":{"executing":1},"accounts":{"budget_bytes":1048576,"total":{"committed":0}},"devices":{"list":[
        {"name":"host","backend":"","class":"cpu"},
        {"name":"Full","backend":"x","class":"discrete","state":"available","reason":"granted","pressure":"warning","unified":0,"sample_age_ms":125,"live":1,"permitted":1,"operations":16,"outstanding":3,"waiting":2,"load_permille":500,
         "domains":[{"kind":"device","total_bytes":8589934592,"available_bytes":6442450944,"budget_bytes":4294967296,"allocated_bytes":1073741824,"registered_bytes":536870912,"in_flight_bytes":0},{"kind":"pinned","budget_bytes":0,"allocated_bytes":0,"registered_bytes":0}]},
        {"name":"Silent","backend":"x","class":"integrated","state":"unknown","reason":"no measurement","pressure":"unknown","live":0,"permitted":0,"operations":0,"outstanding":0,"waiting":0,"domains":[{"kind":"unified","budget_bytes":0,"allocated_bytes":0,"registered_bytes":0}]},
        {"name":"Old","backend":"x","class":"simulated","state":"gone","reason":"device lost","pressure":"unknown","unified":1,"sample_age_ms":61000,"live":0,"permitted":0,"operations":0,"outstanding":1,"waiting":0,"domains":[]}]}})").object();
    r = compute(s); CHECK(r.size() == 4 && r[1].name == "Full" && r[1].of == "a.7");
    CHECK(value(r[0], "a.7, granted entitlement") == "2 lanes, 1 at work" && value(r[0], "a.7, allocated by the runtime") == "0 B of 1.0 MiB" && value(r[0], "Memory, estimated available") == "3.0 GiB" && qFuzzyCompare(r[0].used, 0.25));
    CHECK(value(r[1], "Own memory, physical") == "8.0 GiB" && value(r[1], "Own memory, estimated available") == "6.0 GiB" && value(r[1], "Own memory, granted entitlement") == "4.0 GiB" && value(r[1], "Own memory, allocated by the runtime") == "1.0 GiB" && value(r[1], "Own memory, registered from outside") == "512.0 MiB");
    CHECK(value(r[1], "Pinned memory, physical") == "not known" && value(r[1], "Pinned memory, allocated by the runtime") == "0 B");
    CHECK(value(r[1], "Entitlement") == "16 operations at a time" && value(r[1], "Operations under way, waiting") == "3, 2" && value(r[1], "Load") == "50 %" && value(r[1], "Pressure") == "warning" && value(r[1], "Measured") == "0.1 s ago" && value(r[1], "Memory is the computer's own") == "no" && qFuzzyCompare(r[1].used, 0.25));
    CHECK(value(r[2], "Load") == "not known" && value(r[2], "Pressure") == "not known" && value(r[2], "Measured") == "never" && value(r[2], "Entitlement") == "none in force" && value(r[2], "Memory is the computer's own") == "not known" && value(r[2], "Shared memory, physical") == "not known" && r[2].used < 0 && r[2].brief[1] == "Memory: not known");
    CHECK(value(r[3], "Measured") == "61 s ago" && value(r[3], "Kind") == "simulated, no hardware" && r[3].brief[0] == "gone, device lost, measured 61 s ago" && value(r[3], "Memory is the computer's own") == "yes" && r[3].used < 0);
    for (const auto &c : r) for (const auto &[k, v] : c.all) CHECK(!k.isEmpty() && !v.isEmpty());
    // Programs under supervision.
    CHECK(supervised(s.instances[0]).isEmpty() && supervised(QJsonDocument::fromJson(R"({"workloads":null})").object()).isEmpty());
    const auto w = supervised(QJsonDocument::fromJson(R"({"workloads":{"count":3,"capacity":8,"reserved_bytes":134217728,"starts":3,"failed":1,"list":[
        {"name":"one","state":"running","cause":"none","frozen":1,"current_bytes":0,"ceiling_bytes":67108864},{"name":"two","state":"running","cause":"none","frozen":0,"current_bytes":null,"ceiling_bytes":null},
        {"name":"three","state":"failed","cause":"memory","frozen":0,"current_bytes":null,"ceiling_bytes":null}]}})").object());
    CHECK(w.size() == 4 && w[0].second == "3 of 8 places, 128.0 MiB reserved; 1 of 3 have failed" && w[1].first == "  one" && w[1].second == "running, frozen; memory 0 B of 64.0 MiB");
    CHECK(w[2].second == "running; memory not known, no limit enforced" && w[3].second == "failed (memory)");
    const Processors &p = processors(); CHECK(p.logical >= 1 && p.usable > 0 && p.usable <= p.logical);
}
int main(int argc, char **argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QTemporaryDir t;
    for (const char *v : {"HOME", "XDG_CONFIG_HOME", "XDG_STATE_HOME", "XDG_RUNTIME_DIR", "XDG_CONFIG_DIRS", "XDG_DATA_HOME", "XDG_DATA_DIRS"}) { qputenv(v, (t.path() + "/" + v).toUtf8()); QDir().mkpath(t.path() + "/" + v); }
    qputenv("AIOS_DATA_DIR", "/nonexistent"); qunsetenv("AIOS_FACTORY");
    QApplication app(argc, argv);
    applyStyle(app);

    // Applications from desktop entries.
    const QString where = t.path() + "/XDG_DATA_DIRS/applications/", mine = t.path() + "/XDG_DATA_HOME/applications/";
    auto entry = [](const QString &file, const QByteArray &body) { QDir().mkpath(QFileInfo(file).path()); QFile f(file); CHECK(f.open(QIODevice::WriteOnly)); f.write("[Desktop Entry]\nType=Application\n" + body); };
    entry(where + "one.desktop", "Name=One Editor\nExec=true \"a b\" %U --x %%\nCategories=Utility;TextEditor;\nKeywords=write;\n"); entry(where + "two.desktop", "Name=Two\nExec=true\nNoDisplay=true\n");
    entry(where + "gone.desktop", "Name=Gone\nExec=true\nTryExec=/nonexistent/x\n"); entry(where + "sub/deep.desktop", "Name=Deep\nExec=true\nCategories=Network;\n"); entry(where + "hidden.desktop", "Name=H\nExec=true\n"); entry(mine + "hidden.desktop", "Name=H\nExec=true\nHidden=true\n");
    entry(where + "aios-settings.desktop", "Name=Settings\nExec=true\nCategories=Settings;\n");
    Applications &a = Applications::get(); a.rescan();
    CHECK(a.find("one.desktop") && Applications::command(*a.find("one.desktop")) == QStringList({"true", "a b", "--x", "%"})); CHECK(a.find("sub-deep.desktop")); CHECK(!a.find("gone.desktop"));
    QStringList names; for (auto *e : a.visible()) names << e->name; CHECK(names == QStringList({"Deep", "One Editor", "Settings"})); CHECK(a.search("edit").size() == 1 && a.search("write").size() == 1 && a.search("zzz").isEmpty()); CHECK(!a.byCategory().isEmpty());

    // What is written is only what was changed, and only if everything is valid.
    int reloads = 0; QLocalServer shell; CHECK(shell.listen(t.path() + "/XDG_RUNTIME_DIR/aios-shell.sock"));
    QObject::connect(&shell, &QLocalServer::newConnection, [&] { auto *s = shell.nextPendingConnection(); QObject::connect(s, &QLocalSocket::readyRead, s, [&, s] { reloads += s->readAll() == "reload\n"; s->write("ok\n.\n"); s->disconnectFromServer(); }); });
    const QString user = Config::path("desktop", Config::User);
    {
        Settings s("chat"); s.show(); auto *apply = s.findChild<QPushButton *>("apply"); auto *note = s.findChild<QLabel *>("note");
        CHECK(s.findChild<QListWidget *>("pages")->currentItem()->text() == "Chat");
        apply->click(); CHECK(contents(user) == "missing" && reloads == 0);
        auto *height = s.findChild<QSpinBox *>("desktop.taskbar.height"); auto *endpoint = s.findChild<QLineEdit *>("chat.service.endpoint"); auto *surface = s.findChild<QWidget *>("desktop.theme.palette.surface"); CHECK(height && endpoint && surface);
        height->setValue(40); endpoint->setText("not an address"); apply->click(); CHECK(contents(user) == "missing" && note->text().startsWith("Nothing was changed")); CHECK(reloads == 0);
        endpoint->setText("http://127.0.0.1:9/x"); apply->click(); CHECK(note->text() == "Applied."); CHECK(within(2000, [&] { return reloads == 1; }));
        CHECK(QJsonDocument::fromJson(contents(user)).object() == QJsonObject({{"taskbar", QJsonObject{{"height", 40}}}})); CHECK(at(Config::load("chat").value, "service.endpoint") == "http://127.0.0.1:9/x");
        surface->findChild<QLineEdit *>()->setText("#A0A0A0"); apply->click(); CHECK(Theme::current().surface == QColor("#A0A0A0"));
        // Metro: a widget's size and interval.
        auto *tiles = s.findChild<QListWidget *>("metro-tiles"); tiles->setCurrentRow(0); for (auto *b : tiles->parentWidget()->parentWidget()->findChildren<QSpinBox *>()) if (b->suffix() == " ms") b->setValue(5000); else b->setValue(3);
        apply->click(); const QJsonObject tile = Config::load("metro").value["pages"].toArray()[0].toObject()["tiles"].toArray()[0].toObject(); CHECK(tile["interval_ms"] == 5000 && tile["size"] == QJsonArray({3, 3})); CHECK(Config::load("metro").problems.isEmpty());
        // Every value of every schema has a control.
        for (const QString &d : Config::domains()) {
            std::function<void(const QJsonObject &, const QString &)> walk = [&](const QJsonObject &o, const QString &path) {
                for (auto it = o.begin(); it != o.end(); ++it) {
                    const QString p = path.isEmpty() ? it.key() : path + "." + it.key();
                    if (p == "format" || p == "$schema" || p == "pages" || p == "desktop.icons") continue;     // the last two have controls of their own
                    if (it->isObject() && !it->toObject().isEmpty()) walk(it->toObject(), p); else if (!s.findChild<QWidget *>(d + "." + p)) check(false, qPrintable(d + "." + p + " has no control"), __FILE__, __LINE__); else checks++;
                }
            };
            walk(Config::defaults(d), {});
        }
    }
    // Data for devices is data: nothing in it is ever executed.
    CHECK(devices::check({{"keyboard", QJsonObject{{"layout", "de"}, {"delay", 300}, {"rate", 40}}}}).isEmpty());
    for (const QJsonObject &bad : {QJsonObject{{"layout", "de; reboot"}}, QJsonObject{{"layout", "-help"}}, QJsonObject{{"variant", "$(x)"}}, QJsonObject{{"rate", 0}}, QJsonObject{{"command", "x"}}}) CHECK(!devices::check({{"keyboard", bad}}).isEmpty());
    CHECK(!devices::check({{"display", QJsonObject{{"output", "a b"}}}}).isEmpty()); QString e; CHECK(!devices::write({{"x", 1}}, &e) && contents(devices::file()) == "missing"); CHECK(devices::write({{"pointer", QJsonObject{{"speed", 0.5}}}}, &e) && !devices::read().isEmpty());

    // System Properties shows measured values, and says when nothing is attached.
    Properties p("runtime"); static_cast<QWidget &>(p).show(); auto *tabs = p.findChild<QTabWidget *>("tabs"); names.clear(); for (int i = 0; i < tabs->count(); i++) names << tabs->tabText(i);
    CHECK(names == QStringList({"General", "Hardware", "Devices", "Resources", "Runtime", "Display", "About"})); CHECK(tabs->currentIndex() == 4);
    auto *state = p.findChild<QLabel *>("runtime-state"); CHECK(within(5000, [&] { return state->text().startsWith("No runtime is attached"); })); CHECK(!p.findChild<QTreeWidget *>("runtime-values")->isVisible());
    // A runtime appears, is measured again and again, and goes.
    QDir().mkpath(t.path() + "/XDG_RUNTIME_DIR/aios"); QLocalServer runtime; int asked = 0; QObject::connect(&runtime, &QLocalServer::newConnection, [&] { auto *s = runtime.nextPendingConnection(); asked++; s->write("{\"format\":1,\"name\":\"made-up\",\"pid\":7,\"version\":\"0.7.0\",\"uptime_ms\":" + QByteArray::number(asked * 1000) + "}"); s->disconnectFromServer(); });
    CHECK(runtime.listen(t.path() + "/XDG_RUNTIME_DIR/aios/made-up.7.sock")); CHECK(within(6000, [&] { return state->text().startsWith("Attached to made-up.7"); })); CHECK(within(9000, [&] { return asked >= 3; }));
    CHECK(p.findChild<QTreeWidget *>("runtime-values")->topLevelItem(0)->text(1) != "1 s"); runtime.close(); CHECK(within(6000, [&] { return state->text().startsWith("No runtime is attached"); }));
    tabs->setCurrentIndex(0); CHECK(Telemetry::get().idle()); tabs->setCurrentIndex(3); CHECK(!Telemetry::get().idle()); tabs->setCurrentIndex(1); CHECK(Telemetry::get().idle()); tabs->setCurrentIndex(2); CHECK(!Telemetry::get().idle()); p.hide();
    computing();
    CHECK(facts::general().size() >= 7); bool processor = false; for (const auto &d : facts::devices()) processor |= d.kind == "Processor" && !d.name.isEmpty(); CHECK(processor);
    return report("desktop_apps");
}
