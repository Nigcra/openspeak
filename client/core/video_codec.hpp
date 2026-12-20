#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "core/video_frame.hpp"

namespace openspeak {

enum class VideoCodec { Vp9, H264 };

struct EncodedFrame {
    std::vector<std::uint8_t> data;
    bool key = false;             ///< Can be decoded without the ones before.
    std::uint32_t timestamp = 0;  ///< 90 kHz
    VideoCodec codec = VideoCodec::Vp9;
};

/// VP9, tuned for the contents of screens.
class VideoEncoder {
public:
    VideoEncoder();
    ~VideoEncoder();
    VideoEncoder(const VideoEncoder&) = delete;
    VideoEncoder& operator=(const VideoEncoder&) = delete;

    void setTarget(int kbps, int fps);
    /// Frames may have any size, and a different one every time. Returns nothing if the
    /// encoder skips the frame to stay within the bitrate. `ms` has to increase.
    std::optional<EncodedFrame> encode(const VideoFrame& frame, std::int64_t ms, bool key);

    /// How much effort goes into each picture, from 5 (sharpest) to 9 (fastest). By itself the
    /// encoder takes the sharpest that keeps up with the frame rate, as far as the frame rate allows.
    int speed() const;
    /// A fixed one instead, for measuring. Nothing goes back to choosing by itself.
    void setSpeed(std::optional<int> speed);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

class VideoDecoder {
public:
    VideoDecoder();
    ~VideoDecoder();
    VideoDecoder(const VideoDecoder&) = delete;
    VideoDecoder& operator=(const VideoDecoder&) = delete;

    /// Returns nothing for broken data, after which only a key frame helps.
    std::optional<VideoFrame> decode(std::span<const std::uint8_t> data);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace openspeak
