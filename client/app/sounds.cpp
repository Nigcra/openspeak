#include "app/sounds.hpp"

#include <cmath>
#include <numbers>
#include <utility>

#include "app/audio.hpp"
#include "core/rtp.hpp"

namespace openspeak::app {
namespace {

/// One note: its pitch in hertz, and how long it lasts.
struct Note {
    double hertz;
    int ms;
};

/// Notes one after the other, soft at both ends so that nothing clicks, with a little of the
/// octave above to sound less bare than a pure sine.
std::vector<float> melody(std::initializer_list<Note> notes, double gap = 0.012) {
    std::vector<float> out;
    for (const auto& note : notes) {
        const auto length = static_cast<std::size_t>(note.ms * kSampleRate / 1000);
        const auto fade = static_cast<std::size_t>(0.006 * kSampleRate);
        for (std::size_t i = 0; i < length; ++i) {
            const double t = static_cast<double>(i) / kSampleRate;
            const double phase = 2 * std::numbers::pi * note.hertz * t;
            // Rises quickly and dies away, like something struck.
            double envelope = std::exp(-3.0 * static_cast<double>(i) / static_cast<double>(length));
            if (i < fade)
                envelope *= static_cast<double>(i) / static_cast<double>(fade);
            if (length - i < fade)
                envelope *= static_cast<double>(length - i) / static_cast<double>(fade);
            out.push_back(static_cast<float>(0.25 * envelope * (std::sin(phase) + 0.25 * std::sin(2 * phase))));
        }
        out.resize(out.size() + static_cast<std::size_t>(gap * kSampleRate), 0.0f);
    }
    return out;
}

constexpr double kC5 = 523.25, kD5 = 587.33, kE5 = 659.26, kFs5 = 739.99, kG5 = 783.99, kA5 = 880.0,
                 kB5 = 987.77, kE6 = 1318.51, kA4 = 440.0, kE4 = 329.63, kG4 = 392.0, kC4 = 261.63;

}  // namespace

std::vector<float> Sounds::make(Kind kind) {
    switch (kind) {
    case Kind::Connected:
        return melody({{kC5, 90}, {kG5, 160}});
    case Kind::Disconnected:
        return melody({{kG5, 90}, {kC5, 180}});
    case Kind::Joined:
        return melody({{kE5, 60}, {kA5, 100}});
    case Kind::Left:
        return melody({{kA5, 60}, {kE5, 100}});
    case Kind::Entered:
        return melody({{kD5, 70}, {kFs5, 120}});
    case Kind::Departed:
        return melody({{kFs5, 70}, {kD5, 120}});
    case Kind::Moved:
        return melody({{kC5, 60}, {kE5, 60}, {kG5, 110}});
    case Kind::Message:
        return melody({{kB5, 45}, {kE6, 150}}, 0.004);
    case Kind::MicrophoneOff:
        return melody({{kA4, 70}, {kE4, 90}});
    case Kind::MicrophoneOn:
        return melody({{kE4, 70}, {kA4, 90}});
    case Kind::SoundOff:
        return melody({{kG4, 80}, {kC4, 110}});
    case Kind::SoundOn:
        return melody({{kC4, 80}, {kG4, 110}});
    }
    return {};
}

Sounds::Sounds(Audio& audio, Connection& connection, QObject* parent)
    : QObject{parent}, audio_{audio}, connection_{connection} {
    connect(&connection_, &Connection::stateChanged, this, &Sounds::stateChanged);
    const auto own = [this] { return connection_.server().ownSessionId; };
    const auto ownChannel = [this, own]() -> std::optional<std::uint32_t> {
        const auto& users = connection_.server().users;
        const auto me = users.find(own());
        return me == users.end() ? std::nullopt : std::optional{me->second.channelId};
    };
    connect(&connection_, &Connection::userJoined, this, [this, own](const User& user) {
        if (user.sessionId != own())
            play(Kind::Joined);
    });
    connect(&connection_, &Connection::userLeft, this, [this, own](const User& user) {
        if (user.sessionId != own())
            play(Kind::Left);
    });
    connect(&connection_, &Connection::userMoved, this,
            [this, own, ownChannel](const User& user, std::uint32_t from) {
                if (user.sessionId == own())
                    play(Kind::Moved);
                else if (user.channelId == ownChannel())
                    play(Kind::Entered);
                else if (from == ownChannel())
                    play(Kind::Departed);
            });
    connect(&connection_, &Connection::messageReceived, this, [this, own](const TextMessage& message) {
        if (message.from != own())
            play(Kind::Message);
    });
}

void Sounds::apply(const Settings& settings) { settings_ = settings; }

bool Sounds::wanted(Kind kind) const {
    if (settings_.soundPercent <= 0)
        return false;
    switch (kind) {
    case Kind::Connected:
    case Kind::Disconnected:
        return settings_.soundConnection;
    case Kind::Joined:
    case Kind::Left:
        return settings_.soundPeople;
    case Kind::Entered:
    case Kind::Departed:
    case Kind::Moved:
        return settings_.soundChannel;
    case Kind::Message:
        return settings_.soundMessages;
    case Kind::MicrophoneOff:
    case Kind::MicrophoneOn:
    case Kind::SoundOff:
    case Kind::SoundOn:
        return settings_.soundMute;
    }
    return false;
}

void Sounds::play(Kind kind) {
    if (!wanted(kind))
        return;
    auto& before = played_[kind];
    if (before.isValid() && before.elapsed() < 250)
        return;
    before.start();
    last_ = kind;
    audio_.playSound(make(kind), static_cast<float>(settings_.soundPercent) / 100);
}

void Sounds::stateChanged() {
    using State = Connection::State;
    const auto state = connection_.state();
    const auto before = std::exchange(state_, state);
    const bool muted = connection_.muted() || connection_.deafened(), deafened = connection_.deafened();
    const bool wasMuted = std::exchange(muted_, muted), wasDeafened = std::exchange(deafened_, deafened);
    if (state == State::Online && before != State::Online) {
        play(Kind::Connected);
    } else if (before == State::Online && state != State::Online) {
        play(Kind::Disconnected);
    } else if (state == State::Online) {
        // Only what the user did, which also comes through the keys while another program is in front.
        if (deafened != wasDeafened)
            play(deafened ? Kind::SoundOff : Kind::SoundOn);
        else if (muted != wasMuted)
            play(muted ? Kind::MicrophoneOff : Kind::MicrophoneOn);
    }
}

}  // namespace openspeak::app
