// Plays a voice through a simulated network, in simulated time.

#include <doctest/doctest.h>
#include <opus.h>

#include <algorithm>
#include <chrono>
#include <functional>
#include <mutex>
#include <optional>
#include <random>
#include <span>
#include <thread>
#include <vector>

#include "core/audio_engine.hpp"
#include "core/rtp.hpp"
#include "core/voice_gate.hpp"
#include "tests/signals.hpp"

using namespace openspeak;

namespace {

using Packets = std::vector<std::vector<std::byte>>;

AudioEngine::Config plain() {
    AudioEngine::Config config;
    config.processing = {false, false, false};
    return config;
}

constexpr std::size_t kVoiceFrames = 1500;  // 30 s
/// Silence at the end, so that extrapolating the voice is not mistaken for delay.
constexpr std::size_t kFrames = kVoiceFrames + 20;

/// One packet per 20 ms, as the server would deliver them.
const Packets& encodedVoice() {
    static const Packets packets = [] {
        Packets result;
        std::mutex mutex;
        AudioEngine engine{plain()};
        engine.setGate({.mode = TransmitMode::Continuous});
        engine.setSink([&](std::vector<std::byte> p) {
            p[0] = std::byte{0x81};
            p.insert(p.begin() + 12, {std::byte{0}, std::byte{0}, std::byte{0}, std::byte{7}});
            const std::lock_guard lock{mutex};
            result.push_back(std::move(p));
        });
        std::vector<float> frame(960);
        const auto voice = babble(kVoiceFrames * frame.size(), 1, 1, false);
        for (std::size_t n = 0; n < kFrames; ++n) {
            std::ranges::fill(frame, 0.0f);
            if (n < kVoiceFrames)
                std::ranges::copy(std::span{voice}.subspan(n * frame.size(), frame.size()), frame.begin());
            engine.capture(frame);
            for (bool done = false; !done; std::this_thread::yield()) {
                const std::lock_guard lock{mutex};
                done = result.size() > n;
            }
        }
        engine.setSink(nullptr);
        return result;
    }();
    return packets;
}

struct Outcome {
    double gapsPercent = 0;   ///< Share of 10 ms blocks in which the voice is missing.
    double finalDelayMs = 0;  ///< From sending the last of the voice to having played it.
    JitterBuffer::Stats stats;
};

/// `delay` returns when packet n arrives after it was sent, or nothing if it is lost.
Outcome simulate(const std::function<std::optional<double>(std::size_t)>& delay) {
    const auto& packets = encodedVoice();
    struct Arrival {
        double at;
        std::size_t packet;
    };
    std::vector<Arrival> arrivals;
    for (std::size_t n = 0; n < packets.size(); ++n)
        if (const auto d = delay(n))
            arrivals.push_back({static_cast<double>(n) * 20 + *d, n});
    std::ranges::stable_sort(arrivals, {}, &Arrival::at);

    double now = 0;
    auto config = plain();
    config.clock = [&now] { return now; };
    AudioEngine engine{config};
    std::vector<float> block(480);
    const double end = static_cast<double>(kVoiceFrames) * 20;
    int gaps = 0, blocks = 0;
    double lastSound = 0;
    Outcome outcome;
    auto next = arrivals.begin();
    for (now = 0; now < end + 1000; now += 10) {
        for (; next != arrivals.end() && next->at <= now; ++next)
            engine.receive(0, packets[next->packet]);
        engine.render(block);
        const bool sound = levelDb(block) > -40;
        if (sound)
            lastSound = now;
        if (now > 500 && now < end - 50) {
            ++blocks;
            gaps += !sound;
        }
        if (now == end - 100)
            if (const auto speakers = engine.speakers(); !speakers.empty())
                outcome.stats = speakers[0].stats;
    }
    outcome.gapsPercent = 100.0 * gaps / blocks;
    outcome.finalDelayMs = lastSound + 10 - end;
    MESSAGE("gaps ", outcome.gapsPercent, " %, final delay ", outcome.finalDelayMs, " ms, target ",
            outcome.stats.targetMs, " ms, lost ", outcome.stats.lost, ", late ", outcome.stats.late,
            ", skipped ", outcome.stats.skipped);
    return outcome;
}

double percent(std::mt19937& random) { return static_cast<double>(random() % 10000) / 100; }

}  // namespace

TEST_CASE("speech carries error correction data") {
    const auto& packets = encodedVoice();
    const auto repairable = std::ranges::count_if(packets, [](const auto& p) {
        const auto rtp = parseRtp(p);
        return rtp && opus_packet_has_lbrr(rtp->payload.data(),
                                           static_cast<opus_int32>(rtp->payload.size())) == 1;
    });
    CHECK(repairable > kVoiceFrames * 8 / 10);
}

// 30 ms network, 20 ms frame, 7 ms codec, and the 10 ms steps of the simulation.
constexpr double kUnavoidableMs = 70;

TEST_CASE("perfect network") {
    const auto o = simulate([](std::size_t) { return 30.0; });
    CHECK(o.gapsPercent == 0);
    CHECK(o.finalDelayMs <= kUnavoidableMs);
}

TEST_CASE("5 % packet loss") {
    std::mt19937 random{1};
    const auto o = simulate([&](std::size_t) -> std::optional<double> {
        return percent(random) < 5 ? std::nullopt : std::optional{30.0};
    });
    CHECK(o.gapsPercent == 0);
    CHECK(o.finalDelayMs <= kUnavoidableMs + 40);
}

TEST_CASE("20 % packet loss") {
    std::mt19937 random{2};
    const auto o = simulate([&](std::size_t) -> std::optional<double> {
        return percent(random) < 20 ? std::nullopt : std::optional{30.0};
    });
    CHECK(o.gapsPercent < 0.5);
    CHECK(o.finalDelayMs <= kUnavoidableMs + 50);
}

TEST_CASE("40 ms jitter with reordering") {
    std::mt19937 random{3};
    const auto o = simulate([&](std::size_t) { return 30 + percent(random) * 0.4; });
    CHECK(o.gapsPercent < 0.1);
    CHECK(o.finalDelayMs <= kUnavoidableMs + 60);
}

TEST_CASE("the delay recovers after the connection stalls for 400 ms") {
    const auto o = simulate([](std::size_t n) {
        const double sent = static_cast<double>(n) * 20;
        return sent >= 5000 && sent < 5400 ? 5430 - sent : 30.0;
    });
    CHECK(o.gapsPercent < 1.4);  // the stall itself
    CHECK(o.finalDelayMs <= kUnavoidableMs + 40);
}

TEST_CASE("the sender's clock runs 0.1 % fast or slow") {
    for (const double drift : {-0.02, 0.02}) {
        CAPTURE(drift);
        const auto o = simulate([&](std::size_t n) { return 60 + drift * static_cast<double>(n); });
        CHECK(o.gapsPercent < 0.1);
        // The network delay starts at 60 ms here and has changed by the end.
        const double networkMs = 60 + drift * kVoiceFrames;
        CHECK(o.finalDelayMs - networkMs <= kUnavoidableMs);
    }
}
