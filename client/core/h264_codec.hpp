#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>

#include "core/gpu_frame.hpp"
#include "core/video_codec.hpp"
#include "core/video_frame.hpp"

namespace openspeak {

/// H.264 from the graphics card, through Windows' Media Foundation. Elsewhere there is none.
/// Like VideoEncoder, but only to be used on the thread that created it.
class H264Encoder {
public:
    /// The graphics card's encoder, or nothing if there is none. `software` also allows
    /// Windows' own encoder on the processor, which is for tests: VP9 does better there.
    static std::unique_ptr<H264Encoder> create(bool software = false);
    ~H264Encoder();
    H264Encoder(const H264Encoder&) = delete;
    H264Encoder& operator=(const H264Encoder&) = delete;

    void setTarget(int kbps, int fps);
    /// Frames may have any size. Begins key frames with the parameter sets, each alone.
    /// Encoders of graphics cards may finish a picture only after the next one came: then this
    /// gives the oldest finished one, with its own time, and `more` the others, in order.
    std::optional<EncodedFrame> encode(const VideoFrame& frame, std::int64_t ms, bool key);
    /// The same with a picture that is on the graphics card already and stays there. Throws if the
    /// encoder cannot use it, as it may belong to another card: ordinary frames may work then.
    std::optional<EncodedFrame> encode(const std::shared_ptr<const GpuFrame>& frame, std::int64_t ms, bool key);
    /// Another finished picture that came out together with the last one, if any.
    std::optional<EncodedFrame> more();
    /// As the driver calls it, "NVIDIA H.264 Encoder MFT" for example.
    const std::string& name() const;

private:
    struct Impl;
    explicit H264Encoder(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

class H264Decoder {
public:
    /// Nothing where Windows cannot decode H.264, as in its "N" editions.
    static std::unique_ptr<H264Decoder> create();
    /// Whether `create` works here. Checked once.
    static bool available();
    ~H264Decoder();
    H264Decoder(const H264Decoder&) = delete;
    H264Decoder& operator=(const H264Decoder&) = delete;

    struct Result {
        bool ok = false;  ///< False for broken data, after which only a key frame helps.
        std::optional<VideoFrame> frame;
    };
    /// One frame in Annex B, with start codes.
    Result decode(std::span<const std::uint8_t> data);

private:
    struct Impl;
    explicit H264Decoder(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

}  // namespace openspeak
