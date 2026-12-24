// The vector-base panner (`k_vbap_panner`; docs/subsystems/audio.md, "The vector-base panner";
// roadmap S40), all of it through the mixer, as a source reaches it. A clip whose samples are all
// one value reads the gains straight off the mix: `Probe` renders one frame with a one-frame ramp,
// so the frame is the target gains themselves.
//
// What is expected is worked out here in f64 from the layout table (format.h) by a second route —
// the sine rule for a pair, a triplet's own centroid — and never from the decoder's table.
#include "audio_test_support.h"

#include <core/math/math.h>
#include <domain/audio/audio.h>

#include <doctest/doctest.h>

#include <cmath>
#include <span>

using namespace engine;
using namespace engine::audio;
using namespace engine::audio::test;

namespace {

constexpr ChannelLayout k_wide[] = {ChannelLayout::Quad, ChannelLayout::Surround51,
                                    ChannelLayout::Surround71, ChannelLayout::Surround714};
constexpr ChannelLayout k_two[] = {ChannelLayout::Stereo, ChannelLayout::Headphones};

struct Gains {
  f32 g[k_max_layout_channels] = {};
  u32 channels = 0;

  f32 power() const {
    f32 sum = 0.0f;
    for (u32 c = 0; c < channels; ++c)
      sum += g[c] * g[c];
    return sum;
  }
  u32 sounding() const {
    u32 count = 0;
    for (u32 c = 0; c < channels; ++c)
      count += g[c] != 0.0f ? 1u : 0u;
    return count;
  }
};

// The level of the constant clip. A quarter, so a stereo clip whose two channels land on one
// speaker stays under the master's clip, and scaling back is exact.
constexpr f32 k_level = 0.25f;

// One looping voice of a constant signal, and the gains the decode stage gives it. `left` and
// `right` are the clip's channels' values; one channel uses `left`.
struct Probe {
  ClipStore clips;
  Mixer mixer;
  VoiceHandle voice;

  static MixerConfig configure(ChannelLayout declared) {
    MixerConfig config;
    config.voices = 1;
    config.layout = declared;
    config.decoder = &k_vbap_panner;
    config.ramp_frames = 1;
    config.limiter = LimiterMode::Off;
    return config;
  }

  explicit Probe(ChannelLayout declared, u32 clip_channels = 1, f32 left = k_level,
                 f32 right = k_level)
      : mixer(clips, configure(declared)) {
    Vector<f32> flat_signal(4800u * clip_channels, left);
    for (u32 i = 1; clip_channels == 2 && i < flat_signal.size(); i += 2)
      flat_signal[i] = right;
    PlayParams play;
    play.clip = clips.add_pcm(Id128{40, 1}, flat_signal, static_cast<u8>(clip_channels));
    play.loop = true;
    play.source.position = Vec3{0.0f, 0.0f, -2.0f};
    play.source.distance_model = DistanceModel::None;
    voice = mixer.play(play);
    REQUIRE_FALSE(voice.is_null());
    REQUIRE(mixer.layout() == declared);
  }

