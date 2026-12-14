#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <span>
#include <vector>

namespace openspeak {

/// Wait-free queue of samples for exactly one writer and one reader thread.
class SampleRing {
public:
    explicit SampleRing(std::size_t capacity) : buffer_(capacity + 1) {}

    /// Returns how many samples fit; the rest is discarded.
    std::size_t write(std::span<const float> samples) {
        const auto head = head_.load(std::memory_order_relaxed);
        const auto tail = tail_.load(std::memory_order_acquire);
        const auto free = (tail + buffer_.size() - head - 1) % buffer_.size();
        const auto count = std::min(samples.size(), free);
        const auto first = std::min(count, buffer_.size() - head);
        std::copy_n(samples.begin(), first, buffer_.begin() + static_cast<std::ptrdiff_t>(head));
        std::copy_n(samples.begin() + static_cast<std::ptrdiff_t>(first), count - first,
                    buffer_.begin());
        head_.store((head + count) % buffer_.size(), std::memory_order_release);
        return count;
    }

    /// Fills `out` completely or leaves the queue untouched and returns false.
    bool read(std::span<float> out) {
        const auto tail = tail_.load(std::memory_order_relaxed);
        const auto head = head_.load(std::memory_order_acquire);
        if ((head + buffer_.size() - tail) % buffer_.size() < out.size())
            return false;
        const auto first = std::min(out.size(), buffer_.size() - tail);
        std::copy_n(buffer_.begin() + static_cast<std::ptrdiff_t>(tail), first, out.begin());
        std::copy_n(buffer_.begin(), out.size() - first,
                    out.begin() + static_cast<std::ptrdiff_t>(first));
        tail_.store((tail + out.size()) % buffer_.size(), std::memory_order_release);
        return true;
    }

private:
    std::vector<float> buffer_;
    std::atomic<std::size_t> head_{0};
    std::atomic<std::size_t> tail_{0};
};

}  // namespace openspeak
