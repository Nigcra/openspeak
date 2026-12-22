#include "app/screen_window.hpp"

#include <QCloseEvent>
#include <QContextMenuEvent>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QPainter>
#include <QScreen>
#include <QSlider>
#include <QTimer>
#include <QToolButton>

#include "app/icons.hpp"
#include "app/video_view.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace openspeak::app {

/// Above the pictures: names, frames, webcams; without the graphics card, the pictures too.
/// Clicks go through to the window.
class ScreenWindow::Overlay : public QWidget {
public:
    explicit Overlay(ScreenWindow* window) : QWidget{window}, window_{window} {
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setAttribute(Qt::WA_NoSystemBackground);
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter{this};
        window_->paintOverlay(painter, !window_->video_);
    }

private:
    ScreenWindow* window_;
};

ScreenWindow::ScreenWindow() {
    // The program ends with its main window, whatever else is open.
    setAttribute(Qt::WA_QuitOnClose, false);
    setAttribute(Qt::WA_OpaquePaintEvent);
    setMinimumSize(240, 160);
    setMouseTracking(true);
    gpuAllowed_ = !qEnvironmentVariableIsSet("OPENSPEAK_NO_GPU_VIEW");
    overlay_ = new Overlay{this};
    resize(960, 540);
    bar_ = new QWidget{this};
    bar_->setObjectName("volumeBar");
    bar_->setAutoFillBackground(true);
    auto palette = bar_->palette();
    palette.setColor(QPalette::Window, QColor{24, 24, 24});
    palette.setColor(QPalette::WindowText, Qt::white);
    bar_->setPalette(palette);
    barLayout_ = new QHBoxLayout{bar_};
    barLayout_->setContentsMargins(8, 2, 8, 2);
    barLayout_->setSpacing(6);

    back_ = new QToolButton{this};
    back_->setObjectName("showAll");
    back_->setText(tr("← Show all"));
    back_->setToolTip(tr("Show all screens the same size again (Esc)"));
    back_->setCursor(Qt::PointingHandCursor);
    back_->setStyleSheet(QStringLiteral(
        "QToolButton { color: white; background: rgba(0, 0, 0, 170); border: 1px solid rgba(255, 255, 255, 90);"
        " border-radius: 4px; padding: 3px 8px; }"
        "QToolButton:hover { background: rgba(60, 60, 60, 220); }"));
    back_->hide();
    connect(back_, &QToolButton::clicked, this, [this] { showLarge(std::nullopt); });
    rateTimer_ = new QTimer{this};
    rateTimer_->setInterval(1000);
    connect(rateTimer_, &QTimer::timeout, this, [this] {
        for (auto& [sharer, rate] : rates_)
            rate.perSecond = std::exchange(rate.pictures, 0);
        showRates();
    });
    rateTimer_->start();
    backTimer_ = new QTimer{this};
    backTimer_->setSingleShot(true);
    backTimer_->setInterval(2000);
    // Out of the way while watching, unless the mouse is on it.
    connect(backTimer_, &QTimer::timeout, this, [this] {
        if (back_->underMouse())
            backTimer_->start();
        else {
            back_->hide();
            redraw();
        }
    });
}

void ScreenWindow::placeBack() {
    if (!large_) {
        back_->hide();
        backTimer_->stop();
        return;
    }
    const auto rects = tiles();
    const auto it = std::ranges::find(screens_, *large_, &Screen::sharer);
    const auto& tile = rects[static_cast<std::size_t>(it - screens_.begin())];
    back_->adjustSize();
    back_->move(tile.topLeft() + QPoint{8, 8});
    back_->show();
    back_->raise();
    backTimer_->start();
    redraw();
}

QRect ScreenWindow::area() const {
    auto room = rect();
    if (bar_->isVisible())
        room.setBottom(room.bottom() - bar_->height());
    return room;
}

