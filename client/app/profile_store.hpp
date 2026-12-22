#pragma once

#include <QString>
#include <optional>

#include "core/profile.hpp"

class QWidget;

namespace openspeak::app {

/// The profile kept on this computer, if there is one.
std::optional<Profile> loadProfile();

/// On Windows only the same Windows user can read the secret back. Returns whether it is saved.
/// A profile there before that cannot be read is kept under another name.
bool saveProfile(const Profile& profile);

/// The saved profile, or a new one with that name, saved right away.
Profile ensureProfile(QWidget* parent, const QString& nickname);

/// Asks for a password and a file, and writes the profile there. Returns whether it did.
bool exportProfileTo(QWidget* parent, const Profile& profile);

/// Asks for a file and its password, and saves the profile in it. That profile, or nothing if the user gave up.
std::optional<Profile> importProfileFrom(QWidget* parent);

}  // namespace openspeak::app
