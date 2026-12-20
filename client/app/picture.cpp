#include "app/picture.hpp"

#include <exception>
#include <utility>

namespace openspeak::app {

Picture::Picture(VideoFrame frame) : size_{frame.width, frame.height}, frame_{std::move(frame)} {}

Picture::Picture(std::shared_ptr<const GpuFrame> card)
    : size_{card->width(), card->height()}, card_{std::move(card)} {}

const VideoFrame& Picture::frame() const {
    if (card_ && frame_.empty()) {
        try {
            frame_ = card_->read();
        } catch (const std::exception&) {
            // Stays empty.
        }
    }
    return frame_;
}

const QImage& Picture::image() const {
    const auto& decoded = frame();
    if (image_.isNull() && !decoded.empty()) {
        image_ = QImage{decoded.width, decoded.height, QImage::Format_RGB32};
        if (!image_.isNull())
            toBgra(decoded, image_.bits(), static_cast<std::size_t>(image_.bytesPerLine()));
    }
    return image_;
}

}  // namespace openspeak::app