void ScreenWindow::buildBar() {
    infoLabels_.clear();
    while (auto* item = barLayout_->takeAt(0)) {
        delete item->widget();
        delete item;
    }
    const auto color = Qt::white;
    for (const auto& screen : screens_) {
        const auto sharer = screen.sharer;
        const auto volume = volumes_[sharer];
        if (screens_.size() > 1) {
            auto* name = new QLabel{screen.nickname};
            name->setTextFormat(Qt::PlainText);
            name->setMaximumWidth(140);
            barLayout_->addWidget(name);
        }
        auto* mute = new QToolButton;
        mute->setObjectName("screenMute");
        mute->setCheckable(true);
        mute->setChecked(volume.muted);
        mute->setAutoRaise(true);
        mute->setToolTip(tr("Sound of the screen off"));
        mute->setAccessibleName(tr("Sound of the screen of %1 off").arg(screen.nickname));
        const auto showMute = [mute, color](bool muted) {
            mute->setIcon(icon(muted ? QStringLiteral("headphones-off") : QStringLiteral("headphones"), color));
        };
        showMute(volume.muted);
        auto* slider = new QSlider{Qt::Horizontal};
        slider->setObjectName("screenVolume");
        slider->setRange(0, 200);
        slider->setPageStep(10);
        slider->setValue(volume.percent);
        slider->setMaximumWidth(160);
        slider->setAccessibleName(tr("Volume of the screen of %1").arg(screen.nickname));
        slider->setToolTip(tr("%1 %").arg(volume.percent));
        connect(mute, &QToolButton::toggled, this, [this, sharer, showMute](bool muted) {
            auto& v = volumes_[sharer];
            v.muted = muted;
            showMute(muted);
            Q_EMIT volumeChanged(sharer, v.percent, v.muted);
        });
        connect(slider, &QSlider::valueChanged, this, [this, sharer, slider](int percent) {
            auto& v = volumes_[sharer];
            v.percent = percent;
            slider->setToolTip(tr("%1 %").arg(percent));
            Q_EMIT volumeChanged(sharer, v.percent, v.muted);
        });
        barLayout_->addWidget(mute);
        barLayout_->addWidget(slider);
        if (const auto codec = codecs_.find(sharer); codec != codecs_.end()) {
            auto* label = new QLabel{codec->second};
            label->setTextFormat(Qt::PlainText);
            label->setObjectName("screenCodec");
            label->setToolTip(tr("How the pictures of this screen are encoded"));
            barLayout_->addWidget(label);
        }
        auto* info = new QLabel;
        info->setObjectName("screenInfo");
        info->setToolTip(tr("Size of the pictures as they arrive, and how many come each second"));
        infoLabels_[sharer] = info;
        barLayout_->addWidget(info);
        barLayout_->addSpacing(12);
    }
    barLayout_->addStretch();
    // Shown now, not later: hidden ones do not count for the height, and the window may already be
    // open, without a resize to come that would fix it.
    for (int i = 0; i < barLayout_->count(); ++i)
        if (auto* widget = barLayout_->itemAt(i)->widget())
            widget->show();
    barLayout_->activate();
    const int barHeight = bar_->sizeHint().height();
    bar_->setGeometry(0, height() - barHeight, width(), barHeight);
    redraw();
}

QString ScreenWindow::pictureInfo(std::uint32_t sharer) const {
    const auto it = rates_.find(sharer);
    if (it == rates_.end() || it->second.size.isEmpty())
        return {};
    return tr("%1 × %2 · %3 FPS").arg(it->second.size.width()).arg(it->second.size.height()).arg(it->second.perSecond);
}

void ScreenWindow::showRates() {
    for (const auto& [sharer, label] : infoLabels_)
        label->setText(pictureInfo(sharer));
}

void ScreenWindow::setCodec(std::uint32_t sharer, const QString& codec) {
    auto& known = codecs_[sharer];
    if (known == codec)
        return;
    known = codec;
    if (shows(sharer))
        buildBar();
}

