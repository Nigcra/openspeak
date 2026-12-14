#include "core/video_rtp.hpp"

#include <algorithm>
#include <random>
#include <utility>

namespace openspeak {
namespace {

// Payload descriptor of RFC 9628. The other fields are for features nobody uses here.
constexpr std::uint8_t kInter = 0x40, kBegin = 0x08, kEnd = 0x04;

/// With the headers of all layers this fits into what every network transports.
constexpr std::size_t kMaxPart = 1150;
constexpr std::size_t kHistory = 2048;

// Feedback messages of RFC 3550 and RFC 4585.
constexpr unsigned kSenderReport = 200, kReceiverReport = 201, kTransportFeedback = 205,
                   kPictureFeedback = 206;

/// How long to wait before asking (again) for a packet that may only be late.
constexpr double kReorderMs = 10, kRetryMs = 70;
/// After that a new key frame is faster.
constexpr double kGiveUpMs = 600;
constexpr double kKeyRetryMs = 1000;
constexpr std::size_t kMaxGaps = 400;
constexpr std::size_t kMaxParts = 4000;

std::uint32_t read(std::span<const std::byte> data, std::size_t at, int bytes) {
    std::uint32_t value = 0;
    for (std::size_t i = 0; i < static_cast<std::size_t>(bytes); ++i)
        value = value << 8 | std::to_integer<std::uint32_t>(data[at + i]);
    return value;
}

void append(Packet& out, std::uint32_t value, int bytes) {
    for (int i = bytes - 1; i >= 0; --i)
        out.push_back(static_cast<std::byte>(value >> (8 * i) & 0xff));
}

Packet feedbackMessage(unsigned type, std::uint32_t ssrc, std::size_t extraWords) {
    Packet out;
    append(out, 2u << 6 | 1u, 1);  // 1: "packet missing" or "picture missing"
    append(out, type, 1);
    append(out, static_cast<std::uint32_t>(2 + extraWords), 2);
    append(out, 1, 4);  // our own number, which nobody looks at
    append(out, ssrc, 4);
    return out;
}

}  // namespace

VideoPacketizer::VideoPacketizer(std::uint32_t ssrc) : ssrc_{ssrc}, history_(kHistory) {
    std::random_device random;
    sequence_ = static_cast<std::uint16_t>(random() & 0x7fff);
}

std::vector<Packet> VideoPacketizer::split(const EncodedFrame& frame) {
    std::vector<Packet> packets;
    for (std::size_t at = 0; at < frame.data.size(); at += kMaxPart) {
        const auto size = std::min(kMaxPart, frame.data.size() - at);
        const bool last = at + size == frame.data.size();
        RtpPacket packet;
        packet.payload.reserve(size + 1);
        packet.payload.push_back(static_cast<std::uint8_t>((frame.key ? 0 : kInter) |
                                                           (at == 0 ? kBegin : 0) | (last ? kEnd : 0)));
        const auto* data = frame.data.data() + at;
        packet.payload.insert(packet.payload.end(), data, data + size);
        packet.payloadType = kVp9PayloadType;
        packet.sequence = sequence_++;
        packet.timestamp = frame.timestamp;
        packet.ssrc = ssrc_;
        packet.marker = last;
        packets.push_back(serializeRtp(packet));
        history_[packet.sequence % kHistory] = packets.back();
    }
    return packets;
}

VideoPacketizer::Feedback VideoPacketizer::feedback(std::span<const std::byte> control) const {
    Feedback result;
    // Several messages may share one packet.
    while (control.size() >= 8) {
        const auto count = read(control, 0, 1) & 0x1f;
        const auto type = read(control, 1, 1);
        const auto length = 4 * (std::size_t{read(control, 2, 2)} + 1);
        if (length > control.size())
            break;
        const auto message = control.first(length);
        control = control.subspan(length);

        if (type == kSenderReport || type == kReceiverReport) {
            std::size_t at = type == kSenderReport ? 28 : 8;
            for (unsigned i = 0; i < count && at + 24 <= length; ++i, at += 24)
                if (read(message, at, 4) == ssrc_)
                    result.loss = read(message, at + 4, 1) / 256.0;
            continue;
        }
        if (length < 12 || count != 1 || read(message, 8, 4) != ssrc_)
            continue;
        if (type == kPictureFeedback)
            result.keyframeWanted = true;
        if (type != kTransportFeedback)
            continue;
        for (std::size_t at = 12; at + 4 <= length; at += 4) {
            // A number, and a bit for each of the 16 after it.
            const auto first = read(message, at, 2);
            const auto bits = read(message, at + 2, 2) << 1 | 1;
            for (unsigned i = 0; i <= 16; ++i) {
                const auto wanted = (first + i) & 0xffff;
                const auto& packet = history_[wanted % kHistory];
                if ((bits >> i & 1) && !packet.empty() && read(packet, 2, 2) == wanted)
                    result.missing.push_back(packet);
            }
        }
    }
    return result;
}

VideoAssembler::Result VideoAssembler::push(std::span<const std::byte> data, double now) {
    Result result;
    auto packet = parseRtp(data, kVp9PayloadType);
    if (packet) {
        ssrc_ = packet->ssrc;
    } else {
        // Sent again by the server: the number it had at first is in front.
        packet = parseRtp(data, kVp9RepairPayloadType);
        if (!packet || packet->payload.size() < 3)
            return result;
        packet->sequence = static_cast<std::uint16_t>(packet->payload[0] << 8 | packet->payload[1]);
        packet->payload.erase(packet->payload.begin(), packet->payload.begin() + 2);
    }

    const auto sequence = unwrapper_.unwrap(packet->sequence);
    const auto flags = packet->payload[0];
    if ((flags & (kBegin | kInter)) == kBegin && (waiting_ || sequence > next_)) {
        // A key frame: nothing before it is needed any more.
        newest_ = waiting_ ? sequence : std::max(newest_, sequence);
        waiting_ = false;
        next_ = sequence;
        parts_.erase(parts_.begin(), parts_.lower_bound(sequence));
        gaps_.erase(gaps_.begin(), gaps_.lower_bound(sequence));
    }
    if (!waiting_ && sequence >= next_) {
        for (auto missing = newest_ + 1; missing < sequence && gaps_.size() < kMaxGaps; ++missing)
            gaps_.try_emplace(missing, Gap{now});
        newest_ = std::max(newest_, sequence);
        gaps_.erase(sequence);
        parts_.try_emplace(sequence, Part{std::move(*packet), flags});
        assemble(result);
    }
    askForMissing(result, now);
    return result;
}

void VideoAssembler::restart() {
    waiting_ = true;
    parts_.clear();
    gaps_.clear();
}

void VideoAssembler::assemble(Result& result) {
    for (;;) {
        auto end = parts_.begin();
        auto expected = next_;
        bool complete = false;
        while (!complete && end != parts_.end() && end->first == expected) {
            complete = end->second.flags & kEnd;
            ++end;
            ++expected;
        }
        if (!complete)
            return;
        const auto& first = parts_.begin()->second;
        Frame frame{first.packet.speaker.value_or(0), !(first.flags & kInter), {}};
        for (auto part = parts_.begin(); part != end; ++part)
            frame.data.insert(frame.data.end(), part->second.packet.payload.begin() + 1,
                              part->second.packet.payload.end());
        parts_.erase(parts_.begin(), end);
        next_ = expected;
        result.frames.push_back(std::move(frame));
    }
}

void VideoAssembler::askForMissing(Result& result, double now) {
    if (gaps_.size() >= kMaxGaps || parts_.size() >= kMaxParts ||
        (!gaps_.empty() && now - gaps_.begin()->second.since > kGiveUpMs))
        restart();
    if (waiting_) {
        if (ssrc_ != 0 && now - askedForKey_ >= kKeyRetryMs) {
            askedForKey_ = now;
            result.control.push_back(feedbackMessage(kPictureFeedback, ssrc_, 0));
        }
        return;
    }
    std::vector<std::uint32_t> blocks;
    std::int64_t first = 0;
    for (auto& [sequence, gap] : gaps_) {
        if (now - gap.since < kReorderMs || now - gap.asked < kRetryMs)
            continue;
        gap.asked = now;
        if (blocks.empty() || sequence - first > 16) {
            first = sequence;
            blocks.push_back(static_cast<std::uint32_t>(sequence & 0xffff) << 16);
        } else {
            blocks.back() |= 1u << (sequence - first - 1);
        }
    }
    if (blocks.empty())
        return;
    auto message = feedbackMessage(kTransportFeedback, ssrc_, blocks.size());
    for (const auto block : blocks)
        append(message, block, 4);
    result.control.push_back(std::move(message));
}

}  // namespace openspeak
