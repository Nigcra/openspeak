#include "core/audio_engine.hpp"

#include <opus.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <mutex>
#include <optional>
#include <random>
#include <semaphore>
#include <stdexcept>
#include <thread>
#include <unordered_map>
#include <utility>

#include "core/rtp.hpp"
#include "core/sample_ring.hpp"
#include "core/time_stretch.hpp"

namespace openspeak {
namespace {

constexpr int kMaxFrameSamples = kSampleRate * 120 / 1000;
constexpr std::size_t kMaxPacketBytes = 1275;
constexpr double kSpeakerTimeoutMs = 250;
/// A longer gap in the numbers of a speaker's packets is a pause, or packets that were not for
/// us, such as whispers to others; not loss.
constexpr std::int64_t kMaxCountedGap = 25;
/// How long a report of the server about our microphone is shown.
constexpr double kReportValidMs = 10000;
/// Silence after whispering, before the channel hears us again. Sound cards and above all
/// Bluetooth headsets deliver late, so the last whispered word may still be on its way.
constexpr int kWhisperGuardMs = 200;
/// How much the others are turned down while somebody speaks with priority: 18 dB, as in Mumble.
constexpr float kPriorityDucking = 0.125f;
/// Turning down and back up takes this long, so that it does not click.
constexpr float kDuckingRampSamples = kSampleRate * 50 / 1000;

double steadyClockMs() {
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

struct EncoderDeleter {
    void operator()(OpusEncoder* e) const { opus_encoder_destroy(e); }
};
struct DecoderDeleter {
    void operator()(OpusDecoder* d) const { opus_decoder_destroy(d); }
};

std::unique_ptr<OpusEncoder, EncoderDeleter> makeEncoder(const AudioEngine::Config& config) {
    int error = OPUS_OK;
    std::unique_ptr<OpusEncoder, EncoderDeleter> encoder{
        opus_encoder_create(kSampleRate, 1, OPUS_APPLICATION_VOIP, &error)};
    if (error != OPUS_OK)
        throw std::runtime_error(opus_strerror(error));
    auto* e = encoder.get();
    const bool ok = opus_encoder_ctl(e, OPUS_SET_BITRATE(config.bitrate)) == OPUS_OK &&
                    opus_encoder_ctl(e, OPUS_SET_VBR(1)) == OPUS_OK &&
                    opus_encoder_ctl(e, OPUS_SET_DTX(config.dtx ? 1 : 0)) == OPUS_OK &&
                    opus_encoder_ctl(e, OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE)) == OPUS_OK &&
                    // Lets receivers rebuild a lost packet from the next one. Opus leaves the
                    // data out if the bitrate is too low; tests/network_test.cpp checks that.
                    opus_encoder_ctl(e, OPUS_SET_INBAND_FEC(1)) == OPUS_OK &&
                    opus_encoder_ctl(e, OPUS_SET_PACKET_LOSS_PERC(5)) == OPUS_OK;
    if (!ok)
        throw std::invalid_argument("unsupported Opus settings");
    return encoder;
}

constexpr double kMicrophoneGoneMs = 200;
/// A pause in what the microphone gives, rather than frames that come together.
constexpr double kPauseMs = 200;

/// Voice comes in mono, but bots may play music in stereo. Mono is decoded into both channels.
constexpr int kChannels = 2;

/// One receive stream. The network thread fills it, the audio thread empties it.
class Stream {
public:
    Stream() {
        int error = OPUS_OK;
        decoder_.reset(opus_decoder_create(kSampleRate, kChannels, &error));
        if (error != OPUS_OK)
            throw std::runtime_error(opus_strerror(error));
    }

    void push(RtpPacket packet, float volumeOfNewSpeaker, double now) {
        const std::lock_guard lock{mutex_};
        const auto speaker = packet.speaker.value_or(0);
        // Every connection has streams of its own, whose numbers begin anew: without the look at
        // the SSRC, somebody who already spoke on the last one would count as late for minutes.
        if (speaker != speaker_ || packet.screenSound != screen_ || packet.ssrc != ssrc_) {
            jitter_.reset();
            ssrc_ = packet.ssrc;
            speaker_ = speaker;
            screen_ = packet.screenSound;
            volume_ = volumeOfNewSpeaker;
            decoderStale_ = true;
            sequences_ = {};
            highest_.reset();
        }
        count(packet);
        lastPacketMs_ = now;
        whispering_ = packet.whispered;
        priority_ = packet.priority;
        jitter_.push(std::move(packet), now);
    }

