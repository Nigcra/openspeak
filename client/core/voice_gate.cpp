#include "core/voice_gate.hpp"

#include <algorithm>
#include <cmath>

namespace openspeak {

float levelDb(double energy, std::size_t samples) {
    const double rms = samples == 0 ? 0 : std::sqrt(energy / static_cast<double>(samples));
    return static_cast<float>(20 * std::log10(std::max(rms, 1e-6)));
}

float levelDb(std::span<const float> frame) {
    double sum = 0;
    for (const float sample : frame)
        sum += static_cast<double>(sample) * sample;
    return levelDb(sum, frame.size());
}

bool VoiceGate::update(float levelDb, double frameMs, const Settings& settings, bool pushToTalkHeld) {
    switch (settings.mode) {
    case TransmitMode::Continuous:
        return true;
    case TransmitMode::PushToTalk:
    case TransmitMode::VoiceActivation:
        break;
    }
    const bool key = settings.mode == TransmitMode::PushToTalk;
    if (key ? pushToTalkHeld : levelDb >= settings.thresholdDb)
        remainingMs_ = key ? settings.releaseMs : settings.hangoverMs;
    else
        remainingMs_ = std::max(0.0, remainingMs_ - frameMs);
    return remainingMs_ > 0;
}

}  // namespace openspeak
