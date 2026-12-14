#include "app/screen_window.hpp"

#include <QCloseEvent>
#include <QKeyEvent>
#include <QPainter>
#include <QScreen>

namespace openspeak::app {

ScreenWindow::ScreenWindow() {
    // The program ends with its main window, whatever else is open.
    setAttribute(Qt::WA_QuitOnClose, false);
    setAttribute(Qt::WA_OpaquePaintEvent);
    setMinimumSize(240, 160);
    resize(960, 540);
}

void ScreenWindow::open(const QString& nickname) {
    picture_ = {};
    setWindowTitle(tr("Screen of %1 (F11: full screen)").arg(nickname));
    show();
    raise();
    activateWindow();
    update();
}

void ScreenWindow::setPicture(const QImage& picture) {
    const bool first = picture_.isNull();
    picture_ = picture;
    if (first && !isFullScreen() && !isMaximized()) {
        // As large as the picture, if there is room.
        const auto room = screen()->availableSize() * 0.85;
        auto size = picture.size() / devicePixelRatioF();
        if (size.width() > room.width() || size.height() > room.height())
            size.scale(room, Qt::KeepAspectRatio);
        resize(size);
    }
    update();
}

void ScreenWindow::closeEvent(QCloseEvent* event) {
    event->accept();
    Q_EMIT closedByUser();
}

void ScreenWindow::toggleFullScreen() {
    setWindowState(windowState() ^ Qt::WindowFullScreen);
}

void ScreenWindow::keyPressEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_F11 || (event->key() == Qt::Key_Escape && isFullScreen()))
        toggleFullScreen();
    else
        QWidget::keyPressEvent(event);
}

void ScreenWindow::mouseDoubleClickEvent(QMouseEvent*) { toggleFullScreen(); }

void ScreenWindow::paintEvent(QPaintEvent*) {
    QPainter painter{this};
    painter.fillRect(rect(), Qt::black);
    if (picture_.isNull()) {
        painter.setPen(Qt::white);
        painter.drawText(rect(), Qt::AlignCenter, tr("Waiting for the picture…"));
        return;
    }
    // In real pixels, so that text stays sharp when nothing has to be scaled.
    const auto ratio = devicePixelRatioF();
    painter.scale(1 / ratio, 1 / ratio);
    const QSize room = (QSizeF{size()} * ratio).toSize();
    auto size = picture_.size().scaled(room, Qt::KeepAspectRatio);
    if (qAbs(size.width() - picture_.width()) <= 2)
        size = picture_.size();
    const QRect target{{(room.width() - size.width()) / 2, (room.height() - size.height()) / 2}, size};
    painter.setRenderHint(QPainter::SmoothPixmapTransform, size != picture_.size());
    painter.drawImage(target, picture_);
}

}  // namespace openspeak::app
