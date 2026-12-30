#include "reporter.h"
#include "../config/local.h"
#include "../ui/apps.h"
#include "x11.h"
#include <algorithm>
namespace {
constexpr int Again = 15000, Input = 10000;
QString plain(QString s, int most) {         // one field of a line
    for (QChar &c : s) if (c.category() == QChar::Other_Control) c = ' ';
    return s.left(most);
}
}
Reporter::Reporter() {
    again_.setSingleShot(true); again_.setInterval(Again);
    connect(&again_, &QTimer::timeout, this, &Reporter::go);
    input_.setInterval(Input); input_.setTimerType(Qt::CoarseTimer);
    connect(&input_, &QTimer::timeout, this, [this] {
        const qint64 idle = X11::get().idle();
        if (idle >= 0 && idle < Input) { used_ = true; go(); }
    });
    connect(&X11::get(), &X11::windowsChanged, this, &Reporter::go);
    go();
}
// What differs between what is and what has been said; so nothing has to be stored up.
QString Reporter::next() {
    const auto &all = X11::get().windows();
    quint32 front = 0;
    saying_ = 0;
    for (auto it = known_.begin(); it != known_.end(); ++it) {
        const quint32 id = it.key();
        if (std::any_of(all.begin(), all.end(), [id](const auto &w) { return w.id == id; })) continue;
        const bool refused = it->refused;
        known_.erase(it);
        if (front_ == id) front_ = 0;
        if (refused) return next();
        return QString("gone\t%1").arg(id);
    }
    for (const auto &w : all) {
        if (w.active) front = w.id;
        const QString title = plain(w.title, 150);
        const auto it = known_.constFind(w.id);
        if (w.group.isEmpty() || (it != known_.cend() && (it->refused || it->title == title))) continue;
        const DesktopEntry *e = it == known_.cend() ? Applications::get().ofWindow(w.group) : nullptr;
        known_[w.id].title = title;
        saying_ = w.id;
        return QStringList{"window", QString::number(w.id), QString::number(w.pid), plain(w.group, 60), e ? e->id : QString(), e && e->restorable ? "1" : "0", title}.join('\t');
    }
    if (front && (!known_.contains(front) || known_[front].refused)) front = 0;
    if (!frontKnown_ || front != front_) { front_ = front; frontKnown_ = true; used_ = false; return QString("front\t%1").arg(front); }
    if (used_ && front) { used_ = false; return QString("input\t%1").arg(front); }
    used_ = false;
    return {};
}
void Reporter::go() {
    if (talking_) return;                    // what is new is found when that is over
    const QString line = next();
    if (line.isEmpty()) { if (there_ && !input_.isActive()) input_.start(); return; }
    talking_ = true;
    aios::localAsk(aios::keeperPath(), line, 3000, this, [this](bool ok, const QByteArray &answer) {
        talking_ = false; there_ = ok;
        // Nobody there, or somebody who knows nothing of what has been said: from the beginning.
        const bool stranger = ok && answer == "error: unknown window";
        if (!ok || stranger) { known_.clear(); front_ = 0; frontKnown_ = false; used_ = false; }
        if (!ok) { input_.stop(); again_.start(); return; }
        if (!stranger && answer.startsWith("error") && saying_ && known_.contains(saying_)) known_[saying_].refused = true;
        go();
    });
}
