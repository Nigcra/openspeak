// Qt Multimedia, for everything but Windows.

#include <QCapturableWindow>
#include <QCursor>
#include <QGuiApplication>
#include <QImage>
#include <QMediaCaptureSession>
#include <QPainter>
#include <QPainterPath>
#include <QScreenCapture>
#include <QTimer>
#include <QVideoFrame>
#include <QVideoSink>
#include <QWindowCapture>

#include <algorithm>
#include <chrono>
#include <mutex>
#include <optional>
#include <thread>

#include "app/screen_capture.hpp"

namespace openspeak::app {
namespace {

using Clock = std::chrono::steady_clock;

/// A picture that has not changed is passed on this often, for those who begin to watch.
constexpr std::chrono::milliseconds kRepeat{250};

void drawPointer(QImage& image, QPoint at, qreal scale) {
    QPainterPath arrow;
    arrow.addPolygon(QPolygonF{QList<QPointF>{
        {0, 0}, {0, 17}, {4, 13.2}, {6.7, 19.5}, {9.3, 18.4}, {6.7, 12.2}, {12, 12.2}}});
    arrow.closeSubpath();
    QPainter painter{&image};
    painter.setRenderHint(QPainter::Antialiasing);
    painter.translate(at);
    painter.scale(scale, scale);
    painter.setPen(QPen{Qt::black, 1.2});
    painter.setBrush(Qt::white);
    painter.drawPath(arrow);
}

}  // namespace

struct ScreenCapture::Platform {
    explicit Platform(ScreenEngine& e) : engine{e} {}

    void run(const std::stop_token& stop, int fps);
    void submit(QVideoFrame frame, std::optional<QPoint> pointer);

    ScreenEngine& engine;
    QMediaCaptureSession session;
    QScreenCapture screen;
    QWindowCapture window;
    QVideoSink sink;

    QPointer<QScreen> shown;
    QTimer pointerTimer;
    qreal pointerScale = 1;

    std::mutex mutex;
    QVideoFrame latest;
    /// In pixels of the picture, if it has to be drawn into it.
    std::optional<QPoint> pointer;

    std::jthread worker;
};

QList<ScreenCapture::Source> ScreenCapture::windows() {
    QList<Source> result;
    for (const auto& window : QWindowCapture::capturableWindows())
        if (window.isValid() && !window.description().trimmed().isEmpty())
            result.append({window.description().trimmed(), {}, window});
    return result;
}

std::optional<ScreenCapture::Source> ScreenCapture::inFront(const std::any&) { return std::nullopt; }

bool ScreenCapture::same(const Source& a, const Source& b) {
    if (a.screen || b.screen)
        return a.screen == b.screen;
    const auto *one = std::any_cast<QCapturableWindow>(&a.window), *other = std::any_cast<QCapturableWindow>(&b.window);
    return one && other && *one == *other;
}

ScreenCapture::ScreenCapture(ScreenEngine& engine, QObject* parent)
    : QObject{parent}, engine_{engine}, platform_{std::make_unique<Platform>(engine)} {
    auto& p = *platform_;
    p.session.setVideoSink(&p.sink);
    // Frames may arrive on a thread of their own.
    connect(
        &p.sink, &QVideoSink::videoFrameChanged, this,
        [&p](const QVideoFrame& frame) {
            const std::lock_guard lock{p.mutex};
            p.latest = frame;
        },
        Qt::DirectConnection);
    connect(&p.screen, &QScreenCapture::errorOccurred, this,
            [this](QScreenCapture::Error error, const QString& reason) {
                if (error != QScreenCapture::NoError)
                    fail(run_, reason);
            });
    connect(&p.window, &QWindowCapture::errorOccurred, this,
            [this, &p](QWindowCapture::Error error, const QString& reason) {
                if (error != QWindowCapture::NoError)
                    fail(run_, p.window.window().isValid() ? reason : QString{});
            });
    // Pictures of whole screens come without the pointer.
    connect(&p.pointerTimer, &QTimer::timeout, this, [&p] {
        std::optional<QPoint> pointer;
        const auto position = QCursor::pos();
        if (p.shown && p.shown->geometry().contains(position))
            pointer = (position - p.shown->geometry().topLeft()) * p.shown->devicePixelRatio();
        const std::lock_guard lock{p.mutex};
        p.pointer = pointer;
    });
}

ScreenCapture::~ScreenCapture() { stop(); }

void ScreenCapture::start(const Source& source, int fps) {
    stop();
    running_ = true;
    ++run_;
    auto& p = *platform_;
    p.worker = std::jthread{[&p, fps](const std::stop_token& stop) { p.run(stop, fps); }};
    if (source.screen) {
        p.shown = source.screen;
        p.pointerScale = p.shown->devicePixelRatio();
        p.session.setScreenCapture(&p.screen);
        p.screen.setScreen(source.screen);
        p.screen.start();
        // Wayland does not tell where the pointer is.
        if (!QGuiApplication::platformName().startsWith(QStringLiteral("wayland")))
            p.pointerTimer.start(1000 / fps);
    } else if (const auto* window = std::any_cast<QCapturableWindow>(&source.window)) {
        p.session.setWindowCapture(&p.window);
        p.window.setWindow(*window);
        p.window.start();
    } else {
        fail(run_);
    }
}

void ScreenCapture::stop() {
    running_ = false;
    auto& p = *platform_;
    p.worker = {};  // Waits for it.
    p.pointerTimer.stop();
    p.shown.clear();
    p.screen.stop();
    p.window.stop();
    p.session.setScreenCapture(nullptr);
    p.session.setWindowCapture(nullptr);
    const std::lock_guard lock{p.mutex};
    p.latest = {};
    p.pointer.reset();
}

void ScreenCapture::Platform::run(const std::stop_token& stop, int fps) {
    const std::chrono::microseconds interval{1'000'000 / fps};
    QVideoFrame last;
    std::optional<QPoint> lastPointer;
    Clock::time_point submitted;
    auto next = Clock::now();
    while (!stop.stop_requested()) {
        next = std::max(next + interval, Clock::now());
        std::this_thread::sleep_until(next);
        if (!engine.wanted()) {
            last = {};
            continue;
        }
        QVideoFrame frame;
        std::optional<QPoint> at;
        {
            const std::lock_guard lock{mutex};
            frame = latest;
            at = pointer;
        }
        const auto now = Clock::now();
        if (!frame.isValid() || (frame == last && at == lastPointer && now - submitted < kRepeat))
            continue;
        last = frame;
        lastPointer = at;
        submitted = now;
        submit(frame, at);
    }
}

void ScreenCapture::Platform::submit(QVideoFrame frame, std::optional<QPoint> at) {
    const auto format = frame.pixelFormat();
    const bool direct = format == QVideoFrameFormat::Format_BGRA8888 ||
                        format == QVideoFrameFormat::Format_BGRA8888_Premultiplied ||
                        format == QVideoFrameFormat::Format_BGRX8888;
    const bool mapped = direct && frame.map(QVideoFrame::ReadOnly);
    {
        QImage image = mapped ? QImage{static_cast<const QVideoFrame&>(frame).bits(0), frame.width(),
                                       frame.height(), frame.bytesPerLine(0), QImage::Format_RGB32}
                              : frame.toImage().convertToFormat(QImage::Format_RGB32);
        if (at)
            drawPointer(image, *at, pointerScale);  // Copies what is read-only.
        if (!image.isNull())
            engine.submit(image.constBits(), static_cast<std::size_t>(image.bytesPerLine()),
                          image.width(), image.height());
    }
    if (mapped)
        frame.unmap();
}

}  // namespace openspeak::app
