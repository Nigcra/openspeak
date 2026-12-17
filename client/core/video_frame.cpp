#include "core/video_frame.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <thread>
#include <tuple>
#include <utility>

#if defined(_M_X64) || defined(__SSE2__)
#include <emmintrin.h>
#define OPENSPEAK_SSE2
#endif

namespace openspeak {
namespace {

std::uint8_t clamp8(int value) { return static_cast<std::uint8_t>(std::clamp(value, 0, 255)); }

/// The source pixels one target pixel covers, with the weights of those at the ends.
struct Span {
    int first = 0;
    int last = 0;  ///< Inclusive.
    std::uint32_t firstWeight = 0;
    std::uint32_t lastWeight = 0;
};
constexpr std::uint32_t kWhole = 256;

std::uint32_t weightOf(const Span& span, int position) {
    return position == span.first  ? span.firstWeight
           : position == span.last ? span.lastWeight
                                   : kWhole;
}

std::vector<Span> spans(int from, int to) {
    std::vector<Span> result(static_cast<std::size_t>(to));
    const double step = static_cast<double>(from) / to;
    for (int i = 0; i < to; ++i) {
        const double begin = i * step;
        const double end = std::min<double>(from, begin + step);
        auto& span = result[static_cast<std::size_t>(i)];
        span.first = static_cast<int>(begin);
        span.last = std::clamp(static_cast<int>(std::ceil(end)) - 1, span.first, from - 1);
        span.firstWeight = static_cast<std::uint32_t>((std::min(end, span.first + 1.0) - begin) * kWhole);
        span.lastWeight = static_cast<std::uint32_t>((end - span.last) * kWhole);
    }
    return result;
}

/// Averages all source pixels a target pixel covers, which keeps small text readable.
/// Splits `count` rows into bands for a few threads at once: a large screen takes too long for one.
/// Games keep cores busy too, so it uses at most four.
template <typename Work>
void inBands(std::size_t count, const Work& work) {
    // Below this, starting threads costs more than it saves.
    constexpr std::size_t kMinRows = 64;
    const auto cores = static_cast<std::size_t>(std::max(1u, std::thread::hardware_concurrency()));
    const auto bands = std::clamp<std::size_t>(std::min(cores / 2, count / kMinRows), 1, 4);
    if (bands == 1) {
        work(std::size_t{0}, count);
        return;
    }
    std::vector<std::jthread> helpers;
    helpers.reserve(bands - 1);
    const auto band = (count + bands - 1) / bands;
    for (std::size_t b = 1; b < bands; ++b)
        if (const auto begin = b * band; begin < count)
            helpers.emplace_back([&work, begin, end = std::min(count, begin + band)] { work(begin, end); });
    work(std::size_t{0}, std::min(count, band));
}  // The helpers finish when they go.

/// What one target column adds up: always `Taps` source pixels, the missing ones weighing nothing,
/// so that the loop has a fixed length and becomes fast.
template <int Taps>
void shrinkRow(const std::uint32_t* sums, const std::size_t* offsets, const double* weights,
               const double* columnScales, std::size_t columns, double rowScale, std::uint8_t* target) {
    for (std::size_t c = 0; c < columns; ++c) {
        // Each product is a whole number far below 2^53, so doubles add them up exactly.
        double blue = 0, green = 0, red = 0;
        for (int t = 0; t < Taps; ++t) {
            const auto* sum = sums + offsets[c * Taps + t];
            const double weight = weights[c * Taps + t];
            blue += static_cast<double>(static_cast<std::int32_t>(sum[0])) * weight;
            green += static_cast<double>(static_cast<std::int32_t>(sum[1])) * weight;
            red += static_cast<double>(static_cast<std::int32_t>(sum[2])) * weight;
        }
        // Multiplying is much faster than dividing. The tiny addition rounds halves up as dividing
        // did: closer to a half than that a quotient cannot be.
        const double scale = columnScales[c] * rowScale;
        *target++ = static_cast<std::uint8_t>(blue * scale + 0.5 + 1e-9);
        *target++ = static_cast<std::uint8_t>(green * scale + 0.5 + 1e-9);
        *target++ = static_cast<std::uint8_t>(red * scale + 0.5 + 1e-9);
        *target++ = 255;
    }
}

/// Averages all source pixels a target pixel covers, which keeps small text readable.
std::vector<std::uint8_t> shrink(const std::uint8_t* pixels, std::size_t stride, int width,
                                 int height, int newWidth, int newHeight) {
    const auto columns = spans(width, newWidth), rows = spans(height, newHeight);
    int taps = 1;
    for (const auto& column : columns)
        taps = std::max(taps, column.last - column.first + 1);
    // Common sizes get a loop of their own length; anything else the next larger one.
    taps = taps <= 2 ? 2 : taps <= 3 ? 3 : taps <= 4 ? 4 : taps;
    const auto count = columns.size() * static_cast<std::size_t>(taps);
    std::vector<std::size_t> offsets(count, 0);
    std::vector<double> weights(count, 0), columnScales;
    columnScales.reserve(columns.size());
    for (std::size_t c = 0; c < columns.size(); ++c) {
        const auto& column = columns[c];
        std::uint32_t total = 0;
        for (int x = column.first; x <= column.last; ++x) {
            const auto at = c * static_cast<std::size_t>(taps) + static_cast<std::size_t>(x - column.first);
            offsets[at] = static_cast<std::size_t>(x) * 4;
            weights[at] = weightOf(column, x);
            total += weightOf(column, x);
        }
        columnScales.push_back(1.0 / std::max(1u, total));
    }

    std::vector<std::uint8_t> out(static_cast<std::size_t>(newWidth) * static_cast<std::size_t>(newHeight) * 4);
    const auto rowBytes = static_cast<std::size_t>(newWidth) * 4;
    inBands(rows.size(), [&](std::size_t begin, std::size_t end) {
        // Rows are added up first: that part works on whole rows and is fast.
        std::vector<std::uint32_t> sums(static_cast<std::size_t>(width) * 4);
        for (auto r = begin; r < end; ++r) {
            const auto& row = rows[r];
            auto* target = out.data() + r * rowBytes;
            std::ranges::fill(sums, 0u);
            std::uint32_t rowWeight = 0;
            for (int y = row.first; y <= row.last; ++y) {
                const auto weight = weightOf(row, y);
                const auto* line = pixels + static_cast<std::size_t>(y) * stride;
                for (std::size_t i = 0; i < sums.size(); ++i)
                    sums[i] += line[i] * weight;
                rowWeight += weight;
            }
            const double rowScale = 1.0 / std::max(1u, rowWeight);
            const auto args = std::tuple{sums.data(), offsets.data(), weights.data(), columnScales.data(),
                                         columns.size(), rowScale, target};
            switch (taps) {
            case 2: std::apply(shrinkRow<2>, args); break;
            case 3: std::apply(shrinkRow<3>, args); break;
            case 4: std::apply(shrinkRow<4>, args); break;
            default:
                // Seldom: a picture more than four times as wide as it is sent.
                for (std::size_t c = 0; c < columns.size(); ++c) {
                    double blue = 0, green = 0, red = 0;
                    for (int t = 0; t < taps; ++t) {
                        const auto at = c * static_cast<std::size_t>(taps) + static_cast<std::size_t>(t);
                        const auto* sum = &sums[offsets[at]];
                        blue += static_cast<double>(sum[0]) * weights[at];
                        green += static_cast<double>(sum[1]) * weights[at];
                        red += static_cast<double>(sum[2]) * weights[at];
                    }
                    const double scale = columnScales[c] * rowScale;
                    auto* pixel = target + c * 4;
                    pixel[0] = static_cast<std::uint8_t>(blue * scale + 0.5 + 1e-9);
                    pixel[1] = static_cast<std::uint8_t>(green * scale + 0.5 + 1e-9);
                    pixel[2] = static_cast<std::uint8_t>(red * scale + 0.5 + 1e-9);
                    pixel[3] = 255;
                }
            }
        }
    });
    return out;
}

/// One row in the colors of a screen, two pixels for each pair of `u` and `v`.
void toBgraRow(const std::uint8_t* y, const std::uint8_t* u, const std::uint8_t* v, std::size_t width,
               std::uint8_t* out) {
    std::size_t x = 0;
#ifdef OPENSPEAK_SSE2
    // Eight at once, with exactly the numbers from below: every pixel of every picture somebody
    // watches comes through here.
    const auto zero = _mm_setzero_si128();
    const auto pair = [](int first, int second) {
        return _mm_set1_epi32(static_cast<int>(static_cast<std::uint32_t>(second) << 16 | (first & 0xffff)));
    };
    const auto forBlue = pair(298, 541), forRed = pair(298, 459), forGreen = pair(298, -55), forRest = pair(-136, 128);
    for (; x + 8 <= width; x += 8) {
        const auto load4 = [](const std::uint8_t* from) {
            int four = 0;
            std::memcpy(&four, from, 4);
            return _mm_cvtsi32_si128(four);
        };
        const auto chroma = [&](const std::uint8_t* from) {
            const auto four = load4(from + x / 2);
            return _mm_sub_epi16(_mm_unpacklo_epi8(_mm_unpacklo_epi8(four, four), zero), _mm_set1_epi16(128));
        };
        const auto light = _mm_sub_epi16(
            _mm_unpacklo_epi8(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(y + x)), zero), _mm_set1_epi16(16));
        const auto blue = chroma(u), red = chroma(v), one = _mm_set1_epi16(1);
        const auto lightBlueLow = _mm_unpacklo_epi16(light, blue), lightBlueHigh = _mm_unpackhi_epi16(light, blue);
        const auto lightRedLow = _mm_unpacklo_epi16(light, red), lightRedHigh = _mm_unpackhi_epi16(light, red);
        const auto half = _mm_set1_epi32(128);
        const auto joined = [](__m128i low, __m128i high) {
            return _mm_packs_epi32(_mm_srai_epi32(low, 8), _mm_srai_epi32(high, 8));
        };
        const auto b = joined(_mm_add_epi32(_mm_madd_epi16(lightBlueLow, forBlue), half),
                              _mm_add_epi32(_mm_madd_epi16(lightBlueHigh, forBlue), half));
        const auto r = joined(_mm_add_epi32(_mm_madd_epi16(lightRedLow, forRed), half),
                              _mm_add_epi32(_mm_madd_epi16(lightRedHigh, forRed), half));
        const auto g = joined(_mm_add_epi32(_mm_madd_epi16(lightBlueLow, forGreen),
                                            _mm_madd_epi16(_mm_unpacklo_epi16(red, one), forRest)),
                              _mm_add_epi32(_mm_madd_epi16(lightBlueHigh, forGreen),
                                            _mm_madd_epi16(_mm_unpackhi_epi16(red, one), forRest)));
        const auto bg = _mm_unpacklo_epi8(_mm_packus_epi16(b, b), _mm_packus_epi16(g, g));
        const auto ra = _mm_unpacklo_epi8(_mm_packus_epi16(r, r), _mm_set1_epi8(-1));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(out + x * 4), _mm_unpacklo_epi16(bg, ra));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(out + x * 4 + 16), _mm_unpackhi_epi16(bg, ra));
    }
