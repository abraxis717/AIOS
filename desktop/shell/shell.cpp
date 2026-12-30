#include "shell.h"
#include "../config/config.h"
#include "../ui/apps.h"
#include "../ui/icons.h"
#include "../ui/style.h"
#include "../ui/telemetry.h"
#include "desktop.h"
#include "metro.h"
#include "reporter.h"
#include "taskbar.h"
#include "x11.h"
#include <QApplication>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMenu>
#include <QMessageBox>
#include <QPixmapCache>
#include <QProcess>
#include <QPushButton>
#include <QScreen>
#include <algorithm>
using namespace aios;

Shell::~Shell() = default;
Shell::Shell() : server_([this](const QString &line) { return command(line); }) {
    rest_.setSingleShot(true); rest_.setInterval(1000);
    connect(&rest_, &QTimer::timeout, this, &Shell::forget);
    const QStringList p = reload(); if (!p.isEmpty()) showProblems(p, recovered_);
    showNotice();
    reporter_ = std::make_unique<Reporter>();
}
QStringList Shell::reload() {
    Applications::fresh();
    const auto d = Config::load("desktop"), m = Config::load("metro"), c = Config::load("chat");
    recovered_ = d.recovered || m.recovered || c.recovered;
    // What Start opens is asked when it is pressed; nothing on the screen depends on it.
    auto seen = [](QJsonObject c) { QJsonObject s = c["start"].toObject(); s.remove("mode"); c["start"] = s; return c; };
    const bool same = seen(d.value) == seen(config_);
    config_ = d.value;
    if (!same) {
        Theme::current() = Theme::from(config_);
        qApp->setPalette(Theme::current().palette());
        qApp->setFont(Theme::current().font());
        Telemetry::get().setShortest(at(config_, "telemetry.interval_ms").toInt());
        build();
    }
    metroConfig_ = m.value;
    if (metro_) metro_->configure(metroConfig_, markIcon(at(config_, "start.logo").toString(), 24));
    if (d.problems.isEmpty()) Config::markGood("desktop");
    if (m.problems.isEmpty()) Config::markGood("metro");
    return d.problems + m.problems + c.problems;
}
// Made when it is first wanted, and given back some time after it was closed.
Metro *Shell::metro() {
    if (!metro_) {
        metro_ = std::make_unique<Metro>();
        connect(metro_.get(), &Metro::launch, this, &Shell::launch);
        connect(metro_.get(), &Metro::opened, this, [this] { if (auto *s = taskbar_->startButton()) s->setLatched(true); });
        connect(metro_.get(), &Metro::closed, this, [this] { if (auto *s = taskbar_->startButton()) s->setLatched(false); rest_.start(); });
        connect(metro_.get(), &Metro::failed, this, [this](const QString &e) { showProblems({e}, false); });
        connect(metro_.get(), &Metro::configureRequested, this, [this] { QString e; const DesktopEntry *s = Applications::get().find("aios-settings.desktop"); if (!s || !QProcess::startDetached("aios-settings", {"--page", "metro"})) showProblems({"the settings are not installed"}, false); });
        connect(metro_.get(), &Metro::startMenuRequested, this, [this] { X11::get().whenKeyboardIsFree([this] { startMenu(); }); });
        metro_->configure(metroConfig_, markIcon(at(config_, "start.logo").toString(), 24));
    }
    return metro_.get();
}
bool Shell::metroOpen() const { return metro_ && metro_->isOpen(); }
void Shell::forget() {
    if (!metro_ || metro_->isOpen()) return;
    // A menu or a question of it may still be on its way out.
    if (QApplication::activePopupWidget() || QApplication::activeModalWidget()) return rest_.start();
    metro_.reset();
    QPixmapCache::clear();       // Qt would keep its pictures, and the next Metro makes its own
}
void Shell::build() {
    taskbar_.reset(); desktop_.reset();
    desktop_ = std::make_unique<Desktop>(config_, at(config_, "taskbar.height").toInt());
    taskbar_ = std::make_unique<Taskbar>(config_);
    connect(desktop_.get(), &Desktop::launch, this, &Shell::launch);
    connect(desktop_.get(), &Desktop::menuRequested, this, &Shell::desktopMenu);
    connect(taskbar_.get(), &Taskbar::launch, this, &Shell::launch);
    connect(taskbar_.get(), &Taskbar::startRequested, this, &Shell::start, Qt::QueuedConnection);
    if (auto *s = taskbar_->startButton()) {
        connect(s, &ReliefButton::menuRequested, this, &Shell::startChoice);
    }
    connect(taskbar_.get(), &Taskbar::menuRequested, this, &Shell::desktopMenu);
    desktop_->show(); taskbar_->show();
}
void Shell::showProblems(const QStringList &p, bool recovered) {
    auto *b = new QMessageBox(QMessageBox::NoIcon, "Configuration", recovered
        ? "A configuration file has a mistake. The last version that worked is in use."
        : "Something in the configuration cannot be used. What is valid is in use.", QMessageBox::Close);
    b->setObjectName("problems"); b->setAttribute(Qt::WA_DeleteOnClose);
    b->setInformativeText(p.mid(0, 8).join('\n') + (p.size() > 8 ? QString("\nand %1 more").arg(p.size() - 8) : QString()));
    if (recovered && !Config::factory()) {
        QPushButton *keep = b->addButton("Restore working version", QMessageBox::ActionRole);
        connect(keep, &QPushButton::clicked, this, [this] {
            QString e;
            for (const QString &d : Config::domains()) if (Config::load(d).recovered && !Config::restoreLastGood(d, &e)) showProblems({e}, false);
            reload();
        });
    }
    b->show();
}
void Shell::showNotice() {
    QFile f(qEnvironmentVariable("XDG_RUNTIME_DIR") + "/aios-session/notice");
    if (!f.open(QIODevice::ReadOnly)) return;
    const QString text = QString::fromUtf8(f.read(2000)).trimmed();
    f.remove();                              // once, not again if the shell is started anew
    if (text.isEmpty()) return;
    auto *b = new QMessageBox(QMessageBox::NoIcon, "Notice", text.section('\n', 0, 0), QMessageBox::Close);
    b->setObjectName("notice"); b->setAttribute(Qt::WA_DeleteOnClose); b->setTextFormat(Qt::PlainText);
    b->setInformativeText(text.section('\n', 1));
    b->show();
}
void Shell::launch(const QString &id) {
    const DesktopEntry *e = Applications::get().find(id);
    QString error = "\"" + id + "\" is not installed";
    if (!e || !Applications::launch(*e, &error)) showProblems({error}, false);
}
void Shell::start() {
    if (menu_) { menu_->close(); return; }
    if (metroOpen()) { metro_->hide(); return; }
    if (at(config_, "start.mode") == "metro") metro()->open(); else startMenu();
}
void Shell::chooseStart(const QString &mode) {
    QString e;
    if (!Config::factory() && !Config::setUser("desktop", "start.mode", mode, &e)) return showProblems({e}, false);
    QJsonObject s = config_["start"].toObject(); s["mode"] = mode; config_["start"] = s;
    if (!Config::factory()) Config::markGood("desktop");
}
// Both ways of starting something can always be had here, whichever Start itself opens.
void Shell::startChoice(const QPoint &p) {
    QMenu m; m.setObjectName("start-choice");
    const QString mode = at(config_, "start.mode").toString();
    m.addAction(icon("aios-applications"), "Open the &menu", this, [this] { X11::get().whenKeyboardIsFree([this] { startMenu(); }); });
    m.addAction(icon("aios-metro"), "&Open Metro", this, [this] { metro()->open(); });
    m.addSeparator();
    for (const auto &[text, value] : {std::pair{"&Start opens the menu", "menu"}, {"S&tart opens Metro", "metro"}}) {
        const QString v = value;
        QAction *a = m.addAction(text, this, [this, v] { chooseStart(v); }); a->setCheckable(true); a->setChecked(mode == v);
    }
    m.exec(p - QPoint(0, m.sizeHint().height()));
}
void Shell::startMenu() {
    auto *start = taskbar_->startButton();
    if (menu_) { menu_->close(); return; }
    if (metroOpen()) metro_->hide();
    Applications &a = Applications::fresh();
    auto *m = new QMenu; menu_ = m; m->setObjectName("start-menu"); m->setAttribute(Qt::WA_DeleteOnClose); m->setToolTipsVisible(true);
    auto entry = [&](QMenu *in, const DesktopEntry *e) {
        const QString id = e->id;
        QAction *x = in->addAction(icon(e->icon), QString(e->name).replace('&', "&&"), this, [this, id] { launch(id); });
        x->setToolTip(e->comment); x->setObjectName(id);
        return x;
    };
    auto sub = [&](QMenu *in, const QString &picture, const QString &name) { auto *s = in->addMenu(icon(picture), name); s->setToolTipsVisible(true); return s; };
    auto *programs = sub(m, "aios-applications", "&Applications"), *tools = sub(m, "aios-tools", "System &Utilities");
    for (const auto &g : a.byCategory()) {
        QMenu *in = g.first == "System Utilities" ? tools : sub(programs, "aios-applications", g.first);
        for (const auto *e : g.second) entry(in, e);
    }
    programs->menuAction()->setEnabled(!programs->isEmpty()); tools->menuAction()->setEnabled(!tools->isEmpty());
    m->addSeparator();
    for (const auto &v : at(config_, "start.shortcuts").toArray()) if (const auto *e = a.find(v.toString())) entry(m, e);
    m->addSeparator();
    m->addAction(icon("aios-search"), "Sea&rch...", this, [this] { metro()->open({}, true); });
    m->addAction(icon("aios-metro"), "&Metro", this, [this] { metro()->open(); });
    m->addSeparator();
    auto *s = sub(m, "aios-session", "S&ession");
    s->addAction("&Log out...", this, [this] { session("logout"); });
    s->addAction("&Restart...", this, [this] { session("reboot"); });
    s->addAction("&Shut down...", this, [this] { session("poweroff"); });
    if (start) start->setLatched(true);
    connect(m, &QMenu::aboutToHide, this, [this, m] {
        if (menu_ == m) menu_.clear();
        if (auto *b = taskbar_ ? taskbar_->startButton() : nullptr) {
            b->setDown(false);
            b->setLatched(metroOpen());
        }
    });
    const QRect g = taskbar_->geometry();
    m->ensurePolished();
    const QSize size = m->sizeHint();
    m->popup(QPoint(g.left() + (start ? start->mapTo(taskbar_.get(), QPoint()).x() : 0), g.top() - size.height()));
}
void Shell::desktopMenu(const QPoint &p) {
    QMenu m; m.setObjectName("desktop-menu");
    m.addAction(icon("aios-applications"), "&Start menu", this, [this] { X11::get().whenKeyboardIsFree([this] { startMenu(); }); });
    m.addAction(icon("aios-metro"), "&Metro", [this] { metro()->open(); });
    m.addAction(icon("aios-terminal"), "&Terminal", [this] { QString e; if (!Applications::launchTerminal({}, &e)) showProblems({e}, false); });
    m.addAction("Show &desktop", [] { X11::get().toggleDesktop(); });
    m.addSeparator();
    m.addAction("&Reload configuration", [this] { const QStringList e = reload(); if (!e.isEmpty()) showProblems(e, recovered_); });
    for (const char *id : {"aios-settings.desktop", "aios-properties.desktop"})
        if (const auto *e = Applications::get().find(id)) m.addAction(icon(e->icon), e->name, [this, id] { launch(id); });
    m.exec(p);
}
// Not quit(): that asks every window to close first, and the one of the icons lies in
// another, for which Qt takes it as refused.
static void end() { QCoreApplication::exit(0); }
void Shell::session(const QString &what) {
    const bool out = what == "logout";
    const QString question = out ? "Log out? Programs that are open will be closed." : what == "reboot" ? "Restart the computer?" : "Shut the computer down?";
    QMessageBox q(QMessageBox::NoIcon, "Session", question, QMessageBox::Yes | QMessageBox::Cancel);
    q.setObjectName("session-question"); q.setDefaultButton(QMessageBox::Cancel);
    q.button(QMessageBox::Yes)->setText(out ? "&Log out" : what == "reboot" ? "&Restart" : "&Shut down");
    if (q.exec() != QMessageBox::Yes) return;
    if (out) return end();
    QProcess p;                              // logind decides whether this person may
    p.start("systemctl", {what});
    if (!p.waitForFinished(15000) || p.exitCode()) showProblems({p.error() == QProcess::FailedToStart ? "systemctl is missing" : QString::fromUtf8(p.readAllStandardError()).trimmed()}, false);
}
bool Shell::listen(QString *error) { return server_.listen(qEnvironmentVariable("XDG_RUNTIME_DIR") + "/aios-shell.sock", error); }
QString Shell::command(const QString &line) {
    const QString what = line.section(' ', 0, 0), rest = line.section(' ', 1);
    QString error;
    if (what == "reload") { const QStringList p = reload(); return p.isEmpty() ? "ok" : "error: not everything could be used\n" + p.join('\n'); }
    if (what == "state") return QString::fromUtf8(QJsonDocument(state()).toJson(QJsonDocument::Compact));
    if (what == "start") X11::get().whenKeyboardIsFree([this] { start(); });
    else if (what == "menu") X11::get().whenKeyboardIsFree([this] { startMenu(); });
    else if (what == "metro") QTimer::singleShot(0, this, [this, rest] { if (metroOpen() && rest.isEmpty()) metro_->hide(); else metro()->open(rest); });
    else if (what == "search") QTimer::singleShot(0, this, [this] { metro()->open({}, true); });
    else if (what == "show-desktop") X11::get().toggleDesktop();
    else if (what == "terminal") { if (!Applications::launchTerminal({}, &error)) return "error: " + error; }
    else if (what == "launch") { const auto *e = Applications::get().find(rest); if (!e) return "error: not installed"; if (!Applications::launch(*e, &error)) return "error: " + error; }
    else if (what == "close") {
        const quint32 id = rest.toUInt(nullptr, 0);
        const auto &all = X11::get().windows();
        if (std::none_of(all.begin(), all.end(), [id](const auto &w) { return w.id == id; })) return "error: no such window";
        X11::get().close(id);
    }
    else if (what == "help") X11::get().askForHelp(rest.toUInt(nullptr, 0));
    else if (what == "logout") QTimer::singleShot(0, qApp, end);
    else return "error: unknown request";
    return "ok";
}
// Where everything is, for tests and for programs that help with using the desktop.
QJsonObject Shell::state() const {
    auto place = [](const QWidget *w) { const QPoint p = w->mapToGlobal(QPoint()); return QJsonArray{p.x(), p.y(), w->width(), w->height()}; };
    const QRect g = desktop_->geometry();
    Q_UNUSED(g);
    QJsonArray all;
    for (QWidget *top : QApplication::topLevelWidgets()) {
        if (!top->isVisible()) continue;
        QJsonObject parts;
        for (const auto *b : top->findChildren<QWidget *>()) if (b->isVisible() && !b->objectName().isEmpty() && !b->objectName().startsWith("qt_")) parts[b->objectName()] = place(b);
        if (const auto *m = qobject_cast<const QMenu *>(top)) for (QAction *a : m->actions()) if (!a->isSeparator()) {
            const QRect r = m->actionGeometry(a); const QPoint p = m->mapToGlobal(r.topLeft());
            parts[a->text().remove('&')] = QJsonArray{p.x(), p.y(), r.width(), r.height()};
        }
        all << QJsonObject{{"name", top->objectName()}, {"title", top->windowTitle()}, {"at", place(top)}, {"parts", parts}};
    }
    QJsonArray windows;
    for (const auto &w : X11::get().windows()) windows << QJsonObject{{"title", w.title}, {"class", w.name}, {"id", double(w.id)}, {"pid", double(w.pid)}, {"active", w.active}, {"minimized", w.minimized}};
    const Telemetry &t = Telemetry::get();
    QJsonArray screens;
    for (const QScreen *s : qApp->screens()) { const QRect r = s->geometry(); screens << QJsonObject{{"name", s->name()}, {"at", QJsonArray{r.x(), r.y(), r.width(), r.height()}}, {"primary", s == qApp->primaryScreen()}}; }
    return {{"screens", screens}, {"start", at(config_, "start.mode")}, {"surfaces", all}, {"windows", windows}, {"recovered", recovered_}, {"factory", Config::factory()}, {"measurements", double(t.count())}, {"measuring", !t.idle()},
            {"scale", qApp->devicePixelRatio()}, {"version", AIOS_DESKTOP_VERSION}};
}
