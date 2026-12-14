#pragma once

#include <cstdint>
#include <map>
#include <vector>

#include "core/rtp.hpp"

namespace openspeak {

/// Reorders the packets of one stream and holds them back just long enough to
/// hide variations in network delay. The delay adapts to the observed jitter.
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
    };

    struct Stats {
        std::uint64_t received = 0;
        std::uint64_t lost = 0;
        std::uint64_t late = 0;
        std::uint64_t skipped = 0;
        double targetMs = 0;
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
    };

    void observeJitter(const RtpPacket& packet, double nowMs, bool newTalkspurt);
    double targetMs(double frameMs) const;

    std::map<std::int64_t, Entry> packets_;
    SequenceUnwrapper unwrapper_;
    std::int64_t next_ = 0;
    bool started_ = false;  ///< `next_` is valid.
    bool playing_ = false;
    int concealed_ = 0;
    double bufferingSince_ = 0;
    double excessMs_ = 0;

    double transitBase_ = 0;
    std::uint32_t lastTimestamp_ = 0;
    double mediaMs_ = 0;
    bool haveTransit_ = false;
    double jitterMs_ = 0;

    Stats stats_;
};

}  // namespace openspeak