#endif
    for (; x < width; ++x) {
        const int light = 298 * (y[x] - 16) + 128;
        const int blue = u[x / 2] - 128, red = v[x / 2] - 128;
        out[x * 4] = clamp8((light + 541 * blue) >> 8);
        out[x * 4 + 1] = clamp8((light - 55 * blue - 136 * red) >> 8);
        out[x * 4 + 2] = clamp8((light + 459 * red) >> 8);
        out[x * 4 + 3] = 255;
    }
}

}  // namespace

VideoFrame::VideoFrame(int w, int h) : width{w}, height{h} {
    const auto pixels = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    y.resize(pixels);
    u.resize(pixels / 4);
    v.resize(pixels / 4);
}

FittedSize fittedSize(int width, int height, int maxWidth, int maxHeight) {
    if (width < 2 || height < 2)
        return {};
    if ((width > height) != (maxWidth > maxHeight))
        std::swap(maxWidth, maxHeight);
    const double scale = std::min({1.0, static_cast<double>(maxWidth) / width,
                                   static_cast<double>(maxHeight) / height});
    // An odd row or column at the edge is left out.
    if (scale >= 1)
        return {width & ~1, height & ~1, false};
    return {std::max(2, static_cast<int>(std::lround(width * scale)) & ~1),
            std::max(2, static_cast<int>(std::lround(height * scale)) & ~1), true};
}

