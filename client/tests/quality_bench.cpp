// How good shared screens look: plays made-up clips through the encoders and compares what a
// viewer would see with the original, at the size of the original. Not part of ctest, as it takes
// minutes and its numbers are for people to compare. See docs/screen-quality-plan.md, step 0.
//
//   openspeak-quality [--clips text,colors,game] [--codecs vp9,h264] [--kbps 4000,12000]
//                     [--sizes 1080,1440] [--source 2560x1440] [--fps 15|30|60]
//                     [--vp9-speed 5..9] [--h264 rc=1,quality=80,buffer=250] [--h264-software]
//                     [--gpu] [--csv file]

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "core/h264_codec.hpp"
#include "core/video_codec.hpp"
#include "core/video_frame.hpp"

#ifdef _WIN32
#include <windows.h>

#include <d3d11.h>
#include <timeapi.h>
#include <wrl/client.h>

#include "core/gpu_frame_windows.hpp"
#undef small  // A macro of the Windows headers.
#endif

using namespace openspeak;

namespace {

constexpr const char* kUsage = R"(openspeak-quality: how good shared screens look

  --clips <list>      text, colors, game (default: all)
  --codecs <list>     vp9, h264 (default: both); none shows what converting and
                      scaling alone cost, the best any codec can do
  --kbps <list>       bitrates in kbit/s (default: 4000,12000)
  --sizes <list>      sent heights, 1080 or 1440 or 2160 (default: 1080,1440)
  --source <WxH>      size of the made-up screen (default: 2560x1440)
  --fps <n>           instead of each clip's own (text 15, colors 15, game 60)
  --vp9-speed <n>     fixed VP9 speed 5..9 instead of the one it chooses
  --h264 <settings>   rc=<0 constant, 1 variable, 3 quality, 4 low delay>,
                      quality=<0..100>, buffer=<ms>, refine=<quantizer 0..51
                      for pictures that did not change>, refresh=<a key frame
                      after a picture that changed stayed the same n times>
  --h264-software     Windows' own H.264 encoder when no graphics card has one
  --gpu               H.264 pictures go through the graphics card, as when sharing
  --csv <file>        also write the results there
  --repeat-ms <n>     how often a picture that did not change goes again (default 200)
  --trace             each scored picture: time, part, size sent since, score

Scores compare what a viewer sees with the original screen: PSNR in dB over red,
green and blue (higher is better, above 40 hardly any difference), SSIM of the
brightness (1 is identical). "still" is the end of the first still part,
"motion" the average while moving, "after" one second after moving stopped.
)";

using Pixels = std::vector<std::uint8_t>;  // BGRA

struct Color {
    std::uint8_t r, g, b;
};

void put(Pixels& pixels, int width, int x, int y, Color c) {
    auto* p = &pixels[(static_cast<std::size_t>(y) * static_cast<std::size_t>(width) + static_cast<std::size_t>(x)) * 4];
    p[0] = c.b;
    p[1] = c.g;
    p[2] = c.r;
    p[3] = 255;
}

void fill(Pixels& pixels, int width, int x0, int y0, int x1, int y1, Color c) {
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x)
            put(pixels, width, x, y, c);
}

std::uint32_t hash(std::uint32_t a, std::uint32_t b) {
    std::uint32_t h = a * 0x9e3779b1u ^ (b + 0x7f4a7c15u + (a << 6) + (a >> 2));
    h ^= h >> 16;
    h *= 0x85ebca6bu;
    h ^= h >> 13;
    h *= 0xc2b2ae35u;
    h ^= h >> 16;
    return h;
}

/// Small letters of 5 x 9 pixels made of strokes, as fonts of 11 or 12 pixels look on screens.
class Font {
public:
    static constexpr int kWidth = 5, kHeight = 9, kCell = 8, kLine = 18;

