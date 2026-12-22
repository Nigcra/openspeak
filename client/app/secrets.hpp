#pragma once

#include <QByteArray>

namespace openspeak::app {

/// Whether protect() encrypts here, so that it is fine to keep a password.
bool canProtect();
/// Encrypts something for this user of this computer; empty if that fails. Where the system
/// offers nothing for it, it stays as it is, see canProtect().
QByteArray protect(const QByteArray& plain);
/// Empty if somebody else protected it.
QByteArray unprotect(const QByteArray& sealed);

}  // namespace openspeak::app
