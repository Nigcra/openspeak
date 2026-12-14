// Drives the real windows against a real server, without showing them or using the
// sound card. Needs server/target/release/openspeak-server, or its path in
// OPENSPEAK_SERVER; skipped otherwise. With OPENSPEAK_SCREENSHOTS=<folder> it also
// saves pictures of what it sees, in OPENSPEAK_LANGUAGE (en, de) and OPENSPEAK_COLORS
// (light, dark).

#include <QApplication>
#include <QCheckBox>
#include <QDir>
#include <QFileInfo>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QSettings>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QStyleHints>
#include <QTcpServer>
#include <QTest>
#include <QTranslator>
#include <QTreeWidget>

#include <cstdio>

#include "app/main_window.hpp"
#include "app/settings_dialog.hpp"

using namespace openspeak;
using namespace openspeak::app;

namespace {

QString serverProgram() {
    const auto configured = qEnvironmentVariable("OPENSPEAK_SERVER");
    return configured.isEmpty() ? QStandardPaths::findExecutable(
                                      QStringLiteral("openspeak-server"),
                                      {QStringLiteral(OPENSPEAK_SOURCE_DIR "/../server/target/release")})
                                : configured;
}

void picture(QWidget& widget, const QString& name) {
    const auto folder = qEnvironmentVariable("OPENSPEAK_SCREENSHOTS");
    if (!folder.isEmpty())
        widget.grab().save(QDir{folder}.filePath(name + QStringLiteral(".png")));
}

struct Window : MainWindow {
    Window() : MainWindow{false} {
        setAttribute(Qt::WA_DontShowOnScreen);
        resize(460, 620);
        show();
    }
    template <typename T>
    T* get(const char* name) {
        auto* found = findChild<T*>(QLatin1StringView{name});
        if (!found)
            qFatal("no widget named %s", name);
        return found;
    }
    void login(int port, const QString& nickname, const QString& password = QStringLiteral("pw")) {
        get<QLineEdit>("host")->setText(QStringLiteral("127.0.0.1:%1").arg(port));
        get<QCheckBox>("encrypted")->setChecked(false);
        get<QLineEdit>("nickname")->setText(nickname);
        get<QLineEdit>("password")->setText(password);
        get<QPushButton>("connect")->click();
    }
    QString error() { return get<QLabel>("error")->text(); }
    /// "Lobby: a, b | Talk: c"
    QString tree() {
        QStringList channels;
        auto* tree = get<QTreeWidget>("tree");
        for (int c = 0; c < tree->topLevelItemCount(); ++c) {
            QStringList users;
            for (int u = 0; u < tree->topLevelItem(c)->childCount(); ++u)
                users << tree->topLevelItem(c)->child(u)->text(0);
            channels << tree->topLevelItem(c)->text(0) + QStringLiteral(": ") + users.join(QStringLiteral(", "));
        }
        return channels.join(QStringLiteral(" | "));
    }
};

}  // namespace

class AppTest : public QObject {
    Q_OBJECT

private:
    QProcess server_;
    int port_ = 0;

    void startServer() {
        server_.setProcessChannelMode(QProcess::MergedChannels);
        server_.start(serverProgram(),
                      {"--listen", QStringLiteral("127.0.0.1:%1").arg(port_), "--media-port", "0",
                       "--password", "pw", "--name", "Testserver <b>", "--channel", "Lobby",
                       "--channel", "Talk"});
        QVERIFY(server_.waitForReadyRead(10000));
        QTRY_VERIFY_WITH_TIMEOUT(server_.readAll().contains("listening") || server_.state() == QProcess::Running, 5000);
        QTest::qWait(300);
    }
    void stopServer() {
        server_.kill();
        server_.waitForFinished();
    }

private Q_SLOTS:
    void initTestCase() {
        QTcpServer probe;
        QVERIFY(probe.listen(QHostAddress::LocalHost));
        port_ = probe.serverPort();
        probe.close();
        startServer();
    }
    void cleanupTestCase() { stopServer(); }
    void init() { QSettings{}.clear(); }

    void addressesBecomeUrls() {
        const auto url = [](const char* host, bool encrypted) {
            return ServerAddress{QString::fromLatin1(host), encrypted, {}}.url();
        };
        QCOMPARE(url("voice.example.org", true), "wss://voice.example.org:9870/ws");
        QCOMPARE(url(" 10.0.0.1:1234 ", false), "ws://10.0.0.1:1234/ws");
        QCOMPARE(url("[::1]:5", false), "ws://[::1]:5/ws");
        for (const char* bad : {"", "a b", "host/path", "user@host", "host:99999", "host?x=1"})
            QCOMPARE(url(bad, true), "");
        QVERIFY((ServerAddress{QStringLiteral("127.0.0.1:1"), true, {}}.isLocal()));
        QVERIFY((!ServerAddress{QStringLiteral("example.org"), true, {}}.isLocal()));
    }

    void settingsSurviveARestart() {
        Settings s = Settings::load();
        QVERIFY(s.server.encrypted);
        s.nickname = QStringLiteral("Jörg");
        s.gate = {TransmitMode::PushToTalk, -30, 300};
        s.processing.noiseSuppression = false;
        s.microphonePercent = 150;
        s.save();
        const auto loaded = Settings::load();
        QCOMPARE(loaded.nickname, s.nickname);
        QCOMPARE(loaded.gate.mode, TransmitMode::PushToTalk);
        QCOMPARE(loaded.gate.thresholdDb, -30.0f);
        QVERIFY(!loaded.processing.noiseSuppression && loaded.processing.echoCancellation);
        QCOMPARE(loaded.microphonePercent, 150);
    }

