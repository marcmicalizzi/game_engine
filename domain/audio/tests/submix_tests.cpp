// Buses that carry their own signal, their low-pass and the order they fold in (submix.h;
// docs/subsystems/audio.md, "Submixes and the bus low-pass"; S41). `render()` pulls the mix into
// the test's own buffer and no device is opened.
//
// Two kinds of case. The low-pass and the fold order are functions, and are held here directly: the
// response against its formula, a corner that steps, rest, a sample that is not a number, the
// lanes, the order and its refusals. The mixer is held to using them rightly: where a voice's
// signal goes, what a submix's gain is applied to and how it ramps, what a filter touches, and what
// is refused.
#include "audio_test_support.h"

#include <domain/audio/audio.h>

#include <doctest/doctest.h>

#include <cmath>
#include <complex>
#include <iterator>
#include <limits>
#include <string_view>

using namespace engine;
using namespace engine::audio;
using namespace engine::audio::test;

namespace {

constexpr ChannelMapping k_front = ChannelMapping::FrontPair;
constexpr u8 k_bus_steps = 5;  // the sixth bus of the trees below, under sfx

// master <- {music (2D), sfx (a submix) <- steps (a submix), voice, ambient}, all at unity.
constexpr BusDesc k_nested[] = {
    {"master", k_no_parent, 1.0f, false, k_front, false, 0.0f},
    {"music", k_bus_master, 1.0f, true, k_front, false, 0.0f},
    {"sfx", k_bus_master, 1.0f, false, k_front, true, 0.0f},
    {"voice", k_bus_master, 1.0f, false, k_front, false, 0.0f},
    {"ambient", k_bus_master, 1.0f, false, k_front, false, 0.0f},
    {"steps", k_bus_sfx, 1.0f, false, k_front, true, 0.0f},
};

struct Rig {
  ClipStore clips;
  Mixer mixer;

  explicit Rig(const MixerConfig& config = {}) : mixer(clips, config) {}

  ClipHandle add(std::span<const f32> pcm, u8 channels = 1) {
    const Id128 key = clip_key(
        std::span<const u8>(reinterpret_cast<const u8*>(pcm.data()), pcm.size() * sizeof(f32)));
    return clips.add_pcm(key, pcm, channels);
  }

  Vector<f32> render(u32 frames) {
    Vector<f32> out;
    out.resize_exact(frames * mixer.channels());
    mixer.render(out.data(), frames);
    return out;
  }
};

MixerConfig with_buses(std::span<const BusDesc> buses, u32 ramp_frames = 480) {
  MixerConfig config;
  config.voices = 8;
  config.ramp_frames = ramp_frames;
  config.limiter = LimiterMode::Off;
  config.buses = buses;
  return config;
}

// A mono 2D source mapped straight onto layout channel 0 at its level: what channel 0 carries is
// the clip times the gains on its path, with no pan law in between.
PlayParams direct(ClipHandle clip, u8 bus, bool loop = true) {
  PlayParams play;
  play.clip = clip;
  play.bus = bus;
  play.loop = loop;
  play.source.flags = k_source_2d;
  play.source.mapping = ChannelMapping::Direct;
  return play;
}

Vector<f32> constant(u32 frames, f32 value) {
  Vector<f32> out;
  out.resize_exact(frames, value);
  return out;
}

// Channel 0 of an interleaved stereo mix.
Vector<f32> left(std::span<const f32> mix) {
  Vector<f32> out;
  for (usize i = 0; i < mix.size(); i += 2)
    out.push_back(mix[i]);
  return out;
}

u32 not_equal_to(std::span<const f32> samples, f32 value) {
  u32 differ = 0;
  for (const f32 x : samples)
    differ += x == value ? 0u : 1u;
  return differ;
}

// tan(pi hz / rate) / tan(pi corner / rate): how far above its corner the filter takes `hz` to be.
f64 warped_ratio(f64 corner_hz, f64 hz) {
  const f64 rate = static_cast<f64>(k_sample_rate);
  return std::tan(k_pi_d * hz / rate) / std::tan(k_pi_d * corner_hz / rate);
}

// Ramp frame k (from 1) of a change from `from` to `to` over `ramp` frames, in the kernel's own
// arithmetic; the target itself from frame `ramp` on.
f32 ramp_at(f32 from, f32 to, u32 k, u32 ramp) {
  return k >= ramp ? to : from + (to - from) / static_cast<f32>(ramp) * static_cast<f32>(k);
}

}  // namespace

// ---- where a signal goes ------------------------------------------------------------------------

TEST_CASE("the default tree has no submix and a configured one says which buses are") {
  Rig plain;
  CHECK(plain.mixer.submix_count() == 0u);
  for (u8 b = 0; b < 5; ++b)
    CHECK_FALSE(plain.mixer.bus_is_submix(b));
  CHECK_FALSE(plain.mixer.bus_is_submix(200));

  Rig nested(with_buses(k_nested));
  CHECK(nested.mixer.bus_count() == 6u);
  CHECK(nested.mixer.submix_count() == 2u);
  CHECK(nested.mixer.bus_is_submix(k_bus_sfx));
  CHECK(nested.mixer.bus_is_submix(k_bus_steps));
  CHECK_FALSE(nested.mixer.bus_is_submix(k_bus_master));
  CHECK_FALSE(nested.mixer.bus_is_submix(k_bus_music));
}

