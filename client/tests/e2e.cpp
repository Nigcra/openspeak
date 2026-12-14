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
#include "core/session.hpp"

using namespace openspeak;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

namespace {

constexpr float kAudibleDb = -35;

/// Replaces the sound card: moves 10 ms of audio in each direction every 10 ms.
class Client : SessionListener {
public:
    explicit Client(const Session::Config& config) : engine_{{}}, session_{config, engine_, *this} {
        engine_.setGate({.mode = TransmitMode::Continuous});
        sound_ = std::jthread{[this](const std::stop_token& stop) { run(stop); }};
    }

    bool waitConnected() {
        for (int i = 0; i < 1000 && !connected_ && !closed_; ++i)
            std::this_thread::sleep_for(10ms);
        return connected_;
    }

    AudioEngine& engine() { return engine_; }
    Session& session() { return session_; }
    std::atomic<bool> sing{false};
    std::atomic<float> heardDb{-120};

private:
    void run(const std::stop_token& stop) {
        std::vector<float> block(kSampleRate / 100);
        std::size_t position = 0;
        auto next = Clock::now();
        while (!stop.stop_requested()) {
            std::this_thread::sleep_until(next += 10ms);
            for (float& s : block)
                s = sing ? 0.4f * std::sin(2 * std::numbers::pi_v<float> * 440.0f *
                                           static_cast<float>(position++ % kSampleRate) / kSampleRate)
                         : 0.0f;
            engine_.capture(block);
            engine_.render(block);
            heardDb = levelDb(block);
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

void hush(Client& singer) {
    singer.sing = false;
    std::this_thread::sleep_for(400ms);
}

}  // namespace

int main(int argc, char** argv) {
#ifdef _WIN32
    timeBeginPeriod(1);
#endif
    if (argc < 2) {
        std::puts("usage: openspeak-e2e <url> [password] [ca.pem]");
        return 2;
    }
    Session::Config config{argv[1], "e2e-a", argc > 2 ? argv[2] : "", false, std::nullopt};
    if (argc > 3)
        config.caFile = argv[3];
    Client a{config};
    config.nickname = "e2e-b";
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
    return ok ? 0 : 1;
}
