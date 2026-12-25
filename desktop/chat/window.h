#pragma once
#include "adapter.h"
#include <QMainWindow>
class QLabel;
class QPlainTextEdit;
class QPushButton;
class QTextEdit;
class ChatWindow : public QMainWindow {
    Q_OBJECT
public:
    ChatWindow();
protected:
    bool eventFilter(QObject *, QEvent *) override;
private:
    void read();                             // the configuration
    void send();
    void clear();
    void write(const QString &text, bool label = false);
    void status(const QString &);
    void busy(bool);
    void over(const QString &note);
    void keep();
    QJsonObject config_;
    ChatAdapter *adapter_;
    QTextEdit *transcript_;
    QPlainTextEdit *input_;
    QPushButton *send_, *stop_;
    QLabel *status_, *place_;
    QList<ChatMessage> messages_;
    QList<QAction *> keyed_;
    QString file_;
    QTimer rest_;                            // from the last key to a caret that stands still
    int blink_;
};
