#pragma once

#include <QObject>
#include <QStringList>

#include <memory>
#include <optional>
#include <vector>

#include "app/settings.hpp"
#include "core/audio_device.hpp"
#include "core/audio_engine.hpp"
#include "core/key_watcher.hpp"

namespace openspeak::app {

/// The audio engine with sound card and push-to-talk key, driven by the settings.
/// The microphone is only open while somebody needs it.
class Audio : public QObject {
    Q_OBJECT

public:
    /// Without devices nothing is recorded or played, which is meant for tests.
    explicit Audio(bool useDevices, QObject* parent = nullptr);
    ~Audio() override;

    AudioEngine& engine() { return engine_; }
    QStringList microphones();
    QStringList speakers();

    void apply(const Settings& settings);

    /// Keeps the devices open for as long as it exists.
    class Use {
    public:
        explicit Use(Audio& audio) : audio_{audio} { audio_.setUsers(audio_.users_ + 1); }
        ~Use() { audio_.setUsers(audio_.users_ - 1); }
        Use(const Use&) = delete;
        Use& operator=(const Use&) = delete;

    private:
        Audio& audio_;
    };

Q_SIGNALS:
    void problem(const QString& message);

private:
    void setUsers(int users);
    void openMicrophone();
    void openSpeaker();
    void watchKey();

    AudioEngine engine_;
    std::unique_ptr<AudioDevices> devices_;
    Settings settings_;
    int users_ = 0;
    std::optional<KeyWatcher> key_;
    int keyCode_ = 0;
};

}  // namespace openspeak::app
