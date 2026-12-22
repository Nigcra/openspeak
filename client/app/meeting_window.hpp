#pragma once

#include <QElapsedTimer>
#include <QImage>
#include <QWidget>

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <vector>

namespace openspeak::app {

/// The webcams of a channel, like in a meeting: whoever speaks large, as many others as fit
/// small below, the rest not received at all. A click on a small one keeps it large.
class MeetingWindow : public QWidget {
    Q_OBJECT

public:
    struct Person {
        std::uint32_t sessionId = 0;
        QString nickname;
    };

    MeetingWindow();

    /// Those in the channel whose webcam is on, without ourselves.
    void setPeople(std::vector<Person> people);
    /// Who speaks right now. The one who spoke last is shown large.
    void setSpeaking(const std::set<std::uint32_t>& speaking);
    /// How many webcams may be received at most.
    void setRoom(int room);
    void setPicture(std::uint32_t sessionId, const QImage& picture);
    /// Our own camera, shown small; a null picture while it is off.
    void setOwnPicture(const QImage& picture);

    QImage picture(std::uint32_t sessionId) const {
        const auto it = pictures_.find(sessionId);
        return it != pictures_.end() ? it->second : QImage{};
    }
    /// The webcams on show, large first: those to receive.
    std::vector<std::uint32_t> shown() const;
    std::optional<std::uint32_t> large() const;
    /// Kept large after a click, until clicked again.
    std::optional<std::uint32_t> pinned() const { return pinned_; }
    /// Where each of shown() is drawn, and our own after them if it is on.
    std::vector<QRect> tiles() const;
    /// How many small ones fit below the large one now.
    int smallRoom() const;

Q_SIGNALS:
    /// shown() is different.
    void shownChanged();
    void closedByUser();

protected:
    void closeEvent(QCloseEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    /// Everybody, the most recent speaker first.
    std::vector<std::uint32_t> order() const;
    void changed();
    QRect strip() const;
    QSize smallSize() const;

    std::vector<Person> people_;
    std::map<std::uint32_t, QImage> pictures_;
    QImage own_;
    /// When each one spoke last; larger is later.
    std::map<std::uint32_t, std::uint64_t> spoke_;
    std::uint64_t clock_ = 0;
    std::map<std::uint32_t, qint64> spokeAt_;  ///< The same in milliseconds of time_.
    QElapsedTimer time_;
    std::optional<std::uint32_t> pinned_;
    std::optional<std::uint32_t> pinnedBefore_;  ///< The last click.
    int room_ = 6;
    std::vector<std::uint32_t> shown_;
};

}  // namespace openspeak::app
