#include "app/settings.hpp"

#include <QHostAddress>
#include <QSettings>
#include <QUrl>

#include <algorithm>

#include "core/key_watcher.hpp"

namespace openspeak::app {
namespace {

constexpr int kDefaultPort = 9870;

QUrl parse(const ServerAddress& address) {
    const auto text = address.host.trimmed();
    if (text.isEmpty() || text.contains(u'/') || text.contains(u'@') || text.contains(u' '))
        return {};
    QUrl url{(address.encrypted ? QStringLiteral("wss://") : QStringLiteral("ws://")) + text +
                 QStringLiteral("/ws"),
             QUrl::StrictMode};
    if (!url.isValid() || url.host().isEmpty() || !url.query().isEmpty() || url.hasFragment())
        return {};
    if (url.port() == -1)
        url.setPort(kDefaultPort);
    return url;
}

}  // namespace

QString ServerAddress::url() const {
    return parse(*this).toString(QUrl::FullyEncoded);
}

bool ServerAddress::isLocal() const {
    const auto name = parse(*this).host();
    return name == QStringLiteral("localhost") || QHostAddress{name}.isLoopback();
}

Settings Settings::load() {
    const QSettings store;
    Settings s;
    const auto text = [&](const char* key, const QString& fallback = {}) {
        return store.value(QLatin1StringView{key}, fallback).toString();
    };
    const auto flag = [&](const char* key, bool fallback) {
        return store.value(QLatin1StringView{key}, fallback).toBool();
    };
    const auto number = [&](const char* key, int fallback, int low, int high) {
        return std::clamp(store.value(QLatin1StringView{key}, fallback).toInt(), low, high);
    };
    s.server.host = text("server/host");
    s.server.encrypted = flag("server/encrypted", true);
    s.server.caFile = text("server/caFile");
    s.nickname = text("nickname");
    s.microphone = text("audio/microphone");
    s.speaker = text("audio/speaker");
    s.microphonePercent = number("audio/microphonePercent", 100, 0, 200);
    s.speakerPercent = number("audio/speakerPercent", 100, 0, 200);
    s.gate.mode = static_cast<TransmitMode>(
        number("transmit/mode", static_cast<int>(s.gate.mode), 0, 2));
    s.gate.thresholdDb = static_cast<float>(number("transmit/thresholdDb", -45, -70, -10));
    s.pushToTalkCode = number("transmit/keyCode", KeyWatcher::codeOf("F8").value_or(0), 0, 0xffff);
    s.pushToTalkName = text("transmit/keyName", QStringLiteral("F8"));
    s.whisperCode = number("whisper/keyCode", KeyWatcher::codeOf("F9").value_or(0), 0, 0xffff);
    s.whisperName = text("whisper/keyName", QStringLiteral("F9"));
    s.processing.echoCancellation = flag("processing/echo", true);
    s.processing.noiseSuppression = flag("processing/noise", true);
    s.processing.automaticGain = flag("processing/gain", true);
    s.awayMinutes = number("away/minutes", s.awayMinutes, 0, 240);
    s.uploads = number("files/uploads", s.uploads, 1, 10);
    s.downloads = number("files/downloads", s.downloads, 1, 10);
    s.checkUpdates = flag("updates/check", true);
    s.skippedVersion = text("updates/skipped", QString{});
    return s;
}

void Settings::save() const {
    QSettings store;
    const auto set = [&](const char* key, const QVariant& value) {
        store.setValue(QLatin1StringView{key}, value);
    };
    set("server/host", server.host);
    set("server/encrypted", server.encrypted);
    set("server/caFile", server.caFile);
    set("nickname", nickname);
    set("audio/microphone", microphone);
    set("audio/speaker", speaker);
    set("audio/microphonePercent", microphonePercent);
    set("audio/speakerPercent", speakerPercent);
    set("transmit/mode", static_cast<int>(gate.mode));
    set("transmit/thresholdDb", static_cast<int>(gate.thresholdDb));
    set("transmit/keyCode", pushToTalkCode);
    set("transmit/keyName", pushToTalkName);
    set("whisper/keyCode", whisperCode);
    set("whisper/keyName", whisperName);
    set("processing/echo", processing.echoCancellation);
    set("processing/noise", processing.noiseSuppression);
    set("processing/gain", processing.automaticGain);
    set("away/minutes", awayMinutes);
    set("files/uploads", uploads);
    set("files/downloads", downloads);
    set("updates/check", checkUpdates);
    set("updates/skipped", skippedVersion);
}

}  // namespace openspeak::app