QString ScreenWindow::codec(std::uint32_t sharer) const {
    const auto it = codecs_.find(sharer);
    return it == codecs_.end() ? QString{} : it->second;
}

void ScreenWindow::setVolume(std::uint32_t sharer, int percent, bool muted) {
    // Building the bar anew would take away the slider that somebody is just moving.
    if (const auto before = volumes_.find(sharer);
        before != volumes_.end() && before->second.percent == percent && before->second.muted == muted)
        return;
    volumes_[sharer] = {percent, muted};
    if (shows(sharer))
        buildBar();
}

int ScreenWindow::volume(std::uint32_t sharer) const {
    const auto it = volumes_.find(sharer);
    return it == volumes_.end() ? 100 : it->second.percent;
}

bool ScreenWindow::muted(std::uint32_t sharer) const {
    const auto it = volumes_.find(sharer);
    return it != volumes_.end() && it->second.muted;
}

void ScreenWindow::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    const int barHeight = bar_->sizeHint().height();
    bar_->setGeometry(0, height() - barHeight, width(), barHeight);
    if (back_->isVisible())
        placeBack();
    redraw();
}

void ScreenWindow::setScreens(const std::vector<Screen>& screens, bool together) {
    if (!screens.empty() && isVisible() && together == together_ && screens == screens_)
        return;
    std::vector<SharedPicture> pictures;
    for (const auto& screen : screens) {
        const auto before = std::ranges::find(screens_, screen.sharer, &Screen::sharer);
        pictures.push_back(before == screens_.end() ? nullptr : pictures_[before - screens_.begin()]);
    }
    const bool wasEmpty = screens_.empty();
    screens_ = screens;
    std::erase_if(rates_, [this](const auto& rate) { return !shows(rate.first); });
    std::erase_if(cameras_, [this](const auto& camera) { return !shows(camera.first); });
    pictures_ = std::move(pictures);
    together_ = together;
    if (large_ && (!shows(*large_) || screens_.size() < 2)) {
        large_.reset();
        placeBack();
    }
    buildBar();
    if (screens_.empty()) {
        hide();
        sized_ = false;
        return;
    }
    updateTitle();
    if (wasEmpty || !isVisible()) {
        show();
        raise();
        activateWindow();
    }
    redraw();
}

void ScreenWindow::setCameraPicture(std::uint32_t sharer, const QImage& picture) {
    if (pipHidden_ || !shows(sharer))
        return;
    cameras_[sharer] = picture;
    overlay_->update();
}

void ScreenWindow::keepCameras(const std::set<std::uint32_t>& sharers) {
    if (std::erase_if(cameras_, [&](const auto& c) { return !sharers.contains(c.first); }) > 0)
        overlay_->update();
}

void ScreenWindow::setPip(Settings::Corner corner, bool large, bool hidden) {
    pipCorner_ = corner;
    pipLarge_ = large;
    pipHidden_ = hidden;
    if (hidden)
        cameras_.clear();
    overlay_->update();
}

QRect ScreenWindow::pictureRect(std::size_t index) const {
    const auto rects = tiles();
    if (index >= rects.size() || index >= pictures_.size())
        return {};
    const auto& tile = rects[index];
    const auto& picture = pictures_[index];
    if (!picture)
        return tile;
    const auto size = picture->size().scaled(tile.size(), Qt::KeepAspectRatio);
    return {tile.topLeft() + QPoint{(tile.width() - size.width()) / 2, (tile.height() - size.height()) / 2}, size};
}

