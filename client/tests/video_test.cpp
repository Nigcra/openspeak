#include <doctest/doctest.h>

#include <array>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <random>
#include <thread>

#include "core/rtp.hpp"
#include "core/screen_engine.hpp"
#include "core/video_codec.hpp"
#include "core/video_frame.hpp"
#include "core/video_rtp.hpp"

using namespace openspeak;
using namespace std::chrono_literals;

namespace {

/// Looks a little like a window with text. `offset` scrolls it.
std::vector<std::uint8_t> screen(int width, int height, int offset) {
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            const int line = y + offset;
            const bool ink = line % 18 < 11 && ((x / 2) * 7919 + line / 18 * 104729 + (line % 18) / 2 * 31) % 5 == 0;
            auto* p = &pixels[static_cast<std::size_t>(y * width + x) * 4];
            p[0] = ink ? 40 : 250;
            p[1] = ink ? 30 : 245;
            p[2] = ink ? 20 : 240;
            p[3] = 255;
        }
    return pixels;
}

double psnr(const VideoFrame& a, const VideoFrame& b) {
    double sum = 0;
    for (std::size_t i = 0; i < a.y.size(); ++i) {
        const double difference = a.y[i] - b.y[i];
        sum += difference * difference;
    }
    return 10 * std::log10(255.0 * 255.0 / std::max(1e-9, sum / static_cast<double>(a.y.size())));
}

VideoFrame scrolled(int width, int height, int offset) {
    return fromBgra(screen(width, height, offset).data(), static_cast<std::size_t>(width) * 4, width,
                    height, 4096, 4096);
}

/// What the server adds to packets: here only who is sharing.
Packet forwarded(Packet packet) {
    packet[0] = std::byte{0x81};
    packet.insert(packet.begin() + 12, {std::byte{0}, std::byte{0}, std::byte{0}, std::byte{7}});
    return packet;
}

EncodedFrame made(std::size_t size, bool key, std::uint8_t content) {
    return {std::vector<std::uint8_t>(size, content), key, 0};
}

}  // namespace

TEST_CASE("colors survive the conversion") {
    for (const auto& [b, g, r] : std::vector<std::array<int, 3>>{
             {0, 0, 0}, {255, 255, 255}, {128, 128, 128}, {255, 0, 0}, {0, 255, 0}, {0, 0, 255}, {30, 144, 200}}) {
        std::vector<std::uint8_t> pixels;
        for (int i = 0; i < 16; ++i)
            for (const int c : {b, g, r, 0})
                pixels.push_back(static_cast<std::uint8_t>(c));
        const auto frame = fromBgra(pixels.data(), 16, 4, 4, 100, 100);
        REQUIRE(frame.width == 4);
        std::vector<std::uint8_t> back(64);
        toBgra(frame, back.data(), 16);
        CHECK(std::abs(back[0] - b) <= 3);
        CHECK(std::abs(back[1] - g) <= 3);
        CHECK(std::abs(back[2] - r) <= 3);
        CHECK(back[3] == 255);
    }
}

TEST_CASE("large screens are made smaller, in either orientation") {
    const auto size = [](int w, int h) {
        const auto frame = fromBgra(screen(w, h, 0).data(), static_cast<std::size_t>(w) * 4, w, h, 1920, 1080);
        return std::pair{frame.width, frame.height};
    };
    CHECK(size(3840, 2160) == std::pair{1920, 1080});
    CHECK(size(1440, 2560) == std::pair{1080, 1920});
    CHECK(size(3440, 1440) == std::pair{1920, 804});
    CHECK(size(801, 601) == std::pair{800, 600});
    CHECK(size(1, 600) == std::pair{0, 0});

    // Every source pixel counts: black and white stripes become even gray.
    std::vector<std::uint8_t> stripes;
    for (int i = 0; i < 300 * 300; ++i)
        for (int c = 0; c < 4; ++c)
            stripes.push_back(i % 300 % 3 == 0 ? 255 : 0);
    const auto gray = fromBgra(stripes.data(), 1200, 300, 300, 100, 100);
    REQUIRE(gray.width == 100);
    for (const auto y : gray.y)
        REQUIRE(std::abs(y - (16 + 219 / 3)) <= 2);
}

