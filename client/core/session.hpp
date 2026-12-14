#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>

namespace openspeak {

class AudioEngine;

struct User {
    std::uint32_t sessionId = 0;
    std::string nickname;
    std::uint32_t channelId = 0;
    bool muted = false;
    bool deafened = false;
};

/// What the server told us, kept up to date while connected.
struct ServerState {
    std::uint32_t ownSessionId = 0;
    std::string serverName;
    std::map<std::uint32_t, std::string> channels;
    std::map<std::uint32_t, User> users;
};

enum class CloseReason {
    Refused,           ///< The server did not let us in; `code` says why.
    Unreachable,
    Untrusted,         ///< TLS failed, usually because of the certificate.
    ProtocolMismatch,
    VoiceFailed,       ///< Signaling works, but the UDP connection does not.
    ServerClosed,
};

struct Closed {
    CloseReason reason = CloseReason::ServerClosed;
    std::string code;     ///< Error code of the protocol if refused.
    std::string message;  ///< English description.
};

/// Called on network threads, one call at a time. Implementations must not block
/// and must not destroy the session.
class SessionListener {
public:
    virtual ~SessionListener() = default;
    virtual void onWelcome(const ServerState&) {}
    /// Voice can be sent and received from now on.
    virtual void onVoiceConnected() {}
    virtual void onUserJoined(const User&) {}
    virtual void onUserLeft(const User&) {}
    virtual void onUserChanged(const User&) {}
    virtual void onError(const std::string& message) { (void)message; }
    /// The connection is over. Nothing is called after this.
    virtual void onClosed(const Closed&) {}
};

/// A connection to a server: signaling over WebSocket, voice over WebRTC.
class Session {
public:
    struct Config {
        std::string url;  ///< ws://host:port/ws or wss://...
        std::string nickname;
        std::string password;
        /// PEM file with the certificate authority of a self-signed server.
        std::optional<std::string> caFile;
    };

    /// Connects in the background. Engine and listener must outlive the session.
    /// Throws std::invalid_argument if the URL makes no sense.
    Session(Config config, AudioEngine& engine, SessionListener& listener);
    ~Session();
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    void join(std::uint32_t channelId);
    void setState(bool muted, bool deafened);
    ServerState state() const;

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

}  // namespace openspeak
