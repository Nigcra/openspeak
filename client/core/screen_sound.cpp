#include "core/screen_sound.hpp"

#include <opus.h>

#include <atomic>
#include <chrono>
#include <mutex>
#include <random>
#include <stdexcept>

#include "core/rtp.hpp"

namespace openspeak {
namespace {

using Clock = std::chrono::steady_clock;

constexpr int kChannels = 2;
constexpr int kFrameSamples = kSampleRate / 50;  // 20 ms
constexpr std::size_t kMaxPacketBytes = 1275;
/// After a pause this long, the next packet starts anew: programs often send nothing while
/// they are silent.
constexpr auto kPause = std::chrono::milliseconds{100};

struct EncoderDeleter {
    void operator()(OpusEncoder* e) const { opus_encoder_destroy(e); }
};

std::unique_ptr<OpusEncoder, EncoderDeleter> makeEncoder() {
    int error = OPUS_OK;
    std::unique_ptr<OpusEncoder, EncoderDeleter> encoder{
        opus_encoder_create(kSampleRate, kChannels, OPUS_APPLICATION_AUDIO, &error)};
    if (error != OPUS_OK)
        throw std::runtime_error(opus_strerror(error));
    auto* e = encoder.get();
    if (opus_encoder_ctl(e, OPUS_SET_BITRATE(ScreenSound::kBitrate)) != OPUS_OK ||
        opus_encoder_ctl(e, OPUS_SET_SIGNAL(OPUS_SIGNAL_MUSIC)) != OPUS_OK ||
        opus_encoder_ctl(e, OPUS_SET_INBAND_FEC(1)) != OPUS_OK ||
        opus_encoder_ctl(e, OPUS_SET_PACKET_LOSS_PERC(5)) != OPUS_OK)
        throw std::invalid_argument("unsupported Opus settings");
    return encoder;
}

}  // namespace

struct ScreenSound::Impl {
    Impl() {
        std::random_device random;
        ssrc = static_cast<std::uint32_t>(random()) | 1;
        sequence = static_cast<std::uint16_t>(random() & 0x7fff);
        timestamp = static_cast<std::uint32_t>(random());
    }

    void encode(std::span<const float> frame) {
        RtpPacket packet;
        packet.payload.resize(kMaxPacketBytes);
        const int size = opus_encode_float(encoder.get(), frame.data(), kFrameSamples, packet.payload.data(),
                                           static_cast<opus_int32>(kMaxPacketBytes));
        if (size < 0)
            return;
        packet.payload.resize(static_cast<std::size_t>(size));
        const auto now = Clock::now();
        const bool restart = last == Clock::time_point{} || now - last > kPause;
        if (restart && last != Clock::time_point{}) {
            // The clock runs on during the pause, as receivers expect.
            const auto paused = std::chrono::duration_cast<std::chrono::milliseconds>(now - last).count();
            timestamp += static_cast<std::uint32_t>(paused * (kSampleRate / 1000));
            opus_encoder_ctl(encoder.get(), OPUS_RESET_STATE);
        }
        last = now;
        packet.sequence = sequence++;
        packet.timestamp = timestamp;
        packet.ssrc = ssrc;
        packet.marker = restart;
        timestamp += kFrameSamples;
        const std::lock_guard lock{sinkMutex};
        if (sink) {
            sink(serializeRtp(packet));
            ++sent;
        }
    }

    std::uint32_t ssrc = 0;
    std::atomic<bool> sharing{false};
    std::atomic<bool> watched{false};
    std::atomic<std::uint64_t> sent{0};

    std::mutex sinkMutex;
    PacketSink sink;

    // Only while `encodeMutex` is held.
    std::mutex encodeMutex;
    std::unique_ptr<OpusEncoder, EncoderDeleter> encoder = makeEncoder();
    std::vector<float> pending;
    std::uint16_t sequence = 0;
    std::uint32_t timestamp = 0;
    Clock::time_point last;
};

ScreenSound::ScreenSound() : impl_{std::make_unique<Impl>()} {}
ScreenSound::~ScreenSound() = default;

std::uint32_t ScreenSound::ssrc() const { return impl_->ssrc; }

void ScreenSound::setSink(PacketSink sink) {
    const std::lock_guard lock{impl_->sinkMutex};
    impl_->sink = std::move(sink);
}

void ScreenSound::setSharing(bool sharing) {
    impl_->sharing = sharing;
    if (!sharing) {
        const std::lock_guard lock{impl_->encodeMutex};
        impl_->pending.clear();
    }
}

void ScreenSound::setWatched(bool watched) { impl_->watched = watched; }

bool ScreenSound::wanted() const { return impl_->sharing && impl_->watched; }

void ScreenSound::submit(std::span<const float> stereo) {
    if (!wanted())
        return;
    const std::lock_guard lock{impl_->encodeMutex};
    auto& pending = impl_->pending;
    constexpr std::size_t frame = static_cast<std::size_t>(kFrameSamples) * kChannels;
    pending.insert(pending.end(), stereo.begin(), stereo.end() - static_cast<std::ptrdiff_t>(stereo.size() % kChannels));
    std::size_t done = 0;
    for (; pending.size() - done >= frame; done += frame)
        impl_->encode(std::span{pending}.subspan(done, frame));
    pending.erase(pending.begin(), pending.begin() + static_cast<std::ptrdiff_t>(done));
}

std::uint64_t ScreenSound::packetsSent() const { return impl_->sent; }

}  // namespace openspeak