// A submix at unity with no filter adds x * 1 to zeros, so one voice through two of them is the
// bytes it mixes to with none: at a pitch, from a position, through a change of level ramping and a
// stop, over calls longer than a block. Red when a submix's signal is not cleared, is folded twice
// or not at all, or starts anywhere but at its gain.
TEST_CASE("a voice through submixes at unity is the same bytes as the same voice with none") {
  const Vector<f32> tone = exact_sine(4800, 48, 0.5f);
  Vector<f32> runs[2];
  for (u32 pass = 0; pass < 2; ++pass) {
    Rig rig(pass == 0 ? with_buses({}) : with_buses(k_nested));
    PlayParams p;
    p.clip = rig.add(tone);
    p.loop = true;
    p.pitch = 1.37f;
    p.bus = pass == 0 ? k_bus_sfx : k_bus_steps;
    p.source.position = Vec3{2.0f, 0.0f, -3.0f};
    p.source.max_distance = 40.0f;
    const VoiceHandle voice = rig.mixer.play(p);
    REQUIRE_FALSE(voice.is_null());
    for (u32 block = 0; block < 12; ++block) {
      rig.mixer.update();
      if (block == 3) {
        VoiceParams v;
        v.gain = 0.4f;
        v.pitch = 0.9f;
        v.loop = true;
        v.bus = p.bus;
        rig.mixer.set_params(voice, v);
      }
      if (block == 8) rig.mixer.stop(voice);
      const Vector<f32> out = rig.render(block % 2u == 0 ? 480u : 1500u);
      runs[pass].append(std::span<const f32>(out.data(), out.size()));
    }
    CHECK(rig.mixer.stats().stale_commands == 0u);
  }
  f32 peak = 0.0f;
  for (const f32 x : runs[0])
    peak = std::fabs(x) > peak ? std::fabs(x) : peak;
  REQUIRE(peak > 0.05f);  // it sounded
  CHECK(runs[0] == runs[1]);
}

// Every gain is a power of two, so every product is exact and the comparison is bit for bit: a
// submix's gain multiplies its signal, a child's and its parent's compose, a plain bus above a
// submix is a factor of the submix's signal, and one under it a factor of its voices' levels. Red
// when a gain is applied twice (to the voice and to the signal) or lost.
TEST_CASE("a submix's gain is applied to its signal and composes down the tree") {
  constexpr u8 k_bus_under = 6;
  constexpr BusDesc tree[] = {
      {"master", k_no_parent, 0.5f, false, k_front, false, 0.0f},
      {"music", k_bus_master, 1.0f, true, k_front, false, 0.0f},
      {"sfx", k_bus_master, 0.5f, false, k_front, true, 0.0f},
      {"voice", k_bus_master, 1.0f, false, k_front, false, 0.0f},
      {"ambient", k_bus_master, 1.0f, false, k_front, false, 0.0f},
      {"steps", k_bus_sfx, 0.25f, false, k_front, true, 0.0f},
      {"under", k_bus_sfx, 0.5f, false, k_front, false, 0.0f},
  };
  const Vector<f32> tone = exact_sine(4800, 48, 0.5f);
  PlayParams p;
  p.loop = true;
  p.source.position = Vec3{-1.0f, 0.0f, -2.0f};
  Rig reference;
  p.clip = reference.add(tone);
  p.bus = k_bus_voice;
  REQUIRE_FALSE(reference.mixer.play(p).is_null());
  const Vector<f32> expected = reference.render(960);
  constexpr u8 buses[] = {k_bus_sfx, k_bus_steps, k_bus_under, k_bus_voice};
  constexpr f32 factors[] = {0.25f, 0.0625f, 0.125f, 0.5f};
  for (u32 c = 0; c < std::size(buses); ++c) {
    CAPTURE(static_cast<u32>(buses[c]));
    Rig rig(with_buses(tree));
    p.clip = rig.add(tone);
    p.bus = buses[c];
    REQUIRE_FALSE(rig.mixer.play(p).is_null());
    const Vector<f32> out = rig.render(960);
    REQUIRE(out.size() == expected.size());
    u32 differ = 0;
    for (u32 i = 0; i < out.size(); ++i)
      differ += out[i] == expected[i] * factors[c] ? 0u : 1u;
    CHECK(differ == 0u);
  }
}

// A voice's own level ramps wherever it goes, but the gain of the submix it goes to is that
// signal's, already where it is: moving a voice between submixes of different gains is a step in
// level. Stated by the page as it is; a caller that wants none fades the voice.
TEST_CASE("a voice moved to another submix takes that submix's gain at once") {
  constexpr u8 k_bus_quiet = 2;
  constexpr BusDesc tree[] = {
      {"master", k_no_parent, 1.0f, false, k_front, false, 0.0f},
      {"loud", k_bus_master, 1.0f, false, k_front, true, 0.0f},
      {"quiet", k_bus_master, 0.25f, false, k_front, true, 0.0f},
  };
  Rig rig(with_buses(tree));
  const Vector<f32> ones = constant(4800, 1.0f);
  const VoiceHandle voice = rig.mixer.play(direct(rig.add(ones), 1));
  REQUIRE_FALSE(voice.is_null());
  REQUIRE(not_equal_to(left(rig.render(480)), 1.0f) == 0u);
  VoiceParams v;
  v.bus = k_bus_quiet;
  v.loop = true;
  REQUIRE(rig.mixer.set_params(voice, v));
  CHECK(not_equal_to(left(rig.render(480)), 0.25f) == 0u);
}