    void setVolume(std::uint32_t speaker, bool screen, float volume) {
        const std::lock_guard lock{mutex_};
        if (speaker == speaker_ && screen == screen_)
            volume_ = volume;
    }

    /// Who is speaking here. Not for the sound of a screen.
    std::optional<AudioEngine::Speaker> speaker(double now) const {
        const std::lock_guard lock{mutex_};
        if (speaker_ == 0 || screen_ || now - lastPacketMs_ > kSpeakerTimeoutMs)
            return std::nullopt;
        return AudioEngine::Speaker{speaker_, whispering_, priority_, jitter_.stats()};
    }

    /// Whether somebody speaks here with priority now, and we hear them.
    bool speaksWithPriority(double now) const {
        const std::lock_guard lock{mutex_};
        return priority_ && volume_ > 0 && speaker_ != 0 && !screen_ && now - lastPacketMs_ <= kSpeakerTimeoutMs;
    }

    /// Not turned down for somebody with priority: they themselves, and whispers.
    bool keepsVolume() const {
        const std::lock_guard lock{mutex_};
        return !screen_ && (priority_ || whispering_);
    }

    /// Adds what arrived and what was lost in between to the totals.
    void addTraffic(AudioEngine::Traffic& traffic) const {
        const std::lock_guard lock{mutex_};
        traffic.received += received_;
        traffic.lost += lost_;
    }

    /// Adds to `out`, which has `channels` interleaved channels: one or two. `ducking` is where
    /// the volume is to go, gradually: 1, or less while somebody else speaks with priority.
    void mixInto(std::span<float> out, std::size_t channels, double now, float ducking) {
        constexpr float step = (1 - kPriorityDucking) / kDuckingRampSamples;
        while (!out.empty()) {
            if (position_ == available_ && !decodeNext(now)) {
                ducking_ = ducking;  // Whoever starts next starts at the right volume.
                return;
            }
            const auto frames = std::min(out.size() / channels, (available_ - position_) / kChannels);
            const float* in = pcm_.data() + position_;
            for (std::size_t i = 0; i < frames; ++i) {
                ducking_ += std::clamp(ducking - ducking_, -step, step);
                const float volume = frameVolume_ * ducking_;
                if (channels == kChannels) {
                    out[2 * i] += in[2 * i] * volume;
                    out[2 * i + 1] += in[2 * i + 1] * volume;
                } else {
                    out[i] += (in[2 * i] + in[2 * i + 1]) * 0.5f * volume;
                }
            }
            position_ += frames * kChannels;
            out = out.subspan(frames * channels);
        }
    }

private:
    void count(const RtpPacket& packet) {
        const auto at = sequences_.unwrap(packet.sequence);
        ++received_;
        if (highest_ && at > *highest_) {
            const auto gap = at - *highest_ - 1;
            // A new talkspurt follows a pause, in which nothing was sent.
            if (gap > 0 && gap <= kMaxCountedGap && !packet.marker)
                lost_ += static_cast<std::uint64_t>(gap);
        } else if (highest_ && at < *highest_ && *highest_ - at <= kMaxCountedGap && lost_ > 0) {
            --lost_;  // Late, but there after all.
        }
        if (!highest_ || at > *highest_)
            highest_ = at;
    }

