#pragma once

#include <cmath>
#include <cstddef>
#include <numbers>
#include <random>
#include <vector>

#include "core/rtp.hpp"

namespace openspeak {

/// Something the algorithms take for speech: a buzz with formants whose pitch
/// changes with every syllable, with or without pauses in between.
inline std::vector<float> babble(std::size_t samples, unsigned seed, float amplitude,
                                 bool pauses = true) {
    std::vector<float> out(samples);
    std::mt19937 random{seed};
    double phase = 0, pitch = 120, level = 0, target = 0;
    for (std::size_t i = 0; i < out.size(); ++i) {
        if (i % 7200 == 0) {  // a new syllable every 150 ms
            pitch = 90 + static_cast<double>(random() % 120);
            target = pauses && random() % 4 == 0 ? 0 : 0.4 + static_cast<double>(random() % 60) / 100;
        }
        level += (target - level) * 0.002;
        phase += 2 * std::numbers::pi * pitch / kSampleRate;
        double sample = 0;
        for (int h = 1; h <= 24; ++h) {
            const double f = pitch * h;
            const double formants = std::exp(-std::pow((f - 600) / 300, 2)) +
                                    0.6 * std::exp(-std::pow((f - 1500) / 400, 2)) + 0.05;
            sample += formants * std::sin(phase * h);
        }
        out[i] = static_cast<float>(sample * level) * amplitude / 2;
    }
    return out;
}

}  // namespace openspeak
