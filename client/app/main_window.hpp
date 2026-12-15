#pragma once

#include <QMainWindow>

#include <memory>

#include "app/audio.hpp"
#include "app/away.hpp"
#include "app/connection.hpp"
#include "app/screen_capture.hpp"
#include "app/settings.hpp"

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

private:
    void connectToServer();
    void openSettings();
    void askWhatToShare();
    void showWatching();
    void applySettings(const Settings& settings);
    void showState();

    bool useDevices_;
    Settings settings_;
    Audio audio_;
    Connection connection_;
    AwayDetector away_;
    ScreenCapture capture_;
    std::unique_ptr<ScreenWindow> screenWindow_;
    QStackedWidget* pages_;
    ConnectPage* connectPage_;
    ServerPage* serverPage_;
};

}  // namespace openspeak::app
