#include "app/screen_window.hpp"

#include <QCloseEvent>
#include <QContextMenuEvent>
#include <QKeyEvent>
#include <QMenu>
#include <QPainter>
#include <QScreen>

#include <algorithm>
#include <cmath>

namespace openspeak::app {

ScreenWindow::ScreenWindow() {
    // The program ends with its main window, whatever else is open.
    setAttribute(Qt::WA_QuitOnClose, false);
    setAttribute(Qt::WA_OpaquePaintEvent);
    setMinimumSize(240, 160);
    resize(960, 540);
}

void ScreenWindow::setScreens(const std::vector<Screen>& screens, bool together) {
    std::vector<QImage> pictures;
    for (const auto& screen : screens) {
        const auto before = std::ranges::find(screens_, screen.sharer, &Screen::sharer);
        pictures.push_back(before == screens_.end() ? QImage{} : pictures_[before - screens_.begin()]);
    }
    const bool wasEmpty = screens_.empty();
    screens_ = screens;
    pictures_ = std::move(pictures);
    together_ = together;
    if (focused_ && !shows(*focused_))
        focused_.reset();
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
    update();
}

bool ScreenWindow::shows(std::uint32_t sharer) const {
    return std::ranges::find(screens_, sharer, &Screen::sharer) != screens_.end();
}

void ScreenWindow::setPicture(std::uint32_t sharer, const QImage& picture) {
    const auto it = std::ranges::find(screens_, sharer, &Screen::sharer);
    if (it == screens_.end())
        return;
    pictures_[it - screens_.begin()] = picture;
    if (!sized_ && screens_.size() == 1 && !isFullScreen() && !isMaximized()) {
        sized_ = true;
        // As large as the picture, if there is room.
        const auto room = screen()->availableSize() * 0.85;
        auto size = picture.size() / devicePixelRatioF();
        if (size.width() > room.width() || size.height() > room.height())
            size.scale(room, Qt::KeepAspectRatio);
        resize(size);
    }
    update();
}

QImage ScreenWindow::picture(std::optional<std::uint32_t> sharer) const {
    if (screens_.empty())
        return {};
    if (!sharer)
        return pictures_.front();
    const auto it = std::ranges::find(screens_, *sharer, &Screen::sharer);
    return it == screens_.end() ? QImage{} : pictures_[it - screens_.begin()];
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
    if (focused_) {
        for (std::size_t i = 0; i < screens_.size(); ++i)
            if (screens_[i].sharer == *focused_)
                result[i] = rect();
        return result;
    }
    // The grid that leaves the pictures largest, as most screens are wider than high.
    const int count = static_cast<int>(screens_.size());
    int best = 1;
    double bestArea = 0;
    for (int columns = 1; columns <= count; ++columns) {
        const int rows = (count + columns - 1) / columns;
        const double w = static_cast<double>(width()) / columns, h = static_cast<double>(height()) / rows;
        const double area = std::min(w, h * 16 / 9) * std::min(h, w * 9 / 16);
        if (area > bestArea + 1) {
            best = columns;
            bestArea = area;
        }
    }
    const int rows = (count + best - 1) / best;
    for (int i = 0; i < count; ++i) {
        const int x = i % best, y = i / best;
        result[static_cast<std::size_t>(i)] = QRect{QPoint{width() * x / best, height() * y / rows},
                                                     QPoint{width() * (x + 1) / best - 1, height() * (y + 1) / rows - 1}};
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
        if (screens_.size() > 1)
            connect(menu.addAction(focused_ ? tr("Show all again") : tr("Show only this one")), &QAction::triggered,
                    this, [this, sharer] {
                        focused_ = focused_ ? std::nullopt : std::optional{sharer};
                        update();
                    });
    }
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
    else if (event->key() == Qt::Key_Escape && focused_) {
        focused_.reset();
        update();
    } else
        QWidget::keyPressEvent(event);
}

void ScreenWindow::mouseDoubleClickEvent(QMouseEvent* event) {
    // With several, the first double click shows one large, the next all of them again.
    if (screens_.size() > 1) {
        const auto tile = tileAt(event->position().toPoint());
        focused_ = focused_ || !tile ? std::nullopt : std::optional{screens_[*tile].sharer};
        update();
        return;
    }
    toggleFullScreen();
}

void ScreenWindow::paintEvent(QPaintEvent*) {
    QPainter painter{this};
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
        if (picture.isNull()) {
            painter.setPen(Qt::white);
            painter.drawText(tile, Qt::AlignCenter, tr("Waiting for the picture…"));
        } else {
            // In real pixels, so that text stays sharp when nothing has to be scaled.
            painter.scale(1 / ratio, 1 / ratio);
            const QRect room{(QPointF{tile.topLeft()} * ratio).toPoint(), (QSizeF{tile.size()} * ratio).toSize()};
            auto size = picture.size().scaled(room.size(), Qt::KeepAspectRatio);
            if (qAbs(size.width() - picture.width()) <= 2)
                size = picture.size();
            const QRect target{room.topLeft() + QPoint{(room.width() - size.width()) / 2,
                                                       (room.height() - size.height()) / 2},
                               size};
            painter.setRenderHint(QPainter::SmoothPixmapTransform, size != picture.size());
            painter.drawImage(target, picture);
        }
        painter.restore();
        // Whose it is, when there are several.
        if (screens_.size() > 1 && !focused_) {
            const auto name = screens_[i].nickname;
            const QRect label = painter.fontMetrics().boundingRect(name).adjusted(-6, -3, 6, 3);
            const QRect placed = label.translated(tile.topLeft() - label.topLeft() + QPoint{8, 8});
            painter.fillRect(placed, QColor{0, 0, 0, 160});
            painter.setPen(Qt::white);
            painter.drawText(placed, Qt::AlignCenter, name);
        }
    }
}

}  // namespace openspeak::app
