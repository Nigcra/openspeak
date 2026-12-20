#include "core/gpu_frame_windows.hpp"

#include <windows.h>

#include <d3d11_4.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <cstring>
#include <mutex>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

namespace openspeak {
namespace {

using Microsoft::WRL::ComPtr;

/// One is encoded, one waits, one is being made. Graphics cards that finish pictures late hold a
/// few more, but one that holds all of these never gives them back.
constexpr std::size_t kMaxFrames = 12;

/// Averages all source pixels a target pixel covers, as shrink() does, which keeps small text
/// readable, and converts with the same numbers as fromBgra().
constexpr std::string_view kShader = R"(
Texture2D<float4> source : register(t0);
cbuffer Sizes : register(b0) {
    float2 ratio;  // Source pixels for one target pixel.
    int2 limit;    // The last source pixel.
};

float4 corner(uint id : SV_VertexID) : SV_Position {
    return float4(id == 1 ? 3.0 : -1.0, id == 2 ? -3.0 : 1.0, 0.0, 1.0);
}

float3 average(float2 begin, float2 size) {
    const float2 end = begin + size;
    const int2 first = int2(floor(begin + 0.001));
    const int2 last = min(int2(ceil(end - 0.001)) - 1, limit);
    float3 sum = 0;
    float total = 0;
    [loop] for (int y = first.y; y <= last.y; ++y)
        [loop] for (int x = first.x; x <= last.x; ++x) {
            const float2 at = float2(x, y);
            const float2 covered = min(end, at + 1) - max(begin, at);
            const float weight = covered.x * covered.y;
            sum += source.Load(int3(x, y, 0)).rgb * weight;
            total += weight;
        }
    return sum / total;
}

float brightness(float4 at : SV_Position) : SV_Target {
    const float3 c = average(floor(at.xy) * ratio, ratio);
    return dot(c, float3(47, 157, 16)) / 256 + 16.0 / 255;
}

float2 color(float4 at : SV_Position) : SV_Target {
    const float3 c = average(floor(at.xy) * 2 * ratio, 2 * ratio);
    return float2(dot(c, float3(-26, -86, 112)), dot(c, float3(112, -102, -10))) / 256 + 128.0 / 255;
}
)";

struct Sizes {
    float ratio[2];
    INT32 limit[2];
};

void check(HRESULT result, const char* what) {
    if (FAILED(result))
        throw std::runtime_error(what);
}

ComPtr<ID3DBlob> compile(const char* function, const char* model) {
    ComPtr<ID3DBlob> code, errors;
    check(D3DCompile(kShader.data(), kShader.size(), nullptr, nullptr, nullptr, function, model,
                     D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors),
          "a shader does not compile");
    return code;
}

/// Nobody else uses the graphics card's context meanwhile: several calls belong together.
class Alone {
public:
    explicit Alone(ID3D11Multithread* context) : context_{context} { context_->Enter(); }
    ~Alone() { context_->Leave(); }
    Alone(const Alone&) = delete;
    Alone& operator=(const Alone&) = delete;

private:
    ID3D11Multithread* context_;
};

struct Slot {
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11RenderTargetView> brightness, color;
};

/// The textures of one size, used again and again.
struct Pool {
    ComPtr<ID3D11Device> device;
    int width = 0, height = 0;
    std::mutex mutex;
    std::vector<Slot> unused;
    std::size_t made = 0;

