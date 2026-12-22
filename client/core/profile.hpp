#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>

namespace openspeak {

/// Who somebody is, without a password: a secret that never leaves the computer. For every
/// server it gives another Ed25519 key, so that servers cannot recognize people from elsewhere.
struct Profile {
    std::array<std::uint8_t, 32> secret{};
    /// The name others see, unless it is changed for one server.
    std::string name;

    /// A new one, with a secret from the system's random numbers.
    static Profile create(std::string name);
};

/// What a profile sends to log in to one server: its key there, and its signature of the
/// server's challenge, both in Base64.
struct ProfileLogin {
    std::string publicKey;
    std::string signature;
    /// Of the key, such as 7F3A-91C2-4B5D-0E11, as the server shows it to others.
    std::string fingerprint;
};

/// The server at the other end of the encrypted connection, as we see it.
struct SeenServer {
    std::string key;   ///< The keyFingerprint() of its certificate.
    std::string host;  ///< The name we connected to, if an authority vouches for it; else empty.
};

/// Derives the key for the server `serverId` and signs what the protocol asks for. With `seen`, the
/// login is only good for that server, and nobody can use it to log in elsewhere.
ProfileLogin signLogin(const Profile& profile, const std::string& nonce, const std::string& serverId,
                       const std::optional<SeenServer>& seen = std::nullopt);

/// The profile as text for a file, encrypted with `password`, to take it to another computer.
std::string exportProfile(const Profile& profile, const std::string& password);

/// Nothing if the text is no profile or the password is wrong.
std::optional<Profile> importProfile(const std::string& text, const std::string& password);

/// Base64, as in the protocol.
std::string toBase64(const std::uint8_t* data, std::size_t size);
std::optional<std::string> fromBase64(const std::string& text);

}  // namespace openspeak
