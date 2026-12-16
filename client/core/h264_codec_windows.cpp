#include "core/h264_codec.hpp"

#include <windows.h>

#include <initguid.h>  // Before the others: defines their GUIDs in this file.

#include <codecapi.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <strmif.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>


namespace openspeak {
namespace {

using Microsoft::WRL::ComPtr;
using namespace std::chrono_literals;

constexpr std::uint8_t kSps = 7, kPps = 8, kSei = 6, kDelimiter = 9;
/// Nobody has a screen like this, but the network may claim so.
constexpr UINT32 kMaxSide = 8192;

void check(HRESULT result, const char* what) {
    if (FAILED(result))
        throw std::runtime_error(what);
}

/// Media Foundation, once for the whole process, and COM for the calling thread.
bool startMediaFoundation() {
    // mfplat.dll is loaded late (see CMakeLists.txt); without it, calling into it would crash.
    static const bool present = LoadLibraryExW(L"mfplat.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32) != nullptr;
    if (!present)
        return false;
    thread_local const bool com = [] {
        const auto result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        return SUCCEEDED(result) || result == RPC_E_CHANGED_MODE;
    }();
    static const bool started = SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_LITE));
    return com && started;
}

std::string utf8(const wchar_t* text) {
    if (!text)
        return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(std::max(size, 1)) - 1, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), size, nullptr, nullptr);
    return out;
}

struct Found {
    ComPtr<IMFTransform> transform;
    std::string name;
};

/// The first transform of the category that turns `input` into `output` and starts.
Found findTransform(const GUID& category, UINT32 flags, const GUID& input, const GUID& output) {
    MFT_REGISTER_TYPE_INFO in{MFMediaType_Video, input};
    MFT_REGISTER_TYPE_INFO out{MFMediaType_Video, output};
    IMFActivate** activates = nullptr;
    UINT32 count = 0;
    if (FAILED(MFTEnumEx(category, flags | MFT_ENUM_FLAG_SORTANDFILTER, &in, &out, &activates, &count)))
        return {};
    Found found;
    for (UINT32 i = 0; i < count; ++i) {
        if (!found.transform && SUCCEEDED(activates[i]->ActivateObject(IID_PPV_ARGS(&found.transform)))) {
            wchar_t* name = nullptr;
            UINT32 length = 0;
            if (SUCCEEDED(activates[i]->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &name, &length))) {
                found.name = utf8(name);
                CoTaskMemFree(name);
            }
        }
        activates[i]->Release();
    }
    CoTaskMemFree(activates);
    return found;
}

void setCodecValue(ICodecAPI* api, const GUID& what, UINT32 value) {
    if (!api)
        return;
    VARIANT variant{};
    variant.vt = VT_UI4;
    variant.ulVal = value;
    api->SetValue(&what, &variant);  // Not every encoder knows every setting.
}

void setCodecFlag(ICodecAPI* api, const GUID& what, bool value) {
    if (!api)
        return;
    VARIANT variant{};
    variant.vt = VT_BOOL;
    variant.boolVal = value ? VARIANT_TRUE : VARIANT_FALSE;
    api->SetValue(&what, &variant);
}

/// The NAL units of Annex B, without their start codes.
std::vector<std::span<const std::uint8_t>> nalUnits(std::span<const std::uint8_t> data) {
    std::vector<std::span<const std::uint8_t>> units;
    std::size_t start = std::string::npos;
    for (std::size_t i = 0; i + 2 < data.size(); ++i) {
        if (data[i] != 0 || data[i + 1] != 0 || data[i + 2] != 1)
            continue;
        if (start != std::string::npos) {
            auto end = i;
            while (end > start && data[end - 1] == 0)
                --end;
            units.push_back(data.subspan(start, end - start));
        }
        start = i + 3;
        i += 2;
    }
    if (start != std::string::npos && start < data.size())
        units.push_back(data.subspan(start));
    return units;
}

std::vector<std::uint8_t> sampleBytes(IMFSample* sample) {
    ComPtr<IMFMediaBuffer> buffer;
    check(sample->ConvertToContiguousBuffer(&buffer), "cannot read the encoded frame");
    BYTE* data = nullptr;
    DWORD length = 0;
    check(buffer->Lock(&data, nullptr, &length), "cannot read the encoded frame");
    std::vector<std::uint8_t> bytes(data, data + length);
    buffer->Unlock();
    return bytes;
}

