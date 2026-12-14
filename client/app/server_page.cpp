#include "app/server_page.hpp"

#include <QEvent>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSet>
#include <QSlider>
#include <QSplitter>
#include <QTime>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QWidgetAction>

#include "app/icons.hpp"

namespace openspeak::app {
namespace {

constexpr int kIdRole = Qt::UserRole;
constexpr int kLookRole = Qt::UserRole + 1;  ///< What is currently shown, to avoid repainting.
enum ItemType { kChannel = QTreeWidgetItem::UserType, kUser };

}  // namespace

ServerPage::ServerPage(Connection& connection, Audio& audio, QWidget* parent)
    : QWidget{parent}, connection_{connection}, audio_{audio} {
    title_ = new QLabel;
    title_->setTextFormat(Qt::PlainText);
    auto font = title_->font();
    font.setPointSizeF(font.pointSizeF() * 1.4);
    title_->setFont(font);
    status_ = new QLabel;
    status_->setObjectName("status");

    tree_ = new QTreeWidget;
    tree_->setObjectName("tree");
    tree_->setHeaderHidden(true);
    tree_->setAccessibleName(tr("Channels and people"));
    tree_->setExpandsOnDoubleClick(false);
    tree_->setContextMenuPolicy(Qt::CustomContextMenu);
    tree_->setIconSize({18, 18});
    tree_->setUniformRowHeights(true);

    log_ = new QPlainTextEdit;
    log_->setReadOnly(true);
    log_->setMaximumBlockCount(1000);
    log_->setAccessibleName(tr("Events"));
    log_->setObjectName("log");

    auto* splitter = new QSplitter{Qt::Vertical};
    splitter->addWidget(tree_);
    splitter->addWidget(log_);
    splitter->setStretchFactor(0, 4);
    splitter->setStretchFactor(1, 1);
    splitter->setChildrenCollapsible(false);

    hint_ = new QLabel;
    microphone_ = new QPushButton;
    microphone_->setObjectName("microphone");
    sound_ = new QPushButton;
    sound_->setObjectName("sound");
    settings_ = new QPushButton{tr("Settings")};
    disconnect_ = new QPushButton{tr("Disconnect")};

    auto* header = new QHBoxLayout;
    header->addWidget(title_, 1);
    header->addWidget(status_);
    auto* controls = new QHBoxLayout;
    controls->addWidget(microphone_);
    controls->addWidget(sound_);
    controls->addStretch(1);
    controls->addWidget(settings_);
    controls->addWidget(disconnect_);
    auto* layout = new QVBoxLayout{this};
    layout->addLayout(header);
    layout->addWidget(splitter, 1);
    layout->addWidget(hint_);
    layout->addLayout(controls);

    connect(&connection_, &Connection::stateChanged, this, &ServerPage::updateState);
    connect(&connection_, &Connection::serverChanged, this, &ServerPage::rebuildTree);
    connect(&connection_, &Connection::problem, this, &ServerPage::log);
    connect(&connection_, &Connection::userJoined, this, [this](const User& user) {
        log(tr("%1 connected").arg(QString::fromStdString(user.nickname)));
    });
    connect(&connection_, &Connection::userLeft, this, [this](const User& user) {
        log(tr("%1 disconnected").arg(QString::fromStdString(user.nickname)));
    });
    connect(&connection_, &Connection::userMoved, this, [this](const User& user) {
        log(user.sessionId == connection_.server().ownSessionId
                ? tr("You are now in %1").arg(channelName(user.channelId))
                : tr("%1 went to %2", "a person, a channel")
                      .arg(QString::fromStdString(user.nickname), channelName(user.channelId)));
    });
    connect(microphone_, &QPushButton::clicked, this,
            [this] { connection_.setMuted(!connection_.muted() && !connection_.deafened()); });
    connect(sound_, &QPushButton::clicked, this,
            [this] { connection_.setDeafened(!connection_.deafened()); });
    connect(settings_, &QPushButton::clicked, this, &ServerPage::settingsRequested);
    connect(disconnect_, &QPushButton::clicked, &connection_, &Connection::close);
    // Covers double click and the enter key.
    connect(tree_, &QTreeWidget::itemActivated, this, &ServerPage::joinSelected);
    connect(tree_, &QTreeWidget::customContextMenuRequested, this, &ServerPage::showUserMenu);
    connect(&speakingTimer_, &QTimer::timeout, this, &ServerPage::updateSpeaking);
    speakingTimer_.setInterval(60);
    updateState();
}

void ServerPage::setTransmitHint(const QString& hint) {
    hint_->setText(hint);
}

void ServerPage::log(const QString& text) {
    // Plain text: names must not be able to add formatting.
    log_->appendPlainText(QTime::currentTime().toString(QStringLiteral("HH:mm  ")) + text);
}

void ServerPage::clear() {
    log_->clear();
}

void ServerPage::changeEvent(QEvent* event) {
    if (event->type() == QEvent::PaletteChange)
        updateState();
    QWidget::changeEvent(event);
}

void ServerPage::updateState() {
    const auto state = connection_.state();
    const bool online = state == Connection::State::Online;
    title_->setText(QString::fromStdString(connection_.server().serverName));
    status_->setText(state == Connection::State::Reconnecting ? tr("Connection lost, trying again…")
                     : online && !connection_.voiceReady()    ? tr("Connecting voice…")
                                                              : QString{});
    tree_->setEnabled(online);

    const bool muted = connection_.muted(), deafened = connection_.deafened();
    const auto normal = palette().color(QPalette::ButtonText);
    const auto update = [&](QPushButton* button, bool off, const QString& name, const QString& text,
                            const QKeySequence& shortcut) {
        button->setIcon(icon(off ? name + QStringLiteral("-off") : name, off ? warningColor() : normal));
        button->setText(text);
        button->setShortcut(shortcut);  // Changing the text removes it.
    };
    update(microphone_, muted || deafened, QStringLiteral("microphone"),
           muted || deafened ? tr("Microphone off") : tr("Microphone on"), Qt::CTRL | Qt::Key_M);
    update(sound_, deafened, QStringLiteral("headphones"), deafened ? tr("Sound off") : tr("Sound on"),
           Qt::CTRL | Qt::Key_D);
    microphone_->setToolTip(tr("Turn the microphone on or off (%1)")
                                .arg(microphone_->shortcut().toString(QKeySequence::NativeText)));
    sound_->setToolTip(tr("Turn all sound on or off (%1)")
                           .arg(sound_->shortcut().toString(QKeySequence::NativeText)));
    settings_->setIcon(icon(QStringLiteral("settings"), normal));
    disconnect_->setIcon(icon(QStringLiteral("disconnect"), normal));

    if (online)
        speakingTimer_.start();
    else
        speakingTimer_.stop();
    rebuildTree();
}

void ServerPage::rebuildTree() {
    const auto& server = connection_.server();
    const auto* self = connection_.self();
    const auto* current = tree_->currentItem();
    const int currentType = current ? current->type() : 0;
    const auto currentId = current ? current->data(0, kIdRole).toUInt() : 0;

    tree_->clear();
    userItems_.clear();
    for (const auto& [id, name] : server.channels) {
        auto* channel = new QTreeWidgetItem{tree_, kChannel};
        channel->setText(0, QString::fromStdString(name));
        channel->setData(0, kIdRole, id);
        channel->setIcon(0, icon(QStringLiteral("channel"), palette().color(QPalette::Text)));
        if (self && self->channelId == id) {
            auto font = channel->font(0);
            font.setBold(true);
            channel->setFont(0, font);
        }
        if (currentType == kChannel && currentId == id)
            tree_->setCurrentItem(channel);

        for (const auto& [userId, user] : server.users) {
            if (user.channelId != id)
                continue;
            auto* item = new QTreeWidgetItem{channel, kUser};
            item->setData(0, kIdRole, userId);
            userItems_.insert(userId, item);
            updateUserItem(item, user, false);
            if (currentType == kUser && currentId == userId)
                tree_->setCurrentItem(item);
        }
        channel->setExpanded(true);
    }
    updateSpeaking();
}

void ServerPage::updateSpeaking() {
    QSet<std::uint32_t> speaking;
    for (const auto& speaker : audio_.engine().speakers())
        speaking.insert(speaker.sessionId);
    const auto& server = connection_.server();
    if (audio_.engine().transmitting() && connection_.voiceReady())
        speaking.insert(server.ownSessionId);
    for (auto it = userItems_.cbegin(); it != userItems_.cend(); ++it)
        if (const auto user = server.users.find(it.key()); user != server.users.end())
            updateUserItem(it.value(), user->second, speaking.contains(it.key()));
}

void ServerPage::updateUserItem(QTreeWidgetItem* item, const User& user, bool speaking) {
    const auto look = user.deafened ? QStringLiteral("headphones-off")
                      : user.muted  ? QStringLiteral("microphone-off")
                      : speaking    ? QStringLiteral("speaking")
                                    : QStringLiteral("user");
    if (item->data(0, kLookRole).toString() == look)
        return;
    item->setData(0, kLookRole, look);
    const auto color = look == QStringLiteral("speaking") ? speakingColor()
                       : look == QStringLiteral("user")   ? palette().color(QPalette::PlaceholderText)
                                                          : warningColor();
    item->setIcon(0, icon(look, color));

    const auto name = QString::fromStdString(user.nickname);
    item->setText(0, user.sessionId == connection_.server().ownSessionId ? tr("%1 (you)").arg(name) : name);
    // Icons alone say nothing to a screen reader.
    item->setData(0, Qt::AccessibleDescriptionRole,
                  user.deafened ? tr("sound off") : user.muted ? tr("microphone off")
                  : speaking    ? tr("speaking")
                                : QString{});
}

void ServerPage::joinSelected(QTreeWidgetItem* item) {
    if (item && item->type() == kChannel)
        connection_.join(item->data(0, kIdRole).toUInt());
}

void ServerPage::showUserMenu(const QPoint& position) {
    const auto* item = tree_->itemAt(position);
    if (!item)
        return;
    const auto id = item->data(0, kIdRole).toUInt();
    QMenu menu;
    if (item->type() == kChannel) {
        connect(menu.addAction(tr("Join channel")), &QAction::triggered, this,
                [this, id] { connection_.join(id); });
    } else {
        const auto it = connection_.server().users.find(id);
        if (it == connection_.server().users.end() || id == connection_.server().ownSessionId)
            return;
        const User user = it->second;
        auto* panel = new QWidget;
        auto* layout = new QVBoxLayout{panel};
        auto* label = new QLabel;
        auto* slider = new QSlider{Qt::Horizontal};
        slider->setRange(0, 200);
        slider->setPageStep(10);
        slider->setMinimumWidth(220);
        slider->setAccessibleName(tr("Volume"));
        const auto show = [label](int percent) { label->setText(tr("Volume: %1 %").arg(percent)); };
        connect(slider, &QSlider::valueChanged, this, [this, user, show](int percent) {
            connection_.setVolumeOf(user, percent);
            show(percent);
        });
        slider->setValue(connection_.volumeOf(user));
        show(slider->value());
        layout->addWidget(label);
        layout->addWidget(slider);
        auto* action = new QWidgetAction{&menu};
        action->setDefaultWidget(panel);
        menu.addAction(action);
    }
    menu.exec(tree_->viewport()->mapToGlobal(position));
}

QString ServerPage::channelName(std::uint32_t id) const {
    const auto it = connection_.server().channels.find(id);
    return it == connection_.server().channels.end() ? QString{} : QString::fromStdString(it->second);
}

}  // namespace openspeak::app
