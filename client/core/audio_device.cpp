#include "core/audio_device.hpp"

#define MA_NO_DECODING
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#define MA_NO_RESOURCE_MANAGER
#define MA_NO_NODE_GRAPH
#define MA_NO_ENGINE
#define MINIAUDIO_IMPLEMENTATION
#include <miniaudio.h>

#include <stdexcept>

#include "core/audio_engine.hpp"
#include "core/rtp.hpp"

namespace openspeak {
namespace {

constexpr ma_uint32 kPeriodMs = 10;

void check(ma_result result, const std::string& what) {
    if (result != MA_SUCCESS)
        throw std::runtime_error(what + ": " + ma_result_description(result));
}

class Device {
public:
    ~Device() { close(); }

    void open(ma_context& context, ma_device_type type, const ma_device_id* id,
              AudioEngine& engine) {
        close();
        const bool capture = type == ma_device_type_capture;
        auto config = ma_device_config_init(type);
        // Only the side matching `type` is looked at.
        config.capture.pDeviceID = config.playback.pDeviceID = id;
        config.capture.format = config.playback.format = ma_format_f32;
        config.capture.channels = 1;
        // Voice is mono, but music from bots may be stereo.
        config.playback.channels = 2;
        config.sampleRate = kSampleRate;
        config.periodSizeInMilliseconds = kPeriodMs;
        config.performanceProfile = ma_performance_profile_low_latency;
        config.pUserData = &engine;
        config.dataCallback = capture ? onCapture : onPlayback;

        const std::string name = capture ? "microphone" : "speaker";
        check(ma_device_init(&context, &config, &device_), "cannot open the " + name);
        open_ = true;
        if (const auto result = ma_device_start(&device_); result != MA_SUCCESS) {
            close();
            check(result, "cannot start the " + name);
        }
    }

    void close() {
        if (open_)
            ma_device_uninit(&device_);
        open_ = false;
    }

private:
    static void onCapture(ma_device* device, void*, const void* in, ma_uint32 frames) {
        static_cast<AudioEngine*>(device->pUserData)
            ->capture({static_cast<const float*>(in), frames});
    }
    static void onPlayback(ma_device* device, void* out, const void*, ma_uint32 frames) {
        static_cast<AudioEngine*>(device->pUserData)
            ->renderStereo({static_cast<float*>(out), std::size_t{frames} * 2});
    }

    ma_device device_{};
    bool open_ = false;
};

struct Found {
    ma_device_info* infos = nullptr;
    ma_uint32 count = 0;
};

}  // namespace

struct AudioDevices::Impl {
    explicit Impl(AudioEngine& e) : engine{e} {
        check(ma_context_init(nullptr, 0, nullptr, &context), "cannot access the sound system");
    }
    ~Impl() {
        microphone.close();
        speaker.close();
        ma_context_uninit(&context);
    }

    Found find(ma_device_type type) {
        Found playback, capture;
        check(ma_context_get_devices(&context, &playback.infos, &playback.count, &capture.infos,
                                     &capture.count),
              "cannot list audio devices");
        return type == ma_device_type_capture ? capture : playback;
    }

    std::vector<DeviceInfo> list(ma_device_type type) {
        const auto found = find(type);
        std::vector<DeviceInfo> result;
        for (ma_uint32 i = 0; i < found.count; ++i)
            result.push_back({found.infos[i].name, found.infos[i].isDefault != 0});
        return result;
    }

    void use(Device& device, ma_device_type type, std::optional<std::size_t> index) {
        if (!index) {
            device.open(context, type, nullptr, engine);
            return;
        }
        const auto found = find(type);
        if (*index >= found.count)
            throw std::runtime_error("no such audio device");
        const auto id = found.infos[*index].id;
        device.open(context, type, &id, engine);
    }

    AudioEngine& engine;
    ma_context context{};
    Device microphone;
    Device speaker;
};

AudioDevices::AudioDevices(AudioEngine& engine) : impl_{std::make_unique<Impl>(engine)} {}
AudioDevices::~AudioDevices() = default;

std::vector<DeviceInfo> AudioDevices::microphones() { return impl_->list(ma_device_type_capture); }
std::vector<DeviceInfo> AudioDevices::speakers() { return impl_->list(ma_device_type_playback); }

void AudioDevices::useMicrophone(std::optional<std::size_t> index) {
    impl_->use(impl_->microphone, ma_device_type_capture, index);
}
void AudioDevices::useSpeaker(std::optional<std::size_t> index) {
    impl_->use(impl_->speaker, ma_device_type_playback, index);
}
void AudioDevices::stop() {
    impl_->microphone.close();
    impl_->speaker.close();
}

}  // namespace openspeak
