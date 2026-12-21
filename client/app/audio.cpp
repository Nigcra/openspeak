#include "app/audio.hpp"

#include <algorithm>
#include <stdexcept>
#include <string>
#include <utility>

#include "core/log.hpp"
#include "core/rtp.hpp"

namespace openspeak::app {
namespace {

QStringList names(const std::vector<DeviceInfo>& devices) {
    QStringList result;
    for (const auto& device : devices)
        result.append(QString::fromStdString(device.name));
    return result;
}

}  // namespace

Audio::Audio(bool useDevices, QObject* parent) : QObject{parent}, engine_{{}} {
    if (!useDevices)
        return;
    try {
        devices_ = std::make_unique<AudioDevices>(engine_);
    } catch (const std::runtime_error&) {
        // No sound system at all. Reported when somebody wants to use it.
        return;
    }
    devices_->setOnLost([this](bool microphone) {
        QMetaObject::invokeMethod(this, [this, microphone] { deviceLost(microphone); }, Qt::QueuedConnection);
    });
    retry_.setInterval(3000);
    connect(&retry_, &QTimer::timeout, this, &Audio::tryChosenDevices);
    close_.setSingleShot(true);
    connect(&close_, &QTimer::timeout, this, &Audio::closeDevices);
}

Audio::~Audio() {
    talkKey_.watch(0, {});
    whisperKey_.watch(0, {});
    priorityKey_.watch(0, {});
    muteKey_.watch(0, {});
    deafenKey_.watch(0, {});
}

void Audio::playSound(std::vector<float> sound, float volume) {
    if (!open_ || volume <= 0 || sound.empty())
        return;
    const auto ms = static_cast<int>(sound.size() * 1000 / kSampleRate);
    engine_.play(std::move(sound), volume);
    if (users_ == 0)
        close_.start(std::max(close_.remainingTime(), ms + 200));
}

QStringList Audio::microphones() {
    return devices_ ? names(devices_->microphones()) : QStringList{};
}

QStringList Audio::speakers() {
    return devices_ ? names(devices_->speakers()) : QStringList{};
}

void Audio::apply(const Settings& settings) {
    const auto before = std::exchange(settings_, settings);
    engine_.setGate(settings.gate);
    engine_.setProcessing(settings.processing);
    engine_.setSlots(static_cast<std::size_t>(settings.slots));
    engine_.setMicrophoneGain(static_cast<float>(settings.microphonePercent) / 100);
    engine_.setOutputVolume(static_cast<float>(settings.speakerPercent) / 100);
    if (users_ > 0 && before.microphone != settings.microphone)
        openMicrophone();
    if (users_ > 0 && before.speaker != settings.speaker)
        openSpeaker();
    watchKeys();
}

void Audio::setWhisperButton(bool held) {
    const std::lock_guard lock{keysMutex_};
    whisperButton_ = held;
    engine_.setWhispering(whisperButton_ || whisperKeyDown_);
}

bool Audio::whisperHeld() const {
    const std::lock_guard lock{keysMutex_};
    return whisperButton_ || whisperKeyDown_;
}

void Audio::setPriorityButton(bool held) {
    const std::lock_guard lock{keysMutex_};
    priorityButton_ = held;
    updatePriority();
}

void Audio::setPriorityAllowed(bool allowed) {
    const std::lock_guard lock{keysMutex_};
    priorityAllowed_ = allowed;
    updatePriority();
}

void Audio::updatePriority() {
    engine_.setPrioritySpeaking(priorityAllowed_ && (priorityButton_ || priorityKeyDown_));
}

void Audio::Key::watch(int newCode, std::function<void(bool)> changed) {
    if (newCode == std::exchange(code, newCode))
        return;
    watcher.reset();
    if (newCode != 0)
        watcher.emplace(newCode, std::move(changed));
}

void Audio::watchKeys() {
    const bool talk = users_ > 0 && settings_.gate.mode == TransmitMode::PushToTalk;
    talkKey_.watch(talk ? settings_.pushToTalkCode : 0,
                   [this](bool down) { engine_.setPushToTalk(down); });
    whisperKey_.watch(users_ > 0 ? settings_.whisperCode : 0, [this](bool down) {
        const std::lock_guard lock{keysMutex_};
        whisperKeyDown_ = down;
        engine_.setWhispering(whisperButton_ || whisperKeyDown_);
    });
    priorityKey_.watch(users_ > 0 ? settings_.priorityCode : 0, [this](bool down) {
        const std::lock_guard lock{keysMutex_};
        priorityKeyDown_ = down;
        updatePriority();
    });
    // They report on a thread of their own, and only pressing counts.
    muteKey_.watch(users_ > 0 ? settings_.muteCode : 0, [this](bool down) {
        if (down)
            QMetaObject::invokeMethod(this, &Audio::muteKeyPressed, Qt::QueuedConnection);
    });
    deafenKey_.watch(users_ > 0 ? settings_.deafenCode : 0, [this](bool down) {
        if (down)
            QMetaObject::invokeMethod(this, &Audio::deafenKeyPressed, Qt::QueuedConnection);
    });
}

void Audio::closeDevices() {
    if (users_ > 0 || !open_)
        return;
    open_ = false;
    if (devices_)
        devices_->stop();
}

void Audio::setUsers(int users) {
    const int before = std::exchange(users_, users);
    if (before == 0 && users > 0) {
        close_.stop();
        if (!std::exchange(open_, true)) {
            losses_ = 0;
            openSpeaker();
            openMicrophone();
        }
    } else if (users == 0) {
        // A little later, for the sound of what ended.
        close_.start(300);
    }
    updateRetry();
    watchKeys();
}

void Audio::deviceLost(bool microphone) {
    if (users_ == 0 || !devices_)
        return;
    log::warning(microphone ? "the microphone stopped by itself" : "the speaker stopped by itself");
    if (!lossesSince_.isValid() || lossesSince_.elapsed() > 30000) {
        lossesSince_.start();
        losses_ = 0;
    }
    if (++losses_ > 3) {
        log::error("giving up on a device that keeps stopping");
        Q_EMIT problem(microphone ? tr("The microphone keeps stopping. Others will not hear you. Choose another "
                                       "one in the settings.")
                                  : tr("The speaker keeps stopping. You will not hear anybody. Choose another one "
                                       "in the settings."));
        return;
    }
    if (microphone)
        openMicrophone();
    else
        openSpeaker();
}

void Audio::tryChosenDevices() {
    if (users_ == 0 || !devices_)
        return;
    // Quietly, and only when the device is listed again: otherwise this would report every time.
    if (microphoneMissing_ && (settings_.microphone.isEmpty() ? !microphones().isEmpty()
                                                              : microphones().contains(settings_.microphone))) {
        openMicrophone(true);
        if (!microphoneMissing_ && !settings_.microphone.isEmpty())
            Q_EMIT problem(tr("The microphone “%1” is used again.").arg(settings_.microphone));
    }
    if (speakerMissing_ &&
        (settings_.speaker.isEmpty() ? !speakers().isEmpty() : speakers().contains(settings_.speaker))) {
        openSpeaker(true);
        if (!speakerMissing_ && !settings_.speaker.isEmpty())
            Q_EMIT problem(tr("The speaker “%1” is used again.").arg(settings_.speaker));
    }
}

void Audio::updateRetry() {
    if (users_ > 0 && (microphoneMissing_ || speakerMissing_))
        retry_.start();
    else
        retry_.stop();
}

void Audio::openMicrophone(bool quietly) {
    if (!devices_)
        return;
    const auto index = microphones().indexOf(settings_.microphone);
    microphoneMissing_ = index < 0 && !settings_.microphone.isEmpty();
    if (microphoneMissing_ && !quietly)
        Q_EMIT problem(tr("The microphone “%1” is not connected. Using the system default.")
                         .arg(settings_.microphone));
    try {
        devices_->useMicrophone(index < 0 ? std::nullopt : std::optional{static_cast<std::size_t>(index)});
        log::info("microphone: " + (index < 0 ? std::string{"system default"} : settings_.microphone.toStdString()));
    } catch (const std::runtime_error& e) {
        microphoneMissing_ = true;
        // A try that failed must not leave nothing where the default worked before.
        if (quietly && index >= 0) {
            try {
                devices_->useMicrophone(std::nullopt);
            } catch (const std::runtime_error&) {
                // Then nothing is there at all, which was reported before.
            }
        }
        if (!quietly) {
            log::error(std::string{"the microphone cannot be opened: "} + e.what());
            Q_EMIT problem(tr("The microphone cannot be opened. Others will not hear you. "
                            "Check the privacy settings of your system."));
        }
    }
    updateRetry();
}

void Audio::openSpeaker(bool quietly) {
    if (!devices_)
        return;
    const auto index = speakers().indexOf(settings_.speaker);
    speakerMissing_ = index < 0 && !settings_.speaker.isEmpty();
    if (speakerMissing_ && !quietly)
        Q_EMIT problem(tr("The speaker “%1” is not connected. Using the system default.")
                         .arg(settings_.speaker));
    try {
        devices_->useSpeaker(index < 0 ? std::nullopt : std::optional{static_cast<std::size_t>(index)});
        log::info("speaker: " + (index < 0 ? std::string{"system default"} : settings_.speaker.toStdString()));
    } catch (const std::runtime_error& e) {
        speakerMissing_ = true;
        // A try that failed must not leave nothing where the default worked before.
        if (quietly && index >= 0) {
            try {
                devices_->useSpeaker(std::nullopt);
            } catch (const std::runtime_error&) {
                // Then nothing is there at all, which was reported before.
            }
        }
        if (!quietly) {
            log::error(std::string{"the speaker cannot be opened: "} + e.what());
            Q_EMIT problem(tr("The speaker cannot be opened. You will not hear anybody."));
        }
    }
    updateRetry();
}

}  // namespace openspeak::app