// The master's output is a signal like any other, so leaving a plain bus for a submix is the same
// step: the plain bus's 0.5 is in the voice's own level, which ramps from there to 1, while the
// submix's 0.5 is on its signal from the first frame. The level goes 0.5, a quarter, and back to
// 0.5. Red when the submix's gain is ramped in for the voice or left out of its signal.
TEST_CASE("a voice moved from a plain bus to a submix dips and comes back over its ramp") {
  constexpr u8 k_bus_carried = 2;
  constexpr BusDesc tree[] = {
      {"master", k_no_parent, 1.0f, false, k_front, false, 0.0f},
      {"plain", k_bus_master, 0.5f, false, k_front, false, 0.0f},
      {"carried", k_bus_master, 0.5f, false, k_front, true, 0.0f},
  };
  constexpr u32 k_ramp = 480;
  Rig rig(with_buses(tree, k_ramp));
  const Vector<f32> ones = constant(4800, 1.0f);
  const VoiceHandle voice = rig.mixer.play(direct(rig.add(ones), 1));
  REQUIRE_FALSE(voice.is_null());
  REQUIRE(not_equal_to(left(rig.render(480)), 0.5f) == 0u);
  VoiceParams v;
  v.bus = k_bus_carried;
  v.loop = true;
  REQUIRE(rig.mixer.set_params(voice, v));
  const Vector<f32> after = left(rig.render(2u * k_ramp));
  REQUIRE(after.size() == 2u * k_ramp);
  CHECK(after[0] > 0.25f);
  CHECK(after[0] < 0.251f);  // one frame of the ramp: 0.25 + 0.25 / 480
  u32 falls = 0;
  for (u32 k = 1; k < k_ramp; ++k)
    falls += after[k] < after[k - 1] ? 1u : 0u;
  CHECK(falls == 0u);
  CHECK(not_equal_to(std::span<const f32>(after.data() + k_ramp, k_ramp), 0.5f) == 0u);
}

// ---- a submix's gain ----------------------------------------------------------------------------

namespace {

// The gain of the sfx submix on every frame of a session, seen through a clip of ones: the gain of
// `bus` is set to `first` before frame 0 and to `second` before frame `second_at` (never, when that
// is past the end), in calls of `call` frames.
Vector<f32> gain_trace(u32 call, u32 ramp, f32 first, u32 second_at, f32 second, u32 total,
                       u8 bus = k_bus_sfx) {
  Rig rig(with_buses(k_nested, ramp));
  const Vector<f32> ones = constant(4800, 1.0f);
  REQUIRE_FALSE(rig.mixer.play(direct(rig.add(ones), k_bus_sfx)).is_null());
  // One call first: the submix sits at its configured gain and is not on a ramp to it.
  REQUIRE(not_equal_to(left(rig.render(call)), 1.0f) == 0u);
  REQUIRE(rig.mixer.set_bus_gain(bus, first));
  Vector<f32> trace;
  for (u32 done = 0; done < total;) {
    if (done == second_at) REQUIRE(rig.mixer.set_bus_gain(bus, second));
    u32 n = call < total - done ? call : total - done;
    if (done < second_at && second_at - done < n) n = second_at - done;
    const Vector<f32> out = left(rig.render(n));
    trace.append(std::span<const f32>(out.data(), out.size()));
    done += n;
  }
  return trace;
}

}  // namespace

// The decode stage's ramp, frame for frame, on a submix's own gain: frame k after the change is at
// start + (target - start) / ramp * k, the target itself from frame `ramp`, and a change that
// arrives in the middle starts from where the gain had got to. Red when the ramp is a share of the
// call, starts a frame early or late, or restarts at the old target.
TEST_CASE("a submix's gain ramps in the mixer's fixed time whatever the calls' sizes") {
  constexpr u32 k_ramp = 480;
  constexpr u32 k_total = 1500;
  for (const u32 call : {64u, 256u, 480u, 1000u, 4096u}) {
    CAPTURE(call);
    const Vector<f32> once = gain_trace(call, k_ramp, 0.25f, k_total, 0.0f, k_total);
    REQUIRE(once.size() == k_total);
    u32 differ = 0;
    for (u32 i = 0; i < k_total; ++i)
      differ += once[i] == ramp_at(1.0f, 0.25f, i + 1u, k_ramp) ? 0u : 1u;
    CHECK(differ == 0u);
    CHECK(once[k_ramp - 2u] != 0.25f);
    CHECK(once[k_ramp - 1u] == 0.25f);

    // A second change 100 frames into the first.
    const Vector<f32> twice = gain_trace(call, k_ramp, 0.25f, 100, 0.75f, k_total);
    REQUIRE(twice.size() == k_total);
    const f32 from = ramp_at(1.0f, 0.25f, 100, k_ramp);
    differ = 0;
    for (u32 i = 0; i < 100u; ++i)
      differ += twice[i] == ramp_at(1.0f, 0.25f, i + 1u, k_ramp) ? 0u : 1u;
    for (u32 i = 100; i < k_total; ++i)
      differ += twice[i] == ramp_at(from, 0.75f, i - 99u, k_ramp) ? 0u : 1u;
    CHECK(differ == 0u);
    // The plain master above the submix is a factor of its signal: the same ramp, the same frames.
    CHECK(gain_trace(call, k_ramp, 0.25f, 100, 0.75f, k_total, k_bus_master) == twice);
  }
}

// A submix nothing plays on, or one muted, is skipped, but its clocks are not: a gain set in the
// silence has arrived when a voice starts, and a low-pass under a muted gain is where it would have
// been when the gain comes back. Red when the skip leaves the ramp or the filter standing.
TEST_CASE("a submix's ramp and low-pass run on while it is silent or muted") {
  {
    Rig rig(with_buses(k_nested));
    REQUIRE(rig.mixer.set_bus_gain(k_bus_sfx, 0.25f));
    rig.render(480);
    const Vector<f32> ones = constant(4800, 1.0f);
    REQUIRE_FALSE(rig.mixer.play(direct(rig.add(ones), k_bus_sfx)).is_null());
    CHECK(not_equal_to(left(rig.render(480)), 0.25f) == 0u);
  }
  const Vector<f32> hiss = lcg_noise(4800, 9, 0.3f);
  Vector<f32> runs[2];
  for (u32 pass = 0; pass < 2; ++pass) {
    Rig rig(with_buses(k_nested));
    REQUIRE(rig.mixer.set_bus_lowpass(k_bus_sfx, 300.0f));
    REQUIRE_FALSE(rig.mixer.play(direct(rig.add(hiss), k_bus_sfx)).is_null());
    rig.render(480);
    if (pass == 1) rig.mixer.set_bus_gain(k_bus_sfx, 0.0f);
    rig.render(480);
    const Vector<f32> muted = rig.render(960);
    if (pass == 1) CHECK(not_equal_to({muted.data(), muted.size()}, 0.0f) == 0u);
    rig.mixer.set_bus_gain(k_bus_sfx, 1.0f);
    rig.render(480);
    runs[pass] = rig.render(960);
  }
  REQUIRE(not_equal_to({runs[0].data(), runs[0].size()}, 0.0f) > 900u);  // it sounds
  CHECK(runs[0] == runs[1]);
}

