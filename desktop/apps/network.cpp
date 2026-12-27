#include "../ui/relief.h"

#include <QApplication>
#include <QDialog>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QLabel>
#include <QProcess>
#include <QPushButton>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QMessageBox>
#include <QInputDialog>
#include <QLineEdit>
#include <QHash>
#include <QProcessEnvironment>
#include <QCheckBox>
#include <QFormLayout>
#include <QDialogButtonBox>
#include <algorithm>
#include <functional>

namespace {

QStringList fields(const QString &line)
{
    QStringList result;
    QString value;
    bool escaped = false;

    for (const QChar c : line) {
        if (escaped) {
            value += c;
            escaped = false;
        } else if (c == '\\') {
            escaped = true;
        } else if (c == ':') {
            result << value;
            value.clear();
        } else {
            value += c;
        }
    }

    if (escaped) value += '\\';
    result << value;
    return result;
}

struct Network {
    QString ssid;
    QString bssid;
    QString security;
    int strength = 0;
    bool connected = false;
};

class NetworkWindow : public QDialog {
public:
    NetworkWindow()
    {
        setWindowTitle("AIOS Wireless Networks");
        setMinimumSize(480, 360);

        auto *layout = new QVBoxLayout(this);

        status_ = new QLabel("Discovering wireless networks...");
        status_->setWordWrap(true);
        layout->addWidget(status_);

        list_ = new QTreeWidget;
        list_->setRootIsDecorated(false);
        list_->setAlternatingRowColors(true);
        list_->setHeaderLabels({
            "Network name", "Signal", "Security", "Status"
        });

        list_->header()->setSectionResizeMode(
            0, QHeaderView::Stretch
        );

        layout->addWidget(list_);

        auto *actions = new QHBoxLayout;

        auto *refresh = new QPushButton("Refresh");
        auto *enable = new QPushButton("Enable Wi-Fi");
        auto *disable = new QPushButton("Disable Wi-Fi");

        actions->addWidget(refresh);
        actions->addWidget(enable);
        actions->addWidget(disable);
        layout->addLayout(actions);

        auto *connection = new QHBoxLayout;

        connect_ = new QPushButton("Connect");
        disconnect_ = new QPushButton("Disconnect");
        auto *settings = new QPushButton("Network settings");
        auto *hidden = new QPushButton("Hidden network");

        connect_->setEnabled(false);
        disconnect_->setEnabled(false);

        connection->addWidget(connect_);
        connection->addWidget(disconnect_);
        connection->addWidget(settings);
        layout->addWidget(hidden);

        connect(hidden, &QPushButton::clicked,
                this, [this] { hiddenNetwork(); });
        layout->addLayout(connection);

        connect(refresh, &QPushButton::clicked,
                this, [this] { scan(true); });

        connect(enable, &QPushButton::clicked,
                this, [this] { radio(true); });

        connect(disable, &QPushButton::clicked,
                this, [this] { radio(false); });

        connect(connect_, &QPushButton::clicked,
                this, [this] { activate(); });

        connect(disconnect_, &QPushButton::clicked,
                this, [this] { disconnectNetwork(); });

        connect(settings, &QPushButton::clicked,
                this, [] {
            QProcess::startDetached(
                "nm-connection-editor", {}
            );
        });

        connect(list_, &QTreeWidget::itemSelectionChanged,
                this, [this] { selection(); });

        connect(list_, &QTreeWidget::itemDoubleClicked,
                this, [this] { activate(); });

        timer_.setInterval(10000);

        connect(&timer_, &QTimer::timeout,
                this, [this] { scan(false); });

        timer_.start();

        QTimer::singleShot(
            0, this, [this] { scan(true); }
        );
    }

private:
    using Result = std::function<void(bool, QString)>;

    QLabel *status_;
    QTreeWidget *list_;
    QPushButton *connect_;
    QPushButton *disconnect_;
    QTimer timer_;
    bool busy_ = false;
    QString device_;

