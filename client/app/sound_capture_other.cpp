#include "app/sound_capture.hpp"

#include <QTimer>

namespace openspeak::app {

struct SoundCapture::Impl {};

SoundCapture::SoundCapture(ScreenSound& sound, QObject* parent) : QObject{parent}, sound_{sound} {}
SoundCapture::~SoundCapture() = default;

void SoundCapture::start(const ScreenCapture::Source&) {
    QTimer::singleShot(0, this, [this] { Q_EMIT failed(tr("Sharing sound works only on Windows so far.")); });
}

void SoundCapture::stop() {}
bool SoundCapture::running() const { return false; }

}  // namespace openspeak::app
