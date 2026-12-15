#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <random>
#include <vector>

#include "core/rtp.hpp"
#include "core/time_stretch.hpp"

using namespace openspeak;

TEST_CASE("a periodic signal is shortened without a jump") {
    for (const double frequency : {110.0, 150.0, 220.0, 440.0}) {
        CAPTURE(frequency);
        std::vector<float> pcm(960);
        const double step = 2 * std::numbers::pi * frequency / kSampleRate;
        for (std::size_t i = 0; i < pcm.size(); ++i)
            pcm[i] = static_cast<float>(0.5 * std::sin(step * static_cast<double>(i)));
        const float last = pcm.back();

        const auto length = shorten(pcm);
        CHECK(length <= 960 - 120);
        CHECK(length >= 480);
        CHECK(pcm[length - 1] == last);
        float jump = 0, peak = 0;
        for (std::size_t i = 1; i < length; ++i) {
            jump = std::max(jump, std::abs(pcm[i] - pcm[i - 1]));
            peak = std::max(peak, std::abs(pcm[i]));
        }
        CHECK(jump < 0.5 * step * 1.5);
        CHECK(peak == doctest::Approx(0.5).epsilon(0.05));
    }
}

TEST_CASE("noise is left alone, silence is cut") {
    std::mt19937 random{1};
    std::vector<float> noise(960);
    for (float& s : noise)
        s = static_cast<float>(random() % 2000) / 1000.0f - 1.0f;
    CHECK(shorten(noise) == 960);
    std::vector<float> silence(960);
    CHECK(shorten(silence) == 480);
    std::vector<float> tiny(100);
    CHECK(shorten(tiny) == 100);
}

TEST_CASE("stereo is cut at the same place in both channels") {
    const double step = 2 * std::numbers::pi * 220.0 / kSampleRate;
    std::vector<float> pcm(2 * 960);
    for (std::size_t i = 0; i < 960; ++i) {
        const auto sample = static_cast<float>(std::sin(step * static_cast<double>(i)));
        pcm[2 * i] = 0.5f * sample;
        pcm[2 * i + 1] = 0.25f * sample;
    }
    const auto length = shorten(pcm, 2);
    CHECK(length < pcm.size());
    CHECK(length % 2 == 0);
    for (std::size_t i = 0; i < length; i += 2)
        CHECK(pcm[i] == doctest::Approx(2 * pcm[i + 1]));
}