  // The gains toward `direction` from the listener, any length; zero is on the listener.
  Gains at(Vec3 direction, f32 spread = 0.0f) {
    SourceSpatial source;
    source.position = direction * 2.0f;
    source.distance_model = DistanceModel::None;
    source.spread = spread;
    REQUIRE(mixer.set_source(voice, source));
    Gains out;
    out.channels = mixer.channels();
    mixer.render(out.g, 1);
    for (u32 c = 0; c < out.channels; ++c)
      out.g[c] /= k_level;
    return out;
  }
};

constexpr f64 k_degree = k_pi_d / 180.0;

// format.h's convention: 0 ahead (-z), positive to the right (+x), elevation up.
Vec3 toward(f64 azimuth, f64 elevation) {
  const f64 level = std::cos(elevation * k_degree);
  return Vec3{static_cast<f32>(std::sin(azimuth * k_degree) * level),
              static_cast<f32>(std::sin(elevation * k_degree)),
              static_cast<f32>(-std::cos(azimuth * k_degree) * level)};
}

bool is_lfe(const LayoutInfo& info, u32 channel) {
  return info.speakers[channel] == Speaker::LowFrequency;
}

u32 positioned(const LayoutInfo& info) {
  u32 count = 0;
  for (u32 c = 0; c < info.channels; ++c)
    count += is_lfe(info, c) ? 0u : 1u;
  return count;
}

// Directions spread over the sphere from a seed: points of the cube, kept when inside the ball and
// not at its middle, so nothing here calls the C library.
struct Directions {
  u64 state;
  f32 next_unit() {
    state = state * 6364136223846793005ull + 1442695040888963407ull;
    return static_cast<f32>(static_cast<i32>(state >> 40) - (1 << 23)) / 8388608.0f;
  }
  Vec3 next() {
    for (;;) {
      const f32 x = next_unit();
      const f32 y = next_unit();
      const f32 z = next_unit();
      const f32 square = x * x + y * y + z * z;
      if (square > 1.0f || square < 0.01f) continue;
      return Vec3{x, y, z} / std::sqrt(square);
    }
  }
};

// Two thirds of a second of moving sources through `decoder` on `declared`: mono and stereo clips
// in the world, every direction, spreads from none to all, one passing through the listener, and 2D
// sources of both mappings on top. Blocks of 160 against a 480-frame ramp, so ramps span blocks and
// are overtaken.
Vector<f32> moving_mix(ChannelLayout declared, const Decoder& decoder) {
  ClipStore clips;
  MixerConfig config;
  config.voices = 8;
  config.layout = declared;
  config.decoder = &decoder;
  config.ramp_frames = 480;
  config.limiter = LimiterMode::Off;
  Mixer mixer(clips, config);
  const Vector<f32> mono = exact_sine(4800, 48, 0.2f);
  const Vector<f32> pair = lcg_noise(9600, 11, 0.1f);
  const ClipHandle mono_clip = clips.add_pcm(Id128{41, 1}, mono, 1);
  const ClipHandle pair_clip = clips.add_pcm(Id128{41, 2}, pair, 2);
  VoiceHandle moving[2];
  for (u32 v = 0; v < 2; ++v) {
    PlayParams p;
    p.clip = v == 0 ? mono_clip : pair_clip;
    p.loop = true;
    p.source.position = Vec3{1.0f, 0.0f, -1.0f};
    p.source.distance_model = DistanceModel::None;
    moving[v] = mixer.play(p);
    REQUIRE_FALSE(moving[v].is_null());
  }
  for (u32 v = 0; v < 4; ++v) {
    PlayParams p;
    p.clip = v % 2u == 0 ? mono_clip : pair_clip;
    p.loop = true;
    p.pan = -0.6f + 0.4f * static_cast<f32>(v);
    p.source.flags = k_source_2d;
    p.source.mapping = v < 2u ? ChannelMapping::FrontPair : ChannelMapping::Direct;
    REQUIRE_FALSE(mixer.play(p).is_null());
  }
  Directions directions{19};
  Vector<f32> all;
  Vector<f32> block;
  block.resize_exact(160u * mixer.channels());
  for (u32 b = 0; b < 200; ++b) {
    if (b % 2u == 0) {
      for (u32 v = 0; v < 2; ++v) {
        SourceSpatial s;
        const Vec3 d = directions.next();
        s.position = b == 60u ? Vec3{} : d * 3.0f;
        s.distance_model = DistanceModel::None;
        s.spread = static_cast<f32>(b % 5u) * 0.25f;
        REQUIRE(mixer.set_source(moving[v], s));
      }
    }
    mixer.render(block.data(), 160);
    all.append(std::span<const f32>(block.data(), block.size()));
  }
  return all;
}

f32 loudest(std::span<const f32> samples) {
  f32 most = 0.0f;
  for (const f32 s : samples)
    most = std::fabs(s) > most ? std::fabs(s) : most;
  return most;
}

}  // namespace

// Fails when `supports` refuses a layout with two positioned speakers or takes one with fewer, or
// when a mixer built with it on such a layout does not fall back to the stereo panner.
TEST_CASE("vbap: supports every layout with two or more positioned speakers and no other") {
  for (const ChannelLayout declared : k_two)
    CHECK(k_vbap_panner.supports(declared));
  for (const ChannelLayout declared : k_wide)
    CHECK(k_vbap_panner.supports(declared));
  CHECK_FALSE(k_vbap_panner.supports(ChannelLayout::Mono));
  CHECK_FALSE(k_vbap_panner.supports(ChannelLayout::Unknown));

  const Vector<f32> fallen_back = moving_mix(ChannelLayout::Mono, k_vbap_panner);
  CHECK(loudest({fallen_back.data(), fallen_back.size()}) > 0.05f);
  CHECK(fallen_back == moving_mix(ChannelLayout::Mono, k_stereo_panner));
}

// On two positioned speakers the decoder is the stereo panner. Fails when it solves for itself
// there: a pair 60 degrees apart solved gives a source 20 degrees to the right other gains than the
// panner's law, and headphones, whose two directions are opposite, have no solution at all.
TEST_CASE("vbap: on stereo and on headphones the mix is the stereo panner's, byte for byte") {
  for (const ChannelLayout declared : k_two) {
    CAPTURE(layout_name(declared));
    const Vector<f32> panner = moving_mix(declared, k_stereo_panner);
    CHECK(loudest({panner.data(), panner.size()}) > 0.05f);
    CHECK(moving_mix(declared, k_vbap_panner) == panner);
  }
}

// Fails when the span chosen for a speaker's own direction leaves another of its speakers any gain
// (the snap to zero is gone, or the inverse is wrong), or when the direction the panner reads is
// not the layout table's: a swapped channel or a turned axis puts the 1 on another speaker.
TEST_CASE("vbap: a source at a speaker's own direction feeds that speaker alone") {
  for (const ChannelLayout declared : k_wide) {
    const LayoutInfo& info = layout_info(declared);
    Probe probe(declared);
    for (u32 speaker = 0; speaker < info.channels; ++speaker) {
      if (is_lfe(info, speaker)) continue;
      CAPTURE(info.name);
      CAPTURE(speaker);
      const Gains got = probe.at(speaker_direction(info, speaker));
      for (u32 c = 0; c < info.channels; ++c) {
        CAPTURE(c);
        if (c == speaker) {
          CHECK(std::fabs(got.g[c] - 1.0f) < 1e-5f);
        } else {
          CHECK(got.g[c] == 0.0f);
        }
      }
    }
  }
}