// ---- the low-pass -------------------------------------------------------------------------------

// The transform of what the filter answers one sample with is its response, and the response has a
// formula (submix.h): 1 / sqrt(1 + u^4), u the ratio of the warped frequencies. The bound is the
// coefficients' rounding: `a` to f32 moves the damping by up to 3e-8 / g, 2.3e-5 of 1.41 at 20 Hz
// where g is 1.3e-3, and the height at the corner is one over the damping, so 1.2e-5 there; the
// recursion's own f32 rounding is smaller. By arithmetic the largest difference below is 7e-6, at
// 20 Hz.
TEST_CASE("the bus low-pass answers every frequency as its formula says") {
  for (const f32 corner : {20.0f, 100.0f, 1000.0f, 5000.0f, 20000.0f}) {
    CAPTURE(corner);
    const f64 corner_hz = static_cast<f64>(corner);
    // Long enough that what is left out is under 1e-12 of it: 0.34 s at 20 Hz.
    Vector<f32> answer = constant(corner < 100.0f ? 16384u : 4096u, 0.0f);
    answer[0] = 1.0f;
    f32 s1[1] = {0.0f};
    f32 s2[1] = {0.0f};
    bus_lowpass_run(bus_lowpass(corner), answer.data(), 1, answer.size(), s1, s2);
    for (const f64 factor : {0.0, 0.25, 0.5, 1.0, 2.0, 4.0}) {
      const f64 hz = corner_hz * factor;
      if (hz > 23000.0) continue;
      CAPTURE(hz);
      const f64 w = 2.0 * k_pi_d * hz / static_cast<f64>(k_sample_rate);
      f64 re = 0.0;
      f64 im = 0.0;
      for (u32 i = 0; i < answer.size(); ++i) {
        re += static_cast<f64>(answer[i]) * std::cos(w * static_cast<f64>(i));
        im -= static_cast<f64>(answer[i]) * std::sin(w * static_cast<f64>(i));
      }
      const f64 u = warped_ratio(corner_hz, hz);
      const f64 want = 1.0 / std::sqrt(1.0 + u * u * u * u);
      CHECK(std::fabs(std::sqrt(re * re + im * im) - want) < 2.0e-5);
    }
    // Half the rate: the terms alternate in sign, and nothing passes.
    f64 alternating = 0.0;
    for (u32 i = 0; i < answer.size(); ++i)
      alternating += i % 2u == 0 ? static_cast<f64>(answer[i]) : -static_cast<f64>(answer[i]);
    CHECK(std::fabs(alternating) < 1.0e-6);
  }

  // The corner is held in its range, and no corner is no filter.
  const auto same = [](const BusLowpass& one, const BusLowpass& other) {
    return one.g == other.g && one.a == other.a;
  };
  CHECK(same(bus_lowpass(1.0f), bus_lowpass(k_bus_lowpass_min_hz)));
  CHECK(same(bus_lowpass(1.0e9f), bus_lowpass(k_bus_lowpass_max_hz)));
  CHECK_FALSE(same(bus_lowpass(300.0f), bus_lowpass(301.0f)));
  CHECK(bus_lowpass(0.0f).g == 0.0f);
  CHECK(bus_lowpass(-300.0f).g == 0.0f);
  CHECK(bus_lowpass(std::numeric_limits<f32>::quiet_NaN()).g == 0.0f);
  CHECK(bus_lowpass(std::numeric_limits<f32>::infinity()).g == 0.0f);
}

// A corner may step by any amount at once. The bound is the filter's energy argument (submix.h):
// what the new filter puts out is its own steady answer to the tone plus what is left of the
// difference between the two filters' states at the step, and that difference can only shrink. For
// a tone of amplitude A at w a frame, r the ratio of its warped frequency to the corner's,
//     H = 1 / (1 - r^2 + j k r),   the first integrator's output j r H,
// and a state is its integrator's output a half frame on, over cos(w / 2); so
//     peak <= A |H_new| + A |(j r H, H)_old - (j r H, H)_new| / cos(w / 2).
//
// The step that matters is a muffle: 8 kHz to 300 Hz under a 100 Hz tone at 0.5. By arithmetic the
// bound is 0.780 and the worst of sixteen phases reaches 0.500. A direct-form filter of the same
// response, its coefficients stepped and its delays kept, reaches 4.71 (nine times the tone), and
// under a steady 0.5 stepped from 20 kHz to 20 Hz it reaches 45.7; here a steady level does not
// move at all.
TEST_CASE("a corner that steps does not ring and leaves a steady level where it is") {
  constexpr u32 k_period = 480;  // 100 Hz
  constexpr f64 k_amplitude = 0.5;
  constexpr u32 k_settle = 1440;
  constexpr u32 k_after = 2400;
  constexpr f32 steps[][2] = {{8000.0f, 300.0f}, {20000.0f, 500.0f}, {300.0f, 8000.0f}};
  const f64 w = 2.0 * k_pi_d / static_cast<f64>(k_period);
  const Vector<f32> tone = reference_sine(k_settle + k_period + k_after, 100.0, k_amplitude);
  for (const auto& step : steps) {
    CAPTURE(step[0]);
    CAPTURE(step[1]);
    std::complex<f64> h[2];
    std::complex<f64> first[2];
    for (u32 side = 0; side < 2; ++side) {
      const f64 r = warped_ratio(static_cast<f64>(step[side]), 100.0);
      h[side] = 1.0 / std::complex<f64>(1.0 - r * r, std::sqrt(2.0) * r);
      first[side] = std::complex<f64>(0.0, r) * h[side];
    }
    const f64 apart = std::sqrt(std::norm(h[0] - h[1]) + std::norm(first[0] - first[1]));
    const f64 bound = k_amplitude * (std::abs(h[1]) + apart / std::cos(w / 2.0));
    REQUIRE(bound < 0.8);

    f64 worst = 0.0;
    for (u32 phase = 0; phase < 16; ++phase) {
      Vector<f32> signal = tone;
      const u32 at = k_settle + k_period * phase / 16u;
      f32 s1[1] = {0.0f};
      f32 s2[1] = {0.0f};
      bus_lowpass_run(bus_lowpass(step[0]), signal.data(), 1, at, s1, s2);
      bus_lowpass_run(bus_lowpass(step[1]), signal.data() + at, 1, k_after, s1, s2);
      for (u32 i = at; i < at + k_after; ++i) {
        const f64 x = std::fabs(static_cast<f64>(signal[i]));
        worst = x > worst ? x : worst;
      }
    }
    MESSAGE(step[0] << " to " << step[1] << " Hz: peak " << worst << ", bound " << bound);
    REQUIRE(worst > 0.4);  // the tone went through
    CHECK(worst <= bound + 1.0e-6);
  }

  for (const f32 level : {0.5f, 0.3f}) {
    CAPTURE(level);
    Vector<f32> held = constant(480u + 9600u, level);
    f32 s1[1] = {0.0f};
    f32 s2[1] = {0.0f};
    bus_lowpass_run(bus_lowpass(20000.0f), held.data(), 1, 480, s1, s2);
    REQUIRE(held[479] == level);  // settled
    bus_lowpass_run(bus_lowpass(20.0f), held.data() + 480, 1, 9600, s1, s2);
    CHECK(not_equal_to({held.data() + 480, 9600}, level) == 0u);
  }
}

