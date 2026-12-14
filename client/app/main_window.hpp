#pragma once

#include <QMainWindow>

#include "app/audio.hpp"
#include "app/connection.hpp"
#include "app/settings.hpp"

class QStackedWidget;

namespace openspeak::app {

class ConnectPage;
class ServerPage;

class MainWindow : public QMainWindow {
    Q_OBJECT

public:
    /// `useDevices` is off in tests, which must not touch microphone or speakers.
    explicit MainWindow(bool useDevices = true, QWidget* parent = nullptr);
    ~MainWindow() override;

    Connection& connection() { return connection_; }
    Audio& audio() { return audio_; }

private:
    void connectToServer();
    void openSettings();
    void applySettings(const Settings& settings);
    void showState();

    Settings settings_;
    Audio audio_;
    Connection connection_;
    QStackedWidget* pages_;
    ConnectPage* connectPage_;
    ServerPage* serverPage_;
};

}  // namespace openspeak::app