VideoFrame fromBgra(const std::uint8_t* pixels, std::size_t stride, int width, int height,
                    int maxWidth, int maxHeight) {
    const auto [newWidth, newHeight, smaller] = fittedSize(width, height, maxWidth, maxHeight);
    if (newWidth == 0)
        return {};
    std::vector<std::uint8_t> small;
    if (smaller) {
        small = shrink(pixels, stride, width, height, newWidth, newHeight);
        pixels = small.data();
        stride = static_cast<std::size_t>(newWidth) * 4;
    }

    VideoFrame frame{newWidth, newHeight};
    const auto w = static_cast<std::size_t>(newWidth), h = static_cast<std::size_t>(newHeight);
    // In pairs of rows, which share their colour.
    inBands(h / 2, [&](std::size_t begin, std::size_t end) {
        for (auto row = 2 * begin; row < 2 * end; ++row) {
            const auto* p = pixels + row * stride;
            auto* y = &frame.y[row * w];
            for (std::size_t x = 0; x < w; ++x)
                y[x] = static_cast<std::uint8_t>(
                    (47 * p[x * 4 + 2] + 157 * p[x * 4 + 1] + 16 * p[x * 4] + 128 + (16 << 8)) >> 8);
        }
        for (auto row = begin; row < end; ++row) {
            const auto* a = pixels + 2 * row * stride;
            const auto* b = a + stride;
            auto* u = &frame.u[row * (w / 2)];
            auto* v = &frame.v[row * (w / 2)];
            for (std::size_t x = 0; x < w / 2; ++x) {
                const auto* c = a + x * 8;
                const auto* d = b + x * 8;
                const int blue = c[0] + c[4] + d[0] + d[4];
                const int green = c[1] + c[5] + d[1] + d[5];
                const int red = c[2] + c[6] + d[2] + d[6];
                u[x] = static_cast<std::uint8_t>((-26 * red - 86 * green + 112 * blue + 512 + (128 << 10)) >> 10);
                v[x] = static_cast<std::uint8_t>((112 * red - 102 * green - 10 * blue + 512 + (128 << 10)) >> 10);
            }
        }
    });
    return frame;
}

void toBgra(const VideoFrame& frame, std::uint8_t* pixels, std::size_t stride) {
    const auto w = static_cast<std::size_t>(frame.width);
    // In pairs of rows, which share their colour.
    inBands(static_cast<std::size_t>(frame.height) / 2, [&](std::size_t begin, std::size_t end) {
        for (auto row = 2 * begin; row < 2 * end; ++row)
            toBgraRow(&frame.y[row * w], &frame.u[row / 2 * (w / 2)], &frame.v[row / 2 * (w / 2)], w,
                      pixels + row * stride);
    });
}

}  // namespace openspeak
