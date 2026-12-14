#include <QApplication>
#include <QIcon>
#include <QLibraryInfo>
#include <QTranslator>

#include "app/main_window.hpp"

int main(int argc, char** argv) {
    QApplication app{argc, argv};
    QApplication::setOrganizationName(QStringLiteral("OpenSpeak"));
    QApplication::setApplicationName(QStringLiteral("OpenSpeak"));
    QApplication::setWindowIcon(QIcon{QStringLiteral(":/icons/openspeak.svg")});

    QTranslator texts;
    if (texts.load(QLocale{}, QStringLiteral("openspeak"), QStringLiteral("_"), QStringLiteral(":/i18n")))
        QApplication::installTranslator(&texts);

    openspeak::app::MainWindow window;
    window.show();
    return QApplication::exec();
}
