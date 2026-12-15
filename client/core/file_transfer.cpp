#include "core/file_transfer.hpp"

#include <fstream>
#include <map>
#include <mutex>
#include <nlohmann/json.hpp>
#include <rtc/rtc.hpp>
#include <stdexcept>
#include <utility>

#include "core/log.hpp"

namespace openspeak {
namespace {

using nlohmann::json;

/// Small enough for every implementation of data channels.
constexpr std::size_t kChunk = 16 * 1024;
/// Reading stops while this much waits to be sent, and goes on below the lower mark.
constexpr std::size_t kHighWater = 1024 * 1024;
constexpr std::size_t kLowWater = 256 * 1024;
/// Progress is reported this often.
constexpr std::uint64_t kProgressStep = 256 * 1024;
/// What the receiver answers when everything has arrived.
const std::string kDone = "done";

const char* nameOf(rtc::Candidate::Type type) {
    switch (type) {
    case rtc::Candidate::Type::Host:
        return "host";
    case rtc::Candidate::Type::ServerReflexive:
        return "public address";
    case rtc::Candidate::Type::PeerReflexive:
        return "address seen by the peer";
    case rtc::Candidate::Type::Relayed:
        return "relay";
    case rtc::Candidate::Type::Unknown:
        break;
    }
    return "unknown";
}

rtc::IceServer toRtc(const IceServer& server) {
    const auto colon = server.address.rfind(':');
    if (colon == std::string::npos)
        throw std::invalid_argument{"no port in " + server.address};
    auto host = server.address.substr(0, colon);
    if (host.size() > 2 && host.front() == '[' && host.back() == ']')
        host = host.substr(1, host.size() - 2);
    const auto port = static_cast<std::uint16_t>(std::stoi(server.address.substr(colon + 1)));
    if (server.username.empty())
        return {host, port};
    return {host, port, server.username, server.credential, rtc::IceServer::RelayType::TurnUdp};
}

}  // namespace

struct FileTransfer::Impl : std::enable_shared_from_this<Impl> {
    Impl(Direction d, std::uint64_t s, Events e) : direction{d}, size{s}, events{std::move(e)} {}

    void start(const std::vector<IceServer>& ice, bool relayOnly) {
        rtc::Configuration config;
        for (const auto& server : ice)
            config.iceServers.push_back(toRtc(server));
        if (relayOnly)
            config.iceTransportPolicy = rtc::TransportPolicy::Relay;
        pc = std::make_shared<rtc::PeerConnection>(config);

        // Callbacks hold weak references, or the object would keep itself alive.
        const auto weak = weak_from_this();
        pc->onLocalDescription([weak](const rtc::Description& description) {
            if (const auto self = weak.lock())
                self->emitSignal({{"type", description.typeString()}, {"sdp", std::string{description}}});
        });
        pc->onLocalCandidate([weak](const rtc::Candidate& candidate) {
            if (const auto self = weak.lock())
                self->emitSignal({{"candidate", std::string{candidate}}, {"mid", candidate.mid()}});
        });
        pc->onStateChange([weak](rtc::PeerConnection::State state) {
            if (const auto self = weak.lock(); self && state == rtc::PeerConnection::State::Failed)
                self->finish("no connection to the other side");
        });
        if (direction == Direction::Send) {
            rtc::DataChannelInit init;
            init.reliability.unordered = false;
            attach(pc->createDataChannel("file", init));
        } else {
            pc->onDataChannel([weak](std::shared_ptr<rtc::DataChannel> channel) {
                if (const auto self = weak.lock())
                    self->attach(std::move(channel));
            });
        }
    }

    void attach(std::shared_ptr<rtc::DataChannel> channel) {
        {
            const std::lock_guard lock{mutex};
            if (dc || finished)
                return;
            dc = channel;
        }
        const auto weak = weak_from_this();
        channel->setBufferedAmountLowThreshold(kLowWater);
        channel->onOpen([weak] {
            if (const auto self = weak.lock())
                self->opened();
        });
        channel->onBufferedAmountLow([weak] {
            if (const auto self = weak.lock())
                self->pump();
        });
        channel->onMessage(
            [weak](rtc::binary data) {
                if (const auto self = weak.lock())
                    self->received(data);
            },
            [weak](const std::string& text) {
                if (const auto self = weak.lock(); self && text == kDone)
                    self->finish({});
            });
        channel->onClosed([weak] {
            if (const auto self = weak.lock())
                self->closed();
        });
        // Opening may have happened before the callback was there.
        if (channel->isOpen())
            opened();
    }

