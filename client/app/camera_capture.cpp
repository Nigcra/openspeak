#include "app/camera_capture.hpp"

#include <QCamera>
#include <QCameraDevice>
#include <QMediaCaptureSession>
#include <QMediaDevices>
#include <QPainter>
#include <QTransform>
#include <QVideoFrame>
#include <QVideoSink>

#include "core/log.hpp"

namespace openspeak::app {
namespace {

bool silentCamera() { return qEnvironmentVariable("OPENSPEAK_TEST_CAMERA") == QStringLiteral("silent"); }
bool testCamera() {
    return qEnvironmentVariable("OPENSPEAK_TEST_CAMERA") == QStringLiteral("1") || silentCamera();
}

/// Some cameras need more than five seconds to wake up.
constexpr int kPatienceMs = 12000;

/// Pictures of the own camera shown in the window; more would only cost time.
constexpr int kPreviewMs = 100;

}  // namespace

std::vector<CameraCapture::Device> CameraCapture::devices() {
    std::vector<Device> result;
    const auto standard = QMediaDevices::defaultVideoInput();
    for (const auto& camera : QMediaDevices::videoInputs()) {
        Device device{QString::fromUtf8(camera.id()), camera.description()};
        if (camera == standard)
            result.insert(result.begin(), device);
        else
            result.push_back(device);
    }
    if (testCamera())
        result.push_back({QString::fromLatin1(kTestDevice), tr("Test picture")});
    return result;
}

CameraCapture::CameraCapture(ScreenEngine& engine, QObject* parent) : QObject{parent}, engine_{engine} {
    test_.setInterval(1000 / 15);
    connect(&test_, &QTimer::timeout, this, &CameraCapture::testPicture);
    // Some broken cameras, and some that another program uses, start without an error and then
    // deliver nothing.
    patience_.setSingleShot(true);
    patience_.setInterval(kPatienceMs);
    connect(&patience_, &QTimer::timeout, this, [this] {
        log::warning("camera: no picture has come");
        fail(run_, tr("The camera delivers no picture. Another program may be using it."));
    });
}

CameraCapture::~CameraCapture() { stop(); }

void CameraCapture::start(const QString& id) {
    stop();
    running_ = true;
    previewClock_.invalidate();
    const auto all = devices();
    const auto wanted = std::ranges::find_if(all, [&](const Device& d) { return d.id == id; });
    const auto chosen = wanted != all.end() ? wanted->id : all.empty() ? QString{} : all.front().id;
    if (chosen == QLatin1StringView{kTestDevice}) {
        log::info("camera: showing the test picture");
        patience_.start();
        if (!silentCamera())
            test_.start();
        return;
    }
    QCameraDevice device;
    for (const auto& camera : QMediaDevices::videoInputs())
        if (QString::fromUtf8(camera.id()) == chosen)
            device = camera;
    if (device.isNull()) {
        running_ = false;
        Q_EMIT failed(tr("No camera was found."));
        return;
    }
    camera_ = std::make_unique<QCamera>(device);
    // Not more than needed: 720p at about 30 pictures a second, if the camera offers it.
    QCameraFormat best;
    for (const auto& format : device.videoFormats()) {
        const auto size = format.resolution();
        if (size.width() > 1280 || size.height() > 720 || format.maxFrameRate() < 15)
            continue;
        if (best.isNull() || size.width() * size.height() > best.resolution().width() * best.resolution().height())
            best = format;
    }
    if (!best.isNull())
        camera_->setCameraFormat(best);
    session_ = std::make_unique<QMediaCaptureSession>();
    sink_ = std::make_unique<QVideoSink>();
    session_->setCamera(camera_.get());
    session_->setVideoSink(sink_.get());
    connect(sink_.get(), &QVideoSink::videoFrameChanged, this, &CameraCapture::onFrame);
    connect(camera_.get(), &QCamera::errorOccurred, this, [this](QCamera::Error error, const QString& text) {
        if (error == QCamera::NoError)
            return;
        log::warning("camera: " + text.toStdString());
        // Later, as the camera is still busy telling, and stopping deletes it.
        const auto reason = text.isEmpty() ? tr("The camera does not work.") : text;
        QMetaObject::invokeMethod(this, [this, reason, run = run_] { fail(run, reason); }, Qt::QueuedConnection);
    });
    log::info("camera: starting " + device.description().toStdString());
    patience_.start();
    camera_->start();
}

void CameraCapture::fail(unsigned run, const QString& reason) {
    if (run != run_)
        return;  // Stopped or started anew in the meantime.
    stop();
    Q_EMIT failed(reason);
}

void CameraCapture::stop() {
    ++run_;
    running_ = false;
    test_.stop();
    patience_.stop();
    if (camera_)
        camera_->stop();
    if (sink_)
        sink_->disconnect(this);
    session_.reset();
    sink_.reset();
    camera_.reset();
}

void CameraCapture::setTurn(int degrees, bool mirror) {
    degrees_ = ((degrees % 360) + 360) % 360 / 90 * 90;
    mirror_ = mirror;
    // The next picture shows it.
    previewClock_.invalidate();
}

QImage CameraCapture::turned(const QImage& picture) const {
    auto result = degrees_ == 0 ? picture : picture.transformed(QTransform{}.rotate(degrees_));
    if (mirror_)
        result = result.flipped(Qt::Horizontal);
    return result;
}

void CameraCapture::onFrame(const QVideoFrame& frame) {
    if (frame.isValid())
        patience_.stop();
    const bool previewDue = !previewClock_.isValid() || previewClock_.hasExpired(kPreviewMs);
    // Turning it into a picture costs time, which is only spent when somebody needs it.
    if (!running_ || !frame.isValid() || (!engine_.wanted() && !previewDue))
        return;
    deliver(frame.toImage());
}

void CameraCapture::deliver(const QImage& original) {
    if (original.isNull())
        return;
    patience_.stop();
    const auto picture = turned(original);
    // BGRA in memory, as the engine wants it.
    const auto bgra = picture.format() == QImage::Format_RGB32 || picture.format() == QImage::Format_ARGB32
                          ? picture
                          : picture.convertToFormat(QImage::Format_RGB32);
    if (engine_.wanted())
        engine_.submit(bgra.constBits(), static_cast<std::size_t>(bgra.bytesPerLine()), bgra.width(), bgra.height());
    if (!previewClock_.isValid() || previewClock_.hasExpired(kPreviewMs)) {
        previewClock_.start();
        // Also a camera turned on its side stays small.
        Q_EMIT preview(bgra.width() <= 320 && bgra.height() <= 320
                           ? bgra
                           : bgra.scaled(320, 320, Qt::KeepAspectRatio, Qt::SmoothTransformation));
    }
}

void CameraCapture::testPicture() {
    // Moves, so that every picture is new, and has a corner of its own colour, so that tests
    // can tell which way round it is.
    QImage picture{640, 360, QImage::Format_RGB32};
    const int step = testFrame_++;
    picture.fill(QColor::fromHsv((step * 3) % 360, 120, 200));
    QPainter painter{&picture};
    painter.fillRect(0, 0, 80, 80, QColor{255, 0, 0});
    painter.fillRect(40 + (step * 8) % 520, 140, 80, 80, Qt::white);
    painter.end();
    deliver(picture);
}

}  // namespace openspeak::app