/// Room for an output sample, for transforms that do not bring their own.
ComPtr<IMFSample> outputSample(IMFTransform* transform) {
    MFT_OUTPUT_STREAM_INFO info{};
    check(transform->GetOutputStreamInfo(0, &info), "no output stream");
    if (info.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES))
        return nullptr;
    ComPtr<IMFSample> sample;
    ComPtr<IMFMediaBuffer> buffer;
    check(MFCreateSample(&sample), "out of memory");
    check(MFCreateMemoryBuffer(std::max<DWORD>(info.cbSize, 1 << 16), &buffer), "out of memory");
    sample->AddBuffer(buffer.Get());
    return sample;
}

}  // namespace

// --- Encoder ---

struct H264Encoder::Impl {
    ~Impl() { close(); }

    void close() {
        if (transform) {
            transform->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
            transform->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
        }
        transform.Reset();
        events.Reset();
        api.Reset();
        width = height = 0;
        inputsWanted = 0;
        ready.clear();
    }

    void start(int frameWidth, int frameHeight) {
        close();
        auto found = findTransform(MFT_CATEGORY_VIDEO_ENCODER, flags, MFVideoFormat_NV12, MFVideoFormat_H264);
        if (!found.transform)
            throw std::runtime_error("the H.264 encoder is gone");
        transform = std::move(found.transform);
        ComPtr<IMFAttributes> attributes;
        UINT32 async = 0;
        if (SUCCEEDED(transform->GetAttributes(&attributes)) &&
            SUCCEEDED(attributes->GetUINT32(MF_TRANSFORM_ASYNC, &async)) && async) {
            check(attributes->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE), "cannot unlock the encoder");
            check(transform.As(&events), "the encoder sends no events");
        }
        transform.As(&api);
        setCodecValue(api.Get(), CODECAPI_AVEncCommonRateControlMode, eAVEncCommonRateControlMode_CBR);
        setCodecValue(api.Get(), CODECAPI_AVEncCommonMeanBitRate, static_cast<UINT32>(kbps) * 1000);
        // Each picture out at once, as receivers are waiting for it.
        setCodecFlag(api.Get(), CODECAPI_AVLowLatencyMode, true);
        if (attributes)
            attributes->SetUINT32(MF_LOW_LATENCY, TRUE);
        setCodecValue(api.Get(), CODECAPI_AVEncMPVDefaultBPictureCount, 0);
        // Key frames come when receivers ask for one.
        setCodecValue(api.Get(), CODECAPI_AVEncMPVGOPSize, static_cast<UINT32>(fps) * 600);

        ComPtr<IMFMediaType> output;
        check(MFCreateMediaType(&output), "out of memory");
        output->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        output->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
        output->SetUINT32(MF_MT_AVG_BITRATE, static_cast<UINT32>(kbps) * 1000);
        MFSetAttributeSize(output.Get(), MF_MT_FRAME_SIZE, frameWidth, frameHeight);
        MFSetAttributeRatio(output.Get(), MF_MT_FRAME_RATE, fps, 1);
        MFSetAttributeRatio(output.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        output->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        output->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_High);
        check(transform->SetOutputType(0, output.Get(), 0), "the encoder takes no H.264 of this size");

