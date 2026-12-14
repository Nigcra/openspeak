#include "core/voice_gate.hpp"

#include <algorithm>
#include <cmath>

namespace openspeak {

float levelDb(std::span<const float> frame) {
    double sum = 0;
    for (const float sample : frame)
        sum += static_cast<double>(sample) * sample;
    const double rms = frame.empty() ? 0 : std::sqrt(sum / static_cast<double>(frame.size()));
    return static_cast<float>(20 * std::log10(std::max(rms, 1e-6)));
}

bool VoiceGate::update(std::span<const float> frame, double frameMs, const Settings& settings,
                       bool pushToTalkHeld) {
    switch (settings.mode) {
    case TransmitMode::Continuous:
        return true;
    case TransmitMode::PushToTalk:
        return pushToTalkHeld;
    case TransmitMode::VoiceActivation:
        break;
    }
    if (levelDb(frame) >= settings.thresholdDb)
        remainingMs_ = settings.hangoverMs;
    else
        remainingMs_ = std::max(0.0, remainingMs_ - frameMs);
    return remainingMs_ > 0;
}

}  // namespace openspeak
