// Submixes and the bus filter (mixer.h, "submixes and the bus filter"; docs/subsystems/audio.md,
// "Buses"; roadmap S41, stage 1), all through the null backend: `render()` pulls the mix into the
// test's own buffer and no device is opened.
//
// What is held here: a tree with no submix has none; a voice through submixes at unity is the same
// bytes as the same voice with none; a submix's gain is applied to its signal, composes with the
// submix above it, and ramps in the mixer's fixed time whatever the render calls' sizes; the
// low-pass's coefficients against its own analytic response (the bilinear transform of the
// second-order Butterworth), and the mixer's filtered submix against the same response and against
// `bus_filter_run` by hand; the filter touching only its own submix; a filter moved, removed and
// put back; its tail reaching exact rest; and the refusals.
#include "audio_test_support.h"

#include <domain/audio/audio.h>

#include <doctest/doctest.h>

#include <cmath>

using namespace engine;
using namespace engine::audio;
using namespace engine::audio::test;

namespace {

constexpr u8 k_bus_steps = 5;  // the trees below hang a sixth bus under sfx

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

// |H| of a `BusFilter` at `hz`, from its three coefficients, in double.
f64 response(const BusFilter& f, f64 hz) {
  const f64 w = 2.0 * k_pi_d * hz / static_cast<f64>(k_sample_rate);
  const f64 b0 = static_cast<f64>(f.b0);
  const f64 a1 = static_cast<f64>(f.a1);
  const f64 a2 = static_cast<f64>(f.a2);
  // b0 (1 + z^-1)^2 over 1 + a1 z^-1 + a2 z^-2 at z = e^(jw).
  const f64 num_re = b0 * (1.0 + 2.0 * std::cos(w) + std::cos(2.0 * w));
  const f64 num_im = -b0 * (2.0 * std::sin(w) + std::sin(2.0 * w));
  const f64 den_re = 1.0 + a1 * std::cos(w) + a2 * std::cos(2.0 * w);
  const f64 den_im = -(a1 * std::sin(w) + a2 * std::sin(2.0 * w));
  return std::sqrt((num_re * num_re + num_im * num_im) / (den_re * den_re + den_im * den_im));
}

// The analytic magnitude of the bilinear-transformed second-order Butterworth low-pass with its
// corner at `corner_hz`: 1 / sqrt(1 + (tan(w' / 2) / tan(w / 2))^4).
f64 butterworth(f64 corner_hz, f64 hz) {
  const f64 rate = static_cast<f64>(k_sample_rate);
  const f64 ratio = std::tan(k_pi_d * hz / rate) / std::tan(k_pi_d * corner_hz / rate);
  return 1.0 / std::sqrt(1.0 + ratio * ratio * ratio * ratio);
}

f64 decibels(f64 ratio) { return 20.0 * std::log10(ratio); }

// The RMS of channel `channel` over frames [first, first + count).
f64 rms(std::span<const f32> mix, u32 channels, u32 channel, u32 first, u32 count) {
  f64 sum = 0.0;
  for (u32 i = 0; i < count; ++i) {
    const f64 x = static_cast<f64>(mix[static_cast<usize>(first + i) * channels + channel]);
    sum += x * x;
  }
  return std::sqrt(sum / static_cast<f64>(count));
}

// master <- {music (2D), sfx (a submix) <- steps (a submix), voice, ambient}, all at unity.
constexpr BusDesc k_nested[] = {
    {"master", k_no_parent, 1.0f, false, ChannelMapping::FrontPair, false, {}},
    {"music", k_bus_master, 1.0f, true, ChannelMapping::FrontPair, false, {}},
    {"sfx", k_bus_master, 1.0f, false, ChannelMapping::FrontPair, true, {}},
    {"voice", k_bus_master, 1.0f, false, ChannelMapping::FrontPair, false, {}},
    {"ambient", k_bus_master, 1.0f, false, ChannelMapping::FrontPair, false, {}},
    {"steps", k_bus_sfx, 1.0f, false, ChannelMapping::FrontPair, true, {}},
};

}  // namespace

