#pragma once

#include <QObject>

#include <memory>

#include "app/screen_capture.hpp"

namespace openspeak {
class ScreenSound;
}

namespace openspeak::app {

/// Records the sound that goes with a shared screen and hands it to ScreenSound: of a window,
/// the sound of its program; of a whole screen, everything played except OpenSpeak itself.
/// Only on Windows 10 2004 and later; elsewhere it fails at once.
class SoundCapture : public QObject {
    Q_OBJECT

public:
    explicit SoundCapture(ScreenSound& sound, QObject* parent = nullptr);
    ~SoundCapture() override;

    void start(const ScreenCapture::Source& source);
    void stop();
    bool running() const;

Q_SIGNALS:
    /// Recording could not start or stopped by itself. Sharing the picture goes on.
    void failed(const QString& reason);

private:
    struct Impl;
    ScreenSound& sound_;
    std::unique_ptr<Impl> impl_;
};

}  // namespace openspeak::app
