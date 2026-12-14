// Drives the real windows against a real server, without showing them or using the
// sound card. Needs server/target/release/openspeak-server, or its path in
// OPENSPEAK_SERVER; skipped otherwise. The test of accounts also needs a PostgreSQL in
// OPENSPEAK_TEST_DATABASE_URL, see scripts/postgres.ps1, and its psql. With OPENSPEAK_SCREENSHOTS=<folder> it also
// saves pictures of what it sees, in OPENSPEAK_LANGUAGE (en, de) and OPENSPEAK_COLORS
// (light, dark).

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QTabWidget>
#include <QTextBrowser>
#include <QProcess>
#include <QPushButton>
#include <QSettings>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QStyleHints>
#include <QTcpServer>
#include <QTest>
#include <QTimer>
#include <QTranslator>
#include <QTreeWidget>
#include <QUuid>

#include <cstdio>

#include "app/main_window.hpp"
#include "app/chat.hpp"
#include "app/server_page.hpp"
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
    void login(int port, const QString& nickname, const QString& password = QStringLiteral("pw"),
               bool account = false) {
        get<QCheckBox>("account")->setChecked(account);
        get<QLineEdit>("host")->setText(QStringLiteral("127.0.0.1:%1").arg(port));
        get<QCheckBox>("encrypted")->setChecked(false);
        get<QLineEdit>("nickname")->setText(nickname);
        get<QLineEdit>("password")->setText(password);
        get<QPushButton>("connect")->click();
    }
    QString error() { return get<QLabel>("error")->text(); }
    QTreeWidgetItem* item(const QString& text) {
        const auto found = get<QTreeWidget>("tree")->findItems(text, Qt::MatchExactly | Qt::MatchRecursive);
        return found.isEmpty() ? nullptr : found.first();
    }
    /// What the context menu of an entry offers.
    QStringList menu(const QString& text) {
        QMenu menu;
        findChild<ServerPage*>()->fillMenu(menu, item(text));
        QStringList entries;
        for (const auto* action : menu.actions())
            if (action->isEnabled() && !action->text().isEmpty())
                entries << action->text();
        return entries;
    }
    /// Chooses an entry of the context menu and fills in the window it opens.
    template <typename Fill>
    void choose(const QString& text, const QString& entry, const char* shot, Fill fill) {
        QMenu menu;
        findChild<ServerPage*>()->fillMenu(menu, item(text));
        QTimer::singleShot(0, this, [&] {
            auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if (!dialog)
                qFatal("no window opened");
            fill(*dialog);
            QTest::qWait(50);
            picture(*dialog, QLatin1StringView{shot});
            for (auto* button : dialog->findChild<QDialogButtonBox*>()->buttons())
                if (dialog->findChild<QDialogButtonBox*>()->buttonRole(button) == QDialogButtonBox::AcceptRole)
                    button->click();
        });
        for (auto* action : menu.actions())
            if (action->text() == entry)
                return action->trigger();
        qFatal("no menu entry %s", qPrintable(entry));
    }
    /// "Lobby: a, b | Talk: c | Talk/Inner: "
    QString tree() {
        QStringList channels;
        const auto add = [&](const auto& self, const QTreeWidgetItem* parent, const QString& path) -> void {
            for (int c = 0; c < parent->childCount(); ++c) {
                const auto* channel = parent->child(c);
                if (channel->type() != QTreeWidgetItem::UserType)
                    continue;
                QStringList users;
                for (int u = 0; u < channel->childCount(); ++u)
                    if (channel->child(u)->type() != QTreeWidgetItem::UserType)
                        users << channel->child(u)->text(0);
                channels << path + channel->text(0) + QStringLiteral(": ") + users.join(QStringLiteral(", "));
                self(self, channel, path + channel->text(0) + QStringLiteral("/"));
            }
        };
        add(add, get<QTreeWidget>("tree")->invisibleRootItem(), {});
        return channels.join(QStringLiteral(" | "));
    }
};

}  // namespace

