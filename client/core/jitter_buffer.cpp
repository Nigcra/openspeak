#include "core/jitter_buffer.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace openspeak {
namespace {

constexpr double kMaxTargetMs = 200;
constexpr double kInitialJitterMs = 10;
/// Share of the peak jitter forgotten with every packet: halves in about 7 s.
constexpr double kJitterDecay = 0.002;
/// How quickly the baseline follows a path that became slower, or clock drift.
constexpr double kBaseDrift = 0.002;
/// Frames to extrapolate when the buffer runs dry before going silent.
constexpr int kMaxConceal = 3;
/// Too much must be buffered for this long before a frame is dropped.
constexpr double kExcessPatienceMs = 500;
constexpr std::size_t kMaxPackets = 100;

}  // namespace

void JitterBuffer::push(RtpPacket packet, double nowMs) {
    ++stats_.received;
    const auto sequence = unwrapper_.unwrap(packet.sequence);
    observeJitter(packet, nowMs, packet.marker);

    if (started_ && sequence < next_) {
        ++stats_.late;
        return;
    }
    if (packets_.empty() && !playing_)
        bufferingSince_ = nowMs;
    packets_.try_emplace(sequence, Entry{std::move(packet.payload)});
    if (packets_.size() > kMaxPackets) {
        packets_.erase(packets_.begin());
        ++stats_.skipped;
    }
}

JitterBuffer::Frame JitterBuffer::pop(double nowMs, double frameMs) {
    const double target = targetMs(frameMs);

    if (!playing_) {
        if (packets_.empty() || nowMs - bufferingSince_ < target - frameMs)
            return {};
        playing_ = true;
        started_ = true;
        concealed_ = 0;
        excessMs_ = 0;
        next_ = packets_.begin()->first;
    }

    if (packets_.empty()) {
        // Either the speaker stopped or packets are delayed. `next_` stays put, so
        // delayed packets still get played and the delay grows by what was concealed.
        if (concealed_++ < kMaxConceal)
            return {Result::Lost, {}};
        playing_ = false;
        return {};
    }
    concealed_ = 0;

    const double bufferedMs = static_cast<double>(packets_.size()) * frameMs;
    excessMs_ = bufferedMs > target + 1.5 * frameMs ? excessMs_ + frameMs : 0;
    if (excessMs_ > kExcessPatienceMs) {
        excessMs_ = 0;
        ++stats_.skipped;
        if (packets_.begin()->first == next_)
            packets_.erase(packets_.begin());
        ++next_;
    }

    const auto first = packets_.begin();
    if (first->first == next_) {
        ++next_;
        return {Result::Packet, std::move(packets_.extract(first).mapped().payload)};
    }
    ++stats_.lost;
    ++next_;
    if (first->first == next_)
        return {Result::Lost, first->second.payload};
    // A long gap is a pause in transmission, not something to conceal frame by frame.
    if (first->first - next_ > kMaxConceal)
        next_ = first->first;
    return {Result::Lost, {}};
}

void JitterBuffer::reset() {
    *this = JitterBuffer{};
}

JitterBuffer::Stats JitterBuffer::stats() const {
    auto stats = stats_;
    stats.targetMs = targetMs(20);
    return stats;
}

/// Tracks how much later than the fastest recent packet each one arrives.
void JitterBuffer::observeJitter(const RtpPacket& packet, double nowMs, bool newTalkspurt) {
    if (!haveTransit_) {
        haveTransit_ = true;
        jitterMs_ = kInitialJitterMs;
        transitBase_ = nowMs;
    } else {
        const auto delta = static_cast<std::int32_t>(packet.timestamp - lastTimestamp_);
        mediaMs_ += delta * 1000.0 / kSampleRate;
    }
    lastTimestamp_ = packet.timestamp;

    const double transit = nowMs - mediaMs_;
    // The timestamps of different talkspurts are only roughly related.
    if (newTalkspurt || transit < transitBase_)
        transitBase_ = transit;
    const double delay = transit - transitBase_;
    transitBase_ += delay * kBaseDrift;
    jitterMs_ = std::max(std::min(delay, kMaxTargetMs), jitterMs_ * (1 - kJitterDecay));
}

double JitterBuffer::targetMs(double frameMs) const {
    const double jitter = haveTransit_ ? jitterMs_ : kInitialJitterMs;
    return std::clamp(frameMs + jitter, frameMs, kMaxTargetMs);
}

}  // namespace openspeak
