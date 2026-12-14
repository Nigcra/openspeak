#include "core/session.hpp"

#include <atomic>
#include <chrono>
#include <mutex>
#include <nlohmann/json.hpp>
#include <rtc/rtc.hpp>
#include <set>
#include <stdexcept>
#include <utility>
#include <vector>

#include "core/audio_engine.hpp"
#include "core/rtp.hpp"

namespace openspeak {
namespace {

using nlohmann::json;

constexpr int kProtocolVersion = 1;

User parseUser(const json& j) {
    User user;
    user.sessionId = j.at("session_id");
    user.nickname = j.at("nickname");
    if (const auto account = j.find("account_id"); account != j.end() && !account->is_null())
        user.accountId = account->get<std::uint32_t>();
    user.channelId = j.at("channel_id");
    user.muted = j.at("muted");
    user.deafened = j.at("deafened");
    return user;
}

Channel parseChannel(const json& j) {
    Channel channel{j.at("name"), j.value("temporary", false), std::nullopt};
    if (const auto parent = j.find("parent_id"); parent != j.end() && !parent->is_null())
        channel.parentId = parent->get<std::uint32_t>();
    return channel;
}

/// Errors that end a connection which had been accepted.
bool isFinal(const std::string& code) { return code == "kicked" || code == "banned"; }

}  // namespace

std::vector<std::uint32_t> ServerState::channelsIn(std::optional<std::uint32_t> parent) const {
    // Whoever does not reach the top, because something is missing or in a loop, is there.
    const auto parentOf = [this](const Channel& channel) -> std::optional<std::uint32_t> {
        const auto* current = &channel;
        for (std::size_t steps = 0; steps <= channels.size(); ++steps) {
            if (!current->parentId)
                return channel.parentId;
            const auto it = channels.find(*current->parentId);
            if (it == channels.end())
                return current == &channel ? std::nullopt : channel.parentId;
            current = &it->second;
        }
        return std::nullopt;
    };
    std::vector<std::uint32_t> found;
    for (const auto& [id, channel] : channels)
        if (parentOf(channel) == parent)
            found.push_back(id);
    return found;
}

struct Session::Impl : std::enable_shared_from_this<Impl> {
    Impl(Config c, AudioEngine& e, SessionListener& l)
        : config{std::move(c)}, engine{e}, listener{&l} {}

    void start() {
        rtc::WebSocket::Configuration wsConfig;
        wsConfig.caCertificatePemFile = config.caFile;
        wsConfig.connectionTimeout = std::chrono::seconds{10};
        wsConfig.pingInterval = std::chrono::seconds{15};
        wsConfig.maxOutstandingPings = 2;
        ws = std::make_shared<rtc::WebSocket>(wsConfig);

        // Callbacks hold weak references, or the object would keep itself alive.
        const auto weak = weak_from_this();
        ws->onOpen([weak] {
            if (const auto self = weak.lock())
                self->hello();
        });
        ws->onMessage([](const rtc::binary&) {},
                      [weak](const std::string& text) {
                          if (const auto self = weak.lock())
                              self->onText(text);
                      });
        ws->onError([weak](const std::string& error) {
            if (const auto self = weak.lock())
                self->finish(error.find("TLS") != std::string::npos ? CloseReason::Untrusted
                                                                    : CloseReason::Unreachable,
                             error);
        });
        ws->onClosed([weak] {
            if (const auto self = weak.lock())
                self->finish(CloseReason::ServerClosed, "the server closed the connection");
        });
        ws->open(config.url);
    }

    void stop() {
        engine.setSink(nullptr);
        engine.setWhisperTarget(0);
        {
            // Waits for a running listener call; none starts afterwards.
            const std::lock_guard lock{listenerMutex};
            listener = nullptr;
        }
        ws->resetCallbacks();
        for (const auto& track : receiving)
            track->resetCallbacks();
        if (pc) {
            pc->resetCallbacks();
            pc->close();
        }
        ws->close();
    }

    template <typename Call>
    void notify(Call&& call) {
        const std::lock_guard lock{listenerMutex};
        if (listener && !finished)
            call(*listener);
    }

    void finish(CloseReason reason, const std::string& message) {
        engine.setSink(nullptr);
        const std::lock_guard lock{listenerMutex};
        if (listener && !std::exchange(finished, true))
            listener->onClosed(refusal ? *refusal : Closed{reason, {}, message});
    }

    void send(const char* type, json data) {
        const auto text = json{{"v", kProtocolVersion}, {"type", type}, {"data", std::move(data)}}.dump();
        try {
            if (ws->isOpen())
                ws->send(text);
        } catch (const std::runtime_error&) {
            // Closed in the meantime, which is reported separately.
        }
    }

