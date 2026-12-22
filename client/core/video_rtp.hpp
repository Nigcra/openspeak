#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <vector>

#include "core/rtp.hpp"
#include "core/video_codec.hpp"

namespace openspeak {

/// The NAL units of H.264 in Annex B, without their start codes, and none that is empty.
std::vector<std::span<const std::uint8_t>> nalUnits(std::span<const std::uint8_t> data);

using Packet = std::vector<std::byte>;

/// Splits encoded frames into RTP packets and keeps them for a while, in case some get lost.
class VideoPacketizer {
public:
    explicit VideoPacketizer(std::uint32_t ssrc);

    std::vector<Packet> split(const EncodedFrame& frame);

    struct Feedback {
        bool keyframeWanted = false;
        std::vector<Packet> missing;  ///< To be sent again.
        /// Share of packets lost recently, 0 to 1. What the server reports leaves out those that
        /// arrived when sent again, so this counts what it had to ask for as well.
        std::optional<double> loss;
    };
    /// What the server has to say about it (RTCP).
    Feedback feedback(std::span<const std::byte> control);

private:
    std::uint32_t ssrc_;
    std::uint16_t sequence_;
    std::vector<Packet> history_;  ///< By sequence number modulo its size.
    std::vector<bool> asked_;      ///< Whether the packet there was asked for already.
    std::size_t sentSince_ = 0, askedSince_ = 0;  ///< Since the loss was last worked out.
};

/// Puts the frames together again and asks for whatever is missing.
class VideoAssembler {
public:
    struct Frame {
        std::uint32_t sharer = 0;
        bool key = false;
        std::vector<std::uint8_t> data;  ///< For H.264 in Annex B.
        VideoCodec codec = VideoCodec::Vp9;
    };
    struct Result {
        std::vector<Frame> frames;    ///< Complete and in order.
        std::vector<Packet> control;  ///< To be sent to the server (RTCP).
    };

    /// `now` in milliseconds. Also does what has become due in the meantime.
    Result push(std::span<const std::byte> packet, double now);

    /// Skips everything until the next key frame and asks for one: after the decoder has
    /// failed, for example.
    void restart();

private:
    struct Part {
        std::uint32_t sharer = 0;
        std::uint8_t flags = 0;
        VideoCodec codec = VideoCodec::Vp9;
        std::vector<std::uint8_t> data;  ///< Of the frame, without what RTP added.
    };
    struct Gap {
        double since = 0;
        double asked = -1e9;
    };

    void assemble(Result& result);
    void askForMissing(Result& result, double now);

    SequenceUnwrapper unwrapper_;
    std::map<std::int64_t, Part> parts_;
    std::map<std::int64_t, Gap> gaps_;
    std::int64_t next_ = 0;  ///< Where the next frame begins.
    std::int64_t newest_ = 0;
    bool waiting_ = true;  ///< For a key frame.
    double askedForKey_ = -1e9;
    std::uint32_t ssrc_ = 0;  ///< Of the stream, not of the sharer.
};

}  // namespace openspeak
