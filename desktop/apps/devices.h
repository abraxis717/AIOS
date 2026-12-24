// Keyboard, pointer and display of this person's sessions: devices.json, data only.
#pragma once
#include <QJsonObject>
#include <QStringList>
namespace devices {
QString file();
QJsonObject read(QStringList *problems = nullptr);          // {} if there is none
bool write(const QJsonObject &, QString *error);
QStringList check(const QJsonObject &);
QStringList apply(const QJsonObject &);                     // problems
}
