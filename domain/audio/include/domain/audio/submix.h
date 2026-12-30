#pragma once

// A bus that carries its own signal (S41): its low-pass, the order submixes fold in, and the audio
// thread's record of one (docs/subsystems/audio.md, "Submixes and the bus low-pass").
//
// A plain bus is a gain on its voices and has nothing an effect could work on. A bus marked
// `BusDesc::submix` holds the sum of what plays on it for a block, in the master's layout; that sum
// goes through the bus's low-pass, then its gain, then into the submix above it or the master.
//
// ---- the low-pass, and why this form ------------------------------------------------------------
//
// The second-order low-pass with no resonance is two integrators in a loop,
//     v1' = w (x - k v1 - v2),   v2' = w v1,   k = sqrt 2,
// whose output v2 answers a tone at u times the corner w with 1 / sqrt(1 + u^4). Each integrator is
// taken by the trapezoidal rule: its output moves by its input now plus its input a frame ago,
// times g, which is half the corner's step a frame. What a frame leaves for the next is one number
// an integrator, its output plus the half step it already owes, s = v + g (its input). Solving the
// two equations of a frame for v1 gives
//     v1 = a (s1 + g (x - s2)),   v2 = s2 + g v1,   s1 <- 2 v1 - s1,   s2 <- 2 v2 - s2,
//     a = 1 / (1 + g (g + k)).
// The rule bends the frequency axis, so g is tan(pi corner / rate), which puts the corner where it
// was asked for: at f the response is 1 / sqrt(1 + (tan(pi f / rate) / tan(pi corner / rate))^4),
// 1 at 0 Hz, -3.01 dB at the corner, 12 dB an octave above it, and nothing at half the rate.
//
// **The states are signals, not products of the coefficients**, so they mean the same under any
// corner, and a corner may move at once with no ramp. From the two lines above,
//     (s1^2 + s2^2) after a frame = before + 4 g v1 (x - k v1),
// whatever g was on the frame before: with x = 0 it cannot grow for any sequence of corners, and
// against a steady input X the same holds of s1^2 + (s2 - X)^2, so a settled level does not move
// when the corner does. A direct-form filter's delays are products of its coefficients, and one
// whose corner is stepped down can ring to several times its input.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/audio/format.h>

#include <span>

namespace engine::audio {

// The corner is held in this range: at its foot the rounding of `a` to f32 already moves the
// damping by 2 parts in 100,000, more as the corner falls, and above its top the tangent runs away
// as the corner nears half the rate.
inline constexpr f32 k_bus_lowpass_min_hz = 20.0f;
inline constexpr f32 k_bus_lowpass_max_hz = 20000.0f;

// The two coefficients above. `g` 0 is no filter.
struct BusLowpass {
  f32 g = 0.0f;
  f32 a = 0.0f;
};

// The low-pass with its -3 dB corner at `corner_hz`, held in the range above. No filter for 0, a
// negative number or something that is not a number. Computed in f64 with `engine::det`, so the
// same bits on every toolchain.
BusLowpass bus_lowpass(f32 corner_hz) noexcept;

// Runs `filter` in place over `frames` frames of `channels` interleaved channels, `s1` and `s2`
// holding one state a channel. Returns whether any state is non-zero after the last frame: while
// none is, silence in is silence out and the caller may skip the filter.
//
// A frame's states are kept only while they are worth carrying, by a rule applied on every frame,
// so where a block ends decides nothing: both go to zero together once both are under 1e-30 (rest:
// a tail that would decay for ever ends), either alone once it is under 1e-34 (so neither is a
// denormal beside the other), and both when either is not a finite number (so a sample that is not
// one spoils its own frame and no later one).
bool bus_lowpass_run(const BusLowpass& filter, f32* samples, u32 channels, u32 frames, f32* s1,
                     f32* s2) noexcept;

// ---- the order submixes fold in -----------------------------------------------------------------

// Bus `from` feeds bus `to`: its signal is added to that bus's, so it must be finished first.
struct BusEdge {
  u8 from = 0;
  u8 to = 0;
};

// The one order in which every bus is finished before a bus it feeds, into `order`: of the buses
// whose feeders are all done, the one with the highest index goes next, which for a tree of parents
// alone is every bus from the last to the first. False, with `order` empty, when the edges make a
// cycle or name a bus outside [0, buses). A pure function of its arguments and nothing about the
// mix; construction only, since it allocates.
//
// It takes edges rather than parents because float addition is not associative: the order decides
// the bytes a mix comes to, and an edge that is not a parent's (a send) has to fit the same rule
// without moving a mix that has none.
bool bus_fold_order(u32 buses, std::span<const BusEdge> edges, Vector<u8>& order);

// ---- why a bus tree was refused -----------------------------------------------------------------

enum class BusFault : u8 {
  None = 0,
  Count,             // no bus, or more than 255
  Parent,            // a parent that is not an earlier bus, or a master that has one
  Cycle,             // buses that feed each other in a circle
  Gain,              // a gain that is negative or not finite
  Mapping,           // a mapping outside the enumeration
  Corner,            // a low-pass corner that is negative or not finite
  LowpassOffSubmix,  // a low-pass on a bus with no signal to run it on
};
const char* bus_fault_name(BusFault fault) noexcept;

// ---- the audio thread's record ------------------------------------------------------------------

inline constexpr u8 k_no_submix = 0xFFu;

// One submix, read and written once a block: 120 bytes in two cache lines, aligned so that no
// record shares a line with its neighbour. Public so the size table can pin it (ADR-0019).
struct alignas(64) Submix {
  // Its gain's ramp (src/decode_ramp.h): where it started, where it is going, and how far it is.
  f32 gain_start = 1.0f;
  f32 gain_target = 1.0f;
  u32 gain_elapsed = 0;
  BusLowpass lowpass;
  f32 s1[k_max_layout_channels] = {};
  f32 s2[k_max_layout_channels] = {};
  u8 bus = 0;
  u8 parent = k_no_submix;  // the submix its signal goes to, or `k_no_submix`: the master's output
  u8 fed = 0;               // something was added to its signal this block
  u8 filter_state = 0;      // at rest, ringing, or about to start (src/mixer.cpp)
};

}  // namespace engine::audio
