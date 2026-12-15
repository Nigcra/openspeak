#include "app/audio.hpp"

#include <stdexcept>
#include <string>
#include <utility>

#include "core/log.hpp"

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
    }
}

Audio::~Audio() {
    talkKey_.watch(0, {});
    whisperKey_.watch(0, {});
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
    engine_.setMicrophoneGain(static_cast<float>(settings.microphonePercent) / 100);
    engine_.setOutputVolume(static_cast<float>(settings.speakerPercent) / 100);
    if (users_ > 0 && before.microphone != settings.microphone)
        openMicrophone();
    if (users_ > 0 && before.speaker != settings.speaker)
        openSpeaker();
    watchKeys();
}

void Audio::setWhisperButton(bool held) {
    const std::lock_guard lock{whisperMutex_};
    whisperButton_ = held;
    engine_.setWhispering(whisperButton_ || whisperKeyDown_);
}

bool Audio::whisperHeld() const {
    const std::lock_guard lock{whisperMutex_};
    return whisperButton_ || whisperKeyDown_;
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
        const std::lock_guard lock{whisperMutex_};
        whisperKeyDown_ = down;
        engine_.setWhispering(whisperButton_ || whisperKeyDown_);
    });
}

void Audio::setUsers(int users) {
    const int before = std::exchange(users_, users);
    if (before == 0 && users > 0) {
        openSpeaker();
        openMicrophone();
    } else if (users == 0 && devices_) {
        devices_->stop();
    }
    watchKeys();
}

void Audio::openMicrophone() {
    if (!devices_)
        return;
    const auto index = microphones().indexOf(settings_.microphone);
    if (index < 0 && !settings_.microphone.isEmpty())
        Q_EMIT problem(tr("The microphone “%1” is not connected. Using the system default.")
                         .arg(settings_.microphone));
    try {
        devices_->useMicrophone(index < 0 ? std::nullopt : std::optional{static_cast<std::size_t>(index)});
        log::info("microphone: " + (index < 0 ? std::string{"system default"} : settings_.microphone.toStdString()));
    } catch (const std::runtime_error& e) {
        log::error(std::string{"the microphone cannot be opened: "} + e.what());
        Q_EMIT problem(tr("The microphone cannot be opened. Others will not hear you. "
                        "Check the privacy settings of your system."));
    }
}

void Audio::openSpeaker() {
    if (!devices_)
        return;
    const auto index = speakers().indexOf(settings_.speaker);
    if (index < 0 && !settings_.speaker.isEmpty())
        Q_EMIT problem(tr("The speaker “%1” is not connected. Using the system default.")
                         .arg(settings_.speaker));
    try {
        devices_->useSpeaker(index < 0 ? std::nullopt : std::optional{static_cast<std::size_t>(index)});
        log::info("speaker: " + (index < 0 ? std::string{"system default"} : settings_.speaker.toStdString()));
    } catch (const std::runtime_error& e) {
        log::error(std::string{"the speaker cannot be opened: "} + e.what());
        Q_EMIT problem(tr("The speaker cannot be opened. You will not hear anybody."));
    }
}

}  // namespace openspeak::app