    void mistakesAreExplained() {
        Window w;
        picture(w, QStringLiteral("1-connect"));
        w.login(port_, QString{});
        QVERIFY(!w.error().isEmpty());
        w.login(port_, QStringLiteral("a"), QStringLiteral("wrong"));
        QCOMPARE(w.connection().state(), Connection::State::Connecting);
        QTRY_COMPARE_WITH_TIMEOUT(w.connection().state(), Connection::State::Offline, 10000);
        QVERIFY(!w.error().isEmpty());
        picture(w, QStringLiteral("2-wrong-password"));
    }

    void peopleMeetInChannels() {
        Window a, b;
        a.login(port_, QStringLiteral("Anna"));
        QTRY_VERIFY_WITH_TIMEOUT(a.connection().voiceReady(), 10000);
        const auto self = a.connection().self();
        QVERIFY(self);
        b.login(port_, QStringLiteral("<i>Ben</i>"));
        QTRY_VERIFY_WITH_TIMEOUT(b.connection().voiceReady(), 10000);
        QTRY_VERIFY(a.tree().contains(QStringLiteral("<i>Ben</i>")));

        b.connection().join(2);
        QTRY_VERIFY(a.tree().endsWith(QStringLiteral("Talk: <i>Ben</i>")));
        b.get<QPushButton>("microphone")->click();
        QTRY_VERIFY(a.connection().server().users.rbegin()->second.muted);
        QVERIFY(b.connection().muted());
        b.get<QPushButton>("sound")->click();
        QVERIFY(b.connection().deafened());
        // Turning the microphone on again implies wanting to hear the others.
        b.get<QPushButton>("microphone")->click();
        QVERIFY(!b.connection().muted() && !b.connection().deafened());
        for (const char* name : {"microphone", "sound"})
            QVERIFY(!b.get<QPushButton>(name)->shortcut().isEmpty());
        b.get<QPushButton>("sound")->click();
        QTRY_VERIFY(a.connection().server().users.rbegin()->second.deafened);
        for (const char* name : {"microphone", "sound"})
            QVERIFY(!b.get<QPushButton>(name)->shortcut().isEmpty());
        picture(a, QStringLiteral("3-server"));
        picture(b, QStringLiteral("4-deafened"));

        b.connection().close();
        QTRY_VERIFY(!a.tree().contains(QStringLiteral("Ben")));
        QVERIFY(a.get<QPlainTextEdit>("log")->toPlainText().contains(QStringLiteral("<i>Ben</i>")));
        QVERIFY(b.error().isEmpty());
    }

    void comesBackAfterAnInterruption() {
        Window w;
        w.login(port_, QStringLiteral("Anna"));
        QTRY_VERIFY_WITH_TIMEOUT(w.connection().voiceReady(), 10000);
        w.connection().join(2);
        w.connection().setMuted(true);
        QTRY_VERIFY(w.tree().contains(QStringLiteral("Talk: Anna")));

        stopServer();
        QTRY_COMPARE_WITH_TIMEOUT(w.connection().state(), Connection::State::Reconnecting, 15000);
        QVERIFY(!w.get<QLabel>("status")->text().isEmpty());
        QTRY_VERIFY(w.get<QLabel>("status")->width() >= w.get<QLabel>("status")->sizeHint().width());
        picture(w, QStringLiteral("5-reconnecting"));
        startServer();
        QTRY_VERIFY_WITH_TIMEOUT(w.connection().voiceReady(), 30000);
        QTRY_VERIFY(w.tree().contains(QStringLiteral("Talk: Anna")));
        QTRY_VERIFY(w.connection().self()->muted);
    }

    void settingsWindow() {
        Audio audio{false};
        Settings settings = Settings::load();
        SettingsDialog dialog{settings, audio};
        dialog.setAttribute(Qt::WA_DontShowOnScreen);
        dialog.show();
        QSignalSpy changed{&dialog, &SettingsDialog::changed};
        picture(dialog, QStringLiteral("6-settings"));
        dialog.findChildren<QCheckBox*>().first()->click();
        QCOMPARE(changed.size(), 1);
        QVERIFY(!changed.first().first().value<Settings>().processing.echoCancellation);
    }
};

int main(int argc, char** argv) {
    QApplication app{argc, argv};
    QApplication::setOrganizationName(QStringLiteral("OpenSpeakTest"));
    QApplication::setApplicationName(QStringLiteral("OpenSpeakTest"));
    if (serverProgram().isEmpty()) {
        std::puts("openspeak-server not found, build it in release mode first");
        return 77;
    }
    QTranslator texts;
    const auto language = qEnvironmentVariable("OPENSPEAK_LANGUAGE", "en");
    if (texts.load(QStringLiteral(":/i18n/openspeak_%1.qm").arg(language)))
        QApplication::installTranslator(&texts);
    if (const auto colors = qEnvironmentVariable("OPENSPEAK_COLORS"); !colors.isEmpty())
        QGuiApplication::styleHints()->setColorScheme(colors == QStringLiteral("dark") ? Qt::ColorScheme::Dark
                                                                                       : Qt::ColorScheme::Light);
    if (const auto folder = qEnvironmentVariable("OPENSPEAK_SCREENSHOTS"); !folder.isEmpty())
        for (const int size : {16, 32, 48, 256})
            QIcon{QStringLiteral(":/icons/openspeak.svg")}.pixmap(QSize{size, size}, 1.0)
                .save(QDir{folder}.filePath(QStringLiteral("icon-%1.png").arg(size)));
    AppTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "app_test.moc"
