#include "devices.h"
#include "../config/config.h"
#include "facts.h"
#include <QFileInfo>
#include <QJsonDocument>
namespace devices {
QString file() { return QFileInfo(aios::Config::path("desktop", aios::Config::User)).path() + "/devices.json"; }
static const QJsonObject &schema() {
    static const QJsonObject s = QJsonDocument::fromJson(R"({"type":"object","additionalProperties":false,"properties":{
      "keyboard":{"type":"object","additionalProperties":false,"properties":{
        "layout":{"type":"string","pattern":"^[a-z]{2,12}(,[a-z]{2,12}){0,3}$"},
        "variant":{"type":"string","pattern":"^[a-z0-9_,-]{0,60}$"},
        "delay":{"type":"integer","minimum":100,"maximum":2000},"rate":{"type":"integer","minimum":1,"maximum":100}}},
      "pointer":{"type":"object","additionalProperties":false,"properties":{
        "speed":{"type":"number","minimum":-1,"maximum":1},"left_handed":{"type":"boolean"}}},
      "display":{"type":"object","additionalProperties":false,"properties":{
        "output":{"type":"string","pattern":"^[A-Za-z0-9_.-]{1,40}$"},"mode":{"type":"string","pattern":"^[0-9]{3,5}x[0-9]{3,5}$"}}}}})").object();
    return s;
}
QStringList check(const QJsonObject &o) { return aios::validate(o, schema()); }
QJsonObject read(QStringList *problems) {
    QJsonObject o; QString error;
    if (!aios::Config::read(file(), &o, &error)) { if (problems) *problems << error; return {}; }
    const QStringList p = check(o);
    if (problems) *problems += p;
    return p.isEmpty() ? o : QJsonObject();
}
bool write(const QJsonObject &o, QString *error) {
    const QStringList p = check(o);
    if (!p.isEmpty()) { *error = p.first(); return false; }
    return aios::writeAtomically(file(), QJsonDocument(o).toJson(), error);
}
QStringList apply(const QJsonObject &o) {
    QStringList problems = check(o);
    if (!problems.isEmpty()) return problems;
    auto must = [&](const QString &program, const QStringList &a, const QString &what) { bool ok; facts::run(program, a, &ok); if (!ok) problems << what + " could not be set"; };
    const QJsonObject k = o["keyboard"].toObject(), p = o["pointer"].toObject(), d = o["display"].toObject();
    if (k.contains("layout")) must("setxkbmap", {"-layout", k["layout"].toString(), "-variant", k["variant"].toString()}, "the keyboard layout");
    if (k.contains("delay") || k.contains("rate")) must("xset", {"r", "rate", QString::number(k["delay"].toInt(500)), QString::number(k["rate"].toInt(30))}, "the key repetition");
    if (!p.isEmpty()) {
        int done = 0;
        for (const QString &id : facts::run("xinput", {"list", "--id-only"}).split('\n', Qt::SkipEmptyParts)) {
            bool ok = false;                 // devices without the property are no pointers
            if (p.contains("speed")) facts::run("xinput", {"set-prop", id, "libinput Accel Speed", QString::number(p["speed"].toDouble())}, &ok);
            done += ok; ok = false;
            if (p.contains("left_handed")) facts::run("xinput", {"set-prop", id, "libinput Left Handed Enabled", p["left_handed"].toBool() ? "1" : "0"}, &ok);
            done += ok;
        }
        if (!done) problems << "no pointer here can be adjusted";
    }
    if (d.contains("output") && d.contains("mode")) {
        // Only what this screen offers; another computer may have other screens.
        for (const auto &x : facts::outputs()) if (x.name == d["output"].toString()) {
            if (x.connected && x.modes.contains(d["mode"].toString())) must("xrandr", {"--output", x.name, "--mode", d["mode"].toString()}, "the resolution");
            else problems << "the screen does not offer " + d["mode"].toString();
        }
    }
    return problems;
}
}
