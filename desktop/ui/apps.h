// Installed applications, from their desktop entries.
#pragma once
#include <QHash>
#include <QStringList>
struct DesktopEntry {
    QString id, name, comment, exec, icon, directory;
    QStringList categories, keywords;
    bool terminal = false, hidden = false;
};
class Applications {
public:
    static Applications &get();              // as last read; reads them the first time
    static Applications &fresh();            // reads them now
    void rescan();
    const DesktopEntry *find(const QString &id) const;
    QList<const DesktopEntry *> visible() const;                      // by name
    QList<const DesktopEntry *> search(const QString &words) const;   // best first
    // Categories a person would look in, each with its entries.
    QList<QPair<QString, QList<const DesktopEntry *>>> byCategory() const;
    static bool launch(const DesktopEntry &, QString *error);
    static bool launchTerminal(const QStringList &command, QString *error);
    static QStringList command(const DesktopEntry &);                 // Exec without field codes
private:
    QHash<QString, DesktopEntry> all_;
    bool read_ = false;
};
