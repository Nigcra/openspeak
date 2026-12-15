#pragma once

#include <cstddef>
#include <memory>
#include <span>

namespace openspeak {

/// Cleans up the microphone signal: removes the echo of what the speakers play,
/// background noise and rumble, and evens out the volume.
///
/// Works on blocks of exactly 10 ms mono 48 kHz. `capture` and `playback` may be
/// called from different threads, one each.
class VoiceProcessor {
public:
    static constexpr std::size_t kBlock = 480;

    struct Settings {
        bool echoCancellation = true;
        bool noiseSuppression = true;
        bool automaticGain = true;
    };

    explicit VoiceProcessor(const Settings& settings);
    ~VoiceProcessor();
    VoiceProcessor(const VoiceProcessor&) = delete;
    VoiceProcessor& operator=(const VoiceProcessor&) = delete;

    /// May be called at any time from any thread.
    void configure(const Settings& settings);

    /// Processes microphone audio in place. Returns the sum of its squared samples after echo
    /// and noise are removed but before the volume is evened out: that evening out raises
    /// background noise too, so only this level tells a voice from what is around it.
    double capture(std::span<float, kBlock> block);
    /// Must see everything that is played, right before it goes to the speakers.
    void playback(std::span<const float, kBlock> block);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace openspeak