QRect ScreenWindow::pixelRect(std::size_t index) const {
    const auto rects = tiles();
    if (index >= rects.size() || index >= pictures_.size() || !pictures_[index])
        return {};
    const auto& tile = rects[index];
    const auto picture = pictures_[index]->size();
    const auto ratio = devicePixelRatioF();
    const QRect room{(QPointF{tile.topLeft()} * ratio).toPoint(), (QSizeF{tile.size()} * ratio).toSize()};
    auto size = picture.scaled(room.size(), Qt::KeepAspectRatio);
    // Pixel for pixel when it nearly fits, so that text stays sharp.
    if (qAbs(size.width() - picture.width()) <= 2 && picture.width() <= room.width() + 2 &&
        picture.height() <= room.height() + 2)
        size = picture;
    return {room.topLeft() + QPoint{(room.width() - size.width()) / 2, (room.height() - size.height()) / 2}, size};
}

QRect ScreenWindow::cameraRect(std::uint32_t sharer) const {
    const auto camera = cameras_.find(sharer);
    const auto it = std::ranges::find(screens_, sharer, &Screen::sharer);
    if (camera == cameras_.end() || camera->second.isNull() || it == screens_.end())
        return {};
    const auto picture = pictureRect(static_cast<std::size_t>(it - screens_.begin()));
    // Small next to a large screen, and never so small that the face is gone.
    const int width = std::max(64, picture.width() * (pipLarge_ ? 30 : 18) / 100);
    const auto size = camera->second.size().scaled(QSize{width, width}, Qt::KeepAspectRatio);
    if (size.width() > picture.width() / 2 || size.height() > picture.height() / 2)
        return {};
    const int margin = 12;
    const bool left = pipCorner_ == Settings::Corner::TopLeft || pipCorner_ == Settings::Corner::BottomLeft;
    const bool top = pipCorner_ == Settings::Corner::TopLeft || pipCorner_ == Settings::Corner::TopRight;
    const int x = left ? picture.left() + margin : picture.right() + 1 - margin - size.width();
    const int y = top ? picture.top() + margin : picture.bottom() + 1 - margin - size.height();
    return {QPoint{x, y}, size};
}

bool ScreenWindow::shows(std::uint32_t sharer) const {
    return std::ranges::find(screens_, sharer, &Screen::sharer) != screens_.end();
}

void ScreenWindow::setPicture(std::uint32_t sharer, SharedPicture picture) {
    const auto it = std::ranges::find(screens_, sharer, &Screen::sharer);
    if (it == screens_.end() || !picture)
        return;
    auto& shown = pictures_[it - screens_.begin()];
    // Where pictures go changes only with their size; otherwise the graphics card draws them alone.
    const bool moved = !shown || shown->size() != picture->size();
    shown = std::move(picture);
    const auto size = shown->size();
    auto& rate = rates_[sharer];
    ++rate.pictures;
    if (rate.size != size) {
        rate.size = size;
        showRates();
    }
    if (!sized_ && screens_.size() == 1 && !isFullScreen() && !isMaximized()) {
        sized_ = true;
        // As large as the picture, if there is room.
        const auto room = screen()->availableSize() * 0.85;
        auto fitted = size / devicePixelRatioF();
        if (fitted.width() > room.width() || fitted.height() > room.height())
            fitted.scale(room, Qt::KeepAspectRatio);
        resize(fitted + QSize{0, bar_->sizeHint().height()});
    }
    if (moved || !video_)
        redraw();
    else
        showPictures();
}

QImage ScreenWindow::picture(std::optional<std::uint32_t> sharer) const {
    if (screens_.empty())
        return {};
    const auto it = sharer ? std::ranges::find(screens_, *sharer, &Screen::sharer) : screens_.begin();
    if (it == screens_.end() || !pictures_[it - screens_.begin()])
        return {};
    return pictures_[it - screens_.begin()]->image();
}

bool ScreenWindow::canDrawFromCard() {
#ifdef Q_OS_WIN
    return !qEnvironmentVariableIsSet("OPENSPEAK_NO_GPU_VIEW");
#else
    return false;
#endif
}

void ScreenWindow::setGpu(bool allowed) {
    allowed = allowed && !qEnvironmentVariableIsSet("OPENSPEAK_NO_GPU_VIEW");
    if (allowed == gpuAllowed_)
        return;
    gpuAllowed_ = allowed;
    // Chosen again, the graphics card gets another try.
    gpuFailed_ = false;
    redraw();
}

