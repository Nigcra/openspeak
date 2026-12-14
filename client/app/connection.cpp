#include "app/connection.hpp"

#include <algorithm>
#include <array>
#include <stdexcept>
#include <utility>

namespace openspeak::app {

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
            Q_EMIT c.serverChanged();
            Q_EMIT c.userLeft(user);
        });
    }
    void onUserChanged(const User& user) override {
        post([user](Connection& c) {
            const auto before = std::exchange(c.server_.users[user.sessionId], user);
            Q_EMIT c.serverChanged();
            if (before.channelId != user.channelId)
                Q_EMIT c.userMoved(user, before.channelId);
        });
    }
    void onError(const std::string& message) override {
        post([message](Connection& c) { Q_EMIT c.problem(QString::fromStdString(message)); });
    }
    void onClosed(const Closed& closed) override {
        post([closed](Connection& c) { c.onClosed(closed); });
    }

    Connection& connection;
};

Connection::Connection(Audio& audio, QObject* parent) : QObject{parent}, audio_{audio} {
    retry_.setSingleShot(true);
    connect(&retry_, &QTimer::timeout, this, &Connection::start);
}

Connection::~Connection() {
    stop();
}

void Connection::open(const ServerAddress& server, const QString& nickname,
                      const QString& password) {
    stop();
    config_.url = server.url().toStdString();
    config_.nickname = nickname.trimmed().toStdString();
    config_.password = password.toStdString();
    config_.caFile = server.encrypted && !server.caFile.isEmpty()
                         ? std::optional{server.caFile.toStdString()}
                         : std::nullopt;
    wantedChannel_.reset();
    attempts_ = 0;
    audioUse_.emplace(audio_);
    setState(State::Connecting);
    start();
}

void Connection::close() {
    if (state_ == State::Offline)
        return;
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

int Connection::volumeOf(const User& user) const {
    return volumes_.value(QString::fromStdString(user.nickname), 100);
}

void Connection::setVolumeOf(const User& user, int percent) {
    volumes_[QString::fromStdString(user.nickname)] = percent;
    audio_.engine().setUserVolume(user.sessionId, static_cast<float>(percent) / 100);
}

void Connection::start() {
    session_.reset();
    listener_ = std::make_unique<Listener>(*this);
    try {
        session_ = std::make_unique<Session>(config_, audio_.engine(), *listener_);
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
}

void Connection::setState(State state) {
    state_ = state;
    Q_EMIT stateChanged();
}

void Connection::sendState() {
    audio_.engine().setMuted(muted_);
    audio_.engine().setDeafened(deafened_);
    if (session_ && state_ == State::Online)
        session_->setState(muted_, deafened_);
    Q_EMIT stateChanged();
}

void Connection::onWelcome(const ServerState& server) {
    server_ = server;
    attempts_ = 0;
    for (const auto& [id, user] : server_.users)
        audio_.engine().setUserVolume(id, static_cast<float>(volumeOf(user)) / 100);
    setState(State::Online);
    Q_EMIT serverChanged();
    if (muted_ || deafened_)
        sendState();
    if (wantedChannel_ && server_.channels.contains(*wantedChannel_))
        session_->join(*wantedChannel_);
}

void Connection::onClosed(const Closed& closed) {
    constexpr std::array kDelaysMs{1000, 2000, 5000, 10000, 30000};
    voiceReady_ = false;
    // While reconnecting, the server may still consider the old connection alive and
    // the nickname taken. Every other refusal is final.
    const bool temporary = closed.reason != CloseReason::Untrusted &&
                           closed.reason != CloseReason::ProtocolMismatch &&
                           (closed.reason != CloseReason::Refused ||
                            closed.code == "nickname_in_use" || closed.code == "server_full");
    if (state_ != State::Connecting && temporary) {
        server_.users.clear();
        setState(State::Reconnecting);
        Q_EMIT serverChanged();
        const auto step = std::min<std::size_t>(static_cast<std::size_t>(attempts_++), kDelaysMs.size() - 1);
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
        if (closed.code == "authentication_failed")
            return config_.password.empty() ? tr("This server needs a password.")
                                            : tr("The password is wrong.");
        if (closed.code == "invalid_nickname")
            return tr("The server does not accept this nickname. Use 1 to 32 characters.");
        if (closed.code == "nickname_in_use")
            return tr("Somebody on the server already uses this nickname.");
        if (closed.code == "server_full")
            return tr("The server is full.");
        if (closed.code == "unsupported_version")
            return tr("Server and client versions do not fit together.");
        return QString::fromStdString(closed.message);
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

}  // namespace openspeak::app
