#include "core/video_codec.hpp"

#include <vpx/vp8cx.h>
#include <vpx/vp8dx.h>
#include <vpx/vpx_decoder.h>
#include <vpx/vpx_encoder.h>

#include <algorithm>
#include <chrono>
#include <stdexcept>
#include <thread>

namespace openspeak {
namespace {

/// Nobody has a screen like this, but the network may claim so.
constexpr unsigned kMaxSide = 8192;

/// The sharpest speed for a frame rate: more effort at 30 or 60 per second costs the cores that games
/// and videos need, and these get H.264 from the graphics card where there is one.
int sharpest(int fps) { return fps >= 60 ? 8 : fps >= 30 ? 7 : 5; }
/// Where choosing starts: fast enough for most computers.
int firstSpeed(int fps) { return fps >= 60 ? 8 : fps >= 30 ? 7 : 6; }
constexpr int kFastest = 9;
/// The coarsest quantizer for pictures that change.
constexpr unsigned kCoarsest = 56;

/// The coarsest for a picture that is the same as the one before. Text that stands still is then
/// sharp after a second instead of after several. With few bits for each pixel it has to be coarser,
/// or the sharp pictures take so long that the next moving ones are left out. Measured with
/// tests/quality_bench.cpp: at 1440p, 4 Mbit/s reach 46 dB after a second instead of 37.
unsigned refineQuantizer(int kbps, int width, int height) {
    const double bitsPerPixel = kbps * 1000.0 / (static_cast<double>(width) * height);
    return bitsPerPixel >= 0.8 ? 16 : bitsPerPixel >= 0.4 ? 24 : bitsPerPixel >= 0.2 ? 40 : kCoarsest;
}

/// Half of the machine stays free for whatever is being shown.
unsigned threads(int limit) {
    const auto half = static_cast<int>(std::thread::hardware_concurrency()) / 2;
    return static_cast<unsigned>(std::clamp(half, 1, limit));
}

}  // namespace

struct VideoEncoder::Impl {
    ~Impl() { close(); }

    void close() {
        if (open)
            vpx_codec_destroy(&codec);
        open = false;
    }

    void start(int width, int height) {
        close();
        if (vpx_codec_enc_config_default(vpx_codec_vp9_cx(), &config, 0) != VPX_CODEC_OK)
            throw std::runtime_error("cannot set up the video encoder");
        config.g_w = static_cast<unsigned>(width);
        config.g_h = static_cast<unsigned>(height);
        config.g_timebase = {1, 1000};
        config.g_threads = threads(8);
        config.g_lag_in_frames = 0;
        config.rc_end_usage = VPX_CBR;
        config.rc_target_bitrate = static_cast<unsigned>(kbps);
        config.rc_min_quantizer = 4;
        config.rc_max_quantizer = kCoarsest;
        config.rc_undershoot_pct = 50;
        config.rc_overshoot_pct = 50;
        config.rc_buf_sz = 1000;
        config.rc_buf_initial_sz = 600;
        config.rc_buf_optimal_sz = 600;
        config.rc_dropframe_thresh = 25;
        config.kf_mode = VPX_KF_DISABLED;  // Only when somebody needs one.
        if (vpx_codec_enc_init(&codec, vpx_codec_vp9_cx(), &config, 0) != VPX_CODEC_OK)
            throw std::runtime_error("cannot start the video encoder");
        open = true;
        vpx_codec_control(&codec, VP8E_SET_CPUUSED, speed);
        // As many as the width allows, so that every thread has its part of the picture.
        vpx_codec_control(&codec, VP9E_SET_TILE_COLUMNS, 3);
        vpx_codec_control(&codec, VP9E_SET_ROW_MT, 1);
        vpx_codec_control(&codec, VP9E_SET_AQ_MODE, 3);
        vpx_codec_control(&codec, VP9E_SET_FRAME_PARALLEL_DECODING, 0);
        vpx_codec_control(&codec, VP9E_SET_TUNE_CONTENT, VP9E_CONTENT_SCREEN);
        vpx_codec_control(&codec, VP9E_SET_COLOR_SPACE, VPX_CS_BT_709);
        // In percent of an average frame. A large one takes long to arrive, a small one is
        // unreadable until the next ones have improved it.
        vpx_codec_control(&codec, VP8E_SET_MAX_INTRA_BITRATE_PCT, 40u * static_cast<unsigned>(fps));
    }

