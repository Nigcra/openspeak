#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "core/gpu_frame.hpp"
#include "core/video_codec.hpp"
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
        /// The most the sharer wants to send in kbit/s; 0 for as much as the server allows.
        /// Never more than the server allows, see setMaxKbps().
        int maxKbps = 0;
    };
    using PacketSink = std::function<void(const std::vector<std::byte>&)>;
    /// Called on a background thread. `sharer` is a session id.
    using Viewer = std::function<void(std::uint32_t sharer, VideoFrame frame)>;
    /// Like Viewer, for pictures that stay on the graphics card; on Windows a SharedFrame.
    using CardViewer = std::function<void(std::uint32_t sharer, std::shared_ptr<const GpuFrame> frame)>;

    struct Stats {
        std::uint64_t framesSent = 0;
        std::uint64_t bytesSent = 0;
        int targetKbps = 0;
        double encodeMs = 0;  ///< Per frame, on average.
        std::uint64_t framesSeen = 0;
        std::uint64_t requests = 0;  ///< For packets that were lost, and for key frames.
        /// Of the screens and webcams of others that we receive.
        std::uint64_t bytesReceived = 0;
        /// What encoded the last frame sent: "VP9", or the name of the graphics card's encoder.
        std::string encoder;
        VideoCodec codec = VideoCodec::Vp9;
        bool onCard = false;  ///< Whether that frame never left the graphics card before.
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
    /// One that is on the graphics card, no larger than quality() says.
    void submit(std::shared_ptr<const GpuFrame> frame);
    /// Whether pictures should rather come that way. May change at any time, as it depends on who
    /// is watching; either kind works always, but the wrong one is slow.
    bool wantsGpuFrames() const;
    Quality quality() const;
    /// Whether submitting one makes sense right now.
    bool wanted() const;
    /// Without anybody watching, nothing is encoded or sent.
    void setWatched(bool watched);
    /// What the server allows, which also applies when the quality asks for more.
    void setMaxKbps(int kbps);
    /// Whether everyone watching can show H.264, as the server says.
    void setH264Watchers(bool all);
    /// Whether the graphics card may encode, in H.264, if everyone watching can show it.
    void setHardware(bool allowed);
    /// Whether this machine can show H.264.
    static bool canShowH264();

    /// Who gets to see the screens of others. Once this returns, the previous one is not
    /// called any more.
    void setViewer(Viewer viewer);
    /// Gets the pictures that the graphics card decoded, if decodeOnCard is on; without one they
    /// go to the Viewer, read into ordinary memory.
    void setCardViewer(CardViewer viewer);
    /// Whether H.264 is decoded with the graphics card where it can. Off at first.
    void setDecodeOnCard(bool onCard);

    /// `screen` sends our own video, and each of `views` our requests for what we receive
    /// there: one for every screen we can watch at once.
    void setSinks(PacketSink screen, std::vector<PacketSink> views);
    std::uint32_t ssrc() const;
    /// RTCP about our own screen.
    void receiveFeedback(std::span<const std::byte> packet);
    /// RTP of a screen we are watching, which arrived on stream `view`.
    void receiveVideo(std::size_t view, std::span<const std::byte> packet);

    Stats stats() const;
    /// Of the last picture shown of this sharer.
    std::optional<VideoCodec> codecOf(std::uint32_t sharer) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace openspeak