    Slot take() {
        {
            const std::lock_guard lock{mutex};
            if (!unused.empty()) {
                auto slot = std::move(unused.back());
                unused.pop_back();
                return slot;
            }
            if (made >= kMaxFrames)
                throw std::runtime_error("the graphics card gives no pictures back");
        }
        Slot slot;
        D3D11_TEXTURE2D_DESC wanted{};
        wanted.Width = static_cast<UINT>(width);
        wanted.Height = static_cast<UINT>(height);
        wanted.MipLevels = wanted.ArraySize = wanted.SampleDesc.Count = 1;
        wanted.Format = DXGI_FORMAT_NV12;
        wanted.Usage = D3D11_USAGE_DEFAULT;
        wanted.BindFlags = D3D11_BIND_RENDER_TARGET;
        check(device->CreateTexture2D(&wanted, nullptr, &slot.texture), "no textures for video");
        // The format chooses which of the two planes is meant.
        D3D11_RENDER_TARGET_VIEW_DESC plane{};
        plane.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        plane.Format = DXGI_FORMAT_R8_UNORM;
        check(device->CreateRenderTargetView(slot.texture.Get(), &plane, &slot.brightness),
              "textures for video cannot be drawn to");
        plane.Format = DXGI_FORMAT_R8G8_UNORM;
        check(device->CreateRenderTargetView(slot.texture.Get(), &plane, &slot.color),
              "textures for video cannot be drawn to");
        const std::lock_guard lock{mutex};
        ++made;
        return slot;
    }

    void giveBack(Slot slot) {
        const std::lock_guard lock{mutex};
        unused.push_back(std::move(slot));
    }
};

class PooledFrame : public D3dFrame {
public:
    PooledFrame(std::shared_ptr<Pool> pool, Slot slot) : pool_{std::move(pool)}, slot_{std::move(slot)} {}
    ~PooledFrame() override { pool_->giveBack(std::move(slot_)); }

    int width() const override { return pool_->width; }
    int height() const override { return pool_->height; }
    ID3D11Device* device() const override { return pool_->device.Get(); }
    ID3D11Texture2D* texture() const override { return slot_.texture.Get(); }
    const Slot& slot() const { return slot_; }

    VideoFrame read() const override { return readNv12(pool_->device.Get(), slot_.texture.Get(), pool_->width, pool_->height); }

private:
    std::shared_ptr<Pool> pool_;
    Slot slot_;
};

}  // namespace

VideoFrame readNv12(ID3D11Device* device, ID3D11Texture2D* texture, int width, int height) {
    D3D11_TEXTURE2D_DESC wanted{};
    texture->GetDesc(&wanted);
    wanted.Usage = D3D11_USAGE_STAGING;
    wanted.BindFlags = 0;
    wanted.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    wanted.MiscFlags = 0;
    ComPtr<ID3D11Texture2D> readable;
    check(device->CreateTexture2D(&wanted, nullptr, &readable), "cannot read the picture");
    ComPtr<ID3D11DeviceContext> context;
    device->GetImmediateContext(&context);
    context->CopyResource(readable.Get(), texture);
    D3D11_MAPPED_SUBRESOURCE pixels{};
    check(context->Map(readable.Get(), 0, D3D11_MAP_READ, 0, &pixels), "cannot read the picture");
    VideoFrame frame{width, height};
    const auto w = static_cast<std::size_t>(frame.width), h = static_cast<std::size_t>(frame.height);
    const auto* from = static_cast<const std::uint8_t*>(pixels.pData);
    for (std::size_t row = 0; row < h; ++row)
        std::memcpy(&frame.y[row * w], from + row * pixels.RowPitch, w);
    // The colours follow all rows of the texture, which may be more than the picture has.
    from += static_cast<std::size_t>(wanted.Height) * pixels.RowPitch;
    for (std::size_t row = 0; row < h / 2; ++row)
        for (std::size_t x = 0; x < w / 2; ++x) {
            frame.u[row * (w / 2) + x] = from[row * pixels.RowPitch + 2 * x];
            frame.v[row * (w / 2) + x] = from[row * pixels.RowPitch + 2 * x + 1];
        }
    context->Unmap(readable.Get(), 0);
    return frame;
}

struct GpuConverter::Impl {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11Multithread> multithread;
    ComPtr<ID3D11VertexShader> corner;
    ComPtr<ID3D11PixelShader> brightness, color;
    ComPtr<ID3D11Buffer> sizes;
    ComPtr<ID3D11RasterizerState> bothSides;
    ComPtr<ID3D11Texture2D> source;
    ComPtr<ID3D11ShaderResourceView> sourceView;
    std::shared_ptr<Pool> pool;

