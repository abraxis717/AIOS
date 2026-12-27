#include <QFileDialog>
#include <QProcess>
#include <QImageReader>
// Settings. The forms are made from the schemas that check the configuration, so
// there is a control for everything that can be set. Nothing is written until Apply;
// then every file is replaced as a whole, and only if it is valid.
#include "../config/config.h"
#include "../config/local.h"
#include "../shell/widgets.h"
#include "../ui/apps.h"
#include "../ui/icons.h"
#include "../ui/style.h"
#include "devices.h"
#include "facts.h"
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QStackedWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <functional>
using namespace aios;

struct Field { QString domain, key; std::function<QJsonValue()> get; std::function<void(const QJsonValue &)> set; };
struct ColorPatch : QWidget {
    QColor color;
    ColorPatch() { setFixedSize(32, 18); }
    void paintEvent(QPaintEvent *) override { QPainter p(this); paintRelief(&p, rect(), Relief::Recessed, 1, color); }
};
// A list in which the order matters.
class ListEditor : public QWidget {
public:
    QListWidget *list = new QListWidget;
    QPushButton *add = new QPushButton("&Add"), *remove = new QPushButton("&Remove");
    std::function<void()> changed = [] {};
    explicit ListEditor(int height = 100) {
        auto *row = new QHBoxLayout(this); row->setContentsMargins(0, 0, 0, 0);
        list->setFixedHeight(height);
        auto *side = new QVBoxLayout; auto *up = new QPushButton("Move &up"), *down = new QPushButton("Move &down");
        for (auto *b : {add, remove, up, down}) { b->setAutoDefault(false); side->addWidget(b); }
        side->addStretch(1); row->addWidget(list, 1); row->addLayout(side);
        connect(remove, &QPushButton::clicked, this, [this] { delete list->takeItem(list->currentRow()); changed(); });
        auto move = [this](int by) { const int r = list->currentRow(); if (r < 0 || r + by < 0 || r + by >= list->count()) return; auto *i = list->takeItem(r); list->insertItem(r + by, i); list->setCurrentRow(r + by); changed(); };
        connect(up, &QPushButton::clicked, this, [move] { move(-1); }); connect(down, &QPushButton::clicked, this, [move] { move(1); });
    }
    void put(const QString &text, const QJsonValue &v) { auto *i = new QListWidgetItem(text, list); i->setData(Qt::UserRole, QVariant::fromValue(v)); }
    QJsonArray values() const { QJsonArray a; for (int i = 0; i < list->count(); i++) a << list->item(i)->data(Qt::UserRole).toJsonValue(); return a; }
};
static QString applicationName(const QString &id) { const auto *e = Applications::get().find(id); return e ? e->name : id + " (not installed)"; }
static QString words(QString key) { key = key.section('.', -1).replace('_', ' ').replace(" ms", " (ms)"); key[0] = key[0].toUpper(); return key; }

class Settings : public QDialog {
public:
    explicit Settings(const QString &first) {
        setWindowTitle("Settings"); setObjectName("settings");
        for (const QString &d : Config::domains()) { schema_[d] = Config::schema(d); value_[d] = Config::load(d); }
        auto *all = new QVBoxLayout(this); auto *row = new QHBoxLayout;
        names_ = new QListWidget; names_->setFixedWidth(120); names_->setObjectName("pages"); names_->setSelectionMode(QAbstractItemView::SingleSelection);
        stack_ = new QStackedWidget;
        row->addWidget(names_); row->addWidget(stack_, 1); all->addLayout(row, 1);
        note_ = new QLabel; note_->setObjectName("note"); note_->setWordWrap(true); all->addWidget(note_);
        auto *b = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel | QDialogButtonBox::Apply);
        all->addWidget(b);
        connect(b, &QDialogButtonBox::accepted, this, [this] { if (apply()) accept(); });
        connect(b, &QDialogButtonBox::rejected, this, &QDialog::reject);
        connect(b->button(QDialogButtonBox::Apply), &QPushButton::clicked, this, [this] { apply(); });
        b->button(QDialogButtonBox::Apply)->setObjectName("apply");

