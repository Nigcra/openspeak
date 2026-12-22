#include "app/meeting_window.hpp"

#include <QCloseEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>

#include <algorithm>

namespace openspeak::app {
namespace {

constexpr int kGap = 8;
/// Whoever is large stays so through short breaks.
constexpr qint64 kKeepLargeMs = 1000;

QString nameIn(const std::vector<MeetingWindow::Person>& people, std::uint32_t id) {
    const auto it = std::ranges::find(people, id, &MeetingWindow::Person::sessionId);
    return it != people.end() ? it->nickname : QString{};
}

}  // namespace

MeetingWindow::MeetingWindow() {
    // The program ends with its main window, whatever else is open.
    setAttribute(Qt::WA_QuitOnClose, false);
    setWindowTitle(tr("Cameras"));
    setMinimumSize(320, 240);
    resize(960, 600);
    time_.start();
}

void MeetingWindow::setPeople(std::vector<Person> people) {
    people_ = std::move(people);
    std::erase_if(pictures_, [this](const auto& p) {
        return std::ranges::find(people_, p.first, &Person::sessionId) == people_.end();
    });
    if (pinned_ && std::ranges::find(people_, *pinned_, &Person::sessionId) == people_.end())
        pinned_.reset();
    changed();
}

void MeetingWindow::setSpeaking(const std::set<std::uint32_t>& speaking) {
    if (speaking.empty())
        return;
    ++clock_;
    for (const auto id : speaking) {
        spoke_[id] = clock_;
        spokeAt_[id] = time_.elapsed();
    }
    changed();
}

void MeetingWindow::setRoom(int room) {
    room_ = std::max(0, room);
    changed();
}

void MeetingWindow::setPicture(std::uint32_t sessionId, const QImage& picture) {
    if (std::ranges::find(shown_, sessionId) == shown_.end())
        return;
    pictures_[sessionId] = picture;
    update();
}

void MeetingWindow::setOwnPicture(const QImage& picture) {
    const bool was = !own_.isNull();
    own_ = picture;
    if (was != !own_.isNull())
        changed();
    else
        update();
}

std::vector<std::uint32_t> MeetingWindow::order() const {
    std::vector<std::uint32_t> ids;
    for (const auto& person : people_)
        ids.push_back(person.sessionId);
    // Those who spoke last first; the others in the order they came.
    std::ranges::stable_sort(ids, [this](std::uint32_t a, std::uint32_t b) {
        const auto at = [this](std::uint32_t id) {
            const auto it = spoke_.find(id);
            return it != spoke_.end() ? it->second : 0;
        };
        return at(a) > at(b);
    });
    auto first = pinned_;
    if (const auto now = large(); !first && now)
        if (const auto at = spokeAt_.find(*now); at != spokeAt_.end() && time_.elapsed() - at->second < kKeepLargeMs)
            first = now;
    if (first && std::erase(ids, *first) > 0)
        ids.insert(ids.begin(), *first);
    return ids;
}

QSize MeetingWindow::smallSize() const {
    const int height = std::clamp(this->height() / 5, 72, 180);
    return {height * 16 / 9, height};
}

QRect MeetingWindow::strip() const {
    const auto size = smallSize();
    return {0, height() - size.height() - kGap, width(), size.height()};
}

int MeetingWindow::smallRoom() const {
    const int each = smallSize().width() + kGap;
    return std::max(0, (width() - kGap) / each);
}

std::vector<std::uint32_t> MeetingWindow::shown() const { return shown_; }

std::optional<std::uint32_t> MeetingWindow::large() const {
    return shown_.empty() ? std::nullopt : std::optional{shown_.front()};
}

void MeetingWindow::changed() {
    const auto ids = order();
    // One large, and as many small as fit next to our own.
    const int smalls = std::max(0, smallRoom() - (own_.isNull() ? 0 : 1));
    const auto most = static_cast<std::size_t>(std::min(room_, 1 + smalls));
    std::vector<std::uint32_t> shown{ids.begin(), ids.begin() + static_cast<std::ptrdiff_t>(std::min(most, ids.size()))};
    // The small ones keep their place when somebody else becomes large.
    if (shown != shown_) {
        std::erase_if(pictures_, [&](const auto& p) { return std::ranges::find(shown, p.first) == shown.end(); });
        shown_ = std::move(shown);
        Q_EMIT shownChanged();
    }
    update();
}

std::vector<QRect> MeetingWindow::tiles() const {
    std::vector<QRect> result;
    const int smalls = static_cast<int>(shown_.size()) - 1 + (own_.isNull() ? 0 : 1);
    const auto below = strip();
    // Without anybody else, our own is shown large.
    if (shown_.empty())
        return own_.isNull() ? result : std::vector{QRect{kGap, kGap, width() - 2 * kGap, height() - 2 * kGap}};
    result.emplace_back(kGap, kGap, width() - 2 * kGap, (smalls > 0 ? below.top() : height()) - 2 * kGap);
    if (smalls <= 0)
        return result;
    const auto size = smallSize();
    const int width = smalls * size.width() + (smalls - 1) * kGap;
    int x = (this->width() - width) / 2;
    for (int i = 0; i < smalls; ++i, x += size.width() + kGap)
        result.emplace_back(QPoint{x, below.top()}, size);
    return result;
}

void MeetingWindow::closeEvent(QCloseEvent* event) {
    Q_EMIT closedByUser();
    QWidget::closeEvent(event);
}

void MeetingWindow::keyPressEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_F11 || (event->key() == Qt::Key_Escape && isFullScreen()))
        setWindowState(windowState() ^ Qt::WindowFullScreen);
    else if (event->key() == Qt::Key_Escape && pinned_) {
        pinned_.reset();
        changed();
    } else {
        QWidget::keyPressEvent(event);
    }
}