        ComPtr<IMFMediaType> input;
        check(MFCreateMediaType(&input), "out of memory");
        input->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        input->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
        MFSetAttributeSize(input.Get(), MF_MT_FRAME_SIZE, frameWidth, frameHeight);
        MFSetAttributeRatio(input.Get(), MF_MT_FRAME_RATE, fps, 1);
        MFSetAttributeRatio(input.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        input->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        check(transform->SetInputType(0, input.Get(), 0), "the encoder takes no pictures of this size");

        check(transform->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0), "the encoder does not start");
        check(transform->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0), "the encoder does not start");
        width = frameWidth;
        height = frameHeight;
        startedFps = fps;
        if (ComPtr<IMFMediaType> type; SUCCEEDED(transform->GetOutputCurrentType(0, &type)))
            readParameterSets(type.Get());
    }

    void readParameterSets(IMFMediaType* type) {
        UINT32 size = 0;
        if (FAILED(type->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &size)) || size == 0)
            return;
        std::vector<std::uint8_t> header(size);
        if (SUCCEEDED(type->GetBlob(MF_MT_MPEG_SEQUENCE_HEADER, header.data(), size, nullptr)))
            parameterSets = std::move(header);
    }

    ComPtr<IMFSample> inputSample(const VideoFrame& frame, std::int64_t ms) {
        const auto pixels = static_cast<std::size_t>(frame.width) * static_cast<std::size_t>(frame.height);
        ComPtr<IMFMediaBuffer> buffer;
        check(MFCreateMemoryBuffer(static_cast<DWORD>(pixels * 3 / 2), &buffer), "out of memory");
        BYTE* data = nullptr;
        check(buffer->Lock(&data, nullptr, nullptr), "out of memory");
        std::memcpy(data, frame.y.data(), pixels);
        // NV12: the two color planes interleaved.
        auto* uv = data + pixels;
        for (std::size_t i = 0; i < frame.u.size(); ++i) {
            uv[2 * i] = frame.u[i];
            uv[2 * i + 1] = frame.v[i];
        }
        buffer->Unlock();
        buffer->SetCurrentLength(static_cast<DWORD>(pixels * 3 / 2));
        ComPtr<IMFSample> sample;
        check(MFCreateSample(&sample), "out of memory");
        sample->AddBuffer(buffer.Get());
        sample->SetSampleTime(ms * 10'000);
        sample->SetSampleDuration(10'000'000 / std::max(startedFps, 1));
        return sample;
    }

    /// Takes one event if there is one; waits up to `patience` for it.
    bool nextEvent(MediaEventType& type, std::chrono::milliseconds patience) {
        const auto until = std::chrono::steady_clock::now() + patience;
        for (;;) {
            ComPtr<IMFMediaEvent> event;
            const auto result = events->GetEvent(MF_EVENT_FLAG_NO_WAIT, &event);
            if (SUCCEEDED(result)) {
                check(event->GetType(&type), "a broken event");
                return true;
            }
            if (result != MF_E_NO_EVENTS_AVAILABLE)
                throw std::runtime_error("the encoder failed");
            if (std::chrono::steady_clock::now() >= until)
                return false;
            std::this_thread::sleep_for(1ms);
        }
    }

    /// One finished picture, as the encoder gave it.
    struct Output {
        std::vector<std::uint8_t> data;
        bool key = false;
        std::int64_t ms = 0;
    };

    /// Returns false if there was nothing.
    bool takeOutput() {
        auto sample = outputSample(transform.Get());
        MFT_OUTPUT_DATA_BUFFER output{};
        output.pSample = sample.Get();
        DWORD status = 0;
        const auto result = transform->ProcessOutput(0, 1, &output, &status);
        ComPtr<IMFSample> produced;
        produced.Attach(sample ? nullptr : output.pSample);
        if (output.pEvents)
            output.pEvents->Release();
        if (result == MF_E_TRANSFORM_NEED_MORE_INPUT)
            return false;
        if (result == MF_E_TRANSFORM_STREAM_CHANGE) {
            ComPtr<IMFMediaType> type;
            check(transform->GetOutputAvailableType(0, 0, &type), "the encoder changed its output");
            check(transform->SetOutputType(0, type.Get(), 0), "the encoder changed its output");
            readParameterSets(type.Get());
            return takeOutput();
        }
        check(result, "the encoder failed");
        IMFSample* done = sample ? sample.Get() : produced.Get();
        // Each picture by itself, with the time of its own: one late picture glued to the next
        // would show only one of them.
        Output out{sampleBytes(done), false, lastInputMs};
        LONGLONG time = 0;
        if (SUCCEEDED(done->GetSampleTime(&time)))
            out.ms = time / 10'000;
        UINT32 clean = 0;
        if (SUCCEEDED(done->GetUINT32(MFSampleExtension_CleanPoint, &clean)) && clean)
            out.key = true;
        if (!out.data.empty())
            ready.push_back(std::move(out));
        return true;
    }

    /// Hands the picture over and collects what comes out for it.
    void run(IMFSample* input) {
        if (!events) {
            check(transform->ProcessInput(0, input, 0), "the encoder refused the picture");
            while (takeOutput()) {
            }
            return;
        }
        // Asynchronous, as encoders of graphics cards are: it says when it wants a picture and
        // when it has something.
        MediaEventType type = MEUnknown;
        while (inputsWanted == 0) {
            if (!nextEvent(type, 2000ms))
                throw std::runtime_error("the encoder wants no pictures");
            if (type == METransformNeedInput)
                ++inputsWanted;
            else if (type == METransformHaveOutput)
                takeOutput();
        }
        const auto before = ready.size();
        check(transform->ProcessInput(0, input, 0), "the encoder refused the picture");
        --inputsWanted;
        // With low latency the picture follows soon. One that comes later goes out on its own
        // with the next call, before the picture of that one.
        auto patience = 100ms;
        while (nextEvent(type, ready.size() == before ? patience : 0ms)) {
            if (type == METransformNeedInput)
                ++inputsWanted;
            else if (type == METransformHaveOutput)
                takeOutput();
            patience = 20ms;
        }
    }

    /// Parameter sets first, each in a unit of its own, and nothing receivers do not need.
    std::vector<std::uint8_t> tidy(std::span<const std::uint8_t> data, bool key) const {
        auto units = nalUnits(data);
        std::erase_if(units, [](auto unit) {
            return unit.empty() || (unit[0] & 0x1f) == kSei || (unit[0] & 0x1f) == kDelimiter;
        });
        const auto isSet = [](auto unit) { return (unit[0] & 0x1f) == kSps || (unit[0] & 0x1f) == kPps; };
        if (key && std::none_of(units.begin(), units.end(), [](auto unit) { return (unit[0] & 0x1f) == kSps; })) {
            auto sets = nalUnits(parameterSets);
            std::erase_if(sets, [&](auto unit) { return unit.empty() || !isSet(unit); });
            units.insert(units.begin(), sets.begin(), sets.end());
        }
        std::stable_partition(units.begin(), units.end(), isSet);
        std::vector<std::uint8_t> out;
        out.reserve(data.size() + parameterSets.size() + 16);
        for (const auto unit : units) {
            out.insert(out.end(), {0, 0, 0, 1});
            out.insert(out.end(), unit.begin(), unit.end());
        }
        return out;
    }

    UINT32 flags = MFT_ENUM_FLAG_HARDWARE;
    std::string name;
    ComPtr<IMFTransform> transform;
    ComPtr<IMFMediaEventGenerator> events;
    ComPtr<ICodecAPI> api;
    int width = 0, height = 0;
    int kbps = 2000, fps = 15, startedFps = 15;
    int inputsWanted = 0;
    std::int64_t lastInputMs = 0;
    std::deque<Output> ready;
    std::vector<std::uint8_t> parameterSets;

    std::optional<EncodedFrame> next() {
        if (ready.empty())
            return std::nullopt;
        auto out = std::move(ready.front());
        ready.pop_front();
        const auto units = nalUnits(out.data);
        const bool key =
            out.key || std::any_of(units.begin(), units.end(), [](auto u) { return !u.empty() && (u[0] & 0x1f) == 5; });
        return EncodedFrame{tidy(out.data, key), key, static_cast<std::uint32_t>(out.ms * 90), VideoCodec::H264};
    }
};

