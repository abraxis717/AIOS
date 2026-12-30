// The session inspector: what the session keeper (docs/sessions.md) knows of applications,
// windows and web pages, and what this person wants done with them. It decides nothing.
#include "../config/local.h"
#include "../ui/apps.h"
#include "../ui/style.h"
#include <QApplication>
#include <QCheckBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>
using namespace aios;
namespace {
enum { Name, State, Memory, CanGive, Used, Relevance, Stays, Back, Columns };
QString bytes(double b) { return b <= 0 ? QString() : QLocale().formattedDataSize(qint64(b), 1); }
QString ago(double s) {
    return s < 0 ? QString("not yet") : s < 60 ? QString("now") : s < 3600 ? QString("%1 min ago").arg(int(s / 60)) : QString("%1 h ago").arg(s / 3600, 0, 'f', 1);
}
const QHash<QString, QString> &words() {
    static const QHash<QString, QString> w{
        {"active", "In memory"}, {"idle", "In memory, unused"}, {"quiesced", "Standing still"}, {"compacted", "Text only"}, {"compressed", "Compressed"}, {"reconstructible", "Put away"},
        {"pinned", "kept by you"}, {"foreground", "in use"}, {"unsaved", "unsaved work"}, {"busy", "a command is running"}, {"essential", "the desktop needs it"}, {"external", "holds a connection or device"},
        {"needed", "another one needs it"}, {"recent", "just restored"}, {"unasked", "only if you ask"}, {"unsupported", "cannot be put away"}, {"relevant", "used recently"}};
    return w;
}
QString told(const QString &w) { return words().value(w, w); }
}
class Inspector : public QWidget {
public:
    Inspector() {
        setWindowTitle("Session Inspector"); setObjectName("inspector"); resize(860, 480);
        auto *all = new QVBoxLayout(this);
        summary_ = new QLabel("Asking the session keeper..."); summary_->setObjectName("summary"); summary_->setWordWrap(true); summary_->setTextFormat(Qt::PlainText);
        tree_ = new QTreeWidget; tree_->setObjectName("sessions"); tree_->setColumnCount(Columns); tree_->setUniformRowHeights(true); tree_->setAlternatingRowColors(true);
        tree_->setHeaderLabels({"Name", "State", "Memory", "Can give back", "Last used", "Relevance", "Stays because", "Can be restored"});
        tree_->header()->setStretchLastSection(false); tree_->header()->setSectionResizeMode(Name, QHeaderView::Interactive);
        for (int c = 1; c < Columns; c++) tree_->header()->setSectionResizeMode(c, QHeaderView::ResizeToContents);
        more_ = new QCheckBox("&Processes and engines too"); more_->setObjectName("more");
        auto *row = new QHBoxLayout; row->addWidget(more_); row->addStretch();
        const struct { const char *text, *name, *what, *help; } buttons[] = {
            {"&Keep in memory", "pin", "pin", "Nothing is taken from it until you say otherwise"},
            {"Make s&maller", "compact", "compact", "Keeps what it shows, compressed, and ends what computes it"},
            {"Put &away", "dormant", "dormant", "Keeps only what is needed to open it again"},
            {"&Restore", "restore", "restore", "In memory again"},
            {"&Close...", "close", "close", "As if its window were closed"}};
        for (const auto &b : buttons) {
            auto *p = new QPushButton(b.text); p->setObjectName(b.name); p->setToolTip(b.help);
            const QString what = b.what;
            connect(p, &QPushButton::clicked, this, [this, what] { act(what); });
            row->addWidget(p); buttons_ << p;
        }
        all->addWidget(summary_); all->addWidget(tree_, 1); all->addLayout(row);
        connect(tree_, &QTreeWidget::itemSelectionChanged, this, &Inspector::enable);
        connect(tree_->header(), &QHeaderView::sectionResized, this, [this](int c) { if (c != Name) fit(); });
        // Whatever is clicked in a row, what is typed then is looked for among the names.
        connect(tree_, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem *i) { if (i && tree_->currentColumn() != Name) tree_->setCurrentItem(i, Name, QItemSelectionModel::NoUpdate); });
        connect(more_, &QCheckBox::toggled, this, &Inspector::show_);
        timer_.setInterval(2000); connect(&timer_, &QTimer::timeout, this, &Inspector::look);
        enable();
    }
protected:
    void showEvent(QShowEvent *) override { look(); timer_.start(); }
    void hideEvent(QHideEvent *) override { timer_.stop(); }
    void resizeEvent(QResizeEvent *) override { QTimer::singleShot(0, this, &Inspector::fit); }