    void hello() {
        json data{{"nickname", config.nickname}};
        if (config.account)
            data["account_password"] = config.password;
        else if (!config.password.empty())
            data["password"] = config.password;
        send("hello", std::move(data));
    }

    void onText(const std::string& text) {
        try {
            const auto message = json::parse(text);
            if (message.at("v") != kProtocolVersion) {
                finish(CloseReason::ProtocolMismatch,
                       "the server speaks a different protocol version");
                return;
            }
            handle(message.at("type"), message.at("data"));
        } catch (const std::exception& e) {
            notify([&](auto& l) { l.onError({}, std::string{"unexpected server message: "} + e.what()); });
        }
    }

    void handle(const std::string& type, const json& data) {
        if (type == "welcome") {
            ServerState snapshot;
            {
                const std::lock_guard lock{stateMutex};
                state = {};
                state.ownSessionId = data.at("session_id");
                state.serverName = data.at("server_name");
                for (const auto& c : data.at("channels"))
                    state.channels[c.at("id")] = parseChannel(c);
                for (const auto& u : data.at("users"))
                    state.users[u.at("session_id")] = parseUser(u);
                snapshot = state;
            }
            notify([&](auto& l) { l.onWelcome(snapshot); });
            startMedia();
        } else if (type == "media_answer") {
            pc->setRemoteDescription({data.at("sdp").get<std::string>(), rtc::Description::Type::Answer});
        } else if (type == "user_joined") {
            const auto user = parseUser(data.at("user"));
            {
                const std::lock_guard lock{stateMutex};
                state.users[user.sessionId] = user;
            }
            notify([&](auto& l) { l.onUserJoined(user); });
        } else if (type == "user_left") {
            std::optional<User> user;
            {
                const std::lock_guard lock{stateMutex};
                if (auto node = state.users.extract(data.at("session_id").get<std::uint32_t>()))
                    user = std::move(node.mapped());
            }
            if (user)
                notify([&](auto& l) { l.onUserLeft(*user); });
        } else if (type == "user_moved") {
            changeUser(data, [&](User& u) { u.channelId = data.at("channel_id"); });
        } else if (type == "user_state") {
            changeUser(data, [&](User& u) {
                u.muted = data.at("muted");
                u.deafened = data.at("deafened");
            });
        } else if (type == "channel_message" || type == "private_message") {
            TextMessage message{data.at("from"), std::nullopt, data.at("text")};
            if (type == "private_message")
                message.to = data.at("to").get<std::uint32_t>();
            notify([&](auto& l) { l.onMessage(message); });
        } else if (type == "channel_created" || type == "channel_changed") {
            const auto& channel = data.at("channel");
            changeServer([&] { state.channels[channel.at("id")] = parseChannel(channel); });
        } else if (type == "channel_removed") {
            changeServer([&] { state.channels.erase(data.at("channel_id").get<std::uint32_t>()); });
        } else if (type == "permissions") {
            Permissions permissions;
            permissions.server = data.at("server").get<std::set<std::string>>();
            for (const auto& c : data.at("channels"))
                permissions.channels[c.at("channel_id")] =
                    c.at("permissions").get<std::set<std::string>>();
            changeServer([&] { state.permissions = std::move(permissions); });
        } else if (type == "error") {
            const std::string code = data.at("code"), text = data.at("message");
            bool welcomed = false;
            {
                const std::lock_guard lock{stateMutex};
                welcomed = state.ownSessionId != 0;
            }
            if (welcomed && !isFinal(code))
                notify([&](auto& l) { l.onError(code, text); });
            else {  // The server closes the connection next; report this as the reason.
                const std::lock_guard lock{listenerMutex};
                refusal = Closed{CloseReason::Refused, code, text};
            }
        }
        // Unknown types are additions of a newer server and safe to ignore.
    }

    template <typename Change>
    void changeServer(Change&& change) {
        ServerState snapshot;
        {
            const std::lock_guard lock{stateMutex};
            change();
            snapshot = state;
        }
        notify([&](auto& l) { l.onServerChanged(snapshot); });
    }

    template <typename Change>
    void changeUser(const json& data, Change&& change) {
        User changed;
        {
            const std::lock_guard lock{stateMutex};
            const auto it = state.users.find(data.at("session_id").get<std::uint32_t>());
            if (it == state.users.end())
                return;
            change(it->second);
            changed = it->second;
        }
        notify([&](auto& l) { l.onUserChanged(changed); });
    }