H264Encoder::H264Encoder(std::unique_ptr<Impl> impl) : impl_{std::move(impl)} {}
H264Encoder::~H264Encoder() = default;

std::unique_ptr<H264Encoder> H264Encoder::create(bool software) {
    if (!startMediaFoundation())
        return nullptr;
    auto impl = std::make_unique<Impl>();
    auto found = findTransform(MFT_CATEGORY_VIDEO_ENCODER, impl->flags, MFVideoFormat_NV12, MFVideoFormat_H264);
    if (!found.transform && software) {
        impl->flags = MFT_ENUM_FLAG_SYNCMFT;
        found = findTransform(MFT_CATEGORY_VIDEO_ENCODER, impl->flags, MFVideoFormat_NV12, MFVideoFormat_H264);
    }
    if (!found.transform)
        return nullptr;
    impl->name = found.name.empty() ? "H.264 encoder" : found.name;
    // Each start looks for it again, as a stream of another size needs a new one.
    return std::unique_ptr<H264Encoder>{new H264Encoder{std::move(impl)}};
}

void H264Encoder::setTarget(int kbps, int fps) {
    auto& s = *impl_;
    if (fps != s.fps)
        s.close();  // Set when starting.
    s.fps = std::max(fps, 1);
    if (kbps == s.kbps)
        return;
    s.kbps = kbps;
    setCodecValue(s.api.Get(), CODECAPI_AVEncCommonMeanBitRate, static_cast<UINT32>(kbps) * 1000);
}