namespace {

// The rings, speaker to speaker clockwise from the back left, closing on it. The two 7.1 beds are
// the same ring.
constexpr u32 k_quad_ring[] = {2, 0, 1, 3, 2};
constexpr u32 k_51_ring[] = {4, 0, 2, 1, 5, 4};
constexpr u32 k_71_ring[] = {4, 6, 0, 2, 1, 7, 5, 4};

std::span<const u32> ring_of(ChannelLayout layout) {
  if (layout == ChannelLayout::Quad) return k_quad_ring;
  if (layout == ChannelLayout::Surround51) return k_51_ring;
  return k_71_ring;
}

}  // namespace

// Between two neighbours at ear height the pair's gains are in the ratio of the sines of the angles
// to the other speaker, at unit power. Fails when a pair skips a speaker (front left with front
// right on 5.1, over the centre), when the inverse is transposed, or when a height speaker of 7.1.4
// takes part of a source at ear height.
TEST_CASE("vbap: a source between two neighbours feeds those two, at constant power") {
  for (const ChannelLayout declared : k_wide) {
    const LayoutInfo& info = layout_info(declared);
    Probe probe(declared);
    const std::span<const u32> ring = ring_of(declared);
    for (usize i = 0; i + 1u < ring.size(); ++i) {
      const u32 a = ring[i];
      const u32 b = ring[i + 1u];
      const f64 from = static_cast<f64>(info.azimuth[a]);
      f64 to = static_cast<f64>(info.azimuth[b]);
      if (to < from) to += 360.0;
      for (const f64 part : {0.25, 0.5, 0.8}) {
        const f64 azimuth = from + (to - from) * part;
        CAPTURE(info.name);
        CAPTURE(azimuth);
        const f64 wa = std::sin((to - azimuth) * k_degree);
        const f64 wb = std::sin((azimuth - from) * k_degree);
        const f64 unit = std::sqrt(wa * wa + wb * wb);
        const Gains got = probe.at(toward(azimuth, 0.0));
        for (u32 c = 0; c < info.channels; ++c) {
          CAPTURE(c);
          const f64 expected = c == a ? wa / unit : (c == b ? wb / unit : 0.0);
          CHECK(std::fabs(static_cast<f64>(got.g[c]) - expected) < 1e-5);
          if (c != a && c != b) CHECK(got.g[c] == 0.0f);
        }
      }
    }
  }
}

// At any distance, not only the unit ones above: a direction made by dividing by a length rounds,
// and about three in ten of these have a level part a hair under one. Fails when that rounding is
// read as pointing off the plane, which on a flat layout gives every speaker of the ring a gain of
// about 1e-8 and so a write a frame. A stereo clip's direction is turned 30 degrees first, which
// rounds again, so its left channel is asked too, with nothing on its right.
TEST_CASE("vbap: a source at ear height feeds two speakers at most, however far away it is") {
  for (const ChannelLayout declared : k_wide) {
    CAPTURE(layout_name(declared));
    Probe probe(declared);
    Probe left_only(declared, 2, k_level, 0.0f);
    u32 most_mono = 0;
    u32 most_left = 0;
    for (u32 i = 1; i <= 40; ++i) {
      for (u32 j = 1; j <= 40; ++j) {
        const Vec3 where{0.1f * static_cast<f32>(i), 0.0f, 0.13f * static_cast<f32>(j)};
        const u32 mono = probe.at(where).sounding();
        const u32 left = left_only.at(where).sounding();
        most_mono = mono > most_mono ? mono : most_mono;
        most_left = left > most_left ? left : most_left;
      }
    }
    CHECK(most_mono == 2u);
    CHECK(most_left == 2u);
  }
}

namespace {

// 7.1.4's triplets, worked out by hand from the table: the faces of the solid over its eleven
// positioned speakers, less the floor. The four top speakers are in one plane, and so are the back
// pair with the top back pair; each four is two triplets, split by its lower-numbered diagonal
// (10 with 9, and 5 with 10).
constexpr u32 k_714_triplets[13][3] = {{1, 2, 9},  {1, 7, 9},  {7, 9, 11}, {5, 7, 11}, {0, 2, 8},
                                       {0, 6, 8},  {6, 8, 10}, {4, 6, 10}, {2, 8, 9},  {4, 5, 10},
                                       {5, 10, 11}, {8, 9, 10}, {9, 10, 11}};

}  // namespace

