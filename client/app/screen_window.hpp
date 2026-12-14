#pragma once

#include <QImage>
#include <QWidget>

namespace openspeak::app {

/// Shows the screen of somebody else.
class ScreenWindow : public QWidget {
    Q_OBJECT

public:
    ScreenWindow();

    /// Begins anew, without a picture.
    void open(const QString& nickname);
    void setPicture(const QImage& picture);
    const QImage& picture() const { return picture_; }

Q_SIGNALS:
    void closedByUser();

protected:
    void closeEvent(QCloseEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void paintEvent(QPaintEvent* event) override;

private:
    void toggleFullScreen();

    QImage picture_;
};

}  // namespace openspeak::app