std::optional<EncodedFrame> H264Encoder::encode(const VideoFrame& frame, std::int64_t ms, bool key) {
    if (frame.empty())
        return std::nullopt;
    auto& s = *impl_;
    bool started = false;
    if (!s.transform || s.width != frame.width || s.height != frame.height) {
        s.start(frame.width, frame.height);
        started = true;  // A new stream begins with a key frame anyway.
    }
    if (key && !started) {
        VARIANT variant{};
        variant.vt = VT_UI4;
        variant.ulVal = 1;
        // Without this, only starting over gives one.
        if (!s.api || FAILED(s.api->SetValue(&CODECAPI_AVEncVideoForceKeyFrame, &variant)))
            s.start(frame.width, frame.height);
    }
    try {
        s.lastInputMs = ms;
        const auto input = s.inputSample(frame, ms);
        s.run(input.Get());
    } catch (...) {
        s.close();
        throw;
    }
    return s.next();
}

std::optional<EncodedFrame> H264Encoder::more() { return impl_->next(); }

const std::string& H264Encoder::name() const { return impl_->name; }

// --- Decoder ---

struct H264Decoder::Impl {
    ~Impl() {
        if (transform)
            transform->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
    }

    bool start() {
        auto found = findTransform(MFT_CATEGORY_VIDEO_DECODER, MFT_ENUM_FLAG_SYNCMFT, MFVideoFormat_H264,
                                   MFVideoFormat_NV12);
        if (!found.transform)
            return false;
        transform = std::move(found.transform);
        ComPtr<IMFAttributes> attributes;
        // Otherwise it holds frames back to reorder them, which screens never need.
        if (SUCCEEDED(transform->GetAttributes(&attributes)))
            attributes->SetUINT32(MF_LOW_LATENCY, TRUE);
        ComPtr<IMFMediaType> input;
        if (FAILED(MFCreateMediaType(&input)))
            return false;
        input->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        input->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
        input->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        if (FAILED(transform->SetInputType(0, input.Get(), 0)) || !chooseOutput())
            return false;
        transform->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
        transform->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
        return true;
    }

