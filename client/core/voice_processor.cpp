#include "core/voice_processor.hpp"

#include <api/audio/audio_processing.h>

#include <array>
#include <stdexcept>

#include "core/rtp.hpp"

namespace openspeak {
namespace {

/// Removes echo, rumble and noise.
webrtc::AudioProcessing::Config cleaning(const VoiceProcessor::Settings& settings) {
    webrtc::AudioProcessing::Config config;
    config.high_pass_filter.enabled = settings.echoCancellation || settings.noiseSuppression;
    config.echo_canceller.enabled = settings.echoCancellation;
    config.noise_suppression.enabled = settings.noiseSuppression;
    config.noise_suppression.level = webrtc::AudioProcessing::Config::NoiseSuppression::kHigh;
    return config;
}

/// Evens out the volume of what is left.
webrtc::AudioProcessing::Config levelling(const VoiceProcessor::Settings& settings) {
    webrtc::AudioProcessing::Config config;
    config.gain_controller2.enabled = settings.automaticGain;
    config.gain_controller2.adaptive_digital.enabled = settings.automaticGain;
    return config;
}

webrtc::scoped_refptr<webrtc::AudioProcessing> create() {
    auto apm = webrtc::AudioProcessingBuilder{}.Create();
    if (!apm)
        throw std::runtime_error("cannot create the audio processing module");
    return apm;
}

}  // namespace

struct VoiceProcessor::Impl {
    // Two of them, to measure the level in between. Only the first one needs to hear what is
    // played, for the echo.
    webrtc::scoped_refptr<webrtc::AudioProcessing> cleaner = create();
    webrtc::scoped_refptr<webrtc::AudioProcessing> leveller = create();
    webrtc::StreamConfig format{kSampleRate, 1};
};

VoiceProcessor::VoiceProcessor(const Settings& settings) : impl_{std::make_unique<Impl>()} {
    configure(settings);
}

VoiceProcessor::~VoiceProcessor() = default;

void VoiceProcessor::configure(const Settings& settings) {
    impl_->cleaner->ApplyConfig(cleaning(settings));
    impl_->leveller->ApplyConfig(levelling(settings));
}

double VoiceProcessor::capture(std::span<float, kBlock> block) {
    float* const channels[] = {block.data()};
    // On failure the audio stays unprocessed, which is the best that can be done.
    impl_->cleaner->ProcessStream(channels, impl_->format, impl_->format, channels);
    double energy = 0;
    for (const float sample : block)
        energy += static_cast<double>(sample) * sample;
    impl_->leveller->ProcessStream(channels, impl_->format, impl_->format, channels);
    return energy;
}

void VoiceProcessor::playback(std::span<const float, kBlock> block) {
    const float* const channels[] = {block.data()};
    impl_->cleaner->AnalyzeReverseStream(channels, impl_->format);
}

}  // namespace openspeak