    Font() {
        std::mt19937 random{7};
        for (auto& glyph : glyphs_) {
            glyph.fill(false);
            const int strokes = 2 + static_cast<int>(random() % 3);
            for (int s = 0; s < strokes; ++s) {
                switch (random() % 4) {
                case 0: {  // Down.
                    const int x = static_cast<int>(random() % kWidth);
                    const int top = static_cast<int>(random() % 4);
                    for (int y = top; y < kHeight; ++y)
                        glyph[static_cast<std::size_t>(y * kWidth + x)] = true;
                    break;
                }
                case 1: {  // Across.
                    const int y = 2 + static_cast<int>(random() % 7);
                    for (int x = 0; x < kWidth; ++x)
                        glyph[static_cast<std::size_t>(y * kWidth + x)] = true;
                    break;
                }
                case 2:  // Round.
                    for (int y = 4; y < kHeight; ++y)
                        for (int x = 0; x < kWidth; ++x)
                            if ((y == 4 || y == 8) ? (x > 0 && x < 4) : (x == 0 || x == 4))
                                glyph[static_cast<std::size_t>(y * kWidth + x)] = true;
                    break;
                default:  // Slanted.
                    for (int y = 4; y < kHeight; ++y)
                        glyph[static_cast<std::size_t>(y * kWidth + std::min(kWidth - 1, (y - 4) * kWidth / 5))] = true;
                }
            }
        }
    }

    bool ink(int glyph, int x, int y) const {
        return glyphs_[static_cast<std::size_t>(glyph) % glyphs_.size()][static_cast<std::size_t>(y * kWidth + x)];
    }

private:
    std::array<std::array<bool, kWidth * kHeight>, 64> glyphs_{};
};

const Font& font() {
    static const Font f;
    return f;
}

/// A page of text that goes on forever, with words, lines of different length and indentation.
/// `palette` colors words, as editors do with code.
struct Page {
    Page(Color background, std::vector<Color> palette, std::uint32_t seed)
        : background{background}, palette{std::move(palette)}, seed{seed} {}

    Color background;
    std::vector<Color> palette;
    std::uint32_t seed = 1;

    struct Cell {
        int glyph = -1;  ///< None for a space.
        Color color{};
    };

    const std::vector<Cell>& line(int row) const {
        auto it = lines_.find(row);
        if (it != lines_.end())
            return it->second;
        std::vector<Cell> cells;
        const auto h = hash(seed, static_cast<std::uint32_t>(row));
        if (h % 7 != 0) {  // Some lines stay empty.
            const int indent = static_cast<int>(h >> 8) % 4 * 4;
            const int length = indent + 20 + static_cast<int>(h >> 12) % 200;
            cells.resize(static_cast<std::size_t>(length));
            Color color = palette[0];
            bool space = true;
            for (int col = indent; col < length; ++col) {
                const auto c = hash(h, static_cast<std::uint32_t>(col));
                if (!space && c % 6 == 0) {
                    space = true;
                    continue;
                }
                if (space)
                    color = palette[(c >> 4) % palette.size()];
                space = false;
                cells[static_cast<std::size_t>(col)] = {static_cast<int>(c >> 10) % 64, color};
            }
        }
        return lines_.emplace(row, std::move(cells)).first->second;
    }

    /// Fills the rectangle with the page, `offset` pixels further down.
    void draw(Pixels& pixels, int width, int x0, int y0, int x1, int y1, int offset) const {
        fill(pixels, width, x0, y0, x1, y1, background);
        for (int y = y0; y < y1; ++y) {
            const int pageY = y - y0 + offset;
            const int row = pageY / Font::kLine;
            const int gy = pageY % Font::kLine - 4;
            if (gy < 0 || gy >= Font::kHeight)
                continue;
            const auto& cells = line(row);
            for (int x = x0 + 8; x < x1; ++x) {
                const int col = (x - x0 - 8) / Font::kCell;
                const int gx = (x - x0 - 8) % Font::kCell - 1;
                if (col >= static_cast<int>(cells.size()))
                    break;
                const auto& cell = cells[static_cast<std::size_t>(col)];
                if (cell.glyph >= 0 && gx >= 0 && gx < Font::kWidth && font().ink(cell.glyph, gx, gy))
                    put(pixels, width, x, y, cell.color);
            }
        }
    }

private:
    mutable std::map<int, std::vector<Cell>> lines_;
};

enum class Phase { Still, Motion, After };

struct Clip {
    std::string name;
    int fps = 15;
    int ms = 8000;
    /// Draws the screen as it is at `ms`.
    std::function<void(int ms, Pixels&)> draw;
    std::function<Phase(int ms)> phase;
};

