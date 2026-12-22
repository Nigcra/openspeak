#pragma once

#include <cstddef>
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
        /// And this long after the key is released, which most people do during the last syllable.
        double releaseMs = 200;
    };

    /// `levelDb` is what the microphone picked up in this frame, see levelDb().
    bool update(float levelDb, double frameMs, const Settings& settings, bool pushToTalkHeld);
    /// Forgets what was said so far.
    void close() { remainingMs_ = 0; }

private:
    double remainingMs_ = 0;
};

float levelDb(std::span<const float> frame);
/// The same from the sum of the squared samples.
float levelDb(double energy, std::size_t samples);

}  // namespace openspeak
