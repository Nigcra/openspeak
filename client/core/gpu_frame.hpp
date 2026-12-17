#pragma once

#include "core/video_frame.hpp"

namespace openspeak {

/// A picture that stays in the memory of the graphics card: converted like a VideoFrame and small
/// enough to be sent. What exactly it is only those know who make and encode it, on Windows
/// see gpu_frame_windows.hpp. May be used and let go of on any thread.
class GpuFrame {
public:
    virtual ~GpuFrame() = default;
    virtual int width() const = 0;
    virtual int height() const = 0;
    /// Copies it into ordinary memory, which is slow. Throws if the graphics card is gone.
    virtual VideoFrame read() const = 0;
};

}  // namespace openspeak