    void draw(ID3D11RenderTargetView* target, ID3D11PixelShader* shader, int width, int height) {
        const D3D11_VIEWPORT view{0, 0, static_cast<float>(width), static_cast<float>(height), 0, 1};
        context->RSSetViewports(1, &view);
        context->OMSetRenderTargets(1, &target, nullptr);
        context->PSSetShader(shader, nullptr, 0);
        context->Draw(3, 0);
    }
};

GpuConverter::GpuConverter(ID3D11Device* device) : impl_{std::make_unique<Impl>()} {
    auto& s = *impl_;
    s.device = device;
    device->GetImmediateContext(&s.context);
    check(s.context.As(&s.multithread), "the graphics card works for one thread only");
    const auto corner = compile("corner", "vs_4_0"), brightness = compile("brightness", "ps_4_0"),
               color = compile("color", "ps_4_0");
    check(device->CreateVertexShader(corner->GetBufferPointer(), corner->GetBufferSize(), nullptr, &s.corner),
          "no shaders");
    check(device->CreatePixelShader(brightness->GetBufferPointer(), brightness->GetBufferSize(), nullptr,
                                    &s.brightness),
          "no shaders");
    check(device->CreatePixelShader(color->GetBufferPointer(), color->GetBufferSize(), nullptr, &s.color),
          "no shaders");
    D3D11_BUFFER_DESC buffer{};
    buffer.ByteWidth = sizeof(Sizes);
    buffer.Usage = D3D11_USAGE_DEFAULT;
    buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    check(device->CreateBuffer(&buffer, nullptr, &s.sizes), "no memory on the graphics card");
    D3D11_RASTERIZER_DESC raster{};
    raster.FillMode = D3D11_FILL_SOLID;
    raster.CullMode = D3D11_CULL_NONE;
    raster.DepthClipEnable = TRUE;
    check(device->CreateRasterizerState(&raster, &s.bothSides), "no memory on the graphics card");
}

GpuConverter::~GpuConverter() = default;

std::shared_ptr<const GpuFrame> GpuConverter::convert(ID3D11Texture2D* source, int maxWidth, int maxHeight) {
    auto& s = *impl_;
    D3D11_TEXTURE2D_DESC from{};
    source->GetDesc(&from);
    const int width = static_cast<int>(from.Width), height = static_cast<int>(from.Height);
    const auto size = fittedSize(width, height, maxWidth, maxHeight);
    if (size.width == 0)
        return nullptr;
    if (s.source.Get() != source) {
        s.sourceView.Reset();
        check(s.device->CreateShaderResourceView(source, nullptr, &s.sourceView), "the picture cannot be read");
        s.source = source;
    }
    if (!s.pool || s.pool->width != size.width || s.pool->height != size.height) {
        // Frames that are still in use keep the old one.
        s.pool = std::make_shared<Pool>();
        s.pool->device = s.device;
        s.pool->width = size.width;
        s.pool->height = size.height;
    }
    const auto frame = std::make_shared<PooledFrame>(s.pool, s.pool->take());
    Sizes sizes{{1, 1}, {width - 1, height - 1}};
    if (size.smaller) {
        sizes.ratio[0] = static_cast<float>(width) / static_cast<float>(size.width);
        sizes.ratio[1] = static_cast<float>(height) / static_cast<float>(size.height);
    }

    const Alone alone{s.multithread.Get()};
    s.context->ClearState();
    s.context->UpdateSubresource(s.sizes.Get(), 0, nullptr, &sizes, 0, 0);
    s.context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    s.context->VSSetShader(s.corner.Get(), nullptr, 0);
    s.context->RSSetState(s.bothSides.Get());
    s.context->PSSetConstantBuffers(0, 1, s.sizes.GetAddressOf());
    s.context->PSSetShaderResources(0, 1, s.sourceView.GetAddressOf());
    s.draw(frame->slot().brightness.Get(), s.brightness.Get(), size.width, size.height);
    s.draw(frame->slot().color.Get(), s.color.Get(), size.width / 2, size.height / 2);
    // Others must find neither the textures in use nor our settings.
    s.context->ClearState();
    s.context->Flush();
    check(s.device->GetDeviceRemovedReason(), "the graphics card is gone");
    return frame;
}

}  // namespace openspeak
