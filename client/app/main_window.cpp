#include "app/main_window.hpp"

#include <QSettings>
#include <QStackedWidget>

#include "app/connect_page.hpp"
#include "app/screen_window.hpp"
#include "app/server_page.hpp"
#include "app/settings_dialog.hpp"
#include "app/share_dialog.hpp"
#include "core/key_watcher.hpp"

namespace openspeak::app {

MainWindow::MainWindow(bool useDevices, QWidget* parent)
    : QMainWindow{parent},
      useDevices_{useDevices},
      settings_{Settings::load()},
      audio_{useDevices},
      connection_{audio_},
      capture_{connection_.screen()},
      screenWindow_{std::make_unique<ScreenWindow>()},
      pages_{new QStackedWidget},
      connectPage_{new ConnectPage{settings_}},
      serverPage_{new ServerPage{connection_, audio_}} {
    pages_->addWidget(connectPage_);
    pages_->addWidget(serverPage_);
    setCentralWidget(pages_);
    resize(460, 620);
    setMinimumSize(380, 420);
    restoreGeometry(QSettings{}.value(QStringLiteral("window/geometry")).toByteArray());

    connect(connectPage_, &ConnectPage::connectRequested, this, &MainWindow::connectToServer);
    connect(connectPage_, &ConnectPage::cancelRequested, &connection_, &Connection::close);
    connect(serverPage_, &ServerPage::settingsRequested, this, &MainWindow::openSettings);
    connect(serverPage_, &ServerPage::shareRequested, this, &MainWindow::askWhatToShare);
    connect(&connection_, &Connection::sharingChanged, this, [this] {
        if (!connection_.sharing())
            capture_.stop();
    });
    connect(&capture_, &ScreenCapture::failed, this, [this](const QString& reason) {
        connection_.stopSharing();
        serverPage_->log(tr("Your screen is not shared any more: %1").arg(reason));
    });
    connect(&connection_, &Connection::watchingChanged, this, &MainWindow::showWatching);
    connect(&connection_, &Connection::pictureArrived, screenWindow_.get(), &ScreenWindow::setPicture);
    connect(screenWindow_.get(), &ScreenWindow::closedByUser, this,
            [this] { connection_.watch(std::nullopt); });
    connect(&connection_, &Connection::stateChanged, this, &MainWindow::showState);
    connect(&connection_, &Connection::closed, connectPage_, &ConnectPage::showError);
    connect(&audio_, &Audio::problem, serverPage_, &ServerPage::log);
    away_.setSpeaking([this] { return audio_.engine().transmitting(); });
    connect(&away_, &AwayDetector::changed, this, [this](bool away) {
        connection_.setAway(away);
        if (connection_.state() == Connection::State::Online)
            serverPage_->log(away ? tr("Others see you as away now") : tr("You are back"));
    });
    connect(serverPage_, &ServerPage::awayRequested, &away_, &AwayDetector::setManual);
    applySettings(settings_);
    showState();
}

MainWindow::~MainWindow() {
    QSettings{}.setValue(QStringLiteral("window/geometry"), saveGeometry());
    // Widgets are destroyed after the members they refer to, so take them down first.
    delete takeCentralWidget();
    disconnect(&connection_, nullptr, this, nullptr);
}

void MainWindow::connectToServer() {
    settings_.server = connectPage_->server();
    settings_.nickname = connectPage_->nickname();
    settings_.account = connectPage_->account();
    settings_.save();
    serverPage_->clear();
    connection_.open(settings_.server, settings_.nickname, connectPage_->password(),
                     settings_.account);
}

void MainWindow::askWhatToShare() {
    ShareDialog dialog{ScreenCapture::sources(), this};
    if (dialog.exec() != QDialog::Accepted)
        return;
    connection_.startSharing(dialog.quality());
    // The connection may have ended while the window was open.
    if (connection_.sharing())
        capture_.start(dialog.source(), dialog.quality().fps);
}

void MainWindow::showWatching() {
    const auto& users = connection_.server().users;
    const auto user = connection_.watching() ? users.find(*connection_.watching()) : users.end();
    if (user != users.end())
        screenWindow_->open(QString::fromStdString(user->second.nickname));
    else
        screenWindow_->hide();
}

void MainWindow::openSettings() {
    SettingsDialog dialog{settings_, audio_, this};
    connect(&dialog, &SettingsDialog::changed, this, &MainWindow::applySettings);
    dialog.exec();
    settings_.save();
}

void MainWindow::applySettings(const Settings& settings) {
    settings_ = settings;
    audio_.apply(settings_);
    // Tests choose for themselves, whatever the computer is doing.
    away_.setMinutes(useDevices_ ? settings_.awayMinutes : 0);
    serverPage_->setWhisperKey(KeyWatcher::supported() ? settings_.whisperName : QString{});
    switch (settings_.gate.mode) {
    case TransmitMode::VoiceActivation:
        serverPage_->setTransmitHint(tr("Transmits when you speak"));
        break;
    case TransmitMode::PushToTalk:
        serverPage_->setTransmitHint(tr("Hold %1 to talk").arg(settings_.pushToTalkName));
        break;
    case TransmitMode::Continuous:
        serverPage_->setTransmitHint(tr("Always transmits"));
        break;
    }
}

void MainWindow::showState() {
    const auto state = connection_.state();
    connectPage_->setConnecting(state == Connection::State::Connecting);
    const bool onServer = state == Connection::State::Online || state == Connection::State::Reconnecting;
    pages_->setCurrentWidget(onServer ? static_cast<QWidget*>(serverPage_) : connectPage_);
    const auto server = QString::fromStdString(connection_.server().serverName);
    setWindowTitle(onServer && !server.isEmpty() ? server + QStringLiteral(" – OpenSpeak")
                                                 : QStringLiteral("OpenSpeak"));
}

}  // namespace openspeak::app
