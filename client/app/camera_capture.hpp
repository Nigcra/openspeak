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
/// also a camera that shows a moving test picture, for tests and for computers without one; with
/// "silent" that one never shows anything.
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
    /// How the picture is turned before anybody sees it: `degrees` clockwise (0, 90, 180 or
    /// 270), then mirrored left to right. Applies at once, also while the camera is on.
    void setTurn(int degrees, bool mirror);
    /// How long a camera may take until its first picture.
    void setPatience(int milliseconds) { patience_.setInterval(milliseconds); }

Q_SIGNALS:
    /// The camera could not be started, or went away.
    void failed(const QString& reason);
    /// A few times a second, so that the own picture can be shown too.
    void preview(const QImage& picture);

private:
    void onFrame(const QVideoFrame& frame);
    void deliver(const QImage& original);
    void testPicture();
    void fail(unsigned run, const QString& reason);
    QImage turned(const QImage& picture) const;

    ScreenEngine& engine_;
    bool running_ = false;
    unsigned run_ = 0;  ///< Counts starts and stops, to tell apart what belongs to an earlier one.
    std::unique_ptr<QCamera> camera_;
    std::unique_ptr<QMediaCaptureSession> session_;
    std::unique_ptr<QVideoSink> sink_;
    QTimer test_;
    QTimer patience_;
    int testFrame_ = 0;
    int degrees_ = 0;
    bool mirror_ = false;
    QElapsedTimer previewClock_;
};

}  // namespace openspeak::app
