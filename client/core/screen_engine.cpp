#include "core/screen_engine.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <random>
#include <stop_token>
#include <thread>
#include <string_view>
#include <utility>

#include "core/h264_codec.hpp"
#include "core/log.hpp"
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
/// Pictures the graphics card may fail to decode one after the other before the processor does it.
constexpr int kCardTries = 3;
/// Without pictures for this long, a decoder and its memory on the graphics card are given back.
constexpr auto kDecoderIdle = 30s;
/// Whoever cannot keep up with showing pictures still gets to see one this often.
constexpr auto kShowAtLeast = 100ms;

double milliseconds(Clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); }

/// Lets tests use Windows' own H.264 encoder, where there is no graphics card.
bool softwareH264() {
    const char* value = std::getenv("OPENSPEAK_H264_SOFTWARE");
    return value && std::string_view{value} == "1";
}

std::uint32_t randomSsrc() {
    std::random_device random;
    return static_cast<std::uint32_t>(random()) | 1;
}

}  // namespace

struct ScreenEngine::Impl {
    /// In ordinary memory or on the graphics card.
    struct Picture {
        VideoFrame memory;
        std::shared_ptr<const GpuFrame> card;
        bool empty() const { return memory.empty() && !card; }
    };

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

    /// The server's limit, or the sharer's own below it; and starting from there. Needs `mutex`.
    void limit() {
        const int own = quality.maxKbps;
        maxKbps = targetKbps = std::max(kMinKbps, own > 0 ? std::min(serverKbps, own) : serverKbps);
    }

    /// Whether it is time for another picture, which is then to come. Needs `mutex`.
    bool due() {
        // Screens deliver more often than needed. A little tolerance keeps the rhythm.
        const auto now = Clock::now();
        if (!sharing || !watched || now - lastSubmitted < std::chrono::milliseconds{900 / std::max(1, quality.fps)})
            return false;
        lastSubmitted = now;
        return true;
    }

