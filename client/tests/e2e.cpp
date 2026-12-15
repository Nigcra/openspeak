// Runs two complete clients, without sound card, against a real server and checks
// what arrives. Usage: openspeak-e2e ws://127.0.0.1:9870/ws [password] [ca.pem]
// The server needs at least two channels.

#ifdef _WIN32
#include <windows.h>
// Must follow windows.h.
#include <timeapi.h>
#pragma comment(lib, "winmm.lib")
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <numbers>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "core/audio_engine.hpp"
#include "core/rtp.hpp"
#include "core/screen_engine.hpp"
#include "core/session.hpp"

using namespace openspeak;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

namespace {

constexpr float kAudibleDb = -35;

/// Replaces the sound card: moves 10 ms of audio in each direction every 10 ms.
class Client : SessionListener {
public:
    explicit Client(const Session::Config& config) : engine_{{}}, session_{config, engine_, *this, &screen_} {
        screen_.setViewer([this](std::uint32_t sharer, const VideoFrame& frame) {
            seenWidth = frame.width;
            seenLight = frame.y[0];
            seenFrom = sharer;
        });
        engine_.setGate({.mode = TransmitMode::Continuous});
        sound_ = std::jthread{[this](const std::stop_token& stop) { run(stop); }};
    }

    bool waitConnected() {
        for (int i = 0; i < 1000 && !connected_ && !closed_; ++i)
            std::this_thread::sleep_for(10ms);
        return connected_;
    }

    AudioEngine& engine() { return engine_; }
    ScreenEngine& screen() { return screen_; }
    /// Submits a picture full of small details, with the top left in this brightness.
    void show(int brightness) {
        constexpr int kWidth = 1920, kHeight = 1080;
        std::vector<std::uint8_t> pixels(kWidth * kHeight * 4);
        for (std::size_t i = 0; i < pixels.size(); ++i)
            pixels[i] = static_cast<std::uint8_t>((i / 4 % kWidth / 3 * 7919 + i / 4 / kWidth / 3 * 104729) % 251 < 60 ? 30 : 240);
        for (std::size_t y = 0; y < 200; ++y)
            std::fill_n(&pixels[y * kWidth * 4], 800, static_cast<std::uint8_t>(brightness));
        screen_.submit(pixels.data(), kWidth * 4, kWidth, kHeight);
    }
    Session& session() { return session_; }
    std::atomic<bool> sing{false};
    std::atomic<float> heardDb{-120};
    std::atomic<float> heardLeftDb{-120};
    std::atomic<float> heardRightDb{-120};
    std::atomic<int> seenWidth{0};
    std::atomic<int> seenLight{-1};
    std::atomic<std::uint32_t> seenFrom{0};

private:
    void run(const std::stop_token& stop) {
        std::vector<float> block(kSampleRate / 100), stereo(2 * block.size());
        std::vector<float> left(block.size()), right(block.size());
        std::size_t position = 0;
        auto next = Clock::now();
        while (!stop.stop_requested()) {
            std::this_thread::sleep_until(next += 10ms);
            for (float& s : block)
                s = sing ? 0.4f * std::sin(2 * std::numbers::pi_v<float> * 440.0f *
                                           static_cast<float>(position++ % kSampleRate) / kSampleRate)
                         : 0.0f;
            engine_.capture(block);
            // Played in stereo like on a sound card, which matters for music from bots.
            engine_.renderStereo(stereo);
            for (std::size_t i = 0; i < block.size(); ++i) {
                left[i] = stereo[2 * i];
                right[i] = stereo[2 * i + 1];
                block[i] = (left[i] + right[i]) / 2;
            }
            heardDb = levelDb(block);
            heardLeftDb = levelDb(left);
            heardRightDb = levelDb(right);
        }
    }

    void onVoiceConnected() override { connected_ = true; }
    void onError(const std::string&, const std::string& m) override { std::printf("server error: %s\n", m.c_str()); }
    void onClosed(const Closed& c) override {
        std::printf("closed: %s\n", c.message.c_str());
        closed_ = true;
    }

