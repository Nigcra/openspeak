#pragma once

#include <QByteArray>
#include <QLocalServer>
#include <QObject>
#include <QString>

#include <chrono>
#include <functional>
#include <optional>

class QLocalSocket;

namespace openspeak::app {

/// Lets other programs of this user, such as the plugin for the Stream Deck, press our buttons and
/// see what is on. They connect to a local pipe and exchange lines of JSON, see
/// docs/streamdeck-plan.md. Knows nothing about windows or servers itself.
class RemoteControl : public QObject {
    Q_OBJECT

public:
    /// What the others see. Nothing that tells who we are, where or with whom.
    struct State {
        bool connected = false;
        bool microphone = false;  ///< Whether we are heard: off as well while the sound is off.
        bool sound = false;
        bool camera = false;
        bool share = false;
        bool mayCamera = false;
        bool mayShare = false;
        bool operator==(const State&) const = default;
    };
    /// Does what was asked for: `what` is "microphone", "sound", "camera" or "share", and `to`
    /// "on", "off" or "toggle", or "front" to share the window in front instead of the one shared.
    /// Returns nothing if that worked, else a short word for why not.
    using Handler = std::function<QString(const QString& what, const QString& to)>;

    /// The longest line taken, and how many programs may be connected at once.
    static constexpr int kLine = 4096;
    static constexpr int kConnections = 8;

    explicit RemoteControl(Handler handler, QObject* parent = nullptr);
    ~RemoteControl() override;

    /// Takes connections of this user under this name. False if that does not work.
    bool listen(const QString& name);
    /// The same, but only once no other OpenSpeak does: Windows would let several listen under one
    /// name and hand each connection to any of them. Looks again every `retry` until then.
    void listenWhenFree(const QString& name, std::chrono::milliseconds retry = std::chrono::seconds{5});
    /// Nothing while the user has not said; until then nothing is done and nothing told.
    void setAllowed(std::optional<bool> allowed);
    void setState(const State& state);

Q_SIGNALS:
    /// Somebody has connected, and the user has not said yet whether that is all right.
    void permissionWanted();

private:
    void accept();
    void read(QLocalSocket* socket);
    void answer(QLocalSocket* socket, const QByteArray& line);
    void send(QLocalSocket* socket, const QByteArray& line);
    void tellState();
    QByteArray stateLine() const;

    Handler handler_;
    std::optional<bool> allowed_;
    State state_;
    QLocalServer server_;
    void* taken_ = nullptr;  ///< Of Windows; as long as we have it, nobody else listens.
};

}  // namespace openspeak::app