    static std::string endpoint(const rtc::Candidate& candidate) {
        return candidate.address().value_or("") + " " + std::to_string(candidate.port().value_or(0));
    }

    /// Learns whether the connection goes through the relay; true when that became known now.
    /// The channel can open before the pair is chosen on this side. And the other side's address
    /// may be known only from its checks at first, before its candidate arrives and tells that
    /// it is a relay. Called with the lock held.
    bool learnPath() {
        using Type = rtc::Candidate::Type;
        rtc::Candidate local, remote;
        if (pathKnown || !pc || !pc->getSelectedCandidatePair(&local, &remote))
            return false;
        auto remoteType = remote.type();
        if (remoteType == Type::PeerReflexive)
            if (const auto signaled = remoteTypes.find(endpoint(remote)); signaled != remoteTypes.end())
                remoteType = signaled->second;
        relayed = local.type() == Type::Relayed || remoteType == Type::Relayed;
        pathKnown = relayed || remoteType != Type::PeerReflexive;
        if (pathKnown)
            log::info(std::string{"file transfer path: "} + (direction == Direction::Send ? "sending" : "receiving") +
                      " from " + nameOf(local.type()) + " to " + nameOf(remoteType));
        return pathKnown;
    }

    void opened() {
        bool through = false;
        {
            const std::lock_guard lock{mutex};
            if (std::exchange(open, true))
                return;
            learnPath();
            through = relayed;
        }
        emit(&Events::connected, through);
        if (direction == Direction::Send)
            pump();
    }

    /// Sends as much as fits into the buffer.
    void pump() {
        std::string error;
        bool report = false, learned = false;
        std::uint64_t done = 0;
        {
            const std::lock_guard lock{mutex};
            if (finished || !dc || direction != Direction::Send)
                return;
            rtc::binary chunk(kChunk);
            while (bytes < size && dc->bufferedAmount() < kHighWater) {
                const auto wanted = static_cast<std::streamsize>(std::min<std::uint64_t>(kChunk, size - bytes));
                in.read(reinterpret_cast<char*>(chunk.data()), wanted);
                if (in.gcount() != wanted) {
                    error = "the file cannot be read any more";
                    break;
                }
                chunk.resize(static_cast<std::size_t>(wanted));
                try {
                    dc->send(chunk);
                } catch (const std::exception&) {
                    error = "the connection ended";
                    break;
                }
                bytes += static_cast<std::uint64_t>(wanted);
                chunk.resize(kChunk);
            }
            done = bytes;
            report = done == size || done >= reported + kProgressStep;
            if (report)
                reported = done;
            learned = report && learnPath() && relayed;
        }
        if (learned)
            emit(&Events::connected, true);
        if (report)
            emit(&Events::progress, done);
        if (!error.empty())
            finish(error);
    }

    void received(const rtc::binary& data) {
        std::string error;
        bool complete = false, report = false, learned = false;
        std::uint64_t done = 0;
        {
            const std::lock_guard lock{mutex};
            if (finished || direction != Direction::Receive)
                return;
            if (bytes + data.size() > size) {
                error = "more arrived than was announced";
            } else {
                out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
                bytes += data.size();
                complete = bytes == size;
                if (complete)
                    out.close();
                if (!out.good() && !(complete && !out.is_open()))
                    error = "the file cannot be written";
            }
            done = bytes;
            report = complete || done >= reported + kProgressStep;
            if (report)
                reported = done;
            learned = report && learnPath() && relayed;
            if (complete && error.empty() && dc) {
                try {
                    dc->send(kDone);
                } catch (const std::exception&) {
                    // Everything is here anyway.
                }
            }
        }
        if (learned)
            emit(&Events::connected, true);
        if (report)
            emit(&Events::progress, done);
        if (!error.empty())
            finish(error);
        else if (complete)
            finish({});
    }

