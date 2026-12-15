#include "app/main_window.hpp"

#include <QApplication>
#include <QDesktopServices>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QProcess>
#include <QProgressBar>
#include <QPushButton>
#include <QSettings>
#include <QStackedWidget>
#include <QVBoxLayout>

#include <chrono>
#include <string>

#include "app/connect_page.hpp"
#include "app/log_file.hpp"
#include "app/profile_store.hpp"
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
      serverPage_{new ServerPage{connection_, audio_}},
      updates_{Updates::defaultSource(), QStringLiteral(OPENSPEAK_VERSION)},
      updateBar_{new QFrame},
      updateText_{new QLabel},
      updateProgress_{new QProgressBar},
      updateNow_{new QPushButton},
      updateNotes_{new QPushButton{tr("What is new?")}},
      updateLater_{new QPushButton},
      updateSkip_{new QPushButton{tr("Skip this version")}} {
    pages_->addWidget(connectPage_);
    pages_->addWidget(serverPage_);

    updateBar_->setObjectName("updateBar");
    static_cast<QFrame*>(updateBar_)->setFrameShape(QFrame::StyledPanel);
    updateText_->setObjectName("updateText");
    updateText_->setWordWrap(true);
    updateProgress_->setTextVisible(false);
    updateNow_->setObjectName("updateNow");
    updateNotes_->setObjectName("updateNotes");
    updateLater_->setObjectName("updateLater");
    updateSkip_->setObjectName("updateSkip");
    auto* barLayout = new QVBoxLayout{updateBar_};
    barLayout->addWidget(updateText_);
    barLayout->addWidget(updateProgress_);
    auto* barButtons = new QHBoxLayout;
    for (auto* button : {updateNow_, updateNotes_, updateLater_, updateSkip_})
        barButtons->addWidget(button);
    barButtons->addStretch();
    barLayout->addLayout(barButtons);
    auto* central = new QWidget;
    auto* centralLayout = new QVBoxLayout{central};
    centralLayout->setContentsMargins({});
    centralLayout->setSpacing(0);
    centralLayout->addWidget(updateBar_);
    centralLayout->addWidget(pages_, 1);
    setCentralWidget(central);
    showUpdate(UpdateStep::Hidden);
    resize(460, 620);
    setMinimumSize(380, 420);
    restoreGeometry(QSettings{}.value(QStringLiteral("window/geometry")).toByteArray());

    connect(connectPage_, &ConnectPage::connectRequested, this, &MainWindow::connectToServer);
    connect(connectPage_, &ConnectPage::cancelRequested, &connection_, &Connection::close);
    connect(connectPage_, &ConnectPage::settingsRequested, this, &MainWindow::openSettings);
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
    // What people are told goes into the log file too, in their language.
    connect(&audio_, &Audio::problem, this, [](const QString& text) { log::warning(text.toStdString()); });
    connect(&connection_, &Connection::closed, this, [](const QString& text) {
        if (!text.isEmpty())
            log::warning("told: " + text.toStdString());
    });
    connect(&capture_, &ScreenCapture::failed, this,
            [](const QString& reason) { log::warning("screen capture ended: " + reason.toStdString()); });
    connect(&updates_, &Updates::checkFailed, this,
            [](const QString& reason) { log::warning("update check failed: " + reason.toStdString()); });
    connect(&updates_, &Updates::downloadFailed, this,
            [](const QString& reason) { log::warning("update download failed: " + reason.toStdString()); });
    connect(&updates_, &Updates::available, this, [](const Release& release) {
        log::info("OpenSpeak " + release.version.toStdString() + " is available");
    });
    away_.setSpeaking([this] { return audio_.engine().transmitting(); });
    connect(&away_, &AwayDetector::changed, this, [this](bool away) {
        connection_.setAway(away);
        if (connection_.state() == Connection::State::Online)
            serverPage_->log(away ? tr("Others see you as away now") : tr("You are back"));
    });
    connect(serverPage_, &ServerPage::awayRequested, &away_, &AwayDetector::setManual);

    if (useDevices_)
        removeOldInstallers();
    // The first check soon after the start, then once a day.
    updateTimer_.setInterval(std::chrono::seconds{10});
    connect(&updateTimer_, &QTimer::timeout, this, [this] {
        updateTimer_.setInterval(std::chrono::hours{24});
        checkForUpdates(false);
    });
    connect(&updates_, &Updates::available, this, &MainWindow::offerUpdate);
    connect(&updates_, &Updates::progress, this, [this](qint64 bytes, qint64 total) {
        updateProgress_->setRange(0, 1000);
        updateProgress_->setValue(total > 0 ? static_cast<int>(bytes * 1000 / total) : 0);
    });
    connect(&updates_, &Updates::downloaded, this, [this](const QString& path) {
        installer_ = path;
        installUpdate();
    });
    connect(&updates_, &Updates::downloadFailed, this,
            [this](const QString& reason) { showUpdate(UpdateStep::Failed, reason); });
    connect(updateNow_, &QPushButton::clicked, this, [this] {
        if (!offered_)
            return;
        if (!installer_.isEmpty()) {
            installUpdate();
        } else if (offered_->installer.isEmpty()) {
            QDesktopServices::openUrl(offered_->page);
        } else {
            showUpdate(UpdateStep::Downloading);
            updates_.download(*offered_);
        }
    });
    connect(updateNotes_, &QPushButton::clicked, this, [this] {
        if (offered_)
            QDesktopServices::openUrl(offered_->page);
    });
    connect(updateLater_, &QPushButton::clicked, this, [this] {
        updates_.cancelDownload();
        showUpdate(UpdateStep::Hidden);
    });
    connect(updateSkip_, &QPushButton::clicked, this, [this] {
        if (offered_) {
            settings_.skippedVersion = offered_->version;
            settings_.save();
        }
        showUpdate(UpdateStep::Hidden);
    });
    install_ = [](const QString& path) {
        // The installer remembers whether it was for everybody and asks for the rights it needs,
        // closes what is still running, and starts OpenSpeak again.
        if (!QProcess::startDetached(path, {QStringLiteral("/SILENT"), QStringLiteral("/SUPPRESSMSGBOXES"),
                                            QStringLiteral("/NORESTART"), QStringLiteral("/CLOSEAPPLICATIONS"),
                                            QStringLiteral("/RESTARTAPP")}))
            return false;
        QTimer::singleShot(0, qApp, &QApplication::quit);
        return true;
    };
    applySettings(settings_);
    showState();
}

