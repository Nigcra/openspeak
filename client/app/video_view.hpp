#pragma once

#include <QRhiWidget>

#include <memory>
#include <vector>

#include "app/picture.hpp"

class QRhiBuffer;
class QRhiGraphicsPipeline;
class QRhiSampler;
class QRhiShaderResourceBindings;
class QRhiTexture;

namespace openspeak::app {

/// Draws pictures of screens with the graphics card: converted from what codecs deliver and made
/// larger or smaller there, which is sharper than QPainter and costs the processor nothing.
/// Everything else, such as names and webcams, is drawn on top of it by ordinary widgets.
class VideoView : public QRhiWidget {
    Q_OBJECT

public:
    struct Tile {
        QRect target;  ///< In pixels of the screen, within this widget.
        SharedPicture picture;
    };

    explicit VideoView(QWidget* parent = nullptr);
    ~VideoView() override;

    /// What to draw, and where. Draws again.
    void setTiles(std::vector<Tile> tiles);

Q_SIGNALS:
    /// The graphics card cannot draw here; pictures have to be drawn some other way.
    void failed();

protected:
    void initialize(QRhiCommandBuffer* cb) override;
    void render(QRhiCommandBuffer* cb) override;
    void releaseResources() override;

private:
    /// What a tile needs on the graphics card.
    struct Drawn {
        QRhiTexture* luma = nullptr;
        QRhiTexture* chroma = nullptr;
        QRhiBuffer* sizes = nullptr;
        QRhiShaderResourceBindings* bindings = nullptr;
        QSize size;
        const Picture* uploaded = nullptr;  ///< Not to be uploaded again.
        SharedPicture keep;                 ///< Keeps it alive while `uploaded` points to it.
    };

    void release(Drawn& drawn);
    void giveUp();

    std::vector<Tile> tiles_;
    std::vector<Drawn> drawn_;
    QRhi* rhi_ = nullptr;
    QRhiBuffer* corners_ = nullptr;
    QRhiSampler* sampler_ = nullptr;
    bool cornersUploaded_ = false;
    QRhiTexture* empty_ = nullptr;  ///< For bindings that only describe the layout.
    QRhiBuffer* layoutSizes_ = nullptr;
    QRhiShaderResourceBindings* layout_ = nullptr;
    QRhiGraphicsPipeline* pipeline_ = nullptr;
    bool failed_ = false;
};

}  // namespace openspeak::app
