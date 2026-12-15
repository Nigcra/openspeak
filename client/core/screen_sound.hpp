#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <vector>

namespace openspeak {

/// The sound of the own shared screen: stereo at 48 kHz, encoded with Opus for music and sent
/// in its own stream, which the server passes on to those who watch and want to hear it.
///
/// All methods may be called from any thread. `submit` encodes on the calling thread.
class ScreenSound {
public:
    using PacketSink = std::function<void(const std::vector<std::byte>&)>;
    static constexpr int kBitrate = 128000;

    ScreenSound();
    ~ScreenSound();
    ScreenSound(const ScreenSound&) = delete;
    ScreenSound& operator=(const ScreenSound&) = delete;

    std::uint32_t ssrc() const;
    void setSink(PacketSink sink);
    /// Sound is only sent while it is shared and somebody is watching.
    void setSharing(bool sharing);
    void setWatched(bool watched);
    bool wanted() const;
    /// Two interleaved channels, left first, in any amount.
    void submit(std::span<const float> stereo);
    std::uint64_t packetsSent() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace openspeak