MainWindow::~MainWindow() {
    QSettings{}.setValue(QStringLiteral("window/geometry"), saveGeometry());
    // Widgets are destroyed after the members they refer to, so take them down first.
    delete takeCentralWidget();
    disconnect(&connection_, nullptr, this, nullptr);
}

void MainWindow::askAboutCrashes(const QStringList& reports) {
    if (reports.isEmpty())
        return;
    log::warning("found " + std::to_string(reports.size()) + " new crash report(s)");
    // Once the window is there to stand in front of.
    QTimer::singleShot(0, this, [this] {
        const auto answer = QMessageBox::question(
            this, tr("OpenSpeak crashed"),
            tr("OpenSpeak crashed last time and wrote a report about it. If you tell the developers, "
               "please attach the newest crash file and openspeak.log from the log folder. Open the "
               "folder now?"));
        if (answer == QMessageBox::Yes)
            openLogFolder();
    });
}

void MainWindow::connectToServer() {
    settings_.server = connectPage_->server();
    settings_.nickname = connectPage_->nickname();
    settings_.save();
    serverPage_->clear();
    if (!profile_)
        profile_ = ensureProfile(this);
    connection_.open(settings_.server, settings_.nickname, connectPage_->password(), *profile_);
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
    connect(&dialog, &SettingsDialog::updateCheckRequested, this, [this] { checkForUpdates(true); });
    // Asking for a name belongs to connecting, not to the settings.
    if (!profile_)
        profile_ = loadProfile();
    dialog.showProfile(profile_ ? QString::fromStdString(profile_->name) : QString{});
    connect(&dialog, &SettingsDialog::exportProfileRequested, this, [this, &dialog] {
        if (profile_)
            exportProfileTo(&dialog, *profile_);
    });
    connect(&dialog, &SettingsDialog::importProfileRequested, this, [this, &dialog] {
        const auto answer = QMessageBox::question(
            &dialog, tr("Import profile"),
            tr("The profile on this computer is replaced, together with the rights it has on servers. "
               "Export it first if you might need it again. Continue?"));
        if (answer != QMessageBox::Yes)
            return;
        if (auto imported = importProfileFrom(&dialog)) {
            profile_ = std::move(*imported);
            saveProfile(*profile_);
            dialog.showProfile(QString::fromStdString(profile_->name));
            log::info("imported a profile");
        }
    });
    connect(&updates_, &Updates::upToDate, &dialog,
            [&dialog] { dialog.showUpdateStatus(tr("You have the newest version.")); });
    connect(&updates_, &Updates::checkFailed, &dialog, [&dialog](const QString& reason) {
        dialog.showUpdateStatus(tr("Could not check: %1").arg(reason));
    });
    connect(&updates_, &Updates::available, &dialog, [&dialog](const Release& release) {
        dialog.showUpdateStatus(tr("OpenSpeak %1 is available, see the main window.").arg(release.version));
    });
    dialog.exec();
    settings_.save();
}

