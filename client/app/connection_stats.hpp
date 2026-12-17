#pragma once

#include <QObject>
#include <QTimer>

#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <string>

#include "core/audio_engine.hpp"
#include "core/video_codec.hpp"

namespace openspeak::app {

class Audio;
class Connection;

/// What went over the connection in one second.
struct TrafficSample {
    std::uint64_t voiceReceived = 0;
    std::uint64_t voiceLost = 0;
    /// As the server reported it; empty if it did not.
    std::optional<double> voiceSentLoss;
    double filesInBytesPerSecond = 0;
    double filesOutBytesPerSecond = 0;
    double screenKbps = 0;  ///< Our own screen, to the server.
    double cameraKbps = 0;  ///< Our own webcam.
    double videoInKbps = 0; ///< Screens and webcams of others.
};

/// How well the connection works, for the colour of its symbol.
enum class LinkQuality { Unknown, Good, Fair, Poor };

/// Share of the packets lost: lost / (received + lost). Empty if nothing was expected.
std::optional<double> lossShare(std::uint64_t received, std::uint64_t lost);
/// Judges by the loss in both directions; the worse one counts.
LinkQuality judge(std::optional<double> lossIn, std::optional<double> lossOut);

/// Measures the connection once a second while online, and keeps the last minute.
class ConnectionStats : public QObject {
    Q_OBJECT

public:
    static constexpr std::size_t kHistory = 60;
    /// Seconds that the loss shown is averaged over.
    static constexpr std::size_t kLossWindow = 5;

    ConnectionStats(Connection& connection, Audio& audio, QObject* parent = nullptr);

    /// Where the time since the user last did something comes from.
    void setIdleSource(std::function<std::chrono::seconds()> idle) { idle_ = std::move(idle); }

    /// Oldest first.
    const std::deque<TrafficSample>& history() const { return history_; }
    /// Over the last few seconds in which somebody spoke; empty if nobody has in the last minute.
    std::optional<double> lossIn() const;
    /// As the server last reported it; empty if it did not lately.
    std::optional<double> lossOut() const;
    LinkQuality quality() const { return judge(lossIn(), lossOut()); }
    std::optional<std::chrono::seconds> idle() const;
    /// What encodes our screen and webcam: "VP9" or the graphics card's encoder; empty if nothing
    /// is being sent.
    std::string screenEncoder() const { return screenEncoder_; }
    std::string cameraEncoder() const { return cameraEncoder_; }
    VideoCodec screenCodec() const { return screenCodec_; }
    VideoCodec cameraCodec() const { return cameraCodec_; }

    /// Takes a measurement now. For tests; the timer calls it otherwise.
    void sample();

Q_SIGNALS:
    void updated();

private:
    void restart();

    Connection& connection_;
    Audio& audio_;
    QTimer timer_;
    std::function<std::chrono::seconds()> idle_;
    std::deque<TrafficSample> history_;

    // Of the measurement before.
    std::optional<AudioEngine::Traffic> voice_;
    std::uint64_t screenBytes_ = 0;
    std::uint64_t cameraBytes_ = 0;
    std::uint64_t videoInBytes_ = 0;
    std::chrono::steady_clock::time_point at_;
    bool first_ = true;

    std::string screenEncoder_;
    std::string cameraEncoder_;
    VideoCodec screenCodec_ = VideoCodec::Vp9;
    VideoCodec cameraCodec_ = VideoCodec::Vp9;
};

}  // namespace openspeak::app
