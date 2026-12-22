#include "core/audio_device.hpp"

#define MA_NO_DECODING
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#define MA_NO_RESOURCE_MANAGER
#define MA_NO_NODE_GRAPH
#define MA_NO_ENGINE
#define MINIAUDIO_IMPLEMENTATION
#include <miniaudio.h>

#include <atomic>
#include <functional>
#include <memory>
#include <stdexcept>
#include <utility>

#include "core/audio_engine.hpp"
#include "core/rtp.hpp"

namespace openspeak {
namespace {

constexpr ma_uint32 kPeriodMs = 10;

void check(ma_result result, const std::string& what) {
    if (result != MA_SUCCESS)
        throw std::runtime_error(what + ": " + ma_result_description(result));
}

using Lost = std::function<void(bool microphone)>;

class Device {
public:
    explicit Device(const Lost& lost) : lost_{lost} {}
    ~Device() { close(); }

    /// Runs then, but does nothing with the engine until activate().
    void open(ma_context& context, ma_device_type type, const ma_device_id* id,
              AudioEngine& engine) {
        const bool capture = type == ma_device_type_capture;
        engine_ = &engine;
        capture_ = capture;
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
        config.pUserData = this;
        config.dataCallback = capture ? onCapture : onPlayback;
        config.notificationCallback = onNotification;

        const std::string name = capture ? "microphone" : "speaker";
        check(ma_device_init(&context, &config, &device_), "cannot open the " + name);
        open_ = true;
        closing_ = false;
        if (const auto result = ma_device_start(&device_); result != MA_SUCCESS) {
            close();
            check(result, "cannot start the " + name);
        }
    }

    void activate() { active_ = true; }
    bool running() const { return open_ && !stopped_; }

    void close() {
        // Stopping on purpose is no loss.
        closing_ = true;
        if (open_)
            ma_device_uninit(&device_);
        open_ = false;
    }

private:
    static Device& of(ma_device* device) { return *static_cast<Device*>(device->pUserData); }

    static void onCapture(ma_device* device, void*, const void* in, ma_uint32 frames) {
        if (of(device).active_)
            of(device).engine_->capture({static_cast<const float*>(in), frames});
    }
    static void onPlayback(ma_device* device, void* out, const void*, ma_uint32 frames) {
        // Otherwise it stays silent.
        if (of(device).active_)
            of(device).engine_->renderStereo({static_cast<float*>(out), std::size_t{frames} * 2});
    }
    static void onNotification(const ma_device_notification* notification) {
        auto& self = of(notification->pDevice);
        if (notification->type != ma_device_notification_type_stopped || self.closing_)
            return;
        self.stopped_ = true;
        if (self.lost_)
            self.lost_(self.capture_);
    }

    const Lost& lost_;
    ma_device device_{};
    AudioEngine* engine_ = nullptr;
    bool capture_ = false;
    bool open_ = false;
    std::atomic<bool> closing_ = false;
    std::atomic<bool> stopped_ = false;
    std::atomic<bool> active_ = false;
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
        microphone.reset();
        speaker.reset();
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

    void use(std::unique_ptr<Device>& device, ma_device_type type, std::optional<std::size_t> index) {
        // One that stopped by itself is of no use any more, and might be in the way.
        if (device && !device->running())
            device.reset();
        ma_device_id id{};
        if (index) {
            const auto found = find(type);
            if (*index >= found.count)
                throw std::runtime_error("no such audio device");
            id = found.infos[*index].id;
        }
        auto next = std::make_unique<Device>(lost);
        next->open(context, type, index ? &id : nullptr, engine);
        // Only now, so that a device that does not open leaves the one that works. The engine must
        // not hear from both: closing waits until the old one is done with it.
        device = nullptr;
        next->activate();
        device = std::move(next);
    }

    AudioEngine& engine;
    ma_context context{};
    // Before the devices, which refer to it.
    Lost lost;
    std::unique_ptr<Device> microphone;
    std::unique_ptr<Device> speaker;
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
    impl_->microphone.reset();
    impl_->speaker.reset();
}
bool AudioDevices::microphoneRuns() const { return impl_->microphone && impl_->microphone->running(); }
bool AudioDevices::speakerRuns() const { return impl_->speaker && impl_->speaker->running(); }
void AudioDevices::setOnLost(std::function<void(bool microphone)> lost) { impl_->lost = std::move(lost); }

}  // namespace openspeak