// The middle of three speakers' directions asks the three alike. Fails when a triplet is missing or
// another one covers its place: were the split of a four the other way, or two triplets to overlap
// and the wrong one be taken, one of these would sound on other speakers.
TEST_CASE("vbap: a source inside a triplet of 7.1.4 feeds those three alike") {
  const LayoutInfo& info = layout_info(ChannelLayout::Surround714);
  Probe probe(ChannelLayout::Surround714);
  for (const auto& triplet : k_714_triplets) {
    CAPTURE(triplet[0]);
    CAPTURE(triplet[1]);
    CAPTURE(triplet[2]);
    const Vec3 middle = speaker_direction(info, triplet[0]) + speaker_direction(info, triplet[1]) +
                        speaker_direction(info, triplet[2]);
    const Gains got = probe.at(middle);
    for (u32 c = 0; c < info.channels; ++c) {
      CAPTURE(c);
      if (c == triplet[0] || c == triplet[1] || c == triplet[2]) {
        CHECK(std::fabs(static_cast<f64>(got.g[c]) - std::sqrt(1.0 / 3.0)) < 1e-5);
      } else {
        CHECK(got.g[c] == 0.0f);
      }
    }
  }
}

// Fails when any direction is not at unit power (a normalisation left out after a blend), when the
// LFE gets a 3D source, when a gain is negative, when a covered direction uses more than three
// speakers, or when the speakers' directions weighted by the gains do not point at the source.
TEST_CASE("vbap: every direction of the sphere is at unit power, and never on the LFE") {
  for (const ChannelLayout declared : k_wide) {
    const LayoutInfo& info = layout_info(declared);
    CAPTURE(info.name);
    Probe probe(declared);
    Directions directions{40};
    f32 worst_power = 0.0f;
    f32 lfe = 0.0f;
    f32 lowest = 0.0f;
    f32 worst_aim = 1.0f;  // the cosine between the source and where the gains point
    u32 most_speakers = 0;
    u32 covered = 0;
    for (u32 n = 0; n < 4000; ++n) {
      const Vec3 d = directions.next();
      const f32 spread = n % 4u == 3u ? 0.35f : 0.0f;
      const Gains got = probe.at(d, spread);
      const f32 off = std::fabs(got.power() - 1.0f);
      worst_power = off > worst_power ? off : worst_power;
      Vec3 aim{};
      for (u32 c = 0; c < info.channels; ++c) {
        lowest = got.g[c] < lowest ? got.g[c] : lowest;
        if (is_lfe(info, c)) lfe += std::fabs(got.g[c]);
        aim = aim + speaker_direction(info, c) * got.g[c];
      }
      if (declared == ChannelLayout::Surround714 && d.y >= 0.0f && spread == 0.0f) {
        ++covered;
        most_speakers = got.sounding() > most_speakers ? got.sounding() : most_speakers;
        const f32 cosine = dot(aim, d) / std::sqrt(dot(aim, aim));
        worst_aim = cosine < worst_aim ? cosine : worst_aim;
      }
    }
    CHECK(worst_power < 1e-5f);
    CHECK(lfe == 0.0f);
    CHECK(lowest == 0.0f);
    if (declared == ChannelLayout::Surround714) {
      CHECK(covered > 1000u);
      CHECK(most_speakers == 3u);
      CHECK(worst_aim > 0.99999f);
    }
  }
}

namespace {

// The most any speaker's gain moves between two directions of a path one after the other.
struct Travel {
  Gains last;
  bool started = false;
  f32 largest = 0.0f;

  void step(const Gains& now) {
    for (u32 c = 0; started && c < now.channels; ++c) {
      const f32 moved = std::fabs(now.g[c] - last.g[c]);
      largest = moved > largest ? moved : largest;
    }
    last = now;
    started = true;
  }
};

}  // namespace

// The bound: on these paths a gain turns fastest between two speakers 30 degrees apart, about 3.0 a
// radian: sin 30 * sin(30 - t) / (sin^2 t + sin^2(30 - t))^1.5 is 3.03 at t = 10, and the same rule
// walked in f64 along these paths finds nothing faster. The bound is 3.5 a radian for a step of a
// fifth of a degree, 0.0123. Fails when two spans disagree on their border, when the rule for a
// direction no span holds does not meet the spans at ear height, or when it goes silent or jumps at
// straight up or straight down, where a source has no azimuth.
TEST_CASE("vbap: moving round, over and under the listener no gain jumps") {
  constexpr f64 k_step = 0.2;  // degrees
  const f32 bound = static_cast<f32>(3.5 * k_step * k_degree + 1e-4);
  constexpr u32 k_steps = 1800;
  for (const ChannelLayout declared : k_wide) {
    CAPTURE(layout_name(declared));
    Probe probe(declared);
    f32 quietest = 1.0f;
    for (const f64 elevation : {-70.0, -20.0, 0.0, 20.0, 45.0, 70.0}) {
      CAPTURE(elevation);
      Travel travel;
      for (u32 n = 0; n <= k_steps; ++n) {
        const Gains now = probe.at(toward(static_cast<f64>(n) * k_step, elevation));
        quietest = now.power() < quietest ? now.power() : quietest;
        travel.step(now);
      }
      CHECK(travel.largest > 0.0f);
      CHECK(travel.largest < bound);
    }
    // Great circles through straight up and straight down: an elevation past 90 is down the other
    // side.
    for (const f64 azimuth : {0.0, 17.0, 45.0, 90.0, 160.0}) {
      CAPTURE(azimuth);
      Travel travel;
      for (u32 n = 0; n <= k_steps; ++n) {
        const Gains now = probe.at(toward(azimuth, static_cast<f64>(n) * k_step));
        quietest = now.power() < quietest ? now.power() : quietest;
        travel.step(now);
      }
      CHECK(travel.largest > 0.0f);
      CHECK(travel.largest < bound);
    }
    CHECK(quietest > 0.999f);
  }
}