TEST_CASE("the default tree has no submix, and a configured one says which buses are") {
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

// A submix at unity with no filter adds x * 1 to zeros: one voice through one, or through two, is
// the bytes the same voice mixes to with no submix anywhere — through a pitch, a position, a
// voice-level change ramping, and a stop.
TEST_CASE("a voice through submixes at unity is the same bytes as the same voice with none") {
  const Vector<f32> tone = exact_sine(4800, 48, 0.5f);
  Vector<f32> runs[2];
  for (u32 pass = 0; pass < 2; ++pass) {
    Rig rig(pass == 0 ? with_buses({}) : with_buses(k_nested));
    const ClipHandle clip = rig.add(tone);
    PlayParams p;
    p.clip = clip;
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
  REQUIRE(runs[0].size() == runs[1].size());
  f32 peak = 0.0f;
  for (const f32 x : runs[0])
    peak = std::fabs(x) > peak ? std::fabs(x) : peak;
  CHECK(peak > 0.05f);  // it sounded
  CHECK(runs[0] == runs[1]);
}

// The gains here are powers of two, so every product is exact and the comparison is bit for bit:
// a submix's gain multiplies its signal, a child submix's gain and its parent's compose, and a
// plain bus under a submix is still a factor in its voices' levels.
TEST_CASE("a submix's gain is applied to its signal and composes down the tree") {
  // master (plain, 0.5) <- sfx (submix, 0.5) <- {steps (submix, 0.25), under (plain, 0.5)}: the
  // plain master above a submix is a factor of that submix's signal.
  constexpr u8 k_bus_under = 6;
  constexpr BusDesc tree[] = {
      {"master", k_no_parent, 0.5f, false, ChannelMapping::FrontPair, false, {}},
      {"music", k_bus_master, 1.0f, true, ChannelMapping::FrontPair, false, {}},
      {"sfx", k_bus_master, 0.5f, false, ChannelMapping::FrontPair, true, {}},
      {"voice", k_bus_master, 1.0f, false, ChannelMapping::FrontPair, false, {}},
      {"ambient", k_bus_master, 1.0f, false, ChannelMapping::FrontPair, false, {}},
      {"steps", k_bus_sfx, 0.25f, false, ChannelMapping::FrontPair, true, {}},
      {"under", k_bus_sfx, 0.5f, false, ChannelMapping::FrontPair, false, {}},
  };
  const Vector<f32> tone = exact_sine(4800, 48, 0.5f);
  const struct {
    u8 bus;
    f32 factor;
  } cases[] = {
      {k_bus_sfx, 0.25f}, {k_bus_steps, 0.0625f}, {k_bus_under, 0.125f}, {k_bus_voice, 0.5f}};
  Rig reference;
  PlayParams p;
  p.clip = reference.add(tone);
  p.bus = k_bus_voice;
  p.loop = true;
  p.source.position = Vec3{-1.0f, 0.0f, -2.0f};
  reference.mixer.play(p);
  const Vector<f32> expected = reference.render(960);
  for (const auto& c : cases) {
    CAPTURE(static_cast<u32>(c.bus));
    Rig rig(with_buses(tree));
    p.clip = rig.add(tone);
    p.bus = c.bus;
    REQUIRE_FALSE(rig.mixer.play(p).is_null());
    const Vector<f32> out = rig.render(960);
    u32 differ = 0;
    for (u32 i = 0; i < out.size(); ++i)
      differ += out[i] == expected[i] * c.factor ? 0u : 1u;
    CHECK(differ == 0u);
  }
}

namespace {

// The submix's gain on every frame of a session: a clip of ones mapped straight to channel 0
// through the sfx submix, whose gain (or the gain of `bus`, the plain master above it) is set to
// `first` before frame 0 and to `second` before
// frame `second_at` (never, when it is past the end), rendered in calls of `call` frames.
Vector<f32> gain_trace(u32 call, u32 ramp, f32 first, u32 second_at, f32 second, u32 total,
                       u8 bus = k_bus_sfx) {
  Rig rig(with_buses(k_nested, ramp));
  const Vector<f32> ones = constant(4800, 1.0f);
  REQUIRE_FALSE(rig.mixer.play(direct(rig.add(ones), k_bus_sfx)).is_null());
  // One call first, so the voice is not fresh and the submix sits at its configured gain.
  Vector<f32> head = rig.render(call);
  for (u32 i = 0; i < call; ++i)
    REQUIRE(head[i * 2u] == 1.0f);
  rig.mixer.set_bus_gain(bus, first);
  Vector<f32> trace;
  u32 done = 0;
  while (done < total) {
    if (done == second_at) rig.mixer.set_bus_gain(bus, second);
    u32 n = call < total - done ? call : total - done;
    if (done < second_at && second_at - done < n) n = second_at - done;
    const Vector<f32> out = rig.render(n);
    for (u32 i = 0; i < n; ++i)
      trace.push_back(out[i * 2u]);
    done += n;
  }
  return trace;
}

f32 ramp_at(f32 start, f32 target, u32 k, u32 ramp) {
  if (k >= ramp) return target;
  return start + (target - start) / static_cast<f32>(ramp) * static_cast<f32>(k);
}

}  // namespace

// The decode stage's ramp, frame for frame, on a submix's own gain: frame k (from 1) after the
// change is at start + (target - start) / ramp * k, the target itself from frame `ramp`, and a
// change that arrives mid-ramp starts from where the gain had got to — in calls of any size.
TEST_CASE("a submix's gain change ramps in the mixer's fixed time, whatever the calls' sizes") {
  constexpr u32 k_ramp = 480;
  constexpr u32 k_total = 1500;
  for (const u32 call : {64u, 256u, 480u, 1000u, 4096u}) {
    CAPTURE(call);
    const Vector<f32> trace = gain_trace(call, k_ramp, 0.25f, k_total, 0.0f, k_total);
    REQUIRE(trace.size() == k_total);
    u32 differ = 0;
    for (u32 i = 0; i < k_total; ++i)
      differ += trace[i] == ramp_at(1.0f, 0.25f, i + 1u, k_ramp) ? 0u : 1u;
    CHECK(differ == 0u);
    CHECK(trace[k_ramp - 2u] != 0.25f);
    CHECK(trace[k_ramp - 1u] == 0.25f);
  }
  // A second change 100 frames into the first ramp: from the gain frame 100 carried.
  for (const u32 call : {64u, 480u, 4096u}) {
    CAPTURE(call);
    const Vector<f32> trace = gain_trace(call, k_ramp, 0.25f, 100, 0.75f, k_total);
    REQUIRE(trace.size() == k_total);
    const f32 from = ramp_at(1.0f, 0.25f, 100, k_ramp);
    u32 differ = 0;
    for (u32 i = 0; i < 100; ++i)
      differ += trace[i] == ramp_at(1.0f, 0.25f, i + 1u, k_ramp) ? 0u : 1u;
    for (u32 i = 100; i < k_total; ++i)
      differ += trace[i] == ramp_at(from, 0.75f, i - 99u, k_ramp) ? 0u : 1u;
    CHECK(differ == 0u);
  }
  // A ramp shorter than a call ends inside it.
  const Vector<f32> quick = gain_trace(480, 48, 0.5f, 1000, 0.0f, 480);
  CHECK(quick[46] != 0.5f);
  CHECK(quick[47] == 0.5f);
  CHECK(quick[479] == 0.5f);
  // The plain master above the submix is a factor of the submix's signal, so its change is the
  // same ramp on the same frames.
  CHECK(gain_trace(256, k_ramp, 0.25f, 100, 0.75f, k_total, k_bus_master) ==
        gain_trace(256, k_ramp, 0.25f, 100, 0.75f, k_total));
}

// The coefficients against the filter's own analytic response. The tolerances are what f32 poles
// allow: 1 + a1 + a2 is (w / 2)^2-ish, 7e-6 at 20 Hz, and a1's rounding step there is 1.2e-7, so
// the corner can sit up to about 1% off and the response at the nominal corner 0.1 dB off; from
// 100 Hz up the same rounding is under 0.01 dB. DC is exact by construction.
TEST_CASE("the bus low-pass is the second-order Butterworth, by its own response") {
  for (const f32 corner : {20.0f, 50.0f, 100.0f, 440.0f, 1000.0f, 5000.0f, 12000.0f, 20000.0f}) {
    CAPTURE(corner);
    const BusFilter f = bus_lowpass(corner);
    // Inside the stability triangle, with room.
    CHECK(f.b0 > 0.0f);
    CHECK(f.a2 < 1.0f);
    CHECK(f.a2 > -1.0f);
    CHECK(1.0 + static_cast<f64>(f.a1) + static_cast<f64>(f.a2) > 1.0e-6);
    CHECK(1.0 - static_cast<f64>(f.a1) + static_cast<f64>(f.a2) > 1.0e-6);
    // Unity at DC: 4 b0 over 1 + a1 + a2.
    const f64 dc =
        4.0 * static_cast<f64>(f.b0) / (1.0 + static_cast<f64>(f.a1) + static_cast<f64>(f.a2));
    CHECK(std::fabs(dc - 1.0) < 1.0e-6);
    // Zero at half the rate: the numerator's double zero at z = -1.
    CHECK(response(f, 24000.0) < 1.0e-12);
    const f64 tolerance_db = corner < 100.0f ? 0.1 : 0.01;
    // -3.01 dB at the corner.
    const f64 corner_hz = static_cast<f64>(corner);
    const f64 at_corner = decibels(response(f, corner_hz));
    CHECK(std::fabs(at_corner - decibels(std::sqrt(0.5))) < tolerance_db);
    // And the analytic curve an octave and two either side, where the band carries them.
    for (const f64 factor : {0.25, 0.5, 2.0, 4.0}) {
      const f64 hz = corner_hz * factor;
      if (hz > 23000.0) continue;
      CAPTURE(hz);
      const f64 want = decibels(butterworth(corner_hz, hz));
      CHECK(std::fabs(decibels(response(f, hz)) - want) < 4.0 * tolerance_db);
    }
  }
  // 12 dB an octave: two octaves over a low corner the response is 24 dB down.
  CHECK(decibels(response(bus_lowpass(500.0f), 2000.0)) < -23.9);
  CHECK(decibels(response(bus_lowpass(500.0f), 2000.0)) > -24.4);
  // The same filter as the shaped-noise voice's low-pass, to the f32 arithmetic that one is made
  // in (its b0 from an f32 cosine, where this one's is exact in double).
  const BusFilter bus = bus_lowpass(1000.0f);
  const NoiseLowpass noise = noise_lowpass(1000.0f);
  CHECK(std::fabs(bus.a1 - noise.a1) < 2.0e-6f);
  CHECK(std::fabs(bus.a2 - noise.a2) < 2.0e-6f);
  CHECK(std::fabs(bus.b0 - noise.b0) < 2.0e-6f);
  // The corner is held inside its range, and something that is not a number is the top.
  const auto same = [](const BusFilter& a, const BusFilter& b) {
    return a.b0 == b.b0 && a.a1 == b.a1 && a.a2 == b.a2;
  };
  CHECK(same(bus_lowpass(1.0f), bus_lowpass(k_bus_lowpass_min_hz)));
  CHECK(same(bus_lowpass(-5.0f), bus_lowpass(k_bus_lowpass_min_hz)));
  CHECK(same(bus_lowpass(1.0e9f), bus_lowpass(k_bus_lowpass_max_hz)));
  CHECK(same(bus_lowpass(std::nanf("")), bus_lowpass(k_bus_lowpass_max_hz)));
}

// The mixer's filtered submix against the analytic response: a sine of a whole number of frames a
// cycle through a 1 kHz low-pass on the sfx submix, its level once the filter has settled. The
// RMS over whole cycles of a steady sinusoid is its amplitude over sqrt 2 whatever its phase.
TEST_CASE("a submix's low-pass passes a tone at the level its response says") {
  constexpr BusDesc tree[] = {
      {"master", k_no_parent, 1.0f, false, ChannelMapping::FrontPair, false, {}},
      {"music", k_bus_master, 1.0f, true, ChannelMapping::FrontPair, false, {}},
      {"sfx", k_bus_master, 1.0f, false, ChannelMapping::FrontPair, true, {}},
  };
  constexpr f32 k_corner = 1000.0f;
  constexpr f32 k_amplitude = 0.5f;
  constexpr f64 k_corner_d = 1000.0;
  constexpr f64 k_amplitude_d = 0.5;
  for (const u32 period : {480u, 96u, 48u, 24u, 12u, 8u}) {
    const f64 hz = static_cast<f64>(k_sample_rate) / static_cast<f64>(period);
    CAPTURE(hz);
    MixerConfig config = with_buses(tree);
    Rig rig(config);
    REQUIRE(rig.mixer.set_bus_filter(k_bus_sfx, bus_lowpass(k_corner)));
    const Vector<f32> tone = exact_sine(4800, period, k_amplitude);
    REQUIRE_FALSE(rig.mixer.play(direct(rig.add(tone), k_bus_sfx)).is_null());
    const Vector<f32> out = rig.render(9600);
    // Settled long before the last 4800 frames: the poles' radius at 1 kHz is 0.91.
    const f64 measured = rms(out, 2, 0, 4800, 4800) * std::sqrt(2.0) / k_amplitude_d;
    const f64 want = butterworth(k_corner_d, hz);
    MESSAGE(hz << " Hz: " << decibels(measured) << " dB, analytic " << decibels(want) << " dB");
    CHECK(std::fabs(decibels(measured) - decibels(want)) < 0.05);
    // The other channel of a `Direct` mono source is silent, filtered or not.
    CHECK(rms(out, 2, 1, 0, 9600) == 0.0);
  }
}

// The whole mix through a filter on the master, against the public filter run by hand over the
// same session's unfiltered mix: the submix pass is that function over the sum of its voices, a
// channel at a time, its delays carried across calls — moved to a new corner with its delays
// kept, switched off (the plain mix again, bit for bit) and on again from rest.
TEST_CASE("the master as a submix filters the whole mix, moved, removed and put back") {
  constexpr BusDesc filtered_tree[] = {
      {"master", k_no_parent, 1.0f, false, ChannelMapping::FrontPair, true, {}},
      {"music", k_bus_master, 1.0f, true, ChannelMapping::FrontPair, false, {}},
      {"sfx", k_bus_master, 1.0f, false, ChannelMapping::FrontPair, false, {}},
  };
  const Vector<f32> tone = exact_sine(4800, 48, 0.3f);
  const Vector<f32> hiss = lcg_noise(6000, 11, 0.2f);
  const Vector<f32> pad = lcg_noise(8000, 3, 0.1f);
  constexpr u32 k_calls[] = {480, 37, 1500, 480, 480, 200, 480, 480};
  // Which filter each call runs under: none, 1 kHz, 1 kHz, 4 kHz, 4 kHz, none, 300 Hz, 300 Hz.
  const BusFilter none{};
  const BusFilter plan[] = {
      none, bus_lowpass(1000.0f), bus_lowpass(1000.0f), bus_lowpass(4000.0f), bus_lowpass(4000.0f),
      none, bus_lowpass(300.0f),  bus_lowpass(300.0f)};
  Vector<f32> runs[2];
  for (u32 pass = 0; pass < 2; ++pass) {
    Rig rig(pass == 0 ? with_buses({}) : with_buses(filtered_tree));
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
      if (pass == 1) REQUIRE(rig.mixer.set_bus_filter(k_bus_master, plan[c]));
      const Vector<f32> out = rig.render(k_calls[c]);
      runs[pass].append(std::span<const f32>(out.data(), out.size()));
    }
    CHECK(rig.mixer.stats().clipped_samples == 0u);
    CHECK(rig.mixer.stats().stale_commands == 0u);
    if (pass == 1) CHECK(rig.mixer.control_stats().bus_filters == std::size(k_calls));
  }
  // By hand: the plain mix through `bus_filter_run`, the delays reset when a filter goes on or off.
  Vector<f32> expected = runs[0];
  f32 s1[2] = {0.0f, 0.0f};
  f32 s2[2] = {0.0f, 0.0f};
  bool on = false;
  u32 first = 0;
  for (u32 c = 0; c < std::size(k_calls); ++c) {
    const bool now = plan[c].b0 != 0.0f;
    if (now != on) s1[0] = s1[1] = s2[0] = s2[1] = 0.0f;
    on = now;
    if (on) {
      for (u32 ch = 0; ch < 2; ++ch)
        bus_filter_run(plan[c], expected.data() + first * 2u + ch, 2, k_calls[c], s1[ch], s2[ch]);
    }
    first += k_calls[c];
  }
  REQUIRE(runs[1].size() == expected.size());
  CHECK(runs[1] == expected);
  CHECK(runs[1] != runs[0]);
  // The calls with no filter are the plain mix itself: frames [0, 480) and the sixth call's.
  u32 differ = 0;
  for (u32 i = 0; i < 480u * 2u; ++i)
    differ += runs[1][i] == runs[0][i] ? 0u : 1u;
  const u32 sixth = (480u + 37u + 1500u + 480u + 480u) * 2u;
  for (u32 i = sixth; i < sixth + 200u * 2u; ++i)
    differ += runs[1][i] == runs[0][i] ? 0u : 1u;
  CHECK(differ == 0u);
}

// A filter belongs to its submix: a voice on a plain bus beside it is added to the mix as it was.
// The mix of the two is the sum of each rendered alone, exactly — one addition a sample.
TEST_CASE("a submix's filter touches its own signal and nothing beside it") {
  // The filter is in the tree itself here: a 500 Hz low-pass on sfx from the first frame.
  const BusDesc tree[] = {
      {"master", k_no_parent, 1.0f, false, ChannelMapping::FrontPair, false, {}},
      {"music", k_bus_master, 1.0f, true, ChannelMapping::FrontPair, false, {}},
      {"sfx", k_bus_master, 1.0f, false, ChannelMapping::FrontPair, true, bus_lowpass(500.0f)},
  };
  const Vector<f32> tone = exact_sine(4800, 12, 0.3f);
  const Vector<f32> pad = exact_sine(4800, 96, 0.3f, 2);
  Vector<f32> mixes[3];
  for (u32 pass = 0; pass < 3; ++pass) {
    Rig rig(with_buses(tree));
    if (pass != 1) {
      PlayParams p;
      p.clip = rig.add(tone);
      p.loop = true;
      p.source.position = Vec3{1.0f, 0.0f, -1.0f};
      REQUIRE_FALSE(rig.mixer.play(p).is_null());
    }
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
  // And the music alone under that tree is the music under the default tree.
  Rig plain;
  PlayParams p;
  p.clip = plain.add(pad, 2);
  p.loop = true;
  p.bus = k_bus_music;
  plain.mixer.play(p);
  CHECK(plain.render(2400) == mixes[1]);
  // The 4 kHz tone on the filtered submix is well down: 36 dB at a 500 Hz corner.
  CHECK(rms(mixes[0], 2, 0, 1200, 1200) < 0.02);
}

// A low-pass whose input has stopped decays for ever in exact arithmetic. Here its delays are
// taken to zero once they are under 1e-30, so the tail ends in exact silence and no sample of it
// is a denormal on the way there.
TEST_CASE("a filtered submix comes to rest once its voices have ended") {
  constexpr BusDesc tree[] = {
      {"master", k_no_parent, 1.0f, false, ChannelMapping::FrontPair, false, {}},
      {"music", k_bus_master, 1.0f, true, ChannelMapping::FrontPair, false, {}},
      {"sfx", k_bus_master, 1.0f, false, ChannelMapping::FrontPair, true, {}},
  };
  for (const f32 corner : {20.0f, 1000.0f}) {
    CAPTURE(corner);
    Rig rig(with_buses(tree));
    REQUIRE(rig.mixer.set_bus_filter(k_bus_sfx, bus_lowpass(corner)));
    const Vector<f32> burst = lcg_noise(480, 9, 0.5f);
    REQUIRE_FALSE(rig.mixer.play(direct(rig.add(burst), k_bus_sfx, false)).is_null());
    const Vector<f32> out = rig.render(96000);
    u32 last_sound = 0;
    u32 denormal = 0;
    for (u32 i = 0; i < out.size(); ++i) {
      if (out[i] != 0.0f) last_sound = i / 2u;
      denormal += std::fpclassify(out[i]) == FP_SUBNORMAL ? 1u : 0u;
    }
    MESSAGE("the tail's last frame that is not zero: " << last_sound);
    CHECK(last_sound > 480u);    // it rang past its input
    CHECK(last_sound < 90000u);  // and stopped
    CHECK(denormal == 0u);
    // At rest it stays there, and costs a pass over zeros.
    const Vector<f32> after = rig.render(480);
    for (const f32 x : after)
      REQUIRE(x == 0.0f);
  }
}

TEST_CASE("a filter is refused on a bus that is not a submix, and a malformed tree is replaced") {
  Rig rig(with_buses(k_nested));
  const u64 refused = rig.mixer.control_stats().refused_params;
  CHECK_FALSE(rig.mixer.set_bus_filter(k_bus_music, bus_lowpass(1000.0f)));  // a plain bus
  CHECK_FALSE(rig.mixer.set_bus_filter(k_bus_master, bus_lowpass(1000.0f)));
  CHECK_FALSE(rig.mixer.set_bus_filter(77, bus_lowpass(1000.0f)));                 // no such bus
  CHECK_FALSE(rig.mixer.set_bus_filter(k_bus_sfx, BusFilter{0.1f, -2.5f, 0.9f}));  // poles outside
  CHECK_FALSE(rig.mixer.set_bus_filter(k_bus_sfx, BusFilter{0.1f, 0.0f, 1.0f}));   // on the circle
  CHECK_FALSE(rig.mixer.set_bus_filter(k_bus_sfx, BusFilter{std::nanf(""), 0.0f, 0.0f}));
  CHECK(rig.mixer.control_stats().refused_params == refused + 6u);
  CHECK(rig.mixer.control_stats().bus_filters == 0u);
  CHECK(rig.mixer.set_bus_filter(k_bus_sfx, bus_lowpass(1000.0f)));
  CHECK(rig.mixer.set_bus_filter(k_bus_steps, BusFilter{}));  // none is always accepted
  CHECK(rig.mixer.control_stats().bus_filters == 2u);
  rig.render(64);
  CHECK(rig.mixer.stats().stale_commands == 0u);

  // A filter on a bus not declared a submix, and one with unstable poles: the default tree.
  const BusDesc filter_on_plain[] = {
      {"master", k_no_parent, 1.0f, false, ChannelMapping::FrontPair, false, {}},
      {"sfx", k_bus_master, 1.0f, false, ChannelMapping::FrontPair, false, bus_lowpass(1000.0f)},
  };
  Rig first(with_buses(filter_on_plain));
  CHECK(first.mixer.bus_count() == 5u);
  CHECK(first.mixer.submix_count() == 0u);
  constexpr BusDesc unstable[] = {
      {"master", k_no_parent, 1.0f, false, ChannelMapping::FrontPair, false, {}},
      {"sfx", k_bus_master, 1.0f, false, ChannelMapping::FrontPair, true, {0.1f, -2.5f, 0.9f}},
  };
  Rig second(with_buses(unstable));
  CHECK(second.mixer.bus_count() == 5u);
  CHECK(second.mixer.submix_count() == 0u);
}
