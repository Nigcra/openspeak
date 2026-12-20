#include <charconv>
#include <string>

#include "core/h264_codec.hpp"

namespace openspeak {

H264Tuning H264Tuning::parse(std::string_view text) {
    H264Tuning tuning;
    while (!text.empty()) {
        const auto comma = text.find(',');
        const auto item = text.substr(0, comma);
        text = comma == std::string_view::npos ? std::string_view{} : text.substr(comma + 1);
        const auto equals = item.find('=');
        if (equals == std::string_view::npos)
            continue;
        const auto key = item.substr(0, equals);
        const auto value = item.substr(equals + 1);
        int number = 0;
        const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), number);
        if (error != std::errc{} || end != value.data() + value.size())
            continue;
        if (key == "rc")
            tuning.rateControl = number;
        else if (key == "quality")
            tuning.qualityVsSpeed = number;
        else if (key == "buffer")
            tuning.bufferMs = number;
        else if (key == "refine")
            tuning.refine = number;
        else if (key == "refresh")
            tuning.refresh = number;
    }
    return tuning;
}

std::string H264Tuning::describe() const {
    std::string text;
    const auto add = [&](const char* key, const std::optional<int>& value) {
        if (!value)
            return;
        if (!text.empty())
            text += ',';
        text += key;
        text += '=';
        text += std::to_string(*value);
    };
    add("rc", rateControl);
    add("quality", qualityVsSpeed);
    add("buffer", bufferMs);
    add("refine", refine);
    add("refresh", refresh);
    return text.empty() ? "default" : text;
}

}  // namespace openspeak
