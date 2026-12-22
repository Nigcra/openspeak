#include "app/log_file.hpp"

#include <QCoreApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QLibraryInfo>
#include <QSettings>
#include <QStandardPaths>
#include <QSysInfo>
#include <QUrl>

#include <rtc/rtc.hpp>

#include <algorithm>
#include <chrono>
#include <string>
#include <thread>

#ifdef Q_OS_WIN
#include <windows.h>
// After windows.h, which it needs.
#include <dbghelp.h>

#include <atomic>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <iterator>
#endif

namespace openspeak::app {

namespace {

constexpr int kCrashReportsKept = 5;
const auto kCrashPattern = QStringLiteral("crash-*.dmp");
const auto kHangPattern = QStringLiteral("hang-*.dmp");

const char* levelName(log::Level level) {
    switch (level) {
    case log::Level::Info:
        return "INFO ";
    case log::Level::Warning:
        return "WARN ";
    case log::Level::Error:
        return "ERROR";
    }
    return "?    ";
}

// Never destroyed: other threads may still log while the program ends.
LogFile* logFile = nullptr;
QtMessageHandler qtHandler = nullptr;

void fromQt(QtMsgType type, const QMessageLogContext& context, const QString& message) {
    // Debug output is for developers at their debugger.
    if (type != QtDebugMsg) {
        const auto level = type == QtInfoMsg      ? log::Level::Info
                           : type == QtWarningMsg ? log::Level::Warning
                                                  : log::Level::Error;
        log::write(level, ("Qt: " + message).toStdString());
    }
    if (qtHandler)
        qtHandler(type, context, message);
}

#ifdef Q_OS_WIN

wchar_t crashFolder[MAX_PATH];

/// Overwrites the values in a report that do not show where a thread was. False if it is not as
/// expected. No allocations, see writeCrashReport().
bool removeValues(std::uint8_t* report, std::uint64_t size) {
    const auto inside = [size](std::uint64_t at, std::uint64_t length) { return at <= size && length <= size - at; };
    if (!inside(0, sizeof(MINIDUMP_HEADER)))
        return false;
    const auto stream = [&](ULONG type, std::size_t least) -> std::uint8_t* {
        const auto* header = reinterpret_cast<const MINIDUMP_HEADER*>(report);
        if (!inside(header->StreamDirectoryRva, std::uint64_t{header->NumberOfStreams} * sizeof(MINIDUMP_DIRECTORY)))
            return nullptr;
        const auto* entries = reinterpret_cast<const MINIDUMP_DIRECTORY*>(report + header->StreamDirectoryRva);
        for (ULONG i = 0; i < header->NumberOfStreams; ++i)
            if (entries[i].StreamType == type && entries[i].Location.DataSize >= least &&
                inside(entries[i].Location.Rva, entries[i].Location.DataSize))
                return report + entries[i].Location.Rva;
        return nullptr;
    };
    const auto* modules = reinterpret_cast<const MINIDUMP_MODULE_LIST*>(stream(ModuleListStream, 4));
    const auto* threads = reinterpret_cast<const MINIDUMP_THREAD_LIST*>(stream(ThreadListStream, 4));
    const auto* memory = reinterpret_cast<const MINIDUMP_MEMORY_LIST*>(stream(MemoryListStream, 4));
    const auto rva = [report](const void* at) {
        return static_cast<std::uint64_t>(static_cast<const std::uint8_t*>(at) - report);
    };
    if (!modules || !threads || !memory ||
        !inside(rva(modules->Modules), std::uint64_t{modules->NumberOfModules} * sizeof(MINIDUMP_MODULE)) ||
        !inside(rva(threads->Threads), std::uint64_t{threads->NumberOfThreads} * sizeof(MINIDUMP_THREAD)) ||
        !inside(rva(memory->MemoryRanges), std::uint64_t{memory->NumberOfMemoryRanges} * sizeof(MINIDUMP_MEMORY_DESCRIPTOR)))
        return false;
    const auto inModule = [&](std::uint64_t address) {
        for (ULONG i = 0; i < modules->NumberOfModules; ++i)
            if (address - modules->Modules[i].BaseOfImage < modules->Modules[i].SizeOfImage)
                return true;
        return false;
    };
    const auto inStack = [&](std::uint64_t address) {
        for (ULONG i = 0; i < threads->NumberOfThreads; ++i)
            if (address - threads->Threads[i].Stack.StartOfMemoryRange < threads->Threads[i].Stack.Memory.DataSize)
                return true;
        return false;
    };
    const auto clean = [&](const MINIDUMP_MEMORY_DESCRIPTOR& range) {
        if (inModule(range.StartOfMemoryRange))
            return true;  // A piece of the program itself.
        if (!inside(range.Memory.Rva, range.Memory.DataSize))
            return false;
        // Addresses lie at multiples of 8; what is before and after goes as well.
        const ULONG before = std::min<ULONG>(static_cast<ULONG>((8 - range.StartOfMemoryRange % 8) % 8), range.Memory.DataSize);
        auto* at = report + range.Memory.Rva;
        std::memset(at, 0, before);
        ULONG offset = before;
        for (; range.Memory.DataSize - offset >= 8; offset += 8) {
            std::uint64_t value = 0;
            std::memcpy(&value, at + offset, 8);
            if (!inModule(value) && !inStack(value))
                std::memset(at + offset, 0, 8);
        }
        std::memset(at + offset, 0, range.Memory.DataSize - offset);
        return true;
    };
    // Of the registers, those that code moves data with. The others are needed.
    const auto cleanRegisters = [&](const MINIDUMP_LOCATION_DESCRIPTOR& context) {
        if (!inside(context.Rva, context.DataSize))
            return false;
#ifdef _M_X64
        constexpr ULONG from = offsetof(CONTEXT, FltSave), to = offsetof(CONTEXT, DebugControl);
        if (context.DataSize < to)
            return false;
        std::memset(report + context.Rva + from, 0, to - from);
        // More of them may follow after the usual ones.
        if (context.DataSize > sizeof(CONTEXT))
            std::memset(report + context.Rva + sizeof(CONTEXT), 0, context.DataSize - sizeof(CONTEXT));
#endif
        return true;
    };
    for (ULONG i = 0; i < memory->NumberOfMemoryRanges; ++i)
        if (!clean(memory->MemoryRanges[i]))
            return false;
    for (ULONG i = 0; i < threads->NumberOfThreads; ++i)
        if (!clean(threads->Threads[i].Stack) || !cleanRegisters(threads->Threads[i].ThreadContext))
            return false;
    if (const auto* exception = reinterpret_cast<const MINIDUMP_EXCEPTION_STREAM*>(
            stream(ExceptionStream, sizeof(MINIDUMP_EXCEPTION_STREAM))))
        return cleanRegisters(exception->ThreadContext);
    return true;
}

/// Writes where each thread is to `path`. People give reports to others, so nothing else is in them,
/// such as the secret of the profile, passwords or messages: the stacks would hold all of that.
/// (MiniDumpFilterMemory leaves the stack of the thread that crashed as it is.)
bool writeReport(const wchar_t* path, MINIDUMP_EXCEPTION_INFORMATION* exception) {
    // Only once nothing private is in it any more, it gets its name.
    wchar_t unfinished[MAX_PATH + 48];
    if (std::swprintf(unfinished, std::size(unfinished), L"%ls.tmp", path) < 0)
        return false;
    const HANDLE file = CreateFileW(unfinished, GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return false;
    LARGE_INTEGER size{};
    bool clean = false;
    if (MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), file,
                          static_cast<MINIDUMP_TYPE>(MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules),
                          exception, nullptr, nullptr) &&
        GetFileSizeEx(file, &size)) {
        if (const HANDLE mapping = CreateFileMappingW(file, nullptr, PAGE_READWRITE, 0, 0, nullptr)) {
            if (void* view = MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, 0)) {
                clean = removeValues(static_cast<std::uint8_t*>(view), static_cast<std::uint64_t>(size.QuadPart));
                UnmapViewOfFile(view);
            }
            CloseHandle(mapping);
        }
    }
    CloseHandle(file);
    if (clean && MoveFileExW(unfinished, path, MOVEFILE_REPLACE_EXISTING))
        return true;
    DeleteFileW(unfinished);
    return false;
}

