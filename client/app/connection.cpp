#include "app/connection.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>

#include <algorithm>
#include <array>
#include <stdexcept>
#include <string>
#include <utility>

#include "core/log.hpp"

namespace openspeak::app {

namespace {

const char* nameOf(CloseReason reason) {
    switch (reason) {
    case CloseReason::Refused:
        return "refused";
    case CloseReason::Unreachable:
        return "unreachable";
    case CloseReason::Untrusted:
        return "untrusted";
    case CloseReason::ProtocolMismatch:
        return "protocol mismatch";
    case CloseReason::VoiceFailed:
        return "voice failed";
    case CloseReason::ServerClosed:
        return "closed by the server";
    }
    return "?";
}

}  // namespace

/// Carries events from the network threads to the user interface. Events of a
/// session that has been replaced in the meantime are dropped there.
struct Connection::Listener : SessionListener {
    explicit Listener(Connection& c) : connection{c} {}

    template <typename Handler>
    void post(Handler handler) {
        QMetaObject::invokeMethod(
            &connection,
            [this, &c = connection, handler = std::move(handler)] {
                if (c.listener_.get() == this)
                    handler(c);
            },
            Qt::QueuedConnection);
    }

    void onWelcome(const ServerState& server) override {
        post([server](Connection& c) { c.onWelcome(server); });
    }
    void onVoiceConnected() override {
        post([](Connection& c) {
            log::info("voice connected");
            c.voiceReady_ = true;
            Q_EMIT c.stateChanged();
        });
    }
    void onUserJoined(const User& user) override {
        post([user](Connection& c) {
            c.server_.users[user.sessionId] = user;
            c.audio_.engine().setUserVolume(user.sessionId,
                                            static_cast<float>(c.volumeOf(user)) / 100);
            Q_EMIT c.serverChanged();
            Q_EMIT c.userJoined(user);
        });
    }
    void onUserLeft(const User& user) override {
        post([user](Connection& c) {
            c.server_.users.erase(user.sessionId);
            c.checkWhisper();
            c.checkWatching();
            Q_EMIT c.serverChanged();
            Q_EMIT c.userLeft(user);
        });
    }
    void onUserChanged(const User& user) override {
        post([user](Connection& c) {
            const auto before = std::exchange(c.server_.users[user.sessionId], user);
            const bool self = user.sessionId == c.server_.ownSessionId;
            if (self && user.sharing && !before.sharing && c.wantsToShare_) {
                c.shareRequested_ = false;
                c.screen_.share(c.quality_);
            }
            // While another start is on its way, this is only the end of the previous one.
            if (self && !user.sharing && before.sharing && !c.shareRequested_)
                c.endSharing();
            c.checkWatching();
            Q_EMIT c.serverChanged();
            if (user.sharing && !before.sharing && c.mayWatch(user))
                Q_EMIT c.screenShared(user);
            if (before.channelId == user.channelId)
                return;
            if (self)
                c.wantedChannel_ = user.channelId;
            Q_EMIT c.userMoved(user, before.channelId);
        });
    }
    void onServerChanged(const ServerState& server) override {
        post([server](Connection& c) {
            c.server_ = server;
            c.checkWhisper();
            c.checkWatching();
            Q_EMIT c.serverChanged();
            Q_EMIT c.stateChanged();
        });
    }
    void onMessage(const TextMessage& message) override {
        post([message](Connection& c) { Q_EMIT c.messageReceived(message); });
    }
    void onFileOffered(const FileOffer& offer) override {
        post([offer](Connection& c) { c.onFileOffered(offer); });
    }
    void onFileCancelled(std::uint32_t offerId) override {
        post([offerId](Connection& c) {
            // Kept for an acceptance that is on its way.
            if (!c.accepted_.contains(offerId))
                c.offers_.erase(offerId);
            Q_EMIT c.fileCancelled(offerId);
        });
    }
    void onFilePeer(const FilePeer& peer) override {
        post([peer](Connection& c) { c.onFilePeer(peer); });
    }
    void onFileSignal(std::uint32_t offerId, std::uint32_t from, const std::string& signal) override {
        post([offerId, from, signal](Connection& c) { c.onFileSignal(offerId, from, signal); });
    }
    void onWatchersChanged(const std::set<std::uint32_t>& watchers) override {
        post([watchers](Connection& c) {
            c.watchers_ = watchers;
            Q_EMIT c.sharingChanged();
        });
    }
    void onError(const std::string& code, const std::string& message) override {
        post([code, message](Connection& c) {
            log::warning("the server answered " + code + ": " + message);
            if (c.shareRequested_ && (code == "permission_denied" || code == "unavailable"))
                c.endSharing();
            Q_EMIT c.problem(c.describe(code, message));
        });
    }
    void onClosed(const Closed& closed) override {
        post([closed](Connection& c) { c.onClosed(closed); });
    }

