#include "app/picture.hpp"

#include <utility>

namespace openspeak::app {

Picture::Picture(VideoFrame frame) : frame_{std::move(frame)} {}

const QImage& Picture::image() const {
    if (image_.isNull() && !frame_.empty()) {
        image_ = QImage{frame_.width, frame_.height, QImage::Format_RGB32};
        if (!image_.isNull())
            toBgra(frame_, image_.bits(), static_cast<std::size_t>(image_.bytesPerLine()));
    }
    return image_;
}

}  // namespace openspeak::app
