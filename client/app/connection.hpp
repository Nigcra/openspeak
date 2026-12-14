#pragma once

#include <QHash>
#include <QObject>
#include <QTimer>

#include <memory>
#include <optional>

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

    void open(const ServerAddress& server, const QString& nickname, const QString& password);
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

    /// In percent, remembered by nickname while the program runs.
    int volumeOf(const User& user) const;
    void setVolumeOf(const User& user, int percent);

Q_SIGNALS:
    void stateChanged();
    /// Users or channels are different from before.
    void serverChanged();
    void userJoined(const openspeak::User& user);
    void userLeft(const openspeak::User& user);
    void userMoved(const openspeak::User& user, std::uint32_t fromChannel);
    void problem(const QString& message);
    /// The connection ended for good. `reason` is empty if the user wanted it.
    void closed(const QString& reason);

private:
    struct Listener;

    void start();
    void stop();
    void setState(State state);
    void sendState();
    void onWelcome(const ServerState& server);
    void onClosed(const Closed& closed);
    QString explain(const Closed& closed) const;

    Audio& audio_;
    Session::Config config_;
    State state_ = State::Offline;
    bool voiceReady_ = false;
    ServerState server_;
    std::optional<std::uint32_t> wantedChannel_;
    bool muted_ = false;
    bool deafened_ = false;
    QHash<QString, int> volumes_;

    QTimer retry_;
    int attempts_ = 0;

    std::unique_ptr<Listener> listener_;
    std::unique_ptr<Session> session_;  // After the listener: it must go first.
    std::optional<Audio::Use> audioUse_;
};

}  // namespace openspeak::app
