#pragma once

#include <QObject>
#include <QStringList>

#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

#include "app/settings.hpp"
#include "core/audio_device.hpp"
#include "core/audio_engine.hpp"
#include "core/key_watcher.hpp"

namespace openspeak::app {

/// The audio engine with sound card and keys, driven by the settings.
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

    /// A button does the same as the key, which does not exist everywhere.
    void setWhisperButton(bool held);
    bool whisperHeld() const;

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
    void watchKeys();

    /// A key that is only watched while it is needed.
    struct Key {
        void watch(int newCode, std::function<void(bool)> changed);
        std::optional<KeyWatcher> watcher;
        int code = 0;
    };

    AudioEngine engine_;
    std::unique_ptr<AudioDevices> devices_;
    Settings settings_;
    int users_ = 0;
    mutable std::mutex whisperMutex_;  // Keys report on threads of their own.
    bool whisperButton_ = false;
    bool whisperKeyDown_ = false;
    Key talkKey_;
    Key whisperKey_;
};

}  // namespace openspeak::app