    bool decodeNext(double now) {
        JitterBuffer::Frame frame;
        bool stale = false;
        {
            const std::lock_guard lock{mutex_};
            frame = jitter_.pop(now, frameSamples_ * 1000.0 / kSampleRate);
            stale = std::exchange(decoderStale_, false);
            frameVolume_ = volume_;
        }
        if (stale)
            opus_decoder_ctl(decoder_.get(), OPUS_RESET_STATE);
        if (frame.result == JitterBuffer::Result::Silence)
            return false;

        const bool lost = frame.result == JitterBuffer::Result::Lost;
        const auto* data = frame.payload.empty() ? nullptr : frame.payload.data();
        const auto size = static_cast<opus_int32>(frame.payload.size());
        const int capacity = lost ? frameSamples_ : kMaxFrameSamples;
        int samples = opus_decode_float(decoder_.get(), data, size, pcm_.data(), capacity,
                                        lost && data != nullptr ? 1 : 0);
        // Counted per channel from here on.
        if (samples <= 0) {  // Corrupt packet: treat it as lost.
            samples = opus_decode_float(decoder_.get(), nullptr, 0, pcm_.data(), frameSamples_, 0);
            if (samples <= 0)
                return false;
        }
        frameSamples_ = samples;
        position_ = 0;
        available_ = static_cast<std::size_t>(samples) * kChannels;
        if (frame.hurry)
            available_ = shorten(std::span{pcm_}.first(available_), kChannels);
        return true;
    }

    mutable std::mutex mutex_;  // Held only for moments, never while decoding.
    SequenceUnwrapper sequences_;
    std::optional<std::int64_t> highest_;
    std::uint64_t received_ = 0;
    std::uint64_t lost_ = 0;
    JitterBuffer jitter_;
    std::uint32_t speaker_ = 0;
    std::uint32_t ssrc_ = 0;
    bool screen_ = false;
    float volume_ = 1;
    double lastPacketMs_ = 0;
    bool whispering_ = false;
    bool priority_ = false;
    bool decoderStale_ = false;

    // Audio thread only.
    std::unique_ptr<OpusDecoder, DecoderDeleter> decoder_;
    std::array<float, kMaxFrameSamples * kChannels> pcm_{};
    std::size_t position_ = 0;
    std::size_t available_ = 0;
    int frameSamples_ = kSampleRate / 50;
    float frameVolume_ = 1;
    float ducking_ = 1;
};

}  // namespace

struct AudioEngine::Impl {
    explicit Impl(const Config& c)
        : config{c},
          frameSamples{static_cast<std::size_t>(kSampleRate / 1000 * c.frameMs)},
          encoder{makeEncoder(c)},
          processor{c.processing},
          streams(std::max(c.slots, kMaxSlots) + kScreenSoundSlots),
          voiceStreams{std::max(c.slots, kMaxSlots)},
          slots{std::clamp<std::size_t>(c.slots, 1, voiceStreams)} {
        if (c.frameMs != 10 && c.frameMs != 20)
            throw std::invalid_argument("the frame duration must be 10 or 20 ms");
        if (!config.clock)
            config.clock = steadyClockMs;
        std::random_device random;
        ssrc = random() | 1;
        sequence = static_cast<std::uint16_t>(random() & 0x7fff);
        timestamp = random();
        encoderThread = std::jthread{[this](const std::stop_token& stop) { encodeLoop(stop); }};
    }

    ~Impl() {
        encoderThread.request_stop();
        captured.release();
    }

    struct Sound {
        std::vector<float> samples;
        float volume = 1;
        std::size_t at = 0;
        bool test = false;  ///< What the microphone test recorded.
    };

    void mixSounds(std::span<float> out, std::size_t channels) {
        // Never waits for long: play() only adds to the list.
        const std::lock_guard lock{soundsMutex};
        const float volume = outputVolume.load();
        for (auto& sound : sounds) {
            for (std::size_t i = 0; i + channels <= out.size() && sound.at < sound.samples.size(); i += channels) {
                const float sample = sound.samples[sound.at++] * sound.volume * volume;
                for (std::size_t c = 0; c < channels; ++c)
                    out[i + c] += sample;
            }
        }
        std::erase_if(sounds, [this](const Sound& s) {
            if (s.at < s.samples.size())
                return false;
            if (s.test)
                test = MicrophoneTest::Off;
            return true;
        });
    }

