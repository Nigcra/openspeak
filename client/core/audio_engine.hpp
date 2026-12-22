#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "core/jitter_buffer.hpp"
#include "core/voice_gate.hpp"
#include "core/voice_processor.hpp"

namespace openspeak {

/// Everything between the sound card and the network: encoding the microphone,
/// and buffering, decoding and mixing the people talking. Audio is 48 kHz float, mono
/// except for what is played, which may be stereo: bots can play music. Knows nothing about devices or connections, so tests can drive it.
///
/// All methods may be called from any thread, except that `capture` and `render`
/// must each be called by one thread at a time.
class AudioEngine {
public:
    /// Receive streams there is room for, whatever `slots` says.
    static constexpr std::size_t kMaxSlots = 16;
    /// Streams for the sound of shared screens, apart from voices: one for each screen that
    /// can be watched at once.
    static constexpr std::size_t kScreenSoundSlots = 4;

    struct Config {
        int frameMs = 20;  ///< 10 or 20.
        int bitrate = 32000;
        bool dtx = false;
        /// Streams the server may use to deliver simultaneous speakers, see `setSlots`.
        std::size_t slots = 12;
        VoiceProcessor::Settings processing;
        /// Time in milliseconds, for tests that simulate it. Must be callable from any thread.
        std::function<double()> clock;
    };

    struct Speaker {
        std::uint32_t sessionId = 0;
        bool whispering = false;  ///< Only those the speaker has chosen hear it.
        bool priority = false;    ///< The others are turned down meanwhile.
        JitterBuffer::Stats stats;
    };

    /// Counted since the engine was made, for a display of the connection.
    struct Traffic {
        /// Voice packets that arrived, on all receive streams together.
        std::uint64_t received = 0;
        /// Those that did not arrive although later ones of the same speaker did. Pauses in
        /// talking do not count.
        std::uint64_t lost = 0;
        std::uint64_t sent = 0;
        /// Share of our voice lost on the way to the server, as the server last reported it.
        /// Empty if it has not done so lately.
        std::optional<double> sentLoss;
    };

    /// Receives finished RTP packets on the encoder thread.
    using PacketSink = std::function<void(std::vector<std::byte>)>;

    explicit AudioEngine(const Config& config);
    ~AudioEngine();
    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;

    /// Microphone samples. Never blocks.
    void capture(std::span<const float> samples);
    /// Produces the mix for the speakers, in mono.
    void render(std::span<float> out);
    /// The same with two interleaved channels, left first.
    void renderStereo(std::span<float> out);
    /// A packet that arrived on receive stream `slot`.
    void receive(std::size_t slot, std::span<const std::byte> rtp);
    /// A packet that arrived on stream `index` for the sound of screens.
    void receiveScreenSound(std::size_t index, std::span<const std::byte> rtp);
    /// RTCP that the server sent about our microphone.
    void receiveFeedback(std::span<const std::byte> rtcp);
    /// Plays a short sound at 48 kHz in mono on top of the voices, also while the sound is
    /// off for them, at `volume` times the output volume.
    void play(std::vector<float> sound, float volume);

    /// Lets people hear themselves: records the microphone for `kTestSeconds`, as others would
    /// get it, and then plays that once. Until it is over nothing is transmitted.
    enum class MicrophoneTest { Off, Recording, Playing };
    static constexpr int kTestSeconds = 5;
    void startMicrophoneTest();
    void stopMicrophoneTest();
    MicrophoneTest microphoneTest() const;
    /// The loudest moment of the last recording, measured like `microphoneDb`.
    float microphoneTestDb() const;

    void setSink(PacketSink sink);
    void setProcessing(const VoiceProcessor::Settings& settings);
    void setGate(const VoiceGate::Settings& settings);
    void setPushToTalk(bool held);
    /// While held, everything is transmitted, but only to those behind the whisper target.
    /// Without a target nobody hears it.
    void setWhispering(bool held);
    /// The id that marks whispered packets; 0 for none. Set by the session.
    void setWhisperTarget(std::uint32_t id);
    /// While held, everything is transmitted to the channel with priority: those who hear it
    /// hear the others turned down. Whispering goes first. Only for servers that allow it.
    void setPrioritySpeaking(bool held);
    void setMuted(bool muted);
    void setDeafened(bool deafened);
    void setMicrophoneGain(float gain);
    void setOutputVolume(float volume);
    void setUserVolume(std::uint32_t sessionId, float volume);
    /// The same for the sound of the screen that somebody shares.
    void setScreenVolume(std::uint32_t sessionId, float volume);

    /// How many receive streams to offer the server from the next connection on, at most
    /// `kMaxSlots`. Each is one more speaker heard at the same time.
    void setSlots(std::size_t slots);
    /// What to offer now.
    std::size_t slots() const;
    std::uint32_t ssrc() const;
    bool transmitting() const;
    /// Somebody talks into the microphone although it is off, for longer than a cough takes.
    bool talkingWhileMuted() const;
    /// Transmitting, and that as a whisper.
    bool whispering() const;
    /// Transmitting, and that with priority.
    bool prioritySpeaking() const;
    /// Level of the microphone after processing, which is what the voice gate looks at.
    float microphoneDb() const;
    /// People heard within the last moments.
    std::vector<Speaker> speakers() const;
    Traffic traffic() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace openspeak
