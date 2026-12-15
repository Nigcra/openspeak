#include "core/video_codec.hpp"

#include <vpx/vp8cx.h>
#include <vpx/vp8dx.h>
#include <vpx/vpx_decoder.h>
#include <vpx/vpx_encoder.h>

#include <algorithm>
#include <stdexcept>
#include <thread>

namespace openspeak {
namespace {

/// Nobody has a screen like this, but the network may claim so.
constexpr unsigned kMaxSide = 8192;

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
        config.rc_max_quantizer = 56;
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
        // The fastest setting is needed for 60 per second, and costs a little sharpness.
        vpx_codec_control(&codec, VP8E_SET_CPUUSED, fps >= 60 ? 9 : 8);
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

    vpx_codec_ctx_t codec{};
    vpx_codec_enc_cfg_t config{};
    bool open = false;
    int kbps = 2000;
    int fps = 15;
};

VideoEncoder::VideoEncoder() : impl_{std::make_unique<Impl>()} {}
VideoEncoder::~VideoEncoder() = default;

void VideoEncoder::setTarget(int kbps, int fps) {
    if (fps != impl_->fps)
        impl_->close();
    impl_->fps = fps;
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
    if (vpx_codec_encode(&s.codec, &image, ms, static_cast<unsigned long>(1000 / s.fps),
                         key ? VPX_EFLAG_FORCE_KF : 0, VPX_DL_REALTIME) != VPX_CODEC_OK) {
        s.close();
        return std::nullopt;
    }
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
    // Looks at the dimensions before memory is set aside for them.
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
