#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <vector>

#include "core/video_frame.hpp"

namespace openspeak {

/// Everything between pictures of a screen and the network, in both directions: shrinking,
/// encoding and sending the own one, and putting together and decoding that of somebody
/// else. Like AudioEngine it knows nothing about screens or connections.
///
/// All methods may be called from any thread.
class ScreenEngine {
public:
    struct Quality {
        int fps = 15;
        int maxWidth = 1920;
        int maxHeight = 1080;
    };
    using PacketSink = std::function<void(const std::vector<std::byte>&)>;
    /// Called on a background thread. `sharer` is a session id.
    using Viewer = std::function<void(std::uint32_t sharer, VideoFrame frame)>;

    struct Stats {
        std::uint64_t framesSent = 0;
        std::uint64_t bytesSent = 0;
        int targetKbps = 0;
        double encodeMs = 0;  ///< Per frame, on average.
        std::uint64_t framesSeen = 0;
        std::uint64_t requests = 0;  ///< For packets that were lost, and for key frames.
    };

    ScreenEngine();
    ~ScreenEngine();
    ScreenEngine(const ScreenEngine&) = delete;
    ScreenEngine& operator=(const ScreenEngine&) = delete;

    /// From now on, submitted pictures are sent. Nothing from before is.
    void share(const Quality& quality);
    void stopSharing();
    /// A picture in BGRA. Cheap if it is too early for another one or nobody is watching.
    void submit(const std::uint8_t* pixels, std::size_t stride, int width, int height);
    /// Whether submitting one makes sense right now.
    bool wanted() const;
    /// Without anybody watching, nothing is encoded or sent.
    void setWatched(bool watched);
    void setMaxKbps(int kbps);

    /// Who gets to see the screens of others. Once this returns, the previous one is not
    /// called any more.
    void setViewer(Viewer viewer);

    /// `screen` sends our own video, and each of `views` our requests for what we receive
    /// there: one for every screen we can watch at once.
    void setSinks(PacketSink screen, std::vector<PacketSink> views);
    std::uint32_t ssrc() const;
    /// RTCP about our own screen.
    void receiveFeedback(std::span<const std::byte> packet);
    /// RTP of a screen we are watching, which arrived on stream `view`.
    void receiveVideo(std::size_t view, std::span<const std::byte> packet);

    Stats stats() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace openspeak