    std::atomic<bool> connected_{false};
    std::atomic<bool> closed_{false};
    AudioEngine engine_;
    ScreenEngine screen_;
    Session session_;
    std::jthread sound_;
};

bool ok = true;
void check(bool passed, const char* what) {
    std::printf("%s  %s\n", passed ? "ok    " : "FAILED", what);
    ok = ok && passed;
}

/// Milliseconds until `listener` hears `singer` start, or a negative value.
double measureOnset(Client& singer, Client& listener) {
    const auto start = Clock::now();
    singer.sing = true;
    while (Clock::now() - start < 1s) {
        if (listener.heardDb > kAudibleDb)
            return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
        std::this_thread::sleep_for(500us);
    }
    return -1;
}

void hush(Client& singer);

/// Milliseconds until `viewer` sees the new picture of `sharer`, or a negative value.
double measurePicture(Client& sharer, Client& viewer, int brightness) {
    const auto start = Clock::now();
    sharer.show(brightness);
    while (Clock::now() - start < 3s) {
        if (std::abs(viewer.seenLight - (16 + brightness * 219 / 255)) < 8)
            return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
        std::this_thread::sleep_for(500us);
    }
    return -1;
}

void checkScreens(Client& a, Client& b) {
    const auto aId = a.session().state().ownSessionId;
    const auto bId = b.session().state().ownSessionId;
    const auto first = a.session().state().channels.begin()->first;
    const auto other = std::next(a.session().state().channels.begin())->first;
    check(a.session().state().maxScreenKbps > 0, "the server supports screens");
    a.session().join(first);
    b.session().join(first);
    a.screen().share({});
    a.session().setSharing(true);
    std::this_thread::sleep_for(300ms);
    check(b.session().state().users.at(aId).sharing, "others learn that a screen is shared");
    a.show(100);
    std::this_thread::sleep_for(500ms);
    check(a.screen().stats().bytesSent == 0, "nothing is sent while nobody is watching");
    b.session().watch(aId);
    std::this_thread::sleep_for(300ms);
    std::vector<double> delays;
    for (int i = 0; i < 20; ++i) {
        delays.push_back(measurePicture(a, b, i % 2 ? 60 : 200));
        std::this_thread::sleep_for(150ms);
    }
    check(std::ranges::min(delays) >= 0, "every picture arrives");
    check(b.seenFrom == aId && b.seenWidth == 1920, "with its full size and sender");
    std::printf("        first picture %.0f ms, ", delays[0]);
    std::ranges::sort(delays);
    const auto stats = a.screen().stats();
    std::printf("median %.0f ms, max %.0f ms; encoding %.1f ms, %llu requests for lost packets\n",
                delays[10], delays.back(), stats.encodeMs,
                static_cast<unsigned long long>(b.screen().stats().requests));
    check(delays[10] >= 0 && delays[10] < 200, "median delay of a picture is below 200 ms");

    b.session().watch(std::nullopt);
    std::this_thread::sleep_for(300ms);
    check(measurePicture(a, b, 130) < 0, "nothing arrives after watching has ended");
    b.session().watch(aId);
    std::this_thread::sleep_for(300ms);
    check(measurePicture(a, b, 170) >= 0, "but when watching again");
    b.session().join(other);
    std::this_thread::sleep_for(300ms);
    check(measurePicture(a, b, 30) < 0, "screens stay in their channel");
    a.session().join(other);
    std::this_thread::sleep_for(300ms);
    check(!b.session().state().users.at(aId).sharing, "and sharing ends when leaving it");

    // Both at once, in both directions.
    for (auto* c : {&a, &b}) {
        c->screen().share({});
        c->session().setSharing(true);
    }
    std::this_thread::sleep_for(300ms);
    a.session().watch(bId);
    b.session().watch(aId);
    std::this_thread::sleep_for(300ms);
    check(measurePicture(a, b, 220) >= 0 && measurePicture(b, a, 50) >= 0, "two can watch each other");
    a.sing = true;
    for (int i = 0; i < 60; ++i) {
        a.show(i * 4);
        b.show(i * 4);
        std::this_thread::sleep_for(20ms);
    }
    const auto speakers = b.engine().speakers();
    check(speakers.size() == 1, "voice goes on meanwhile");
    if (!speakers.empty())
        std::printf("        voice packets lost meanwhile: %llu, target %.0f ms\n",
                    static_cast<unsigned long long>(speakers[0].stats.lost), speakers[0].stats.targetMs);
    hush(a);
}

void hush(Client& singer) {
    singer.sing = false;
    std::this_thread::sleep_for(400ms);
}

}  // namespace

/// Only listens, for tests of others such as bots: prints every 100 ms who is heard and how
/// loud on each side, as "speakers <ids> left <dB> right <dB>".
int listen(const std::string& url, int seconds) {
    Client client{Session::Config{url, "listener", "", false, std::nullopt, Profile::create("listener")}};
    if (!client.waitConnected())
        return 1;
    std::printf("connected %u\n", client.session().state().ownSessionId);
    std::fflush(stdout);
    for (int i = 0; i < seconds * 10; ++i) {
        std::this_thread::sleep_for(100ms);
        std::string ids;
        for (const auto& speaker : client.engine().speakers())
            ids += (ids.empty() ? "" : ",") + std::to_string(speaker.sessionId);
        std::printf("speakers %s left %.1f right %.1f\n", ids.empty() ? "-" : ids.c_str(),
                    client.heardLeftDb.load(), client.heardRightDb.load());
        std::fflush(stdout);
    }
    return 0;
}

