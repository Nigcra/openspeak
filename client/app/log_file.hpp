#pragma once

#include <QFile>
#include <QString>
#include <QStringList>

#include <mutex>
#include <string_view>

#include "core/log.hpp"

namespace openspeak::app {

/// Where the log files and the reports of crashes lie: %LOCALAPPDATA%\OpenSpeak\logs, or
/// OPENSPEAK_LOG_DIR. Nothing in it leaves the computer unless its user sends it.
QString logFolder();

/// Shows logFolder() in the file manager.
void openLogFolder();

/// openspeak.log in a folder. At `limit` bytes it starts over and keeps the one before as
/// openspeak.1.log. Safe from any thread; every line is written through at once, so that it
/// survives a crash.
class LogFile {
public:
    explicit LogFile(const QString& folder, qint64 limit = 2 * 1024 * 1024);

    void write(log::Level level, std::string_view text);
    QString path() const;

private:
    void open();

    std::mutex mutex_;
    QString folder_;
    qint64 limit_;
    QFile file_;
};

/// Sends what the program logs, and the warnings of Qt and of the network library, into
/// logFolder(). On Windows, also writes a report there when the program crashes. Call once, at
/// the start.
void startLogging();

/// Crash reports in `folder` that earlier calls did not return yet. Keeps the newest five.
QStringList newCrashReports(const QString& folder);

}  // namespace openspeak::app
