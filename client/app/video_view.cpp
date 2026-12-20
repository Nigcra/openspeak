#include "app/video_view.hpp"

#include <QFile>
#include <QMetaObject>

#include <rhi/qrhi.h>

#include <array>
#include <map>
#include <utility>

#ifdef Q_OS_WIN
#include <d3d11_1.h>
#include <wrl/client.h>

#include "core/gpu_frame_windows.hpp"
#endif

namespace openspeak::app {

#ifdef Q_OS_WIN
struct VideoView::Card {
    struct Opened {
        Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
        Microsoft::WRL::ComPtr<IDXGIKeyedMutex> mutex;
    };
    Microsoft::WRL::ComPtr<ID3D11Device1> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    std::map<std::uint64_t, Opened> opened;  ///< By SharedFrame::texture_id().
};
#else
struct VideoView::Card {};
#endif

namespace {

QShader loadShader(const QString& name) {
    QFile file{name};
    return file.open(QIODevice::ReadOnly) ? QShader::fromSerialized(file.readAll()) : QShader{};
}

/// Two floats each for where a corner goes and which corner of the picture it shows.
constexpr int kFloatsPerCorner = 4;
constexpr int kSizesBytes = 8 * sizeof(float);

}  // namespace

VideoView::VideoView(QWidget* parent) : QRhiWidget{parent} {
    // Textures of decoders on the graphics card are made for Direct3D 11.
#ifdef Q_OS_WIN
    setApi(Api::Direct3D11);
#endif
    connect(this, &QRhiWidget::renderFailed, this, &VideoView::giveUp);
}

VideoView::~VideoView() { releaseResources(); }

void VideoView::setTiles(std::vector<Tile> tiles) {
    tiles_ = std::move(tiles);
    update();
}

void VideoView::giveUp() {
    if (std::exchange(failed_, true))
        return;
    // Not from within drawing, which may be going on.
    QMetaObject::invokeMethod(this, [this] { Q_EMIT failed(); }, Qt::QueuedConnection);
}

void VideoView::release(Drawn& drawn) {
    delete drawn.bindings;
    delete drawn.sizes;
    delete drawn.luma;
    delete drawn.chroma;
#ifdef Q_OS_WIN
    if (drawn.native)
        static_cast<ID3D11Texture2D*>(drawn.native)->Release();
#endif
    drawn = {};
}

void VideoView::releaseResources() {
    for (auto& drawn : drawn_)
        release(drawn);
    drawn_.clear();
    pending_.clear();
    card_.reset();
    delete pipeline_;
    delete layout_;
    delete layoutSizes_;
    delete empty_;
    delete sampler_;
    delete corners_;
    pipeline_ = nullptr;
    layout_ = nullptr;
    layoutSizes_ = nullptr;
    empty_ = nullptr;
    sampler_ = nullptr;
    corners_ = nullptr;
    cornersUploaded_ = false;
    rhi_ = nullptr;
}

void VideoView::initialize(QRhiCommandBuffer*) {
    if (rhi_ != rhi())
        releaseResources();
    rhi_ = rhi();
    if (pipeline_ || failed_ || !rhi_)
        return;
    const auto vertex = loadShader(QStringLiteral(":/shaders/video.vert.qsb"));
    const auto fragment = loadShader(QStringLiteral(":/shaders/video.frag.qsb"));
    if (!vertex.isValid() || !fragment.isValid() || !rhi_->isTextureFormatSupported(QRhiTexture::R8) ||
        !rhi_->isTextureFormatSupported(QRhiTexture::RG8)) {
        giveUp();
        return;
    }
    corners_ = rhi_->newBuffer(QRhiBuffer::Immutable, QRhiBuffer::VertexBuffer, 4 * kFloatsPerCorner * sizeof(float));
    sampler_ = rhi_->newSampler(QRhiSampler::Linear, QRhiSampler::Linear, QRhiSampler::None,
                                QRhiSampler::ClampToEdge, QRhiSampler::ClampToEdge);
    empty_ = rhi_->newTexture(QRhiTexture::R8, QSize{1, 1});
    layoutSizes_ = rhi_->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer, kSizesBytes);
    if (!corners_->create() || !sampler_->create() || !empty_->create() || !layoutSizes_->create()) {
        giveUp();
        return;
    }
    layout_ = rhi_->newShaderResourceBindings();
    layout_->setBindings({
        QRhiShaderResourceBinding::uniformBuffer(0, QRhiShaderResourceBinding::FragmentStage, layoutSizes_),
        QRhiShaderResourceBinding::sampledTexture(1, QRhiShaderResourceBinding::FragmentStage, empty_, sampler_),
        QRhiShaderResourceBinding::sampledTexture(2, QRhiShaderResourceBinding::FragmentStage, empty_, sampler_),
    });
    pipeline_ = rhi_->newGraphicsPipeline();
    pipeline_->setTopology(QRhiGraphicsPipeline::TriangleStrip);
    pipeline_->setShaderStages({{QRhiShaderStage::Vertex, vertex}, {QRhiShaderStage::Fragment, fragment}});
    QRhiVertexInputLayout input;
    input.setBindings({{kFloatsPerCorner * sizeof(float)}});
    input.setAttributes({{0, 0, QRhiVertexInputAttribute::Float2, 0},
                         {0, 1, QRhiVertexInputAttribute::Float2, 2 * sizeof(float)}});
    pipeline_->setVertexInputLayout(input);
    pipeline_->setShaderResourceBindings(layout_);
    pipeline_->setRenderPassDescriptor(renderTarget()->renderPassDescriptor());
    if (!layout_->create() || !pipeline_->create()) {
        delete pipeline_;
        pipeline_ = nullptr;
        giveUp();
        return;
    }
#ifdef Q_OS_WIN
    // Pictures that decoders leave on the graphics card are copied there, with their own device
    // and ours on the same card. Where that does not work, they are read and uploaded.
    const auto* handles = static_cast<const QRhiD3D11NativeHandles*>(rhi_->nativeHandles());
    auto card = std::make_unique<Card>();
    UINT support = 0;
    if (handles && handles->dev && handles->context &&
        SUCCEEDED(static_cast<ID3D11Device*>(handles->dev)->QueryInterface(IID_PPV_ARGS(&card->device))) &&
        SUCCEEDED(card->device->CheckFormatSupport(DXGI_FORMAT_NV12, &support)) &&
        (support & D3D11_FORMAT_SUPPORT_TEXTURE2D) && (support & D3D11_FORMAT_SUPPORT_SHADER_SAMPLE)) {
        card->context = static_cast<ID3D11DeviceContext*>(handles->context);
        card_ = std::move(card);
    }
#endif
}