// The directions no span holds, at their ends. Fails when straight up on a flat layout, or straight
// down on any, is silent, is one speaker, or reaches the height speakers from below; and when a
// source on the listener is anything but every speaker alike.
TEST_CASE("vbap: straight up, straight down and on the listener have their stated gains") {
  for (const ChannelLayout declared : k_wide) {
    const LayoutInfo& info = layout_info(declared);
    CAPTURE(info.name);
    Probe probe(declared);
    const bool heights = declared == ChannelLayout::Surround714;
    u32 ring = 0;
    for (u32 c = 0; c < info.channels; ++c)
      ring += !is_lfe(info, c) && info.elevation[c] == 0.0f ? 1u : 0u;
    const f64 on_ring = 1.0 / std::sqrt(static_cast<f64>(ring));
    const f64 on_all = 1.0 / std::sqrt(static_cast<f64>(positioned(info)));

    const Gains down = probe.at(Vec3{0.0f, -1.0f, 0.0f});
    const Gains up = probe.at(Vec3{0.0f, 1.0f, 0.0f});
    const Gains within = probe.at(Vec3{});
    for (u32 c = 0; c < info.channels; ++c) {
      CAPTURE(c);
      const bool low = !is_lfe(info, c) && info.elevation[c] == 0.0f;
      CHECK(std::fabs(static_cast<f64>(down.g[c]) - (low ? on_ring : 0.0)) < 1e-5);
      if (!heights) CHECK(std::fabs(static_cast<f64>(up.g[c]) - (low ? on_ring : 0.0)) < 1e-5);
      const f64 share = is_lfe(info, c) ? 0.0 : on_all;
      CHECK(std::fabs(static_cast<f64>(within.g[c]) - share) < 1e-5);
    }
    if (heights) {
      // Overhead is the middle of the four top speakers, on the diagonal they are split by.
      for (u32 c = 0; c < info.channels; ++c) {
        CAPTURE(c);
        const f64 expected = c == 9u || c == 10u ? std::sqrt(0.5) : 0.0;
        CHECK(std::fabs(static_cast<f64>(up.g[c]) - expected) < 1e-5);
      }
    }
  }
}

// Between the plane of the ears and straight up or down, over front left: with h the cosine of the
// elevation, h of that speaker and 1 - h of the ring alike, back at unit power. Fails when the
// blend goes by anything but h (by h squared, front left is 0.17 lower at 60 degrees on quad), or
// when it is not brought back to unit power.
//
// The power's bound is counted, a rounding being 2^-24: the panner's sum of the squares of a ring
// of at most seven has seven, its root, reciprocal and multiply two each once squared, and the sum
// taken here seven more: twenty. The gains' own is 1e-5, as everywhere here: the direction and the
// solve round by about 1e-7.
TEST_CASE("vbap: off the plane the pair gives way to the ring by how far off it is") {
  constexpr f32 k_power_bound = 20.0f / 16777216.0f;
  for (const ChannelLayout declared : k_wide) {
    const LayoutInfo& info = layout_info(declared);
    CAPTURE(info.name);
    Probe probe(declared);
    const u32 own = static_cast<u32>(info.front_left);
    u32 ring = 0;
    for (u32 c = 0; c < info.channels; ++c)
      ring += !is_lfe(info, c) && info.elevation[c] == 0.0f ? 1u : 0u;
    const f64 share = 1.0 / std::sqrt(static_cast<f64>(ring));
    for (const f64 elevation : {15.0, 30.0, 45.0, 60.0, 75.0, -15.0, -30.0, -45.0, -60.0, -75.0}) {
      // Above the ears the layout with heights has spans.
      if (declared == ChannelLayout::Surround714 && elevation > 0.0) continue;
      CAPTURE(elevation);
      const f64 h = std::cos(elevation * k_degree);
      const f64 unit = std::sqrt(h * h + 2.0 * h * (1.0 - h) * share + (1.0 - h) * (1.0 - h));
      const Gains got = probe.at(toward(static_cast<f64>(info.azimuth[own]), elevation));
      for (u32 c = 0; c < info.channels; ++c) {
        CAPTURE(c);
        const bool low = !is_lfe(info, c) && info.elevation[c] == 0.0f;
        const f64 expected = ((c == own ? h : 0.0) + (low ? (1.0 - h) * share : 0.0)) / unit;
        CHECK(std::fabs(static_cast<f64>(got.g[c]) - expected) < 1e-5);
      }
      CHECK(std::fabs(got.power() - 1.0f) <= k_power_bound);
    }
  }
}

