#include <doctest/doctest.h>

#include "core/jitter_buffer.hpp"

using namespace openspeak;
using Result = JitterBuffer::Result;

namespace {
constexpr double kFrame = 20;

RtpPacket packet(int n, bool marker = false) {
    RtpPacket p;
    p.sequence = static_cast<std::uint16_t>(n);
    p.timestamp = static_cast<std::uint32_t>(n) * 960;
    p.marker = marker;
    p.payload = {static_cast<std::uint8_t>(n)};
    return p;
}

/// Pops until something other than silence comes out.
JitterBuffer::Frame firstSound(JitterBuffer& b, double& now) {
    for (int i = 0; i < 50; ++i, now += kFrame)
        if (auto f = b.pop(now, kFrame); f.result != Result::Silence)
            return f;
    return {};
}
}  // namespace

TEST_CASE("a steady stream plays completely and with little delay") {
    JitterBuffer b;
    int played = 0;
    double firstAt = -1;
    for (int n = 0; n < 500; ++n) {
        b.push(packet(n, n == 0), n * kFrame);
        const auto f = b.pop(n * kFrame + 5, kFrame);
        if (f.result == Result::Packet) {
            CHECK(f.payload[0] == static_cast<std::uint8_t>(played));
            if (played++ == 0)
                firstAt = n * kFrame + 5;
        } else {
            CHECK(f.result == Result::Silence);
        }
    }
    CHECK(firstAt <= 40);
    CHECK(played >= 498);
    CHECK(b.stats().lost == 0);
}

TEST_CASE("reordered packets are put back in order") {
    JitterBuffer b;
    for (const int n : {0, 2, 1, 3})
        b.push(packet(n, n == 0), 0);
    double now = 0;
    CHECK(firstSound(b, now).payload[0] == 0);
    for (const int n : {1, 2, 3}) {
        const auto f = b.pop(now += kFrame, kFrame);
        CHECK(f.result == Result::Packet);
        CHECK(f.payload[0] == n);
    }
}

TEST_CASE("a lost packet offers its successor for error correction") {
    JitterBuffer b;
    for (const int n : {0, 2, 3})
        b.push(packet(n, n == 0), 0);
    double now = 0;
    firstSound(b, now);
    const auto lost = b.pop(now += kFrame, kFrame);
    CHECK(lost.result == Result::Lost);
    REQUIRE(lost.payload.size() == 1);
    CHECK(lost.payload[0] == 2);
    // The successor itself is still played.
    const auto next = b.pop(now += kFrame, kFrame);
    CHECK(next.result == Result::Packet);
    CHECK(next.payload[0] == 2);
    CHECK(b.stats().lost == 1);
}

TEST_CASE("the end of speech turns into silence, then the next talkspurt plays") {
    JitterBuffer b;
    b.push(packet(0, true), 0);
    double now = 0;
    firstSound(b, now);
    for (int i = 0; i < 3; ++i)
        CHECK(b.pop(now += kFrame, kFrame).result == Result::Lost);
    for (int i = 0; i < 20; ++i)
        CHECK(b.pop(now += kFrame, kFrame).result == Result::Silence);

    b.push(packet(1, true), now);
    const auto f = firstSound(b, now);
    CHECK(f.result == Result::Packet);
    CHECK(f.payload[0] == 1);
}

TEST_CASE("the delay grows with jitter and shrinks again") {
    JitterBuffer b;
    for (int n = 0; n < 200; ++n) {
        b.push(packet(n), n * kFrame + (n % 5 == 0 ? 60 : 0));
        b.pop(n * kFrame, kFrame);
    }
    CHECK(b.stats().targetMs > 50);
    for (int n = 200; n < 2500; ++n) {
        b.push(packet(n), n * kFrame);
        b.pop(n * kFrame, kFrame);
    }
    CHECK(b.stats().targetMs < 20);
}

TEST_CASE("a backlog is worked off instead of adding delay forever") {
    JitterBuffer b;
    int n = 0;
    for (; n < 10; ++n)
        b.push(packet(n, n == 0), 0);
    int behind = 0;
    double saved = 0;  // by playing faster
    for (; n < 500; ++n) {
        const double now = (n - 9) * kFrame;
        b.push(packet(n), now);
        int frames = 1;
        if (saved >= kFrame) {
            saved -= kFrame;
            ++frames;
        }
        for (; frames > 0; --frames) {
            const auto f = b.pop(now + 5, kFrame);
            if (f.result == Result::Packet)
                behind = static_cast<std::uint8_t>(n - f.payload[0]);
            saved += f.hurry ? 5 : 0;
        }
    }
    CHECK(behind <= 2);
    CHECK(b.stats().lost == 0);
}

TEST_CASE("a loss that was already bridged is not played again") {
    JitterBuffer b;
    for (int n = 0; n < 3; ++n)
        b.push(packet(n, n == 0), n * kFrame);
    double now = 45;
    for (int n = 0; n < 3; ++n, now += kFrame)
        CHECK(b.pop(now, kFrame).result == Result::Packet);
    CHECK(b.pop(now, kFrame).result == Result::Lost);  // 3 never arrives
    b.push(packet(4), 4 * kFrame);
    const auto f = b.pop(now += kFrame, kFrame);
    CHECK(f.result == Result::Packet);
    CHECK(f.payload[0] == 4);
}

TEST_CASE("packets that come too late are counted and ignored") {
    JitterBuffer b;
    for (const int n : {0, 2, 3, 4})
        b.push(packet(n, n == 0), 0);
    double now = 0;
    firstSound(b, now);
    b.pop(now += kFrame, kFrame);
    b.push(packet(1), now);
    CHECK(b.stats().late == 1);
    CHECK(b.pop(now += kFrame, kFrame).payload[0] == 2);
}