// The channels go through in lanes, by fours and a pair or one, and in calls of any size: each
// channel is the bytes it is alone and in one call. Red when a lane reads its neighbour's state or
// a channel is left out, at any layout's width and at one no layout has.
TEST_CASE("the bus low-pass gives a channel the same bytes in any company and any calls") {
  constexpr u32 k_frames = 600;
  constexpr u32 k_calls[] = {1, 7, 64, 128, 400};  // 600 together
  const BusLowpass filter = bus_lowpass(700.0f);
  const Vector<f32> noise = lcg_noise(k_frames * k_max_layout_channels, 21, 0.4f);
  for (const u32 channels : {1u, 2u, 3u, 4u, 6u, 8u, 12u}) {
    CAPTURE(channels);
    Vector<f32> together;
    together.append(std::span<const f32>(noise.data(), k_frames * channels));
    f32 s1[k_max_layout_channels] = {};
    f32 s2[k_max_layout_channels] = {};
    u32 done = 0;
    for (const u32 n : k_calls) {
      bus_lowpass_run(filter, together.data() + done * channels, channels, n, s1, s2);
      done += n;
    }
    REQUIRE(done == k_frames);
    u32 differ = 0;
    for (u32 c = 0; c < channels; ++c) {
      Vector<f32> alone;
      for (u32 i = 0; i < k_frames; ++i)
        alone.push_back(noise[i * channels + c]);
      f32 one1[1] = {0.0f};
      f32 one2[1] = {0.0f};
      bus_lowpass_run(filter, alone.data(), 1, k_frames, one1, one2);
      for (u32 i = 0; i < k_frames; ++i)
        differ += alone[i] == together[i * channels + c] ? 0u : 1u;
      differ += one1[0] == s1[c] && one2[0] == s2[c] ? 0u : 1u;
    }
    CHECK(differ == 0u);
  }
}

// In exact arithmetic a tail decays for ever, through the denormals and very slowly on a machine.
// Here it ends: by arithmetic 37,000 frames after a 0.5 at a 20 Hz corner. Red when the two states
// are taken to rest each on its own at one threshold, which leaves the slow one hanging above it.
TEST_CASE("a low-pass comes to rest and its states are never denormal") {
  for (const f32 corner : {20.0f, 200.0f, 1000.0f, 20000.0f}) {
    CAPTURE(corner);
    const BusLowpass filter = bus_lowpass(corner);
    f32 s1[1] = {0.0f};
    f32 s2[1] = {0.0f};
    Vector<f32> burst = constant(480, 0.5f);
    REQUIRE(bus_lowpass_run(filter, burst.data(), 1, 480, s1, s2));
    u32 frames = 0;
    bool ringing = true;
    u32 small = 0;
    while (ringing && frames < 60000u) {
      f32 silence[1] = {0.0f};
      ringing = bus_lowpass_run(filter, silence, 1, 1, s1, s2);
      small += s1[0] != 0.0f && std::fabs(s1[0]) < 1.0e-34f ? 1u : 0u;
      small += s2[0] != 0.0f && std::fabs(s2[0]) < 1.0e-34f ? 1u : 0u;
      ++frames;
    }
    MESSAGE(corner << " Hz: at rest after " << frames << " frames");
    CHECK_FALSE(ringing);
    CHECK(small == 0u);
    CHECK(s1[0] == 0.0f);
    CHECK(s2[0] == 0.0f);
  }
  // Under a level that holds, the first integrator has nothing left to do and says so exactly.
  Vector<f32> held = constant(4800, 0.3f);
  f32 s1[1] = {0.0f};
  f32 s2[1] = {0.0f};
  bus_lowpass_run(bus_lowpass(20000.0f), held.data(), 1, 4800, s1, s2);
  CHECK(s1[0] == 0.0f);
  CHECK(s2[0] == 0.3f);
}

