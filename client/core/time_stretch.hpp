#pragma once

#include <cstddef>
#include <span>

namespace openspeak {

/// Shortens a frame without changing its pitch by fading out one or more periods
/// of the voice. Works in place and returns the new length, which is the old one if
/// the signal offers no inaudible place to cut.
std::size_t shorten(std::span<float> pcm);

}  // namespace openspeak