void* VideoView::openCard(const Picture& picture) {
#ifdef Q_OS_WIN
    const auto* shared = dynamic_cast<const SharedFrame*>(picture.card().get());
    if (!card_ || !card_->device || !shared)
        return nullptr;
    auto it = card_->opened.find(shared->texture_id());
    if (it == card_->opened.end()) {
        // Textures of decoders that are gone stay open otherwise.
        if (card_->opened.size() >= 32 && pending_.empty())
            card_->opened.clear();
        Card::Opened opened;
        if (FAILED(card_->device->OpenSharedResource1(shared->shared(), IID_PPV_ARGS(&opened.texture))) ||
            FAILED(opened.texture.As(&opened.mutex))) {
            // Probably another graphics card; it would not work for the next one either. Those
            // opened before stay, for the copies already planned.
            card_->device.Reset();
            return nullptr;
        }
        it = card_->opened.emplace(shared->texture_id(), std::move(opened)).first;
    }
    return it->second.texture.Get();
#else
    (void)picture;
    return nullptr;
#endif
}

void VideoView::copyFromCard(QRhiCommandBuffer* cb) {
    if (pending_.empty())
        return;
#ifdef Q_OS_WIN
    // Straight to Direct3D, before Qt's own commands of this frame.
    cb->beginExternal();
    for (const auto& [source, i] : pending_) {
        auto* texture = static_cast<ID3D11Texture2D*>(source);
        Microsoft::WRL::ComPtr<IDXGIKeyedMutex> mutex;
        if (FAILED(texture->QueryInterface(IID_PPV_ARGS(&mutex))))
            continue;
        // The decoder copies one picture at a time into it and soon lets go.
        if (mutex->AcquireSync(0, 100) != S_OK)
            continue;
        card_->context->CopyResource(static_cast<ID3D11Texture2D*>(drawn_[i].native), texture);
        mutex->ReleaseSync(0);
        ++copied_;
    }
    cb->endExternal();
#else
    (void)cb;
#endif
    pending_.clear();
}

bool VideoView::prepare(Drawn& drawn, QSize size, bool fromCard) {
    if (drawn.size == size && (drawn.native != nullptr) == fromCard && drawn.bindings)
        return true;
    release(drawn);
    drawn.size = size;
    drawn.luma = rhi_->newTexture(QRhiTexture::R8, size);
    drawn.chroma = rhi_->newTexture(QRhiTexture::RG8, size / 2);
    drawn.sizes = rhi_->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer, kSizesBytes);
    bool made = false;
    if (fromCard) {
#ifdef Q_OS_WIN
        // Both planes of one NV12 texture, as Direct3D shows them to shaders as R8 and RG8.
        D3D11_TEXTURE2D_DESC wanted{};
        wanted.Width = static_cast<UINT>(size.width());
        wanted.Height = static_cast<UINT>(size.height());
        wanted.MipLevels = wanted.ArraySize = wanted.SampleDesc.Count = 1;
        wanted.Format = DXGI_FORMAT_NV12;
        wanted.Usage = D3D11_USAGE_DEFAULT;
        wanted.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        ID3D11Texture2D* texture = nullptr;
        if (SUCCEEDED(card_->device->CreateTexture2D(&wanted, nullptr, &texture))) {
            drawn.native = texture;
            const auto object = reinterpret_cast<quint64>(texture);
            made = drawn.luma->createFrom({object, 0}) && drawn.chroma->createFrom({object, 0});
        }
#endif
    } else {
        made = drawn.luma->create() && drawn.chroma->create();
    }
    if (!made || !drawn.sizes->create()) {
        release(drawn);
        return false;
    }
    drawn.bindings = rhi_->newShaderResourceBindings();
    drawn.bindings->setBindings({
        QRhiShaderResourceBinding::uniformBuffer(0, QRhiShaderResourceBinding::FragmentStage, drawn.sizes),
        QRhiShaderResourceBinding::sampledTexture(1, QRhiShaderResourceBinding::FragmentStage, drawn.luma, sampler_),
        QRhiShaderResourceBinding::sampledTexture(2, QRhiShaderResourceBinding::FragmentStage, drawn.chroma, sampler_),
    });
    if (!drawn.bindings->create()) {
        release(drawn);
        return false;
    }
    return true;
}