    void closed() {
        bool complete = false;
        {
            const std::lock_guard lock{mutex};
            // The receiver may close before its answer arrives.
            complete = direction == Direction::Send && bytes == size && dc && dc->bufferedAmount() == 0;
        }
        finish(complete ? std::string{} : std::string{"the connection ended"});
    }

    void emitSignal(const json& message) {
        {
            const std::lock_guard lock{mutex};
            if (finished)
                return;
        }
        emit(&Events::signal, message.dump());
    }

    void finish(const std::string& error) {
        {
            const std::lock_guard lock{mutex};
            if (std::exchange(finished, true))
                return;
            if (out.is_open())
                out.close();
            if (in.is_open())
                in.close();
        }
        emit(&Events::finished, error);
    }

    void signal(const std::string& text) {
        std::shared_ptr<rtc::PeerConnection> connection;
        {
            const std::lock_guard lock{mutex};
            if (finished)
                return;
            connection = pc;
        }
        try {
            const auto message = json::parse(text);
            if (message.contains("sdp"))
                connection->setRemoteDescription(
                    {message.at("sdp").get<std::string>(), message.at("type").get<std::string>()});
            else if (message.contains("candidate"))
                addCandidate(*connection, {message.at("candidate").get<std::string>(), message.value("mid", std::string{})});
        } catch (const std::exception&) {
            // Nonsense from the other side; ICE fails by itself if nothing useful comes.
        }
    }

    /// Also remembers what kind of address it is, which may tell the path afterwards.
    void addCandidate(rtc::PeerConnection& connection, rtc::Candidate candidate) {
        connection.addRemoteCandidate(candidate);
        bool learned = false;
        if (candidate.resolve(rtc::Candidate::ResolveMode::Simple)) {
            const std::lock_guard lock{mutex};
            remoteTypes[endpoint(candidate)] = candidate.type();
            learned = open && !finished && learnPath() && relayed;
        }
        if (learned)
            emit(&Events::connected, true);
    }

    void stop() {
        std::shared_ptr<rtc::DataChannel> channel;
        std::shared_ptr<rtc::PeerConnection> connection;
        {
            const std::lock_guard lock{mutex};
            finished = true;
            channel = std::move(dc);
            connection = std::move(pc);
            if (out.is_open())
                out.close();
        }
        if (channel)
            channel->close();
        if (connection)
            connection->close();
    }

    /// Calls one of the events, unless the transfer has been destroyed.
    template <typename Member, typename... Args>
    void emit(Member Events::* member, Args&&... args) {
        const std::lock_guard lock{eventsMutex};
        if (const auto& event = events.*member)
            event(std::forward<Args>(args)...);
    }

    /// Takes the events away, waiting for one that is running.
    void silence() {
        const std::lock_guard lock{eventsMutex};
        events = {};
    }

    const Direction direction;
    const std::uint64_t size;
    std::mutex eventsMutex;
    Events events;
    std::mutex mutex;
    std::shared_ptr<rtc::PeerConnection> pc;
    std::shared_ptr<rtc::DataChannel> dc;
    std::ifstream in;
    std::ofstream out;
    std::uint64_t bytes = 0;
    std::uint64_t reported = 0;
    bool open = false;
    bool pathKnown = false;
    bool relayed = false;
    /// Kinds of the addresses the other side announced.
    std::map<std::string, rtc::Candidate::Type> remoteTypes;
    bool finished = false;
};

FileTransfer::FileTransfer(Direction direction, const std::filesystem::path& file, std::uint64_t size,
                           const std::vector<IceServer>& ice, Events events, bool relayOnly)
    : impl_{std::make_shared<Impl>(direction, size, std::move(events))} {
    if (direction == Direction::Send) {
        impl_->in.open(file, std::ios::binary);
        if (!impl_->in)
            throw std::runtime_error{"cannot open the file"};
    } else {
        impl_->out.open(file, std::ios::binary | std::ios::trunc);
        if (!impl_->out)
            throw std::runtime_error{"cannot create the file"};
    }
    impl_->start(ice, relayOnly);
}

FileTransfer::~FileTransfer() {
    impl_->silence();
    impl_->stop();
}

void FileTransfer::signal(const std::string& json) { impl_->signal(json); }

}  // namespace openspeak