// Spread runs from the point source to every positioned speaker alike, as the stereo panner's runs
// to its two alike. Fails when full spread leaves any speaker out or reaches the LFE, or when a
// wider source is more on its own speaker than a narrower one.
TEST_CASE("vbap: spread takes a source from its own speakers to all of them alike") {
  for (const ChannelLayout declared : k_wide) {
    const LayoutInfo& info = layout_info(declared);
    CAPTURE(info.name);
    Probe probe(declared);
    const Vec3 at_front_left = speaker_direction(info, static_cast<u32>(info.front_left));
    const Gains full = probe.at(at_front_left, 1.0f);
    const f64 on_all = 1.0 / std::sqrt(static_cast<f64>(positioned(info)));
    for (u32 c = 0; c < info.channels; ++c) {
      CAPTURE(c);
      const f64 share = is_lfe(info, c) ? 0.0 : on_all;
      CHECK(std::fabs(static_cast<f64>(full.g[c]) - share) < 1e-5);
    }
    f32 before = 1.1f;
    for (const f32 spread : {0.0f, 0.25f, 0.5f, 0.75f, 1.0f}) {
      CAPTURE(spread);
      const Gains got = probe.at(at_front_left, spread);
      CHECK(got.g[info.front_left] < before);
      CHECK(std::fabs(got.power() - 1.0f) < 1e-5f);
      before = got.g[info.front_left];
    }
  }
}

namespace {

// 2D sources alone, both clips, both mappings, panned and re-panned while they play.
Vector<f32> flat_mix(ChannelLayout declared, const Decoder& decoder) {
  ClipStore clips;
  MixerConfig config;
  config.voices = 4;
  config.layout = declared;
  config.decoder = &decoder;
  config.ramp_frames = 480;
  config.limiter = LimiterMode::Off;
  Mixer mixer(clips, config);
  const Vector<f32> mono = exact_sine(4800, 48, 0.2f);
  const Vector<f32> pair = lcg_noise(9600, 12, 0.1f);
  const ClipHandle mono_clip = clips.add_pcm(Id128{42, 1}, mono, 1);
  const ClipHandle pair_clip = clips.add_pcm(Id128{42, 2}, pair, 2);
  VoiceHandle voices[4];
  for (u32 v = 0; v < 4; ++v) {
    PlayParams p;
    p.clip = v % 2u == 0 ? mono_clip : pair_clip;
    p.loop = true;
    p.source.flags = k_source_2d;
    p.source.mapping = v < 2u ? ChannelMapping::FrontPair : ChannelMapping::Direct;
    voices[v] = mixer.play(p);
    REQUIRE_FALSE(voices[v].is_null());
  }
  Vector<f32> all;
  Vector<f32> block;
  block.resize_exact(160u * mixer.channels());
  for (u32 b = 0; b < 60; ++b) {
    for (u32 v = 0; v < 4; ++v) {
      VoiceParams params;
      params.loop = true;
      params.pan = static_cast<f32>((b / 2u + v) % 9u) * 0.25f - 1.0f;
      params.gain = b < 50u ? 0.8f : 0.0f;
      REQUIRE(mixer.set_params(voices[v], params));
    }
    mixer.render(block.data(), 160);
    all.append(std::span<const f32>(block.data(), block.size()));
  }
  return all;
}

}  // namespace

// Fails when a 2D source is spread over the room, loses its pan or its `Direct` mapping, or ramps
// by another formula than the stereo panner's.
TEST_CASE("vbap: a 2D source maps as the stereo panner maps it, byte for byte") {
  for (const ChannelLayout declared : k_wide) {
    CAPTURE(layout_name(declared));
    const Vector<f32> panner = flat_mix(declared, k_stereo_panner);
    CHECK(loudest({panner.data(), panner.size()}) > 0.05f);
    CHECK(flat_mix(declared, k_vbap_panner) == panner);
  }
}

// A stereo clip in the world is two sources, 30 degrees to either side of where it is. Fails when
// its channels are swapped, folded together, or stay in front when the source goes behind.
TEST_CASE("vbap: a stereo clip in the world keeps its two channels apart, whichever way it is") {
  constexpr f32 k_left = 0.25f;
  constexpr f32 k_right = 0.125f;
  // Ahead on 5.1 the two directions are the front speakers' own.
  Probe front(ChannelLayout::Surround51, 2, k_left, k_right);
  const Gains ahead = front.at(Vec3{0.0f, 0.0f, -1.0f});
  for (u32 c = 0; c < 6; ++c) {
    CAPTURE(c);
    const f64 expected = c == 0u ? 1.0 : (c == 1u ? 0.5 : 0.0);
    CHECK(std::fabs(static_cast<f64>(ahead.g[c]) - expected) < 1e-5);
  }
  // Behind on 7.1: turned to face the source, its left channel is on the left, which from where the
  // listener does face is the back right speaker's side.
  Probe behind(ChannelLayout::Surround71, 2, k_left, 0.0f);
  const Gains left_only = behind.at(Vec3{0.0f, 0.0f, 1.0f});
  CHECK(left_only.g[5] > left_only.g[4]);
  CHECK(left_only.g[4] > 0.0f);
  CHECK(left_only.g[0] == 0.0f);
  CHECK(left_only.g[1] == 0.0f);
  CHECK(std::fabs(left_only.power() - 1.0f) < 1e-5f);
}

