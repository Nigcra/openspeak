#include "core/voice_processor.hpp"

#include <api/audio/audio_processing.h>

#include <array>
#include <stdexcept>

#include "core/rtp.hpp"

namespace openspeak {
namespace {

webrtc::AudioProcessing::Config translate(const VoiceProcessor::Settings& settings) {
    webrtc::AudioProcessing::Config config;
    config.high_pass_filter.enabled = settings.echoCancellation || settings.noiseSuppression;
    config.echo_canceller.enabled = settings.echoCancellation;
    config.noise_suppression.enabled = settings.noiseSuppression;
    config.noise_suppression.level = webrtc::AudioProcessing::Config::NoiseSuppression::kHigh;
    config.gain_controller2.enabled = settings.automaticGain;
    config.gain_controller2.adaptive_digital.enabled = settings.automaticGain;
    return config;
}

}  // namespace

struct VoiceProcessor::Impl {
    webrtc::scoped_refptr<webrtc::AudioProcessing> apm = webrtc::AudioProcessingBuilder{}.Create();
    webrtc::StreamConfig format{kSampleRate, 1};
};

VoiceProcessor::VoiceProcessor(const Settings& settings) : impl_{std::make_unique<Impl>()} {
    if (!impl_->apm)
        throw std::runtime_error("cannot create the audio processing module");
    configure(settings);
}

VoiceProcessor::~VoiceProcessor() = default;

void VoiceProcessor::configure(const Settings& settings) {
    impl_->apm->ApplyConfig(translate(settings));
}

void VoiceProcessor::capture(std::span<float, kBlock> block) {
    float* const channels[] = {block.data()};
    // On failure the audio stays unprocessed, which is the best that can be done.
    impl_->apm->ProcessStream(channels, impl_->format, impl_->format, channels);
}

void VoiceProcessor::playback(std::span<const float, kBlock> block) {
    const float* const channels[] = {block.data()};
    impl_->apm->AnalyzeReverseStream(channels, impl_->format);
}

}  // namespace openspeak
