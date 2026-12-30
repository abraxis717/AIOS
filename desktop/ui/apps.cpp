#include "apps.h"
#include <QCollator>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QLocale>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <algorithm>

static Applications &only() { static Applications a; return a; }
Applications &Applications::get() { if (!only().read_) only().rescan(); return only(); }
Applications &Applications::fresh() { only().rescan(); return only(); }
namespace {
QString unescape(QString s) { return s.replace("\\s", " ").replace("\\n", "\n").replace("\\t", "\t").replace("\\r", "\r").replace("\\\\", "\\"); }
bool read(const QString &file, DesktopEntry *e) {
    QFile f(file);
    if (!f.open(QIODevice::ReadOnly) || f.size() > (1 << 20)) return false;
    QHash<QString, QString> v;
    bool here = false;
    for (const QByteArray &raw : f.readAll().split('\n')) {
        const QString l = QString::fromUtf8(raw).trimmed();
        if (l.startsWith('[')) { here = l == "[Desktop Entry]"; continue; }
        const qsizetype at = l.indexOf('=');
        if (here && at > 0 && !l.startsWith('#')) v.insert(l.left(at).trimmed(), l.mid(at + 1).trimmed());
    }
    auto local = [&](const QString &key) {
        const QString full = QLocale().name(), language = full.section('_', 0, 0);
        for (const QString &k : {key + '[' + full + ']', key + '[' + language + ']'}) if (v.contains(k)) return unescape(v[k]);
        return unescape(v.value(key));
    };
    if (v.value("Type") != "Application" || v.value("Name").isEmpty() || v.value("Exec").isEmpty() || v.value("Hidden") == "true") return false;
    const QString test = unescape(v.value("TryExec"));
    if (!test.isEmpty() && !(test.startsWith('/') ? QFileInfo(test).isExecutable() : !QStandardPaths::findExecutable(test).isEmpty())) return false;
    e->name = local("Name"); e->comment = local("Comment"); e->exec = unescape(v.value("Exec")); e->icon = unescape(v.value("Icon"));
    e->directory = unescape(v.value("Path")); e->terminal = v.value("Terminal") == "true";
    e->categories = v.value("Categories").split(';', Qt::SkipEmptyParts); e->keywords = local("Keywords").split(';', Qt::SkipEmptyParts);
    e->group = v.value("StartupWMClass"); e->restorable = v.value("X-AIOS-Restorable") == "true";
    const QStringList only = v.value("OnlyShowIn").split(';', Qt::SkipEmptyParts), never = v.value("NotShowIn").split(';', Qt::SkipEmptyParts);
    const QStringList me = qEnvironmentVariable("XDG_CURRENT_DESKTOP", "AIOS").split(':');
    auto mine = [&](const QStringList &l) { return std::any_of(me.begin(), me.end(), [&](const QString &d) { return l.contains(d); }); };
    e->hidden = v.value("NoDisplay") == "true" || (!only.isEmpty() && !mine(only)) || mine(never);
    return true;
}
}
void Applications::rescan() {
    all_.clear(); read_ = true;
    const QString home = qEnvironmentVariable("XDG_DATA_HOME", QDir::homePath() + "/.local/share");
    QStringList from{home};
    from << qEnvironmentVariable("XDG_DATA_DIRS", "/usr/local/share:/usr/share").split(':', Qt::SkipEmptyParts);
    for (const QString &d : from) {
        const QString base = d + "/applications/";
        QDirIterator it(base, {"*.desktop"}, QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QString file = it.next(), id = file.mid(base.size()).replace('/', '-');
            DesktopEntry e;
            if (all_.contains(id)) continue;             // the first directory wins, also to hide one
            if (!read(file, &e)) { e.hidden = true; e.exec.clear(); }
            e.id = id;
            all_.insert(id, e);
        }
    }
    all_.removeIf([](const auto &i) { return i.value().exec.isEmpty(); });
}
const DesktopEntry *Applications::find(const QString &id) const { const auto i = all_.constFind(id); return i == all_.cend() ? nullptr : &*i; }
const DesktopEntry *Applications::ofWindow(const QString &group) const {
    if (group.isEmpty()) return nullptr;
    const DesktopEntry *found = nullptr;
    for (const auto &e : all_) {
        const bool same = !e.group.isEmpty() ? !e.group.compare(group, Qt::CaseInsensitive) : !e.terminal && !e.id.chopped(8).section('.', -1).compare(group, Qt::CaseInsensitive);
        if (!same) continue;
        if (found) return nullptr;
        found = &e;
    }
    return found;
}
QList<const DesktopEntry *> Applications::visible() const {
    QList<const DesktopEntry *> r;
    for (const auto &e : all_) if (!e.hidden) r << &e;
    QCollator c; c.setCaseSensitivity(Qt::CaseInsensitive);
    std::sort(r.begin(), r.end(), [&](auto *a, auto *b) { const int d = c.compare(a->name, b->name); return d ? d < 0 : a->id < b->id; });
    return r;
}
QList<const DesktopEntry *> Applications::search(const QString &words) const {
    QList<QPair<int, const DesktopEntry *>> hits;
    const QStringList want = words.split(QRegularExpression("\\s+"), Qt::SkipEmptyParts);
    for (const auto *e : visible()) {
        int score = 0;
        for (const QString &w : want) {
            const int s = e->name.startsWith(w, Qt::CaseInsensitive) ? 4 : e->name.contains(w, Qt::CaseInsensitive) ? 3
                : e->keywords.join(' ').contains(w, Qt::CaseInsensitive) || e->comment.contains(w, Qt::CaseInsensitive) ? 2
                : e->id.contains(w, Qt::CaseInsensitive) ? 1 : 0;
            if (!s) { score = 0; break; }
            score += s;
        }
        if (score) hits << qMakePair(score, e);
    }
    std::stable_sort(hits.begin(), hits.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
    QList<const DesktopEntry *> r;
    for (const auto &h : hits) r << h.second;
    return r;
}
QList<QPair<QString, QList<const DesktopEntry *>>> Applications::byCategory() const {
    static const QList<QPair<QString, QStringList>> names{
        {"Accessories", {"Utility"}}, {"Development", {"Development"}}, {"Education", {"Education", "Science"}}, {"Games", {"Game"}},
        {"Graphics", {"Graphics"}}, {"Internet", {"Network"}}, {"Office", {"Office"}}, {"Sound and Video", {"AudioVideo", "Audio", "Video"}},
        {"System Utilities", {"System", "Settings"}}};
    QList<QPair<QString, QList<const DesktopEntry *>>> r;
    for (const auto &n : names) r << qMakePair(n.first, QList<const DesktopEntry *>());
    r << qMakePair(QString("Other"), QList<const DesktopEntry *>());
    for (const auto *e : visible()) {
        qsizetype at = names.size();
        // System first: a tool of the system is looked for there, whatever else it is.
        if (e->categories.contains("System") || e->categories.contains("Settings")) at = names.size() - 1;
        else for (qsizetype i = 0; i < names.size() && at == names.size(); i++)
            for (const QString &c : names[i].second) if (e->categories.contains(c)) { at = i; break; }
        r[at].second << e;
    }
    r.removeIf([](const auto &p) { return p.second.isEmpty(); });
    return r;
}
QStringList Applications::command(const DesktopEntry &e) {
    QStringList r; QString word; bool any = false, quoted = false;
    for (qsizetype i = 0; i < e.exec.size(); i++) {
        const QChar c = e.exec[i];
        if (c == '"') { quoted = !quoted; any = true; }
        else if (quoted && c == '\\' && i + 1 < e.exec.size()) word += e.exec[++i];
        else if (!quoted && c.isSpace()) { if (any) r << word; word.clear(); any = false; }
        else if (c == '%' && i + 1 < e.exec.size()) {
            const QChar f = e.exec[++i];
            if (f == '%') { word += f; any = true; }
            else if (f == 'c') { word += e.name; any = true; }   // the rest names files we do not pass
        }
        else { word += c; any = true; }
    }
    if (any) r << word;
    return r;
}
bool Applications::launchTerminal(const QStringList &command, QString *error) {
    for (const QString &t : {qEnvironmentVariable("AIOS_TERMINAL"), QString("qterminal"), QString("xterm")}) {
        if (t.isEmpty() || QStandardPaths::findExecutable(t).isEmpty()) continue;
        if (QProcess::startDetached(t, command.isEmpty() ? QStringList() : QStringList{"-e"} + command, QDir::homePath())) return true;
    }
    *error = "no terminal program is installed";
    return false;
}
bool Applications::launch(const DesktopEntry &e, QString *error) {
    QStringList c = command(e);
    if (c.isEmpty()) { *error = e.id + " names no command"; return false; }
    if (e.terminal) return launchTerminal(c, error);
    const QString program = c.takeFirst();
    if (QProcess::startDetached(program, c, e.directory.isEmpty() ? QDir::homePath() : e.directory)) return true;
    *error = "\"" + e.name + "\" could not be started: " + program;
    return false;
}
