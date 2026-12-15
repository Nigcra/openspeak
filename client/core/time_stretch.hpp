#pragma once

#include <cstddef>
#include <span>

namespace openspeak {

/// Shortens a frame without changing its pitch by fading out one or more periods
/// of the voice. Works in place and returns the new length in samples, which is the old one
/// if the signal offers no inaudible place to cut. With more than one channel, the samples are
/// interleaved, and all channels are cut at the same place.
std::size_t shorten(std::span<float> pcm, std::size_t channels = 1);

}  // namespace openspeak
