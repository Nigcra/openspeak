#pragma once

#include <QHash>
#include <QObject>
#include <QTimer>

#include <memory>
#include <optional>
#include <set>

#include "app/audio.hpp"
#include "app/settings.hpp"
#include "core/session.hpp"

namespace openspeak::app {

/// The connection to a server as seen by the user interface: lives on its thread,
/// survives interruptions by connecting again, and keeps mute state, channel and
/// volumes across them.
class Connection : public QObject {
    Q_OBJECT

public:
    enum class State {
        Offline,
        Connecting,    ///< First attempt; failures end in Offline.
        Online,
        Reconnecting,  ///< Was online and is trying to get back.
    };

    explicit Connection(Audio& audio, QObject* parent = nullptr);
    ~Connection() override;

    /// With `account`, the password belongs to the account called `nickname`, otherwise
    /// to the server.
    void open(const ServerAddress& server, const QString& nickname, const QString& password,
              bool account);
    void close();

    State state() const { return state_; }
    bool voiceReady() const { return voiceReady_; }
    const ServerState& server() const { return server_; }
    const User* self() const;

    void join(std::uint32_t channelId);
    bool muted() const { return muted_; }
    bool deafened() const { return deafened_; }
    void setMuted(bool muted);
    void setDeafened(bool deafened);

    /// Whether the server would let us do this, in a channel or in general.
    bool can(const char* permission) const { return server_.permissions.can(permission); }
    bool can(const char* permission, std::uint32_t channel) const {
        return server_.permissions.can(permission, channel);
    }
    /// Who hears us while Audio::whisperHeld. People and channels that disappear, or that we
    /// may not whisper to any more, are taken out.
    const std::set<std::uint32_t>& whisperUsers() const { return whisperUsers_; }
    const std::set<std::uint32_t>& whisperChannels() const { return whisperChannels_; }
    void setWhisperToUser(std::uint32_t sessionId, bool chosen);
    void setWhisperToChannel(std::uint32_t channelId, bool chosen);
    void clearWhisper();
    void writeToChannel(const QString& text);  ///< The one we are in.
    void writeTo(std::uint32_t sessionId, const QString& text);
    void createChannel(const QString& name, bool temporary,
                       std::optional<std::uint32_t> parent = std::nullopt);
    void deleteChannel(std::uint32_t channelId);
    void move(const User& user, std::uint32_t channelId);
    void kick(const User& user, const QString& reason);
    void ban(const User& user, const QString& reason, std::optional<std::uint32_t> minutes);

    /// In percent, remembered by nickname while the program runs.
    int volumeOf(const User& user) const;
    void setVolumeOf(const User& user, int percent);

Q_SIGNALS:
    void stateChanged();
    /// Users or channels are different from before.
    void serverChanged();
    void whisperChanged();
    void userJoined(const openspeak::User& user);
    void userLeft(const openspeak::User& user);
    void userMoved(const openspeak::User& user, std::uint32_t fromChannel);
    void messageReceived(const openspeak::TextMessage& message);
    void problem(const QString& message);
    /// The connection ended for good. `reason` is empty if the user wanted it.
    void closed(const QString& reason);

private:
    struct Listener;

    void start();
    void stop();
    void setState(State state);
    void sendState();
    void sendWhisper();
    void checkWhisper();
    void onWelcome(const ServerState& server);
    void onClosed(const Closed& closed);
    QString explain(const Closed& closed) const;
    /// Text for an error code of the server; `message` if there is none.
    QString describe(const std::string& code, const std::string& message) const;

    Audio& audio_;
    Session::Config config_;
    State state_ = State::Offline;
    bool voiceReady_ = false;
    ServerState server_;
    std::optional<std::uint32_t> wantedChannel_;
    bool muted_ = false;
    bool deafened_ = false;
    QHash<QString, int> volumes_;
    std::set<std::uint32_t> whisperUsers_;
    std::set<std::uint32_t> whisperChannels_;

    QTimer retry_;
    int attempts_ = 0;

    std::unique_ptr<Listener> listener_;
    std::unique_ptr<Session> session_;  // After the listener: it must go first.
    std::optional<Audio::Use> audioUse_;
};

}  // namespace openspeak::app
