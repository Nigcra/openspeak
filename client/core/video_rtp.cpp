#include "core/video_rtp.hpp"

#include <algorithm>
#include <random>
#include <utility>

namespace openspeak {

std::vector<std::span<const std::uint8_t>> nalUnits(std::span<const std::uint8_t> data) {
    std::vector<std::span<const std::uint8_t>> units;
    std::size_t start = data.size();
    for (std::size_t i = 0; i + 2 < data.size(); ++i) {
        if (data[i] != 0 || data[i + 1] != 0 || data[i + 2] != 1)
            continue;
        if (start < data.size()) {
            auto end = i;
            while (end > start && data[end - 1] == 0)
                --end;
            units.push_back(data.subspan(start, end - start));
        }
        start = i + 3;
        i += 2;
    }
    if (start < data.size())
        units.push_back(data.subspan(start));
    std::erase_if(units, [](auto unit) { return unit.empty(); });
    return units;
}

namespace {

// Payload descriptor of RFC 9628. The other fields are for features nobody uses here. H.264
// packets get the same flags when they arrive.
constexpr std::uint8_t kInter = 0x40, kBegin = 0x08, kEnd = 0x04;

// Types of NAL units in H.264 (RFC 6184).
constexpr std::uint8_t kSlice = 1, kSps = 7, kStapA = 24, kFuA = 28;
constexpr std::uint8_t kStartCode[] = {0, 0, 0, 1};

/// With the headers of all layers this fits into what every network transports.
constexpr std::size_t kMaxPart = 1150;
constexpr std::size_t kHistory = 2048;
/// Packets to send before working out how many of them got lost.
constexpr std::size_t kEnoughSent = 30;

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

/// What goes into the packets of a frame: VP9 with a descriptor in front of each part, H.264
/// as single NAL units or fragments of one (RFC 6184, packetization mode 1).
std::vector<std::vector<std::uint8_t>> payloads(const EncodedFrame& frame) {
    std::vector<std::vector<std::uint8_t>> out;
    if (frame.codec == VideoCodec::Vp9) {
        for (std::size_t at = 0; at < frame.data.size(); at += kMaxPart) {
            const auto size = std::min(kMaxPart, frame.data.size() - at);
            const bool last = at + size == frame.data.size();
            auto& payload = out.emplace_back();
            payload.reserve(size + 1);
            payload.push_back(static_cast<std::uint8_t>((frame.key ? 0 : kInter) | (at == 0 ? kBegin : 0) |
                                                        (last ? kEnd : 0)));
            const auto* data = frame.data.data() + at;
            payload.insert(payload.end(), data, data + size);
        }
        return out;
    }
    for (const auto unit : nalUnits(frame.data)) {
        if (unit.size() <= kMaxPart) {
            out.emplace_back(unit.begin(), unit.end());
            continue;
        }
        const std::uint8_t header = unit[0];
        const auto body = unit.subspan(1);
        for (std::size_t at = 0; at < body.size(); at += kMaxPart - 2) {
            const auto size = std::min(kMaxPart - 2, body.size() - at);
            auto& payload = out.emplace_back();
            payload.reserve(size + 2);
            payload.push_back(static_cast<std::uint8_t>((header & 0xe0) | kFuA));
            payload.push_back(static_cast<std::uint8_t>((at == 0 ? 0x80 : 0) | (at + size == body.size() ? 0x40 : 0) |
                                                        (header & 0x1f)));
            payload.insert(payload.end(), body.begin() + static_cast<std::ptrdiff_t>(at),
                           body.begin() + static_cast<std::ptrdiff_t>(at + size));
        }
    }
    return out;
}

/// The flags of a VP9 descriptor for an H.264 packet, and its part of the frame in Annex B.
/// False if it makes no sense.
bool readH264(const RtpPacket& packet, std::uint8_t& flags, std::vector<std::uint8_t>& data) {
    const auto& payload = packet.payload;
    if (payload.empty())
        return false;
    const auto type = static_cast<std::uint8_t>(payload[0] & 0x1f);
    std::uint8_t kind = type;
    flags = packet.marker ? kEnd : 0;
    if (type == kFuA) {
        if (payload.size() < 3)
            return false;
        kind = static_cast<std::uint8_t>(payload[1] & 0x1f);
        if (payload[1] & 0x80) {
            data.insert(data.end(), std::begin(kStartCode), std::end(kStartCode));
            data.push_back(static_cast<std::uint8_t>((payload[0] & 0xe0) | kind));
        }
        data.insert(data.end(), payload.begin() + 2, payload.end());
    } else if (type == kStapA) {
        for (std::size_t at = 1; at + 2 <= payload.size();) {
            const std::size_t size = static_cast<std::size_t>(payload[at] << 8 | payload[at + 1]);
            at += 2;
            if (size == 0 || at + size > payload.size())
                return false;
            data.insert(data.end(), std::begin(kStartCode), std::end(kStartCode));
            data.insert(data.end(), payload.begin() + static_cast<std::ptrdiff_t>(at),
                        payload.begin() + static_cast<std::ptrdiff_t>(at + size));
            if (at == 3)
                kind = static_cast<std::uint8_t>(payload[at] & 0x1f);
            at += size;
        }
    } else if (type >= 1 && type <= 23) {
        data.insert(data.end(), std::begin(kStartCode), std::end(kStartCode));
        data.insert(data.end(), payload.begin(), payload.end());
    } else {
        return false;
    }
    // Key frames begin with the sequence parameter set; the encoder makes sure of that. The IDR
    // slice after it must not start the frame again.
    if (kind == kSps)
        flags |= kBegin;
    if (kind == kSlice)
        flags |= kInter;
    return true;
}

VideoPacketizer::VideoPacketizer(std::uint32_t ssrc) : ssrc_{ssrc}, history_(kHistory), asked_(kHistory) {
    std::random_device random;
    sequence_ = static_cast<std::uint16_t>(random() & 0x7fff);
}

std::vector<Packet> VideoPacketizer::split(const EncodedFrame& frame) {
    std::vector<Packet> packets;
    auto parts = payloads(frame);
    for (std::size_t i = 0; i < parts.size(); ++i) {
        RtpPacket packet;
        packet.payload = std::move(parts[i]);
        packet.payloadType = frame.codec == VideoCodec::H264 ? kH264PayloadType : kVp9PayloadType;
        packet.sequence = sequence_++;
        packet.timestamp = frame.timestamp;
        packet.ssrc = ssrc_;
        packet.marker = i + 1 == parts.size();
        packets.push_back(serializeRtp(packet));
        history_[packet.sequence % kHistory] = packets.back();
        asked_[packet.sequence % kHistory] = false;
        ++sentSince_;
    }
    return packets;
}

VideoPacketizer::Feedback VideoPacketizer::feedback(std::span<const std::byte> control) {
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
            if (const auto loss = reportedLoss(message, ssrc_))
                result.loss = loss;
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
                if ((bits >> i & 1) && !packet.empty() && read(packet, 2, 2) == wanted) {
                    result.missing.push_back(packet);
                    if (!asked_[wanted % kHistory]) {
                        asked_[wanted % kHistory] = true;
                        ++askedSince_;
                    }
                }
            }
        }
    }
    // Of a few packets, a single one would be a large share.
    if (result.loss && sentSince_ >= kEnoughSent) {
        const auto asked = static_cast<double>(askedSince_) / static_cast<double>(sentSince_);
        result.loss = std::clamp(asked, *result.loss, 1.0);
        sentSince_ = askedSince_ = 0;
    }
    return result;
}

