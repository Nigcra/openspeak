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

struct RtpPacket {
    std::uint8_t payloadType = kOpusPayloadType;
    std::uint16_t sequence = 0;
    std::uint32_t timestamp = 0;
    std::uint32_t ssrc = 0;
    bool marker = false;
    /// First CSRC. The server puts the session id of the speaker here.
    std::optional<std::uint32_t> speaker;
    /// Whether the server put a second CSRC there: the speaker has chosen who hears this.
    bool whispered = false;
    /// Only for sending: marks the packet for those chosen with Session::setWhisper.
    std::optional<std::uint32_t> whisperId;
    std::vector<std::uint8_t> payload;
};

/// Returns nothing for RTCP, other payload types and malformed data.
std::optional<RtpPacket> parseRtp(std::span<const std::byte> data,
                                  std::uint8_t payloadType = kOpusPayloadType);

std::vector<std::byte> serializeRtp(const RtpPacket& packet);

/// Turns wrapping 16-bit sequence numbers into continuous 64-bit ones.
class SequenceUnwrapper {
public:
    std::int64_t unwrap(std::uint16_t sequence);

private:
    std::optional<std::int64_t> last_;
};

}  // namespace openspeak
