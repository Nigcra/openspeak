#include "core/jitter_buffer.hpp"

#include <algorithm>
#include <utility>

namespace openspeak {
namespace {

constexpr double kMaxTargetMs = 200;
constexpr double kInitialJitterMs = 10;
/// Reserve for the coarse timing of the sound card.
constexpr double kMarginMs = 5;
/// Share of the peak jitter forgotten with every packet: halves in about 7 s.
constexpr double kJitterDecay = 0.002;
/// How quickly the baseline follows a path that became slower, or clock drift.
constexpr double kBaseDrift = 0.002;
/// Weight of one frame in the loss rate.
constexpr double kLossWeight = 0.01;
/// From this loss rate on, wait for the successor of a missing packet to repair it.
constexpr double kRepairLossRate = 0.02;
/// Frames to extrapolate when the buffer runs dry before going silent.
constexpr int kMaxConceal = 3;
/// Delay above the target that is tolerated.
constexpr double kToleranceMs = 12;
/// The delay must be too long for this time before playing faster.
constexpr double kExcessPatienceMs = 200;
/// This much above the target, playing faster takes too long and frames are dropped.
constexpr double kBacklogMs = 150;
constexpr std::size_t kMaxPackets = 100;

}  // namespace

void JitterBuffer::push(RtpPacket packet, double nowMs) {
    ++stats_.received;
    const auto sequence = unwrapper_.unwrap(packet.sequence);
    const double mediaMs = observe(packet, nowMs);

    if (next_ && sequence < *next_) {
        ++stats_.late;
        return;
    }
    packets_.try_emplace(sequence, Entry{std::move(packet.payload), mediaMs});
    if (packets_.size() > kMaxPackets) {
        packets_.erase(packets_.begin());
        ++stats_.skipped;
    }
}

JitterBuffer::Frame JitterBuffer::pop(double nowMs, double frameMs) {
    const double target = targetMs(frameMs);

    if (packets_.empty()) {
        // Either the speaker stopped or packets are delayed. `next_` stays put, so that
        // delayed packets still get played; the delay grows by what was extrapolated.
        if (!playing_ || concealed_++ >= kMaxConceal) {
            playing_ = false;
            return {};
        }
        return {Result::Lost, {}, false};
    }

    double delay = delayOf(packets_.begin()->second, nowMs);
    if (!playing_) {
        if (delay < target)
            return {};
        playing_ = true;
        concealed_ = 0;
        excessMs_ = 0;
        next_ = packets_.begin()->first;
    }

    // What was extrapolated turned out to be lost rather than late, so its time has
    // passed. Repair it nevertheless if a longer delay is wanted anyway.
    for (; concealed_ > 0 && packets_.begin()->first > *next_ && delay >= target; --concealed_)
        advance(true);
    concealed_ = 0;

    excessMs_ = delay > target + kToleranceMs ? excessMs_ + frameMs : 0;
    const bool hurry = excessMs_ > kExcessPatienceMs;
    if (hurry && delay > target + kBacklogMs && packets_.size() > 1) {
        ++stats_.skipped;
        if (packets_.begin()->first == *next_)
            packets_.erase(packets_.begin());
        ++*next_;
    }

    const auto first = packets_.begin();
    if (first->first == *next_) {
        advance(false);
        return {Result::Packet, std::move(packets_.extract(first).mapped().payload), hurry};
    }
    advance(true);
    if (first->first == *next_)
        return {Result::Lost, first->second.payload, false};
    // A long gap is a pause in transmission, not something to conceal frame by frame.
    if (first->first - *next_ > kMaxConceal)
        next_ = first->first;
    return {Result::Lost, {}, false};
}

void JitterBuffer::reset() {
    *this = JitterBuffer{};
}

JitterBuffer::Stats JitterBuffer::stats() const {
    auto stats = stats_;
    stats.targetMs = targetMs(20);
    return stats;
}

double JitterBuffer::observe(const RtpPacket& packet, double nowMs) {
    const bool first = !lastTimestamp_;
    if (first)
        jitterMs_ = kInitialJitterMs;
    else
        mediaMs_ += static_cast<std::int32_t>(packet.timestamp - *lastTimestamp_) * 1000.0 / kSampleRate;
    lastTimestamp_ = packet.timestamp;

    const double transit = nowMs - mediaMs_;
    // The timestamps of different talkspurts are only roughly related.
    const bool newTalkspurt = packet.marker && !playing_ && packets_.empty();
    if (first || newTalkspurt || transit < fastest_)
        fastest_ = transit;
    const double delay = transit - fastest_;
    fastest_ += delay * kBaseDrift;
    jitterMs_ = std::max(std::min(delay, kMaxTargetMs), jitterMs_ * (1 - kJitterDecay));
    return mediaMs_;
}

double JitterBuffer::delayOf(const Entry& entry, double nowMs) const {
    return nowMs - entry.mediaMs - fastest_;
}

double JitterBuffer::targetMs(double frameMs) const {
    const double repair = lossRate_ > kRepairLossRate ? frameMs : 0;
    return std::min(jitterMs_ + kMarginMs + repair, kMaxTargetMs);
}

void JitterBuffer::advance(bool lost) {
    ++*next_;
    stats_.lost += lost;
    lossRate_ += ((lost ? 1 : 0) - lossRate_) * kLossWeight;
}

}  // namespace openspeak