void MeetingWindow::mousePressEvent(QMouseEvent* event) {
    if (event->button() != Qt::LeftButton)
        return QWidget::mousePressEvent(event);
    pinnedBefore_ = pinned_;
    const auto rects = tiles();
    for (std::size_t i = 0; i < rects.size() && i < shown_.size(); ++i) {
        if (!rects[i].contains(event->position().toPoint()))
            continue;
        // The large one lets go again; a small one becomes large and stays.
        pinned_ = i == 0 && pinned_ == shown_[0] ? std::nullopt : std::optional{shown_[i]};
        changed();
        return;
    }
}

void MeetingWindow::mouseDoubleClickEvent(QMouseEvent* event) {
    const auto rects = tiles();
    if (rects.empty() || !rects.front().contains(event->position().toPoint()))
        return;
    // The click that began this was not meant to keep anybody large.
    if (pinned_ != pinnedBefore_) {
        pinned_ = pinnedBefore_;
        changed();
    }
    setWindowState(windowState() ^ Qt::WindowFullScreen);
}

void MeetingWindow::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    changed();
}

void MeetingWindow::paintEvent(QPaintEvent*) {
    QPainter painter{this};
    painter.fillRect(rect(), QColor{24, 24, 24});
    const auto rects = tiles();
    if (rects.empty()) {
        painter.setPen(Qt::white);
        painter.drawText(rect(), Qt::AlignCenter | Qt::TextWordWrap, tr("Nobody in your channel has a camera on."));
        return;
    }
    const auto draw = [&](const QRect& tile, const QImage& picture, const QString& name, bool framed) {
        painter.fillRect(tile, Qt::black);
        if (picture.isNull()) {
            painter.setPen(QColor{200, 200, 200});
            painter.drawText(tile, Qt::AlignCenter, name);
        } else {
            const auto size = picture.size().scaled(tile.size(), Qt::KeepAspectRatio);
            const QRect target{tile.topLeft() + QPoint{(tile.width() - size.width()) / 2, (tile.height() - size.height()) / 2},
                               size};
            painter.setRenderHint(QPainter::SmoothPixmapTransform, size != picture.size());
            painter.drawImage(target, picture);
            const QRect label = painter.fontMetrics().boundingRect(name).adjusted(-6, -3, 6, 3);
            const QRect placed = label.translated(target.bottomLeft() + QPoint{6, -6 - label.height()} - label.topLeft());
            painter.fillRect(placed, QColor{0, 0, 0, 160});
            painter.setPen(Qt::white);
            painter.drawText(placed, Qt::AlignCenter, name);
        }
        if (framed) {
            painter.setPen(QPen{QColor{255, 255, 255, 110}, 1});
            painter.drawRect(tile.adjusted(0, 0, -1, -1));
        }
    };
    std::size_t i = 0;
    for (; i < shown_.size() && i < rects.size(); ++i) {
        const auto picture = pictures_.find(shown_[i]);
        draw(rects[i], picture != pictures_.end() ? picture->second : QImage{}, nameIn(people_, shown_[i]), i > 0);
    }
    if (!own_.isNull() && i < rects.size())
        // As the others see it, so that turning and mirroring look the same everywhere.
        draw(rects[i], own_, tr("You"), true);
    // Those who do not fit any more.
    const auto hidden = static_cast<int>(people_.size() - shown_.size());
    if (hidden > 0) {
        const auto text = tr("%n more", nullptr, hidden);
        const QRect label = painter.fontMetrics().boundingRect(text).adjusted(-8, -4, 8, 4);
        const QRect placed = label.translated(QPoint{width() - label.width() - kGap, kGap} - label.topLeft());
        painter.fillRect(placed, QColor{0, 0, 0, 180});
        painter.setPen(Qt::white);
        painter.drawText(placed, Qt::AlignCenter, text);
    }
}

}  // namespace openspeak::app
