#pragma once

#include <algorithm>
#include <cstdint>

namespace openspeak {

/// When to try a microphone or speaker again that does not work. Times in milliseconds, from any
/// clock that only goes forward.
class DeviceRetry {
public:
    /// The device stopped by itself. True if it is worth opening it again at once; false if it keeps
    /// stopping, and then due() says when to try again.
    bool lost(std::int64_t now) {
        // Long ago: that was another problem.
        if (losses_ == 0 || now - since_ > kWindowMs) {
            if (now - since_ > kForgetMs)
                pauseMs_ = kPauseMs;
            since_ = now;
            losses_ = 0;
        }
        if (++losses_ <= kLosses)
            return true;
        losses_ = 0;
        next_ = now + pauseMs_;
        pauseMs_ = std::min(pauseMs_ * 2, kMaxPauseMs);
        return false;
    }
    /// It could not be opened: tried again soon at first, and then less and less often.
    void failed(std::int64_t now) {
        next_ = now + waitMs_;
        waitMs_ = std::min(waitMs_ * 2, kMaxWaitMs);
    }
    void opened() { waitMs_ = kWaitMs; }
    /// It is not connected. Once it is again, it is worth trying at once.
    void absent() {
        waitMs_ = kWaitMs;
        next_ = 0;
    }
    bool due(std::int64_t now) const { return now >= next_; }

private:
    static constexpr int kLosses = 3;
    static constexpr std::int64_t kWindowMs = 30'000, kForgetMs = 1'200'000;
    static constexpr std::int64_t kPauseMs = 30'000, kMaxPauseMs = 480'000;
    static constexpr std::int64_t kWaitMs = 3'000, kMaxWaitMs = 60'000;

    int losses_ = 0;
    std::int64_t since_ = 0;
    std::int64_t next_ = 0;
    std::int64_t waitMs_ = kWaitMs;
    std::int64_t pauseMs_ = kPauseMs;
};

}  // namespace openspeak