class AppTest : public QObject {
    Q_OBJECT

private:
    QProcess server_;
    int port_ = 0;

    void startServer(const QString& database = {}) {
        auto environment = QProcessEnvironment::systemEnvironment();
        if (!database.isEmpty())
            environment.insert(QStringLiteral("OPENSPEAK_DATABASE_URL"), database);
        server_.setProcessEnvironment(environment);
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
        QVERIFY(a.get<QTextBrowser>("log")->toPlainText().contains(QStringLiteral("<i>Ben</i>")));
        QVERIFY(b.error().isEmpty());
    }

    void peopleWriteToEachOther() {
        Window a, b;
        a.login(port_, QStringLiteral("Anna"));
        QTRY_VERIFY_WITH_TIMEOUT(a.connection().voiceReady(), 10000);
        b.login(port_, QStringLiteral("B&n"));
        QTRY_VERIFY_WITH_TIMEOUT(b.connection().voiceReady(), 10000);
        QTRY_VERIFY(a.item(QStringLiteral("B&n")));

        const auto write = [](QLineEdit* input, const QString& text) {
            QVERIFY(input && input->isEnabled());
            input->setText(text);
            QTest::keyClick(input, Qt::Key_Return);
            QVERIFY(input->text().isEmpty());
        };
        const auto text = [](Window& w) { return w.get<QTextBrowser>("log")->toPlainText(); };
        write(a.get<QLineEdit>("message"),
              QStringLiteral("<b>hi</b>  see https://example.org/?a=1&b=2, \U0001F469\u200D\U0001F467"));
        for (auto* w : {&a, &b})
            QTRY_VERIFY2(text(*w).contains(QStringLiteral(
                             "Anna: <b>hi</b>  see https://example.org/?a=1&b=2, \U0001F469\u200D\U0001F467")),
                         qPrintable(text(*w)));
        const auto html = b.get<QTextBrowser>("log")->toHtml();
        QVERIFY(html.contains(QStringLiteral("href=\"https://example.org/?a=1&amp;b=2\"")));
        // Script and file addresses stay text.
        write(a.get<QLineEdit>("message"), QStringLiteral("javascript:x file:///c:/x"));
        QTRY_VERIFY(text(b).contains(QStringLiteral("file:///")));
        QCOMPARE(b.get<QTextBrowser>("log")->toHtml().count(QStringLiteral("href=")), 1);

        // A private message opens a tab, without taking away the one in use.
        auto* aTabs = a.get<QTabWidget>("conversations");
        auto* bTabs = b.get<QTabWidget>("conversations");
        a.get<QLineEdit>("message")->setText(QStringLiteral("half written"));
        for (const auto& [id, user] : a.connection().server().users)
            if (user.nickname == "B&n")
                a.findChild<Chat*>()->openConversation(user);
        QCOMPARE(aTabs->currentIndex(), 1);
        write(aTabs->currentWidget()->findChild<QLineEdit*>(), QStringLiteral("psst"));
        QTRY_COMPARE(bTabs->count(), 2);
        QCOMPARE(bTabs->currentIndex(), 0);
        QCOMPARE(bTabs->tabText(1), QStringLiteral("● Anna"));
        bTabs->setCurrentIndex(1);
        QCOMPARE(bTabs->tabText(1), QStringLiteral("Anna"));
        write(bTabs->currentWidget()->findChild<QLineEdit*>(), QStringLiteral("what is it?"));
        auto* aView = aTabs->widget(1)->findChild<QTextBrowser*>();
        QTRY_VERIFY(aView->toPlainText().contains(QStringLiteral("B&n: what is it?")));
        QVERIFY(aView->toPlainText().contains(QStringLiteral("Anna: psst")));
        QVERIFY(!text(b).contains(QStringLiteral("psst")));
        QCOMPARE(a.get<QLineEdit>("message")->text(), QStringLiteral("half written"));
        QCOMPARE(aTabs->tabText(1), QStringLiteral("B&&n"));
        picture(a, QStringLiteral("11-private"));
        aTabs->setCurrentIndex(0);
        picture(a, QStringLiteral("12-chat"));

        // Somebody who is gone cannot be written to, nor can a guest who takes the name.
        b.connection().close();
        auto* input = aTabs->widget(1)->findChild<QLineEdit*>();
        QTRY_VERIFY(!input->isEnabled());
        Window c;
        c.login(port_, QStringLiteral("B&n"));
        QTRY_VERIFY(a.item(QStringLiteral("B&n")));
        QVERIFY(!input->isEnabled());
        Q_EMIT aTabs->tabCloseRequested(1);
        Q_EMIT aTabs->tabCloseRequested(0);
        QCOMPARE(aTabs->count(), 1);
    }

