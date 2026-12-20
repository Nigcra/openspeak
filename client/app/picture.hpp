#pragma once

#include <QImage>
#include <QSize>

#include <memory>

#include "core/gpu_frame.hpp"
#include "core/video_frame.hpp"

namespace openspeak::app {

/// A picture of a screen as it was decoded, shared by everything that shows it. It is converted
/// for drawing only by whoever draws it: on the graphics card, or here into an ordinary image.
class Picture {
public:
    explicit Picture(VideoFrame frame);
    /// One that the graphics card decoded and that stays there.
    explicit Picture(std::shared_ptr<const GpuFrame> card);

    QSize size() const { return size_; }
    /// Where it is on the graphics card, if it is; see gpu_frame_windows.hpp for what it is.
    const std::shared_ptr<const GpuFrame>& card() const { return card_; }
    /// For one on the graphics card read from there the first time, which is slow; empty if the
    /// graphics card is gone. Not for several threads at once.
    const VideoFrame& frame() const;
    /// As an ordinary image, made the first time it is asked for, which takes time: for drawing
    /// without the graphics card, for webcams, and for tests. Not for several threads at once.
    const QImage& image() const;

private:
    QSize size_;
    std::shared_ptr<const GpuFrame> card_;
    mutable VideoFrame frame_;
    mutable QImage image_;
};

using SharedPicture = std::shared_ptr<const Picture>;

}  // namespace openspeak::app
