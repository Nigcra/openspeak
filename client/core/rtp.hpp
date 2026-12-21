#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace openspeak {

inline constexpr int kSampleRate = 48000;
inline constexpr std::uint8_t kOpusPayloadType = 111;
inline constexpr std::uint8_t kVp9PayloadType = 98;
/// Video that the server sends again, see RFC 4588.
inline constexpr std::uint8_t kVp9RepairPayloadType = 99;
/// Screens from graphics cards, if all who watch can show them.
inline constexpr std::uint8_t kH264PayloadType = 102;
inline constexpr std::uint8_t kH264RepairPayloadType = 103;
/// What clients and the server agree on: High profile up to level 5.1, enough for 1440p at
/// 60 frames per second.
inline constexpr const char* kH264Format = "profile-level-id=640033;packetization-mode=1;level-asymmetry-allowed=1";
/// Second CSRCs the server puts on packets, see RtpPacket.
inline constexpr std::uint32_t kWhisperedMark = 1;
inline constexpr std::uint32_t kScreenSoundMark = 2;
inline constexpr std::uint32_t kPriorityMark = 3;
/// Put in place of a whisper id on what we say with priority. Only servers that know the
/// permission `priority_speaker` understand it; others hear nothing of it.
inline constexpr std::uint32_t kPrioritySpeech = 0xffffffff;

struct RtpPacket {
    std::uint8_t payloadType = kOpusPayloadType;
    std::uint16_t sequence = 0;
    std::uint32_t timestamp = 0;
    std::uint32_t ssrc = 0;
    bool marker = false;
    /// First CSRC. The server puts the session id of the speaker here.
    std::optional<std::uint32_t> speaker;
    /// Whether the server marked it with a second CSRC: the speaker has chosen who hears this.
    bool whispered = false;
    /// Another mark: this is the sound of the screen that `speaker` shares.
    bool screenSound = false;
    /// The last mark: `speaker` speaks with priority, and the others are to be turned down.
    bool priority = false;
    /// Only for sending: marks the packet for those chosen with Session::setWhisper, or with
    /// kPrioritySpeech.
    std::optional<std::uint32_t> whisperId;
    std::vector<std::uint8_t> payload;
};

/// Returns nothing for RTCP, other payload types and malformed data.
std::optional<RtpPacket> parseRtp(std::span<const std::byte> data,
                                  std::uint8_t payloadType = kOpusPayloadType);

std::vector<std::byte> serializeRtp(const RtpPacket& packet);

/// What the last sender or receiver report in this RTCP says about the stream `ssrc`: the share
/// of its packets lost since the report before. Empty if no report mentions the stream.
std::optional<double> reportedLoss(std::span<const std::byte> control, std::uint32_t ssrc);

/// Turns wrapping 16-bit sequence numbers into continuous 64-bit ones.
class SequenceUnwrapper {
public:
    std::int64_t unwrap(std::uint16_t sequence);

private:
    std::optional<std::int64_t> last_;
};

}  // namespace openspeak
