#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace openspeak {

/// Where clients learn their public address (STUN), and a relay of the server (TURN) if
/// `username` is set.
struct IceServer {
    std::string address;  ///< IP address and UDP port, IPv6 in brackets.
    std::string username;
    std::string credential;
};

/// Sends or receives one file over a WebRTC data channel: directly between the two clients if
/// they can reach each other, in the local network first, and through the relay of the server
/// otherwise. Either way it is encrypted between the two, and the server never stores it.
class FileTransfer {
public:
    enum class Direction { Send, Receive };

    /// Called on network threads, one call at a time. They must not destroy the transfer.
    struct Events {
        /// To be passed to the other side through the server, which hands it to signal() there.
        std::function<void(const std::string& json)> signal;
        std::function<void(bool relayed)> connected;
        std::function<void(std::uint64_t bytes)> progress;
        /// The end. `error` is empty if the whole file has arrived.
        std::function<void(const std::string& error)> finished;
    };

    /// The sender connects to the receiver. A received file is written to `file`, which the
    /// caller renames afterwards. `relayOnly` is for tests, which have no other way to try the
    /// relay. Throws std::runtime_error if the file cannot be opened.
    FileTransfer(Direction direction, const std::filesystem::path& file, std::uint64_t size,
                 const std::vector<IceServer>& ice, Events events, bool relayOnly = false);
    /// Ends it if it is still running. No events come afterwards.
    ~FileTransfer();
    FileTransfer(const FileTransfer&) = delete;
    FileTransfer& operator=(const FileTransfer&) = delete;

    /// What the other side has sent through the server.
    void signal(const std::string& json);

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

}  // namespace openspeak