// What keeps such a sample out of a clip is another door (roadmap S149); this is what a bus does if
// one gets past it: the frame is lost, the bus is not, and the channel beside it never knew.
TEST_CASE("a sample that is not a number costs a low-pass its own frame and no later one") {
  constexpr u32 k_frames = 480;
  constexpr u32 k_bad = 100;
  const BusLowpass filter = bus_lowpass(500.0f);
  const Vector<f32> noise = lcg_noise(k_frames * 2u, 13, 0.4f);
  for (const f32 bad :
       {std::numeric_limits<f32>::quiet_NaN(), std::numeric_limits<f32>::infinity(),
        -std::numeric_limits<f32>::infinity()}) {
    Vector<f32> runs[3];
    for (u32 pass = 0; pass < 3; ++pass) {
      runs[pass] = noise;
      if (pass != 0) runs[pass][k_bad * 2u] = bad;
      f32 s1[2] = {0.0f, 0.0f};
      f32 s2[2] = {0.0f, 0.0f};
      const u32 call = pass == 2 ? 7u : k_frames;
      for (u32 done = 0; done < k_frames;) {
        const u32 n = k_frames - done < call ? k_frames - done : call;
        bus_lowpass_run(filter, runs[pass].data() + done * 2u, 2, n, s1, s2);
        done += n;
      }
      for (u32 c = 0; c < 2; ++c) {
        CHECK(std::isfinite(s1[c]));
        CHECK(std::isfinite(s2[c]));
      }
    }
    CHECK_FALSE(std::isfinite(runs[1][k_bad * 2u]));
    u32 lost = 0;
    u32 beside = 0;
    u32 calls = 0;
    for (u32 i = 0; i < k_frames; ++i) {
      lost += std::isfinite(runs[1][i * 2u]) ? 0u : 1u;
      beside += runs[1][i * 2u + 1u] == runs[0][i * 2u + 1u] ? 0u : 1u;
      calls += i == k_bad || runs[1][i * 2u] == runs[2][i * 2u] ? 0u : 1u;
    }
    CHECK(lost == 1u);
    CHECK(beside == 0u);
    CHECK(calls == 0u);
  }
}

// ---- the low-pass in the mixer ------------------------------------------------------------------

// The whole mix through a filter on the master, against `bus_lowpass_run` by hand over the same
// session's unfiltered mix: its states carried across calls, kept when the corner moves, dropped
// when it is taken off, and started at the signal's level when it is put back.
TEST_CASE("a low-pass on the master is moved and removed and put back as a run by hand is") {
  constexpr BusDesc tree[] = {
      {"master", k_no_parent, 1.0f, false, k_front, true, 0.0f},
      {"music", k_bus_master, 1.0f, true, k_front, false, 0.0f},
      {"sfx", k_bus_master, 1.0f, false, k_front, false, 0.0f},
  };
  const Vector<f32> tone = exact_sine(4800, 48, 0.3f);
  const Vector<f32> hiss = lcg_noise(6000, 11, 0.2f);
  const Vector<f32> pad = lcg_noise(8000, 3, 0.1f);
  constexpr u32 k_calls[] = {480, 37, 1500, 480, 480, 200, 480, 480};
  constexpr f32 k_corners[] = {0.0f, 1000.0f, 1000.0f, 4000.0f, 4000.0f, 0.0f, 300.0f, 300.0f};
  static_assert(std::size(k_calls) == std::size(k_corners));
  Vector<f32> runs[2];
  for (u32 pass = 0; pass < 2; ++pass) {
    Rig rig(pass == 0 ? with_buses({}) : with_buses(tree));
    PlayParams p;
    p.clip = rig.add(tone);
    p.loop = true;
    p.pitch = 1.21f;
    p.source.position = Vec3{3.0f, 0.0f, -1.0f};
    REQUIRE_FALSE(rig.mixer.play(p).is_null());
    p = PlayParams{};
    p.clip = rig.add(hiss);
    p.loop = true;
    p.source.position = Vec3{-2.0f, 0.0f, -2.0f};
    REQUIRE_FALSE(rig.mixer.play(p).is_null());
    p = PlayParams{};
    p.clip = rig.add(pad, 2);
    p.loop = true;
    p.bus = k_bus_music;
    p.pan = 0.3f;
    REQUIRE_FALSE(rig.mixer.play(p).is_null());
    for (u32 c = 0; c < std::size(k_calls); ++c) {
      rig.mixer.update();
      if (pass == 1) REQUIRE(rig.mixer.set_bus_lowpass(k_bus_master, k_corners[c]));
      const Vector<f32> out = rig.render(k_calls[c]);
      runs[pass].append(std::span<const f32>(out.data(), out.size()));
    }
    CHECK(rig.mixer.stats().clipped_samples == 0u);
    CHECK(rig.mixer.stats().stale_commands == 0u);
    if (pass == 1) CHECK(rig.mixer.control_stats().bus_lowpasses == std::size(k_calls));
  }
  Vector<f32> expected = runs[0];
  f32 s1[2] = {0.0f, 0.0f};
  f32 s2[2] = {0.0f, 0.0f};
  bool was_on = false;
  u32 first = 0;
  for (u32 c = 0; c < std::size(k_calls); ++c) {
    f32* at = expected.data() + first * 2u;
    const bool on = k_corners[c] != 0.0f;
    if (on && !was_on) {
      for (u32 ch = 0; ch < 2; ++ch) {
        s1[ch] = 0.0f;
        s2[ch] = at[ch];
      }
    }
    if (on) bus_lowpass_run(bus_lowpass(k_corners[c]), at, 2, k_calls[c], s1, s2);
    was_on = on;
    first += k_calls[c];
  }
  REQUIRE(runs[1].size() == expected.size());
  CHECK(runs[1] == expected);
  CHECK(runs[1] != runs[0]);
}