    void run(QStringList args, Result callback)
    {
        if (busy_) return;
        busy_ = true;

        connect_->setEnabled(false);
        disconnect_->setEnabled(false);

        auto *p = new QProcess(this);

        auto env = QProcessEnvironment::systemEnvironment();
        env.insert("LC_ALL", "C");
        p->setProcessEnvironment(env);

        auto *timeout = new QTimer(p);
        timeout->setSingleShot(true);

        connect(timeout, &QTimer::timeout,
                p, [p] { p->kill(); });

        connect(p, &QProcess::errorOccurred,
                this, [this, p, callback](
                    QProcess::ProcessError error
                ) {
            if (error != QProcess::FailedToStart) return;

            busy_ = false;
            p->deleteLater();
            callback(false, "NetworkManager command unavailable");
            selection();
        });

        connect(p, &QProcess::finished,
                this, [this, p, timeout, callback](
                    int code, QProcess::ExitStatus state
                ) {
            timeout->stop();

            const bool ok =
                state == QProcess::NormalExit && code == 0;

            const QString output = QString::fromUtf8(
                ok ? p->readAllStandardOutput()
                   : p->readAllStandardError()
            );

            busy_ = false;
            p->deleteLater();
            callback(ok, output.trimmed());
            selection();
        });

        p->start("nmcli", args);
        timeout->start(35000);
    }

    void scan(bool refresh)
    {
        if (busy_) return;

        status_->setText("Discovering wireless networks...");

        run({
            "-t", "--escape", "yes",
            "-f", "DEVICE,TYPE,STATE", "device", "status"
        }, [this, refresh](bool ok, const QString &out) {
            if (!ok) {
                status_->setText(
                    "NetworkManager unavailable: " + out
                );
                return;
            }

            device_.clear();

            for (const auto &line : out.split('\n')) {
                const auto f = fields(line);

                if (f.size() >= 3 && f[1] == "wifi") {
                    if (device_.isEmpty() ||
                        f[2] == "connected")
                        device_ = f[0];
                }
            }

            if (device_.isEmpty()) {
                list_->clear();
                status_->setText(
                    "No wireless adapter detected. "
                    "Check the wireless driver."
                );
                return;
            }

            discover(refresh);
        });
    }

    void discover(bool refresh)
    {
        run({
            "-t", "--escape", "yes",
            "-f", "IN-USE,SSID,BSSID,SIGNAL,SECURITY",
            "device", "wifi", "list",
            "ifname", device_,
            "--rescan", refresh ? "yes" : "no"
        }, [this](bool ok, const QString &out) {
            if (!ok) {
                status_->setText(
                    "Wireless scan unavailable: " + out
                );
                return;
            }

            QHash<QString, Network> unique;

            for (const auto &line : out.split('\n')) {
                const auto f = fields(line);
                if (f.size() != 5 || f[1].isEmpty())
                    continue;

                Network n{
                    f[1], f[2], f[4],
                    f[3].toInt(), f[0] == "*"
                };

                const QString key =
                    n.ssid + QChar(0x1f) + n.security;

                if (!unique.contains(key) ||
                    n.connected ||
                    (!unique[key].connected &&
                     n.strength > unique[key].strength))
                    unique[key] = n;
            }

            auto networks = unique.values();

            std::sort(networks.begin(), networks.end(),
                [](const Network &a, const Network &b) {
                    if (a.connected != b.connected)
                        return a.connected;

                    return a.strength > b.strength;
                });

            const QString selected =
                list_->currentItem()
                ? list_->currentItem()->data(
                    0, Qt::UserRole
                  ).toString()
                : QString();

            list_->clear();

            for (const auto &n : networks) {
                auto *item = new QTreeWidgetItem({
                    n.ssid,
                    QString::number(n.strength) + "%",
                    n.security.isEmpty() || n.security == "--"
                        ? "Open" : n.security,
                    n.connected ? "Connected" : "Available"
                });

                item->setData(0, Qt::UserRole, n.bssid);
                item->setData(0, Qt::UserRole + 1, n.connected);
                item->setData(0, Qt::UserRole + 2, n.ssid);
                item->setData(0, Qt::UserRole + 3, n.security);

                list_->addTopLevelItem(item);

                if (n.bssid == selected)
                    list_->setCurrentItem(item);
            }

            status_->setText(
                networks.isEmpty()
                    ? "No networks found. Check Wi-Fi and refresh."
                    : QString("%1 wireless networks available")
                        .arg(networks.size())
            );
        });
    }

    void selection()
    {
        auto *item = list_->currentItem();

        const bool active = item &&
            item->data(0, Qt::UserRole + 1).toBool();

        connect_->setEnabled(!busy_ && item && !active);
        disconnect_->setEnabled(!busy_ && active);
    }


