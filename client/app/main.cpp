#include <QApplication>
#include <QIcon>
#include <QImageReader>
#include <QLibraryInfo>
#include <QSettings>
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

    openspeak::app::MainWindow window;
    window.show();
    openspeak::app::watchForHangs();
    window.askAboutCrashes(openspeak::app::newCrashReports(openspeak::app::logFolder()));
    const int result = QApplication::exec();
    openspeak::log::info("OpenSpeak ended");
    return result;
}