// A low-pass on one submix, set in the tree, beside a plain bus: the mix of the two is the sum of
// each rendered alone, one addition a sample, and the plain bus alone is what it is under the
// default tree. Red when a filter runs over the output or over a neighbour's signal.
TEST_CASE("a submix's low-pass touches its own signal and nothing beside it") {
  constexpr BusDesc tree[] = {
      {"master", k_no_parent, 1.0f, false, k_front, false, 0.0f},
      {"music", k_bus_master, 1.0f, true, k_front, false, 0.0f},
      {"sfx", k_bus_master, 1.0f, false, k_front, true, 500.0f},
  };
  const Vector<f32> tone = exact_sine(4800, 12, 0.3f);  // 4 kHz: 36 dB down at a 500 Hz corner
  const Vector<f32> pad = exact_sine(4800, 96, 0.3f, 2);
  Vector<f32> mixes[3];  // the tone alone, the pad alone, both
  for (u32 pass = 0; pass < 3; ++pass) {
    Rig rig(with_buses(tree));
    if (pass != 1) REQUIRE_FALSE(rig.mixer.play(direct(rig.add(tone), k_bus_sfx)).is_null());
    if (pass != 0) {
      PlayParams p;
      p.clip = rig.add(pad, 2);
      p.loop = true;
      p.bus = k_bus_music;
      REQUIRE_FALSE(rig.mixer.play(p).is_null());
    }
    mixes[pass] = rig.render(2400);
  }
  u32 differ = 0;
  for (u32 i = 0; i < mixes[2].size(); ++i)
    differ += mixes[2][i] == mixes[1][i] + mixes[0][i] ? 0u : 1u;
  CHECK(differ == 0u);
  Rig plain;
  PlayParams p;
  p.clip = plain.add(pad, 2);
  p.loop = true;
  p.bus = k_bus_music;
  REQUIRE_FALSE(plain.mixer.play(p).is_null());
  CHECK(plain.render(2400) == mixes[1]);
  f32 peak = 0.0f;
  for (u32 i = 1200u * 2u; i < mixes[0].size(); ++i)
    peak = std::fabs(mixes[0][i]) > peak ? std::fabs(mixes[0][i]) : peak;
  CHECK(peak > 0.003f);  // 0.3 / 67 is 0.0045
  CHECK(peak < 0.006f);
}

// Switched on, a low-pass takes the first frame it sees as the level the signal has always had, so
// a steady one does not dip and rise again; moved, it keeps its states; taken off, the signal is
// what it was.
TEST_CASE("a low-pass switched on under a steady level does not move it") {
  Rig rig(with_buses(k_nested));
  const Vector<f32> half = constant(4800, 0.5f);
  REQUIRE_FALSE(rig.mixer.play(direct(rig.add(half), k_bus_sfx)).is_null());
  REQUIRE(not_equal_to(left(rig.render(480)), 0.5f) == 0u);
  for (const f32 corner : {200.0f, 20000.0f, 20.0f, 0.0f, 1000.0f}) {
    CAPTURE(corner);
    REQUIRE(rig.mixer.set_bus_lowpass(k_bus_sfx, corner));
    CHECK(not_equal_to(left(rig.render(480)), 0.5f) == 0u);
  }
}

TEST_CASE("a low-pass is refused on a bus with no signal and at a corner that is not one") {
  Rig rig(with_buses(k_nested));
  REQUIRE(rig.mixer.set_bus_lowpass(k_bus_sfx, 400.0f));
  CHECK_FALSE(rig.mixer.set_bus_lowpass(k_bus_master, 400.0f));
  CHECK_FALSE(rig.mixer.set_bus_lowpass(k_bus_music, 0.0f));
  CHECK_FALSE(rig.mixer.set_bus_lowpass(77, 400.0f));
  CHECK(rig.mixer.control_stats().refused_lowpass == 3u);
  CHECK_FALSE(rig.mixer.set_bus_lowpass(k_bus_sfx, -1.0f));
  CHECK_FALSE(rig.mixer.set_bus_lowpass(k_bus_sfx, std::numeric_limits<f32>::quiet_NaN()));
  CHECK_FALSE(rig.mixer.set_bus_lowpass(k_bus_sfx, std::numeric_limits<f32>::infinity()));
  CHECK(rig.mixer.control_stats().refused_lowpass == 3u);
  CHECK(rig.mixer.control_stats().refused_params == 6u);
  CHECK(rig.mixer.control_stats().bus_lowpasses == 1u);
  rig.render(480);
  CHECK(rig.mixer.stats().commands == 1u);
  CHECK(rig.mixer.stats().stale_commands == 0u);
}

// ---- the tree -----------------------------------------------------------------------------------

// The order is a function of the edges, so it is held here by edges no tree has yet: one bus
// feeding another that is not its parent. Red when a bus goes before one that feeds it, and when
// the tie between two that are both ready goes any way but to the higher index.
TEST_CASE("the fold order finishes every feeder before the bus it feeds") {
  Vector<u8> order;
  // Parents alone: every bus from the last to the first.
  const BusEdge parents[] = {{1, 0}, {2, 0}, {3, 0}, {4, 2}};
  REQUIRE(bus_fold_order(5, parents, order));
  CHECK(order == Vector<u8>{4, 3, 2, 1, 0});
  // 2 also feeds 4, a later bus beside it: 4 waits for 2, and everything else stands.
  const BusEdge sent[] = {{1, 0}, {2, 0}, {3, 0}, {4, 0}, {2, 4}};
  REQUIRE(bus_fold_order(5, sent, order));
  CHECK(order == Vector<u8>{3, 2, 4, 1, 0});
  // The same edges in another order, and one of them twice, are the same graph.
  const BusEdge shuffled[] = {{2, 4}, {4, 0}, {2, 4}, {3, 0}, {1, 0}, {2, 0}};
  REQUIRE(bus_fold_order(5, shuffled, order));
  CHECK(order == Vector<u8>{3, 2, 4, 1, 0});
  // No edges: nothing waits.
  REQUIRE(bus_fold_order(3, {}, order));
  CHECK(order == Vector<u8>{2, 1, 0});

  const BusEdge circle[] = {{1, 0}, {2, 3}, {3, 2}};
  CHECK_FALSE(bus_fold_order(4, circle, order));
  CHECK(order.empty());
  const BusEdge itself[] = {{1, 1}};
  CHECK_FALSE(bus_fold_order(2, itself, order));
  const BusEdge outside[] = {{1, 5}};
  CHECK_FALSE(bus_fold_order(2, outside, order));
}

