// Tells the session keeper (docs/sessions.md) which windows there are and what this person
// does with them: which one has the keyboard, and that keys or the pointer are in use, but
// not which. Without a keeper it only looks now and then whether there is one.
#pragma once
#include <QHash>
#include <QObject>
#include <QTimer>
class Reporter : public QObject {
    Q_OBJECT
public:
    Reporter();
private:
    struct Known { QString title; bool refused = false; };
    void go();                               // says the next thing that the keeper does not know yet
    QString next();
    QHash<quint32, Known> known_;
    quint32 front_ = 0, saying_ = 0;
    bool talking_ = false, there_ = false, used_ = false, frontKnown_ = false;
    QTimer again_, input_;
};
