#include "app/audio.hpp"

#include <stdexcept>
#include <utility>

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
    key_.reset();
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
    watchKey();
}

void Audio::watchKey() {
    const bool needed = users_ > 0 && settings_.gate.mode == TransmitMode::PushToTalk;
    const int code = needed ? settings_.pushToTalkCode : 0;
    if (code != std::exchange(keyCode_, code)) {
        key_.reset();
        if (code != 0)
            key_.emplace(code, [this](bool down) { engine_.setPushToTalk(down); });
    }
}

void Audio::setUsers(int users) {
    const int before = std::exchange(users_, users);
    if (before == 0 && users > 0) {
        openSpeaker();
        openMicrophone();
    } else if (users == 0 && devices_) {
        devices_->stop();
    }
    watchKey();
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
    } catch (const std::runtime_error&) {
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
    } catch (const std::runtime_error&) {
        Q_EMIT problem(tr("The speaker cannot be opened. You will not hear anybody."));
    }
}

}  // namespace openspeak::app
