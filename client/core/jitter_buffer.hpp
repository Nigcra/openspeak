#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <vector>

#include "core/rtp.hpp"

namespace openspeak {

/// Reorders the packets of one stream and holds them back just long enough to
/// hide variations in network delay. The delay adapts to the observed jitter.
///
/// All delays are relative to the fastest packet seen recently: a packet that took
/// as long as the fastest one has delay 0. Playing every packet at a delay no less
/// than that of the slowest one means none is missing when its turn comes.
///
/// Has no clock of its own: callers pass the time in milliseconds. Not thread safe.
class JitterBuffer {
public:
    enum class Result {
        Packet,   ///< `payload` is the next frame.
        Lost,     ///< The next frame is missing; `payload` is its successor (for FEC) or empty.
        Silence,  ///< Nothing is due; nobody is talking or the buffer is filling.
    };

    struct Frame {
        Result result = Result::Silence;
        std::vector<std::uint8_t> payload;
        /// Playback lags behind: play this frame in less time than it lasts, if possible.
        bool hurry = false;
    };

    struct Stats {
        std::uint64_t received = 0;
        std::uint64_t lost = 0;
        std::uint64_t late = 0;
        std::uint64_t skipped = 0;  ///< Frames discarded because far too many had piled up.
        double targetMs = 0;        ///< Delay the buffer aims for.
    };

    void push(RtpPacket packet, double nowMs);

    /// Call once per played frame of `frameMs`.
    Frame pop(double nowMs, double frameMs);

    /// Forgets everything. For when another speaker takes over the stream.
    void reset();

    Stats stats() const;

private:
    struct Entry {
        std::vector<std::uint8_t> payload;
        double mediaMs = 0;
    };

    /// Returns the position of the packet in the stream in milliseconds.
    double observe(const RtpPacket& packet, double nowMs);
    double delayOf(const Entry& entry, double nowMs) const;
    double targetMs(double frameMs) const;
    void advance(bool lost);

    std::map<std::int64_t, Entry> packets_;
    SequenceUnwrapper unwrapper_;
    std::optional<std::int64_t> next_;  ///< Unset until playback starts for the first time.
    bool playing_ = false;
    int concealed_ = 0;  ///< Frames extrapolated since the buffer ran dry.
    double excessMs_ = 0;
    double lossRate_ = 0;

    std::optional<std::uint32_t> lastTimestamp_;
    double mediaMs_ = 0;
    double fastest_ = 0;  ///< Arrival time minus stream position of the fastest packet.
    double jitterMs_ = 0;

    Stats stats_;
};

}  // namespace openspeak
