#pragma once

#include <QImage>
#include <QWidget>

#include <cstdint>
#include <optional>
#include <vector>

namespace openspeak::app {

/// Shows the screens of others: one, or several side by side.
class ScreenWindow : public QWidget {
    Q_OBJECT

public:
    struct Screen {
        std::uint32_t sharer = 0;
        QString nickname;
    };

    ScreenWindow();

    /// Which screens to show, in this order. Pictures of those already shown are kept.
    void setScreens(const std::vector<Screen>& screens, bool together);
    const std::vector<Screen>& screens() const { return screens_; }
    bool shows(std::uint32_t sharer) const;
    void setPicture(std::uint32_t sharer, const QImage& picture);
    /// Of the first screen, or of `sharer`.
    QImage picture(std::optional<std::uint32_t> sharer = std::nullopt) const;
    /// Where each screen is drawn, in the order of screens().
    std::vector<QRect> tiles() const;

Q_SIGNALS:
    /// The window was closed: none of its screens is wanted any more.
    void closedByUser();
    void stopRequested(std::uint32_t sharer);
    /// All screens in one window, or each in its own.
    void togetherRequested(bool together);

protected:
    void closeEvent(QCloseEvent* event) override;
    void contextMenuEvent(QContextMenuEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void paintEvent(QPaintEvent* event) override;

private:
    void toggleFullScreen();
    void updateTitle();
    /// The screen under a point, if any.
    std::optional<std::size_t> tileAt(const QPoint& point) const;

    std::vector<Screen> screens_;
    std::vector<QImage> pictures_;
    bool together_ = true;
    /// One screen of several shown large, after a double click on it.
    std::optional<std::uint32_t> focused_;
    bool sized_ = false;
};

}  // namespace openspeak::app
