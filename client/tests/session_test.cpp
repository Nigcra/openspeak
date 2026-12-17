// A session against a server that misbehaves: it answers out of order, sends nonsense, or the
// connection ends while it is being set up. None of it may crash the client.

#include <doctest/doctest.h>
#include <rtc/rtc.hpp>

#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "core/audio_engine.hpp"
#include "core/session.hpp"

using namespace openspeak;
using namespace std::chrono_literals;

namespace {

/// Challenges every client, and answers with what `script` sends once the client says hello.
class FakeServer {
public:
    using Script = std::function<void(rtc::WebSocket&)>;

    explicit FakeServer(Script script) : script_{std::move(script)} {
        rtc::WebSocketServer::Configuration config;
        config.port = 0;
        config.bindAddress = "127.0.0.1";
        server_ = std::make_unique<rtc::WebSocketServer>(config);
        server_->onClient([this](std::shared_ptr<rtc::WebSocket> client) {
            std::weak_ptr<rtc::WebSocket> weak = client;
            client->onOpen([weak] {
                if (const auto socket = weak.lock())
                    socket->send(R"({"v":2,"type":"challenge","data":{"nonce":"n","server_id":"s"}})");
            });
            client->onMessage([](const rtc::binary&) {},
                              [this, weak](const std::string& text) {
                                  const auto socket = weak.lock();
                                  if (socket && text.find("\"hello\"") != std::string::npos)
                                      script_(*socket);
                              });
            const std::lock_guard lock{mutex_};
            clients_.push_back(std::move(client));
        });
    }
    ~FakeServer() {
        server_->stop();
        const std::lock_guard lock{mutex_};
        for (const auto& client : clients_)
            client->resetCallbacks();
    }

    std::string url() const { return "ws://127.0.0.1:" + std::to_string(server_->port()) + "/ws"; }

private:
    Script script_;
    std::unique_ptr<rtc::WebSocketServer> server_;
    std::mutex mutex_;
    std::vector<std::shared_ptr<rtc::WebSocket>> clients_;
};

void say(rtc::WebSocket& socket, const std::string& type, const std::string& data) {
    socket.send(R"({"v":2,"type":")" + type + R"(","data":)" + data + "}");
}

const std::string kWelcome =
    R"({"session_id":1,"server_name":"Test","channels":[{"id":1,"name":"Lobby"}],"users":[]})";

struct Recorder : SessionListener {
    void onWelcome(const ServerState&) override { record([&] { ++welcomes; }); }
    void onError(const std::string& code, const std::string&) override {
        record([&] { errors.push_back(code); });
    }
    void onClosed(const Closed& c) override { record([&] { closed = c; }); }

    template <typename Change>
    void record(Change change) {
        {
            const std::lock_guard lock{mutex};
            change();
        }
        changed.notify_all();
    }
    template <typename Condition>
    bool waitFor(Condition condition) {
        std::unique_lock lock{mutex};
        return changed.wait_for(lock, 10s, condition);
    }

    std::mutex mutex;
    std::condition_variable changed;
    int welcomes = 0;
    std::vector<std::string> errors;
    std::optional<Closed> closed;
};

AudioEngine::Config quiet() {
    AudioEngine::Config config;
    config.processing = {false, false, false};
    return config;
}

Session::Config to(const FakeServer& server) { return {server.url(), "tester", "", false, {}}; }

}  // namespace

TEST_CASE("an answer for voice before the welcome is reported, not a crash") {
    FakeServer server{[](rtc::WebSocket& socket) {
        say(socket, "media_answer", R"({"sdp":"v=0"})");
        say(socket, "welcome", kWelcome);
    }};
    AudioEngine engine{quiet()};
    Recorder recorder;
    Session session{to(server), engine, recorder};
    CHECK(recorder.waitFor([&] { return recorder.welcomes == 1; }));
    CHECK(recorder.errors.size() == 1);
}

TEST_CASE("nonsense from the server is reported, and the session goes on") {
    FakeServer server{[](rtc::WebSocket& socket) {
        socket.send("this is not JSON");
        socket.send(R"({"v":2})");
        say(socket, "welcome", "{}");
        say(socket, "welcome", kWelcome);
        say(socket, "user_joined", R"({"user":5})");
        say(socket, "user_left", R"({"session_id":"Anna"})");
        say(socket, "channel_removed", "[]");
        say(socket, "channel_icon", R"({"icon":"x"})");
        say(socket, "something_new", "{}");
        say(socket, "welcome", kWelcome);
    }};
    AudioEngine engine{quiet()};
    Recorder recorder;
    Session session{to(server), engine, recorder};
    // A second welcome is ignored for the voice connection, but the state is the server's.
    CHECK(recorder.waitFor([&] { return recorder.welcomes == 2 && recorder.errors.size() == 7; }));
    CHECK(!recorder.closed);
}

TEST_CASE("a refusal before the welcome is the reason the connection ends") {
    FakeServer server{[](rtc::WebSocket& socket) {
        say(socket, "error", R"({"code":"banned","message":"go away"})");
        socket.close();
    }};
    AudioEngine engine{quiet()};
    Recorder recorder;
    Session session{to(server), engine, recorder};
    REQUIRE(recorder.waitFor([&] { return recorder.closed.has_value(); }));
    CHECK(recorder.closed->reason == CloseReason::Refused);
    CHECK(recorder.closed->code == "banned");
}

TEST_CASE("another protocol version ends the session") {
    FakeServer server{[](rtc::WebSocket& socket) { socket.send(R"({"v":3,"type":"welcome","data":{}})"); }};
    AudioEngine engine{quiet()};
    Recorder recorder;
    Session session{to(server), engine, recorder};
    REQUIRE(recorder.waitFor([&] { return recorder.closed.has_value(); }));
    CHECK(recorder.closed->reason == CloseReason::ProtocolMismatch);
}

TEST_CASE("ending a session while it sets up its voice connection") {
    FakeServer server{[](rtc::WebSocket& socket) { say(socket, "welcome", kWelcome); }};
    AudioEngine engine{quiet()};
    // At every moment of the setup a little later, to meet it at different points.
    for (int round = 0; round < 30; ++round) {
        Recorder recorder;
        {
            Session session{to(server), engine, recorder};
            std::this_thread::sleep_for(std::chrono::microseconds{round * 300});
        }
    }
    // What counts is that nothing broke down on the way.
    CHECK(true);
}