    /// One stream for the microphone and a fixed set to receive speakers on.
    void startMedia() {
        const auto weak = weak_from_this();
        pc = std::make_shared<rtc::PeerConnection>(rtc::Configuration{});
        pc->onStateChange([weak](rtc::PeerConnection::State s) {
            const auto self = weak.lock();
            if (!self)
                return;
            if (s == rtc::PeerConnection::State::Connected)
                self->onMediaConnected();
            else if (s == rtc::PeerConnection::State::Failed)
                self->finish(CloseReason::VoiceFailed,
                             "the voice connection failed; is the server's UDP port reachable?");
        });
        pc->onGatheringStateChange([weak](rtc::PeerConnection::GatheringState s) {
            const auto self = weak.lock();
            if (self && s == rtc::PeerConnection::GatheringState::Complete)
                if (const auto offer = self->pc->localDescription())
                    self->send("media_offer", {{"sdp", std::string(*offer)}});
        });

        rtc::Description::Audio mic{"mic", rtc::Description::Direction::SendOnly};
        mic.addOpusCodec(kOpusPayloadType);
        mic.addSSRC(engine.ssrc(), "openspeak");
        microphone = pc->addTrack(mic);

        for (std::size_t i = 0; i < engine.slots(); ++i) {
            rtc::Description::Audio slot{"slot" + std::to_string(i),
                                         rtc::Description::Direction::RecvOnly};
            slot.addOpusCodec(kOpusPayloadType);
            auto track = pc->addTrack(slot);
            track->onMessage(
                [weak, i](const rtc::binary& packet) {
                    if (const auto self = weak.lock())
                        self->engine.receive(i, packet);
                },
                [](const std::string&) {});
            receiving.push_back(std::move(track));
        }
        pc->setLocalDescription(rtc::Description::Type::Offer);
    }

    void onMediaConnected() {
        engine.setSink([track = microphone](const std::vector<std::byte>& packet) {
            try {
                if (track->isOpen())
                    track->send(packet.data(), packet.size());
            } catch (const std::exception&) {
                // Closed in the meantime, which is reported separately.
            }
        });
        notify([](auto& l) { l.onVoiceConnected(); });
    }

    const Config config;
    AudioEngine& engine;

    std::recursive_mutex listenerMutex;  // Listeners may call back into the session.
    SessionListener* listener;
    bool finished = false;
    std::optional<Closed> refusal;

    std::atomic<std::uint32_t> lastWhisper{0};

    mutable std::mutex stateMutex;
    ServerState state;

    std::shared_ptr<rtc::WebSocket> ws;
    std::shared_ptr<rtc::PeerConnection> pc;
    std::shared_ptr<rtc::Track> microphone;
    std::vector<std::shared_ptr<rtc::Track>> receiving;
};

Session::Session(Config config, AudioEngine& engine, SessionListener& listener)
    : impl_{std::make_shared<Impl>(std::move(config), engine, listener)} {
    impl_->start();
}

Session::~Session() { impl_->stop(); }

void Session::join(std::uint32_t channelId) { impl_->send("join", {{"channel_id", channelId}}); }

void Session::setState(bool muted, bool deafened) {
    impl_->engine.setMuted(muted);
    impl_->engine.setDeafened(deafened);
    impl_->send("set_state", {{"muted", muted}, {"deafened", deafened}});
}

void Session::setWhisper(const std::set<std::uint32_t>& users,
                         const std::set<std::uint32_t>& channels) {
    // A new id every time: what is on its way to the previous people must not reach others.
    const auto id = ++impl_->lastWhisper;
    impl_->engine.setWhisperTarget(users.empty() && channels.empty() ? 0 : id);
    impl_->send("set_whisper", {{"id", id}, {"session_ids", users}, {"channel_ids", channels}});
}

void Session::writeToChannel(std::uint32_t channelId, const std::string& text) {
    impl_->send("send_channel_message", {{"channel_id", channelId}, {"text", text}});
}

void Session::writeToUser(std::uint32_t sessionId, const std::string& text) {
    impl_->send("send_private_message", {{"session_id", sessionId}, {"text", text}});
}

void Session::createChannel(const std::string& name, bool temporary,
                            std::optional<std::uint32_t> parent) {
    impl_->send("create_channel", {{"name", name},
                                   {"temporary", temporary},
                                   {"parent_id", parent ? json(*parent) : json{}}});
}

void Session::deleteChannel(std::uint32_t channelId) {
    impl_->send("delete_channel", {{"channel_id", channelId}});
}

void Session::moveUser(std::uint32_t sessionId, std::uint32_t channelId) {
    impl_->send("move_user", {{"session_id", sessionId}, {"channel_id", channelId}});
}

void Session::kick(std::uint32_t sessionId, const std::string& reason) {
    impl_->send("kick", {{"session_id", sessionId}, {"reason", reason}});
}

void Session::ban(std::uint32_t sessionId, const std::string& reason,
                  std::optional<std::uint32_t> minutes) {
    impl_->send("ban", {{"session_id", sessionId},
                        {"reason", reason},
                        {"minutes", minutes ? json(*minutes) : json{}}});
}

ServerState Session::state() const {
    const std::lock_guard lock{impl_->stateMutex};
    return impl_->state;
}

}  // namespace openspeak
