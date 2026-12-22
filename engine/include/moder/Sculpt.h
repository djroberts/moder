#pragma once

#include "moder/Wavetable.h"

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

// Wave sculpting: shaping a single cycle by character ("moods") and by breeding (mutations and
// crossbreeds) instead of drawing. Everything works on the partial series, so results are always
// band-limited. Offline use only (message / worker threads).
namespace moder {

inline constexpr int kCustomCycleSize = 2048;
inline constexpr int kNumMoods = 6;
// A Custom wavetable has at most this many frames (longer tables are resampled down when sculpted).
inline constexpr int kMaxCustomFrames = 32;

// Each mood is -1..1, 0 leaves the wave alone: Bright, Hollow, Gritty, Warm, Nasal, Fat.
using Moods = std::array<float, kNumMoods>;

Harmonics cycleToHarmonics(const std::vector<float>& cycle);
// Peak-normalised (1.0) unless `normalise` is false; DC removed.
std::vector<float> harmonicsToCycle(const Harmonics& h, int n = kCustomCycleSize, bool normalise = true);

Harmonics applyMoods(const Harmonics& base, const Moods& moods);

// Where a string is plucked: partial k is scaled by |sin(pi k position)| (position 0..1 along the string),
// blended in by `amount`. Plucking near an end is thin and bright, in the middle it is mellow.
Harmonics pluck(const Harmonics& base, float position, float amount);

// A random variation of `base`. wildness 0..1: how many and how strong the changes are.
Harmonics mutate(const Harmonics& base, std::uint32_t seed, float wildness);

// A child that takes bands of partials from either parent.
Harmonics crossBreed(const Harmonics& a, const Harmonics& b, std::uint32_t seed);

// A wavetable (named "Custom") for the audio engine: one frame per entry, each normalised to peak 1.
std::shared_ptr<Wavetable> buildCustomTable(const std::vector<Harmonics>& frames);
std::shared_ptr<Wavetable> buildCustomTable(const Harmonics& h);   // one frame

// n frames morphing through the keys in order (linear blend of the partials between neighbours).
std::vector<Harmonics> morphPath(const std::vector<Harmonics>& keys, int n);

} // namespace moder
