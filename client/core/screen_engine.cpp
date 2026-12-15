#include "core/screen_engine.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <random>
#include <stop_token>
#include <thread>
#include <utility>

#include "core/video_codec.hpp"
#include "core/video_rtp.hpp"

namespace openspeak {
namespace {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

/// A picture that does not change is repeated this often. That improves its quality, and
/// receivers notice a lost packet only when another one follows.
constexpr auto kRepeat = 200ms;
/// Frames are sent this much faster than the bitrate. Voice shares the line and would have
/// to wait behind a large frame that is sent at once.
constexpr double kPace = 2.5;
constexpr int kMinKbps = 300;
/// More than this waiting to be decoded cannot be caught up with.
constexpr std::size_t kMaxBacklog = 45;

double milliseconds(Clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); }

std::uint32_t randomSsrc() {
    std::random_device random;
    return static_cast<std::uint32_t>(random()) | 1;
}

}  // namespace

struct ScreenEngine::Impl {
    Impl() {
        encoding = std::jthread{[this](const std::stop_token& stop) { encodeLoop(stop); }};
        decoding = std::jthread{[this](const std::stop_token& stop) { decodeLoop(stop); }};
    }

    /// Nothing that was submitted before may be sent after this. Needs `mutex`.
    void forgetPictures() {
        fresh.reset();
        ++occasion;
        keyWanted = true;
        lastSubmitted = {};
    }

    void encodeLoop(const std::stop_token& stop) {
        VideoEncoder encoder;
        VideoFrame frame;
        int frameOccasion = 0;
        const auto started = Clock::now();
        auto lastFrame = started;
        std::int64_t lastMs = -1;
        while (!stop.stop_requested()) {
            bool key = false;
            int kbps = 0, fps = 0, thisOccasion = 0;
            {
                std::unique_lock lock{mutex};
                const auto active = [this] { return sharing && watched && connected; };
                const auto current = [&] { return !frame.empty() && frameOccasion == occasion; };
                wake.wait(lock, stop, [&] { return active() && (fresh || current()); });
                // A new picture, or after a while the previous one again.
                wake.wait_until(lock, stop, lastFrame + kRepeat,
                                [&] { return fresh || !active() || !current(); });
                if (stop.stop_requested())
                    return;
                if (!active() || (!fresh && !current()))
                    continue;
                if (fresh)
                    frame = std::move(*std::exchange(fresh, std::nullopt));
                frameOccasion = thisOccasion = occasion;
                key = std::exchange(keyWanted, false);
                kbps = targetKbps;
                fps = quality.fps;
            }
            lastFrame = Clock::now();
            lastMs = std::max(lastMs + 1, static_cast<std::int64_t>(milliseconds(lastFrame - started)));
            std::optional<EncodedFrame> encoded;
            try {
                encoder.setTarget(kbps, fps);
                encoded = encoder.encode(frame, lastMs, key);
            } catch (const std::exception&) {
                // The next picture may have a size that works.
            }
            const double took = milliseconds(Clock::now() - lastFrame);
            std::vector<Packet> packets;
            {
                const std::lock_guard lock{mutex};
                if (thisOccasion != occasion)
                    continue;
                if (!encoded) {
                    keyWanted = keyWanted || key;
                    continue;
                }
                packets = packetizer.split(*encoded);
                ++stats.framesSent;
                stats.encodeMs += (took - stats.encodeMs) /
                                  static_cast<double>(std::min<std::uint64_t>(stats.framesSent, 50));
            }
            sendPaced(stop, packets, kbps, thisOccasion);
        }
    }

    void sendPaced(const std::stop_token& stop, const std::vector<Packet>& packets, int kbps,
                   int thisOccasion) {
        const double bytesPerMs = kbps * kPace / 8;
        const auto begin = Clock::now();
        std::size_t sent = 0;
        for (const auto& packet : packets) {
            // Sleeping is inexact. Going by the time that has really passed evens it out.
            while (static_cast<double>(sent) > (milliseconds(Clock::now() - begin) + 5) * bytesPerMs)
                std::this_thread::sleep_for(2ms);
            if (stop.stop_requested() || occasion != thisOccasion)
                return;
            sendScreen(packet);
            sent += packet.size();
        }
    }

