#include "core/video_frame.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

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
std::vector<std::uint8_t> shrink(const std::uint8_t* pixels, std::size_t stride, int width,
                                 int height, int newWidth, int newHeight) {
    const auto columns = spans(width, newWidth), rows = spans(height, newHeight);
    std::vector<std::uint8_t> out(static_cast<std::size_t>(newWidth) * static_cast<std::size_t>(newHeight) * 4);
    // Rows are added up first: that part works on whole rows and is fast.
    std::vector<std::uint32_t> sums(static_cast<std::size_t>(width) * 4);
    auto* target = out.data();
    for (const auto& row : rows) {
        std::ranges::fill(sums, 0u);
        std::uint64_t rowWeight = 0;
        for (int y = row.first; y <= row.last; ++y) {
            const auto weight = weightOf(row, y);
            const auto* line = pixels + static_cast<std::size_t>(y) * stride;
            for (std::size_t i = 0; i < sums.size(); ++i)
                sums[i] += line[i] * weight;
            rowWeight += weight;
        }
        for (const auto& column : columns) {
            std::uint64_t blue = 0, green = 0, red = 0, total = 0;
            for (int x = column.first; x <= column.last; ++x) {
                const std::uint64_t weight = weightOf(column, x);
                const auto* sum = &sums[static_cast<std::size_t>(x) * 4];
                blue += sum[0] * weight;
                green += sum[1] * weight;
                red += sum[2] * weight;
                total += weight;
            }
            total = std::max<std::uint64_t>(1, total * rowWeight);
            *target++ = static_cast<std::uint8_t>((blue + total / 2) / total);
            *target++ = static_cast<std::uint8_t>((green + total / 2) / total);
            *target++ = static_cast<std::uint8_t>((red + total / 2) / total);
            *target++ = 255;
        }
    }
    return out;
}

}  // namespace

VideoFrame::VideoFrame(int w, int h) : width{w}, height{h} {
    const auto pixels = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    y.resize(pixels);
    u.resize(pixels / 4);
    v.resize(pixels / 4);
}

VideoFrame fromBgra(const std::uint8_t* pixels, std::size_t stride, int width, int height,
                    int maxWidth, int maxHeight) {
    if (width < 2 || height < 2)
        return {};
    if ((width > height) != (maxWidth > maxHeight))
        std::swap(maxWidth, maxHeight);
    const double scale = std::min({1.0, static_cast<double>(maxWidth) / width,
                                   static_cast<double>(maxHeight) / height});
    // An odd row or column at the edge is left out.
    int newWidth = width & ~1, newHeight = height & ~1;
    std::vector<std::uint8_t> small;
    if (scale < 1) {
        newWidth = std::max(2, static_cast<int>(std::lround(width * scale)) & ~1);
        newHeight = std::max(2, static_cast<int>(std::lround(height * scale)) & ~1);
        small = shrink(pixels, stride, width, height, newWidth, newHeight);
        pixels = small.data();
        stride = static_cast<std::size_t>(newWidth) * 4;
    }

    VideoFrame frame{newWidth, newHeight};
    const auto w = static_cast<std::size_t>(newWidth), h = static_cast<std::size_t>(newHeight);
    for (std::size_t row = 0; row < h; ++row) {
        const auto* p = pixels + row * stride;
        auto* y = &frame.y[row * w];
        for (std::size_t x = 0; x < w; ++x)
            y[x] = static_cast<std::uint8_t>(
                (47 * p[x * 4 + 2] + 157 * p[x * 4 + 1] + 16 * p[x * 4] + 128 + (16 << 8)) >> 8);
    }
    for (std::size_t row = 0; row < h / 2; ++row) {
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
    return frame;
}

void toBgra(const VideoFrame& frame, std::uint8_t* pixels, std::size_t stride) {
    const auto w = static_cast<std::size_t>(frame.width);
    for (std::size_t row = 0; row < static_cast<std::size_t>(frame.height); ++row) {
        const auto* y = &frame.y[row * w];
        const auto* u = &frame.u[row / 2 * (w / 2)];
        const auto* v = &frame.v[row / 2 * (w / 2)];
        auto* out = pixels + row * stride;
        for (std::size_t x = 0; x < w; ++x) {
            const int light = 298 * (y[x] - 16) + 128;
            const int blue = u[x / 2] - 128, red = v[x / 2] - 128;
            out[x * 4] = clamp8((light + 541 * blue) >> 8);
            out[x * 4 + 1] = clamp8((light - 55 * blue - 136 * red) >> 8);
            out[x * 4 + 2] = clamp8((light + 459 * red) >> 8);
            out[x * 4 + 3] = 255;
        }
    }
}

}  // namespace openspeak