/// Runs while the program is breaking down: no allocations, no locks it may already hold.
[[noreturn]] void writeCrashReport(EXCEPTION_POINTERS* exception, UINT exitCode) {
    static std::atomic_flag busy;
    if (!busy.test_and_set()) {
        SYSTEMTIME now;
        GetLocalTime(&now);
        wchar_t path[MAX_PATH + 32];
        std::swprintf(path, std::size(path), L"%ls\\crash-%04u%02u%02u-%02u%02u%02u.dmp", crashFolder,
                      now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond);
        MINIDUMP_EXCEPTION_INFORMATION information{GetCurrentThreadId(), exception, FALSE};
        writeReport(path, exception ? &information : nullptr);
    }
    // Ends here instead of in Windows' own error reporting, which would only ask to close.
    TerminateProcess(GetCurrentProcess(), exitCode);
    std::abort();
}

LONG WINAPI onException(EXCEPTION_POINTERS* exception) {
    writeCrashReport(exception, exception->ExceptionRecord->ExceptionCode);
}

void onAbort(int) { writeCrashReport(nullptr, 3); }
void onPureCall() { writeCrashReport(nullptr, 3); }
void onInvalidParameter(const wchar_t*, const wchar_t*, const wchar_t*, unsigned, std::uintptr_t) {
    writeCrashReport(nullptr, 3);
}

