// Counted checks; the last line of a suite is what receipts quote.
#pragma once
#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QEventLoop>
#include <QTextStream>
inline int checks = 0, failures = 0;
#define CHECK(...) check(bool(__VA_ARGS__), #__VA_ARGS__, __FILE__, __LINE__)
inline bool check(bool ok, const char *what, const char *file, int line) {
    checks++;
    if (!ok && ++failures <= 40) QTextStream(stderr) << file << ':' << line << ": " << what << '\n';
    return ok;
}
template <class F> bool within(int ms, F done) {
    QDeadlineTimer t(ms);
    while (!done()) { if (t.hasExpired()) return false; QCoreApplication::processEvents(QEventLoop::AllEvents | QEventLoop::WaitForMoreEvents, 10); QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete); }
    return true;
}
inline int report(const char *suite) {
    QTextStream(stdout) << "SUITE=" << suite << " ASSERTIONS=" << checks << " RESULT=" << (failures ? "FAIL" : "PASS") << '\n';
    return failures ? 1 : 0;
}