    Connection& connection;
};

Connection::Connection(Audio& audio, QObject* parent) : QObject{parent}, audio_{audio} {
    retry_.setSingleShot(true);
    connect(&retry_, &QTimer::timeout, this, &Connection::start);
    screen_.setViewer([this](std::uint32_t sharer, const VideoFrame& frame) { onPicture(sharer, frame); });
}

Connection::~Connection() {
    screen_.setViewer({});
    stop();
}

void Connection::open(const ServerAddress& server, const QString& nickname,
                      const QString& password, bool account) {
    stop();
    config_.url = server.url().toStdString();
    config_.nickname = nickname.trimmed().toStdString();
    config_.password = password.toStdString();
    config_.account = account;
    config_.caFile = server.encrypted && !server.caFile.isEmpty()
                         ? std::optional{server.caFile.toStdString()}
                         : std::nullopt;
    wantedChannel_.reset();
    attempts_ = 0;
    audioUse_.emplace(audio_);
    log::info("connecting to " + config_.url + (account ? " with an account" : " as a guest") +
              (config_.caFile ? ", trusting a certificate file" : ""));
    setState(State::Connecting);
    start();
}

void Connection::close() {
    if (state_ == State::Offline)
        return;
    log::info("disconnected by the user");
    stop();
    setState(State::Offline);
    Q_EMIT closed({});
}

const User* Connection::self() const {
    const auto it = server_.users.find(server_.ownSessionId);
    return it == server_.users.end() ? nullptr : &it->second;
}

void Connection::join(std::uint32_t channelId) {
    wantedChannel_ = channelId;
    if (session_)
        session_->join(channelId);
}

void Connection::setWhisperToUser(std::uint32_t sessionId, bool chosen) {
    if (chosen)
        whisperUsers_.insert(sessionId);
    else
        whisperUsers_.erase(sessionId);
    sendWhisper();
}

void Connection::setWhisperToChannel(std::uint32_t channelId, bool chosen) {
    if (chosen)
        whisperChannels_.insert(channelId);
    else
        whisperChannels_.erase(channelId);
    sendWhisper();
}

void Connection::clearWhisper() {
    whisperUsers_.clear();
    whisperChannels_.clear();
    sendWhisper();
}

void Connection::sendWhisper() {
    if (session_)
        session_->setWhisper(whisperUsers_, whisperChannels_);
    Q_EMIT whisperChanged();
}

void Connection::checkWhisper() {
    const auto gone =
        std::erase_if(whisperUsers_, [this](std::uint32_t id) {
            return !server_.users.contains(id) || !can(permission::kWhisper);
        }) +
        std::erase_if(whisperChannels_, [this](std::uint32_t id) {
            return !server_.channels.contains(id) || !can(permission::kWhisper, id);
        });
    if (gone > 0)
        sendWhisper();
}

bool Connection::mayShare() const {
    const auto* user = self();
    return voiceReady_ && screensSupported() && user && can(permission::kShareScreen, user->channelId);
}

void Connection::startSharing(const ScreenEngine::Quality& quality) {
    if (!session_ || !mayShare())
        return;
    quality_ = quality;
    wantsToShare_ = shareRequested_ = true;
    session_->setSharing(true);
    Q_EMIT sharingChanged();
}

void Connection::stopSharing() {
    if (session_ && wantsToShare_)
        session_->setSharing(false);
    endSharing();
}

void Connection::endSharing() {
    screen_.stopSharing();
    shareRequested_ = false;
    watchers_.clear();
    if (std::exchange(wantsToShare_, false))
        Q_EMIT sharingChanged();
}

bool Connection::mayWatch(const User& user) const {
    const auto* own = self();
    return user.sharing && voiceReady_ && own && own->sessionId != user.sessionId &&
           own->channelId == user.channelId;
}

void Connection::watch(std::optional<std::uint32_t> sessionId) {
    if (sessionId == watching_)
        return;
    if (session_)
        session_->watch(sessionId);
    watching_ = sessionId;
    Q_EMIT watchingChanged();
}

/// Notices what the server has already ended.
void Connection::checkWatching() {
    if (!watching_)
        return;
    const auto user = server_.users.find(*watching_);
    if (user != server_.users.end() && mayWatch(user->second))
        return;
    watching_.reset();
    Q_EMIT watchingChanged();
}

void Connection::endScreens() {
    endSharing();
    if (std::exchange(watching_, std::nullopt))
        Q_EMIT watchingChanged();
}

/// Called on another thread. Pictures that the user interface has no time for are skipped.
void Connection::onPicture(std::uint32_t sharer, const VideoFrame& frame) {
    QImage image{frame.width, frame.height, QImage::Format_RGB32};
    if (image.isNull())
        return;
    toBgra(frame, image.bits(), static_cast<std::size_t>(image.bytesPerLine()));
    const std::lock_guard lock{pictureMutex_};
    const bool underway = picture_.has_value();
    picture_ = {sharer, std::move(image)};
    if (underway)
        return;
    QMetaObject::invokeMethod(
        this,
        [this] {
            std::optional<Picture> picture;
            {
                const std::lock_guard taking{pictureMutex_};
                picture = std::exchange(picture_, std::nullopt);
            }
            if (picture && picture->sharer == watching_)
                Q_EMIT pictureArrived(picture->image);
        },
        Qt::QueuedConnection);
}

void Connection::writeToChannel(const QString& text) {
    if (const auto* user = self(); user && session_)
        session_->writeToChannel(user->channelId, text.toStdString());
}

void Connection::writeTo(std::uint32_t sessionId, const QString& text) {
    if (session_)
        session_->writeToUser(sessionId, text.toStdString());
}

bool Connection::maySendFiles(std::optional<std::uint32_t> channel) const {
    return filesSupported() && (channel ? can(permission::kSendFiles, *channel) : can(permission::kSendFiles));
}

bool Connection::offerFile(const QString& path, std::optional<std::uint32_t> to) {
    const QFileInfo info{path};
    const auto* me = self();
    if (!session_ || !me || !info.isFile() || !info.isReadable() || info.size() <= 0)
        return false;
    const auto token = ++lastToken_;
    const OwnFile file{info.absoluteFilePath(), info.fileName(), static_cast<std::uint64_t>(info.size())};
    pendingOffers_[token] = file;
    session_->offerFile(to ? std::nullopt : std::optional{me->channelId}, to, file.name.toStdString(),
                        file.size, token);
    return true;
}

const FileOffer* Connection::offer(std::uint32_t offerId) const {
    const auto it = offers_.find(offerId);
    return it == offers_.end() ? nullptr : &it->second;
}

void Connection::acceptFile(std::uint32_t offerId, const QString& path) {
    if (!session_ || !offers_.contains(offerId))
        return;
    accepted_[offerId] = path;
    session_->acceptFile(offerId);
}

void Connection::onFileOffered(const FileOffer& offer) {
    if (offer.from == server_.ownSessionId) {
        if (!offer.token)
            return;
        const auto pending = pendingOffers_.find(*offer.token);
        if (pending == pendingOffers_.end())
            return;
        ownOffers_[offer.offerId] = pending->second;
        pendingOffers_.erase(pending);
    } else {
        offers_[offer.offerId] = offer;
    }
    Q_EMIT fileOffered(offer);
}

void Connection::onFilePeer(const FilePeer& peer) {
    Transfer transfer;
    transfer.id = ++lastTransfer_;
    transfer.offerId = peer.offerId;
    transfer.peer = peer.sessionId;
    transfer.sending = peer.sending;
    const auto user = server_.users.find(peer.sessionId);
    transfer.peerName = user != server_.users.end() ? QString::fromStdString(user->second.nickname) : QString{};
    if (peer.sending) {
        const auto own = ownOffers_.find(peer.offerId);
        if (own == ownOffers_.end())
            return;
        transfer.name = own->second.name;
        transfer.path = own->second.path;
        transfer.size = own->second.size;
    } else {
        const auto path = accepted_.find(peer.offerId);
        const auto offer = offers_.find(peer.offerId);
        if (path == accepted_.end() || offer == offers_.end())
            return;
        transfer.name = QString::fromStdString(offer->second.name);
        transfer.path = path->second;
        transfer.size = offer->second.size;
        accepted_.erase(path);
    }
    const auto id = transfer.id;
    // Events come from network threads. Once the transfer is destroyed, none come any more,
    // and those still queued find nothing.
    const auto later = [this, id](auto handler) {
        return [this, id, handler](auto... args) {
            QMetaObject::invokeMethod(
                this,
                [this, id, handler, args...] {
                    if (auto* t = this->transfer(id); t && running_.contains(id))
                        handler(*t, args...);
                },
                Qt::QueuedConnection);
        };
    };
    FileTransfer::Events events;
    events.signal = later([this](Transfer& t, const std::string& signal) {
        if (session_)
            session_->sendFileSignal(t.offerId, t.peer, signal);
    });
    events.connected = later([this](Transfer& t, bool relayed) {
        log::info("file transfer " + std::to_string(t.id) + (relayed ? " goes through the relay" : " is direct"));
        t.status = Transfer::Status::Running;
        t.relayed = relayed;
        Q_EMIT transfersChanged();
    });
    events.progress = later([this](Transfer& t, std::uint64_t bytes) {
        t.bytes = bytes;
        Q_EMIT transfersChanged();
    });
    events.finished = later([this](Transfer& t, const std::string& error) { onTransferEnded(t.id, error); });

    transfers_.push_back(transfer);
    const auto file = peer.sending ? transfer.path : transfer.path + QStringLiteral(".part");
    try {
        running_[id] = std::make_unique<FileTransfer>(
            peer.sending ? FileTransfer::Direction::Send : FileTransfer::Direction::Receive,
            std::filesystem::path{file.toStdWString()}, transfer.size, peer.ice, std::move(events), relayOnly_);
        log::info("file transfer " + std::to_string(id) + (peer.sending ? " sends " : " receives ") +
                  std::to_string(transfer.size) + " bytes");
    } catch (const std::exception& e) {
        log::error("file transfer " + std::to_string(id) + " could not start: " + e.what());
        transfers_.back().status = Transfer::Status::Failed;
        transfers_.back().error = QString::fromUtf8(e.what());
    }
    Q_EMIT transfersChanged();
}

void Connection::onFileSignal(std::uint32_t offerId, std::uint32_t from, const std::string& signal) {
    for (auto it = transfers_.rbegin(); it != transfers_.rend(); ++it)
        if (it->offerId == offerId && it->peer == from) {
            if (const auto running = running_.find(it->id); running != running_.end())
                running->second->signal(signal);
            return;
        }
}

Transfer* Connection::transfer(std::uint64_t id) {
    const auto it = std::find_if(transfers_.begin(), transfers_.end(), [id](const Transfer& t) { return t.id == id; });
    return it == transfers_.end() ? nullptr : &*it;
}

void Connection::onTransferEnded(std::uint64_t id, const std::string& error) {
    auto* t = transfer(id);
    if (!t)
        return;
    const auto part = t->path + QStringLiteral(".part");
    if (!t->sending && error.empty()) {
        // The person agreed to replace an existing file when choosing the name.
        QFile::remove(t->path);
        if (!QFile::rename(part, t->path)) {
            t->status = Transfer::Status::Failed;
            t->error = QStringLiteral("the file cannot be saved there");
        }
    } else if (!t->sending) {
        QFile::remove(part);
    }
    if (error.empty())
        log::info("file transfer " + std::to_string(id) + " is done");
    else
        log::warning("file transfer " + std::to_string(id) + " failed: " + error);
    if (t->status != Transfer::Status::Failed) {
        t->status = error.empty() ? Transfer::Status::Done : Transfer::Status::Failed;
        t->error = QString::fromStdString(error);
        if (error.empty())
            t->bytes = t->size;
    }
    // The receiver's answer still has to reach the sender.
    if (auto node = running_.extract(id))
        QTimer::singleShot(5000, this, [transfer = std::shared_ptr<FileTransfer>(std::move(node.mapped()))] {});
    Q_EMIT transfersChanged();
}

void Connection::cancelTransfer(std::uint64_t id) {
    auto* t = transfer(id);
    if (!t || !running_.erase(id))
        return;
    log::info("file transfer " + std::to_string(id) + " cancelled");
    t->status = Transfer::Status::Cancelled;
    if (!t->sending)
        QFile::remove(t->path + QStringLiteral(".part"));
    Q_EMIT transfersChanged();
}

void Connection::clearTransfers() {
    std::erase_if(transfers_, [this](const Transfer& t) { return !running_.contains(t.id); });
    Q_EMIT transfersChanged();
}

void Connection::endTransfers() {
    for (const auto& [id, running] : running_)
        if (auto* t = transfer(id)) {
            t->status = Transfer::Status::Failed;
            t->error = QStringLiteral("the connection to the server ended");
            if (!t->sending)
                QFile::remove(t->path + QStringLiteral(".part"));
        }
    running_.clear();
    pendingOffers_.clear();
    ownOffers_.clear();
    offers_.clear();
    accepted_.clear();
    Q_EMIT transfersChanged();
}

void Connection::createChannel(const QString& name, bool temporary,
                               std::optional<std::uint32_t> parent) {
    if (session_)
        session_->createChannel(name.trimmed().toStdString(), temporary, parent);
}

void Connection::deleteChannel(std::uint32_t channelId) {
    if (session_)
        session_->deleteChannel(channelId);
}

void Connection::move(const User& user, std::uint32_t channelId) {
    if (session_)
        session_->moveUser(user.sessionId, channelId);
}

void Connection::kick(const User& user, const QString& reason) {
    if (session_)
        session_->kick(user.sessionId, reason.toStdString());
}

void Connection::ban(const User& user, const QString& reason, std::optional<std::uint32_t> minutes) {
    if (session_)
        session_->ban(user.sessionId, reason.toStdString(), minutes);
}

void Connection::setMuted(bool muted) {
    muted_ = muted;
    // Whoever turns the microphone on wants to take part in the conversation.
    deafened_ = deafened_ && muted;
    sendState();
}

void Connection::setDeafened(bool deafened) {
    deafened_ = deafened;
    sendState();
}

void Connection::setAway(bool away) {
    away_ = away;
    sendState();
}

int Connection::volumeOf(const User& user) const {
    return volumes_.value(QString::fromStdString(user.nickname), 100);
}

void Connection::setVolumeOf(const User& user, int percent) {
    volumes_[QString::fromStdString(user.nickname)] = percent;
    audio_.engine().setUserVolume(user.sessionId, static_cast<float>(percent) / 100);
}

void Connection::start() {
    session_.reset();
    clearWhisper();  // Ids only mean something within one connection.
    // So do offers. Transfers that are connected already go on without the server.
    pendingOffers_.clear();
    ownOffers_.clear();
    offers_.clear();
    accepted_.clear();
    listener_ = std::make_unique<Listener>(*this);
    try {
        session_ = std::make_unique<Session>(config_, audio_.engine(), *listener_, &screen_);
    } catch (const std::exception& e) {
        onClosed({CloseReason::Unreachable, {}, e.what()});
    }
}

void Connection::stop() {
    retry_.stop();
    session_.reset();
    listener_.reset();
    audioUse_.reset();
    voiceReady_ = false;
    server_ = {};
    clearWhisper();
    endScreens();
    endTransfers();
}

void Connection::setState(State state) {
    state_ = state;
    Q_EMIT stateChanged();
}

void Connection::sendState() {
    audio_.engine().setMuted(muted_);
    audio_.engine().setDeafened(deafened_);
    if (session_ && state_ == State::Online)
        session_->setState(muted_, deafened_, away_);
    Q_EMIT stateChanged();
}

void Connection::onWelcome(const ServerState& server) {
    server_ = server;
    log::info("welcome from \"" + server.serverName + "\": " + std::to_string(server.users.size()) +
              " user(s), " + std::to_string(server.channels.size()) + " channel(s)");
    attempts_ = 0;
    for (const auto& [id, user] : server_.users)
        audio_.engine().setUserVolume(id, static_cast<float>(volumeOf(user)) / 100);
    setState(State::Online);
    Q_EMIT serverChanged();
    if (muted_ || deafened_ || away_)
        sendState();
    if (wantedChannel_ && server_.channels.contains(*wantedChannel_))
        session_->join(*wantedChannel_);
}

void Connection::onClosed(const Closed& closed) {
    constexpr std::array kDelaysMs{1000, 2000, 5000, 10000, 30000};
    voiceReady_ = false;
    // While reconnecting, the server may still consider the old connection alive and the
    // nickname taken, or not be fully up yet. Every other refusal is final.
    const bool temporary = closed.reason != CloseReason::Untrusted &&
                           closed.reason != CloseReason::ProtocolMismatch &&
                           (closed.reason != CloseReason::Refused ||
                            closed.code == "nickname_in_use" || closed.code == "server_full" ||
                            closed.code == "too_many_attempts" || closed.code == "unavailable");
    log::warning(std::string{"connection ended: "} + nameOf(closed.reason) +
                 (closed.code.empty() ? "" : " (" + closed.code + ")") +
                 (closed.message.empty() ? "" : ": " + closed.message));
    if (state_ != State::Connecting && temporary) {
        const auto step = std::min<std::size_t>(static_cast<std::size_t>(attempts_++), kDelaysMs.size() - 1);
        log::info("trying again in " + std::to_string(kDelaysMs[step]) + " ms");
        server_.users.clear();
        clearWhisper();
        endScreens();
        setState(State::Reconnecting);
        Q_EMIT serverChanged();
        retry_.start(kDelaysMs[step]);
        return;
    }
    const auto reason = explain(closed);
    stop();
    setState(State::Offline);
    Q_EMIT this->closed(reason);
}

QString Connection::explain(const Closed& closed) const {
    switch (closed.reason) {
    case CloseReason::Refused:
        return describe(closed.code, closed.message);
    case CloseReason::Unreachable:
        return tr("The server cannot be reached. Check the address, and whether the server is "
                  "running.");
    case CloseReason::Untrusted:
        return tr("No secure connection is possible: the server does not use encryption, or its "
                  "certificate is not trusted. Choose its certificate file if it is self-signed.");
    case CloseReason::ProtocolMismatch:
        return tr("Server and client versions do not fit together.");
    case CloseReason::VoiceFailed:
        return tr("The server answers, but voice does not get through. Its UDP port may be "
                  "blocked by a firewall.");
    case CloseReason::ServerClosed:
        return tr("The server closed the connection.");
    }
    return {};
}

QString Connection::describe(const std::string& code, const std::string& message) const {
    const auto reason = QString::fromStdString(message);
    if (code == "authentication_failed")
        return config_.account            ? tr("There is no such account, or the password is wrong.")
               : config_.password.empty() ? tr("This server needs a password.")
                                          : tr("The password is wrong.");
    if (code == "account_required")
        return tr("This name belongs to an account. If it is yours, log in with your account.");
    if (code == "too_many_attempts")
        return tr("Too many failed attempts. Wait a minute.");
    if (code == "too_many_messages")
        return tr("You are writing too quickly. Your last message was not sent.");
    if (code == "invalid_nickname")
        return tr("The server does not accept this nickname. Use 1 to 32 characters.");
    if (code == "nickname_in_use")
        return tr("Somebody on the server already uses this nickname.");
    if (code == "server_full")
        return tr("The server is full.");
    if (code == "unsupported_version")
        return tr("Server and client versions do not fit together.");
    if (code == "kicked")
        return reason.isEmpty() ? tr("You were removed from the server.")
                                : tr("You were removed from the server: %1").arg(reason);
    if (code == "banned")
        return reason.isEmpty() ? tr("You are banned from this server.")
                                : tr("You are banned from this server: %1").arg(reason);
    if (code == "permission_denied")
        return tr("You are not allowed to do this.");
    if (code == "not_found" || code == "unknown_channel")
        return tr("This does not exist any more.");
    if (code == "unavailable")
        return config_.account ? tr("Accounts are not available on this server right now.")
                               : tr("The server cannot do this right now.");
    return reason;
}

}  // namespace openspeak::app
