#include "core/rtp.hpp"

#include <algorithm>
#include <iterator>

namespace openspeak {
namespace {

constexpr std::size_t kHeaderSize = 12;

std::uint32_t read(std::span<const std::byte> data, std::size_t at, int bytes) {
    std::uint32_t value = 0;
    for (int i = 0; i < bytes; ++i)
        value = value << 8 | std::to_integer<std::uint32_t>(data[at + i]);
    return value;
}

void append(std::vector<std::byte>& out, std::uint32_t value, int bytes) {
    for (int i = bytes - 1; i >= 0; --i)
        out.push_back(static_cast<std::byte>(value >> (8 * i) & 0xff));
}

}  // namespace

std::optional<RtpPacket> parseRtp(std::span<const std::byte> data, std::uint8_t payloadType) {
    if (data.size() < kHeaderSize)
        return std::nullopt;
    const auto flags = read(data, 0, 1);
    const auto type = read(data, 1, 1);
    if (flags >> 6 != 2 || (type & 0x7f) != payloadType)
        return std::nullopt;

    RtpPacket packet;
    packet.payloadType = payloadType;
    packet.marker = type & 0x80;
    packet.sequence = static_cast<std::uint16_t>(read(data, 2, 2));
    packet.timestamp = read(data, 4, 4);
    packet.ssrc = read(data, 8, 4);

    const std::size_t csrcCount = flags & 0x0f;
    std::size_t begin = kHeaderSize + 4 * csrcCount;
    std::size_t end = data.size();
    if (begin > end)
        return std::nullopt;
    if (csrcCount > 0)
        packet.speaker = read(data, kHeaderSize, 4);
    if (csrcCount > 1) {
        const auto mark = read(data, kHeaderSize + 4, 4);
        packet.screenSound = mark == kScreenSoundMark;
        packet.priority = mark == kPriorityMark;
        // Older servers used any second CSRC for this.
        packet.whispered = !packet.screenSound && !packet.priority;
    }
    if (flags & 0x10) {  // header extension
        if (begin + 4 > end)
            return std::nullopt;
        begin += 4 + 4 * std::size_t{read(data, begin + 2, 2)};
    }
    if (flags & 0x20) {  // padding, its length is in the last byte
        const std::size_t padding = read(data, end - 1, 1);
        if (padding == 0 || padding > end)
            return std::nullopt;
        end -= padding;
    }
    if (begin >= end)
        return std::nullopt;
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(data.data());
    packet.payload.assign(bytes + begin, bytes + end);
    return packet;
}

std::vector<std::byte> serializeRtp(const RtpPacket& packet) {
    std::vector<std::byte> out;
    // What is sent is marked for a whisper; what the server sends on, with who it is from.
    std::vector<std::uint32_t> sources;
    if (packet.whisperId) {
        sources.push_back(*packet.whisperId);
    } else if (packet.speaker) {
        sources.push_back(*packet.speaker);
        if (packet.screenSound)
            sources.push_back(kScreenSoundMark);
        else if (packet.whispered)
            sources.push_back(kWhisperedMark);
        else if (packet.priority)
            sources.push_back(kPriorityMark);
    }
    out.reserve(kHeaderSize + 4 * sources.size() + packet.payload.size());
    append(out, 2u << 6 | static_cast<unsigned>(sources.size()), 1);
    append(out, (packet.marker ? 0x80u : 0u) | packet.payloadType, 1);
    append(out, packet.sequence, 2);
    append(out, packet.timestamp, 4);
    append(out, packet.ssrc, 4);
    for (const auto source : sources)
        append(out, source, 4);
    std::ranges::transform(packet.payload, std::back_inserter(out),
                           [](std::uint8_t b) { return std::byte{b}; });
    return out;
}

std::optional<double> reportedLoss(std::span<const std::byte> control, std::uint32_t ssrc) {
    constexpr unsigned kSenderReport = 200, kReceiverReport = 201;
    std::optional<double> loss;
    // Several messages may share one packet.
    while (control.size() >= 8) {
        const auto count = read(control, 0, 1) & 0x1f;
        const auto type = read(control, 1, 1);
        const auto length = 4 * (std::size_t{read(control, 2, 2)} + 1);
        if (length > control.size())
            break;
        const auto message = control.first(length);
        control = control.subspan(length);
        if (type != kSenderReport && type != kReceiverReport)
            continue;
        std::size_t at = type == kSenderReport ? 28 : 8;
        for (unsigned i = 0; i < count && at + 24 <= length; ++i, at += 24)
            if (read(message, at, 4) == ssrc)
                loss = read(message, at + 4, 1) / 256.0;
    }
    return loss;
}

std::int64_t SequenceUnwrapper::unwrap(std::uint16_t sequence) {
    if (last_) {
        const auto delta =
            static_cast<std::int16_t>(sequence - static_cast<std::uint16_t>(*last_));
        last_ = *last_ + delta;
    } else {
        last_ = sequence;
    }
    return *last_;
}

}  // namespace openspeak