bool ScreenWindow::drawsWithGpu() const { return video_ != nullptr; }

void ScreenWindow::useGpu() {
    const bool wanted = gpuAllowed_ && !gpuFailed_ && !screens_.empty();
    if (wanted == (video_ != nullptr))
        return;
    if (!wanted) {
        delete video_;
        video_ = nullptr;
        return;
    }
    video_ = new VideoView{this};
    video_->setAttribute(Qt::WA_TransparentForMouseEvents);
    connect(video_, &VideoView::failed, this, [this] {
        // Drawn with the processor from now on, until the setting is chosen again.
        gpuFailed_ = true;
        video_->deleteLater();
        video_ = nullptr;
        Q_EMIT drawingFailed();
        redraw();
    });
    video_->show();
    // Below everything else.
    video_->lower();
}

void ScreenWindow::showPictures() {
    if (!video_)
        return;
    std::vector<VideoView::Tile> tiles;
    for (std::size_t i = 0; i < pictures_.size(); ++i)
        tiles.push_back({pixelRect(i), pictures_[i]});
    video_->setTiles(std::move(tiles));
}

void ScreenWindow::redraw() {
    useGpu();
    const auto room = area();
    if (video_)
        video_->setGeometry(room);
    overlay_->setGeometry(room);
    overlay_->raise();
    bar_->raise();
    if (back_->isVisible())
        back_->raise();
    showPictures();
    overlay_->update();
}

void ScreenWindow::updateTitle() {
    QStringList names;
    for (const auto& screen : screens_)
        names.append(screen.nickname);
    setWindowTitle(screens_.size() == 1 ? tr("Screen of %1 (F11: full screen)").arg(names.front())
                                        : tr("Screens of %1 (F11: full screen)").arg(names.join(QStringLiteral(", "))));
}

std::vector<QRect> ScreenWindow::tiles() const {
    std::vector<QRect> result(screens_.size());
    if (screens_.empty())
        return result;
    if (large_) {
        // The large one on top, the others in a row below it, in the middle.
        const auto room = area();
        const int others = static_cast<int>(screens_.size()) - 1, margin = 8, gap = 8;
        int high = std::clamp(room.height() * 18 / 100, 60, 160);
        int wide = high * 16 / 9;
        if (others * wide + (others - 1) * gap + 2 * margin > room.width()) {
            wide = std::max(16, (room.width() - 2 * margin - (others - 1) * gap) / others);
            high = wide * 9 / 16;
        }
        const int top = room.bottom() + 1 - margin - high;
        int x = room.left() + (room.width() - (others * wide + (others - 1) * gap)) / 2;
        for (std::size_t i = 0; i < screens_.size(); ++i) {
            if (screens_[i].sharer == *large_) {
                result[i] = QRect{room.left(), room.top(), room.width(), std::max(1, top - margin - room.top())};
            } else {
                result[i] = QRect{x, top, wide, high};
                x += wide + gap;
            }
        }
        return result;
    }
    // The grid that leaves the pictures largest, as most screens are wider than high.
    const auto room = area();
    const int count = static_cast<int>(screens_.size());
    int best = 1;
    double bestArea = 0;
    for (int columns = 1; columns <= count; ++columns) {
        const int rows = (count + columns - 1) / columns;
        const double w = static_cast<double>(room.width()) / columns, h = static_cast<double>(room.height()) / rows;
        const double area = std::min(w, h * 16 / 9) * std::min(h, w * 9 / 16);
        if (area > bestArea + 1) {
            best = columns;
            bestArea = area;
        }
    }
    const int rows = (count + best - 1) / best;
    for (int i = 0; i < count; ++i) {
        const int x = i % best, y = i / best;
        result[static_cast<std::size_t>(i)] =
            QRect{QPoint{room.width() * x / best, room.height() * y / rows},
                  QPoint{room.width() * (x + 1) / best - 1, room.height() * (y + 1) / rows - 1}};
    }
    return result;
}