void MainWindow::applySettings(const Settings& settings) {
    settings_ = settings;
    audio_.apply(settings_);
    // Tests choose for themselves, whatever the computer is doing.
    away_.setMinutes(useDevices_ ? settings_.awayMinutes : 0);
    connection_.setTransferLimits(settings_.uploads, settings_.downloads);
    serverPage_->setWhisperKey(KeyWatcher::supported() ? settings_.whisperName : QString{});
    // Tests check by hand.
    const bool checkUpdates = useDevices_ && settings_.checkUpdates && updatesSupported() && !updatesForbidden();
    if (!checkUpdates)
        updateTimer_.stop();
    else if (!updateTimer_.isActive())
        updateTimer_.start();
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

void MainWindow::checkForUpdates(bool asked) {
    if (updatesSupported() && !updatesForbidden())
        updates_.check(asked);
}

void MainWindow::offerUpdate(const Release& release, bool asked) {
    if (!asked && release.version == settings_.skippedVersion)
        return;
    // What is already on its way stays.
    if (offered_ && offered_->version == release.version) {
        if (!installer_.isEmpty())
            showUpdate(UpdateStep::Ready);
        if (updates_.downloading() || !installer_.isEmpty())
            return;
    }
    offered_ = release;
    installer_.clear();
    showUpdate(UpdateStep::Offered);
}

void MainWindow::installUpdate() {
    const auto state = connection_.state();
    if (state == Connection::State::Online || state == Connection::State::Reconnecting) {
        const auto answer = QMessageBox::question(
            this, tr("Update OpenSpeak"),
            tr("Installing OpenSpeak %1 disconnects you for a moment. Install it now?").arg(offered_->version));
        if (answer != QMessageBox::Yes) {
            showUpdate(UpdateStep::Ready);
            return;
        }
    }
    log::info("starting the installer of OpenSpeak " + offered_->version.toStdString());
    if (!install_(installer_))
        showUpdate(UpdateStep::Failed, tr("the installer could not be started"));
}

void MainWindow::showUpdate(UpdateStep step, const QString& reason) {
    updateBar_->setVisible(step != UpdateStep::Hidden && offered_);
    if (!offered_)
        return;
    const auto version = offered_->version;
    updateProgress_->setVisible(step == UpdateStep::Downloading);
    updateNow_->setVisible(step != UpdateStep::Downloading);
    updateNotes_->setVisible(!offered_->page.isEmpty());
    updateSkip_->setVisible(step == UpdateStep::Offered);
    updateLater_->setText(step == UpdateStep::Downloading ? tr("Cancel") : tr("Later"));
    switch (step) {
    case UpdateStep::Hidden:
        break;
    case UpdateStep::Offered:
        updateText_->setText(tr("OpenSpeak %1 is available. You have %2.").arg(version, QStringLiteral(OPENSPEAK_VERSION)));
        updateNow_->setText(offered_->installer.isEmpty() ? tr("Download") : tr("Update now"));
        break;
    case UpdateStep::Downloading:
        updateText_->setText(tr("Downloading OpenSpeak %1…").arg(version));
        updateProgress_->setRange(0, 0);
        break;
    case UpdateStep::Ready:
        updateText_->setText(tr("OpenSpeak %1 is ready to be installed.").arg(version));
        updateNow_->setText(tr("Install now"));
        break;
    case UpdateStep::Failed:
        updateText_->setText(tr("OpenSpeak %1 could not be installed: %2").arg(version, reason));
        updateNow_->setText(tr("Try again"));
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
