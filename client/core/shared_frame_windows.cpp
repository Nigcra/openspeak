#include <windows.h>

#include <d3d11_4.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <atomic>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

#include "core/gpu_frame_windows.hpp"

namespace openspeak {
namespace {

using Microsoft::WRL::ComPtr;

/// One is shown, one waits to be shown, one is on its way, and a few are kept by those who show
/// them until the next arrives. Who holds more than this never gives them back.
constexpr std::size_t kMaxShared = 12;
/// Whoever draws copies a picture at once; waiting longer means something is stuck.
constexpr DWORD kPatienceMs = 500;

void check(HRESULT result, const char* what) {
    if (FAILED(result))
        throw std::runtime_error(what);
}

struct Texture {
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<IDXGIKeyedMutex> mutex;
    HANDLE handle = nullptr;
    int width = 0, height = 0;
    std::uint64_t id = 0;
};

std::atomic<std::uint64_t> lastId{0};

/// Holds the keyed mutex of a texture, key 0, for as long as it exists.
class Held {
public:
    explicit Held(IDXGIKeyedMutex* mutex) : mutex_{mutex} {
        if (mutex_->AcquireSync(0, kPatienceMs) != S_OK)
            throw std::runtime_error("the picture stays in use");
    }
    ~Held() { mutex_->ReleaseSync(0); }
    Held(const Held&) = delete;
    Held& operator=(const Held&) = delete;

private:
    IDXGIKeyedMutex* mutex_;
};

}  // namespace

struct SharedFramePool::Impl : std::enable_shared_from_this<Impl> {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    std::mutex mutex;
    std::vector<Texture> unused;
    std::size_t made = 0;

    ~Impl() {
        for (auto& texture : unused)
            CloseHandle(texture.handle);
    }

    /// Nothing if all are in use.
    std::optional<Texture> take(int width, int height) {
        {
            const std::lock_guard lock{mutex};
            // Those of another size are of no more use.
            std::erase_if(unused, [&](Texture& t) {
                if (t.width == width && t.height == height)
                    return false;
                CloseHandle(t.handle);
                --made;
                return true;
            });
            if (!unused.empty()) {
                auto texture = std::move(unused.back());
                unused.pop_back();
                return texture;
            }
            if (made >= kMaxShared)
                return std::nullopt;
        }
        Texture made_;
        made_.width = width;
        made_.height = height;
        made_.id = ++lastId;
        D3D11_TEXTURE2D_DESC wanted{};
        wanted.Width = static_cast<UINT>(width);
        wanted.Height = static_cast<UINT>(height);
        wanted.MipLevels = wanted.ArraySize = wanted.SampleDesc.Count = 1;
        wanted.Format = DXGI_FORMAT_NV12;
        wanted.Usage = D3D11_USAGE_DEFAULT;
        wanted.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        wanted.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
        check(device->CreateTexture2D(&wanted, nullptr, &made_.texture), "the graphics card cannot share pictures");
        check(made_.texture.As(&made_.mutex), "the graphics card cannot share pictures");
        ComPtr<IDXGIResource1> resource;
        check(made_.texture.As(&resource), "the graphics card cannot share pictures");
        check(resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr,
                                           &made_.handle),
              "the graphics card cannot share pictures");
        const std::lock_guard lock{mutex};
        ++made;
        return made_;
    }

    void giveBack(Texture texture) {
        const std::lock_guard lock{mutex};
        unused.push_back(std::move(texture));
    }
};

namespace {

class PooledShared : public SharedFrame {
public:
    PooledShared(std::shared_ptr<SharedFramePool::Impl> pool, Texture texture)
        : pool_{std::move(pool)}, texture_{std::move(texture)} {}
    ~PooledShared() override { pool_->giveBack(std::move(texture_)); }

    int width() const override { return texture_.width; }
    int height() const override { return texture_.height; }
    ID3D11Device* device() const override { return pool_->device.Get(); }
    ID3D11Texture2D* texture() const override { return texture_.texture.Get(); }
    HANDLE shared() const override { return texture_.handle; }
    std::uint64_t texture_id() const override { return texture_.id; }

    VideoFrame read() const override {
        const Held held{texture_.mutex.Get()};
        return readNv12(pool_->device.Get(), texture_.texture.Get(), texture_.width, texture_.height);
    }

private:
    std::shared_ptr<SharedFramePool::Impl> pool_;
    Texture texture_;
};

}  // namespace

SharedFramePool::SharedFramePool(ID3D11Device* device) : impl_{std::make_shared<Impl>()} {
    impl_->device = device;
    device->GetImmediateContext(&impl_->context);
    // One to see whether it works at all.
    if (auto texture = impl_->take(64, 64))
        impl_->giveBack(std::move(*texture));
}

SharedFramePool::~SharedFramePool() = default;

std::shared_ptr<const SharedFrame> SharedFramePool::copy(ID3D11Texture2D* source, UINT subresource, int width,
                                                         int height) {
    width &= ~1;
    height &= ~1;
    auto texture = impl_->take(width, height);
    if (!texture)
        return nullptr;
    auto* target = texture->texture.Get();
    auto* mutex = texture->mutex.Get();
    auto frame = std::make_shared<PooledShared>(impl_, std::move(*texture));
    {
        const Held held{mutex};
        // NV12 is copied as a whole, the chroma plane with it; the box counts in luma pixels.
        const D3D11_BOX box{0, 0, 0, static_cast<UINT>(width), static_cast<UINT>(height), 1};
        impl_->context->CopySubresourceRegion(target, 0, 0, 0, 0, source, subresource, &box);
    }
    // Without this the copy may wait until the next work for the card, and whoever draws with
    // another device would wait for it.
    impl_->context->Flush();
    return frame;
}

}  // namespace openspeak
