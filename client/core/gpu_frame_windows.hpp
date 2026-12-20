#pragma once

#include <windows.h>

#include <d3d11.h>

#include <cstdint>
#include <memory>

#include "core/gpu_frame.hpp"

namespace openspeak {

/// An NV12 texture.
class D3dFrame : public GpuFrame {
public:
    virtual ID3D11Device* device() const = 0;
    virtual ID3D11Texture2D* texture() const = 0;
};

/// An NV12 texture that other devices can open, as pictures from decoders are for whoever draws
/// them on a device of their own.
class SharedFrame : public D3dFrame {
public:
    /// For ID3D11Device1::OpenSharedResource1. Whoever reads it holds its keyed mutex, key 0.
    virtual HANDLE shared() const = 0;
    /// The same for every frame that uses the same texture again, and never for another texture,
    /// unlike handles, whose numbers come back after they were closed.
    virtual std::uint64_t texture_id() const = 0;
};

/// Textures that other devices can open, used again and again.
class SharedFramePool {
public:
    /// Throws std::runtime_error if the graphics card cannot share NV12 textures.
    explicit SharedFramePool(ID3D11Device* device);
    ~SharedFramePool();
    SharedFramePool(const SharedFramePool&) = delete;
    SharedFramePool& operator=(const SharedFramePool&) = delete;

    /// Copies `width` x `height` at the top left of one subresource of an NV12 texture of the same
    /// device. Nothing while too many of the frames made before are still in use.
    std::shared_ptr<const SharedFrame> copy(ID3D11Texture2D* source, UINT subresource, int width, int height);

    struct Impl;  ///< Shared with the frames, which give their textures back to it.

private:
    std::shared_ptr<Impl> impl_;
};

/// Copies an NV12 texture into ordinary memory, which is slow: `width` x `height` at its top left.
VideoFrame readNv12(ID3D11Device* device, ID3D11Texture2D* texture, int width, int height);

/// Does on the graphics card what fromBgra() does on the processor, with the same result.
/// Only for one thread at a time; the device has to be protected for several threads.
class GpuConverter {
public:
    /// Throws std::runtime_error if the graphics card cannot do it.
    explicit GpuConverter(ID3D11Device* device);
    ~GpuConverter();
    GpuConverter(const GpuConverter&) = delete;
    GpuConverter& operator=(const GpuConverter&) = delete;

    /// `source` is BGRA and can be read by shaders. Nothing if it is too small to be a picture.
    /// Throws std::runtime_error if the graphics card fails, or if too many of the frames made
    /// before are still in use.
    std::shared_ptr<const GpuFrame> convert(ID3D11Texture2D* source, int maxWidth, int maxHeight);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace openspeak
