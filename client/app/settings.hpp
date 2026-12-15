#pragma once

#include <QString>

#include "core/voice_gate.hpp"
#include "core/voice_processor.hpp"

namespace openspeak::app {

struct ServerAddress {
    QString host;  ///< "name", "name:port" or "[ipv6]:port"
    bool encrypted = true;
    QString caFile;  ///< Extra certificate to trust, for self-signed servers.

    /// Returns an empty string if the host makes no sense.
    QString url() const;
    /// Whether the connection never leaves this computer.
    bool isLocal() const;
};

/// What the user chose, remembered between runs. The server password is not.
struct Settings {
    ServerAddress server;
    QString nickname;

    QString microphone;  ///< Device name; empty for the system default.
    QString speaker;
    int microphonePercent = 100;
    int speakerPercent = 100;

    VoiceGate::Settings gate;
    int pushToTalkCode = 0;  ///< 0 if none was chosen.
    QString pushToTalkName;
    int whisperCode = 0;
    QString whisperName;
    VoiceProcessor::Settings processing;
    int awayMinutes = 10;  ///< Without keyboard and mouse; 0 for never.
    int uploads = 3;       ///< Files that go out at once; the others wait.
    int downloads = 3;     ///< Files that come in at once.
    bool checkUpdates = true;
    QString skippedVersion;  ///< Not offered again.

    static Settings load();
    void save() const;
};

}  // namespace openspeak::app