    /// Keeps a frame for the microphone test, and plays everything once there is enough.
    void record(std::span<const float> frame, float level) {
        const std::lock_guard lock{testMutex};
        if (test != MicrophoneTest::Recording)
            return;
        testDb = std::max(testDb.load(), level);
        recording.insert(recording.end(), frame.begin(), frame.end());
        if (recording.size() < static_cast<std::size_t>(kSampleRate) * kTestSeconds)
            return;
        // Soft at both ends, so that nothing clicks.
        constexpr std::size_t fade = kSampleRate / 100;
        for (std::size_t i = 0; i < fade; ++i) {
            const float volume = static_cast<float>(i) / fade;
            recording[i] *= volume;
            recording[recording.size() - 1 - i] *= volume;
        }
        const std::lock_guard soundsLock{soundsMutex};
        sounds.push_back({std::exchange(recording, {}), 1, 0, true});
        test = MicrophoneTest::Playing;
    }

    void stopTest() {
        const std::lock_guard lock{testMutex};
        const std::lock_guard soundsLock{soundsMutex};
        std::erase_if(sounds, [](const Sound& s) { return s.test; });
        recording = {};
        test = MicrophoneTest::Off;
    }

    /// A packet for `streams[stream]`, on the network thread.
    void receive(std::size_t stream, std::span<const std::byte> rtp);

    void render(std::span<float> out, std::size_t channels) {
        std::ranges::fill(out, 0.0f);
        const double now = config.clock();
        const bool priority = std::ranges::any_of(streams, [now](const Stream& s) { return s.speaksWithPriority(now); });
        for (auto& stream : streams)
            stream.mixInto(out, channels, now, priority && !stream.keepsVolume() ? kPriorityDucking : 1.0f);
        const float volume = deafened ? 0.0f : outputVolume.load();
        for (float& sample : out)
            sample *= volume;
        mixSounds(out, channels);
        const int frames = static_cast<int>(out.size() / channels);
        opus_pcm_soft_clip(out.data(), frames, static_cast<int>(channels), softClipState.data());

        // Echo cancellation compares the microphone with what is played, in mono.
        for (std::size_t i = 0; i + channels <= out.size(); i += channels) {
            float sample = 0;
            for (std::size_t c = 0; c < channels; ++c)
                sample += out[i + c];
            played[playedCount++] = sample / static_cast<float>(channels);
            if (playedCount == played.size()) {
                processor.playback(played);
                playedCount = 0;
            }
        }
    }

    void encodeLoop(const std::stop_token& stop) {
        std::vector<float> frame(frameSamples);
        while (!stop.stop_requested()) {
            captured.acquire();
            while (!stop.stop_requested() && microphone.read(frame))
                processFrame(frame);
        }
    }

    void processFrame(std::vector<float>& frame) {
        VoiceGate::Settings settings;
        {
            const std::lock_guard lock{settingsMutex};
            settings = gateSettings;
        }
        const float gain = microphoneGain;
        for (float& sample : frame)
            sample *= gain;
        // The level before the volume is evened out, which would raise the background as well.
        double energy = 0;
        for (std::size_t i = 0; i < frame.size(); i += VoiceProcessor::kBlock)
            energy += processor.capture(std::span{frame}.subspan(i).first<VoiceProcessor::kBlock>());
        for (float& sample : frame)
            sample = std::clamp(sample, -1.0f, 1.0f);
        const float level = levelDb(energy, frame.size());
        microphoneDb = level;

        const bool testing = test != MicrophoneTest::Off;
        if (testing)
            record(frame, level);
        chooseAudience();
        // What was said for the test, or played by it, may still be on its way from the sound card.
        if (std::exchange(wasTesting, testing) && !testing)
            guardMs = std::max(guardMs, kWhisperGuardMs);
        // Whispering goes first; it may still be ending.
        const bool priority = priorityHeld && !audience && !wanted;
        if (audience || priority || guardMs > 0)
            gate.close();
        const bool silenced =
            testing || muted || deafened || audience != wanted || audience == kNobody || guardMs > 0;
        const bool open =
            (audience || priority || gate.update(level, config.frameMs, settings, pushToTalk)) && !silenced;
        guardMs = std::max(0, guardMs - config.frameMs);
        noticeTalking(level, settings);
        transmitting = open;
        // The microphone was changed, or gone for a moment. The time goes on all the same, and what
        // comes now begins anew: receivers would take it for late packets otherwise.
        const double now = config.clock();
        const double before = lastFrameMs.exchange(now);
        const bool paused = before > 0 && now - before > kPauseMs;
        if (paused) {
            const auto frames = static_cast<std::uint32_t>((now - before) / config.frameMs);
            timestamp += frames * static_cast<std::uint32_t>(frameSamples);
        }
        whispering = open && audience;
        prioritySpeaking = open && priority;
        // The end of it as well, so that the others come back up gently.
        if (open)
            withPriority = priority;
        const bool starting = open && (tail == 0 || paused);
        const bool send = open || tail > 0;
        if (open) {
            tail = 2;
        } else if (tail > 0) {
            // End on a faded and a silent frame. Receivers extrapolate what they
            // heard last, and that must not be half a syllable.
            const bool fade = tail == 2 && !silenced;
            for (std::size_t i = 0; i < frame.size(); ++i)
                frame[i] *= fade ? 1 - static_cast<float>(i) / static_cast<float>(frame.size()) : 0;
            --tail;
        }
        if (send)
            encodeAndSend(frame, starting);
        timestamp += static_cast<std::uint32_t>(frameSamples);
    }

