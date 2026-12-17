#pragma once

#include <d3d11.h>

#include <memory>

#include "core/gpu_frame.hpp"

namespace openspeak {

/// An NV12 texture.
class D3dFrame : public GpuFrame {
public:
    virtual ID3D11Device* device() const = 0;
    virtual ID3D11Texture2D* texture() const = 0;
};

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