void VideoView::render(QRhiCommandBuffer* cb) {
    auto* updates = rhi()->nextResourceUpdateBatch();
    if (!pipeline_) {
        cb->beginPass(renderTarget(), Qt::black, {1.0f, 0}, updates);
        cb->endPass();
        return;
    }
    if (!cornersUploaded_) {
        // The top of the picture at the top, whichever way up the graphics interface counts.
        const float top = rhi_->isYUpInNDC() ? 0.0f : 1.0f, bottom = 1.0f - top;
        const std::array<float, 4 * kFloatsPerCorner> corners{
            -1, -1, 0, bottom, 1, -1, 1, bottom, -1, 1, 0, top, 1, 1, 1, top,
        };
        updates->uploadStaticBuffer(corners_, corners.data());
        cornersUploaded_ = true;
    }
    for (std::size_t i = tiles_.size(); i < drawn_.size(); ++i)
        release(drawn_[i]);
    drawn_.resize(tiles_.size());
    std::vector<std::size_t> shown;
    for (std::size_t i = 0; i < tiles_.size(); ++i) {
        const auto& tile = tiles_[i];
        auto& drawn = drawn_[i];
        if (!tile.picture || tile.picture->size().isEmpty() || tile.target.isEmpty())
            continue;
        const auto size = tile.picture->size();
        if (drawn.uploaded != tile.picture.get()) {
            if (auto* source = openCard(*tile.picture); source && prepare(drawn, size, true)) {
                pending_.emplace_back(source, i);
            } else {
                const auto& frame = tile.picture->frame();
                if (frame.empty() || !prepare(drawn, size, false))
                    continue;
                updates->uploadTexture(drawn.luma, QRhiTextureUploadDescription{{0, 0, QRhiTextureSubresourceUploadDescription{
                                                       frame.y.data(), static_cast<quint32>(frame.y.size())}}});
                // Both colours of a pixel together, as decoders deliver them on the graphics card.
                QByteArray chroma(static_cast<qsizetype>(frame.u.size() * 2), Qt::Uninitialized);
                auto* out = reinterpret_cast<std::uint8_t*>(chroma.data());
                for (std::size_t j = 0; j < frame.u.size(); ++j) {
                    out[2 * j] = frame.u[j];
                    out[2 * j + 1] = frame.v[j];
                }
                updates->uploadTexture(
                    drawn.chroma, QRhiTextureUploadDescription{{0, 0, QRhiTextureSubresourceUploadDescription{chroma}}});
            }
            drawn.uploaded = tile.picture.get();
            drawn.keep = tile.picture;
        } else if (!drawn.bindings) {
            continue;
        }
        const std::array<float, 8> sizes{
            static_cast<float>(size.width()),
            static_cast<float>(size.height()),
            0,
            0,
            static_cast<float>(size.width()) / static_cast<float>(tile.target.width()),
            static_cast<float>(size.height()) / static_cast<float>(tile.target.height()),
            0,
            0,
        };
        updates->updateDynamicBuffer(drawn.sizes, 0, kSizesBytes, sizes.data());
        shown.push_back(i);
    }
    copyFromCard(cb);
    const auto framebuffer = renderTarget()->pixelSize();
    cb->beginPass(renderTarget(), Qt::black, {1.0f, 0}, updates);
    cb->setGraphicsPipeline(pipeline_);
    for (const auto i : shown) {
        const auto& target = tiles_[i].target;
        // Counted from the bottom.
        cb->setViewport({static_cast<float>(target.x()),
                         static_cast<float>(framebuffer.height() - target.y() - target.height()),
                         static_cast<float>(target.width()), static_cast<float>(target.height())});
        cb->setShaderResources(drawn_[i].bindings);
        const QRhiCommandBuffer::VertexInput input{corners_, 0};
        cb->setVertexInput(0, 1, &input);
        cb->draw(4);
    }
    cb->endPass();
}

}  // namespace openspeak::app
