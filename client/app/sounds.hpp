#pragma once

#include <QElapsedTimer>
#include <QObject>

#include <map>
#include <optional>
#include <vector>

#include "app/connection.hpp"
#include "app/settings.hpp"

namespace openspeak::app {

class Audio;

/// Short sounds for what happens on the server, made here rather than read from files.
class Sounds : public QObject {
    Q_OBJECT

public:
    enum class Kind {
        Connected,
        Disconnected,  ///< Also when the connection was lost.
        Joined,        ///< Somebody connected to the server.
        Left,
        Entered,  ///< Somebody came into our channel.
        Departed,
        Moved,  ///< We are in another channel now.
        Message,
        MicrophoneOff,
        MicrophoneOn,
        SoundOff,
        SoundOn,
    };

    Sounds(Audio& audio, Connection& connection, QObject* parent = nullptr);

    void apply(const Settings& settings);
    /// Plays it if the settings want it.
    void play(Kind kind);
    /// What was played last, for tests, which have no speaker.
    std::optional<Kind> lastPlayed() const { return last_; }

    /// 48 kHz in mono.
    static std::vector<float> make(Kind kind);

private:
    bool wanted(Kind kind) const;
    void stateChanged();

    Audio& audio_;
    Connection& connection_;
    Settings settings_;
    Connection::State state_ = Connection::State::Offline;
    bool muted_ = false;
    bool deafened_ = false;
    std::optional<Kind> last_;
    // The same sound again so soon would only be noise, as when many leave at once.
    std::map<Kind, QElapsedTimer> played_;
};

}  // namespace openspeak::app