    void peopleWhisper() {
        Window a, b, c;
        a.login(port_, QStringLiteral("Anna"));
        b.login(port_, QStringLiteral("Ben"));
        c.login(port_, QStringLiteral("Carl"));
        for (auto* w : {&a, &b, &c})
            QTRY_VERIFY_WITH_TIMEOUT(w->connection().voiceReady(), 10000);
        b.connection().join(2);
        QTRY_VERIFY(a.tree().contains(QStringLiteral("Talk: Ben")));
        a.audio().engine().setGate({.mode = TransmitMode::Continuous});
        a.audio().engine().setProcessing({false, false, false});
        // Sound for the microphone. Returns the loudest thing each of the others has heard.
        const auto speak = [&a](std::initializer_list<Window*> listeners, int blocks) {
            QList<bool> heard(static_cast<qsizetype>(listeners.size()), false);
            std::vector<float> block(kSampleRate / 100);
            for (int i = 0; i < blocks; ++i) {
                for (std::size_t s = 0; s < block.size(); ++s)
                    block[s] = s / 50 % 2 == 0 ? 0.3f : -0.3f;
                a.audio().engine().capture(block);
                qsizetype n = 0;
                for (auto* w : listeners) {
                    w->audio().engine().render(block);
                    heard[n] = heard[n] || levelDb(block) > -40;
                    ++n;
                }
                QTest::qWait(10);
            }
            return heard;
        };
        QCOMPARE(speak({&b, &c}, 40), QList<bool>({false, true}));

        auto* bar = a.get<QLabel>("whisperText")->parentWidget();
        auto* button = a.get<QPushButton>("whisper");
        QVERIFY(bar->isHidden());
        const auto toggle = [&a](const QString& item, const char* entry) {
            QMenu menu;
            a.findChild<ServerPage*>()->fillMenu(menu, a.item(item));
            for (auto* action : menu.actions())
                if (action->text() == QCoreApplication::translate("openspeak::app::ServerPage", entry))
                    return action->trigger();
            qFatal("no menu entry %s", entry);
        };
        toggle(QStringLiteral("Ben"), "Whisper to this person");
        QVERIFY(!bar->isHidden());
        QVERIFY(a.get<QLabel>("whisperText")->text().contains(QStringLiteral("Ben")));
        picture(a, QStringLiteral("17-whisper-chosen"));
        QTest::mousePress(button, Qt::LeftButton);
        QVERIFY(a.audio().whisperHeld());
        speak({&b, &c}, 20);  // The channel still hears the end of what was said before.
        QCOMPARE(speak({&b, &c}, 40), QList<bool>({true, false}));
        QVERIFY(b.get<QLabel>("hint")->text().contains(QStringLiteral("Anna")));
        QVERIFY(!c.get<QLabel>("hint")->text().contains(QStringLiteral("Anna")));
        picture(a, QStringLiteral("18-whispering"));
        picture(b, QStringLiteral("19-whispered-to"));

        // Whoever leaves does not make us fall back to the channel.
        b.connection().close();
        QTRY_VERIFY(a.connection().whisperUsers().empty());
        QVERIFY(!bar->isHidden());
        QCOMPARE(speak({&c}, 40), QList<bool>({false}));
        picture(a, QStringLiteral("20-whisper-nobody"));
        QTest::mouseRelease(button, Qt::LeftButton);
        QVERIFY(bar->isHidden() && !a.audio().whisperHeld());
        QCOMPARE(speak({&c}, 60), QList<bool>({true}));

        toggle(QStringLiteral("Talk"), "Whisper to this channel");
        QVERIFY(a.connection().whisperChannels().contains(2));
        a.get<QPushButton>("whisperClear")->click();
        QVERIFY(a.connection().whisperChannels().empty() && bar->isHidden());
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

    void accountsHaveRights() {
        const auto url = qEnvironmentVariable("OPENSPEAK_TEST_DATABASE_URL");
        auto psql = QStandardPaths::findExecutable(
            QStringLiteral("psql"),
            {QStringLiteral(OPENSPEAK_SOURCE_DIR "/../.tools/postgres/pgsql/bin")});
        if (psql.isEmpty())
            psql = QStandardPaths::findExecutable(QStringLiteral("psql"));
        if (url.isEmpty() || psql.isEmpty())
            QSKIP("no database");
        const auto name = QStringLiteral("openspeak_test_") + QUuid::createUuid().toString(QUuid::Id128);
        const auto database = url.left(url.lastIndexOf(u'/') + 1) + name;
        QCOMPARE(QProcess::execute(psql, {url, "-qc", "CREATE DATABASE " + name}), 0);
        const auto account = [&](const QStringList& arguments) {
            QProcess process;
            process.start(serverProgram(), QStringList{"--database-url", database, "--channel", "Lobby",
                                                       "--channel", "Talk", "account", "add"} + arguments);
            process.write("correct horse\n");
            process.closeWriteChannel();
            return process.waitForFinished() && process.exitCode() == 0;
        };
        QVERIFY(account({"Chef", "--group", "Admin"}));
        QVERIFY(account({"Anna"}));
        stopServer();
        startServer(database);

        Window chef, anna, guest;
        guest.login(port_, QStringLiteral("anna"));
        QTRY_COMPARE_WITH_TIMEOUT(guest.connection().state(), Connection::State::Offline, 10000);
        QVERIFY(guest.error().contains(u"account") || guest.error().contains(u"Konto"));
        picture(guest, QStringLiteral("7-account-required"));
        guest.login(port_, QStringLiteral("Gast"));
        const auto password = QStringLiteral("correct horse");
        chef.login(port_, QStringLiteral("chef"), password, true);
        anna.login(port_, QStringLiteral("Anna"), password, true);
        for (auto* w : {&chef, &anna, &guest})
            QTRY_VERIFY_WITH_TIMEOUT(w->connection().voiceReady(), 10000);
        const auto who = [](Window& w, const char* nickname) {
            for (const auto& [id, user] : w.connection().server().users)
                if (user.nickname == nickname)
                    return user;
            return User{};
        };
        QCOMPARE(chef.connection().self()->nickname, "Chef");
        QVERIFY(who(chef, "Anna").accountId && !who(chef, "Gast").accountId);

        // Everybody is offered what they may do, and nothing else.
        QTRY_VERIFY(chef.item(QStringLiteral("Anna")) && guest.item(QStringLiteral("Anna")));
        QCOMPARE(guest.menu(QStringLiteral("Anna")).size(), 2);
        QCOMPARE(guest.menu(QStringLiteral("Talk")).size(), 4);
        QCOMPARE(chef.menu(QStringLiteral("Anna")).size(), 5);
        QCOMPARE(chef.menu(QStringLiteral("Talk")).size(), 5);
        QCOMPARE(chef.menu(QStringLiteral("Lobby")).size(), 4);

        const auto create = QCoreApplication::translate("openspeak::app::ServerPage", "Create channel…");
        guest.choose(QStringLiteral("Lobby"), create, "8-create-channel", [](QDialog& dialog) {
            dialog.findChild<QLineEdit*>()->setText(QStringLiteral("Ecke & Co"));
        });
        QTRY_VERIFY(anna.tree().contains(QStringLiteral("Ecke & Co: Gast")));
        chef.connection().createChannel(QStringLiteral("Spiele"), false);
        QTRY_VERIFY(anna.tree().contains(QStringLiteral("Spiele: ")));
        chef.connection().move(who(chef, "Gast"), 2);
        QTRY_VERIFY(guest.connection().self()->channelId == 2);
        QTRY_VERIFY(!anna.tree().contains(QStringLiteral("Ecke & Co")));

        // Subchannels, of both kinds and of the same name as others.
        const auto inside = QCoreApplication::translate("openspeak::app::ServerPage", "Create subchannel…");
        chef.choose(QStringLiteral("Spiele"), inside, "13-create-subchannel", [](QDialog& dialog) {
            dialog.findChild<QLineEdit*>()->setText(QStringLiteral("Schach"));
            dialog.findChild<QCheckBox*>()->setChecked(true);
        });
        QTRY_VERIFY(guest.tree().contains(QStringLiteral("Spiele/Schach: ")));
        guest.choose(QStringLiteral("Schach"), inside, "14-create-temporary", [](QDialog& dialog) {
            dialog.findChild<QLineEdit*>()->setText(QStringLiteral("Talk"));
        });
        QTRY_VERIFY(anna.tree().contains(QStringLiteral("Spiele/Schach/Talk: Gast")));
        QCOMPARE(guest.menu(QStringLiteral("Schach")).size(), 4);
        // Whatever somebody has closed stays closed.
        anna.item(QStringLiteral("Schach"))->setExpanded(false);
        chef.connection().join(2);
        QTRY_VERIFY(anna.tree().contains(QStringLiteral("Talk: Chef")));
        QVERIFY(!anna.item(QStringLiteral("Schach"))->isExpanded());
        QVERIFY(anna.item(QStringLiteral("Spiele"))->isExpanded());
        picture(anna, QStringLiteral("15-subchannels"));
        picture(guest, QStringLiteral("16-subchannels"));
        chef.connection().move(who(chef, "Gast"), 2);
        QTRY_VERIFY(!anna.tree().contains(QStringLiteral("Schach/Talk")));

        // A channel only some may enter, and one where only some may speak.
        const auto sql = QStringLiteral(
            "UPDATE channel SET inherit = false WHERE name = 'Spiele';"
            "INSERT INTO permission_rule (channel_id, permission, allow) VALUES (1, 'speak', false);"
            "NOTIFY openspeak_changed");
        QCOMPARE(QProcess::execute(psql, {database, "-qc", sql}), 0);
        QTRY_VERIFY(!anna.connection().can(permission::kSpeak, 1));
        QVERIFY(!anna.get<QLabel>("status")->text().isEmpty());
        QCOMPARE(anna.menu(QStringLiteral("Spiele")).size(), 1);
        QTest::qWait(100);
        picture(anna, QStringLiteral("9-permissions"));

        const auto ban = QCoreApplication::translate("openspeak::app::ServerPage", "Ban…");
        chef.choose(QStringLiteral("Gast"), ban, "10-ban", [](QDialog& dialog) {
            dialog.findChild<QLineEdit*>()->setText(QStringLiteral("too loud"));
            dialog.findChild<QComboBox*>()->setCurrentIndex(1);
        });
        // Being thrown out is final, unlike a lost connection.
        QTRY_COMPARE(guest.connection().state(), Connection::State::Offline);
        QVERIFY(guest.error().contains(QStringLiteral("too loud")));
        anna.connection().kick(who(anna, "Chef"), {});
        QTest::qWait(200);
        QCOMPARE(chef.connection().state(), Connection::State::Online);

        stopServer();
        QCOMPARE(QProcess::execute(psql, {url, "-qc", "DROP DATABASE " + name + " WITH (FORCE)"}), 0);
        startServer();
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
