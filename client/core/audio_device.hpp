#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace openspeak {

class AudioEngine;

struct DeviceInfo {
    std::string name;
    bool isDefault = false;
};

/// Connects an AudioEngine to the sound card. Devices can be changed at any time,
/// also during a call. Not thread safe; the engine must outlive this object.
class AudioDevices {
public:
    explicit AudioDevices(AudioEngine& engine);
    ~AudioDevices();
    AudioDevices(const AudioDevices&) = delete;
    AudioDevices& operator=(const AudioDevices&) = delete;

    std::vector<DeviceInfo> microphones();
    std::vector<DeviceInfo> speakers();

    /// Opens a device by its position in the list, or the system default.
    /// Throws std::runtime_error, leaving the direction with the device it had, if that still runs.
    void useMicrophone(std::optional<std::size_t> index);
    void useSpeaker(std::optional<std::size_t> index);
    /// Whether a device is open and has not stopped by itself.
    bool microphoneRuns() const;
    bool speakerRuns() const;
    /// Closes both devices, so that the system no longer shows the microphone as in use.
    void stop();
    /// Called on a thread of the sound system when an open device stops by itself, for example
    /// because it was unplugged; with true for the microphone. A device that was chosen by name
    /// stays stopped, while the system default follows the system. Set before opening devices.
    void setOnLost(std::function<void(bool microphone)> lost);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace openspeak
