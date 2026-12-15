#pragma once

#include <QMainWindow>
#include <QTimer>

#include <functional>
#include <memory>
#include <optional>

#include "app/audio.hpp"
#include "app/away.hpp"
#include "app/connection.hpp"
#include "app/screen_capture.hpp"
#include "app/settings.hpp"
#include "app/updates.hpp"
#include "core/profile.hpp"

class QLabel;
class QProgressBar;
class QPushButton;
class QStackedWidget;

namespace openspeak::app {

class ConnectPage;
class ScreenWindow;
class ServerPage;

class MainWindow : public QMainWindow {
    Q_OBJECT

public:
    /// `useDevices` is off in tests, which must not touch microphone or speakers.
    explicit MainWindow(bool useDevices = true, QWidget* parent = nullptr);
    ~MainWindow() override;

    Connection& connection() { return connection_; }
    AwayDetector& awayDetector() { return away_; }
    Audio& audio() { return audio_; }
    ScreenWindow& screenWindow() { return *screenWindow_; }

    /// Asks whether there is a newer version. Only a check that was `asked` for reports failures
    /// and offers a version that was skipped.
    void checkForUpdates(bool asked);
    /// What starts a downloaded installer and ends the program; tests replace it. True if it started.
    void setInstaller(std::function<bool(const QString& path)> install) { install_ = std::move(install); }
    /// After a crash: offers to open the folder with the `reports`, if there are any.
    void askAboutCrashes(const QStringList& reports);
    /// Who we are on servers. Tests give every window one of its own.
    void setProfile(Profile profile) { profile_ = std::move(profile); }

private:
    void offerUpdate(const Release& release, bool asked);
    void installUpdate();
    /// The bar above everything else that tells about a new version.
    enum class UpdateStep { Hidden, Offered, Downloading, Ready, Failed };
    void showUpdate(UpdateStep step, const QString& reason = {});

    void connectToServer();
    void openSettings();
    void askWhatToShare();
    void showWatching();
    void applySettings(const Settings& settings);
    void showState();

    bool useDevices_;
    Settings settings_;
    /// Created when first needed, unless the program did so at its start.
    std::optional<Profile> profile_;
    Audio audio_;
    Connection connection_;
    AwayDetector away_;
    ScreenCapture capture_;
    std::unique_ptr<ScreenWindow> screenWindow_;
    QStackedWidget* pages_;
    ConnectPage* connectPage_;
    ServerPage* serverPage_;

    Updates updates_;
    QTimer updateTimer_;
    std::optional<Release> offered_;
    QString installer_;  ///< Downloaded and checked.
    std::function<bool(const QString&)> install_;
    QWidget* updateBar_;
    QLabel* updateText_;
    QProgressBar* updateProgress_;
    QPushButton* updateNow_;
    QPushButton* updateNotes_;
    QPushButton* updateLater_;
    QPushButton* updateSkip_;
};

}  // namespace openspeak::app