VideoAssembler::Result VideoAssembler::push(std::span<const std::byte> data, double now) {
    Result result;
    auto codec = VideoCodec::Vp9;
    auto packet = parseRtp(data, kVp9PayloadType);
    if (!packet && (packet = parseRtp(data, kH264PayloadType)))
        codec = VideoCodec::H264;
    if (packet) {
        ssrc_ = packet->ssrc;
    } else {
        // Sent again by the server: the number it had at first is in front.
        packet = parseRtp(data, kVp9RepairPayloadType);
        if (!packet && (packet = parseRtp(data, kH264RepairPayloadType)))
            codec = VideoCodec::H264;
        if (!packet || packet->payload.size() < 3)
            return result;
        packet->sequence = static_cast<std::uint16_t>(packet->payload[0] << 8 | packet->payload[1]);
        packet->payload.erase(packet->payload.begin(), packet->payload.begin() + 2);
    }

    Part part{packet->speaker.value_or(0), 0, codec, {}};
    if (codec == VideoCodec::Vp9) {
        part.flags = packet->payload[0];
        part.data.assign(packet->payload.begin() + 1, packet->payload.end());
    } else if (!readH264(*packet, part.flags, part.data)) {
        return result;
    }
    const auto sequence = unwrapper_.unwrap(packet->sequence);
    const auto flags = part.flags;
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
        parts_.try_emplace(sequence, std::move(part));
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
        Frame frame{first.sharer, (first.flags & (kBegin | kInter)) == kBegin, {}, first.codec};
        for (auto part = parts_.begin(); part != end; ++part)
            frame.data.insert(frame.data.end(), part->second.data.begin(), part->second.data.end());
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
