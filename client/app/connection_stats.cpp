#include "app/connection_stats.hpp"

#include <algorithm>

#include "app/audio.hpp"
#include "app/connection.hpp"

namespace openspeak::app {
namespace {

/// Loss up to this is hardly heard.
constexpr double kGoodLoss = 0.02;
/// From here on, words go missing.
constexpr double kPoorLoss = 0.10;

/// How much a counter went up; counters that started again count from zero.
std::uint64_t growth(std::uint64_t before, std::uint64_t now) { return now >= before ? now - before : now; }

}  // namespace

std::optional<double> lossShare(std::uint64_t received, std::uint64_t lost) {
    if (received + lost == 0)
        return std::nullopt;
    return static_cast<double>(lost) / static_cast<double>(received + lost);
}

LinkQuality judge(std::optional<double> lossIn, std::optional<double> lossOut) {
    if (!lossIn && !lossOut)
        return LinkQuality::Unknown;
    const double worst = std::max(lossIn.value_or(0), lossOut.value_or(0));
    return worst >= kPoorLoss ? LinkQuality::Poor : worst > kGoodLoss ? LinkQuality::Fair : LinkQuality::Good;
}

ConnectionStats::ConnectionStats(Connection& connection, Audio& audio, QObject* parent)
    : QObject{parent}, connection_{connection}, audio_{audio} {
    timer_.setInterval(1000);
    connect(&timer_, &QTimer::timeout, this, &ConnectionStats::sample);
    connect(&connection_, &Connection::stateChanged, this, &ConnectionStats::restart);
    restart();
}

void ConnectionStats::restart() {
    const bool online = connection_.state() == Connection::State::Online;
    if (online == timer_.isActive())
        return;
    history_.clear();
    voice_.reset();
    first_ = true;
    screenEncoder_.clear();
    cameraEncoder_.clear();
    if (online) {
        sample();  // Only to know where the counters start.
        timer_.start();
    } else {
        timer_.stop();
    }
    Q_EMIT updated();
}

void ConnectionStats::sample() {
    const auto now = std::chrono::steady_clock::now();
    const auto voice = audio_.engine().traffic();
    const auto screen = connection_.screen().stats();
    const auto camera = connection_.camera().stats();

    screenEncoder_ = connection_.sharing() ? screen.encoder : std::string{};
    screenCodec_ = screen.codec;
    cameraEncoder_ = connection_.cameraOn() ? camera.encoder : std::string{};
    cameraCodec_ = camera.codec;

    if (!first_) {
        const double seconds = std::max(0.001, std::chrono::duration<double>(now - at_).count());
        const auto kbps = [seconds](std::uint64_t before, std::uint64_t after) {
            return static_cast<double>(growth(before, after)) * 8 / 1000 / seconds;
        };
        TrafficSample s;
        if (voice_) {
            s.voiceReceived = growth(voice_->received, voice.received);
            s.voiceLost = growth(voice_->lost, voice.lost);
        }
        s.voiceSentLoss = voice.sentLoss;
        for (const auto& t : connection_.transfers())
            if (t.status == Transfer::Status::Running)
                (t.sending ? s.filesOutBytesPerSecond : s.filesInBytesPerSecond) += t.bytesPerSecond;
        s.screenKbps = connection_.sharing() ? kbps(screenBytes_, screen.bytesSent) : 0;
        s.cameraKbps = connection_.cameraOn() ? kbps(cameraBytes_, camera.bytesSent) : 0;
        s.videoInKbps = kbps(videoInBytes_, screen.bytesReceived);
        history_.push_back(s);
        while (history_.size() > kHistory)
            history_.pop_front();
    }
    first_ = false;
    at_ = now;
    voice_ = voice;
    screenBytes_ = screen.bytesSent;
    cameraBytes_ = camera.bytesSent;
    videoInBytes_ = screen.bytesReceived;
    Q_EMIT updated();
}

std::optional<double> ConnectionStats::lossIn() const {
    // The last seconds in which somebody spoke: in silence there is nothing to measure.
    std::uint64_t received = 0, lost = 0;
    std::size_t seconds = 0;
    for (auto it = history_.rbegin(); it != history_.rend() && seconds < kLossWindow; ++it) {
        if (it->voiceReceived + it->voiceLost == 0)
            continue;
        received += it->voiceReceived;
        lost += it->voiceLost;
        ++seconds;
    }
    return lossShare(received, lost);
}

std::optional<double> ConnectionStats::lossOut() const {
    return history_.empty() ? std::nullopt : history_.back().voiceSentLoss;
}

std::optional<std::chrono::seconds> ConnectionStats::idle() const {
    if (!idle_)
        return std::nullopt;
    return idle_();
}

}  // namespace openspeak::app
