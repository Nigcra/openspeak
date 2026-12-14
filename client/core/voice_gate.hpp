#pragma once

#include <span>

namespace openspeak {

enum class TransmitMode { Continuous, VoiceActivation, PushToTalk };

/// Decides per frame whether the microphone is transmitted.
class VoiceGate {
public:
    struct Settings {
        TransmitMode mode = TransmitMode::VoiceActivation;
        float thresholdDb = -45.0f;  ///< RMS level relative to full scale.
        double hangoverMs = 300;     ///< Stay open this long after the voice fades.
    };

    bool update(std::span<const float> frame, double frameMs, const Settings& settings,
                bool pushToTalkHeld);
    /// Forgets what was said so far.
    void close() { remainingMs_ = 0; }

private:
    double remainingMs_ = 0;
};

float levelDb(std::span<const float> frame);

}  // namespace openspeak
