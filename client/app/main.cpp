#include <QApplication>
#include <QIcon>
#include <QImageReader>
#include <QLibraryInfo>
#include <QLocalServer>
#include <QLocalSocket>
#include <QSettings>
#include <QTimer>
#include <QTranslator>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

#include "app/log_file.hpp"
#include "app/main_window.hpp"

namespace {

/// Prints the version, and checks that the parts loaded at runtime are there: the
/// installer test runs this. A program without a console has nowhere to print unless its
/// output is redirected or it borrows the console it was started from.
int printVersion() {
#ifdef Q_OS_WIN
    const auto output = GetStdHandle(STD_OUTPUT_HANDLE);
    if ((output == nullptr || output == INVALID_HANDLE_VALUE) && AttachConsole(ATTACH_PARENT_PROCESS)) {
        std::FILE* ignored = nullptr;
        freopen_s(&ignored, "CONOUT$", "w", stdout);
        freopen_s(&ignored, "CONOUT$", "w", stderr);
    }
#endif
    std::printf("OpenSpeak %s\n", OPENSPEAK_VERSION);
    const char* missing = nullptr;
    if (!QImageReader::supportedImageFormats().contains("svg"))
        missing = "the plugin for SVG pictures";
    else if (QIcon{QStringLiteral(":/icons/openspeak.svg")}.pixmap(32).isNull())
        missing = "the plugin for SVG icons";
    if (missing)
        std::fprintf(stderr, "%s is missing\n", missing);
    std::fflush(stdout);
    std::fflush(stderr);
    return missing ? 1 : 0;
}

/// For the test of crash reports: breaks down the way named.
int crashOnPurpose(const char* how) {
    openspeak::log::info(std::string{"crashing on purpose: "} + how);
    if (std::strcmp(how, "abort") == 0)
        std::abort();
    *static_cast<volatile int*>(nullptr) = 1;
    return 0;
}

/// The size of everything in the window, chosen in the settings. Qt takes it only before it starts,
/// and only if nobody set it from outside.
void applyScale() {
    if (qEnvironmentVariableIsSet("QT_SCALE_FACTOR"))
        return;
    const int percent = QSettings{}.value(QStringLiteral("view/scalePercent"), 100).toInt();
    if (percent != 100 && percent >= 50 && percent <= 300)
        qputenv("QT_SCALE_FACTOR", QByteArray::number(percent / 100.0));
}

/// Where a running OpenSpeak takes links that Windows opens in a new one, for this user.
QString linkServerName() {
    return QStringLiteral("OpenSpeak-links-") + qEnvironmentVariable("USERNAME", qEnvironmentVariable("USER"));
}

/// Hands the link to an OpenSpeak that runs already. True if one took it.
bool passToRunning(const QString& link) {
    QLocalSocket socket;
    socket.connectToServer(linkServerName());
    if (!socket.waitForConnected(1000))
        return false;
#ifdef Q_OS_WIN
    // Lets the one that runs come to the front; Windows only allows that to the program in front.
    AllowSetForegroundWindow(ASFW_ANY);
#endif
    socket.write(link.toUtf8() + '\n');
    const bool sent = socket.waitForBytesWritten(2000);
    socket.disconnectFromServer();
    return sent;
}

/// Brings back the window of an OpenSpeak that runs in the notification area only. True if there
/// was one: whoever starts the program then wants that one, not a second.
bool wakeRunning() {
    QLocalSocket socket;
    socket.connectToServer(linkServerName());
    if (!socket.waitForConnected(1000))
        return false;
#ifdef Q_OS_WIN
    AllowSetForegroundWindow(ASFW_ANY);
#endif
    socket.write("show\n");
    return socket.waitForBytesWritten(2000) && socket.waitForReadyRead(2000) && socket.readAll().startsWith("shown");
}

/// Takes links from programs started later, see passToRunning.
void receiveLinks(QLocalServer& server, openspeak::app::MainWindow& window) {
    server.setSocketOptions(QLocalServer::UserAccessOption);
    if (!server.listen(linkServerName())) {
        // Another OpenSpeak of this user takes them already.
        openspeak::log::info("not taking links: " + server.errorString().toStdString());
        return;
    }
    QObject::connect(&server, &QLocalServer::newConnection, &server, [&server, &window] {
        while (auto* socket = server.nextPendingConnection()) {
            QObject::connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
            QObject::connect(socket, &QLocalSocket::readyRead, &window, [socket, &window] {
                if (!socket->canReadLine())
                    return;
                const auto link = QString::fromUtf8(socket->readLine(4096)).trimmed();
                if (link == QStringLiteral("show")) {
                    const bool closed = !window.isVisible();
                    if (closed)
                        window.bringToFront();
                    socket->write(closed ? "shown\n" : "open already\n");
                    return;
                }
                window.openLink(link);
            });
        }
    });
}

}  // namespace

int main(int argc, char** argv) {
    QApplication::setOrganizationName(QStringLiteral("OpenSpeak"));
    QApplication::setApplicationName(QStringLiteral("OpenSpeak"));
    applyScale();
    QApplication app{argc, argv};
    QApplication::setApplicationVersion(QStringLiteral(OPENSPEAK_VERSION));
    QApplication::setWindowIcon(QIcon{QStringLiteral(":/icons/openspeak.svg")});
    if (argc == 2 && std::strcmp(argv[1], "--version") == 0)
        return printVersion();
    // Windows starts "openspeak.exe <link>" for a link like openspeak://voice.example.org. If
    // OpenSpeak runs already, that one joins; before logging, whose file a new start replaces.
    QString link;
    for (const auto& argument : QApplication::arguments().mid(1))
        if (argument.startsWith(QStringLiteral("openspeak:"), Qt::CaseInsensitive))
            link = argument;
    if (!link.isEmpty() ? passToRunning(link) : argc == 1 && wakeRunning())
        return 0;
    openspeak::app::startLogging();
    if (argc == 3 && std::strcmp(argv[1], "--test-crash") == 0)
        return crashOnPurpose(argv[2]);

    QTranslator texts, qtTexts;
    if (texts.load(QLocale{}, QStringLiteral("openspeak"), QStringLiteral("_"), QStringLiteral(":/i18n")))
        QApplication::installTranslator(&texts);
    // Those of Qt itself, for example in the menu of text fields. They lie next to the program.
    if (qtTexts.load(QLocale{}, QStringLiteral("qt"), QStringLiteral("_"),
                     QLibraryInfo::path(QLibraryInfo::TranslationsPath)))
        QApplication::installTranslator(&qtTexts);

    // The window decides: it may be closed while the program goes on, and other windows may
    // still be open when it ends.
    QApplication::setQuitOnLastWindowClosed(false);
    openspeak::app::MainWindow window;
    QObject::connect(&window, &openspeak::app::MainWindow::quitRequested, &app, &QApplication::quit,
                     Qt::QueuedConnection);
    window.show();
    QLocalServer links;
    receiveLinks(links, window);
    if (!link.isEmpty())
        QTimer::singleShot(0, &window, [&window, link] { window.openLink(link); });
    else
        QTimer::singleShot(0, &window, &openspeak::app::MainWindow::connectAtStart);
    openspeak::app::watchForHangs();
    window.askAboutCrashes(openspeak::app::newCrashReports(openspeak::app::logFolder()));
    const int result = QApplication::exec();
    openspeak::log::info("OpenSpeak ended");
    return result;
}