    void sendScreen(const Packet& packet) {
        const std::lock_guard lock{sinkMutex};
        if (!screenSink)
            return;
        screenSink(packet);
        bytesSent += packet.size();
    }

    void decodeLoop(const std::stop_token& stop) {
        // One for each stream, as each has a screen of its own.
        std::map<std::size_t, VideoDecoder> decoders;
        while (!stop.stop_requested()) {
            Arrived arrivedFrame;
            {
                std::unique_lock lock{viewMutex};
                if (!arrived.wait(lock, stop, [this] { return !backlog.empty(); }))
                    return;
                arrivedFrame = std::move(backlog.front());
                backlog.pop_front();
                if (std::exchange(resetDecoders, false))
                    decoders.clear();
            }
            auto& [view, frame] = arrivedFrame;
            std::optional<VideoFrame> picture;
            try {
                auto it = decoders.find(view);
                if (it == decoders.end())
                    it = decoders.try_emplace(view).first;
                picture = it->second.decode(frame.data);
            } catch (const std::exception&) {
                // Treated like broken data.
            }
            if (!picture) {
                decoders.erase(view);
                const std::lock_guard lock{viewMutex};
                std::erase_if(backlog, [view](const Arrived& a) { return a.view == view; });
                if (view < assemblers.size())
                    assemblers[view].restart();
                continue;
            }
            const std::lock_guard lock{viewerMutex};
            ++framesSeen;
            if (viewer)
                viewer(frame.sharer, std::move(*picture));
        }
    }

    // The own screen.
    mutable std::mutex mutex;
    std::condition_variable_any wake;
    const std::uint32_t ssrc = randomSsrc();
    VideoPacketizer packetizer{ssrc};
    Quality quality;
    std::optional<VideoFrame> fresh;
    Clock::time_point lastSubmitted;
    /// Changes whenever pictures from before must not be used any more.
    std::atomic<int> occasion{0};
    bool sharing = false;
    bool watched = false;
    bool connected = false;
    bool keyWanted = true;
    int maxKbps = 4000;
    int targetKbps = 4000;
    Stats stats;

    std::mutex sinkMutex;
    PacketSink screenSink;
    std::vector<PacketSink> viewSinks;
    std::atomic<std::uint64_t> bytesSent{0};

    // Somebody else's.
    std::mutex viewMutex;
    std::condition_variable_any arrived;
    std::vector<VideoAssembler> assemblers;
    struct Arrived {
        std::size_t view = 0;
        VideoAssembler::Frame frame;
    };
    std::deque<Arrived> backlog;
    bool resetDecoders = false;  ///< After a new connection, nothing of before goes on.
    std::atomic<std::uint64_t> requests{0};
    std::mutex viewerMutex;
    Viewer viewer;
    std::atomic<std::uint64_t> framesSeen{0};

    // Last, so that they stop before anything they use is gone.
    std::jthread encoding;
    std::jthread decoding;
};

ScreenEngine::ScreenEngine() : impl_{std::make_unique<Impl>()} {}
ScreenEngine::~ScreenEngine() = default;

void ScreenEngine::share(const Quality& quality) {
    {
        const std::lock_guard lock{impl_->mutex};
        impl_->forgetPictures();
        impl_->quality = quality;
        impl_->sharing = true;
        impl_->targetKbps = impl_->maxKbps;
    }
    impl_->wake.notify_all();
}

void ScreenEngine::stopSharing() {
    {
        const std::lock_guard lock{impl_->mutex};
        impl_->forgetPictures();
        impl_->sharing = false;
    }
    impl_->wake.notify_all();
}

void ScreenEngine::submit(const std::uint8_t* pixels, std::size_t stride, int width, int height) {
    Quality quality;
    int occasion = 0;
    {
        const std::lock_guard lock{impl_->mutex};
        quality = impl_->quality;
        occasion = impl_->occasion;
        // Screens deliver more often than needed. A little tolerance keeps the rhythm.
        const auto now = Clock::now();
        if (!impl_->sharing || !impl_->watched ||
            now - impl_->lastSubmitted < std::chrono::milliseconds{900 / std::max(1, quality.fps)})
            return;
        impl_->lastSubmitted = now;
    }
    auto frame = fromBgra(pixels, stride, width, height, quality.maxWidth, quality.maxHeight);
    if (frame.empty())
        return;
    {
        const std::lock_guard lock{impl_->mutex};
        if (impl_->occasion != occasion)
            return;
        impl_->fresh = std::move(frame);
    }
    impl_->wake.notify_all();
}