    void setSpeed(int value) {
        if (value == speed)
            return;
        speed = value;
        if (open)
            vpx_codec_control(&codec, VP8E_SET_CPUUSED, speed);
        average = 0;
        timed = 0;
        worst = 0;
    }

    /// Learns from how long a picture took. Only pictures that follow closely count: a picture that
    /// did not change is repeated rarely and is quick, which says nothing about moving ones.
    void timeTaken(double ms, std::int64_t at, bool key) {
        const auto since = at - lastMs;
        lastMs = at;
        if (fixed || key || since > 2000 / fps)
            return;
        const double budget = 1000.0 / fps;
        ++timed;
        average += (ms - average) / std::min(timed, 8);
        worst = std::max(worst, ms);
        // Too slow is noticed at once, as pictures are left out then.
        if (speed < kFastest && timed >= 4 && average > budget * 0.6) {
            setSpeed(speed + 1);
            return;
        }
        // More effort only after a few seconds that left plenty of time.
        if (speed > sharpest(fps) && timed >= 4 * fps && average < budget * 0.3 && worst < budget * 0.6)
            setSpeed(speed - 1);
    }

    vpx_codec_ctx_t codec{};
    vpx_codec_enc_cfg_t config{};
    bool open = false;
    int kbps = 2000;
    int fps = 15;
    int speed = firstSpeed(15);
    std::optional<int> fixed;
    double average = 0;  ///< Milliseconds for the last pictures that counted.
    double worst = 0;
    int timed = 0;  ///< Pictures that counted since the speed changed.
    std::int64_t lastMs = -1'000'000;
    VideoFrame previous;  ///< To know whether the next picture is the same.
};

VideoEncoder::VideoEncoder() : impl_{std::make_unique<Impl>()} {}
VideoEncoder::~VideoEncoder() = default;

void VideoEncoder::setTarget(int kbps, int fps) {
    fps = std::max(fps, 1);
    if (fps != impl_->fps) {
        impl_->close();
        impl_->fps = fps;
        impl_->setSpeed(impl_->fixed.value_or(firstSpeed(fps)));
    }
    if (kbps == impl_->kbps)
        return;
    impl_->kbps = kbps;
    impl_->config.rc_target_bitrate = static_cast<unsigned>(kbps);
    if (impl_->open)
        vpx_codec_enc_config_set(&impl_->codec, &impl_->config);
}

std::optional<EncodedFrame> VideoEncoder::encode(const VideoFrame& frame, std::int64_t ms, bool key) {
    if (frame.empty())
        return std::nullopt;
    auto& s = *impl_;
    if (!s.open || s.config.g_w != static_cast<unsigned>(frame.width) ||
        s.config.g_h != static_cast<unsigned>(frame.height))
        s.start(frame.width, frame.height);

    vpx_image_t image{};
    // The encoder only reads, but its interface does not say so.
    vpx_img_wrap(&image, VPX_IMG_FMT_I420, s.config.g_w, s.config.g_h, 1,
                 const_cast<unsigned char*>(frame.y.data()));
    image.planes[VPX_PLANE_U] = const_cast<unsigned char*>(frame.u.data());
    image.planes[VPX_PLANE_V] = const_cast<unsigned char*>(frame.v.data());
    image.stride[VPX_PLANE_Y] = frame.width;
    image.stride[VPX_PLANE_U] = image.stride[VPX_PLANE_V] = frame.width / 2;
    image.cs = VPX_CS_BT_709;
    const bool same = !key && s.previous.width == frame.width && s.previous.height == frame.height &&
                      s.previous.y == frame.y && s.previous.u == frame.u && s.previous.v == frame.v;
    if (!same)
        s.previous = frame;
    const unsigned most = same ? refineQuantizer(s.kbps, frame.width, frame.height) : kCoarsest;
    if (most != s.config.rc_max_quantizer) {
        s.config.rc_max_quantizer = most;
        vpx_codec_enc_config_set(&s.codec, &s.config);
    }
    const auto begin = std::chrono::steady_clock::now();
    if (vpx_codec_encode(&s.codec, &image, ms, static_cast<unsigned long>(1000 / s.fps),
                         key ? VPX_EFLAG_FORCE_KF : 0, VPX_DL_REALTIME) != VPX_CODEC_OK) {
        s.close();
        return std::nullopt;
    }
    s.timeTaken(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count(), ms,
                key);
    std::optional<EncodedFrame> result;
    vpx_codec_iter_t iterator = nullptr;
    while (const auto* packet = vpx_codec_get_cx_data(&s.codec, &iterator)) {
        if (packet->kind != VPX_CODEC_CX_FRAME_PKT || packet->data.frame.sz == 0)
            continue;
        const auto* data = static_cast<const std::uint8_t*>(packet->data.frame.buf);
        result = EncodedFrame{{data, data + packet->data.frame.sz},
                              (packet->data.frame.flags & VPX_FRAME_IS_KEY) != 0,
                              static_cast<std::uint32_t>(ms * 90)};
    }
    return result;
}

int VideoEncoder::speed() const { return impl_->speed; }

void VideoEncoder::setSpeed(std::optional<int> speed) {
    impl_->fixed = speed ? std::optional{std::clamp(*speed, 0, kFastest)} : std::nullopt;
    impl_->setSpeed(impl_->fixed.value_or(firstSpeed(impl_->fps)));
}

struct VideoDecoder::Impl {
    Impl() {
        vpx_codec_dec_cfg_t config{};
        config.threads = threads(4);
        if (vpx_codec_dec_init(&codec, vpx_codec_vp9_dx(), &config, 0) != VPX_CODEC_OK)
            throw std::runtime_error("cannot start the video decoder");
    }
    ~Impl() { vpx_codec_destroy(&codec); }

