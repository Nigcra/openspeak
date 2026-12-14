#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace openspeak {

/// Follows a key or mouse button globally, so push-to-talk works while another
/// window has the focus. Keys are identified by the operating system's code.
class KeyWatcher {
public:
    /// Whether this platform can do it. If not, watchers never report anything.
    static bool supported();
    /// Understands A-Z, 0-9, F1-F24, mouse4 and mouse5.
    static std::optional<int> codeOf(std::string name);

    /// `changed` is called on a background thread when the key goes down or up.
    KeyWatcher(int code, std::function<void(bool down)> changed);
    ~KeyWatcher();
    KeyWatcher(const KeyWatcher&) = delete;
    KeyWatcher& operator=(const KeyWatcher&) = delete;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace openspeak
