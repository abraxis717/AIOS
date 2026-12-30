// Installed applications, from their desktop entries.
#pragma once
#include <QHash>
#include <QStringList>
struct DesktopEntry {
    QString id, name, comment, exec, icon, directory;
    QStringList categories, keywords;
    QString group;                           // class of its windows, if it says
    bool terminal = false, hidden = false;
    bool restorable = false;                 // it asks for nothing when it is closed, and is the same when started again
};
class Applications {
public:
    static Applications &get();              // as last read; reads them the first time
    static Applications &fresh();            // reads them now
    void rescan();
    const DesktopEntry *find(const QString &id) const;
    // Whose windows have this class; nullptr if none or more than one could be meant.
    const DesktopEntry *ofWindow(const QString &group) const;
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
