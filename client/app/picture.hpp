#pragma once

#include <QImage>
#include <QSize>

#include <memory>

#include "core/video_frame.hpp"

namespace openspeak::app {

/// A picture of a screen as it was decoded, shared by everything that shows it. It is converted
/// for drawing only by whoever draws it: on the graphics card, or here into an ordinary image.
class Picture {
public:
    explicit Picture(VideoFrame frame);

    QSize size() const { return {frame_.width, frame_.height}; }
    const VideoFrame& frame() const { return frame_; }
    /// As an ordinary image, made the first time it is asked for, which takes time: for drawing
    /// without the graphics card, for webcams, and for tests. Not for several threads at once.
    const QImage& image() const;

private:
    VideoFrame frame_;
    mutable QImage image_;
};

using SharedPicture = std::shared_ptr<const Picture>;

}  // namespace openspeak::app