        form("appearance", "Appearance", "desktop", {"theme"});
        form("taskbar", "Taskbar", "desktop", {"taskbar", "start", "clock", "telemetry", "display"});
        icons();
        network();
        metro();
        form("chat", "Chat", "chat", {"service", "input", "labels", "shortcuts", "window", "transcript"});
        display();
        input();
        recovery();
        connect(names_, &QListWidget::currentRowChanged, stack_, &QStackedWidget::setCurrentIndex);
        names_->setCurrentRow(std::max<int>(0, int(ids_.indexOf(first))));
        QStringList p;
        for (const auto &l : std::as_const(value_)) p += l.problems;
        if (Config::factory()) note_->setText("Factory session: nothing can be changed here.");
        else if (!p.isEmpty()) note_->setText("Not everything in the configuration could be used: " + p.first());
        b->button(QDialogButtonBox::Apply)->setEnabled(!Config::factory());
        resize(600, 480);
    }
private:
    void page(const QString &id, const QString &name, QWidget *w) {
        auto *s = new QScrollArea; s->setWidget(w); s->setWidgetResizable(true); s->setFrameShape(QFrame::NoFrame); s->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        names_->addItem(name); stack_->addWidget(s); ids_ << id;
    }
    void remember(const QString &domain, const QString &key, std::function<QJsonValue()> get, std::function<void(const QJsonValue &)> set) {
        set(at(value_[domain].value, key));
        fields_ << Field{domain, key, get, set};
    }
    // One control for one value, by the type that the schema gives it.
    QWidget *control(const QString &domain, const QString &key, const QJsonObject &s) {
        const QString type = s["type"].toString();
        if (s.contains("enum")) {
            auto *c = new QComboBox;
            for (const auto &v : s["enum"].toArray()) c->addItem(v.toVariant().toString(), QVariant::fromValue(QJsonValue(v)));
            remember(domain, key, [c] { return c->currentData().toJsonValue(); }, [c](const QJsonValue &v) { c->setCurrentIndex(c->findText(v.toVariant().toString())); });
            return c;
        }

        if (domain == "desktop" &&
            key == "desktop.wallpaper.image") {

            auto *w = new QWidget;
            auto *row = new QHBoxLayout(w);
            row->setContentsMargins(0, 0, 0, 0);

            auto *path = new QLineEdit;
            path->setMaxLength(4096);

            auto *browse = new QPushButton("Browse...");
            auto *factory = new QPushButton("Catato");

            browse->setAutoDefault(false);
            factory->setAutoDefault(false);

            row->addWidget(path, 1);
            row->addWidget(browse);
            row->addWidget(factory);

            connect(browse, &QPushButton::clicked,
                    w, [this, path] {
                const QString file =
                    QFileDialog::getOpenFileName(
                        this,
                        "Choose wallpaper",
                        path->text(),
                        "Images (*.png *.jpg *.jpeg *.bmp *.webp)");

                if (file.isEmpty())
                    return;

                if (!QImageReader(file).canRead()) {
                    QMessageBox::warning(
                        this, "Wallpaper",
                        "This image cannot be read.");
                    return;
                }

                path->setText(file);
            });

            connect(factory, &QPushButton::clicked,
                    w, [path] {
                path->setText(
                    "/usr/share/aios/desktop/wallpapers/"
                    "catato_sunshine.jpeg");
            });

            remember(domain, key,
                [path] {
                    return QJsonValue(path->text());
                },
                [path](const QJsonValue &v) {
                    path->setText(v.toString());
                });

            return w;
        }

        if (type == "boolean") { auto *c = new QCheckBox; remember(domain, key, [c] { return QJsonValue(c->isChecked()); }, [c](const QJsonValue &v) { c->setChecked(v.toBool()); }); return c; }
        if (type == "integer") { auto *c = new QSpinBox; c->setRange(s["minimum"].toInt(), s["maximum"].toInt()); remember(domain, key, [c] { return QJsonValue(c->value()); }, [c](const QJsonValue &v) { c->setValue(v.toInt()); }); return c; }
        if (type == "number") { auto *c = new QDoubleSpinBox; c->setRange(s["minimum"].toDouble(), s["maximum"].toDouble()); c->setSingleStep(0.25); remember(domain, key, [c] { return QJsonValue(c->value()); }, [c](const QJsonValue &v) { c->setValue(v.toDouble()); }); return c; }
        if (type == "object") {
            auto *c = new QLineEdit;         // free JSON; what is no object is refused by Apply
            remember(domain, key, [c] { const auto d = QJsonDocument::fromJson(c->text().toUtf8()); return d.isObject() ? QJsonValue(d.object()) : QJsonValue(c->text()); }, [c](const QJsonValue &v) { c->setText(QJsonDocument(v.toObject()).toJson(QJsonDocument::Compact)); });
            return c;
        }
        if (type == "array") {
            auto *l = new ListEditor(76);
            const QJsonArray choices = s["items"].toObject()["enum"].toArray();
            connect(l->add, &QPushButton::clicked, l, [l, choices] {
                QMenu m;
                auto offer = [&](QMenu *in, const QString &text, const QString &v) { in->addAction(text, [l, text, v] { l->put(text, v); }); };
                if (!choices.isEmpty()) { for (const auto &c : choices) if (!l->values().contains(c)) offer(&m, c.toString(), c.toString()); }
                else for (const auto &g : Applications::get().byCategory()) { auto *in = m.addMenu(g.first); for (const auto *e : g.second) offer(in, e->name, e->id); }
                if (!m.isEmpty()) m.exec(l->add->mapToGlobal(QPoint(0, l->add->height())));
            });
            remember(domain, key, [l] { return QJsonValue(l->values()); }, [l, choices](const QJsonValue &v) { l->list->clear(); for (const auto &x : v.toArray()) l->put(choices.isEmpty() ? applicationName(x.toString()) : x.toString(), x); });
            return l;
        }
        auto *c = new QLineEdit; c->setMaxLength(s["maxLength"].toInt(500));
        remember(domain, key, [c] { return QJsonValue(c->text()); }, [c](const QJsonValue &v) { c->setText(v.toString()); });
        if (!s["pattern"].toString().startsWith("^#")) return c;
        auto *w = new QWidget; auto *in = new QHBoxLayout(w); auto *patch = new ColorPatch;
        in->setContentsMargins(0, 0, 0, 0); c->setFixedWidth(80); in->addWidget(c); in->addWidget(patch); in->addStretch(1);
        auto shade = [c, patch] { patch->color = QColor::fromString(c->text()); patch->update(); };
        connect(c, &QLineEdit::textChanged, patch, shade); shade();
        return w;
    }
    void rows(QVBoxLayout *to, const QString &domain, const QString &key, const QJsonObject &s) {
        auto *g = new QGroupBox(s["description"].toString()); auto *f = new QFormLayout(g);
        f->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        to->addWidget(g);
        const QJsonObject p = s["properties"].toObject();
        for (const auto &name : s["x-order"].toArray()) {
            const QString k = name.toString();
            const QJsonObject o = p[k].toObject(); const QString full = key + "." + k;
            if (!o["properties"].toObject().isEmpty()) { rows(to, domain, full, o); continue; }
            QWidget *c = control(domain, full, o);
            c->setObjectName(domain + "." + full);
            const QString help = o["description"].toString();
            c->setToolTip(help); c->setAccessibleName(words(k)); c->setAccessibleDescription(help);
            auto *l = new QLabel(words(k) + ":"); l->setToolTip(help); l->setBuddy(c);
            f->addRow(l, c);
        }
        if (!f->rowCount()) { to->removeWidget(g); delete g; }
    }
    void form(const QString &id, const QString &name, const QString &domain, const QStringList &groups) {
        auto *w = new QWidget; auto *l = new QVBoxLayout(w); l->setContentsMargins(4, 0, 4, 0); l->setSpacing(8);
        for (const QString &g : groups) rows(l, domain, g, schema_[domain]["properties"].toObject()[g].toObject());
        l->addStretch(1);
        page(id, name, w);
    }
    void icons() {
        auto *w = new QWidget; auto *l = new QVBoxLayout(w); l->setContentsMargins(4, 0, 4, 0);
        auto *g = new QGroupBox("Icons on the desktop"); auto *in = new QVBoxLayout(g); auto *e = new ListEditor(220);
        in->addWidget(e); l->addWidget(g);
        rows(l, "desktop", "desktop.grid", schema_["desktop"]["properties"].toObject()["desktop"].toObject()["properties"].toObject()["grid"].toObject());
        l->addStretch(1);
        connect(e->add, &QPushButton::clicked, e, [e] {
            QMenu m;
            for (const auto &c : Applications::get().byCategory()) { auto *s = m.addMenu(c.first); for (const auto *a : c.second) { const QJsonObject v{{"name", a->name}, {"icon", a->icon}, {"open", a->id}}; s->addAction(a->name, [e, v] { e->put(v["name"].toString(), v); }); } }
            m.exec(e->add->mapToGlobal(QPoint(0, e->add->height())));
        });
        remember("desktop", "desktop.icons", [e] { return QJsonValue(e->values()); }, [e](const QJsonValue &v) { e->list->clear(); for (const auto &x : v.toArray()) e->put(x.toObject()["name"].toString(), x); });
        rows(l, "desktop", "desktop.wallpaper",
             schema_["desktop"]["properties"].toObject()
                 ["desktop"].toObject()["properties"].toObject()
                 ["wallpaper"].toObject());
        page("icons", "Desktop", w);
    }
    void metro() {
        auto *w = new QWidget; auto *l = new QVBoxLayout(w); l->setContentsMargins(4, 0, 4, 0); l->setSpacing(8);
        auto *g = new QGroupBox("Tiles and widgets"); auto *in = new QVBoxLayout(g);
        auto *top = new QHBoxLayout; auto *which = new QComboBox; which->setObjectName("metro-page");
        auto *more = new QPushButton("&New page..."), *rename = new QPushButton("Re&name..."), *less = new QPushButton("De&lete page");
        for (auto *b : {more, rename, less}) b->setAutoDefault(false);
        top->addWidget(new QLabel("Page:")); top->addWidget(which, 1); top->addWidget(more); top->addWidget(rename); top->addWidget(less);
        auto *e = new ListEditor(150); e->list->setObjectName("metro-tiles");
        auto *bottom = new QHBoxLayout; auto *wide = new QSpinBox, *high = new QSpinBox, *every = new QSpinBox;
        for (auto *s : {wide, high}) s->setRange(1, 6);
        every->setRange(500, 3600000); every->setSingleStep(500); every->setSuffix(" ms");
        bottom->addWidget(new QLabel("Squares:")); bottom->addWidget(wide); bottom->addWidget(new QLabel("by")); bottom->addWidget(high); bottom->addSpacing(8); bottom->addWidget(new QLabel("Updated every:")); bottom->addWidget(every); bottom->addStretch(1);
        // A place of its own, from 0 at the upper left; without it, a tile follows the one before.
        auto *second = new QHBoxLayout; auto *own = new QCheckBox("Place of its own, column"); own->setObjectName("metro-own"); auto *column = new QSpinBox, *line = new QSpinBox; column->setObjectName("metro-column"); line->setObjectName("metro-row");
        for (auto *s : {column, line}) s->setRange(0, 99);
        second->addWidget(own); second->addWidget(column); second->addWidget(new QLabel("row")); second->addWidget(line); second->addStretch(1);
        in->addLayout(top); in->addWidget(e); in->addLayout(bottom); in->addLayout(second); l->addWidget(g);
        auto label = [](const QJsonObject &t) {
            const auto *k = widgetKind(t["widget"].toString()); const QJsonArray s = t["size"].toArray();
            return (t.contains("widget") ? "Widget: " + QString(k ? k->title : "") : applicationName(t["app"].toString())) + QString("  (%1 by %2%3)").arg(s[0].toInt()).arg(s[1].toInt())
                .arg(t.contains("at") ? QString(", at %1, %2").arg(t["at"][0].toInt()).arg(t["at"][1].toInt()) : QString());
        };
        auto store = [this, e, which] { if (loading_ || which->currentIndex() < 0) return; QJsonObject p = pages_[which->currentIndex()].toObject(); p["tiles"] = e->values(); pages_[which->currentIndex()] = p; };
        auto open = [this, e, which, label] { loading_ = true; e->list->clear(); for (const auto &t : pages_[std::max(0, which->currentIndex())].toObject()["tiles"].toArray()) e->put(label(t.toObject()), t); loading_ = false; e->list->setCurrentRow(0); };
        auto names = [this, which, open](int at) { loading_ = true; which->clear(); for (const auto &p : std::as_const(pages_)) which->addItem(p.toObject()["name"].toString()); which->setCurrentIndex(at); loading_ = false; open(); };
        e->changed = store;
        connect(which, &QComboBox::currentIndexChanged, w, [this, open] { if (!loading_) open(); });
        connect(e->list, &QListWidget::currentItemChanged, w, [this, wide, high, every, own, column, line](QListWidgetItem *i) {
            if (!i) return;
            const QJsonObject t = i->data(Qt::UserRole).toJsonValue().toObject(); const QJsonArray s = t["size"].toArray();
            loading_ = true; wide->setValue(s[0].toInt()); high->setValue(s[1].toInt()); every->setEnabled(t.contains("widget"));
            if (const auto *k = widgetKind(t["widget"].toString())) every->setMinimum(k->shortest);
            every->setValue(t["interval_ms"].toInt());
            own->setChecked(t.contains("at")); column->setValue(t["at"][0].toInt()); line->setValue(t["at"][1].toInt()); for (auto *s : {column, line}) s->setEnabled(own->isChecked());
            loading_ = false;
        });
        auto change = [this, e, wide, high, every, own, column, line, label, store] {
            auto *i = e->list->currentItem();
            if (loading_ || !i) return;
            QJsonObject t = i->data(Qt::UserRole).toJsonValue().toObject();
            t["size"] = QJsonArray{wide->value(), high->value()};
            if (t.contains("widget")) t["interval_ms"] = every->value();
            for (auto *s : {column, line}) s->setEnabled(own->isChecked());
            if (own->isChecked()) t["at"] = QJsonArray{column->value(), line->value()}; else t.remove("at");
            i->setData(Qt::UserRole, QVariant::fromValue(QJsonValue(t))); i->setText(label(t)); store();
        };
        for (auto *s : {wide, high, every, column, line}) connect(s, &QSpinBox::valueChanged, w, change);
        connect(own, &QCheckBox::toggled, w, change);
        connect(e->add, &QPushButton::clicked, w, [e, label, store] {
            QMenu m; auto *widgets = m.addMenu("Widget"), *apps = m.addMenu("Application");
            auto put = [e, label, store](const QJsonObject &t) { e->put(label(t), t); store(); e->list->setCurrentRow(e->list->count() - 1); };
            for (const auto &k : widgetKinds()) { const QJsonObject t{{"widget", k.name}, {"size", QJsonArray{usualSize(k).width(), usualSize(k).height()}}, {"interval_ms", std::max(k.shortest, 2000)}}; widgets->addAction(k.title, [put, t] { put(t); }); }
            for (const auto &c : Applications::get().byCategory()) { auto *s = apps->addMenu(c.first); for (const auto *a : c.second) { const QJsonObject t{{"app", a->id}, {"size", QJsonArray{1, 1}}}; s->addAction(a->name, [put, t] { put(t); }); } }
            m.exec(e->add->mapToGlobal(QPoint(0, e->add->height())));
        });
        connect(more, &QPushButton::clicked, w, [this, names] { const QString n = QInputDialog::getText(this, "New page", "Name:").trimmed(); if (n.isEmpty() || pages_.size() >= 12) return; pages_ << QJsonObject{{"name", n.left(40)}, {"tiles", QJsonArray()}}; names(int(pages_.size()) - 1); });
        connect(rename, &QPushButton::clicked, w, [this, which, names] { const int i = which->currentIndex(); QJsonObject p = pages_[i].toObject(); const QString n = QInputDialog::getText(this, "Rename page", "Name:", QLineEdit::Normal, p["name"].toString()).trimmed(); if (n.isEmpty()) return; p["name"] = n.left(40); pages_[i] = p; names(i); });
        connect(less, &QPushButton::clicked, w, [this, which, names] { if (pages_.size() < 2) { note_->setText("One page has to stay."); return; } pages_.removeAt(which->currentIndex()); names(0); });
        remember("metro", "pages", [this] { return QJsonValue(pages_); }, [this, names](const QJsonValue &v) { pages_ = v.toArray(); names(0); });
        auto *g2 = new QGroupBox("Launcher"); auto *f = new QFormLayout(g2); l->addWidget(g2);
        for (const char *k : {"display", "columns"}) {
            const QJsonObject o = schema_["metro"]["properties"].toObject()[k].toObject(); auto *c = control("metro", k, o);
            c->setObjectName(QString("metro.") + k); c->setToolTip(o["description"].toString()); c->setAccessibleDescription(o["description"].toString()); f->addRow(words(k) + ":", c);
        }
        rows(l, "metro", "tile", schema_["metro"]["properties"].toObject()["tile"].toObject());
        l->addStretch(1);
        page("metro", "Metro", w);
    }

    void network() {
        auto *w = new QWidget;
        auto *l = new QVBoxLayout(w);
        l->setContentsMargins(4, 0, 4, 0);

        auto *g = new QGroupBox("Wireless networking");
        auto *in = new QVBoxLayout(g);

        auto *description = new QLabel(
            "Discover available Wi-Fi networks, connect by "
            "network name, and manage wireless authentication.");

        description->setWordWrap(true);

        auto *open = new QPushButton("Manage Wi-Fi networks...");
        open->setObjectName("manage-wifi");
        open->setAutoDefault(false);

        connect(open, &QPushButton::clicked, this, [this] {
            if (!QProcess::startDetached(
                    "/usr/bin/aios-network", QStringList{})) {
                QMessageBox::warning(
                    this, "Network",
                    "The wireless manager could not be started.");
            }
        });

        in->addWidget(description);
        in->addWidget(open);

        l->addWidget(g);
        l->addStretch(1);

        page("network", "Network", w);
    }

    void display() {
        auto *w = new QWidget; auto *l = new QVBoxLayout(w); l->setContentsMargins(4, 0, 4, 0);
        auto *g = new QGroupBox("Resolution"); auto *f = new QFormLayout(g); l->addWidget(g);
        auto *output = new QComboBox, *mode = new QComboBox; auto *use = new QPushButton("&Try it"); use->setAutoDefault(false);
        output->setObjectName("output"); mode->setObjectName("mode");
        f->addRow("Output:", output); f->addRow("Size:", mode); f->addRow(QString(), use);
        auto fill = [output, mode] { mode->clear(); for (const auto &o : facts::outputs()) if (o.name == output->currentText()) { mode->addItems(o.modes); mode->setCurrentText(o.size); } };
        for (const auto &o : facts::outputs()) if (o.connected) output->addItem(o.name);
        if (!output->count()) use->setEnabled(false);
        fill(); connect(output, &QComboBox::activated, w, fill);
        connect(use, &QPushButton::clicked, w, [this, output, mode, fill] {
            QString before;
            for (const auto &o : facts::outputs()) if (o.name == output->currentText()) before = o.size;
            const QJsonObject now{{"output", output->currentText()}, {"mode", mode->currentText()}};
            const QStringList p = devices::apply({{"display", now}});
            if (!p.isEmpty()) { note_->setText(p.first()); return; }
            // A screen that shows nothing must come back by itself.
            QMessageBox q(QMessageBox::NoIcon, "Display", {}, QMessageBox::Yes | QMessageBox::No, this);
            q.button(QMessageBox::Yes)->setText("&Keep"); q.button(QMessageBox::No)->setText("Go &back"); q.setDefaultButton(QMessageBox::No);
            int left = 15; QTimer t;
            auto tell = [&] { q.setText(QString("Keep this size? Going back in %1 seconds.").arg(left)); };
            tell(); connect(&t, &QTimer::timeout, &q, [&] { if (--left == 0) q.reject(); else tell(); }); t.start(1000);
            if (q.exec() != QMessageBox::Yes) { devices::apply({{"display", QJsonObject{{"output", output->currentText()}, {"mode", before}}}}); fill(); return; }
            QJsonObject d = devices::read(); d["display"] = now; QString error;
            note_->setText(Config::factory() ? "In use for this session." : devices::write(d, &error) ? "In use, also for the next session." : error);
        });
        auto *hint = new QLabel("To enlarge everything, set the scale under Appearance."); hint->setWordWrap(true); l->addWidget(hint);
        l->addStretch(1);
        page("display", "Display", w);
    }
    void input() {
        const QJsonObject now = devices::read(), k = now["keyboard"].toObject(), p = now["pointer"].toObject();
        auto *w = new QWidget; auto *l = new QVBoxLayout(w); l->setContentsMargins(4, 0, 4, 0); l->setSpacing(8);
        auto *g = new QGroupBox("Keyboard"); auto *f = new QFormLayout(g); l->addWidget(g);
        layout_ = new QComboBox; layout_->setEditable(true); layout_->setObjectName("layout");
        // The layouts that X knows, "code - name".
        bool in = false;
        for (const QString &s : facts::read("/usr/share/X11/xkb/rules/base.lst").split('\n')) { if (s.startsWith('!')) { in = s.contains("layout"); continue; } if (in && !s.trimmed().isEmpty()) layout_->addItem(s.simplified().section(' ', 0, 0) + " - " + s.simplified().section(' ', 1)); }
        layout_->model()->sort(0);
        const QString code = k["layout"].toString("us"); const int found = layout_->findText(code + " - ", Qt::MatchStartsWith);
        if (found >= 0) layout_->setCurrentIndex(found); else layout_->setEditText(code);
        variant_ = new QLineEdit(k["variant"].toString()); delay_ = new QSpinBox; delay_->setRange(100, 2000); delay_->setValue(k["delay"].toInt(500)); rate_ = new QSpinBox; rate_->setRange(1, 100); rate_->setValue(k["rate"].toInt(30));
        f->addRow("Layout:", layout_); f->addRow("Variant:", variant_); f->addRow("Repeats after (ms):", delay_); f->addRow("Repeats per second:", rate_);
        auto *g2 = new QGroupBox("Mouse"); auto *f2 = new QFormLayout(g2); l->addWidget(g2);
        speed_ = new QDoubleSpinBox; speed_->setRange(-1, 1); speed_->setSingleStep(0.1); speed_->setValue(p["speed"].toDouble()); left_ = new QCheckBox("Left-handed"); left_->setChecked(p["left_handed"].toBool());
        f2->addRow("Speed (-1 to 1):", speed_); f2->addRow(QString(), left_);
        l->addStretch(1);
        before_ = inputValue();
        page("input", "Keyboard, mouse", w);
    }
    QJsonObject inputValue() const {
        return {{"keyboard", QJsonObject{{"layout", layout_->currentText().section(' ', 0, 0)}, {"variant", variant_->text()}, {"delay", delay_->value()}, {"rate", rate_->value()}}},
                {"pointer", QJsonObject{{"speed", speed_->value()}, {"left_handed", left_->isChecked()}}}};
    }
    void recovery() {
        auto *w = new QWidget; auto *l = new QVBoxLayout(w); l->setContentsMargins(4, 0, 4, 0); l->setSpacing(8);
        auto *g = new QGroupBox("Back to the factory defaults"); auto *in = new QVBoxLayout(g); l->addWidget(g);
        auto *t = new QLabel("Your present settings are kept as a backup. Your files are not touched."); t->setWordWrap(true); in->addWidget(t);
        auto *row = new QHBoxLayout; in->addLayout(row);
        for (const QString &d : Config::domains()) {
            auto *b = new QPushButton("Reset " + (d == "metro" ? QString("Metro") : d)); b->setAutoDefault(false); b->setObjectName("reset:" + d); b->setEnabled(!Config::factory()); row->addWidget(b);
            connect(b, &QPushButton::clicked, this, [this, d] {
                if (QMessageBox(QMessageBox::NoIcon, "Settings", "Reset the settings of " + d + " to the factory defaults?", QMessageBox::Yes | QMessageBox::No, this).exec() != QMessageBox::Yes) return;
                QString kept, error;
                if (!Config::reset(d, &kept, &error)) { note_->setText(error); return; }
                again(); reload(kept.isEmpty() ? "Nothing had been changed." : "Reset. The former settings are in the backup " + kept + ".");
            });
        }
        row->addStretch(1);
        auto *g2 = new QGroupBox("Backups"); auto *in2 = new QVBoxLayout(g2); l->addWidget(g2);
        backups_ = new QListWidget; backups_->setFixedHeight(120); backups_->addItems(Config::backups()); in2->addWidget(backups_);
        auto *row2 = new QHBoxLayout; in2->addLayout(row2);
        auto *make = new QPushButton("&Make a backup"), *use = new QPushButton("&Restore the selected one");
        for (auto *b : {make, use}) { b->setAutoDefault(false); b->setEnabled(!Config::factory()); row2->addWidget(b); }
        row2->addStretch(1);
        connect(make, &QPushButton::clicked, this, [this] { QString e; const QString n = Config::backup(&e); note_->setText(n.isEmpty() ? e : "Backup " + n + " made."); refreshBackups(); });
        connect(use, &QPushButton::clicked, this, [this] { QString e; if (!backups_->currentItem()) { note_->setText("Select a backup first."); return; } if (!Config::restore(backups_->currentItem()->text(), &e)) { note_->setText(e); return; } again(); reload("Restored."); });
        l->addStretch(1);
        page("recovery", "Recovery", w);
    }
    void refreshBackups() { backups_->clear(); backups_->addItems(Config::backups()); }
    void again() {                           // the files changed underneath
        for (const QString &d : Config::domains()) value_[d] = Config::load(d);
        for (const auto &f : fields_) f.set(at(value_[f.domain].value, f.key));
        refreshBackups();
    }
    bool apply() {
        if (Config::factory()) return true;
        // First check everything, so that nothing is written if anything is wrong.
        QHash<QString, QJsonObject> layers;
        for (const auto &f : fields_) {
            const QJsonValue v = f.get();
            if (v == at(value_[f.domain].value, f.key)) continue;
            if (!layers.contains(f.domain)) { QJsonObject o; QString e; if (!Config::readLayer(f.domain, Config::path(f.domain, Config::User), &o, &e)) { note_->setText(e + ". Reset or repair it first."); return false; } layers[f.domain] = o; }
            QJsonObject one{{f.key.section('.', -1), v}};
            for (QString k = f.key; k.contains('.');) { k = k.section('.', 0, -2); one = QJsonObject{{k.section('.', -1), one}}; }
            layers[f.domain] = overlay(layers[f.domain], one);
        }
        for (auto it = layers.cbegin(); it != layers.cend(); ++it) if (const QStringList p = Config::check(it.key(), it.value()); !p.isEmpty()) { note_->setText("Nothing was changed. " + p.first()); return false; }
        QString e;
        for (auto it = layers.cbegin(); it != layers.cend(); ++it) if (!Config::writeUser(it.key(), it.value(), &e)) { note_->setText(e); return false; }
        const bool scale = layers.contains("desktop") && at(value_["desktop"].value, "theme.scale") != at(Config::load("desktop").value, "theme.scale");
        for (const QString &d : Config::domains()) value_[d] = Config::load(d);
        QStringList p;
        if (const QJsonObject i = inputValue(); i != before_) {
            p = devices::apply(i);
            QJsonObject d = devices::read(); d["keyboard"] = i["keyboard"]; d["pointer"] = i["pointer"];
            if (devices::write(d, &e)) before_ = i; else p << e;
        }
        if (layers.isEmpty()) { note_->setText(p.isEmpty() ? "Applied." : p.join(". ")); return p.isEmpty(); }
        if (layers.contains("chat")) Config::markGood("chat");
        reload(p.isEmpty() ? scale ? "Applied. The scale changes with the next session." : "Applied." : p.join(". "));
        return p.isEmpty();
    }
    void reload(const QString &note) {
        note_->setText(note);
        QString said;                        // by the shell, if one runs
        if (tellShell("reload", &said, 3000) == Told::Answered && said.startsWith("error")) note_->setText(said);
        Theme::current() = Theme::from(Config::load("desktop").value);
        qApp->setPalette(Theme::current().palette()); qApp->setFont(Theme::current().font());
    }
    QHash<QString, QJsonObject> schema_; QHash<QString, Config::Loaded> value_;
    QList<Field> fields_; QStringList ids_; QJsonArray pages_; bool loading_ = false;
    QListWidget *names_, *backups_ = nullptr; QStackedWidget *stack_; QLabel *note_;
    QComboBox *layout_; QLineEdit *variant_; QSpinBox *delay_, *rate_; QDoubleSpinBox *speed_; QCheckBox *left_; QJsonObject before_;
};
int main(int argc, char **argv) {
    if (argc == 2 && !qstrcmp(argv[1], "--apply-devices")) {
        QCoreApplication app(argc, argv);
        if (Config::factory()) return 0;
        QStringList p; const QJsonObject o = devices::read(&p);
        p += devices::apply(o);
        for (const QString &s : std::as_const(p)) qWarning("aios-settings: %s", qPrintable(s));
        return p.isEmpty() ? 0 : 1;
    }
    QApplication app(argc, argv);
    app.setApplicationName("aios-settings"); app.setApplicationVersion(AIOS_DESKTOP_VERSION); app.setDesktopFileName("aios-settings");
    applyStyle(app);
    app.setWindowIcon(icon("aios-settings"));
    const QStringList a = app.arguments();
    Settings s(a.size() == 3 && a[1] == "--page" ? a[2] : QString());
    s.show();
    return app.exec();
}