TEST_CASE("screens are encoded quickly and stay readable") {
    VideoEncoder encoder;
    VideoDecoder decoder;
    encoder.setTarget(4000, 15);
    double encodeMs = 0, convertMs = 0, quality = 0;
    std::size_t bytes = 0;
    constexpr int kFrames = 45;
    for (int i = 0; i < kFrames; ++i) {
        const auto pixels = screen(1920, 1080, i < 30 ? 0 : (i - 30) * 6);
        const auto start = std::chrono::steady_clock::now();
        const auto frame = fromBgra(pixels.data(), 1920 * 4, 1920, 1080, 1920, 1080);
        const auto converted = std::chrono::steady_clock::now();
        const auto encoded = encoder.encode(frame, i * 67, i == 0);
        const auto done = std::chrono::steady_clock::now();
        convertMs += std::chrono::duration<double, std::milli>(converted - start).count() / kFrames;
        encodeMs += std::chrono::duration<double, std::milli>(done - converted).count() / kFrames;
        if (!encoded)
            continue;
        CHECK(encoded->key == (i == 0));
        bytes += encoded->data.size();
        const auto decoded = decoder.decode(encoded->data);
        REQUIRE(decoded);
        REQUIRE(decoded->width == 1920);
        if (i == 29)
            quality = psnr(frame, *decoded);
    }
    MESSAGE("1920x1080: convert " << convertMs << " ms, encode " << encodeMs << " ms, " << bytes * 8 / 3000
                                  << " kbit/s, " << quality << " dB when still");
    CHECK(quality > 35);
    CHECK(bytes * 8 / 3 < 6'000'000);

    // Another size needs no new encoder, and garbage breaks nothing.
    const auto small = encoder.encode(scrolled(640, 480, 0), 10000, false);
    REQUIRE(small);
    CHECK(small->key);
    CHECK(decoder.decode(small->data)->width == 640);
    CHECK_FALSE(decoder.decode(std::vector<std::uint8_t>(500, 0x83)));
    CHECK_FALSE(decoder.decode({}));
}

TEST_CASE("a 1440p screen in motion is encoded quickly") {
    VideoEncoder encoder;
    encoder.setTarget(12000, 60);
    constexpr int kWidth = 2560, kHeight = 1440, kFrames = 120;
    std::vector<VideoFrame> frames;
    for (int i = 0; i < 8; ++i)
        frames.push_back(scrolled(kWidth, kHeight, i * 9));
    double encodeMs = 0, slowest = 0;
    std::size_t bytes = 0;
    for (int i = 0; i < kFrames; ++i) {
        const auto start = std::chrono::steady_clock::now();
        const auto encoded = encoder.encode(frames[static_cast<std::size_t>(i) % frames.size()], i * 17, i == 0);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        if (i >= 10) {
            encodeMs += ms / (kFrames - 10);
            slowest = std::max(slowest, ms);
        }
        if (encoded)
            bytes += encoded->data.size();
    }
    MESSAGE("2560x1440 at 60: encode " << encodeMs << " ms on average, " << slowest << " ms at most, "
                                       << bytes * 8 / 2000 << " kbit/s");
    // About 17 ms on a server processor of 2016 at 2.2 GHz, which is just enough for 60 per second.
    // Desktops are faster; slower machines leave out frames instead of falling behind.
    CHECK(encodeMs < 25);
}

TEST_CASE("frames are put together in spite of loss and disorder") {
    VideoPacketizer sender{42};
    VideoAssembler receiver;
    std::mt19937 random{1};
    std::vector<std::uint8_t> received;
    std::size_t requests = 0;
    struct Event {
        double at;
        bool toReceiver;
        Packet packet;
    };
    std::deque<Event> network;  // 20 ms in each direction, 10 % loss, some jitter
    const auto travel = [&](double now, bool toReceiver, const Packet& packet) {
        if (random() % 10 != 0)
            network.push_back({now + 20 + random() % 8, toReceiver, packet});
    };
    constexpr int kFrames = 200;
    for (double now = 0; now < kFrames * 33 + 500; now += 1) {
        if (const int frame = static_cast<int>(now) / 33; static_cast<int>(now) % 33 == 0)
            for (const auto& p : sender.split(made(1 + random() % 20000, frame == 0, static_cast<std::uint8_t>(frame)))) {
                if (frame == 0)  // Without its beginning there is nothing to wait for.
                    network.push_back({now + 20, true, p});
                else
                    travel(now, true, p);
            }
        for (std::size_t i = 0; i < network.size();) {
            if (network[i].at > now) {
                ++i;
                continue;
            }
            const auto event = std::move(network[i]);
            network.erase(network.begin() + static_cast<std::ptrdiff_t>(i));
            if (!event.toReceiver) {
                for (const auto& missing : sender.feedback(event.packet).missing)
                    travel(now, true, missing);
                continue;
            }
            const auto result = receiver.push(forwarded(event.packet), now);
            for (const auto& frame : result.frames) {
                CHECK(frame.sharer == 7);
                received.push_back(frame.data[0]);
                REQUIRE(std::ranges::all_of(frame.data, [&](auto b) { return b == frame.data[0]; }));
            }
            requests += result.control.size();
            for (const auto& control : result.control)
                travel(now, false, control);
        }
    }
    REQUIRE(received.size() >= kFrames);
    for (int i = 0; i < kFrames; ++i)
        REQUIRE(received[static_cast<std::size_t>(i)] == i);
    CHECK(requests > 50);
}

