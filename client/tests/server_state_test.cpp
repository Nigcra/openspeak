#include <doctest/doctest.h>

#include "core/session.hpp"

using openspeak::ServerState;

TEST_CASE("every channel is in exactly one place") {
    ServerState server;
    const auto add = [&](std::uint32_t id, std::optional<std::uint32_t> parent) {
        server.channels[id] = {"x", false, parent};
    };
    using List = std::vector<std::uint32_t>;
    add(1, {});
    add(2, 5);  // The parent comes later.
    add(3, 2);
    add(5, {});
    CHECK(server.channelsIn({}) == List{1, 5});
    CHECK(server.channelsIn(5) == List{2});
    CHECK(server.channelsIn(2) == List{3});

    add(6, 99);  // Does not exist.
    add(7, 6);
    CHECK(server.channelsIn({}) == List{1, 5, 6});
    CHECK(server.channelsIn(6) == List{7});

    add(5, 3);  // A loop of 5, 2 and 3.
    CHECK(server.channelsIn({}) == List{1, 2, 3, 5, 6});
    CHECK(server.channelsIn(5).empty());
}
