#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <random>
#include <utility>
#include <vector>

#include "core/rtp.hpp"
#include "core/voice_gate.hpp"
#include "core/voice_processor.hpp"
#include "tests/signals.hpp"

using namespace openspeak;

namespace {

constexpr std::size_t kBlock = VoiceProcessor::kBlock;
constexpr std::size_t kSecond = 100;  // blocks

std::span<float, kBlock> block(std::vector<float>& v, std::size_t n) {
    return std::span{v}.subspan(n * kBlock).first<kBlock>();
}

float level(const std::vector<float>& v, std::size_t fromBlock) {
    return levelDb(std::span{v}.subspan(fromBlock * kBlock));
}

}  // namespace

TEST_CASE("echo of the speakers is removed") {
    auto far = babble(10 * kSecond * kBlock, 1, 0.5f);
    // The room: 45 ms later, quieter and with two reflections.
    std::vector<float> microphone(far.size());
    for (std::size_t i = 0; i < far.size(); ++i)
        for (const auto& [delay, gain] : {std::pair{2160u, 0.3f}, {2700u, 0.12f}, {3900u, 0.05f}})
            if (i >= delay)
                microphone[i] += gain * far[i - delay];
    const float before = level(microphone, 5 * kSecond);

    VoiceProcessor processor{{true, false, false}};
    for (std::size_t n = 0; n < 10 * kSecond; ++n) {
        processor.playback(block(far, n));
        processor.capture(block(microphone, n));
    }
    const float after = level(microphone, 5 * kSecond);
    MESSAGE("echo ", before, " dB -> ", after, " dB");
    CHECK(before - after > 25);
}

TEST_CASE("the own voice survives while nobody else talks") {
    auto voice = babble(8 * kSecond * kBlock, 2, 0.3f);
    std::vector<float> silence(voice.size());
    const float before = level(voice, 3 * kSecond);
    VoiceProcessor processor{{true, true, false}};
    for (std::size_t n = 0; n < 8 * kSecond; ++n) {
        processor.playback(block(silence, n));
        processor.capture(block(voice, n));
    }
    const float after = level(voice, 3 * kSecond);
    MESSAGE("voice ", before, " dB -> ", after, " dB");
    CHECK(std::abs(before - after) < 4);
}

TEST_CASE("constant noise is suppressed") {
    std::mt19937 random{3};
    std::vector<float> noise(6 * kSecond * kBlock);
    for (float& s : noise)
        s = (static_cast<float>(random() % 2000) / 1000.0f - 1.0f) * 0.02f;
    const float before = level(noise, 4 * kSecond);
    VoiceProcessor processor{{false, true, false}};
    for (std::size_t n = 0; n < 6 * kSecond; ++n)
        processor.capture(block(noise, n));
    const float after = level(noise, 4 * kSecond);
    MESSAGE("noise ", before, " dB -> ", after, " dB");
    CHECK(before - after > 12);
}

TEST_CASE("quiet and loud talkers end up at a similar volume") {
    const auto processed = [](float amplitude) {
        auto voice = babble(20 * kSecond * kBlock, 5, amplitude);
        const float before = level(voice, 15 * kSecond);
        VoiceProcessor processor{{false, false, true}};
        for (std::size_t n = 0; n < 20 * kSecond; ++n)
            processor.capture(block(voice, n));
        const float after = level(voice, 15 * kSecond);
        MESSAGE("agc ", before, " dB -> ", after, " dB");
        return std::pair{before, after};
    };
    const auto quiet = processed(0.03f);
    const auto loud = processed(0.6f);
    CHECK(quiet.second > quiet.first + 10);
    CHECK(loud.second - quiet.second < (loud.first - quiet.first) / 2);
    CHECK(loud.second < -3);
}

TEST_CASE("everything switched off leaves the signal alone") {
    auto voice = babble(kSecond * kBlock, 4, 0.3f);
    const auto original = voice;
    VoiceProcessor processor{{true, true, true}};
    processor.configure({false, false, false});
    for (std::size_t n = 0; n < kSecond; ++n)
        processor.capture(block(voice, n));
    double difference = 0;
    for (std::size_t i = 0; i < voice.size(); ++i)
        difference = std::max(difference, static_cast<double>(std::abs(voice[i] - original[i])));
    CHECK(difference < 1e-3);
}

TEST_CASE("the level that decides about sending is measured before the volume is evened out") {
    // Talking, then a quiet room. Evening out the volume lifts the room as well, so the level
    // after it would keep voice activation open.
    std::mt19937 random{7};
    auto signal = babble(12 * kSecond * kBlock, 6, 0.05f);
    for (std::size_t i = 8 * kSecond * kBlock; i < signal.size(); ++i)
        signal[i] = (static_cast<float>(random() % 2000) / 1000.0f - 1.0f) * 0.002f;
    VoiceProcessor processor{{false, false, true}};
    const auto original = signal;
    std::vector<double> energy;
    for (std::size_t n = 0; n < 12 * kSecond; ++n)
        energy.push_back(processor.capture(block(signal, n)));
    const auto measured = [&](std::size_t from, std::size_t to) {
        double sum = 0;
        for (std::size_t n = from; n < to; ++n)
            sum += energy[n];
        return levelDb(sum, (to - from) * kBlock);
    };
    const auto before = [&](std::size_t from, std::size_t to) {
        return levelDb(std::span{original}.subspan(from * kBlock, (to - from) * kBlock));
    };
    const float voice = measured(4 * kSecond, 8 * kSecond);
    const float room = measured(10 * kSecond, 12 * kSecond);
    const float roomAfter = level(signal, 10 * kSecond);
    MESSAGE("voice ", voice, " dB, room ", room, " dB, room after evening out ", roomAfter, " dB");
    CHECK(voice == doctest::Approx(before(4 * kSecond, 8 * kSecond)).epsilon(0.03));
    CHECK(room == doctest::Approx(before(10 * kSecond, 12 * kSecond)).epsilon(0.03));
    CHECK(voice - room > 20);
}
