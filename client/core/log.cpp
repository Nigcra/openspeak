#include "core/log.hpp"

#include <memory>
#include <mutex>
#include <utility>

namespace openspeak::log {

namespace {

std::mutex mutex;
std::shared_ptr<const Sink> current;

}  // namespace

void setSink(Sink sink) {
    auto next = sink ? std::make_shared<const Sink>(std::move(sink)) : nullptr;
    const std::lock_guard lock{mutex};
    current = std::move(next);
}

void write(Level level, std::string_view text) {
    std::shared_ptr<const Sink> sink;
    {
        const std::lock_guard lock{mutex};
        sink = current;
    }
    // Outside the lock, so that setting a sink never waits for a slow one. It stays alive while
    // it runs.
    if (sink)
        (*sink)(level, text);
}

}  // namespace openspeak::log
