#include "core/time_stretch.hpp"

#include <algorithm>
#include <cmath>

namespace openspeak {
namespace {

constexpr std::size_t kMinLag = 120;  // 2.5 ms, 400 Hz
constexpr std::size_t kMaxLag = 480;  // 10 ms
constexpr double kMinCorrelation = 0.85;
/// Mean square below which a cut is inaudible wherever it is made.
constexpr double kSilence = 1e-6;

}  // namespace

std::size_t shorten(std::span<float> pcm, std::size_t channels) {
    // Fading from x[i] to x[i + lag] over `lag` frames removes `lag` frames. The place is
    // found in what all channels have in common.
    const std::size_t frames = pcm.size() / channels;
    const auto at = [&](std::size_t frame) {
        float sum = 0;
        for (std::size_t c = 0; c < channels; ++c)
            sum += pcm[frame * channels + c];
        return sum / static_cast<float>(channels);
    };
    const std::size_t maxLag = std::min(kMaxLag, frames / 2);
    if (maxLag < kMinLag)
        return pcm.size();

    double bestCorrelation = 0;
    std::size_t bestLag = 0;
    for (std::size_t lag = kMinLag; lag <= maxLag; ++lag) {
        double cross = 0, a = 0, b = 0;
        for (std::size_t i = 0; i < lag; i += 2) {  // Every other sample is precise enough.
            const double x = at(i), y = at(i + lag);
            cross += x * y;
            a += x * x;
            b += y * y;
        }
        const double samples = static_cast<double>(lag) / 2;
        const bool silent = a / samples < kSilence && b / samples < kSilence;
        const double correlation = silent ? 1 : cross / std::sqrt(a * b + 1e-12);
        // Prefer longer cuts among equally good ones; they get the job done sooner.
        if (correlation >= bestCorrelation - 0.01) {
            bestCorrelation = std::max(bestCorrelation, correlation);
            bestLag = lag;
        }
    }
    if (bestCorrelation < kMinCorrelation)
        return pcm.size();

    const std::size_t cut = bestLag * channels;
    for (std::size_t i = 0; i < cut; ++i) {
        const float t = static_cast<float>(i / channels) / static_cast<float>(bestLag);
        pcm[i] = pcm[i] * (1 - t) + pcm[i + cut] * t;
    }
    std::copy(pcm.begin() + static_cast<std::ptrdiff_t>(2 * cut), pcm.end(),
              pcm.begin() + static_cast<std::ptrdiff_t>(cut));
    return pcm.size() - cut;
}

}  // namespace openspeak