int main(int argc, char** argv) {
#ifdef _WIN32
    timeBeginPeriod(1);
#endif
    if (argc == 4 && std::string{argv[1]} == "--listen")
        return listen(argv[2], std::stoi(argv[3]));
    if (argc < 2) {
        std::puts("usage: openspeak-e2e <url> [password] [ca.pem]\n"
                  "       openspeak-e2e --listen <url> <seconds>");
        return 2;
    }
    Session::Config config{argv[1], "e2e-a", argc > 2 ? argv[2] : "", false, std::nullopt,
                           Profile::create("e2e-a")};
    if (argc > 3)
        config.caFile = argv[3];
    Client a{config};
    config.nickname = "e2e-b";
    config.profile = Profile::create("e2e-b");
    Client b{config};
    const bool connected = a.waitConnected() && b.waitConnected();
    check(connected, "both clients connect");
    if (!connected)
        return 1;
    std::this_thread::sleep_for(1s);

    const auto aId = a.session().state().ownSessionId;
    for (const bool processing : {false, true}) {
        a.engine().setProcessing({processing, processing, processing});
        std::vector<double> delays;
        for (int i = 0; i < 20; ++i) {
            delays.push_back(measureOnset(a, b));
            if (i == 0) {
                const auto speakers = b.engine().speakers();
                check(speakers.size() == 1 && speakers[0].sessionId == aId,
                      "the speaker is identified");
            }
            hush(a);
        }
        std::ranges::sort(delays);
        const double median = delays[delays.size() / 2];
        check(delays.front() >= 0, "every tone is heard");
        std::printf("        capture to playback without sound card, voice processing %s: "
                    "median %.0f ms, max %.0f ms\n",
                    processing ? "on" : "off", median, delays.back());
        check(median >= 0 && median < 100, "median latency is below 100 ms");
    }

    a.sing = true;
    std::this_thread::sleep_for(3s);
    if (const auto speakers = b.engine().speakers(); !speakers.empty()) {
        const auto& s = speakers[0].stats;
        std::printf("        received %llu, lost %llu, late %llu, skipped %llu, target %.0f ms\n",
                    static_cast<unsigned long long>(s.received),
                    static_cast<unsigned long long>(s.lost), static_cast<unsigned long long>(s.late),
                    static_cast<unsigned long long>(s.skipped), s.targetMs);
    }
    hush(a);

    b.engine().setUserVolume(aId, 0);
    check(measureOnset(a, b) < 0, "a user turned down to zero is silent");
    hush(a);
    b.engine().setUserVolume(aId, 1);

    const auto channels = b.session().state().channels;
    if (channels.size() < 2) {
        std::puts("the server needs two channels");
        return 2;
    }
    b.session().join(std::next(channels.begin())->first);
    std::this_thread::sleep_for(300ms);
    check(measureOnset(a, b) < 0, "other channels are not audible");
    hush(a);
    b.session().join(channels.begin()->first);
    std::this_thread::sleep_for(300ms);
    check(measureOnset(a, b) >= 0, "audible again after returning");
    hush(a);

    const auto bId = b.session().state().ownSessionId;
    const auto other = std::next(channels.begin())->first;
    a.session().setWhisper({}, {other});
    a.engine().setWhispering(true);
    std::this_thread::sleep_for(300ms);
    check(measureOnset(a, b) < 0, "whispering to another channel is not audible in the own one");
    hush(a);
    b.session().join(other);
    std::this_thread::sleep_for(300ms);
    check(measureOnset(a, b) >= 0, "but there");
    if (const auto speakers = b.engine().speakers(); true)
        check(speakers.size() == 1 && speakers[0].whispering, "and is marked as whispered");
    hush(a);
    a.session().setWhisper({bId}, {});
    std::this_thread::sleep_for(300ms);
    check(measureOnset(a, b) >= 0, "whispering to a person reaches them elsewhere");
    hush(a);
    a.engine().setWhispering(false);
    std::this_thread::sleep_for(300ms);
    check(measureOnset(a, b) < 0, "and ends when the key is released");
    checkScreens(a, b);
    return ok ? 0 : 1;
}