/// A window with a side bar and a title, whose text stands still, scrolls for three seconds and
/// stands still again.
Clip textClip(const std::string& name, int width, int height, Page page, Page side, Color bar) {
    Clip clip;
    clip.name = name;
    clip.phase = [](int ms) { return ms < 3000 ? Phase::Still : ms < 6000 ? Phase::Motion : Phase::After; };
    clip.draw = [=](int ms, Pixels& pixels) {
        const int offset = ms < 3000 ? 0 : (std::min(ms, 6000) - 3000) * 3 / 5;  // 600 pixels per second
        fill(pixels, width, 0, 0, width, 40, bar);
        side.draw(pixels, width, 0, 40, 260, height, 0);
        fill(pixels, width, 260, 40, 262, height, bar);
        page.draw(pixels, width, 262, 40, width, height, offset);
    };
    return clip;
}

Clip lightText(int width, int height) {
    return textClip("text", width, height, Page{{250, 249, 247}, {{30, 30, 30}}, 1},
                    Page{{236, 236, 240}, {{60, 60, 70}}, 2}, {210, 212, 218});
}

Clip coloredText(int width, int height) {
    return textClip("colors", width, height,
                    Page{{30, 31, 34},
                         {{212, 212, 212}, {230, 90, 90}, {110, 200, 120}, {100, 150, 250}, {240, 180, 70}, {200, 120, 220}},
                         3},
                    Page{{24, 25, 28}, {{150, 150, 160}, {100, 150, 250}}, 4}, {45, 46, 52});
}

/// A landscape that the camera runs through, with things moving in it and a display in front
/// that stands still, as in games.
Clip game(int width, int height) {
    constexpr int kMs = 6000;
    constexpr double kSpeed = 0.36;  // pixels per millisecond
    const int textureWidth = width + static_cast<int>(kMs * kSpeed) + 4;
    const int textureHeight = height + 160;
    auto texture = std::make_shared<std::vector<std::array<float, 3>>>(
        static_cast<std::size_t>(textureWidth) * static_cast<std::size_t>(textureHeight));
    // Noise of a few sizes: hills, bushes, grass.
    const auto noise = [](int x, int y, int scale, std::uint32_t seed) {
        const auto value = [&](int gx, int gy) { return (hash(seed, static_cast<std::uint32_t>(gx * 73856093 ^ gy * 19349663)) & 0xffff) / 65535.0f; };
        const int gx = x / scale, gy = y / scale;
        const float fx = static_cast<float>(x % scale) / scale, fy = static_cast<float>(y % scale) / scale;
        const float sx = fx * fx * (3 - 2 * fx), sy = fy * fy * (3 - 2 * fy);
        const float top = value(gx, gy) + (value(gx + 1, gy) - value(gx, gy)) * sx;
        const float bottom = value(gx, gy + 1) + (value(gx + 1, gy + 1) - value(gx, gy + 1)) * sx;
        return top + (bottom - top) * sy;
    };
    for (int y = 0; y < textureHeight; ++y)
        for (int x = 0; x < textureWidth; ++x) {
            const float hills = noise(x, y, 256, 1), bushes = noise(x, y, 32, 2), grass = noise(x, y, 3, 3);
            const float green = 0.35f + 0.4f * hills, brown = 1 - green;
            const float light = 0.5f + 0.3f * bushes + 0.25f * (grass - 0.5f);
            (*texture)[static_cast<std::size_t>(y) * static_cast<std::size_t>(textureWidth) + static_cast<std::size_t>(x)] = {
                std::clamp(255 * light * (0.45f * brown + 0.25f * green), 0.0f, 255.0f),
                std::clamp(255 * light * (0.35f * brown + 0.75f * green), 0.0f, 255.0f),
                std::clamp(255 * light * (0.2f * brown + 0.2f * green), 0.0f, 255.0f)};
        }
    const Page hud{{20, 22, 26}, {{235, 235, 235}, {250, 210, 80}}, 5};
    Clip clip;
    clip.name = "game";
    clip.fps = 60;
    clip.ms = kMs;
    clip.phase = [](int) { return Phase::Motion; };
    clip.draw = [=](int ms, Pixels& pixels) {
        // Not in whole pixels, as in games.
        const double left = ms * kSpeed, top = 80 + 60 * std::sin(ms / 700.0);
        const int lx = static_cast<int>(left), ty = static_cast<int>(top);
        const float fx = static_cast<float>(left - lx), fy = static_cast<float>(top - ty);
        for (int y = 0; y < height; ++y) {
            const auto* row = &(*texture)[static_cast<std::size_t>(y + ty) * static_cast<std::size_t>(textureWidth) + static_cast<std::size_t>(lx)];
            const auto* below = row + textureWidth;
            for (int x = 0; x < width; ++x) {
                Color c{};
                std::uint8_t* channel[] = {&c.r, &c.g, &c.b};
                for (int i = 0; i < 3; ++i) {
                    const float upper = row[x][i] + (row[x + 1][i] - row[x][i]) * fx;
                    const float lower = below[x][i] + (below[x + 1][i] - below[x][i]) * fx;
                    *channel[i] = static_cast<std::uint8_t>(upper + (lower - upper) * fy);
                }
                put(pixels, width, x, y, c);
            }
        }
        for (int i = 0; i < 8; ++i) {
            const double cx = width * (0.1 + 0.8 * (0.5 + 0.5 * std::sin(ms / (900.0 + 130 * i) + i)));
            const double cy = height * (0.2 + 0.6 * (0.5 + 0.5 * std::cos(ms / (1100.0 + 170 * i) + 2 * i)));
            const double radius = 30 + 12 * i;
            const Color inside{static_cast<std::uint8_t>(80 + 20 * i), static_cast<std::uint8_t>(40 + 25 * (i % 4)), static_cast<std::uint8_t>(200 - 18 * i)};
            for (int y = std::max(0, static_cast<int>(cy - radius)); y < std::min(height, static_cast<int>(cy + radius)); ++y)
                for (int x = std::max(0, static_cast<int>(cx - radius)); x < std::min(width, static_cast<int>(cx + radius)); ++x) {
                    const double d = std::hypot(x - cx, y - cy);
                    if (d < radius)
                        put(pixels, width, x, y, d > radius - 4 ? Color{20, 20, 20} : inside);
                }
        }
        hud.draw(pixels, width, 24, height - 164, 544, height - 24, 0);
        fill(pixels, width, width - 344, height - 64, width - 24, height - 44, {40, 40, 40});
        fill(pixels, width, width - 340, height - 60, width - 120, height - 48, {220, 50, 50});
        fill(pixels, width, width / 2 - 12, height / 2 - 1, width / 2 + 12, height / 2 + 1, {255, 255, 255});
        fill(pixels, width, width / 2 - 1, height / 2 - 12, width / 2 + 1, height / 2 + 12, {255, 255, 255});
    };
    return clip;
}