    /// Speech is loud for much of the time, while keys and clicks are loud only for moments.
    void noticeTalking(float level, const VoiceGate::Settings& settings) {
        const bool tries = settings.mode == TransmitMode::PushToTalk
                               ? pushToTalk || whisperHeld || priorityHeld
                               : level >= settings.thresholdDb;
        if (wasTesting || (!muted && !deafened))
            unheardMs = 0;
        else if (tries)
            unheardMs = std::min(unheardMs + config.frameMs, 2.0 * kUnheardMs);
        else
            unheardMs = std::max(unheardMs - config.frameMs / 4.0, 0.0);
        talkingWhileMuted = unheardMs >= kUnheardMs;
    }

    /// Nothing that was recorded for one audience may reach another. What is running ends with
    /// silence for those who heard it, and only then others take over.
    void chooseAudience() {
        const Audience next = whisperHeld ? Audience{whisperTarget} : std::nullopt;
        if (next != wanted) {
            wanted = next;
            if (audience)
                guardMs = kWhisperGuardMs;
        }
        if (tail == 0 && guardMs == 0 && audience != wanted) {
            audience = wanted;
            // Its memory of the last sounds would otherwise be in the next packets.
            opus_encoder_ctl(encoder.get(), OPUS_RESET_STATE);
        }
    }

    void encodeAndSend(const std::vector<float>& frame, bool starting) {
        RtpPacket packet;
        packet.payload.resize(kMaxPacketBytes);
        const int size = opus_encode_float(encoder.get(), frame.data(), static_cast<int>(frame.size()),
                                           packet.payload.data(), static_cast<opus_int32>(kMaxPacketBytes));
        if (size < 0)
            return;
        packet.payload.resize(static_cast<std::size_t>(size));
        packet.sequence = sequence++;
        packet.timestamp = timestamp;
        packet.ssrc = ssrc;
        packet.marker = starting;
        packet.whisperId = audience;
        if (!audience && withPriority)
            packet.whisperId = kPrioritySpeech;
        const std::lock_guard lock{sinkMutex};
        if (sink) {
            sink(serializeRtp(packet));
            ++sent;
        }
    }

    Config config;  // Not changed after construction.
    const std::size_t frameSamples;

    // Encoder thread only.
    std::unique_ptr<OpusEncoder, EncoderDeleter> encoder;
    VoiceGate gate;
    int tail = 0;
    /// The channel if empty, otherwise the whisper target.
    using Audience = std::optional<std::uint32_t>;
    static constexpr std::uint32_t kNobody = 0;
    Audience audience;
    Audience wanted;
    int guardMs = 0;
    bool wasTesting = false;
    static constexpr double kUnheardMs = 500;
    double unheardMs = 0;
    /// Whether what is sent is marked as spoken with priority.
    bool withPriority = false;
    std::uint16_t sequence = 0;
    std::uint32_t timestamp = 0;

