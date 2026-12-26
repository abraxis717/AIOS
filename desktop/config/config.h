// Configuration files of the desktop: defaults, system, user and session layers,
// checked against a schema, replaced atomically, with the last working version kept.
// Needs only Qt Core, so the command line tool runs without a display.
#pragma once
#include <QJsonObject>
#include <QStringList>

namespace aios {

// Empty if the value satisfies the schema, else one line per problem: "a.b[2]: what".
QStringList validate(const QJsonValue &value, const QJsonObject &schema);
QJsonObject overlay(QJsonObject below, const QJsonObject &above);   // objects merge, the rest replaces
QJsonValue at(const QJsonObject &o, const QString &dotted);

class Config {
public:
    enum Layer { Defaults, System, User, Session };
    static const QStringList &domains();               // desktop, metro, chat
    static bool factory();                             // AIOS_FACTORY=1: defaults only, nothing written
    static QString path(const QString &domain, Layer);
    static QString stateDirectory();
    static QJsonObject schema(const QString &domain);
    static QJsonObject defaults(const QString &domain);

    struct Loaded {
        QJsonObject value;         // always complete and valid
        QStringList problems;      // of files that were not used
        bool recovered = false;    // the last working user file is in force instead of the current one
    };
    static Loaded load(const QString &domain);
    // The user file in force works: remember it. Call after activating a load() without problems.
    static void markGood(const QString &domain);

    // One layer's file. false with an error if it is unreadable or no object; a missing one is empty.
    static bool read(const QString &file, QJsonObject *out, QString *error);
    // The same for one of a domain, in the present format whatever it was written in.
    static bool readLayer(const QString &domain, const QString &file, QJsonObject *out, QString *error);
    // Problems that the file would cause as the user's layer.
    static QStringList check(const QString &domain, const QJsonObject &layer);
    // Replaces the user's file if the result is valid.
    static bool writeUser(const QString &domain, const QJsonObject &layer, QString *error);
    // Changes one value in the user's file; Undefined removes it.
    static bool setUser(const QString &domain, const QString &dotted, const QJsonValue &, QString *error);

    static QString backup(QString *error);             // of all user files; its name
    static QStringList backups();
    static bool restore(const QString &backup, QString *error);
    static bool restoreLastGood(const QString &domain, QString *error);
    // Named sets of values that belong together, from the package. use() writes them into the
    // user's files after a backup; leave() removes those that still are as the set had them.
    static QStringList presets();
    static QString describePreset(const QString &name);
    static bool usePreset(const QString &name, QString *kept, QString *error);
    static bool leavePreset(const QString &name, QStringList *own, QString *error);
    // Moves the user's file away into a backup. Other files are not touched.
    static bool reset(const QString &domain, QString *kept, QString *error);
};

bool writeAtomically(const QString &file, const QByteArray &, QString *error);
}