TEST_CASE("a key frame is requested when nothing else helps") {
    VideoPacketizer sender{42};
    VideoAssembler receiver;
    const auto push = [&](const Packet& p, double now) { return receiver.push(p, now); };

    // In the middle of a stream.
    auto result = push(sender.split(made(10, false, 1))[0], 0);
    REQUIRE(result.control.size() == 1);
    CHECK(sender.feedback(result.control[0]).keyframeWanted);
    CHECK_FALSE(VideoPacketizer{43}.feedback(result.control[0]).keyframeWanted);
    CHECK(push(sender.split(made(10, false, 1))[0], 500).control.empty());
    CHECK(push(sender.split(made(10, false, 1))[0], 1001).control.size() == 1);
    CHECK(push(sender.split(made(10, true, 2))[0], 1010).frames.size() == 1);

    // Something is gone for good.
    sender.split(made(10, false, 3));
    CHECK(push(sender.split(made(10, false, 4))[0], 2000).frames.empty());
    result = push(sender.split(made(10, false, 5))[0], 2020);
    REQUIRE(result.control.size() == 1);
    CHECK(sender.feedback(result.control[0]).missing.size() == 1);
    result = push(sender.split(made(10, false, 6))[0], 2700);
    CHECK(result.frames.empty());
    REQUIRE(result.control.size() == 1);
    CHECK(sender.feedback(result.control[0]).keyframeWanted);

    // A new key frame does not wait for what is missing before it.
    sender.split(made(10, false, 7));
    CHECK(push(sender.split(made(10, true, 8))[0], 2800).frames.size() == 1);
}

TEST_CASE("packets that are sent again are recognized, and garbage is harmless") {
    VideoPacketizer sender{42};
    VideoAssembler receiver;
    const auto packets = sender.split(made(2000, true, 9));
    REQUIRE(packets.size() == 2);
    receiver.push(packets[0], 0);
    auto again = *parseRtp(packets[1], kVp9PayloadType);
    const auto original = again.sequence;
    again.payload.insert(again.payload.begin(), {static_cast<std::uint8_t>(original >> 8),
                                                 static_cast<std::uint8_t>(original & 0xff)});
    again.payloadType = kVp9RepairPayloadType;
    again.ssrc = 99;
    again.sequence = 5;
    const auto result = receiver.push(serializeRtp(again), 10);
    REQUIRE(result.frames.size() == 1);
    CHECK(result.frames[0].data.size() == 2000);

    std::mt19937 random{2};
    for (int i = 0; i < 5000; ++i) {
        Packet junk(random() % 60);
        for (auto& b : junk)
            b = static_cast<std::byte>(random());
        if (junk.size() > 12) {
            junk[0] = static_cast<std::byte>(0x80 | (random() % 64));
            junk[1] = static_cast<std::byte>(i % 2 ? 98 : 99);
        }
        receiver.push(junk, i);
        sender.feedback(junk);
        if (junk.size() > 12) {
            junk[1] = static_cast<std::byte>(200 + random() % 8);
            junk[2] = std::byte{0};
            junk[3] = static_cast<std::byte>(junk.size() / 4 - 1);
            sender.feedback(junk);
        }
    }
}

TEST_CASE("a screen gets from one engine to another, if somebody is watching") {
    ScreenEngine sharer, viewer;
    sharer.setSinks([&](const Packet& p) { viewer.receiveVideo(forwarded(p)); }, [](const Packet&) {});
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<std::uint8_t> seen;
    viewer.setSinks([](const Packet&) {}, [&](const Packet& p) { sharer.receiveFeedback(p); });
    viewer.setViewer([&](std::uint32_t who, VideoFrame frame) {
        CHECK(who == 7);
        const std::lock_guard lock{mutex};
        seen.push_back(frame.y[0]);
        changed.notify_all();
    });
    const auto show = [&](int brightness) {
        const std::vector<std::uint8_t> pixels(320 * 240 * 4, static_cast<std::uint8_t>(brightness));
        sharer.submit(pixels.data(), 320 * 4, 320, 240);
    };
    const auto waitFor = [&](int brightness) {
        const int light = 16 + brightness * 219 / 255;
        std::unique_lock lock{mutex};
        // A still picture gets sharper with every repetition; slow machines repeat it less often.
        return changed.wait_for(lock, 3s, [&] { return !seen.empty() && std::abs(seen.back() - light) < 8; });
    };
    show(200);  // Not shared yet.
    sharer.share({});
    show(200);  // Nobody is watching.
    std::this_thread::sleep_for(300ms);
    CHECK(sharer.stats().bytesSent == 0);
    sharer.setWatched(true);
    std::this_thread::sleep_for(300ms);
    CHECK(sharer.stats().bytesSent == 0);  // That picture was not meant for anybody.
    show(100);
    CHECK(waitFor(100));
    std::this_thread::sleep_for(100ms);
    show(220);
    CHECK(waitFor(220));

    // Sharing something else never shows the old picture again.
    sharer.stopSharing();
    std::this_thread::sleep_for(100ms);
    {
        const std::lock_guard lock{mutex};
        seen.clear();
    }
    sharer.share({});
    std::this_thread::sleep_for(500ms);
    {
        const std::lock_guard lock{mutex};
        CHECK(seen.empty());
    }
    show(50);
    CHECK(waitFor(50));
    const std::lock_guard lock{mutex};
    for (const auto light : seen)
        CHECK(light < 80);
}