std::optional<std::size_t> ScreenWindow::tileAt(const QPoint& point) const {
    const auto rects = tiles();
    for (std::size_t i = 0; i < rects.size(); ++i)
        if (rects[i].contains(point))
            return i;
    return std::nullopt;
}

void ScreenWindow::closeEvent(QCloseEvent* event) {
    event->accept();
    Q_EMIT closedByUser();
}

void ScreenWindow::contextMenuEvent(QContextMenuEvent* event) {
    QMenu menu{this};
    if (const auto tile = tileAt(event->pos())) {
        const auto sharer = screens_[*tile].sharer;
        connect(menu.addAction(tr("Stop watching %1").arg(screens_[*tile].nickname)), &QAction::triggered, this,
                [this, sharer] { Q_EMIT stopRequested(sharer); });
        if (screens_.size() > 1 && large_ != sharer)
            connect(menu.addAction(tr("Show %1 large").arg(screens_[*tile].nickname)), &QAction::triggered, this,
                    [this, sharer] { showLarge(sharer); });
    }
    if (large_)
        connect(menu.addAction(tr("Show all the same size")), &QAction::triggered, this,
                [this] { showLarge(std::nullopt); });
    auto* cameras = menu.addMenu(tr("Webcams"));
    const auto addCorner = [&](const QString& text, Settings::Corner corner) {
        auto* action = cameras->addAction(text);
        action->setCheckable(true);
        action->setChecked(!pipHidden_ && pipCorner_ == corner);
        connect(action, &QAction::triggered, this, [this, corner] { Q_EMIT pipRequested(corner, pipLarge_, false); });
    };
    addCorner(tr("Top left"), Settings::Corner::TopLeft);
    addCorner(tr("Top right"), Settings::Corner::TopRight);
    addCorner(tr("Bottom left"), Settings::Corner::BottomLeft);
    addCorner(tr("Bottom right"), Settings::Corner::BottomRight);
    cameras->addSeparator();
    auto* large = cameras->addAction(tr("Large"));
    large->setCheckable(true);
    large->setChecked(pipLarge_);
    connect(large, &QAction::toggled, this, [this](bool on) { Q_EMIT pipRequested(pipCorner_, on, false); });
    auto* hidden = cameras->addAction(tr("Hide webcams"));
    hidden->setCheckable(true);
    hidden->setChecked(pipHidden_);
    connect(hidden, &QAction::toggled, this, [this](bool on) { Q_EMIT pipRequested(pipCorner_, pipLarge_, on); });
    auto* together = menu.addAction(tr("Several screens side by side in one window"));
    together->setCheckable(true);
    together->setChecked(together_);
    connect(together, &QAction::toggled, this, [this](bool on) { Q_EMIT togetherRequested(on); });
    menu.addSeparator();
    connect(menu.addAction(isFullScreen() ? tr("Leave full screen") : tr("Full screen")), &QAction::triggered, this,
            &ScreenWindow::toggleFullScreen);
    menu.exec(event->globalPos());
}

void ScreenWindow::toggleFullScreen() {
    setWindowState(windowState() ^ Qt::WindowFullScreen);
}

void ScreenWindow::keyPressEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_F11 || (event->key() == Qt::Key_Escape && isFullScreen()))
        toggleFullScreen();
    else if (event->key() == Qt::Key_Escape && large_)
        showLarge(std::nullopt);
    else
        QWidget::keyPressEvent(event);
}

void ScreenWindow::showLarge(std::optional<std::uint32_t> sharer) {
    large_ = sharer && shows(*sharer) && screens_.size() > 1 ? sharer : std::nullopt;
    setCursor(Qt::ArrowCursor);
    placeBack();
    redraw();
}

