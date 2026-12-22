#include <doctest/doctest.h>

#include "core/device_retry.hpp"

using openspeak::DeviceRetry;

TEST_CASE("a device that keeps stopping gets a pause, and never is given up for good") {
    DeviceRetry retry;
    std::int64_t now = 5000;
    CHECK(retry.due(now));
    for (int i = 0; i < 3; ++i)
        CHECK(retry.lost(now += 100));
    CHECK_FALSE(retry.lost(now += 100));
    CHECK_FALSE(retry.due(now + 29'000));
    CHECK(retry.due(now += 30'000));

    // The same again: a longer pause.
    for (int i = 0; i < 3; ++i)
        CHECK(retry.lost(now += 100));
    CHECK_FALSE(retry.lost(now += 100));
    CHECK_FALSE(retry.due(now + 59'000));
    CHECK(retry.due(now += 60'000));

    // Now and then is no reason for one.
    for (int i = 0; i < 10; ++i)
        CHECK(retry.lost(now += 31'000));
}

TEST_CASE("a device that does not open is tried less and less often") {
    DeviceRetry retry;
    std::int64_t now = 0;
    for (const int wait : {3, 6, 12, 24, 48, 60, 60}) {
        retry.failed(now);
        CHECK_FALSE(retry.due(now + wait * 1000 - 1));
        CHECK(retry.due(now += wait * 1000));
    }
    // Plugged in again.
    retry.failed(now);
    retry.absent();
    CHECK(retry.due(now));
    retry.failed(now);
    CHECK(retry.due(now + 3000));
}