/// What a viewer sees, at the size of the original: made larger as the viewer does, smoothly.
Pixels shown(const VideoFrame& frame, int width, int height) {
    Pixels sent(static_cast<std::size_t>(frame.width) * static_cast<std::size_t>(frame.height) * 4);
    toBgra(frame, sent.data(), static_cast<std::size_t>(frame.width) * 4);
    if (frame.width == width && frame.height == height)
        return sent;
    Pixels large(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4);
    const double sx = static_cast<double>(frame.width) / width, sy = static_cast<double>(frame.height) / height;
    for (int y = 0; y < height; ++y) {
        const double fy = std::clamp((y + 0.5) * sy - 0.5, 0.0, frame.height - 1.0);
        const int y0 = static_cast<int>(fy), y1 = std::min(y0 + 1, frame.height - 1);
        const double wy = fy - y0;
        for (int x = 0; x < width; ++x) {
            const double fx = std::clamp((x + 0.5) * sx - 0.5, 0.0, frame.width - 1.0);
            const int x0 = static_cast<int>(fx), x1 = std::min(x0 + 1, frame.width - 1);
            const double wx = fx - x0;
            for (int c = 0; c < 4; ++c) {
                const auto at = [&](int px, int py) {
                    return sent[(static_cast<std::size_t>(py) * static_cast<std::size_t>(frame.width) + static_cast<std::size_t>(px)) * 4 + static_cast<std::size_t>(c)];
                };
                const double top = at(x0, y0) + (at(x1, y0) - at(x0, y0)) * wx;
                const double bottom = at(x0, y1) + (at(x1, y1) - at(x0, y1)) * wx;
                large[(static_cast<std::size_t>(y) * static_cast<std::size_t>(width) + static_cast<std::size_t>(x)) * 4 + static_cast<std::size_t>(c)] =
                    static_cast<std::uint8_t>(std::lround(top + (bottom - top) * wy));
            }
        }
    }
    return large;
}