private:
    // The names get what the others leave, and enough to be read in any case; then one can scroll.
    void fit() {
        int rest = tree_->viewport()->width();
        for (int c = 1; c < Columns; c++) rest -= tree_->columnWidth(c);
        tree_->setColumnWidth(Name, qMax(24 * fontMetrics().averageCharWidth(), rest));
    }
    void look() {
        if (looking_ || isMinimized()) return;
        looking_ = true; next_.clear();
        localAsk(keeperPath(), "status", 3000, this, [this](bool ok, const QByteArray &a) {
            status_ = QJsonDocument::fromJson(a).object();
            if (!ok || status_.isEmpty()) {
                looking_ = false; sessions_.clear(); show_();
                summary_->setText("Nobody keeps track of sessions here. The desktop starts aios-sessions if it is installed.");
                return;
            }
            read(0);
        });
    }
    void read(int from) {
        localAsk(keeperPath(), QString("list\t%1").arg(from), 3000, this, [this](bool ok, const QByteArray &a) {
            const QJsonObject o = QJsonDocument::fromJson(a).object();
            for (const auto &v : o["sessions"].toArray()) next_ << v.toObject();
            // 1024 at most, in answers of 64; more than that is no list to look at.
            if (ok && o["next"].toInt() && next_.size() < 2048) return read(o["next"].toInt());
            looking_ = false; sessions_ = next_; show_();
        });
    }
    void show_() {
        // What is there already is changed in place: chosen, open and scrolled stay as they are.
        QHash<double, QJsonObject> now;
        QList<double> fresh;
        for (const QJsonObject &s : std::as_const(sessions_)) {
            const QString kind = s["kind"].toString();
            if (!more_->isChecked() && (kind == "process" || (kind == "browser" && s["name"] == "terminal browser"))) continue;
            const double id = s["id"].toDouble();
            now[id] = s;
            QTreeWidgetItem *&i = items_[id];
            if (!i) { i = new QTreeWidgetItem; fresh << id; }
            const auto put = [i](int c, const QString &t) { if (i->text(c) != t) i->setText(c, t); };
            QStringList why;
            for (const auto &w : s["protection"].toArray()) why << told(w.toString());
            if (why.size() > 1) why.removeAll(told("unasked"));      // the weakest of reasons
            const QJsonArray can = s["can"].toArray();
            const bool page = kind == "website", program = kind == "application" || kind == "instance";
            QString name = s["name"].toString();
            if (page && !s["title"].toString().isEmpty()) name = s["title"].toString();
            // Its windows have a class; people know it by the name in the menu.
            if (program) if (const auto *e = Applications::get().ofWindow(name)) name = e->name;
            put(Name, name);
            i->setToolTip(Name, page ? s["url"].toString().toHtmlEscaped() : kind);
            put(State, told(s["state"].toString()));
            put(Memory, bytes(s["resident_bytes"].toDouble() + s["compressed_bytes"].toDouble()));
            put(CanGive, can.isEmpty() ? QString() : bytes(s["reclaimable_bytes"].toDouble()));
            put(Used, ago(s["touched_s"].toDouble()));
            put(Relevance, QString("%1 %").arg(qRound(s["relevance"].toDouble() * 100)));
            put(Stays, why.join(", "));
            put(Back, can.contains("reconstruct") ? (page ? "loaded again" : "started again") : "no");
            if (i->treeWidget()) { i->setData(0, Qt::UserRole, s); continue; }
            for (int c : {Memory, CanGive, Relevance}) i->setTextAlignment(c, Qt::AlignRight | Qt::AlignVCenter);
            i->setData(0, Qt::UserRole, s);
        }
        for (auto it = items_.begin(); it != items_.end();) {
            if (now.contains(it.key())) { ++it; continue; }
            QTreeWidgetItem *gone = it.value();
            it = items_.erase(it);
            for (QTreeWidgetItem *c : gone->takeChildren()) tree_->addTopLevelItem(c);   // looked at below, like the rest
            delete gone;
        }
        for (auto it = items_.cbegin(); it != items_.cend(); ++it) {
            QTreeWidgetItem *i = it.value(), *o = items_.value(now[it.key()]["owner"].toDouble()), *has = i->parent();
            if (o == i) o = nullptr;
            if (i->treeWidget() && has == o) continue;
            if (has) has->removeChild(i); else if (i->treeWidget()) tree_->takeTopLevelItem(tree_->indexOfTopLevelItem(i));
            if (o) o->addChild(i); else tree_->addTopLevelItem(i);
        }
        for (const double id : std::as_const(fresh)) items_[id]->setExpanded(true);
        enable();
        if (status_.isEmpty()) return;
        const QJsonObject b = status_["breakers"].toObject(), store = status_["storage"].toObject();
        QStringList shut;
        for (auto it = b.begin(); it != b.end(); ++it) if (it.value() == "open") shut << it.key();
        QString t = QString("%1 sessions, %2 of them in memory with %3, %4 put away or compressed in %5.").arg(status_["sessions"].toInt()).arg(status_["resident"].toInt())
            .arg(QLocale().formattedDataSize(qint64(status_["resident_bytes"].toDouble()), 1)).arg(status_["dormant"].toInt()).arg(QLocale().formattedDataSize(qint64(status_["store_bytes"].toDouble()), 1));
        t += shut.isEmpty() ? " Memory is not short." : " Memory is short: " + shut.join(", ") + ".";
        if (!store["volatile"].toBool()) t += " What is kept here may reach a disk: " + (status_["disk_swaps"].toInt() > 0 ? QString("the system swaps to one.") : QString("its directory is not known to be in memory."));
        summary_->setText(t);
    }
    static QJsonObject of(const QTreeWidgetItem *i) { return i->data(0, Qt::UserRole).toJsonObject(); }
    // What the buttons act on. A program that runs once is meant when its name is chosen.
    QJsonObject chosen() const {
        const auto l = tree_->selectedItems();
        if (l.isEmpty()) return {};
        const QTreeWidgetItem *i = l[0];
        return of(i)["kind"] == "application" && i->childCount() == 1 && of(i->child(0))["kind"] == "instance" ? of(i->child(0)) : of(i);
    }
    void enable() {
        const QJsonObject s = chosen();
        const QJsonArray can = s["can"].toArray(), why = s["protection"].toArray();
        const QString kind = s["kind"].toString(), state = s["state"].toString();
        const bool pinned = why.contains("pinned"), dormant = state == "compressed" || state == "reconstructible";
        // What would be refused is not offered; why it stays is in the table.
        bool held = false;
        for (const char *w : {"pinned", "foreground", "unsaved", "busy", "essential", "external", "needed"}) held |= why.contains(w);
        const bool real = !s.isEmpty() && kind != "process" && !doing_;
        buttons_[0]->setText(pinned ? "Do not &keep" : "&Keep in memory");
        buttons_[0]->setEnabled(real);
        buttons_[1]->setEnabled(real && !held && can.contains("compact") && !dormant);
        buttons_[2]->setEnabled(real && !held && can.contains("reconstruct") && state != "reconstructible");
        buttons_[3]->setEnabled(real && !can.isEmpty() && (dormant || state == "compacted"));
        buttons_[4]->setEnabled(real && (kind == "window" || kind == "instance" || kind == "website" || (kind == "browser" && s["name"] != "terminal browser")));
    }
    void act(QString what) {
        const QJsonObject s = chosen();
        if (s.isEmpty() || doing_) return;
        if (what == "pin" && s["protection"].toArray().contains("pinned")) what = "unpin";
        if (what == "close" && QMessageBox::question(this, "Session Inspector", "Close \"" + s["name"].toString() + "\"?", QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) return;
        doing_ = true; enable();
        // Restoring starts a program or loads a page.
        localAsk(keeperPath(), what + QString("\t%1").arg(qint64(s["id"].toDouble())), 60000, this, [this](bool ok, const QByteArray &a) {
            doing_ = false; enable(); look();
            if (ok && !a.startsWith("error: ")) return;
            QMessageBox b(QMessageBox::NoIcon, "Session Inspector", ok ? "That was not done: " + QString::fromUtf8(a.mid(7)) + "." : QString("The session keeper does not answer."), QMessageBox::Close, this);
            b.setObjectName("refusal"); b.setTextFormat(Qt::PlainText); b.exec();
        });
    }
    QLabel *summary_; QTreeWidget *tree_; QCheckBox *more_; QList<QPushButton *> buttons_; QTimer timer_;
    QJsonObject status_; QList<QJsonObject> sessions_, next_;
    QHash<double, QTreeWidgetItem *> items_;                       // those of the tree, by session
    bool looking_ = false, doing_ = false;
};
int main(int argc, char **argv) {
    QApplication app(argc, argv);
    app.setApplicationName("aios-inspector"); app.setApplicationVersion(AIOS_DESKTOP_VERSION);
    applyStyle(app);
    Inspector w; w.show();
    return app.exec();
}