void catchCrashes(const QString& folder) {
    const auto path = QDir::toNativeSeparators(folder).toStdWString();
    if (path.size() >= std::size(crashFolder))
        return;
    std::wcsncpy(crashFolder, path.c_str(), std::size(crashFolder) - 1);
    SetUnhandledExceptionFilter(onException);
    std::signal(SIGABRT, onAbort);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    _set_purecall_handler(onPureCall);
    _set_invalid_parameter_handler(onInvalidParameter);
}

#endif

}  // namespace

QString logFolder() {
    const auto chosen = qEnvironmentVariable("OPENSPEAK_LOG_DIR");
    if (!chosen.isEmpty())
        return chosen;
    // On Windows this is %LOCALAPPDATA%.
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) +
           QStringLiteral("/OpenSpeak/logs");
}

void openLogFolder() {
    const auto folder = logFolder();
    QDir{}.mkpath(folder);
    QDesktopServices::openUrl(QUrl::fromLocalFile(folder));
}

LogFile::LogFile(const QString& folder, qint64 limit) : folder_{folder}, limit_{limit} {
    QDir{}.mkpath(folder_);
    open();
}

QString LogFile::path() const { return QDir{folder_}.filePath(QStringLiteral("openspeak.log")); }

void LogFile::open() {
    file_.close();
    next_ = limit_;
    if (const auto size = QFileInfo{path()}.size(); size >= limit_) {
        const auto old = QDir{folder_}.filePath(QStringLiteral("openspeak.1.log"));
#ifdef Q_OS_WIN
        // In one step, and without copying: it fails while another OpenSpeak writes to it.
        const bool moved = MoveFileExW(QDir::toNativeSeparators(path()).toStdWString().c_str(),
                                       QDir::toNativeSeparators(old).toStdWString().c_str(), MOVEFILE_REPLACE_EXISTING);
#else
        QFile::remove(old);
        const bool moved = QFile::rename(path(), old);
#endif
        // Not again with every line.
        if (!moved)
            next_ = size + limit_;
    }
    file_.setFileName(path());
    // Unbuffered, so that every line reaches the disk before a crash can take it along.
    // Without the file, lines are dropped; the program works on.
    (void)file_.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text | QIODevice::Unbuffered);
}

void LogFile::write(log::Level level, std::string_view text) {
    std::string line = QDateTime::currentDateTime()
                           .toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz"))
                           .toStdString();
    line += ' ';
    line += levelName(level);
    line += ' ';
    // One line per entry, whatever the text holds.
    for (const char c : text)
        line += c == '\n' || c == '\r' ? ' ' : c;
    line += '\n';

    const std::lock_guard lock{mutex_};
    if (!file_.isOpen())
        return;
    file_.write(line.data(), static_cast<qint64>(line.size()));
    if (file_.size() >= next_)
        open();
}

