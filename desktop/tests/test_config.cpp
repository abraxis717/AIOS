#include "../config/config.h"
#include "check.h"
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <unistd.h>
using namespace aios;
static QByteArray contents(const QString &f) { QFile x(f); return x.open(QIODevice::ReadOnly) ? x.readAll() : QByteArray("missing"); }
static void put(const QString &f, const QByteArray &b) { QDir().mkpath(QFileInfo(f).path()); QFile x(f); CHECK(x.open(QIODevice::WriteOnly) && x.write(b) == b.size()); }
static QJsonObject json(const char *t) { return QJsonDocument::fromJson(t).object(); }
int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    QTemporaryDir t;
    for (const char *v : {"XDG_CONFIG_HOME", "XDG_STATE_HOME", "XDG_RUNTIME_DIR", "XDG_CONFIG_DIRS"}) qputenv(v, (t.path() + "/" + v).toUtf8());
    qputenv("AIOS_DATA_DIR", (t.path() + "/none").toUtf8());              // the embedded copy must do
    qunsetenv("AIOS_FACTORY");
    QString e;

    // Rules of the schemas, one of each kind.
    const QJsonObject s = json(R"({"type":"object","additionalProperties":false,"required":["a"],"$defs":{"n":{"type":"integer","minimum":2,"maximum":4}},
      "properties":{"a":{"$ref":"#/$defs/n"},"b":{"enum":["x","y"]},"c":{"type":"array","minItems":1,"maxItems":2,"uniqueItems":true,"items":{"type":"string","pattern":"^k","minLength":1,"maxLength":3}},
      "d":{"oneOf":[{"type":"boolean"},{"type":"string"}]},"e":{"const":1}}})");
    CHECK(validate(json(R"({"a":2,"b":"x","c":["k","kk"],"d":true,"e":1})"), s).isEmpty());
    for (const char *bad : {R"({})", R"({"a":1})", R"({"a":5})", R"({"a":2.5})", R"({"a":"2"})", R"({"a":2,"z":1})", R"({"a":2,"b":"z"})", R"({"a":2,"c":[]})", R"({"a":2,"c":["k","kk","kkk"]})",
                            R"({"a":2,"c":["k","k"]})", R"({"a":2,"c":["z"]})", R"({"a":2,"c":["kkkk"]})", R"({"a":2,"c":[1]})", R"({"a":2,"d":3})", R"({"a":2,"e":2})"})
        if (validate(json(bad), s).size() != 1) check(false, bad, __FILE__, __LINE__); else checks++;
    CHECK(validate(json(R"({"a":2,"c":["k","z"]})"), s).value(0).startsWith("c[1]: "));
    CHECK(!validate(json("{}"), json(R"({"multipleOf":2})")).isEmpty());        // an unknown rule is not ignored

    for (const QString &d : Config::domains()) {
        CHECK(!Config::schema(d).isEmpty());
        CHECK(!Config::defaults(d).isEmpty());

        const auto errors = validate(
            Config::defaults(d), Config::schema(d));
        if (!CHECK(errors.isEmpty()))
            QTextStream(stderr)
                << d << ": "
                << errors.join(" | ") << '\n';

        const auto l = Config::load(d);
        CHECK(l.value == Config::defaults(d) && l.problems.isEmpty() && !l.recovered);
        // Another version of the format is refused, not guessed at.
        CHECK(!Config::check(d, {{"format", 9}}).isEmpty());
    }
    // Layers: system, then user, then session.
    const QString user = Config::path("desktop", Config::User), system = t.path() + "/XDG_CONFIG_DIRS/aios/desktop.json", session = Config::path("desktop", Config::Session);
    put(system, R"({"taskbar":{"height":30},"clock":{"hours":12},"start":{"label":"Go"}})");
    put(session, R"({"start":{"label":"Now"}})");
    CHECK(Config::setUser("desktop", "taskbar.height", 40, &e));
    auto l = Config::load("desktop");
    CHECK(at(l.value, "taskbar.height") == 40); CHECK(at(l.value, "clock.hours") == 12); CHECK(at(l.value, "start.label") == "Now");
    CHECK(at(l.value, "taskbar.order") == at(Config::defaults("desktop"), "taskbar.order"));
    CHECK(QFile::remove(session) && QFile::remove(system));
    // An invalid change is refused and leaves the file as it is.
    const QByteArray before = contents(user);
    for (const auto &[k, v] : QList<QPair<QString, QJsonValue>>{{"taskbar.height", 200}, {"taskbar.height", "tall"}, {"taskbar.unknown", 1}, {"theme.palette.surface", "gray"}, {"clock.hours", 13}, {"format", 2}, {"taskbar.order", QJsonArray{"start", "start"}}}) {
        e.clear();
        CHECK(!Config::setUser("desktop", k, v, &e)); CHECK(!e.isEmpty()); CHECK(contents(user) == before);
    }
    CHECK(!Config::setUser("nothing", "a", 1, &e));
    CHECK(QDir(QFileInfo(user).path()).entryList(QDir::Files | QDir::Hidden).size() == 1);    // no halves left

    // The last version that worked takes over when the file is damaged.
    Config::markGood("desktop");
    for (const QByteArray &broken : {QByteArray("{\"taskbar\": {"), QByteArray("[]"), QByteArray("\0\1\2", 3), QByteArray("{\"taskbar\":{\"height\":1}}"), QByteArray(2 << 20, ' ')}) {
        put(user, broken);
        l = Config::load("desktop");
        CHECK(l.recovered); CHECK(l.problems.size() == 1 && l.problems[0].startsWith(user)); CHECK(at(l.value, "taskbar.height") == 40);
        CHECK(contents(user) == broken);                                   // the person's file is theirs to repair
    }
    CHECK(Config::load("metro").problems.isEmpty());                       // the others are not affected
    CHECK(!Config::setUser("desktop", "clock.hours", 24, &e));             // no change on top of a damaged file
    CHECK(Config::restoreLastGood("desktop", &e)); l = Config::load("desktop"); CHECK(!l.recovered && l.problems.isEmpty() && at(l.value, "taskbar.height") == 40);
    // Without one, the defaults apply.
    put(Config::path("metro", Config::User), "{"); l = Config::load("metro");
    CHECK(!l.recovered && l.problems.size() == 1 && l.value == Config::defaults("metro")); CHECK(!Config::restoreLastGood("metro", &e));
    CHECK(!Config::reset("nothing", &e, &e));

    // Backups keep even damaged files; restoring checks all before it changes any.
    const QString b = Config::backup(&e); CHECK(!b.isEmpty() && Config::backups() == QStringList{b});
    const QByteArray now = contents(user);
    CHECK(Config::setUser("desktop", "taskbar.height", 50, &e)); CHECK(!Config::restore(b, &e)); CHECK(at(Config::load("desktop").value, "taskbar.height") == 50);
    QString kept; CHECK(Config::reset("metro", &kept, &e)); CHECK(contents(kept) == "{"); CHECK(Config::load("metro").problems.isEmpty());
    CHECK(contents(user) != "missing");                                    // resetting Metro is not resetting the desktop
    const QString b2 = Config::backup(&e); CHECK(Config::setUser("desktop", "taskbar.height", 60, &e)); CHECK(Config::restore(b2, &e)); CHECK(at(Config::load("desktop").value, "taskbar.height") == 50);
    CHECK(!Config::restore("../..", &e)); CHECK(!Config::restore("none", &e)); CHECK(contents(user) != now);
    CHECK(Config::setUser("desktop", "taskbar.height", QJsonValue::Undefined, &e)); CHECK(!Config::load("desktop").value.isEmpty()); CHECK(at(Config::load("desktop").value, "taskbar.height") == 36);
    CHECK(Config::reset("desktop", &kept, &e)); CHECK(contents(user) == "missing"); Config::markGood("desktop"); CHECK(!QFile::exists(Config::stateDirectory() + "/last-known-good/desktop.json"));

    // Metro: tiles that lie on each other or beside the page are named, and nothing of them is used.
    auto page = [](const char *tiles) { return QJsonObject{{"pages", QJsonDocument::fromJson("[{\"name\":\"x\",\"tiles\":" + QByteArray(tiles) + "}]").array()}}; };
    CHECK(Config::check("metro", page(R"([{"app":"a.desktop","size":[1,1],"at":[7,0]},{"widget":"clock","size":[2,2],"interval_ms":1000,"at":[0,0]},{"app":"b.desktop","size":[6,1]},{"app":"c.desktop"}])")).isEmpty());
    for (const auto &[tiles, where] : {std::pair{R"([{"app":"a.desktop","size":[2,2],"at":[0,0]},{"app":"b.desktop","size":[1,1],"at":[1,1]}])", "pages[0].tiles[1].at: lies on tiles[0]"},
                                       {R"([{"app":"a.desktop","size":[2,1],"at":[7,0]}])", "pages[0].tiles[0].at: reaches beyond the 8 columns of a page"}, {R"([{"app":"a.desktop","size":[1,1],"at":[-1,0]}])", ".at[0]"}, {R"([{"app":"a.desktop","size":[0,1]}])", ".size[0]"},
                                       {R"([{"app":"a.desktop","size":[7,1]}])", ".size[0]"}, {R"([{"app":"a.desktop","size":[1]}])", ".size"}, {R"([{"app":"a.desktop","size":[1,1],"at":[1.5,0]}])", ".at[0]"}}) {
        const QStringList p = Config::check("metro", page(tiles)); if (!CHECK(p.size() == 1 && p[0].contains(where))) QTextStream(stderr) << tiles << ": " << p.join(" | ") << '\n';
        put(Config::path("metro", Config::User), QJsonDocument(page(tiles)).toJson()); l = Config::load("metro"); CHECK(l.problems.size() == 1 && l.value == Config::defaults("metro"));
    }
    CHECK(Config::check("metro", {{"columns", 5}, {"pages", page(R"([{"app":"a.desktop","size":[6,1]}])")["pages"]}}).value(0).endsWith("wider than the 5 columns of a page"));
    // Files from before there were squares go on working, and are written in the new format from then on.
    put(Config::path("metro", Config::User), R"({"format":1,"mode":"fullscreen","tile":{"width":120,"height":72,"gap":6},"pages":[{"name":"Mine","tiles":[{"app":"a.desktop","size":[2,1]}]}]})");
    l = Config::load("metro"); CHECK(l.problems.isEmpty() && !l.recovered); CHECK(at(l.value, "tile.size") == 120 && at(l.value, "tile.gap") == 6 && at(l.value, "tile.adapt") == true && l.value["format"] == 2 && !l.value.contains("mode")); CHECK(l.value["pages"].toArray().size() == 1);
    CHECK(Config::setUser("metro", "columns", 6, &e)); CHECK(!contents(Config::path("metro", Config::User)).contains("width")); CHECK(Config::load("metro").problems.isEmpty());
    for (const char *odd : {R"({"tile":{"width":"x"}})", R"({"format":3})", R"({"format":2,"mode":"panel"})", R"({"tile":{"height":[1]}})"}) { put(Config::path("metro", Config::User), odd); CHECK(Config::load("metro").problems.size() >= 1); }
    CHECK(Config::reset("metro", &kept, &e));

    // Presets: the shipped ones are valid; what they set can be taken back, but not what a person set since.
    const QString none = t.path() + "/none";
    put(none + "/presets/low-memory.json", contents(SOURCE_PRESETS "/low-memory.json"));
    put(none + "/presets/wrong.json", R"({"desktop":{"taskbar":{"height":1}}})"); put(none + "/presets/strange.json", R"({"other":{}})");
    CHECK((Config::presets() == QStringList{"low-memory", "strange", "wrong"})); CHECK(!Config::describePreset("low-memory").isEmpty());
    CHECK(Config::usePreset("low-memory", &kept, &e)); CHECK(kept.isEmpty()); CHECK(at(Config::load("desktop").value, "display.acceleration") == false); CHECK(at(Config::load("chat").value, "transcript.max_messages") == 100);
    QStringList own; CHECK(Config::leavePreset("low-memory", &own, &e)); CHECK(own.isEmpty()); CHECK(Config::load("desktop").value == Config::defaults("desktop") && Config::load("chat").value == Config::defaults("chat")); CHECK(contents(user) == "missing");
    CHECK(Config::setUser("desktop", "clock.hours", 12, &e)); CHECK(Config::usePreset("low-memory", &kept, &e)); CHECK(!kept.isEmpty()); CHECK(at(Config::load("desktop").value, "clock.hours") == 12);
    CHECK(Config::setUser("desktop", "telemetry.interval_ms", 7000, &e)); CHECK(Config::leavePreset("low-memory", &own, &e)); CHECK(own == QStringList{"desktop.telemetry.interval_ms"});
    CHECK(at(Config::load("desktop").value, "telemetry.interval_ms") == 7000 && at(Config::load("desktop").value, "display.acceleration") == true && at(Config::load("desktop").value, "clock.hours") == 12);
    CHECK(Config::restore(kept, &e)); CHECK(at(Config::load("desktop").value, "telemetry.interval_ms") == 2000);
    for (const char *p : {"wrong", "strange", "none", "../low-memory"}) { CHECK(!Config::usePreset(p, &kept, &e)); CHECK(!Config::leavePreset(p, &own, &e) || !strcmp(p, "wrong")); }
    CHECK(Config::reset("desktop", &kept, &e));

    // A factory session reads and writes nothing of the person's.
    put(user, R"({"taskbar":{"height":40}})");
    qputenv("AIOS_FACTORY", "1");
    CHECK(at(Config::load("desktop").value, "taskbar.height") == 36); CHECK(!Config::setUser("desktop", "taskbar.height", 44, &e)); CHECK(!Config::reset("desktop", &kept, &e)); CHECK(Config::backup(&e).isEmpty());
    Config::markGood("desktop"); CHECK(!QFile::exists(Config::stateDirectory() + "/last-known-good/desktop.json")); CHECK(contents(user) == R"({"taskbar":{"height":40}})");
    qunsetenv("AIOS_FACTORY");
    // A file that cannot be replaced is reported.
    if (geteuid() != 0) { CHECK(QFile::setPermissions(QFileInfo(user).path(), QFile::ReadOwner | QFile::ExeOwner)); CHECK(!Config::setUser("desktop", "taskbar.height", 44, &e)); CHECK(QFile::setPermissions(QFileInfo(user).path(), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner)); CHECK(contents(user) == R"({"taskbar":{"height":40}})"); }
    return report("desktop_config");
}
