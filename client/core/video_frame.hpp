#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace openspeak {

/// A picture as video codecs use it: full brightness, and color at half the resolution
/// (I420, BT.709, limited range). Width and height are even, rows follow without gaps.
struct VideoFrame {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> y, u, v;

    VideoFrame() = default;
    VideoFrame(int width, int height);
    bool empty() const { return width == 0; }
};

/// Converts 32 bits per pixel with blue first, as screens deliver it, and makes the picture
/// smaller if it does not fit into `maxWidth` x `maxHeight`, in either orientation.
VideoFrame fromBgra(const std::uint8_t* pixels, std::size_t stride, int width, int height,
                    int maxWidth, int maxHeight);

/// The other way round, with opaque pixels.
void toBgra(const VideoFrame& frame, std::uint8_t* pixels, std::size_t stride);

}  // namespace openspeak
