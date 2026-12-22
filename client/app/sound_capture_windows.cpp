#include "app/sound_capture.hpp"

// clang-format off
#include <windows.h>
// clang-format on
#include <audioclient.h>
#include <audioclientactivationparams.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>
#include <wrl/implements.h>

#include <QMetaObject>
#include <QPointer>

#include <atomic>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "core/log.hpp"
#include "core/screen_sound.hpp"

namespace openspeak::app {
namespace {

using Microsoft::WRL::ComPtr;

constexpr int kRate = 48000;
constexpr int kChannels = 2;

/// Waits for ActivateAudioInterfaceAsync, which answers on another thread.
class Activation
    : public Microsoft::WRL::RuntimeClass<Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
                                          Microsoft::WRL::FtmBase, IActivateAudioInterfaceCompletionHandler> {
public:
    Activation() : done_{CreateEventW(nullptr, TRUE, FALSE, nullptr)} {}
    ~Activation() override { CloseHandle(done_); }

    STDMETHOD(ActivateCompleted)(IActivateAudioInterfaceAsyncOperation* operation) override {
        HRESULT result = E_FAIL;
        ComPtr<IUnknown> unknown;
        if (SUCCEEDED(operation->GetActivateResult(&result, &unknown)) && SUCCEEDED(result))
            result = unknown.As(&client_);
        result_ = result;
        SetEvent(done_);
        return S_OK;
    }

    /// The audio client, or why there is none.
    HRESULT wait(ComPtr<IAudioClient>& client) {
        if (WaitForSingleObject(done_, 5000) != WAIT_OBJECT_0)
            return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
        client = client_;
        return result_;
    }

private:
    HANDLE done_;
    std::atomic<HRESULT> result_{E_FAIL};
    ComPtr<IAudioClient> client_;
};

std::string describe(HRESULT result) {
    char text[32];
    snprintf(text, sizeof text, "0x%08lx", static_cast<unsigned long>(result));
    return text;
}

/// The window that belongs to the program itself. Windows puts those of apps from its Store into a
/// frame of its own, whose program makes no sound.
HWND programWindow(HWND window) {
    wchar_t name[64]{};
    GetClassNameW(window, name, static_cast<int>(std::size(name)));
    if (std::wstring_view{name} != L"ApplicationFrameWindow")
        return window;
    const HWND inside = FindWindowExW(window, nullptr, L"Windows.UI.Core.CoreWindow", nullptr);
    return inside ? inside : window;
}

}  // namespace

struct SoundCapture::Impl {
    std::jthread thread;
    std::atomic<bool> running{false};
};

SoundCapture::SoundCapture(ScreenSound& sound, QObject* parent)
    : QObject{parent}, sound_{sound}, impl_{std::make_unique<Impl>()} {}

SoundCapture::~SoundCapture() { stop(); }

bool SoundCapture::running() const { return impl_->running; }

void SoundCapture::stop() {
    if (impl_->thread.joinable()) {
        impl_->thread.request_stop();
        impl_->thread.join();
    }
    impl_->running = false;
}

void SoundCapture::start(const ScreenCapture::Source& source) {
    stop();
    // A window: the sound of its program. A screen: everything but our own.
    DWORD process = GetCurrentProcessId();
    auto mode = PROCESS_LOOPBACK_MODE_EXCLUDE_TARGET_PROCESS_TREE;
    if (const auto* window = std::any_cast<HWND>(&source.window); window && *window) {
        // A window that was closed has no process. Its sound must not become that of OpenSpeak, which
        // is the voices of the others.
        DWORD owner = 0;
        if (GetWindowThreadProcessId(programWindow(*window), &owner) == 0 || owner == 0 || owner == process) {
            log::warning("sound of the screen: the window has no program of its own");
            QMetaObject::invokeMethod(
                this, [this] { Q_EMIT failed(tr("There is no sound to record for this window.")); },
                Qt::QueuedConnection);
            return;
        }
        process = owner;
        mode = PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE;
    }
    impl_->running = true;
    QPointer<SoundCapture> self{this};
    // What goes into the log, and what people are told.
    const auto fail = [self](const std::string& reason, const QString& told) {
        log::warning("sound of the screen: " + reason);
        QMetaObject::invokeMethod(
            self.data(),
            [self, told] {
                if (self) {
                    self->impl_->running = false;
                    Q_EMIT self->failed(told);
                }
            },
            Qt::QueuedConnection);
    };
    impl_->thread = std::jthread{[this, process, mode, fail](const std::stop_token& stop) {
        if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)))
            return fail("COM did not start", tr("Windows does not let OpenSpeak record sound."));
        struct Uninit {
            ~Uninit() { CoUninitialize(); }
        } uninit;