// Fails when a source crossing from one span to another starts its new speakers at once, or drops
// the old ones at once, instead of ramping both over the ramp's own frames.
TEST_CASE("vbap: a source that crosses to other speakers ramps on both, over the ramp's frames") {
  constexpr u32 k_ramp = 480;
  ClipStore clips;
  MixerConfig config = Probe::configure(ChannelLayout::Surround71);
  config.ramp_frames = k_ramp;
  Mixer mixer(clips, config);
  const Vector<f32> flat_signal(4800, k_level);
  PlayParams play;
  play.clip = clips.add_pcm(Id128{43, 1}, flat_signal, 1);
  play.loop = true;
  play.source.distance_model = DistanceModel::None;
  play.source.position = Vec3{2.0f, 0.0f, 0.0f};  // the side right speaker, channel 7
  const VoiceHandle voice = mixer.play(play);
  REQUIRE_FALSE(voice.is_null());
  const u32 channels = mixer.channels();
  Vector<f32> out(k_ramp * channels, 0.0f);
  mixer.render(out.data(), 160);
  CHECK(std::fabs(out[7] - k_level) < 1e-5f);

  play.source.position = Vec3{-2.0f, 0.0f, 0.0f};  // the side left speaker, channel 6
  REQUIRE(mixer.set_source(voice, play.source));
  // Two calls, so the ramp spans a block's edge.
  mixer.render(out.data(), 200);
  mixer.render(out.data() + static_cast<usize>(200u) * channels, k_ramp - 200u);
  f32 largest = 0.0f;
  f32 last[2] = {0.0f, k_level};
  for (u32 i = 0; i < k_ramp; ++i) {
    for (u32 n = 0; n < 2; ++n) {
      const f32 now = out[i * channels + 6u + n];
      largest = std::fabs(now - last[n]) > largest ? std::fabs(now - last[n]) : largest;
      last[n] = now;
    }
  }
  CHECK(largest < 1.01f * k_level / static_cast<f32>(k_ramp));
  CHECK(std::fabs(out[239u * channels + 6u] - 0.5f * k_level) < 1e-5f);
  CHECK(std::fabs(out[239u * channels + 7u] - 0.5f * k_level) < 1e-5f);
  CHECK(std::fabs(last[0] - k_level) < 1e-5f);
  CHECK(last[1] == 0.0f);
}

// A source that moves every third of a ramp. Fails when a gain left behind only ever approaches
// zero: each move restarts its ramp from two thirds of where the last one started, so after a
// hundred moves it is near 1e-18 and still written.
TEST_CASE("vbap: a speaker a source has left goes silent though the source never stops moving") {
  constexpr u32 k_frames = 160;
  ClipStore clips;
  MixerConfig config = Probe::configure(ChannelLayout::Quad);
  config.ramp_frames = 3u * k_frames;
  Mixer mixer(clips, config);
  const Vector<f32> flat_signal(4800, k_level);
  PlayParams play;
  play.clip = clips.add_pcm(Id128{45, 1}, flat_signal, 1);
  play.loop = true;
  play.source.distance_model = DistanceModel::None;
  play.source.position = Vec3{0.0f, 0.0f, 2.0f};  // behind: channels 2 and 3
  const VoiceHandle voice = mixer.play(play);
  REQUIRE_FALSE(voice.is_null());
  const u32 channels = mixer.channels();
  Vector<f32> out(k_frames * channels, 0.0f);
  mixer.render(out.data(), k_frames);
  CHECK(out[2] > 0.1f);
  CHECK(out[3] > 0.1f);
  for (u32 b = 0; b < 100; ++b) {
    play.source.position = Vec3{b % 2u == 0 ? 0.2f : -0.2f, 0.0f, -2.0f};  // ahead, to and fro
    REQUIRE(mixer.set_source(voice, play.source));
    mixer.render(out.data(), k_frames);
  }
  f32 behind = 0.0f;
  for (u32 i = 0; i < k_frames; ++i)
    behind += std::fabs(out[i * channels + 2u]) + std::fabs(out[i * channels + 3u]);
  CHECK(behind == 0.0f);
  CHECK(out[0] > 0.1f);
  CHECK(out[1] > 0.1f);
}