    VoiceProcessor processor;
    // Audio thread only: collects what is played until it fills a block.
    std::array<float, VoiceProcessor::kBlock> played{};
    std::size_t playedCount = 0;

    std::uint32_t ssrc = 0;
    SampleRing microphone{kSampleRate / 5};
    std::counting_semaphore<> captured{0};

    std::mutex sinkMutex;
    std::atomic<std::uint64_t> sent{0};
    std::mutex reportMutex;
    std::optional<double> sentLoss;
    double reportedAt = 0;
    std::mutex testMutex;  // Locked before `soundsMutex` if both are.
    std::vector<float> recording;
    std::atomic<float> testDb{-120};
    std::atomic<MicrophoneTest> test{MicrophoneTest::Off};
    std::mutex soundsMutex;
    std::vector<Sound> sounds;
    PacketSink sink;
    std::mutex settingsMutex;
    VoiceGate::Settings gateSettings;
    std::atomic<bool> pushToTalk{false};
    std::atomic<bool> whisperHeld{false};
    std::atomic<std::uint32_t> whisperTarget{0};
    std::atomic<bool> priorityHeld{false};
    std::atomic<bool> prioritySpeaking{false};
    std::atomic<bool> muted{false};
    std::atomic<bool> deafened{false};
    std::atomic<bool> transmitting{false};
    std::atomic<double> lastFrameMs{0};  ///< When the microphone last gave something.
    std::atomic<bool> talkingWhileMuted{false};
    std::atomic<bool> whispering{false};
    std::atomic<float> microphoneGain{1};
    std::atomic<float> microphoneDb{-120};
    std::atomic<float> outputVolume{1};

    /// For voices first, then `kScreenSoundSlots` for the sound of screens.
    std::vector<Stream> streams;
    std::size_t voiceStreams;
    /// Those for voices offered to the server; the rest stay quiet.
    std::atomic<std::size_t> slots;
    std::mutex volumesMutex;
    std::unordered_map<std::uint32_t, float> volumes;
    std::unordered_map<std::uint32_t, float> screenVolumes;
    std::array<float, 2> softClipState{};