        AUDIOCLIENT_ACTIVATION_PARAMS params{};
        params.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
        params.ProcessLoopbackParams.TargetProcessId = process;
        params.ProcessLoopbackParams.ProcessLoopbackMode = mode;
        PROPVARIANT variant{};
        variant.vt = VT_BLOB;
        variant.blob.cbSize = sizeof params;
        variant.blob.pBlobData = reinterpret_cast<BYTE*>(&params);

        auto activation = Microsoft::WRL::Make<Activation>();
        ComPtr<IActivateAudioInterfaceAsyncOperation> operation;
        HRESULT result = ActivateAudioInterfaceAsync(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK, __uuidof(IAudioClient),
                                                     &variant, activation.Get(), &operation);
        ComPtr<IAudioClient> client;
        if (SUCCEEDED(result))
            result = activation->wait(client);
        if (FAILED(result) || !client)
            return fail("activating process loopback failed (" + describe(result) + ")",
                        tr("This version of Windows cannot record the sound of programs. It needs Windows 10 "
                           "version 2004 or later."));

        WAVEFORMATEX format{};
        format.wFormatTag = WAVE_FORMAT_PCM;
        format.nChannels = kChannels;
        format.nSamplesPerSec = kRate;
        format.wBitsPerSample = 16;
        format.nBlockAlign = format.nChannels * format.wBitsPerSample / 8;
        format.nAvgBytesPerSec = format.nSamplesPerSec * format.nBlockAlign;
        HANDLE ready = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        struct CloseReady {
            HANDLE h;
            ~CloseReady() { CloseHandle(h); }
        } closeReady{ready};
        ComPtr<IAudioCaptureClient> capture;
        result = client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                    AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
                                        AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM,
                                    200000, 0, &format, nullptr);
        if (SUCCEEDED(result))
            result = client->SetEventHandle(ready);
        if (SUCCEEDED(result))
            result = client->GetService(IID_PPV_ARGS(&capture));
        if (SUCCEEDED(result))
            result = client->Start();
        if (FAILED(result))
            return fail("recording did not start (" + describe(result) + ")",
                        tr("Recording the sound did not start."));
        log::info(std::string{"recording the sound of "} +
                  (mode == PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE ? "a program" : "the computer"));

        std::vector<float> samples;
        while (!stop.stop_requested()) {
            if (WaitForSingleObject(ready, 100) != WAIT_OBJECT_0)
                continue;
            UINT32 frames = 0;
            while (SUCCEEDED(result = capture->GetNextPacketSize(&frames)) && frames > 0) {
                BYTE* data = nullptr;
                DWORD flags = 0;
                if (FAILED(result = capture->GetBuffer(&data, &frames, &flags, nullptr, nullptr)))
                    break;
                samples.resize(static_cast<std::size_t>(frames) * kChannels);
                const auto* pcm = reinterpret_cast<const std::int16_t*>(data);
                for (std::size_t i = 0; i < samples.size(); ++i)
                    samples[i] = (flags & AUDCLNT_BUFFERFLAGS_SILENT) ? 0.0f : pcm[i] / 32768.0f;
                capture->ReleaseBuffer(frames);
                sound_.submit(samples);
            }
            if (FAILED(result))
                break;
        }
        client->Stop();
        if (FAILED(result) && !stop.stop_requested())
            fail("recording ended (" + describe(result) + ")",
                 tr("Recording the sound has ended. Share again to go on with sound."));
    }};
}

}  // namespace openspeak::app