namespace {

constexpr u32 k_session_blocks = 40;
constexpr u32 k_session_frames = 480;

// A fixed session on 7.1.4 with everything the panner can be asked: sources circling at ear height,
// overhead and under the floor, a wide one, one through the listener, a stereo clip in the world,
// 2D sources of both mappings, the listener turning and tilting, gains, buses and a stop. `calls`
// are the sizes each block is rendered in.
Vector<f32> run_session_714(std::span<const u32> calls) {
  ClipStore clips;
  MixerConfig config;
  config.voices = 12;
  config.layout = ChannelLayout::Surround714;
  config.decoder = &k_vbap_panner;
  config.ramp_frames = 720;  // longer than a block, so ramps cross blocks and are overtaken
  config.limiter = LimiterMode::Off;
  Mixer mixer(clips, config);
  REQUIRE(mixer.layout() == ChannelLayout::Surround714);
  const Vector<f32> tone = exact_sine(4800, 48, 0.3f);
  const Vector<f32> pair = lcg_noise(9600, 13, 0.2f);
  const ClipHandle tone_clip = clips.add_pcm(Id128{44, 1}, tone, 1);
  const ClipHandle pair_clip = clips.add_pcm(Id128{44, 2}, pair, 2);

  constexpr u32 k_moving = 6;
  const f32 heights[k_moving] = {0.0f, 1.5f, -1.5f, 4.0f, -4.0f, 0.5f};
  VoiceHandle moving[k_moving];
  VoiceHandle flat_voice;
  Vector<f32> all;
  Vector<f32> block;
  block.resize_exact(k_session_frames * mixer.channels());
  for (u32 b = 0; b < k_session_blocks; ++b) {
    mixer.update();
    for (u32 v = 0; v < k_moving; ++v) {
      if (v == 2u && b > 30u) continue;  // stopped at block 30
      SourceSpatial s;
      // Round a square, which needs no trigonometry: one side in ten blocks.
      const u32 at = b + v * 7u;
      const f32 along = static_cast<f32>(at % 10u) * 0.4f - 2.0f;
      const u32 side = at / 10u % 4u;
      const Vec3 corners[4] = {Vec3{along, heights[v], -2.0f}, Vec3{2.0f, heights[v], along},
                               Vec3{-along, heights[v], 2.0f}, Vec3{-2.0f, heights[v], -along}};
      s.position = v == 5u && b == 12u ? Vec3{} : corners[side];
      s.max_distance = 30.0f;
      s.spread = v == 1u ? 0.4f : 0.0f;
      if (b == 0) {
        PlayParams p;
        p.clip = v == 3u ? pair_clip : tone_clip;
        p.loop = true;
        p.pitch = 0.8f + 0.11f * static_cast<f32>(v);
        p.gain = 0.5f;
        p.source = s;
        moving[v] = mixer.play(p);
        REQUIRE_FALSE(moving[v].is_null());
      } else {
        mixer.set_source(moving[v], s);
      }
    }
    if (b == 3) {
      PlayParams p;
      p.clip = pair_clip;
      p.loop = true;
      p.gain = 0.4f;
      p.pan = -0.4f;
      p.source.flags = k_source_2d;
      flat_voice = mixer.play(p);
      p.clip = tone_clip;
      p.source.mapping = ChannelMapping::Direct;
      REQUIRE_FALSE(mixer.play(p).is_null());
      REQUIRE_FALSE(flat_voice.is_null());
    }
    if (b == 9) {
      VoiceParams v;
      v.gain = 0.2f;
      v.pan = 0.7f;
      v.loop = true;
      mixer.set_params(flat_voice, v);
    }
    if (b == 14) mixer.set_bus_gain(k_bus_sfx, 0.6f);
    if (b >= 16 && b < 26) {
      Listener l;
      l.position = Vec3{0.1f * static_cast<f32>(b - 16u), 0.0f, 0.0f};
      l.forward = Vec3{0.2f * static_cast<f32>(b - 16u), 0.1f, -1.0f};
      l.up = Vec3{0.0f, 1.0f, 0.05f * static_cast<f32>(b - 16u)};
      mixer.set_listener(l);
    }
    if (b == 30) mixer.stop(moving[2]);
    u32 done = 0;
    for (const u32 n : calls) {
      mixer.render(block.data() + static_cast<usize>(done) * mixer.channels(), n);
      done += n;
    }
    REQUIRE(done == k_session_frames);
    all.append(std::span<const f32>(block.data(), block.size()));
  }
  CHECK(mixer.stats().stale_commands == 0u);
  CHECK(mixer.control_stats().events > 0u);  // the stopped voice faded out and ended
  return all;
}

// One value for every toolchain, taken from MSVC's debug build on 2026-12-24; GCC and Clang have not
// reproduced it yet. No C library transcendental is on the path, so one that differs has found a
// fault.
constexpr u64 k_session_hash_714 = 0xdb480f4fd6ee375bull;

}  // namespace

// Two devices with different periods, given the same commands at the same frames. Fails when a gain
// ramps by the call instead of by the ramp's own frames, or when anything of the panner's is worked
// out once a call and carried to the next.
TEST_CASE("vbap: a session on 7.1.4 mixes to the same bytes whatever the render calls' sizes") {
  constexpr u32 whole[] = {480};
  constexpr u32 thirds[] = {160, 160, 160};
  constexpr u32 ragged[] = {7, 473};
  const Vector<f32> once = run_session_714(whole);
  CHECK(loudest({once.data(), once.size()}) > 0.05f);
  CHECK(run_session_714(whole) == once);
  CHECK(run_session_714(thirds) == once);
  CHECK(run_session_714(ragged) == once);
}

// Fails when any bit of the session moves: the spans, the solve, the blends, the ramp, the layout
// table or the mixer round them. A commit that moves it says why.
TEST_CASE("vbap: the session on 7.1.4 is its own pinned output") {
  constexpr u32 whole[] = {480};
  const Vector<f32> once = run_session_714(whole);
  REQUIRE(once.size() ==
          k_session_blocks * k_session_frames * layout_channels(ChannelLayout::Surround714));
  const u64 hash = hash_mix(ChannelLayout::Surround714, {once.data(), once.size()});
  CHECK_MESSAGE(hash == k_session_hash_714, "the session's hash is " << hex64(hash));
}
