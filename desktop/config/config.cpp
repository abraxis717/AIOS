#include "config.h"
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRect>
#include <QRegularExpression>
#include <QSaveFile>
#include <algorithm>
#include <cmath>

namespace aios {
namespace {
QString child(const QString &where, const QString &key) { return where.isEmpty() ? key : where + '.' + key; }
QString text(const QJsonValue &v) {
    QByteArray b = QJsonDocument(QJsonArray{v}).toJson(QJsonDocument::Compact);
    return QString::fromUtf8(b.mid(1, b.size() - 2));
}
QString typeOf(const QJsonValue &v) {
    switch (v.type()) {
    case QJsonValue::Null: return "null";
    case QJsonValue::Bool: return "boolean";
    case QJsonValue::Double: return "number";
    case QJsonValue::String: return "string";
    case QJsonValue::Array: return "array";
    case QJsonValue::Object: return "object";
    default: return "nothing";
    }
}
// The part of JSON Schema that the shipped schemas use. A keyword it does not know
// is a problem of its own, so that no rule is silently ignored.
void check(const QJsonValue &v, QJsonObject s, const QJsonObject &root, const QString &where, QStringList &out) {
    if (s.contains("$ref")) s = root["$defs"].toObject()[s["$ref"].toString().section('/', -1)].toObject();
    const QString name = where.isEmpty() ? "the file" : where;
    auto bad = [&](const QString &what) { out << name + ": " + what; };
    const QString type = s["type"].toString();
    const bool number = v.isDouble();
    if (!type.isEmpty() && type != typeOf(v) && !(type == "integer" && number)) return bad("must be of type " + type);
    if (type == "integer" && std::floor(v.toDouble()) != v.toDouble()) return bad("must be a whole number");
    for (auto it = s.begin(); it != s.end(); ++it) {
        const QString &k = it.key();
        const QJsonValue want = it.value();
        if (k == "const") { if (v != want) bad("must be " + text(want)); }
        else if (k == "enum") {
            if (!want.toArray().contains(v)) {
                QStringList l;
                for (const auto &e : want.toArray()) l << text(e);
                bad("must be one of " + l.join(", "));
            }
        }
        else if (k == "minimum") { if (number && v.toDouble() < want.toDouble()) bad("must be at least " + text(want)); }
        else if (k == "maximum") { if (number && v.toDouble() > want.toDouble()) bad("must be at most " + text(want)); }
        else if (k == "pattern") { if (v.isString() && !QRegularExpression(want.toString()).match(v.toString()).hasMatch()) bad(text(v) + " does not have the right form"); }
        else if (k == "minLength") { if (v.isString() && v.toString().size() < want.toInt()) bad("must not be empty"); }
        else if (k == "maxLength") { if (v.isString() && v.toString().size() > want.toInt()) bad("must have at most " + text(want) + " characters"); }
        else if (k == "minItems") { if (v.isArray() && v.toArray().size() < want.toInt()) bad("needs at least " + text(want) + " entries"); }
        else if (k == "maxItems") { if (v.isArray() && v.toArray().size() > want.toInt()) bad("must have at most " + text(want) + " entries"); }
        else if (k == "uniqueItems") {
            const QJsonArray a = v.toArray();
            for (qsizetype i = 0; i < a.size(); i++) for (qsizetype j = 0; j < i; j++) if (a[i] == a[j]) { bad(text(a[i]) + " appears twice"); i = a.size() - 1; break; }
        }
        else if (k == "items") {
            const QJsonArray a = v.toArray();
            for (qsizetype i = 0; i < a.size(); i++) check(a[i], want.toObject(), root, QString("%1[%2]").arg(where).arg(i), out);
        }
        else if (k == "required") { for (const auto &r : want.toArray()) if (!v.toObject().contains(r.toString())) out << child(where, r.toString()) + ": is missing"; }
        else if (k == "properties") {
            const QJsonObject o = v.toObject(), p = want.toObject();
            for (auto m = o.begin(); m != o.end(); ++m) {
                if (p.contains(m.key())) check(m.value(), p[m.key()].toObject(), root, child(where, m.key()), out);
                else if (s["additionalProperties"] == false) out << child(where, m.key()) + ": unknown setting";
            }
        }
        else if (k == "oneOf") {
            // Report against the alternative that comes closest.
            QStringList best; int fits = 0; bool first = true;
            for (const auto &alternative : want.toArray()) {
                QStringList p;
                check(v, alternative.toObject(), root, where, p);
                if (p.isEmpty()) fits++;
                if (first || p.size() < best.size()) best = p;
                first = false;
            }
            if (fits != 1) { if (best.isEmpty()) bad("is ambiguous"); else out << best; }
        }
        else if (k != "type" && k != "description" && k != "additionalProperties" && k != "$comment" && k != "x-order" && k != "$schema" && k != "$id" && k != "title" && k != "$defs" && k != "$ref")
            bad("the schema uses " + k + ", which is not supported");
    }
}
QString env(const char *name, const QString &otherwise) {
    const QString v = qEnvironmentVariable(name);
    return v.startsWith('/') ? v : otherwise;
}
QString configHome() { return env("XDG_CONFIG_HOME", QDir::homePath() + "/.config") + "/aios"; }
QString userFile(const QString &domain) { return configHome() + '/' + domain + ".json"; }
QString lastGood(const QString &domain) { return Config::stateDirectory() + "/last-known-good/" + domain + ".json"; }
QJsonObject shipped(const QString &file) {
    QFile f(file);
    return f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()).object() : QJsonObject();
}
bool known(const QString &domain, QString *error) {
    if (Config::domains().contains(domain)) return true;
    *error = "there is no configuration \"" + domain + "\"; there are " + Config::domains().join(", ");
    return false;
}
// What a schema cannot say: tiles that have a place are on the page, and not on another.
QStringList layout(const QJsonObject &metro) {
    QStringList out;
    const int columns = metro["columns"].toInt();
    const QJsonArray pages = metro["pages"].toArray();
    for (qsizetype i = 0; i < pages.size(); i++) {
        QList<QPair<qsizetype, QRect>> taken;
        const QJsonArray tiles = pages[i].toObject()["tiles"].toArray();
        for (qsizetype j = 0; j < tiles.size(); j++) {
            const QJsonObject t = tiles[j].toObject(); const QString name = QString("pages[%1].tiles[%2]").arg(i).arg(j);
            const QJsonArray s = t["size"].toArray(), p = t["at"].toArray();
            const QRect r(p[0].toInt(), p[1].toInt(), s[0].toInt(1), s[1].toInt(1));
            if (r.width() > columns) { out << name + QString(".size: wider than the %1 columns of a page").arg(columns); continue; }
            if (p.isEmpty()) continue;
            if (r.right() >= columns) { out << name + QString(".at: reaches beyond the %1 columns of a page").arg(columns); continue; }
            const auto other = std::find_if(taken.cbegin(), taken.cend(), [&](const auto &o) { return o.second.intersects(r); });
            if (other != taken.cend()) out << name + QString(".at: lies on tiles[%1]").arg(other->first); else taken.append({j, r});
        }
    }
    return out;
}
QStringList mistakes(const QString &domain, const QJsonObject &value) {
    const QStringList p = validate(value, Config::schema(domain));
    return p.isEmpty() && domain == "metro" ? layout(value) : p;
}
// Everything below the user's layer.
QJsonObject base(const QString &domain, QStringList *problems = nullptr) {
    QJsonObject v = Config::defaults(domain), layer;
    QString error;
    const QString file = Config::path(domain, Config::System);
    if (file.isEmpty()) return v;
    QStringList p;
    if (!Config::readLayer(domain, file, &layer, &error)) p << error;
    else p = mistakes(domain, overlay(v, layer));
    if (p.isEmpty()) return overlay(v, layer);
    if (problems) for (const QString &s : p) *problems << (s == error ? s : file + ": " + s);
    return v;
}
bool readOnly(QString *error) {
    if (Config::factory()) *error = "this session uses factory settings and changes nothing";
    return Config::factory();
}
}