void ScreenWindow::mousePressEvent(QMouseEvent* event) {
    // With several, a click shows that one large, and a click on one of the small ones swaps.
    clickChose_ = false;
    if (event->button() == Qt::LeftButton && screens_.size() > 1) {
        if (const auto tile = tileAt(event->position().toPoint()); tile && screens_[*tile].sharer != large_) {
            showLarge(screens_[*tile].sharer);
            clickChose_ = true;
            return;
        }
    }
    QWidget::mousePressEvent(event);
}

void ScreenWindow::mouseDoubleClickEvent(QMouseEvent* event) {
    // A double click on what is shown large is for the full screen; one that began by choosing
    // which screen is large has done enough.
    if (std::exchange(clickChose_, false))
        return;
    const auto tile = tileAt(event->position().toPoint());
    if (screens_.size() == 1 || (tile && screens_[*tile].sharer == large_))
        toggleFullScreen();
}

void ScreenWindow::mouseMoveEvent(QMouseEvent* event) {
    const auto tile = tileAt(event->position().toPoint());
    const bool choosable = screens_.size() > 1 && tile && screens_[*tile].sharer != large_;
    setCursor(choosable ? Qt::PointingHandCursor : Qt::ArrowCursor);
    if (large_)
        placeBack();
    QWidget::mouseMoveEvent(event);
}

void ScreenWindow::paintEvent(QPaintEvent*) {
    QPainter painter{this};
    painter.fillRect(rect(), Qt::black);
}

void ScreenWindow::paintOverlay(QPainter& painter, bool pictures) {
    if (pictures)
        painter.fillRect(rect(), Qt::black);
    const auto rects = tiles();
    const auto ratio = devicePixelRatioF();
    for (std::size_t i = 0; i < screens_.size(); ++i) {
        const auto& tile = rects[i];
        if (tile.isEmpty())
            continue;
        const auto& picture = pictures_[i];
        painter.save();
        painter.setClipRect(tile);
        if (!picture) {
            painter.setPen(Qt::white);
            painter.drawText(tile, Qt::AlignCenter, tr("Waiting for the picture…"));
        } else if (pictures) {
            // In real pixels, so that text stays sharp when nothing has to be scaled.
            painter.scale(1 / ratio, 1 / ratio);
            const auto target = pixelRect(i);
            painter.setRenderHint(QPainter::SmoothPixmapTransform, target.size() != picture->size());
            painter.drawImage(target, picture->image());
        }
        painter.restore();
        // The small ones get a frame, so that they stand apart from the large one.
        if (large_ && screens_[i].sharer != *large_) {
            painter.setPen(QPen{QColor{255, 255, 255, 110}, 1});
            painter.drawRect(tile.adjusted(0, 0, -1, -1));
        }
        // Their webcam, if they have it on.
        if (const auto camera = cameraRect(screens_[i].sharer); !camera.isEmpty()) {
            painter.setRenderHint(QPainter::SmoothPixmapTransform);
            painter.drawImage(camera, cameras_.at(screens_[i].sharer));
            painter.setPen(QPen{QColor{255, 255, 255, 160}, 1});
            painter.drawRect(camera.adjusted(0, 0, -1, -1));
        }
        // Whose it is, when there are several.
        if (screens_.size() > 1) {
            const auto name = screens_[i].nickname;
            const QRect label = painter.fontMetrics().boundingRect(name).adjusted(-6, -3, 6, 3);
            // Beside the button back, while it is there.
            const bool beside = back_->isVisible() && large_ && screens_[i].sharer == *large_;
            const QPoint corner = beside ? back_->geometry().topRight() + QPoint{8, (back_->height() - label.height()) / 2}
                                         : tile.topLeft() + QPoint{8, 8};
            const QRect placed = label.translated(corner - label.topLeft());
            painter.fillRect(placed, QColor{0, 0, 0, 160});
            painter.setPen(Qt::white);
            painter.drawText(placed, Qt::AlignCenter, name);
        }
    }
}

}  // namespace openspeak::app