    /// NV12, and what the picture looks like in it.
    bool chooseOutput() {
        for (DWORD i = 0;; ++i) {
            ComPtr<IMFMediaType> type;
            if (FAILED(transform->GetOutputAvailableType(0, i, &type)))
                return false;
            GUID subtype{};
            if (FAILED(type->GetGUID(MF_MT_SUBTYPE, &subtype)) || subtype != MFVideoFormat_NV12)
                continue;
            if (FAILED(transform->SetOutputType(0, type.Get(), 0)))
                return false;
            UINT32 w = 0, h = 0;
            MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &w, &h);
            codedWidth = w;
            codedHeight = h;
            shownWidth = w;
            shownHeight = h;
            MFVideoArea area{};
            if (SUCCEEDED(type->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, reinterpret_cast<UINT8*>(&area),
                                        sizeof(area), nullptr))) {
                shownWidth = std::min<UINT32>(area.Area.cx, w);
                shownHeight = std::min<UINT32>(area.Area.cy, h);
            }
            UINT32 stride = 0;
            pitch = SUCCEEDED(type->GetUINT32(MF_MT_DEFAULT_STRIDE, &stride))
                        ? static_cast<UINT32>(std::abs(static_cast<INT32>(stride)))
                        : w;
            return true;
        }
    }

    VideoFrame picture(IMFSample* sample) const {
        ComPtr<IMFMediaBuffer> buffer;
        check(sample->ConvertToContiguousBuffer(&buffer), "cannot read the picture");
        BYTE* data = nullptr;
        DWORD length = 0;
        check(buffer->Lock(&data, nullptr, &length), "cannot read the picture");
        const auto width = static_cast<int>(shownWidth) & ~1, height = static_cast<int>(shownHeight) & ~1;
        const std::size_t needed = static_cast<std::size_t>(pitch) * codedHeight * 3 / 2;
        if (width < 2 || height < 2 || pitch < shownWidth || length < needed) {
            buffer->Unlock();
            throw std::runtime_error("a picture of the wrong size");
        }
        VideoFrame frame{width, height};
        for (int row = 0; row < height; ++row)
            std::memcpy(frame.y.data() + static_cast<std::size_t>(row) * width,
                        data + static_cast<std::size_t>(row) * pitch, static_cast<std::size_t>(width));
        const auto* uv = data + static_cast<std::size_t>(pitch) * codedHeight;
        for (int row = 0; row < height / 2; ++row)
            for (int column = 0; column < width / 2; ++column) {
                const auto* pair = uv + static_cast<std::size_t>(row) * pitch + 2 * column;
                const auto at = static_cast<std::size_t>(row) * (width / 2) + column;
                frame.u[at] = pair[0];
                frame.v[at] = pair[1];
            }
        buffer->Unlock();
        return frame;
    }

    ComPtr<IMFTransform> transform;
    UINT32 codedWidth = 0, codedHeight = 0, shownWidth = 0, shownHeight = 0, pitch = 0;
};

H264Decoder::H264Decoder(std::unique_ptr<Impl> impl) : impl_{std::move(impl)} {}
H264Decoder::~H264Decoder() = default;

std::unique_ptr<H264Decoder> H264Decoder::create() {
    if (!startMediaFoundation())
        return nullptr;
    auto impl = std::make_unique<Impl>();
    if (!impl->start())
        return nullptr;
    return std::unique_ptr<H264Decoder>{new H264Decoder{std::move(impl)}};
}

bool H264Decoder::available() {
    // On a thread of its own, which is sure to have COM as needed.
    static const bool result = [] {
        bool works = false;
        std::thread{[&works] { works = create() != nullptr; }}.join();
        return works;
    }();
    return result;
}

H264Decoder::Result H264Decoder::decode(std::span<const std::uint8_t> data) {
    auto& s = *impl_;
    Result result;
    try {
        ComPtr<IMFMediaBuffer> buffer;
        check(MFCreateMemoryBuffer(static_cast<DWORD>(data.size()), &buffer), "out of memory");
        BYTE* bytes = nullptr;
        check(buffer->Lock(&bytes, nullptr, nullptr), "out of memory");
        std::memcpy(bytes, data.data(), data.size());
        buffer->Unlock();
        buffer->SetCurrentLength(static_cast<DWORD>(data.size()));
        ComPtr<IMFSample> sample;
        check(MFCreateSample(&sample), "out of memory");
        sample->AddBuffer(buffer.Get());
        if (FAILED(s.transform->ProcessInput(0, sample.Get(), 0)))
            return result;
        for (;;) {
            auto out = outputSample(s.transform.Get());
            MFT_OUTPUT_DATA_BUFFER output{};
            output.pSample = out.Get();
            DWORD status = 0;
            const auto processed = s.transform->ProcessOutput(0, 1, &output, &status);
            ComPtr<IMFSample> produced;
            produced.Attach(out ? nullptr : output.pSample);
            if (output.pEvents)
                output.pEvents->Release();
            if (processed == MF_E_TRANSFORM_NEED_MORE_INPUT)
                break;
            if (processed == MF_E_TRANSFORM_STREAM_CHANGE) {
                if (!s.chooseOutput() || s.codedWidth > kMaxSide || s.codedHeight > kMaxSide)
                    return result;
                continue;
            }
            if (FAILED(processed))
                return result;
            result.frame = s.picture(out ? out.Get() : produced.Get());
        }
        result.ok = true;
    } catch (const std::exception&) {
        result = {};
    }
    return result;
}

}  // namespace openspeak