TEST_CASE("a malformed bus tree is named for what is wrong with it and replaced") {
  constexpr f32 k_nan = std::numeric_limits<f32>::quiet_NaN();
  const BusDesc top{"master", k_no_parent, 1.0f, false, k_front, false, 0.0f};
  const struct {
    BusDesc second;
    BusDesc third;
    BusFault fault;
    u32 bus;
    const char* name;
  } trees[] = {
      {{"a", 0, 1.0f, false, k_front, true, 300.0f},
       {"b", 1, 1.0f, false, k_front, true, 0.0f},
       BusFault::None,
       0,
       "none"},
      {{"a", 2, 1.0f, false, k_front, false, 0.0f},
       {"b", 0, 1.0f, false, k_front, false, 0.0f},
       BusFault::Parent,
       1,
       "parent_not_an_earlier_bus"},
      {{"a", 0, 1.0f, false, k_front, false, 0.0f},
       {"b", k_no_parent, 1.0f, false, k_front, false, 0.0f},
       BusFault::Parent,
       2,
       "parent_not_an_earlier_bus"},
      {{"a", 2, 1.0f, false, k_front, true, 0.0f},
       {"b", 1, 1.0f, false, k_front, true, 0.0f},
       BusFault::Cycle,
       1,
       "cycle"},
      {{"a", 0, k_nan, false, k_front, false, 0.0f},
       {"b", 0, 1.0f, false, k_front, false, 0.0f},
       BusFault::Gain,
       1,
       "gain"},
      {{"a", 0, 1.0f, false, k_front, false, 0.0f},
       {"b", 0, 1.0f, false, k_front, false, 300.0f},
       BusFault::LowpassOffSubmix,
       2,
       "lowpass_off_a_submix"},
      {{"a", 0, 1.0f, false, k_front, true, -1.0f},
       {"b", 0, 1.0f, false, k_front, true, 0.0f},
       BusFault::Corner,
       1,
       "lowpass_corner"},
  };
  for (const auto& t : trees) {
    CAPTURE(t.name);
    const BusDesc tree[] = {top, t.second, t.third};
    u32 bus = 99;
    CHECK(bus_tree_fault(tree, bus) == t.fault);
    CHECK(bus == t.bus);
    CHECK((std::string_view(bus_fault_name(t.fault)) == std::string_view(t.name)));
    Rig rig(with_buses(tree));
    const bool used = t.fault == BusFault::None;
    CHECK(rig.mixer.bus_count() == (used ? 3u : 5u));
    CHECK(rig.mixer.submix_count() == (used ? 2u : 0u));
  }
  u32 bus = 99;
  CHECK(bus_tree_fault({}, bus) == BusFault::Count);
}

// A mapping comes from a caller's cast as readily as from the enum's names, and one past the last
// would index nothing a decoder has. Red when `bus_tree_fault` loses its test of the mapping (the
// tree is then used, with three buses), or when `bus_fault_name` loses the name.
TEST_CASE("a bus whose channel mapping is no mapping is refused by name") {
  const BusDesc tree[] = {
      {"master", k_no_parent, 1.0f, false, k_front, false, 0.0f},
      {"a", k_bus_master, 1.0f, false, static_cast<ChannelMapping>(200), false, 0.0f},
      {"b", k_bus_master, 1.0f, false, k_front, false, 0.0f},
  };
  u32 bus = 99;
  CHECK(bus_tree_fault(tree, bus) == BusFault::Mapping);
  CHECK(bus == 1u);
  CHECK((std::string_view(bus_fault_name(BusFault::Mapping)) == std::string_view("mapping")));
  Rig rig(with_buses(tree));
  CHECK(rig.mixer.bus_count() == 5u);
}

// The edges of the other refusals: one bus more than a u8 can name beside 0xFF for none, a gain
// below zero, and a master that names a parent. A parent no bus has is that fault; one that is a
// bus always closes a circle, since every other bus has a parent too. Red when the count is let
// past 255, when a gain is asked only to be finite, or when a parent is not asked to exist.
TEST_CASE("a bus tree is refused past 255 buses and for a negative gain or a master with a parent") {
  Vector<BusDesc> many;
  for (u32 b = 0; b < 255; ++b)
    many.push_back(BusDesc{"m", b == 0 ? k_no_parent : k_bus_master, 1.0f, false, k_front, false,
                           0.0f});
  u32 bus = 99;
  CHECK(bus_tree_fault(std::span<const BusDesc>(many.data(), many.size()), bus) == BusFault::None);
  many.push_back(BusDesc{"m", k_bus_master, 1.0f, false, k_front, false, 0.0f});
  CHECK(bus_tree_fault(std::span<const BusDesc>(many.data(), many.size()), bus) == BusFault::Count);
  CHECK((std::string_view(bus_fault_name(BusFault::Count)) == std::string_view("bus_count")));

  BusDesc pair[] = {
      {"master", k_no_parent, 1.0f, false, k_front, false, 0.0f},
      {"a", k_bus_master, -0.5f, false, k_front, false, 0.0f},
  };
  CHECK(bus_tree_fault(pair, bus) == BusFault::Gain);
  CHECK(bus == 1u);
  pair[1].gain = 1.0f;
  REQUIRE(bus_tree_fault(pair, bus) == BusFault::None);
  pair[0].parent = 9;
  CHECK(bus_tree_fault(pair, bus) == BusFault::Parent);
  CHECK(bus == 0u);
  pair[0].parent = 1;
  CHECK(bus_tree_fault(pair, bus) == BusFault::Cycle);
  CHECK(bus == 0u);
}
