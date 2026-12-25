#include "window.h"
#include "../config/config.h"
#include "../ui/relief.h"
#include <QApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QKeyEvent>
#include <QLabel>
#include <QMenuBar>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QScrollBar>
#include <QStatusBar>
#include <QTextEdit>
#include <QVBoxLayout>
using namespace aios;

ChatWindow::ChatWindow() : adapter_(new ChatAdapter({}, this)) {
    setObjectName("chat");
    auto *middle = new QWidget; auto *all = new QVBoxLayout(middle);
    all->setContentsMargins(6, 4, 6, 4);
    transcript_ = new QTextEdit; transcript_->setReadOnly(true); transcript_->setAcceptRichText(false); transcript_->setObjectName("transcript"); transcript_->setAccessibleName("Conversation");
    input_ = new QPlainTextEdit; input_->setObjectName("input"); input_->setAccessibleName("Message"); input_->setTabChangesFocus(true); input_->setFixedHeight(64);
    input_->installEventFilter(this);
    send_ = new QPushButton("&Send"); stop_ = new QPushButton("S&top"); auto *clearButton = new QPushButton("C&lear");
    send_->setObjectName("send"); stop_->setObjectName("stop"); clearButton->setObjectName("clear");
    auto *row = new QHBoxLayout; row->addWidget(send_); row->addWidget(stop_); row->addStretch(1); row->addWidget(clearButton);
    all->addWidget(transcript_, 1); all->addWidget(input_); all->addLayout(row);
    setCentralWidget(middle);
    status_ = new QLabel; status_->setObjectName("status"); place_ = new QLabel; place_->setObjectName("place");
    status_->setTextFormat(Qt::PlainText); place_->setTextFormat(Qt::PlainText);     // it may be a service that speaks
    statusBar()->setSizeGripEnabled(false); statusBar()->addWidget(status_, 1); statusBar()->addPermanentWidget(place_);
    connect(send_, &QPushButton::clicked, this, &ChatWindow::send);
    connect(stop_, &QPushButton::clicked, adapter_, &ChatAdapter::stop);
    connect(clearButton, &QPushButton::clicked, this, &ChatWindow::clear);

    auto *chat = menuBar()->addMenu("&Chat");
    keyed_ << chat->addAction("&Stop answer", adapter_, &ChatAdapter::stop);
    keyed_ << chat->addAction("&Clear conversation", this, &ChatWindow::clear);
    chat->addSeparator(); chat->addAction("Cl&ose", this, &QWidget::close);
    auto *edit = menuBar()->addMenu("&Edit");
    edit->addAction("&Copy", this, [this] { if (transcript_->textCursor().hasSelection()) transcript_->copy(); else input_->copy(); });
    edit->addAction("&Paste", input_, &QPlainTextEdit::paste);
    edit->addAction("Select &all of the conversation", transcript_, &QTextEdit::selectAll);
    auto *service = menuBar()->addMenu("&Service");
    service->addAction("&Test connection", adapter_, [this] { status("Connecting..."); adapter_->test(); });
    keyed_ << service->addAction("C&onfigure...", this, [this] { if (!QProcess::startDetached("aios-settings", {"--page", "chat"})) status("The settings are not installed"); });
    service->addAction("&Read configuration again", this, &ChatWindow::read);

    connect(adapter_, &ChatAdapter::piece, this, [this](const QString &t) {
        if (messages_.isEmpty() || messages_.last().mine) { messages_ << ChatMessage{false, {}}; write(at(config_, "labels.service").toString() + ": ", true); }
        messages_.last().text += t; write(t); status("Answering...");
    });
    connect(adapter_, &ChatAdapter::progress, this, [this](const QString &what) { status(what); });
    connect(adapter_, &ChatAdapter::finished, this, [this] { over({}); keep(); status("Ready"); });
    connect(adapter_, &ChatAdapter::stopped, this, [this] { over("[stopped]"); status("Stopped"); });
    connect(adapter_, &ChatAdapter::failed, this, [this](const QString &why) { over("[" + why + "]"); status("Failed: " + why); });
    connect(adapter_, &ChatAdapter::tested, this, [this](bool ok, const QString &what) { status((ok ? "Connected: " : "Not connected: ") + what); });
    // A blinking caret wakes this program and the X server for as long as it is there.
    blink_ = QApplication::cursorFlashTime();
    rest_.setSingleShot(true); rest_.setInterval(10000);
    connect(&rest_, &QTimer::timeout, this, [] { QApplication::setCursorFlashTime(0); });
    rest_.start();
    read();
    resize(at(config_, "window.width").toInt(), at(config_, "window.height").toInt());
    input_->setFocus();
}
void ChatWindow::read() {
    const auto l = Config::load("chat");
    config_ = l.value;
    adapter_->configure(config_);
    setWindowTitle(at(config_, "labels.title").toString());
    const char *const keys[] = {"shortcuts.stop", "shortcuts.clear", "shortcuts.configure"};
    for (qsizetype i = 0; i < keyed_.size(); i++) keyed_[i]->setShortcut(QKeySequence::fromString(at(config_, keys[i]).toString()));
    input_->setPlaceholderText(at(config_, "input.send_with").toString() + " sends, Shift+Return starts a new line");
    if (l.problems.isEmpty()) Config::markGood("chat");
    place_->setText(adapter_->configured() ? adapter_->place() : "no service");
    if (!l.problems.isEmpty()) status("Configuration: " + l.problems.first());
    else status(adapter_->problem().isEmpty() ? "Ready" : adapter_->problem());
    busy(false);
}
void ChatWindow::status(const QString &s) { status_->setText(s); status_->setToolTip("<qt>" + s.toHtmlEscaped() + "</qt>"); }
void ChatWindow::busy(bool b) { send_->setEnabled(!b); stop_->setEnabled(b); keyed_[0]->setEnabled(b); }
void ChatWindow::write(const QString &text, bool label) {
    // Always as plain text: what a service sends is never interpreted.
    QScrollBar *bar = transcript_->verticalScrollBar();
    const bool follow = bar->value() >= bar->maximum() - 4;
    QTextCursor c(transcript_->document());
    c.movePosition(QTextCursor::End);
    QTextCharFormat f; f.setFont(Theme::current().font(label)); f.setForeground(Theme::current().text);
    c.insertText(text, f);
    if (follow) bar->setValue(bar->maximum());
}
void ChatWindow::send() {
    const QString text = input_->toPlainText().trimmed();
    if (text.isEmpty() || adapter_->busy()) return;
    if (!adapter_->problem().isEmpty()) { status(adapter_->problem()); return; }     // the text stays
    const int most = at(config_, "input.max_characters").toInt();
    if (text.size() > most) { status(QString("Longer than %1 characters").arg(most)); return; }
    input_->clear();
    messages_ << ChatMessage{true, text};
    while (messages_.size() > at(config_, "transcript.max_messages").toInt()) messages_.removeFirst();
    write(at(config_, "labels.you").toString() + ": ", true); write(text + "\n");
    status("Waiting for the service..."); busy(true);
    adapter_->send(messages_);
}
void ChatWindow::over(const QString &note) {
    if (!note.isEmpty()) write((messages_.isEmpty() || messages_.last().mine ? "" : " ") + note);
    write("\n");
    busy(false);
}
void ChatWindow::clear() { adapter_->stop(); messages_.clear(); transcript_->clear(); file_.clear(); if (adapter_->problem().isEmpty()) status("Ready"); input_->setFocus(); }
void ChatWindow::keep() {
    if (!at(config_, "transcript.save").toBool() || Config::factory()) return;
    QString d = at(config_, "transcript.directory").toString();
    if (d.isEmpty()) d = QDir::homePath() + "/Documents/Chat";
    if (file_.isEmpty()) file_ = d + "/" + QDateTime::currentDateTime().toString("yyyy-MM-dd HH-mm-ss") + ".txt";
    QString text, error;
    for (const auto &m : messages_) text += at(config_, m.mine ? "labels.you" : "labels.service").toString() + ": " + m.text + "\n\n";
    if (!writeAtomically(file_, text.toUtf8(), &error)) status("Not saved: " + error);
    else QFile::setPermissions(file_, QFile::ReadOwner | QFile::WriteOwner);
}
bool ChatWindow::eventFilter(QObject *o, QEvent *e) {
    if (o == input_ && (e->type() == QEvent::KeyPress || e->type() == QEvent::FocusIn)) {
        if (QApplication::cursorFlashTime() != blink_) QApplication::setCursorFlashTime(blink_);
        rest_.start();
    }
    if (o == input_ && e->type() == QEvent::KeyPress) {
        const auto *k = static_cast<QKeyEvent *>(e);
        if (k->key() == Qt::Key_Return || k->key() == Qt::Key_Enter) {
            const bool control = at(config_, "input.send_with") == "Ctrl+Return";
            if (!(k->modifiers() & Qt::ShiftModifier) && bool(k->modifiers() & Qt::ControlModifier) == control) { send(); return true; }
        }
    }
    return QMainWindow::eventFilter(o, e);
}
