#pragma once

#include <QObject>
#include <QElapsedTimer>
#include <QStringList>
#include <QTimer>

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

    /// A short sound at 48 kHz in mono, at `volume` times the output volume. Only while the
    /// speaker is open, which it stays for a moment after the last use so that the sound for
    /// disconnecting is heard.
    void playSound(std::vector<float> sound, float volume);

    /// A button does the same as the key, which does not exist everywhere.
    void setWhisperButton(bool held);
    bool whisperHeld() const;
    /// The same for speaking with priority, which only counts while it is allowed.
    void setPriorityButton(bool held);
    void setPriorityAllowed(bool allowed);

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
    /// The keys for turning the microphone or all sound off and on were pressed.
    void muteKeyPressed();
    void deafenKeyPressed();

private:
    void setUsers(int users);
    /// A device stopped by itself, as if it had been unplugged.
    void deviceLost(bool microphone);
    /// `quietly` when only trying whether a device is back.
    void openMicrophone(bool quietly = false);
    void openSpeaker(bool quietly = false);
    /// Goes back to the chosen devices once they are there again.
    void tryChosenDevices();
    void updateRetry();
    void watchKeys();
    void closeDevices();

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
    // Whether the chosen device is not in use, because it is missing or would not open.
    bool microphoneMissing_ = false;
    bool speakerMissing_ = false;
    QTimer retry_;
    // A device that keeps stopping is given up after a few times.
    QElapsedTimer lossesSince_;
    int losses_ = 0;
    /// Tells the engine whether to speak with priority; with `keysMutex_` held.
    void updatePriority();

    mutable std::mutex keysMutex_;  // Keys report on threads of their own.
    bool whisperButton_ = false;
    bool whisperKeyDown_ = false;
    bool priorityButton_ = false;
    bool priorityKeyDown_ = false;
    bool priorityAllowed_ = false;
    Key talkKey_;
    Key whisperKey_;
    Key priorityKey_;
    Key muteKey_;
    Key deafenKey_;
    bool open_ = false;  // The devices, which may still be while sounds end.
    QTimer close_;
};

}  // namespace openspeak::app