struct Score {
    double psnr = 0, ssim = 0;
};

Score compare(const Pixels& original, const Pixels& seen, int width, int height) {
    double squares = 0;
    for (std::size_t i = 0; i < original.size(); i += 4)
        for (std::size_t c = 0; c < 3; ++c) {
            const double d = static_cast<double>(original[i + c]) - seen[i + c];
            squares += d * d;
        }
    const double mse = squares / (static_cast<double>(width) * height * 3);
    Score score;
    score.psnr = std::min(99.0, 10 * std::log10(255.0 * 255.0 / std::max(mse, 1e-9)));
    // SSIM of the brightness, in blocks of 8 x 8.
    const auto luma = [&](const Pixels& p, int x, int y) {
        const auto* q = &p[(static_cast<std::size_t>(y) * static_cast<std::size_t>(width) + static_cast<std::size_t>(x)) * 4];
        return 0.0722 * q[0] + 0.7152 * q[1] + 0.2126 * q[2];
    };
    constexpr double c1 = 6.5025, c2 = 58.5225;
    double total = 0;
    int blocks = 0;
    for (int by = 0; by + 8 <= height; by += 8)
        for (int bx = 0; bx + 8 <= width; bx += 8) {
            double sa = 0, sb = 0, saa = 0, sbb = 0, sab = 0;
            for (int y = by; y < by + 8; ++y)
                for (int x = bx; x < bx + 8; ++x) {
                    const double a = luma(original, x, y), b = luma(seen, x, y);
                    sa += a;
                    sb += b;
                    saa += a * a;
                    sbb += b * b;
                    sab += a * b;
                }
            const double ma = sa / 64, mb = sb / 64;
            const double va = saa / 64 - ma * ma, vb = sbb / 64 - mb * mb, cov = sab / 64 - ma * mb;
            total += (2 * ma * mb + c1) * (2 * cov + c2) / ((ma * ma + mb * mb + c1) * (va + vb + c2));
            ++blocks;
        }
    score.ssim = total / std::max(blocks, 1);
    return score;
}

struct Options {
    std::vector<std::string> clips{"text", "colors", "game"};
    std::vector<std::string> codecs{"vp9", "h264"};
    std::vector<int> kbps{4000, 12000};
    std::vector<int> sizes{1080, 1440};
    int width = 2560, height = 1440;
    std::optional<int> fps;
    std::optional<int> vp9Speed;
    H264Tuning tuning;
    bool h264Software = false;
    bool gpu = false;
    bool trace = false;
    int repeatMs = 200;
    std::string csv;
};

struct Result {
    std::string clip, codec, encoder;
    int width = 0, height = 0, fps = 0, kbps = 0;
    double realKbps = 0, largestKb = 0, encodeMs = 0, slowestMs = 0;
    int pictures = 0, left = 0;  ///< Given to the encoder, and those it gave nothing for.
    std::optional<Score> still, motion, after;
    int speed = 0;  ///< VP9's at the end.
    std::string skipped;
};

#ifdef _WIN32
using Microsoft::WRL::ComPtr;

ComPtr<ID3D11Device> gpuDevice() {
    ComPtr<ID3D11Device> device;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
                                 nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, nullptr)))
        return nullptr;
    ComPtr<ID3D10Multithread> multithread;
    if (SUCCEEDED(device.As(&multithread)))
        multithread->SetMultithreadProtected(TRUE);
    return device;
}

ComPtr<ID3D11Texture2D> upload(ID3D11Device* device, const Pixels& pixels, int width, int height) {
    D3D11_TEXTURE2D_DESC description{};
    description.Width = static_cast<UINT>(width);
    description.Height = static_cast<UINT>(height);
    description.MipLevels = 1;
    description.ArraySize = 1;
    description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    description.SampleDesc.Count = 1;
    description.Usage = D3D11_USAGE_DEFAULT;
    description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA data{pixels.data(), static_cast<UINT>(width) * 4, 0};
    ComPtr<ID3D11Texture2D> texture;
    if (FAILED(device->CreateTexture2D(&description, &data, &texture)))
        throw std::runtime_error("cannot put the picture on the graphics card");
    return texture;
}
#endif