QStringList validate(const QJsonValue &value, const QJsonObject &schema) {
    QStringList out;
    check(value, schema, schema, {}, out);
    return out;
}
QJsonObject overlay(QJsonObject below, const QJsonObject &above) {
    for (auto it = above.begin(); it != above.end(); ++it)
        below[it.key()] = it->isObject() && below[it.key()].isObject() ? QJsonValue(overlay(below[it.key()].toObject(), it->toObject())) : it.value();
    return below;
}
QJsonValue at(const QJsonObject &o, const QString &dotted) {
    QJsonValue v = o;
    for (const QString &k : dotted.split('.')) v = v.toObject().value(k);
    return v;
}
bool writeAtomically(const QString &file, const QByteArray &bytes, QString *error) {
    QSaveFile f(file);
    if (QDir().mkpath(QFileInfo(file).path()) && f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size() && f.commit()) return true;
    *error = file + ": " + f.errorString();
    return false;
}

const QStringList &Config::domains() { static const QStringList d{"desktop", "metro", "chat"}; return d; }
bool Config::factory() { return qEnvironmentVariable("AIOS_FACTORY") == "1"; }
QString Config::stateDirectory() { return env("XDG_STATE_HOME", QDir::homePath() + "/.local/state") + "/aios"; }
QString Config::path(const QString &domain, Layer layer) {
    switch (layer) {
    case Defaults: return env("AIOS_DATA_DIR", "/usr/share/aios") + "/defaults/" + domain + ".json";
    case System:
        for (const QString &d : qEnvironmentVariable("XDG_CONFIG_DIRS", "/etc/xdg").split(':', Qt::SkipEmptyParts))
            if (QFile::exists(d + "/aios/" + domain + ".json")) return d + "/aios/" + domain + ".json";
        return {};
    case User: return userFile(domain);
    case Session: {
        const QString r = env("XDG_RUNTIME_DIR", {});
        return r.isEmpty() ? r : r + "/aios-session/" + domain + ".json";
    }
    }
    return {};
}
QJsonObject Config::schema(const QString &domain) { return shipped(":/aios/schemas/" + domain + ".schema.json"); }
QJsonObject Config::defaults(const QString &domain) {
    // The program carries a copy, so a damaged or missing file cannot stop the desktop.
    if (!factory()) {
        const QJsonObject o = shipped(path(domain, Defaults));
        if (!o.isEmpty() && mistakes(domain, o).isEmpty()) return o;
    }
    return shipped(":/aios/defaults/" + domain + ".json");
}
bool Config::read(const QString &file, QJsonObject *out, QString *error) {
    *out = {};
    QFile f(file);
    if (!f.exists()) return true;
    if (!f.open(QIODevice::ReadOnly)) { *error = file + ": " + f.errorString(); return false; }
    if (f.size() > (1 << 20)) { *error = file + ": larger than 1 MiB"; return false; }
    const QByteArray b = f.readAll();
    QJsonParseError e;
    const QJsonDocument d = QJsonDocument::fromJson(b, &e);
    if (e.error != QJsonParseError::NoError) {
        *error = QString("%1: line %2: %3").arg(file).arg(b.left(e.offset).count('\n') + 1).arg(e.errorString());
        return false;
    }
    if (!d.isObject()) { *error = file + ": must be an object"; return false; }
    *out = d.object();
    return true;
}
// Until 0.9 Metro had cells of any shape and a mode. What such a file says about its size
// is kept as well as squares can; Metro always takes the whole display now.
static QJsonObject upgraded(QJsonObject metro) {
    QJsonObject t = metro.value("tile").toObject();      // not [], which would add it
    const bool shape = t.contains("width") || t.contains("height");
    if (metro.value("format").toInt(1) != 1 || !(shape || metro.contains("mode") || metro.contains("format"))) return metro;
    if (metro.contains("format")) metro["format"] = 2;
    metro.remove("mode");
    if (shape) {
        const QJsonValue w = t.take("width"), h = t.take("height");
        if ((w.isDouble() || w.isUndefined()) && (h.isDouble() || h.isUndefined())) t["size"] = std::clamp(std::max(w.toInt(), h.toInt()), 64, 240);
        else { t["width"] = w; t["height"] = h; }          // to be complained about
        metro["tile"] = t;
    }
    return metro;
}
bool Config::readLayer(const QString &domain, const QString &file, QJsonObject *out, QString *error) {
    if (!read(file, out, error)) return false;
    if (domain == "metro") *out = upgraded(*out);
    return true;
}
QStringList Config::check(const QString &domain, const QJsonObject &layer) { return mistakes(domain, overlay(base(domain), layer)); }
Config::Loaded Config::load(const QString &domain) {
    Loaded r;
    if (factory()) { r.value = defaults(domain); return r; }
    const QJsonObject below = base(domain, &r.problems);
    r.value = below;
    auto lay = [&](const QString &file, QStringList *problems) {
        QJsonObject layer; QString error;
        if (file.isEmpty()) return true;
        if (!readLayer(domain, file, &layer, &error)) { if (problems) *problems << error; return false; }
        if (layer.isEmpty()) return true;                  // what is below has been checked
        const QJsonObject v = overlay(r.value, layer);
        const QStringList p = mistakes(domain, v);
        if (problems) for (const QString &s : p) *problems << file + ": " + s;
        if (p.isEmpty()) r.value = v;
        return p.isEmpty();
    };
    if (!lay(path(domain, User), &r.problems)) r.recovered = QFile::exists(lastGood(domain)) && lay(lastGood(domain), nullptr);
    lay(path(domain, Session), &r.problems);
    return r;
}
void Config::markGood(const QString &domain) {
    if (factory()) return;
    QFile f(userFile(domain)), g(lastGood(domain));
    if (!f.open(QIODevice::ReadOnly)) { QFile::remove(g.fileName()); return; }   // the defaults are what works
    const QByteArray now = f.readAll();
    if (g.open(QIODevice::ReadOnly) && g.readAll() == now) return;
    QString ignored;
    writeAtomically(g.fileName(), now, &ignored);
}
bool Config::writeUser(const QString &domain, const QJsonObject &layer, QString *error) {
    if (!known(domain, error) || readOnly(error)) return false;
    const QStringList p = check(domain, layer);
    if (!p.isEmpty()) { *error = p.join('\n'); return false; }
    return writeAtomically(userFile(domain), QJsonDocument(layer).toJson(), error);
}
bool Config::setUser(const QString &domain, const QString &dotted, const QJsonValue &v, QString *error) {
    QJsonObject layer;
    if (!known(domain, error) || !readLayer(domain, userFile(domain), &layer, error)) return false;
    std::function<QJsonObject(QJsonObject, QStringList)> put = [&](QJsonObject o, QStringList keys) {
        const QString k = keys.takeFirst();
        if (!keys.isEmpty()) o[k] = put(o.value(k).toObject(), keys);
        else if (v.isUndefined()) o.remove(k);
        else o[k] = v;
        // value(), because [] would add what is missing
        if (v.isUndefined() && o.value(k).isObject() && o.value(k).toObject().isEmpty()) o.remove(k);
        return o;
    };
    return writeUser(domain, put(layer, dotted.split('.')), error);
}
QStringList Config::backups() { return QDir(stateDirectory() + "/backups").entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name); }
QString Config::backup(QString *error) {
    if (readOnly(error)) return {};
    const QString all = stateDirectory() + "/backups/", stamp = QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss");
    QString name = stamp;
    for (int i = 2; QFile::exists(all + name); i++) name = stamp + '-' + QString::number(i);
    int n = 0;
    for (const QString &d : domains()) {
        QFile f(userFile(d));
        if (!f.open(QIODevice::ReadOnly)) continue;
        if (!writeAtomically(all + name + '/' + d + ".json", f.readAll(), error)) return {};   // as it is, even if faulty
        n++;
    }
    if (!n) *error = "there is nothing to back up: no user configuration";
    return n ? name : QString();
}
bool Config::restore(const QString &name, QString *error) {
    if (readOnly(error)) return false;
    if (!backups().contains(name)) { *error = "no backup \"" + name + '"'; return false; }
    QMap<QString, QJsonObject> layers;                  // all are checked before any is replaced
    for (const QString &d : domains()) {
        const QString file = stateDirectory() + "/backups/" + name + '/' + d + ".json";
        QJsonObject o;
        if (!QFile::exists(file)) continue;
        if (!readLayer(d, file, &o, error)) return false;
        const QStringList p = check(d, o);
        if (!p.isEmpty()) { *error = file + ": " + p.join('\n'); return false; }
        layers[d] = o;
    }
    for (auto it = layers.begin(); it != layers.end(); ++it) if (!writeUser(it.key(), it.value(), error)) return false;
    return true;
}
static QString presetFile(const QString &name) { return env("AIOS_DATA_DIR", "/usr/share/aios") + "/presets/" + name + ".json"; }
QStringList Config::presets() {
    QStringList l;
    for (const QString &f : QDir(QFileInfo(presetFile("x")).path()).entryList({"*.json"}, QDir::Files, QDir::Name)) l << f.chopped(5);
    return l;
}
static bool readPreset(const QString &name, QJsonObject *o, QString *error) {
    if (!Config::presets().contains(name)) { *error = "no preset \"" + name + '"'; return false; }
    if (!Config::read(presetFile(name), o, error)) return false;
    for (auto it = o->begin(); it != o->end(); ++it)
        if (it.key() != "description" && (!Config::domains().contains(it.key()) || !it->isObject())) { *error = presetFile(name) + ": unknown part " + it.key(); return false; }
    return true;
}
QString Config::describePreset(const QString &name) { QJsonObject o; QString e; return readPreset(name, &o, &e) ? o["description"].toString() : e; }
bool Config::usePreset(const QString &name, QString *kept, QString *error) {
    QJsonObject o;
    if (readOnly(error) || !readPreset(name, &o, error)) return false;
    QMap<QString, QJsonObject> layers;                  // all are checked before any is replaced
    for (const QString &d : domains()) {
        if (!o.contains(d)) continue;
        QJsonObject mine;
        if (!readLayer(d, userFile(d), &mine, error)) return false;
        layers[d] = overlay(mine, o[d].toObject());
        const QStringList p = check(d, layers[d]);
        if (!p.isEmpty()) { *error = d + ": " + p.join('\n'); return false; }
    }
    QString nothing;
    *kept = backup(&nothing);                           // empty if there were no files yet
    for (auto it = layers.begin(); it != layers.end(); ++it) if (!writeUser(it.key(), it.value(), error)) return false;
    return true;
}
bool Config::leavePreset(const QString &name, QStringList *own, QString *error) {
    QJsonObject o;
    if (readOnly(error) || !readPreset(name, &o, error)) return false;
    std::function<QJsonObject(QJsonObject, const QJsonObject &, const QString &)> without = [&](QJsonObject mine, const QJsonObject &set, const QString &where) {
        for (auto it = set.begin(); it != set.end(); ++it) {
            const QJsonValue v = mine.value(it.key());
            if (v.isObject() && it->isObject()) {
                const QJsonObject rest = without(v.toObject(), it->toObject(), where + it.key() + '.');
                if (rest.isEmpty()) mine.remove(it.key()); else mine[it.key()] = rest;
            } else if (v == it.value()) mine.remove(it.key());
            else if (!v.isUndefined()) *own << where + it.key();
        }
        return mine;
    };
    for (const QString &d : domains()) {
        QJsonObject mine;
        if (!o.contains(d)) continue;
        if (!readLayer(d, userFile(d), &mine, error)) return false;
        if (mine.isEmpty()) continue;
        const QJsonObject rest = without(mine, o[d].toObject(), d + '.');
        if (rest.isEmpty() ? !QFile::remove(userFile(d)) : !writeUser(d, rest, error)) {
            if (rest.isEmpty()) *error = userFile(d) + " cannot be removed";
            return false;
        }
    }
    return true;
}
bool Config::restoreLastGood(const QString &domain, QString *error) {
    QJsonObject o;
    if (!known(domain, error)) return false;
    if (!QFile::exists(lastGood(domain))) { *error = "no working version of " + domain + " was kept; the defaults apply after: reset " + domain; return false; }
    return readLayer(domain, lastGood(domain), &o, error) && writeUser(domain, o, error);
}
bool Config::reset(const QString &domain, QString *kept, QString *error) {
    kept->clear();
    if (!known(domain, error) || readOnly(error)) return false;
    QFile f(userFile(domain));
    if (!f.exists()) return true;
    const QString name = backup(error);
    if (name.isEmpty()) return false;
    *kept = stateDirectory() + "/backups/" + name + '/' + domain + ".json";
    if (f.remove()) return true;
    *error = f.fileName() + ": " + f.errorString();
    return false;
}
}
