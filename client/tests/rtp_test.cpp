#include <doctest/doctest.h>

#include <array>

#include "core/rtp.hpp"
#include "core/sample_ring.hpp"

using namespace openspeak;

namespace {
std::vector<std::byte> bytes(std::initializer_list<int> values) {
    std::vector<std::byte> out;
    for (const int v : values)
        out.push_back(static_cast<std::byte>(v));
    return out;
}
}  // namespace

TEST_CASE("RTP survives a round trip") {
    RtpPacket in;
    in.sequence = 65535;
    in.timestamp = 0xfedcba98;
    in.ssrc = 0x12345678;
    in.marker = true;
    in.payload = {1, 2, 255};
    const auto out = parseRtp(serializeRtp(in));
    REQUIRE(out);
    CHECK(out->sequence == in.sequence);
    CHECK(out->timestamp == in.timestamp);
    CHECK(out->ssrc == in.ssrc);
    CHECK(out->marker);
    CHECK_FALSE(out->speaker);
    CHECK(out->payload == in.payload);
}

TEST_CASE("whispers are marked in the packet") {
    RtpPacket in;
    in.payload = {1, 2};
    in.whisperId = 7;
    const auto sent = serializeRtp(in);
    REQUIRE(parseRtp(sent));
    CHECK(parseRtp(sent)->speaker == 7);
    CHECK(parseRtp(sent)->payload == in.payload);
    CHECK_FALSE(parseRtp(sent)->whispered);
    const auto received = parseRtp(bytes({0x82, 111, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0,  // two CSRCs
                                          0, 0, 0, 42, 0, 0, 0, 1, 9}));
    REQUIRE(received);
    CHECK(received->speaker == 42);
    CHECK(received->whispered);
    CHECK_FALSE(received->screenSound);
}

TEST_CASE("the sound of screens is marked apart from voice") {
    const auto received = parseRtp(bytes({0x82, 111, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0,  // two CSRCs
                                          0, 0, 0, 42, 0, 0, 0, 2, 9}));
    REQUIRE(received);
    CHECK(received->speaker == 42);
    CHECK(received->screenSound);
    CHECK_FALSE(received->whispered);
    const auto again = parseRtp(serializeRtp(*received));
    REQUIRE(again);
    CHECK((again->speaker == 42 && again->screenSound && again->payload == received->payload));
}

TEST_CASE("speaking with priority is marked") {
    const auto received = parseRtp(bytes({0x82, 111, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0,  // two CSRCs
                                          0, 0, 0, 42, 0, 0, 0, 3, 9}));
    REQUIRE(received);
    CHECK(received->speaker == 42);
    CHECK(received->priority);
    CHECK_FALSE(received->whispered);
    CHECK_FALSE(received->screenSound);
    const auto again = parseRtp(serializeRtp(*received));
    REQUIRE(again);
    CHECK((again->speaker == 42 && again->priority));

    RtpPacket sent;
    sent.payload = {1};
    sent.whisperId = kPrioritySpeech;
    CHECK(parseRtp(serializeRtp(sent))->speaker == 0xffffffffu);
}

TEST_CASE("RTP optional parts are skipped") {
    const auto packet = parseRtp(bytes({0xb1, 111, 0, 7, 0, 0, 0, 1, 0, 0, 0, 2,  // P, X, one CSRC
                                        0, 0, 0, 42,                              // CSRC
                                        0xbe, 0xde, 0, 1, 9, 9, 9, 9,             // extension
                                        5, 6, 0, 2}));                            // payload, padding
    REQUIRE(packet);
    CHECK(packet->speaker == 42);
    CHECK(packet->payload == std::vector<std::uint8_t>{5, 6});
}

TEST_CASE("malformed RTP is rejected") {
    CHECK_FALSE(parseRtp({}));
    CHECK_FALSE(parseRtp(bytes({0x80, 200, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 1})));   // RTCP
    CHECK_FALSE(parseRtp(bytes({0x8f, 111, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 1})));   // CSRCs missing
    CHECK_FALSE(parseRtp(bytes({0x90, 111, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 1})));   // extension missing
    CHECK_FALSE(parseRtp(bytes({0x90, 111, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 255, 255, 1})));
    CHECK_FALSE(parseRtp(bytes({0xa0, 111, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 1, 99})));  // padding
}

TEST_CASE("sequence numbers are unwrapped") {
    SequenceUnwrapper u;
    CHECK(u.unwrap(65534) == 65534);
    CHECK(u.unwrap(1) == 65537);
    CHECK(u.unwrap(65535) == 65535);
    CHECK(u.unwrap(2) == 65538);
}

TEST_CASE("sample ring keeps order across the wrap and never reads partially") {
    SampleRing ring{5};
    std::array<float, 3> out{};
    CHECK_FALSE(ring.read(out));
    for (float base = 0; base < 30; base += 3) {
        const std::array in{base, base + 1, base + 2};
        REQUIRE(ring.write(in) == 3);
        REQUIRE(ring.read(out));
        CHECK(out == in);
    }
    const std::array<float, 7> tooMuch{};
    CHECK(ring.write(tooMuch) == 5);
}

TEST_CASE("the loss a receiver reports is found for the right stream") {
    // A receiver report of 0x11111111 with two blocks, then a picture loss indication.
    const auto report = bytes({0x82, 201, 0, 13, 0x11, 0x11, 0x11, 0x11,
                               0x22, 0x22, 0x22, 0x22, 64, 0, 0, 5, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                               0x33, 0x33, 0x33, 0x33, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                               0x81, 206, 0, 2, 0x11, 0x11, 0x11, 0x11, 0x22, 0x22, 0x22, 0x22});
    REQUIRE(reportedLoss(report, 0x22222222));
    CHECK(*reportedLoss(report, 0x22222222) == doctest::Approx(0.25));
    CHECK(reportedLoss(report, 0x33333333) == 0.0);
    CHECK_FALSE(reportedLoss(report, 0x44444444));
    CHECK_FALSE(reportedLoss(bytes({0x82, 201, 0, 40, 1, 2}), 0x22222222));  // Cut off.
}