double since(std::chrono::steady_clock::time_point begin) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
}

Result run(const Clip& clip, const std::string& codec, int size, int kbps, const Options& options) {
    Result result;
    result.clip = clip.name;
    result.codec = codec;
    result.fps = options.fps.value_or(clip.fps);
    result.kbps = kbps;
    const int maxHeight = size, maxWidth = size * 16 / 9;
    const auto fitted = fittedSize(options.width, options.height, maxWidth, maxHeight);
    result.width = fitted.width;
    result.height = fitted.height;

    VideoEncoder vp9;
    VideoDecoder vp9Decoder;
    std::unique_ptr<H264Encoder> h264;
    std::unique_ptr<H264Decoder> h264Decoder;
    const bool none = codec == "none";
    if (none) {
        result.encoder = "none (conversion only)";
    } else if (codec == "vp9") {
        vp9.setTarget(kbps, result.fps);
        vp9.setSpeed(options.vp9Speed);
        result.encoder = "VP9";
    } else {
        h264 = H264Encoder::create(options.h264Software);
        h264Decoder = H264Decoder::create();
        if (!h264 || !h264Decoder) {
            result.skipped = "no H.264 encoder here (try --h264-software)";
            return result;
        }
        h264->setTuning(options.tuning);
        h264->setTarget(kbps, result.fps);
        result.encoder = h264->name();
    }
#ifdef _WIN32
    ComPtr<ID3D11Device> device;
    std::unique_ptr<GpuConverter> converter;
    if (options.gpu && h264) {
        device = gpuDevice();
        if (!device) {
            result.skipped = "no graphics card for --gpu";
            return result;
        }
        converter = std::make_unique<GpuConverter>(device.Get());
        result.encoder += " (on the card)";
    }
#endif

    Pixels original(static_cast<std::size_t>(options.width) * static_cast<std::size_t>(options.height) * 4);
    std::optional<VideoFrame> seen;
    std::map<Phase, std::vector<Score>> scores;
    std::optional<Score> still, oneSecondAfter;
    std::size_t bytes = 0, tracedBytes = 0;
    double encodeMs = 0;
    int timedPictures = 0;
    std::optional<int> stoppedAt;
    const int interval = 1000 / result.fps;
    // Motion is scored about ten times a second, still pictures each time.
    const int every = std::max(1, result.fps / 10);
    int motionCount = 0;
    Phase last = Phase::Still;
    int lastDrawn = -1;
    for (int ms = 0; ms <= clip.ms;) {
        const auto phase = clip.phase(ms);
        if (phase != Phase::Still || lastDrawn < 0) {
            clip.draw(ms, original);
            lastDrawn = ms;
        }
        if (phase == Phase::After && last == Phase::Motion)
            stoppedAt = ms;
        // As the screen engine does: a picture that did not change goes again five times a second.
        const bool moving = phase == Phase::Motion;
        const bool key = ms == 0;
        std::vector<EncodedFrame> out;
        try {
#ifdef _WIN32
            if (converter) {
                const auto texture = upload(device.Get(), original, options.width, options.height);
                const auto begun = std::chrono::steady_clock::now();
                const auto frame = converter->convert(texture.Get(), maxWidth, maxHeight);
                if (auto encoded = h264->encode(frame, ms, key))
                    out.push_back(std::move(*encoded));
                const double took = since(begun);
                encodeMs += took;
                if (ms > 0)
                    result.slowestMs = std::max(result.slowestMs, took);
            } else
#endif
            {
                const auto frame = fromBgra(original.data(), static_cast<std::size_t>(options.width) * 4,
                                            options.width, options.height, maxWidth, maxHeight);
                const auto begun = std::chrono::steady_clock::now();
                if (none) {
                    seen = frame;
                } else if (h264) {
                    if (auto encoded = h264->encode(frame, ms, key))
                        out.push_back(std::move(*encoded));
                } else if (auto encoded = vp9.encode(frame, ms, key)) {
                    out.push_back(std::move(*encoded));
                }
                const double took = since(begun);
                encodeMs += took;
                if (ms > 0)
                    result.slowestMs = std::max(result.slowestMs, took);
            }
            if (h264)
                while (auto more = h264->more())
                    out.push_back(std::move(*more));
        } catch (const std::exception& e) {
            result.skipped = std::string{"the encoder failed: "} + e.what();
            return result;
        }
        ++timedPictures;
        ++result.pictures;
        if (out.empty() && !none)
            ++result.left;
        for (const auto& encoded : out) {
            bytes += encoded.data.size();
            result.largestKb = std::max(result.largestKb, encoded.data.size() / 1000.0);
            if (h264Decoder) {
                auto decoded = h264Decoder->decode(encoded.data);
                if (decoded.frame)
                    seen = std::move(decoded.frame);
            } else if (auto decoded = vp9Decoder.decode(encoded.data)) {
                seen = std::move(decoded);
            }
        }
        const bool scored = !moving || motionCount++ % every == 0;
        if (scored && seen) {
            const auto score = compare(original, shown(*seen, options.width, options.height), options.width, options.height);
            scores[phase].push_back(score);
            if (options.trace)
                std::printf("  %5d ms %-6s %7.1f kB %5.1f dB %.4f\n", ms,
                            phase == Phase::Still ? "still" : phase == Phase::Motion ? "motion" : "after",
                            (bytes - tracedBytes) / 1000.0, score.psnr, score.ssim);
            tracedBytes = bytes;
            if (phase == Phase::Still)
                still = score;
            if (phase == Phase::After && stoppedAt && !oneSecondAfter && ms - *stoppedAt >= 1000)
                oneSecondAfter = score;
        }
        last = phase;
        ms += moving ? interval : options.repeatMs;
    }
    result.realKbps = bytes * 8.0 / clip.ms;
    result.encodeMs = encodeMs / std::max(timedPictures, 1);
    result.still = still;
    result.after = oneSecondAfter;
    if (const auto& moving = scores[Phase::Motion]; !moving.empty()) {
        Score sum;
        for (const auto& s : moving) {
            sum.psnr += s.psnr / static_cast<double>(moving.size());
            sum.ssim += s.ssim / static_cast<double>(moving.size());
        }
        result.motion = sum;
    }
    result.speed = codec == "vp9" ? vp9.speed() : 0;
    return result;
}

