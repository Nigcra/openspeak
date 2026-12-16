#pragma once

#include <QElapsedTimer>
#include <QImage>
#include <QObject>
#include <QTimer>

#include <memory>
#include <vector>

#include "core/screen_engine.hpp"

class QCamera;
class QMediaCaptureSession;
class QVideoFrame;
class QVideoSink;

namespace openspeak::app {

/// Hands the pictures of a webcam to a ScreenEngine. With OPENSPEAK_TEST_CAMERA=1 there is
/// also a camera that shows a moving test picture, for tests and for computers without one.
class CameraCapture : public QObject {
    Q_OBJECT

public:
    struct Device {
        QString id;
        QString name;
    };
    /// The cameras of this computer, the system's default first.
    static std::vector<Device> devices();
    static constexpr const char* kTestDevice = "openspeak-test";

    explicit CameraCapture(ScreenEngine& engine, QObject* parent = nullptr);
    ~CameraCapture() override;

    /// With an empty `id`, or one that is not there any more, the system's default.
    void start(const QString& id);
    void stop();
    bool running() const { return running_; }

Q_SIGNALS:
    /// The camera could not be started, or went away.
    void failed(const QString& reason);
    /// A few times a second, so that the own picture can be shown too.
    void preview(const QImage& picture);

private:
    void onFrame(const QVideoFrame& frame);
    void deliver(const QImage& picture);
    void testPicture();

    ScreenEngine& engine_;
    bool running_ = false;
    std::unique_ptr<QCamera> camera_;
    std::unique_ptr<QMediaCaptureSession> session_;
    std::unique_ptr<QVideoSink> sink_;
    QTimer test_;
    int testFrame_ = 0;
    QElapsedTimer previewClock_;
};

}  // namespace openspeak::app