void startLogging() {
    const auto folder = logFolder();
    logFile = new LogFile{folder};
    log::setSink([file = logFile](log::Level level, std::string_view text) { file->write(level, text); });
    qtHandler = qInstallMessageHandler(fromQt);
    rtc::InitLogger(rtc::LogLevel::Warning, [](rtc::LogLevel level, const std::string& message) {
        log::write(level <= rtc::LogLevel::Error ? log::Level::Error : log::Level::Warning,
                   "network: " + message);
    });
#ifdef Q_OS_WIN
    catchCrashes(folder);
#endif
    log::info(QStringLiteral("OpenSpeak %1 started on %2 (%3), Qt %4")
                  .arg(QStringLiteral(OPENSPEAK_VERSION), QSysInfo::prettyProductName(),
                       QSysInfo::kernelVersion(), QString::fromLatin1(qVersion()))
                  .toStdString());
}

void removeUnfilteredReports(const QString& folder) {
    QSettings settings;
    const auto key = QStringLiteral("crashes/filtered");
    if (settings.value(key, false).toBool())
        return;
    for (const auto& report : QDir{folder}.entryInfoList({kCrashPattern, kHangPattern}, QDir::Files))
        QFile::remove(report.filePath());
    settings.setValue(key, true);
}

QStringList newCrashReports(const QString& folder) {
    // Left behind by a report that broke down itself, so what is private may still be in it.
    for (const auto& unfinished : QDir{folder}.entryInfoList({QStringLiteral("*.dmp.tmp")}, QDir::Files))
        QFile::remove(unfinished.filePath());
    QFileInfoList reports;
    for (const auto& pattern : {kCrashPattern, kHangPattern}) {
        auto some = QDir{folder}.entryInfoList({pattern}, QDir::Files, QDir::Time);
        while (some.size() > kCrashReportsKept)
            QFile::remove(some.takeLast().filePath());
        reports += some;
    }

    QSettings settings;
    const auto key = QStringLiteral("crashes/seen");
    const auto seen = settings.value(key, qint64{0}).toLongLong();
    QStringList fresh;
    qint64 newest = seen;
    for (const auto& report : reports) {
        const auto time = report.lastModified().toMSecsSinceEpoch();
        if (time > seen)
            fresh << report.filePath();
        newest = std::max(newest, time);
    }
    settings.setValue(key, newest);
    return fresh;
}

void watchForHangs(int seconds) {
#ifdef Q_OS_WIN
    using Clock = std::chrono::steady_clock;
    static std::atomic<bool> asked{false};
    const auto folder = QDir::toNativeSeparators(logFolder()).toStdWString();
    // Lives as long as the program; it only looks and writes.
    std::thread{[folder, seconds] {
        bool reported = false;
        auto since = Clock::now();  // When the question that is waiting was asked.
        for (;;) {
            const auto before = Clock::now();
            std::this_thread::sleep_for(std::chrono::seconds{1});
            const auto now = Clock::now();
            // Asks the window to answer, but not again while a question is still waiting.
            const bool waiting = asked.exchange(true);
            if (!waiting)
                QMetaObject::invokeMethod(qApp, [] { asked = false; }, Qt::QueuedConnection);
            // The computer slept, or was too busy even for this thread: the window could not
            // answer either, and gets its time from now on.
            if (!waiting || now - before > std::chrono::seconds{3})
                since = now;
            if ((!waiting || !reported) && now - since < std::chrono::seconds{seconds}) {
                if (reported)
                    log::warning("the window answers again");
                reported = false;
                continue;
            }
            if (reported)
                continue;
            reported = true;
            SYSTEMTIME time;
            GetLocalTime(&time);
            wchar_t name[64];
            std::swprintf(name, std::size(name), L"\\hang-%04u%02u%02u-%02u%02u%02u.dmp", time.wYear, time.wMonth,
                          time.wDay, time.wHour, time.wMinute, time.wSecond);
            const auto path = folder + name;
            const bool written = writeReport(path.c_str(), nullptr);
            log::error("the window has not answered for " + std::to_string(seconds) +
                       (written ? " seconds; wrote a report of all threads: "
                                : " seconds; could not write a report of all threads: ") +
                       QString::fromStdWString(path).toStdString());
        }
    }}.detach();
#else
    (void)seconds;
#endif
}

}  // namespace openspeak::app
