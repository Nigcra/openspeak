#pragma once

#include <QImage>
#include <QWidget>

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <vector>

#include "app/picture.hpp"
#include "app/settings.hpp"

class QHBoxLayout;
class QPainter;
class QLabel;
class QTimer;
class QToolButton;

namespace openspeak::app {

class VideoView;

/// Shows the screens of others: one, or several side by side.
class ScreenWindow : public QWidget {
    Q_OBJECT

public:
    struct Screen {
        std::uint32_t sharer = 0;
        QString nickname;
        bool operator==(const Screen&) const = default;
    };

    ScreenWindow();

    /// Which screens to show, in this order. Pictures of those already shown are kept.
    void setScreens(const std::vector<Screen>& screens, bool together);
    const std::vector<Screen>& screens() const { return screens_; }
    bool shows(std::uint32_t sharer) const;
    void setPicture(std::uint32_t sharer, SharedPicture picture);
    /// Of the first screen, or of `sharer`.
    QImage picture(std::optional<std::uint32_t> sharer = std::nullopt) const;
    /// Whether pictures are drawn with the graphics card, where it can. Otherwise, and where it
    /// cannot, with the processor.
    void setGpu(bool allowed);
    /// Whether pictures that stay on the graphics card can be drawn from there.
    static bool canDrawFromCard();
    /// Whether they are drawn with the graphics card now, as far as known before it drew.
    bool drawsWithGpu() const;
    /// Where each screen is drawn, in the order of screens().
    std::vector<QRect> tiles() const;
    /// How loud the sound of a screen is played, in percent, and whether not at all.
    void setVolume(std::uint32_t sharer, int percent, bool muted);
    /// How the screen comes, shown in the bar, such as "VP9 (processor)".
    void setCodec(std::uint32_t sharer, const QString& codec);
    QString codec(std::uint32_t sharer) const;
    /// What the bar says about the pictures of a screen, such as "2560 × 1440 · 60 FPS".
    QString pictureInfo(std::uint32_t sharer) const;
    int volume(std::uint32_t sharer) const;
    bool muted(std::uint32_t sharer) const;
    /// The screen shown large with the others small below it, or nothing while all are the same size.
    std::optional<std::uint32_t> large() const { return large_; }
    void showLarge(std::optional<std::uint32_t> sharer);

    /// The webcam of somebody sharing, drawn in a corner of their screen.
    void setCameraPicture(std::uint32_t sharer, const QImage& picture);
    /// Forgets the webcams of all others.
    void keepCameras(const std::set<std::uint32_t>& sharers);
    bool showsCamera(std::uint32_t sharer) const { return cameras_.contains(sharer); }
    /// Where and how large webcams are drawn, and whether at all.
    void setPip(Settings::Corner corner, bool large, bool hidden);
    /// Where the webcam of a screen is drawn; empty if it is not.
    QRect cameraRect(std::uint32_t sharer) const;

Q_SIGNALS:
    /// The window was closed: none of its screens is wanted any more.
    void closedByUser();
    void stopRequested(std::uint32_t sharer);
    /// The graphics card does not draw; the processor does it from now on.
    void drawingFailed();
    /// All screens in one window, or each in its own.
    void togetherRequested(bool together);
    void volumeChanged(std::uint32_t sharer, int percent, bool muted);
    /// Webcams are wanted in another corner, size, or not at all.
    void pipRequested(Settings::Corner corner, bool large, bool hidden);

protected:
    void closeEvent(QCloseEvent* event) override;
    void contextMenuEvent(QContextMenuEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    class Overlay;

    struct Volume {
        int percent = 100;
        bool muted = false;
    };

    void toggleFullScreen();
    /// Where the pictures go: all but the bar below them.
    QRect area() const;
    /// A volume control for each screen.
    void buildBar();
    void updateTitle();
    /// Puts the button back to all the same size on the large screen, while the mouse moves.
    void placeBack();
    /// The screen under a point, if any.
    std::optional<std::size_t> tileAt(const QPoint& point) const;
    /// Where the picture of a screen is drawn, in its tile.
    QRect pictureRect(std::size_t index) const;
    /// The same in pixels of the screen, as large as the picture itself when it nearly fits.
    QRect pixelRect(std::size_t index) const;
    /// Everything apart from the pictures; with `pictures` also those.
    void paintOverlay(QPainter& painter, bool pictures);
    /// After a change of what is shown or where.
    void redraw();
    /// Hands the pictures to the graphics card.
    void showPictures();
    void useGpu();

    std::vector<Screen> screens_;
    std::map<std::uint32_t, Volume> volumes_;
    std::map<std::uint32_t, QString> codecs_;
    QWidget* bar_;
    QHBoxLayout* barLayout_;
    std::vector<SharedPicture> pictures_;
    VideoView* video_ = nullptr;  ///< Only while drawing with the graphics card.
    Overlay* overlay_;
    bool gpuAllowed_ = true;
    bool gpuFailed_ = false;
    bool together_ = true;
    /// One screen of several shown large, after a click on it; the others small below it.
    std::optional<std::uint32_t> large_;
    /// The click that began a double click already changed which screen is large.
    bool clickChose_ = false;
    /// Back to all the same size; shown on the large screen for a while after the mouse moved.
    QToolButton* back_;
    QTimer* backTimer_;
    /// Size and pictures a second of each screen, as shown in the bar.
    struct Rate {
        QSize size;
        int pictures = 0;  ///< Since the last count.
        int perSecond = 0;
    };
    std::map<std::uint32_t, Rate> rates_;
    std::map<std::uint32_t, QLabel*> infoLabels_;
    QTimer* rateTimer_;
    void showRates();
    bool sized_ = false;
    std::map<std::uint32_t, QImage> cameras_;
    Settings::Corner pipCorner_ = Settings::Corner::BottomRight;
    bool pipLarge_ = false;
    bool pipHidden_ = false;
};

}  // namespace openspeak::app