    void encodeLoop(const std::stop_token& stop) {
        VideoEncoder vp9;
        std::unique_ptr<H264Encoder> h264;
        auto codec = VideoCodec::Vp9;
        Picture frame;
        int frameOccasion = 0;
        const auto started = Clock::now();
        auto lastFrame = started;
        std::int64_t lastMs = -1;
        while (!stop.stop_requested()) {
            bool key = false, wantH264 = false;
            int kbps = 0, fps = 0, thisOccasion = 0;
            {
                std::unique_lock lock{mutex};
                const auto active = [this] { return sharing && watched && connected; };
                const auto current = [&] { return !frame.empty() && frameOccasion == occasion; };
                // Nothing is kept on the graphics card for a share that is over: games need the room.
                const auto leftover = [&] { return !sharing && (h264 || !frame.empty()); };
                wake.wait(lock, stop, [&] { return leftover() || (active() && (fresh || current())); });
                if (leftover()) {
                    lock.unlock();
                    h264.reset();
                    codec = VideoCodec::Vp9;
                    frame = {};
                    continue;
                }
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
                wantH264 = h264Watchers && hardware && !h264Failed;
            }
            if (wantH264 && !h264) {
                h264 = H264Encoder::create(softwareH264());
                if (h264) {
                    log::info("screens: encoding H.264 with " + h264->name());
                    // For trying settings of the encoder with real games, see tests/quality_bench.cpp.
                    if (const char* tuning = std::getenv("OPENSPEAK_H264_TUNING")) {
                        const auto parsed = H264Tuning::parse(tuning);
                        h264->setTuning(parsed);
                        log::info("screens: H.264 settings " + parsed.describe());
                    }
                } else {
                    log::info("screens: no graphics card encodes H.264 here, staying with VP9");
                    const std::lock_guard lock{mutex};
                    h264Failed = true;
                    wantH264 = false;
                }
            }
            if (const auto use = wantH264 ? VideoCodec::H264 : VideoCodec::Vp9; use != codec) {
                // Receivers can only begin with a key frame of the other one.
                codec = use;
                key = true;
                // The graphics card's encoder starts afresh when it is wanted again: pictures it still
                // held would come before that key frame, and it holds the card meanwhile.
                if (codec == VideoCodec::Vp9)
                    h264.reset();
            }
            lastFrame = Clock::now();
            lastMs = std::max(lastMs + 1, static_cast<std::int64_t>(milliseconds(lastFrame - started)));
            std::optional<EncodedFrame> encoded;
            // Pictures the graphics card finished late, each to be sent by itself after the first.
            std::vector<EncodedFrame> later;
            const bool onCard = codec == VideoCodec::H264 && frame.card;
            try {
                if (codec == VideoCodec::Vp9 && frame.card)
                    frame = {frame.card->read(), nullptr};
                if (codec == VideoCodec::H264) {
                    h264->setTarget(kbps, fps);
                    encoded = onCard ? h264->encode(frame.card, lastMs, key) : h264->encode(frame.memory, lastMs, key);
                    while (auto another = h264->more())
                        later.push_back(std::move(*another));
                } else {
                    vp9.setTarget(kbps, fps);
                    encoded = vp9.encode(frame.memory, lastMs, key);
                }
            } catch (const std::exception& e) {
                if (onCard) {
                    // Another card encodes than the one that has the screen, for example. The same
                    // encoder may still take pictures from ordinary memory, this one to begin with.
                    log::warning(std::string{"screens: pictures go through ordinary memory from now on: "} + e.what());
                    h264.reset();
                    codec = VideoCodec::Vp9;
                    try {
                        frame = {frame.card->read(), nullptr};
                    } catch (const std::exception&) {
                        frame = {};
                    }
                    const std::lock_guard lock{mutex};
                    cardFailed = true;
                    keyWanted = true;
                    if (!fresh && !frame.empty() && thisOccasion == occasion)
                        fresh = std::move(frame);
                    frame = {};
                    continue;
                }
                if (codec == VideoCodec::H264) {
                    // The driver may have gone, or not like the size. VP9 always works.
                    log::warning(std::string{"screens: the H.264 encoder failed, using VP9 from now on: "} + e.what());
                    h264.reset();
                    const std::lock_guard lock{mutex};
                    h264Failed = true;
                    keyWanted = true;
                }
                // Otherwise the next picture may have a size that works.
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
                for (const auto& another : later) {
                    auto more = packetizer.split(another);
                    packets.insert(packets.end(), std::make_move_iterator(more.begin()),
                                   std::make_move_iterator(more.end()));
                }
                stats.framesSent += 1 + later.size();
                if (onCard && !stats.onCard)
                    log::info("screens: pictures stay on the graphics card");
                stats.onCard = onCard;
                stats.codec = encoded->codec;
                stats.encoder = encoded->codec == VideoCodec::H264 && h264 ? h264->name() : "VP9";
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
        std::map<std::size_t, std::unique_ptr<H264Decoder>> h264Decoders;
        std::map<std::uint32_t, Clock::time_point> shown;
        std::map<std::size_t, Clock::time_point> used;  // For each stream with a decoder.
        int cardFailures = 0;
        // For screens nobody here watches any more. If one goes on, it does with a key frame.
        // Called with the lock held.
        const auto freeIdle = [&] {
            const auto now = Clock::now();
            std::erase_if(used, [&](const auto& stream) {
                const auto view = stream.first;
                if (now - stream.second < kDecoderIdle ||
                    std::ranges::any_of(backlog, [view](const Arrived& a) { return a.view == view; }))
                    return false;
                decoders.erase(view);
                h264Decoders.erase(view);
                if (view < assemblers.size())
                    assemblers[view].restart();
                return true;
            });
        };
        while (!stop.stop_requested()) {
            Arrived arrivedFrame;
            {
                std::unique_lock lock{viewMutex};
                const auto ready = [this] { return !backlog.empty(); };
                if (used.empty() ? !arrived.wait(lock, stop, ready)
                                 : !arrived.wait_for(lock, stop, kDecoderIdle / 3, ready)) {
                    if (stop.stop_requested())
                        return;
                    freeIdle();
                    continue;
                }
                freeIdle();
                arrivedFrame = std::move(backlog.front());
                backlog.pop_front();
                if (std::exchange(resetDecoders, false)) {
                    decoders.clear();
                    h264Decoders.clear();
                }
            }
            auto& [view, frame] = arrivedFrame;
            used[view] = Clock::now();
            const bool onCard = frame.codec == VideoCodec::H264 && decodeOnCard && !decodeOnCardFailed && hasCardViewer();
            std::optional<VideoFrame> picture;
            std::shared_ptr<const GpuFrame> card;
            bool broken = false;
            try {
                if (frame.codec == VideoCodec::H264) {
                    auto& decoder = h264Decoders[view];
                    if (!decoder)
                        decoder = createH264Decoder();
                    auto decoded = decoder ? decoder->decode(frame.data) : H264Decoder::Result{};
                    broken = !decoded.ok;
                    picture = std::move(decoded.frame);
                    card = std::move(decoded.card);
                    if (card && !hasCardViewer()) {
                        picture = card->read();
                        card.reset();
                    }
                    // It may come with the next frame, or all on the card are still in use.
                    if (!broken && !picture && !card)
                        continue;
                } else {
                    auto it = decoders.find(view);
                    if (it == decoders.end())
                        it = decoders.try_emplace(view).first;
                    picture = it->second.decode(frame.data);
                    broken = !picture;
                }
            } catch (const std::exception&) {
                broken = true;  // Treated like broken data.
            }
            if (!broken) {
                if (onCard)
                    cardFailures = 0;
            } else if (onCard && ++cardFailures >= kCardTries) {
                // After a new driver or a reset of the card, for example.
                cardFailures = 0;
                decodeOnCardFailed = true;
                log::warning("screens: the graphics card keeps failing to decode, the processor does it from now on");
            }
            if (broken || (!picture && !card)) {
                decoders.erase(view);
                h264Decoders.erase(view);
                const std::lock_guard lock{viewMutex};
                std::erase_if(backlog, [view](const Arrived& a) { return a.view == view; });
                if (view < assemblers.size())
                    assemblers[view].restart();
                continue;
            }
            {
                // Every picture has to be decoded, as the next ones build on it, but one that is
                // outdated already need not be shown. That is how a slow computer catches up.
                const std::lock_guard lock{viewMutex};
                const auto now = Clock::now();
                auto& last = shown[frame.sharer];
                if (now - last < kShowAtLeast && std::ranges::any_of(backlog, [&](const Arrived& a) {
                        return a.view == view && a.frame.sharer == frame.sharer;
                    }))
                    continue;
                last = now;
            }
            const std::lock_guard lock{viewerMutex};
            ++framesSeen;
            codecs[frame.sharer] = frame.codec;
            if (card) {
                if (cardViewer)
                    cardViewer(frame.sharer, std::move(card));
            } else if (viewer) {
                viewer(frame.sharer, std::move(*picture));
            }
        }
    }

    bool hasCardViewer() {
        const std::lock_guard lock{viewerMutex};
        return static_cast<bool>(cardViewer);
    }

    std::unique_ptr<H264Decoder> createH264Decoder() {
        if (decodeOnCard && !decodeOnCardFailed && hasCardViewer()) {
            if (auto decoder = H264Decoder::create(true)) {
                if (!std::exchange(cardTold, true))
                    log::info("screens: decoding H.264 on the graphics card");
                return decoder;
            }
            // Trying again for every screen would only cost time.
            decodeOnCardFailed = true;
            log::info("screens: the graphics card cannot decode H.264 here, the processor does it");
        }
        return H264Decoder::create();
    }

    // The own screen.
    mutable std::mutex mutex;
    std::condition_variable_any wake;
    const std::uint32_t ssrc = randomSsrc();
    VideoPacketizer packetizer{ssrc};
    Quality quality;
    std::optional<Picture> fresh;
    Clock::time_point lastSubmitted;
    /// Changes whenever pictures from before must not be used any more.
    std::atomic<int> occasion{0};
    bool sharing = false;
    bool watched = false;
    bool connected = false;
    bool keyWanted = true;
    bool h264Watchers = false;
    bool hardware = true;
    bool h264Failed = false;  ///< Until sharing starts again, or the setting is changed.
    bool cardFailed = false;  ///< Likewise, for pictures that stay on the graphics card.
    int serverKbps = 4000;  ///< What the server allows.
    int maxKbps = 4000;     ///< That, or less if the quality asks for less.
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
    std::atomic<std::uint64_t> bytesReceived{0};
    mutable std::mutex viewerMutex;
    Viewer viewer;
    CardViewer cardViewer;
    std::atomic<bool> decodeOnCard{false};
    std::atomic<bool> decodeOnCardFailed{false};  ///< Until the setting is changed.
    bool cardTold = false;  ///< Only for the thread that decodes.
    std::map<std::uint32_t, VideoCodec> codecs;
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
        impl_->h264Failed = impl_->cardFailed = false;
        impl_->limit();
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
        if (!impl_->due())
            return;
    }
    auto frame = fromBgra(pixels, stride, width, height, quality.maxWidth, quality.maxHeight);
    if (frame.empty())
        return;
    {
        const std::lock_guard lock{impl_->mutex};
        if (impl_->occasion != occasion)
            return;
        impl_->fresh = Impl::Picture{std::move(frame), nullptr};
    }
    impl_->wake.notify_all();
}

void ScreenEngine::submit(std::shared_ptr<const GpuFrame> frame) {
    if (!frame)
        return;
    {
        const std::lock_guard lock{impl_->mutex};
        if (!impl_->due())
            return;
        impl_->fresh = Impl::Picture{{}, std::move(frame)};
    }
    impl_->wake.notify_all();
}

bool ScreenEngine::wantsGpuFrames() const {
    const std::lock_guard lock{impl_->mutex};
    return impl_->h264Watchers && impl_->hardware && !impl_->h264Failed && !impl_->cardFailed;
}

ScreenEngine::Quality ScreenEngine::quality() const {
    const std::lock_guard lock{impl_->mutex};
    return impl_->quality;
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
    impl_->serverKbps = kbps;
    impl_->limit();
}

void ScreenEngine::setH264Watchers(bool all) {
    const std::lock_guard lock{impl_->mutex};
    impl_->h264Watchers = all;
}

void ScreenEngine::setHardware(bool allowed) {
    const std::lock_guard lock{impl_->mutex};
    // Chosen again, the graphics card gets another try, even if it failed before.
    if (allowed != impl_->hardware)
        impl_->h264Failed = impl_->cardFailed = false;
    impl_->hardware = allowed;
}

bool ScreenEngine::canShowH264() { return H264Decoder::available(); }

std::optional<VideoCodec> ScreenEngine::codecOf(std::uint32_t sharer) const {
    const std::lock_guard lock{impl_->viewerMutex};
    const auto it = impl_->codecs.find(sharer);
    return it == impl_->codecs.end() ? std::nullopt : std::optional{it->second};
}

void ScreenEngine::setViewer(Viewer viewer) {
    const std::lock_guard lock{impl_->viewerMutex};
    impl_->viewer = std::move(viewer);
}

void ScreenEngine::setCardViewer(CardViewer viewer) {
    const std::lock_guard lock{impl_->viewerMutex};
    impl_->cardViewer = std::move(viewer);
}

void ScreenEngine::setDecodeOnCard(bool onCard) {
    if (impl_->decodeOnCard.exchange(onCard) == onCard)
        return;
    impl_->decodeOnCardFailed = false;
    const std::lock_guard lock{impl_->viewMutex};
    // From the next key frame on, which those who watch ask for when a decoder starts anew.
    impl_->resetDecoders = true;
    for (auto& assembler : impl_->assemblers)
        assembler.restart();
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
    impl_->bytesReceived += packet.size();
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
    stats.bytesReceived = impl_->bytesReceived;
    return stats;
}

}  // namespace openspeak
