// System Properties: measured values of this computer and of attached runtimes.
#include "../config/config.h"
#include "../ui/apps.h"
#include "../ui/compute.h"
#include "../ui/icons.h"
#include "../ui/style.h"
#include "../ui/telemetry.h"
#include "facts.h"
#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHeaderView>
#include <QLabel>
#include <QLibrary>
#include <QProcess>
#include <QProgressBar>
#include <QPushButton>
#include <QScreen>
#include <QTabWidget>
#include <QTreeWidget>
#include <QVBoxLayout>
using namespace aios;

static QLabel *value(const QString &t) {
    auto *l = new QLabel(t); l->setWordWrap(t.size() > 60); l->setTextInteractionFlags(Qt::TextSelectableByMouse); l->setTextFormat(Qt::PlainText);
    l->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    return l;
}
static QGroupBox *group(const QString &title, const facts::Pairs &p, QHash<QString, QLabel *> *keep = nullptr) {
    auto *g = new QGroupBox(title); auto *f = new QFormLayout(g);
    f->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    for (const auto &[k, v] : p) { auto *l = value(v); f->addRow(k + ":", l); if (keep) (*keep)[k] = l; }
    return g;
}
static QWidget *page(std::initializer_list<QWidget *> parts, bool stretch = true) {
    auto *w = new QWidget; auto *l = new QVBoxLayout(w);
    l->setSpacing(8);
    for (auto *p : parts) l->addWidget(p);
    if (stretch) l->addStretch(1);
    return w;
}
class Properties : public QDialog {
public:
    explicit Properties(const QString &tab) {
        setWindowTitle("System Properties"); setObjectName("properties");
        auto *all = new QVBoxLayout(this);
        tabs_ = new QTabWidget; tabs_->setObjectName("tabs");
        all->addWidget(tabs_, 1);

        // General
        auto *top = new QWidget; auto *row = new QHBoxLayout(top); auto *picture = new QLabel;
        picture->setPixmap(icon("aios-computer").pixmap(48, 48)); row->setContentsMargins(0, 0, 0, 0);
        row->addWidget(picture, 0, Qt::AlignTop); row->addWidget(group("This computer", facts::general()), 1);
        tabs_->addTab(page({top}), "General");

        // Hardware
        auto *tree = new QTreeWidget; tree->setHeaderLabels({"Device", "Details"}); tree->setObjectName("devices"); tree->setAlternatingRowColors(false);
        QHash<QString, QTreeWidgetItem *> kinds;
        for (const auto &d : facts::devices()) {
            QTreeWidgetItem *&k = kinds[d.kind];
            if (!k) { k = new QTreeWidgetItem(tree, {d.kind}); k->setFont(0, Theme::current().font(true)); }
            auto *i = new QTreeWidgetItem(k, {d.name, d.detail}); i->setToolTip(0, d.name); i->setToolTip(1, d.detail);
        }
        tree->expandAll(); tree->header()->setStretchLastSection(true); tree->setColumnWidth(0, 230);
        tabs_->addTab(page({tree}, false), "Hardware");

        // Devices
        device_ = new QComboBox; device_->setObjectName("device-choice"); device_->setAccessibleName("Device");
        deviceValues_ = table("Measured or granted", "device-values");
        note_ = value("Looking for runtimes..."); note_->setObjectName("device-note"); note_->setWordWrap(true); note_->setAlignment(Qt::AlignTop); note_->setMinimumHeight(32);
        tabs_->addTab(page({device_, deviceValues_, note_}, false), "Devices");
        static_cast<QBoxLayout *>(tabs_->widget(2)->layout())->setStretchFactor(deviceValues_, 1);
        connect(device_, &QComboBox::activated, this, [this] { show(); });

        // Resources
        auto *gauges = new QGroupBox("In use on the whole computer"); auto *f = new QFormLayout(gauges);
        for (auto *g : {&cpu_, &memory_}) { *g = new QProgressBar; (*g)->setRange(0, 1000); (*g)->setTextVisible(false); }
        cpuText_ = value("measuring..."); memoryText_ = value("measuring...");
        f->addRow("Processors:", cpuText_); f->addRow(cpu_); f->addRow("Memory:", memoryText_); f->addRow(memory_);
        tabs_->addTab(page({gauges, group("Operating system", facts::resources(), &system_)}), "Resources");

        // Runtime
        attached_ = value("Looking for runtimes..."); attached_->setObjectName("runtime-state"); choice_ = new QComboBox; choice_->setObjectName("runtime-choice");
        QLibrary library("aios", 1);
        using Version = const char *(*)();
        const auto version = reinterpret_cast<Version>(library.resolve("aios_version"));
        runtime_ = table("Of this runtime only", "runtime-values");
        attached_->setWordWrap(true); attached_->setAlignment(Qt::AlignTop); attached_->setMinimumHeight(32);
        tabs_->addTab(page({group("Installation", {{"Runtime library", version ? "version " + QString::fromUtf8(version()) : "not installed"}, {"Desktop", QString("version ") + AIOS_DESKTOP_VERSION}}), attached_, choice_, runtime_}, false), "Runtime");
        static_cast<QBoxLayout *>(tabs_->widget(4)->layout())->setStretchFactor(runtime_, 1);
        connect(choice_, &QComboBox::activated, this, [this] { show(); });

        // Display
        facts::Pairs d;
        const QScreen *s = screen();
        for (const auto &o : facts::outputs()) if (o.connected) d << qMakePair("Output " + o.name, o.size.isEmpty() ? "off" : o.size);
        d << qMakePair("Desktop", QString("%1 x %2 pixels, %3 bits").arg(int(s->geometry().width() * s->devicePixelRatio())).arg(int(s->geometry().height() * s->devicePixelRatio())).arg(s->depth()))
          << qMakePair("Enlarged by", QString::number(s->devicePixelRatio()))
          << qMakePair("Drawn by", "the processor, without a compositor or 3D acceleration");
        auto *change = new QPushButton("&Change..."); change->setAutoDefault(false);
        connect(change, &QPushButton::clicked, this, [change] { if (!QProcess::startDetached("aios-settings", {"--page", "display"})) change->setText("The settings are not installed"); });
        auto *displayPage = page({group("Display", d), change}); displayPage->layout()->setAlignment(change, Qt::AlignLeft);
        tabs_->addTab(displayPage, "Display");

        // About
        tabs_->addTab(page({group("About", {
            {"AIOS", QString("version ") + AIOS_DESKTOP_VERSION}, {"Desktop", QString("Qt ") + qVersion() + " Widgets, fvwm3, X11"}, {"Based on", "Arch Linux"},
            {"State", "in development; not qualified for production use"},
            {"License", "none chosen yet for AIOS itself; the packages of the system have their own, in /usr/share/licenses"}})}), "About");

        // Last, so that the keyboard comes to it after what is on the page.
        auto *b = new QDialogButtonBox(QDialogButtonBox::Close);
        connect(b, &QDialogButtonBox::rejected, this, &QDialog::reject);
        all->addWidget(b);

        for (int i = 0; i < tabs_->count(); i++) if (!tabs_->tabText(i).compare(tab, Qt::CaseInsensitive)) tabs_->setCurrentIndex(i);
        connect(tabs_, &QTabWidget::currentChanged, this, &Properties::watch);
        connect(&Telemetry::get(), &Telemetry::sampled, this, [this] { show(); });
        Telemetry::get().setShortest(at(Config::load("desktop").value, "telemetry.interval_ms").toInt());
        resize(460, 420);
        watch();
    }
protected:
    void changeEvent(QEvent *e) override { if (e->type() == QEvent::WindowStateChange) watch(); QDialog::changeEvent(e); }
private:
    static QTreeWidget *table(const QString &what, const QString &name) {
        auto *t = new QTreeWidget; t->setHeaderLabels({what, "Value"}); t->setObjectName(name); t->setRootIsDecorated(false); t->setColumnWidth(0, 230);
        return t;
    }
    // Rows stay where they are, so that what is chosen or scrolled to does, too.
    static void fill(QTreeWidget *t, const facts::Pairs &p) {
        while (t->topLevelItemCount() > p.size()) delete t->takeTopLevelItem(t->topLevelItemCount() - 1);
        while (t->topLevelItemCount() < p.size()) new QTreeWidgetItem(t);
        for (qsizetype r = 0; r < p.size(); r++) {
            auto *i = t->topLevelItem(int(r));
            for (const auto &[column, text] : {std::pair{0, p[r].first}, {1, p[r].second}}) { i->setText(column, text); i->setToolTip(column, text); }
        }
    }
    void devices(const Telemetry::Sample &s) {
        const auto all = compute(s);
        QStringList names; for (const auto &c : all) names << c.name + (c.of.isEmpty() ? "" : " (" + c.of + ")");
        if (names != devices_) {
            const QString chosen = device_->currentText();
            devices_ = names; device_->clear(); device_->addItems(names);
            device_->setCurrentIndex(std::max(0, device_->findText(chosen)));
        }
        fill(deviceValues_, all[std::max(0, device_->currentIndex())].all);
        note_->setText(all.size() > 1 ? "Only devices that running programs have registered are listed, with what these programs measured."
                                      : "No other device is registered. Programs with a runtime register the devices that they use; nothing is started here to look for some.");
    }
    // Measures only while something that changes can be seen.
    void watch() {
        const QString t = tabs_->tabText(tabs_->currentIndex());
        if (!isMinimized() && (t == "Devices" || t == "Resources" || t == "Runtime")) Telemetry::get().subscribe(this, 2000);
        else Telemetry::get().unsubscribe(this);
    }
    void show() {
        const auto &s = Telemetry::get().last();
        if (s.valid) {
            const double used = double(s.memoryTotal - s.memoryAvailable);
            if (s.cpu >= 0) { cpu_->setValue(int(s.cpu * 1000)); cpuText_->setText(QString("%1 % busy").arg(s.cpu * 100, 0, 'f', 1)); }
            memory_->setValue(int(used / double(s.memoryTotal) * 1000)); memoryText_->setText(sizeText(used) + " of " + sizeText(double(s.memoryTotal)));
        }
        if (tabs_->tabText(tabs_->currentIndex()) == "Devices") return devices(s);
        if (tabs_->tabText(tabs_->currentIndex()) == "Resources") for (const auto &[k, v] : facts::resources()) if (system_.contains(k)) system_[k]->setText(v);
        QStringList names;
        for (const auto &i : s.instances) names << i["name"].toString() + "." + QString::number(i["pid"].toInt());
        if (names != names_) {
            const QString chosen = choice_->currentText();
            names_ = names; choice_->clear(); choice_->addItems(names);
            choice_->setCurrentIndex(std::max(0, choice_->findText(chosen)));
        }
        choice_->setVisible(names.size() > 1); runtime_->setVisible(!names.isEmpty());
        if (names.isEmpty()) {
            attached_->setText("No runtime is attached. Runtimes live inside the programs that use them; those of yours that serve diagnostics appear here by themselves.");
            return;
        }
        const QJsonObject i = s.instances[std::max(0, choice_->currentIndex())];
        attached_->setText("Attached to " + names[std::max(0, choice_->currentIndex())] + ", library " + i["version"].toString());
        auto n = [&](const char *k) { return QString::number(at(i, k).toDouble(), 'f', 0); };
        auto z = [&](const char *k) { return sizeText(at(i, k).toDouble()); };
        facts::Pairs p{
            {"Running for", QString("%1 s").arg(i["uptime_ms"].toDouble() / 1000, 0, 'f', 0)},
            {"May do work", at(i, "entitlement.permitted").toInt() ? "yes, " + at(i, "entitlement.reason").toString() : "no, " + at(i, "entitlement.reason").toString()},
            {"Memory pressure seen", at(i, "entitlement.pressure").toString()},
            {"Lanes permitted / executing", n("entitlement.lanes") + " / " + n("lanes.executing") + " of " + n("lanes.capacity")},
            {"Contexts permitted / resident", n("entitlement.contexts") + " / " + n("contexts.resident")},
            {"Contexts admitted, retired, refused", n("contexts.admitted") + ", " + n("contexts.retired") + ", " + n("contexts.refused")},
            {"Requests done, failed, cancelled", n("requests.completed") + ", " + n("requests.failed") + ", " + n("requests.cancelled")},
            {"Memory accounted / budget", z("accounts.total.committed") + " / " + z("accounts.budget_bytes")},
            {"Arena in use / size", z("arena.allocated_bytes") + " / " + z("arena.capacity_bytes")},
            {"Shared resources", n("resources.count") + ", " + z("resources.bytes") + ", " + n("resources.references") + " references"},
            {"Messages delivered, waiting", n("messages.delivered") + ", " + n("messages.queued")},
            {"Governor", at(i, "control.phase").toString() + ", " + n("control.cycles") + " cycles"}};
        p << supervised(i);
        fill(runtime_, p);
    }
    QTabWidget *tabs_; QProgressBar *cpu_, *memory_; QLabel *cpuText_, *memoryText_, *attached_, *note_;
    QHash<QString, QLabel *> system_; QComboBox *choice_, *device_; QTreeWidget *runtime_, *deviceValues_; QStringList names_, devices_;
};
int main(int argc, char **argv) {
    QApplication app(argc, argv);
    app.setApplicationName("aios-properties"); app.setApplicationVersion(AIOS_DESKTOP_VERSION); app.setDesktopFileName("aios-properties");
    applyStyle(app);
    app.setWindowIcon(icon("aios-properties"));
    const QStringList a = app.arguments();
    Properties p(a.size() == 3 && a[1] == "--tab" ? a[2] : QString());
    static_cast<QWidget &>(p).show();
    return app.exec();
}