    void authenticate(QStringList args)
    {
        if (busy_) return;

        busy_ = true;
        selection();
        status_->setText("Connecting...");

        auto *p = new QProcess(this);
        p->setProcessChannelMode(QProcess::MergedChannels);

        auto env = QProcessEnvironment::systemEnvironment();
        env.insert("LC_ALL", "C");
        p->setProcessEnvironment(env);

        auto *timer = new QTimer(p);
        timer->setSingleShot(true);

        auto *pending = new QByteArray;
        auto *prompting = new bool(false);

        connect(p, &QObject::destroyed, this,
                [pending, prompting] {
            pending->fill('\0');
            delete pending;
            delete prompting;
        });

        connect(timer, &QTimer::timeout, p,
                [p] { p->kill(); });

        connect(p, &QProcess::readyRead, this,
                [this, p, timer, pending, prompting] {
            *pending += p->readAll();

            const auto lower = pending->toLower();

            const bool passwordPrompt =
                lower.contains("password") ||
                lower.contains("passphrase") ||
                lower.contains("psk");

            if (!passwordPrompt || *prompting) {
                if (pending->size() > 4096)
                    *pending = pending->right(1024);
                return;
            }

            *prompting = true;
            pending->fill('\0');
            pending->clear();
            timer->stop();

            bool accepted = false;

            QString password = QInputDialog::getText(
                this,
                "Wireless authentication",
                "Network password:",
                QLineEdit::Password,
                QString(),
                &accepted
            );

            if (!accepted ||
                p->state() != QProcess::Running) {
                password.fill(QChar(0));
                if (p->state() != QProcess::NotRunning)
                    p->kill();
                *prompting = false;
                return;
            }

            QByteArray secret = password.toUtf8();
            password.fill(QChar(0));

            if (secret.contains('\n') ||
                secret.contains('\r')) {
                secret.fill('\0');
                p->kill();
                *prompting = false;
                return;
            }

            secret.append('\n');
            p->write(secret);
            secret.fill('\0');

            *prompting = false;
            timer->start(60000);
        });

        connect(p, &QProcess::errorOccurred, this,
                [this, p](QProcess::ProcessError error) {
            if (error != QProcess::FailedToStart) return;

            busy_ = false;
            status_->setText(
                "Could not start NetworkManager."
            );
            selection();
            p->deleteLater();
        });

        connect(p, &QProcess::finished, this,
                [this, p, timer, prompting](
                    int code, QProcess::ExitStatus state
                ) {
            timer->stop();

            const bool ok =
                state == QProcess::NormalExit && code == 0;

            busy_ = false;

            if (*prompting) {
                status_->setText("Connection interrupted.");
                selection();
                return;
            }

            p->deleteLater();

            if (ok) {
                status_->setText("Connected.");
                scan(false);
            } else {
                status_->setText(
                    "Connection failed or cancelled. "
                    "Check credentials and retry."
                );
                selection();
            }
        });

        args.prepend("60");
        args.prepend("--wait");
        args.prepend("--ask");

        p->start("nmcli", args);
        timer->start(65000);
    }

    void activate()
    {
        if (busy_ || !list_->currentItem()) return;

        const auto *item = list_->currentItem();

        if (item->data(0, Qt::UserRole + 1).toBool())
            return;

        const QString bssid =
            item->data(0, Qt::UserRole).toString();

        authenticate({
            "device", "wifi", "connect", bssid,
            "ifname", device_
        });
    }

    void hiddenNetwork()
    {
        if (busy_ || device_.isEmpty()) return;

        bool accepted = false;

        const QString ssid = QInputDialog::getText(
            this,
            "Hidden wireless network",
            "Network name (SSID):",
            QLineEdit::Normal,
            QString(),
            &accepted
        );

        if (!accepted || ssid.isEmpty()) return;

        authenticate({
            "device", "wifi", "connect", ssid,
            "ifname", device_,
            "hidden", "yes"
        });
    }

    void disconnectNetwork()
    {
        if (device_.isEmpty()) return;

        run({
            "device", "disconnect", device_
        }, [this](bool ok, const QString &out) {
            if (ok) scan(false);
            else status_->setText(out);
        });
    }

    void radio(bool enabled)
    {
        run({
            "radio", "wifi", enabled ? "on" : "off"
        }, [this, enabled](bool ok, const QString &out) {
            if (!ok) {
                status_->setText(out);
                return;
            }

            if (enabled) scan(true);
            else {
                list_->clear();
                status_->setText("Wi-Fi disabled");
            }
        });
    }
};

}

int main(int argc, char **argv)
{
    QApplication app(argc, argv);

    app.setApplicationName("AIOS Network");
    app.setFont(aios::Theme::current().font());
    app.setPalette(aios::Theme::current().palette());

    NetworkWindow window;
    window.show();

    return app.exec();
}