    std::jthread encoderThread;  // Last, so that it stops before anything it uses is gone.
};

AudioEngine::AudioEngine(const Config& config) : impl_{std::make_unique<Impl>(config)} {}
AudioEngine::~AudioEngine() = default;

void AudioEngine::capture(std::span<const float> samples) {
    impl_->microphone.write(samples);
    impl_->captured.release();
}

void AudioEngine::render(std::span<float> out) { impl_->render(out, 1); }
void AudioEngine::renderStereo(std::span<float> out) { impl_->render(out, 2); }

void AudioEngine::receive(std::size_t slot, std::span<const std::byte> rtp) {
    if (slot < impl_->voiceStreams)
        impl_->receive(slot, rtp);
}

void AudioEngine::receiveScreenSound(std::size_t index, std::span<const std::byte> rtp) {
    if (index < kScreenSoundSlots)
        impl_->receive(impl_->voiceStreams + index, rtp);
}

void AudioEngine::Impl::receive(std::size_t stream, std::span<const std::byte> rtp) {
    auto packet = parseRtp(rtp);
    if (!packet)
        return;
    float volume = 1;
    {
        const std::lock_guard lock{volumesMutex};
        const auto& table = packet->screenSound ? screenVolumes : volumes;
        if (const auto it = table.find(packet->speaker.value_or(0)); it != table.end())
            volume = it->second;
    }
    streams[stream].push(std::move(*packet), volume, config.clock());
}

void AudioEngine::receiveFeedback(std::span<const std::byte> rtcp) {
    const auto loss = reportedLoss(rtcp, impl_->ssrc);
    if (!loss)
        return;
    const std::lock_guard lock{impl_->reportMutex};
    impl_->sentLoss = loss;
    impl_->reportedAt = impl_->config.clock();
}

void AudioEngine::play(std::vector<float> sound, float volume) {
    const std::lock_guard lock{impl_->soundsMutex};
    // A few at once at most, so that a burst of events does not pile up.
    if (impl_->sounds.size() < 4)
        impl_->sounds.push_back({std::move(sound), volume});
}

void AudioEngine::startMicrophoneTest() {
    impl_->stopTest();
    const std::lock_guard lock{impl_->testMutex};
    impl_->recording.reserve(static_cast<std::size_t>(kSampleRate) * (kTestSeconds + 1));
    impl_->testDb = -120;
    impl_->test = MicrophoneTest::Recording;
}

void AudioEngine::stopMicrophoneTest() { impl_->stopTest(); }
AudioEngine::MicrophoneTest AudioEngine::microphoneTest() const { return impl_->test; }
float AudioEngine::microphoneTestDb() const { return impl_->testDb; }

void AudioEngine::setSink(PacketSink sink) {
    const std::lock_guard lock{impl_->sinkMutex};
    impl_->sink = std::move(sink);
}

void AudioEngine::setProcessing(const VoiceProcessor::Settings& settings) {
    impl_->processor.configure(settings);
}

void AudioEngine::setGate(const VoiceGate::Settings& settings) {
    const std::lock_guard lock{impl_->settingsMutex};
    impl_->gateSettings = settings;
}

void AudioEngine::setPushToTalk(bool held) { impl_->pushToTalk = held; }
void AudioEngine::setWhispering(bool held) { impl_->whisperHeld = held; }
void AudioEngine::setWhisperTarget(std::uint32_t id) { impl_->whisperTarget = id; }
void AudioEngine::setPrioritySpeaking(bool held) { impl_->priorityHeld = held; }
void AudioEngine::setMuted(bool muted) { impl_->muted = muted; }
void AudioEngine::setDeafened(bool deafened) { impl_->deafened = deafened; }
void AudioEngine::setMicrophoneGain(float gain) { impl_->microphoneGain = gain; }
void AudioEngine::setOutputVolume(float volume) { impl_->outputVolume = volume; }

void AudioEngine::setUserVolume(std::uint32_t sessionId, float volume) {
    {
        const std::lock_guard lock{impl_->volumesMutex};
        impl_->volumes[sessionId] = volume;
    }
    for (auto& stream : impl_->streams)
        stream.setVolume(sessionId, false, volume);
}

void AudioEngine::setScreenVolume(std::uint32_t sessionId, float volume) {
    {
        const std::lock_guard lock{impl_->volumesMutex};
        impl_->screenVolumes[sessionId] = volume;
    }
    for (auto& stream : impl_->streams)
        stream.setVolume(sessionId, true, volume);
}

void AudioEngine::setSlots(std::size_t slots) {
    impl_->slots = std::clamp<std::size_t>(slots, 1, impl_->voiceStreams);
}

std::size_t AudioEngine::slots() const { return impl_->slots; }
std::uint32_t AudioEngine::ssrc() const { return impl_->ssrc; }
bool AudioEngine::transmitting() const {
    // A microphone that is unplugged while somebody speaks gives nothing that could end it.
    return impl_->transmitting && impl_->config.clock() - impl_->lastFrameMs <= kMicrophoneGoneMs;
}
bool AudioEngine::talkingWhileMuted() const { return impl_->talkingWhileMuted; }
bool AudioEngine::whispering() const { return impl_->whispering; }
bool AudioEngine::prioritySpeaking() const { return impl_->prioritySpeaking; }
float AudioEngine::microphoneDb() const { return impl_->microphoneDb; }

AudioEngine::Traffic AudioEngine::traffic() const {
    Traffic traffic;
    for (const auto& stream : impl_->streams)
        stream.addTraffic(traffic);
    traffic.sent = impl_->sent;
    const std::lock_guard lock{impl_->reportMutex};
    if (impl_->sentLoss && impl_->config.clock() - impl_->reportedAt <= kReportValidMs)
        traffic.sentLoss = impl_->sentLoss;
    return traffic;
}

std::vector<AudioEngine::Speaker> AudioEngine::speakers() const {
    std::vector<Speaker> result;
    for (const auto& stream : impl_->streams)
        if (auto speaker = stream.speaker(impl_->config.clock()))
            result.push_back(*speaker);
    return result;
}

}  // namespace openspeak