bool ScreenEngine::wanted() const {
    const std::lock_guard lock{impl_->mutex};
    return impl_->sharing && impl_->watched;
}

void ScreenEngine::setWatched(bool watched) {
    {
        const std::lock_guard lock{impl_->mutex};
        if (watched == std::exchange(impl_->watched, watched))
            return;
        impl_->forgetPictures();
    }
    impl_->wake.notify_all();
}

void ScreenEngine::setMaxKbps(int kbps) {
    const std::lock_guard lock{impl_->mutex};
    impl_->maxKbps = impl_->targetKbps = std::max(kMinKbps, kbps);
}

void ScreenEngine::setViewer(Viewer viewer) {
    const std::lock_guard lock{impl_->viewerMutex};
    impl_->viewer = std::move(viewer);
}

void ScreenEngine::setSinks(PacketSink screen, std::vector<PacketSink> views) {
    {
        const std::lock_guard lock{impl_->mutex};
        impl_->forgetPictures();
        impl_->connected = static_cast<bool>(screen);
    }
    {
        const std::lock_guard lock{impl_->sinkMutex};
        impl_->screenSink = std::move(screen);
        impl_->viewSinks = std::move(views);
    }
    {
        const std::lock_guard lock{impl_->viewMutex};
        impl_->assemblers.clear();
        impl_->assemblers.resize(std::max<std::size_t>(1, impl_->viewSinks.size()));
        impl_->backlog.clear();
        impl_->resetDecoders = true;
    }
    impl_->wake.notify_all();
}

std::uint32_t ScreenEngine::ssrc() const { return impl_->ssrc; }

void ScreenEngine::receiveFeedback(std::span<const std::byte> packet) {
    VideoPacketizer::Feedback feedback;
    {
        const std::lock_guard lock{impl_->mutex};
        if (!impl_->sharing)
            return;
        feedback = impl_->packetizer.feedback(packet);
        impl_->keyWanted = impl_->keyWanted || feedback.keyframeWanted;
        // Less when the line is full, and carefully more again when it is not.
        if (feedback.loss && *feedback.loss > 0.1)
            impl_->targetKbps = std::max(kMinKbps, impl_->targetKbps * 8 / 10);
        else if (feedback.loss && *feedback.loss < 0.02)
            impl_->targetKbps = std::min(impl_->maxKbps, impl_->targetKbps * 108 / 100);
    }
    // Twice: in a large frame, the server has no time to ask for the same packet again.
    for (int i = 0; i < 2; ++i)
        for (const auto& missing : feedback.missing)
            impl_->sendScreen(missing);
}

void ScreenEngine::receiveVideo(std::size_t view, std::span<const std::byte> packet) {
    VideoAssembler::Result result;
    {
        const std::lock_guard lock{impl_->viewMutex};
        if (view >= impl_->assemblers.size())
            impl_->assemblers.resize(view + 1);
        auto& assembler = impl_->assemblers[view];
        result = assembler.push(packet, milliseconds(Clock::now().time_since_epoch()));
        for (auto& frame : result.frames)
            impl_->backlog.push_back({view, std::move(frame)});
        // Too much of one screen waiting: it starts again at the next key frame.
        const auto waiting = std::ranges::count_if(impl_->backlog, [view](const auto& a) { return a.view == view; });
        if (static_cast<std::size_t>(waiting) > kMaxBacklog) {
            std::erase_if(impl_->backlog, [view](const auto& a) { return a.view == view; });
            assembler.restart();
        }
    }
    impl_->arrived.notify_all();
    if (result.control.empty())
        return;
    impl_->requests += result.control.size();
    const std::lock_guard lock{impl_->sinkMutex};
    if (view < impl_->viewSinks.size() && impl_->viewSinks[view])
        for (const auto& control : result.control)
            impl_->viewSinks[view](control);
}

ScreenEngine::Stats ScreenEngine::stats() const {
    const std::lock_guard lock{impl_->mutex};
    auto stats = impl_->stats;
    stats.bytesSent = impl_->bytesSent;
    stats.targetKbps = impl_->targetKbps;
    stats.framesSeen = impl_->framesSeen;
    stats.requests = impl_->requests;
    return stats;
}

}  // namespace openspeak