    vpx_codec_ctx_t codec{};
};

VideoDecoder::VideoDecoder() : impl_{std::make_unique<Impl>()} {}
VideoDecoder::~VideoDecoder() = default;

std::optional<VideoFrame> VideoDecoder::decode(std::span<const std::uint8_t> data) {
    const auto size = static_cast<unsigned>(data.size());
    // Looks at the dimensions before memory is set aside for them. Only keyframes tell them here;
    // for all others, libvpx is built with the same limit, see vcpkg-overlay/libvpx.
    vpx_codec_stream_info_t info{};
    info.sz = sizeof(info);
    if (vpx_codec_peek_stream_info(vpx_codec_vp9_dx(), data.data(), size, &info) != VPX_CODEC_OK ||
        info.w > kMaxSide || info.h > kMaxSide)
        return std::nullopt;
    if (vpx_codec_decode(&impl_->codec, data.data(), size, nullptr, 0) != VPX_CODEC_OK)
        return std::nullopt;
    vpx_codec_iter_t iterator = nullptr;
    const auto* image = vpx_codec_get_frame(&impl_->codec, &iterator);
    if (!image || image->fmt != VPX_IMG_FMT_I420 || image->d_w < 2 || image->d_h < 2)
        return std::nullopt;
    VideoFrame frame{static_cast<int>(image->d_w) & ~1, static_cast<int>(image->d_h) & ~1};
    const auto copy = [&](int plane, std::vector<std::uint8_t>& to, int width) {
        const auto count = static_cast<std::size_t>(width);
        for (std::size_t row = 0; row < to.size() / count; ++row)
            std::copy_n(image->planes[plane] + static_cast<std::ptrdiff_t>(row) * image->stride[plane],
                        count, to.data() + row * count);
    };
    copy(VPX_PLANE_Y, frame.y, frame.width);
    copy(VPX_PLANE_U, frame.u, frame.width / 2);
    copy(VPX_PLANE_V, frame.v, frame.width / 2);
    return frame;
}

}  // namespace openspeak