std::vector<std::string> split(const std::string& text) {
    std::vector<std::string> parts;
    std::stringstream stream{text};
    for (std::string part; std::getline(stream, part, ',');)
        if (!part.empty())
            parts.push_back(part);
    return parts;
}

std::vector<int> numbers(const std::string& text) {
    std::vector<int> values;
    for (const auto& part : split(text))
        values.push_back(std::stoi(part));
    return values;
}

std::string scoreText(const std::optional<Score>& score) {
    if (!score)
        return "      -      ";
    char text[32];
    std::snprintf(text, sizeof text, "%5.1f / %.3f", score->psnr, score->ssim);
    return text;
}

std::string scoreCsv(const std::optional<Score>& score) {
    if (!score)
        return ",";
    char text[32];
    std::snprintf(text, sizeof text, "%.2f,%.4f", score->psnr, score->ssim);
    return text;
}

}  // namespace

int main(int argc, char** argv) {
    Options options;
    try {
        for (int i = 1; i < argc; ++i) {
            const std::string arg = argv[i];
            const auto value = [&]() -> std::string {
                if (i + 1 >= argc)
                    throw std::invalid_argument(arg + " needs a value");
                return argv[++i];
            };
            if (arg == "--clips")
                options.clips = split(value());
            else if (arg == "--codecs")
                options.codecs = split(value());
            else if (arg == "--kbps")
                options.kbps = numbers(value());
            else if (arg == "--sizes")
                options.sizes = numbers(value());
            else if (arg == "--source") {
                const auto text = value();
                const auto x = text.find('x');
                if (x == std::string::npos)
                    throw std::invalid_argument("--source is WIDTHxHEIGHT");
                options.width = std::stoi(text.substr(0, x)) & ~1;
                options.height = std::stoi(text.substr(x + 1)) & ~1;
            } else if (arg == "--fps")
                options.fps = std::clamp(std::stoi(value()), 1, 120);
            else if (arg == "--vp9-speed")
                options.vp9Speed = std::stoi(value());
            else if (arg == "--h264")
                options.tuning = H264Tuning::parse(value());
            else if (arg == "--h264-software")
                options.h264Software = true;
            else if (arg == "--gpu")
                options.gpu = true;
            else if (arg == "--repeat-ms")
                options.repeatMs = std::clamp(std::stoi(value()), 10, 1000);
            else if (arg == "--trace")
                options.trace = true;
            else if (arg == "--csv")
                options.csv = value();
            else {
                std::cout << kUsage;
                return arg == "--help" || arg == "-h" ? 0 : 2;
            }
        }
    } catch (const std::exception& e) {
        std::cerr << e.what() << "\n\n" << kUsage;
        return 2;
    }
#ifdef _WIN32
    // As while capturing: waiting for the graphics card's encoder takes 15 ms otherwise.
    timeBeginPeriod(1);
#endif

    std::cout << "Screen " << options.width << "x" << options.height << ", "
              << std::thread::hardware_concurrency() << " processor threads, H.264 settings "
              << options.tuning.describe() << "\n\n";
    std::printf("%-7s %-28s %-10s %4s %6s %7s %7s %11s %15s %15s %15s %s\n", "clip", "encoder", "size", "fps", "kbps",
                "really", "max kB", "encode ms", "still", "motion", "after", "notes");
    std::vector<Result> results;
    for (const auto& name : options.clips) {
        Clip clip;
        if (name == "text")
            clip = lightText(options.width, options.height);
        else if (name == "colors")
            clip = coloredText(options.width, options.height);
        else if (name == "game")
            clip = game(options.width, options.height);
        else {
            std::cerr << "no clip called " << name << "\n";
            continue;
        }
        for (const auto& codec : options.codecs)
            for (const int size : options.sizes)
                for (const int kbps : options.kbps) {
                    const auto r = run(clip, codec, size, kbps, options);
                    results.push_back(r);
                    if (!r.skipped.empty()) {
                        std::printf("%-7s %-28s skipped: %s\n", r.clip.c_str(), codec.c_str(), r.skipped.c_str());
                        continue;
                    }
                    char sizeText[16], encodeText[24], notes[64] = "";
                    std::snprintf(sizeText, sizeof sizeText, "%dx%d", r.width, r.height);
                    std::snprintf(encodeText, sizeof encodeText, "%.1f / %.0f", r.encodeMs, r.slowestMs);
                    if (r.speed)
                        std::snprintf(notes, sizeof notes, "speed %d", r.speed);
                    if (r.left)
                        std::snprintf(notes + std::strlen(notes), sizeof notes - std::strlen(notes), "%s%d of %d left out",
                                      r.speed ? ", " : "", r.left, r.pictures);
                    std::printf("%-7s %-28.28s %-10s %4d %6d %7.0f %7.0f %11s %15s %15s %15s %s\n", r.clip.c_str(),
                                r.encoder.c_str(), sizeText, r.fps, r.kbps, r.realKbps, r.largestKb, encodeText,
                                scoreText(r.still).c_str(), scoreText(r.motion).c_str(), scoreText(r.after).c_str(), notes);
                    std::fflush(stdout);
                }
    }
    if (!options.csv.empty()) {
        std::ofstream csv{options.csv};
        csv << "clip,encoder,width,height,fps,kbps,real_kbps,largest_kb,encode_ms,slowest_ms,pictures,left_out,"
               "vp9_speed,h264_settings,still_psnr,still_ssim,motion_psnr,motion_ssim,after_psnr,after_ssim,skipped\n";
        for (const auto& r : results)
            csv << r.clip << ",\"" << r.encoder << "\"," << r.width << ',' << r.height << ',' << r.fps << ',' << r.kbps
                << ',' << r.realKbps << ',' << r.largestKb << ',' << r.encodeMs << ',' << r.slowestMs << ','
                << r.pictures << ',' << r.left << ',' << r.speed << ",\"" << options.tuning.describe() << "\","
                << scoreCsv(r.still) << ',' << scoreCsv(r.motion) << ',' << scoreCsv(r.after) << ",\"" << r.skipped
                << "\"\n";
        std::cout << "\nWritten to " << options.csv << "\n";
    }
    return 0;
}
