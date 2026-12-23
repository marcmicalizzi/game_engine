// The vector-base amplitude panner (`k_vbap_panner`, decoder.h; roadmap S40). What it does and why
// it is shaped this way is docs/subsystems/audio.md, "The vector-base panner"; what each piece of
// arithmetic is for is here.
//
// A direction p is written as a weighted sum of the directions of the speakers whose span holds it,
// p = g L with a speaker a row of L, so the weights are g = p L^-1. Which speakers go together is a
// function of the layout alone, so `prepare` finds the spans once and keeps each one's inverse, and
// a block only multiplies.
//
// The spans are the faces of the solid whose corners are the speakers (on a flat layout, the edges
// of the polygon): they meet edge to edge and never overlap, so a direction on the border of two
// gets the same gains from either and nothing jumps as a source crosses it. A set of speakers is a
// face when the plane through them has every other speaker on its inner side. Four speakers in one
// plane (the four height speakers of 7.1.4, and its back speakers with the back pair of heights)
// would make every split of the four a face, so each speaker is taken as standing a hair further in
// the higher its channel index, by an amount no angle notices; that settles which diagonal is used
// from the layout's own channel order, the same on every machine.
//
// Everything is +, -, *, / and sqrt (ADR-0035), so the table and the gains are the same bits on
// every toolchain. A decode allocates nothing, locks nothing and logs nothing.
#include "decode_ramp.h"

#include <core/base/assert.h>
#include <domain/audio/decoder.h>

#include <cmath>

namespace engine::audio {

namespace {

constexpr u32 k_channels = k_max_layout_channels;

// ---- the table: what `prepare` makes of a layout ------------------------------------------------
//
// Floats, because the mixer keeps it as it keeps the state; channel numbers and counts are exact.
constexpr u32 k_max_pairs = k_channels;               // a ring of n speakers has n edges
constexpr u32 k_max_triplets = 2u * k_channels - 4u;  // a solid of n corners has at most 2n - 4
constexpr u32 k_pair_floats = 6;                      // two channels, a 2x2
constexpr u32 k_triplet_floats = 12;                  // three channels, a 3x3

constexpr u32 k_positioned = 0;     // speakers with a direction: every one but the LFE
constexpr u32 k_pair_count = 1;     // pairs of the ear-height ring
constexpr u32 k_triplet_count = 2;  // triplets; 0 on a flat layout
constexpr u32 k_even = 4;           // [channels]: every positioned speaker alike, at unit power
constexpr u32 k_ring_even = k_even + k_channels;      // [channels]: the ear-height speakers alike
constexpr u32 k_pairs = k_ring_even + k_channels;     // [k_max_pairs][k_pair_floats]
constexpr u32 k_triplets = k_pairs + k_max_pairs * k_pair_floats;
constexpr u32 k_table_floats = k_triplets + k_max_triplets * k_triplet_floats;

// ---- the state: one source's gains --------------------------------------------------------------
//
// Source channel s to layout channel c at [s * k_channels + c], twice over as the stereo panner
// keeps its four, and how far into the ramp they are.
constexpr u32 k_gains = 2u * k_channels;
constexpr u32 k_start = 0;
constexpr u32 k_target = k_gains;
constexpr u32 k_elapsed = 2u * k_gains;
constexpr u32 k_state_floats = k_elapsed + 1u;

// A gain this close to zero is zero: 100 dB down, and well over what f32 rounding leaves on a
// speaker the source has nothing to do with. It is also how far outside a span a direction may
// round and still be in it, and how much shorter than one its level part may round and still be in
// the plane of the ears.
constexpr f32 k_silent = 1e-5f;

// A gain on its way to zero this small has arrived (200 dB down). A source that moves again before
// its ramp ends restarts every ramp from where it had got to, so without this the speakers it has
// left would only ever approach zero, be written all the while, and end as denormals. Whether the
// calling thread flushes those is its caller's affair, and nothing here counts on it.
constexpr f32 k_gone = 1e-10f;

bool positioned(const LayoutInfo& layout, u32 channel) noexcept {
  return layout.speakers[channel] != Speaker::LowFrequency;
}

u32 positioned_count(const LayoutInfo& layout) noexcept {
  u32 count = 0;
  for (u32 c = 0; c < layout.channels; ++c)
    count += positioned(layout, c) ? 1u : 0u;
  return count;
}

bool vbap_supports(ChannelLayout layout) noexcept {
  return layout != ChannelLayout::Unknown && positioned_count(layout_info(layout)) >= 2u;
}

struct Axis {
  f64 x = 0.0;
  f64 y = 0.0;
  f64 z = 0.0;
};

Axis cross_axis(const Axis& a, const Axis& b) noexcept {
  return Axis{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

f64 dot_axis(const Axis& a, const Axis& b) noexcept { return a.x * b.x + a.y * b.y + a.z * b.z; }

// Speakers opposite each other, or three in one plane with the listener, span nothing: their
// determinant is zero but for rounding. The least of a shipped layout's real spans is over 0.3.
constexpr f64 k_least_determinant = 1e-3;

void vbap_prepare(const LayoutInfo& layout, f32* table) noexcept {
  // The positioned speakers, their directions, and each one's hair of distance (above): the plane
  // through a set of speakers is the u with u . speaker = reach on each of them.
  u32 channel[k_channels] = {};
  Axis axis[k_channels];
  f64 reach[k_channels] = {};
  bool on_ring[k_channels] = {};
  u32 count = 0;
  u32 ring = 0;
  for (u32 c = 0; c < layout.channels; ++c) {
    if (!positioned(layout, c)) continue;
    const Vec3 d = speaker_direction(layout, c);
    channel[count] = c;
    axis[count] = Axis{static_cast<f64>(d.x), static_cast<f64>(d.y), static_cast<f64>(d.z)};
    reach[count] = 1.0 + static_cast<f64>(c * c) / 16384.0;
    on_ring[count] = layout.elevation[c] <= 0.0f;
    ring += on_ring[count] ? 1u : 0u;
    ++count;
  }
  table[k_positioned] = static_cast<f32>(count);
  const f32 even = count != 0 ? 1.0f / std::sqrt(static_cast<f32>(count)) : 0.0f;
  const f32 ring_even = ring != 0 ? 1.0f / std::sqrt(static_cast<f32>(ring)) : 0.0f;
  for (u32 i = 0; i < count; ++i) {
    table[k_even + channel[i]] = even;
    table[k_ring_even + channel[i]] = on_ring[i] ? ring_even : 0.0f;
  }

  // The ring's pairs, by their horizontal directions.
  u32 pairs = 0;
  for (u32 i = 0; i < count; ++i) {
    for (u32 j = i + 1u; j < count; ++j) {
      if (!on_ring[i] || !on_ring[j]) continue;
      const Axis& a = axis[i];
      const Axis& b = axis[j];
      const f64 det = a.x * b.z - a.z * b.x;
      if (std::fabs(det) < k_least_determinant) continue;
      const f64 ux = (reach[i] * b.z - reach[j] * a.z) / det;
      const f64 uz = (reach[j] * a.x - reach[i] * b.x) / det;
      bool face = true;
      for (u32 k = 0; k < count; ++k) {
        if (k == i || k == j || !on_ring[k]) continue;
        if (ux * axis[k].x + uz * axis[k].z > reach[k]) face = false;
      }
      if (!face || pairs == k_max_pairs) continue;
      f32* row = table + k_pairs + pairs * k_pair_floats;
      row[0] = static_cast<f32>(channel[i]);
      row[1] = static_cast<f32>(channel[j]);
      row[2] = static_cast<f32>(b.z / det);  // gain of i: x * row[2] + z * row[3]
      row[3] = static_cast<f32>(-b.x / det);
      row[4] = static_cast<f32>(-a.z / det);  // gain of j: x * row[4] + z * row[5]
      row[5] = static_cast<f32>(a.x / det);
      ++pairs;
    }
  }
  table[k_pair_count] = static_cast<f32>(pairs);

  // The triplets, over every positioned speaker. A flat layout has none: any three of its speakers
  // are in one plane with the listener.
  u32 triplets = 0;
  for (u32 i = 0; i < count; ++i) {
    for (u32 j = i + 1u; j < count; ++j) {
      for (u32 k = j + 1u; k < count; ++k) {
        const Axis jk = cross_axis(axis[j], axis[k]);
        const Axis ki = cross_axis(axis[k], axis[i]);
        const Axis ij = cross_axis(axis[i], axis[j]);
        const f64 det = dot_axis(axis[i], jk);
        if (std::fabs(det) < k_least_determinant) continue;
        const Axis plane{(reach[i] * jk.x + reach[j] * ki.x + reach[k] * ij.x) / det,
                         (reach[i] * jk.y + reach[j] * ki.y + reach[k] * ij.y) / det,
                         (reach[i] * jk.z + reach[j] * ki.z + reach[k] * ij.z) / det};
        bool face = true;
        for (u32 m = 0; m < count; ++m) {
          if (m == i || m == j || m == k) continue;
          if (dot_axis(plane, axis[m]) > reach[m]) face = false;
        }
        if (!face || triplets == k_max_triplets) continue;
        f32* row = table + k_triplets + triplets * k_triplet_floats;
        row[0] = static_cast<f32>(channel[i]);
        row[1] = static_cast<f32>(channel[j]);
        row[2] = static_cast<f32>(channel[k]);
        const Axis inverse[3] = {jk, ki, ij};
        for (u32 r = 0; r < 3; ++r) {
          row[3u + r * 3u] = static_cast<f32>(inverse[r].x / det);
          row[4u + r * 3u] = static_cast<f32>(inverse[r].y / det);
          row[5u + r * 3u] = static_cast<f32>(inverse[r].z / det);
        }
        ++triplets;
      }
    }
  }
  table[k_triplet_count] = static_cast<f32>(triplets);
}

// ---- one direction's gains ----------------------------------------------------------------------

// `gains` scaled so that their squares sum to one. They are never negative and never all zero.
void to_unit_power(f32* gains, u32 channels) noexcept {
  f32 power = 0.0f;
  for (u32 c = 0; c < channels; ++c)
    power += gains[c] * gains[c];
  if (!(power > 0.0f)) return;
  const f32 scale = 1.0f / std::sqrt(power);
  for (u32 c = 0; c < channels; ++c)
    gains[c] *= scale;
}

// The span whose smallest gain is the largest, which on spans that do not overlap is the one that
// holds the direction, written into `gains` (zeros) at unit power. `size` speakers a span. False,
// with `gains` untouched, when none holds it.
bool pan_in_spans(const f32* spans, u32 count, u32 size, Vec3 direction, f32* gains,
                  u32 channels) noexcept {
  const u32 floats = size == 2u ? k_pair_floats : k_triplet_floats;
  f32 best_least = -k_silent;
  const f32* best_row = nullptr;
  f32 best[3] = {0.0f, 0.0f, 0.0f};
  for (u32 s = 0; s < count; ++s) {
    const f32* row = spans + s * floats;
    f32 g[3] = {0.0f, 0.0f, 0.0f};
    if (size == 2u) {
      g[0] = direction.x * row[2] + direction.z * row[3];
      g[1] = direction.x * row[4] + direction.z * row[5];
    } else {
      g[0] = direction.x * row[3] + direction.y * row[4] + direction.z * row[5];
      g[1] = direction.x * row[6] + direction.y * row[7] + direction.z * row[8];
      g[2] = direction.x * row[9] + direction.y * row[10] + direction.z * row[11];
    }
    f32 least = g[0] < g[1] ? g[0] : g[1];
    if (size == 3u && g[2] < least) least = g[2];
    if (least > best_least) {
      best_least = least;
      best_row = row;
      for (u32 k = 0; k < 3; ++k)
        best[k] = g[k];
    }
  }
  if (best_row == nullptr) return false;
  for (u32 k = 0; k < size; ++k)
    gains[static_cast<u32>(best_row[k])] = best[k] > k_silent ? best[k] : 0.0f;
  to_unit_power(gains, channels);
  return true;
}

// The gains of a point source at `direction` (unit, or zero for a source on the listener), spread
// by `spread`, over the layout's channels, at unit power.
void pan_direction(const f32* table, Vec3 direction, f32 spread, u32 channels,
                   f32* gains) noexcept {
  for (u32 c = 0; c < channels; ++c)
    gains[c] = 0.0f;
  const f32* even = table + k_even;
  if (direction.x == 0.0f && direction.y == 0.0f && direction.z == 0.0f) {
    for (u32 c = 0; c < channels; ++c)
      gains[c] = even[c];
    return;
  }

  const u32 triplets = static_cast<u32>(table[k_triplet_count]);
  bool found = false;
  if (triplets != 0 && direction.y >= 0.0f)
    found = pan_in_spans(table + k_triplets, triplets, 3, direction, gains, channels);
  if (!found) {
    // Off the plane of a flat layout, or below a layout with heights: no span holds the direction.
    // It keeps its azimuth, on the ear-height pair that holds that, and the part of it that points
    // away from the plane goes to the whole ring alike, until straight up or down is all ring.
    const f32 level = std::sqrt(direction.x * direction.x + direction.z * direction.z);
    const f32* ring_even = table + k_ring_even;
    f32 kept = 0.0f;
    if (level > 1e-6f) {
      const Vec3 flat{direction.x / level, 0.0f, direction.z / level};
      const u32 pairs = static_cast<u32>(table[k_pair_count]);
      // A unit direction in the plane often has a level part of 1 - 2^-24. Taken as it is, that
      // gives every other speaker of the ring a gain of about 1e-8: nothing to hear, and a write
      // to each of them for every frame.
      if (pan_in_spans(table + k_pairs, pairs, 2, flat, gains, channels))
        kept = 1.0f - level > k_silent ? level : 1.0f;
    }
    for (u32 c = 0; c < channels; ++c)
      gains[c] = gains[c] * kept + ring_even[c] * (1.0f - kept);
    to_unit_power(gains, channels);
  }

  const f32 wide = spread > 0.0f ? (spread < 1.0f ? spread : 1.0f) : 0.0f;
  if (wide > 0.0f) {
    for (u32 c = 0; c < channels; ++c)
      gains[c] = gains[c] * (1.0f - wide) + even[c] * wide;
    to_unit_power(gains, channels);
  }
}

// ---- the decode ---------------------------------------------------------------------------------

// A stereo clip in the world: each channel is a source of its own, where a stereo pair's speakers
// would stand about the source's direction — 30 degrees to either side, format.h's stereo row —
// turned about the listener's vertical.
constexpr f32 k_half_width_sin = 0.5f;
constexpr f32 k_half_width_cos = 0.8660254f;

Vec3 turned(Vec3 d, f32 sine) noexcept {
  return Vec3{d.x * k_half_width_cos + d.z * sine, d.y, d.z * k_half_width_cos - d.x * sine};
}

void vbap_decode(const DecodeInput& in, const LayoutInfo& layout, f32* state, f32* out) noexcept {
  ENGINE_ASSERT(in.table != nullptr, "the vector-base panner needs the table its prepare fills");
  const f32* table = in.table;
  // Two positioned speakers are the stereo panner's own case, and stay it to the last bit.
  if (table[k_positioned] < 3.0f) {
    k_stereo_panner.decode(in, layout, state, out);
    return;
  }

  // Targets: source channel s to layout channel c at t[s * k_channels + c]. A source heading for
  // silence needs no direction.
  const u32 channels = layout.channels;
  const u32 signals = in.channels == 1 ? 1u : 2u;
  f32 t[k_gains] = {};
  if (in.two_d) {
    // As the stereo panner maps it: a 2D source is not in the room, so the room's other speakers
    // are nothing to do with it.
    const bool direct = in.mapping == ChannelMapping::Direct;
    const u32 a = direct ? 0u : static_cast<u32>(layout.front_left);
    const u32 b = direct ? 1u : static_cast<u32>(layout.front_right);
    if (signals == 1) {
      if (direct) {
        t[a] = in.gain;
      } else {
        const PanGains g = pan_constant_power(in.pan);
        t[a] = in.gain * g.left;
        t[b] = in.gain * g.right;
      }
    } else if (direct) {
      t[a] = in.gain;
      t[k_channels + b] = in.gain;
    } else {
      const PanGains g = pan_balance(in.pan);
      t[a] = in.gain * g.left;
      t[k_channels + b] = in.gain * g.right;
    }
  } else if (in.gain != 0.0f) {
    const Vec3 d = in.spatial.direction;
    if (signals == 1) {
      pan_direction(table, d, in.spatial.spread, channels, t);
    } else {
      pan_direction(table, turned(d, k_half_width_sin), in.spatial.spread, channels, t);
      pan_direction(table, turned(d, -k_half_width_sin), in.spatial.spread, channels,
                    t + k_channels);
    }
    for (u32 g = 0; g < k_gains; ++g)
      t[g] *= in.gain;
  }

  // The ramp, as the stereo panner runs it (decode_ramp.h): one clock for all of a source's gains.
  f32* start = state + k_start;
  f32* target = state + k_target;
  const u32 ramp = in.ramp_frames != 0 ? in.ramp_frames : 1u;
  u32 elapsed = static_cast<u32>(state[k_elapsed]);
  bool moved = false;
  for (u32 g = 0; g < k_gains; ++g)
    moved = moved || t[g] != target[g];
  if (in.fresh) {
    for (u32 g = 0; g < k_gains; ++g) {
      start[g] = t[g];
      target[g] = t[g];
    }
    elapsed = ramp;
  } else if (moved) {
    // A 2D source keeps the stereo panner's bytes, so its gains are left as that ramps them.
    for (u32 g = 0; g < k_gains; ++g) {
      const f32 now = ramp_gain(start[g], target[g], elapsed, ramp);
      start[g] = t[g] == 0.0f && now < k_gone && !in.two_d ? 0.0f : now;
      target[g] = t[g];
    }
    elapsed = 0;
  }

  const u32 frames = in.frames;
  const u32 left = elapsed + 1u < ramp ? ramp - 1u - elapsed : 0u;
  const u32 ramped = left < frames ? left : frames;
  const u32 k0 = elapsed;
  state[k_elapsed] = static_cast<f32>(elapsed + frames < ramp ? elapsed + frames : ramp);

  // Only the speakers with something to say: at most three a channel for a point source at rest,
  // the old span's with the new one's while it crosses, and none for a source at rest at zero.
  const f32 r = static_cast<f32>(ramp);
  for (u32 s = 0; s < signals; ++s) {
    for (u32 c = 0; c < channels; ++c) {
      const f32 from = start[s * k_channels + c];
      const f32 to = target[s * k_channels + c];
      if (ramped != 0 && (from != 0.0f || to != 0.0f)) {
        add_ramped1(in.signal + s, signals, ramped, k0, out, channels, c, from, (to - from) / r);
      }
      if (to != 0.0f) add_constant1(in.signal + s, signals, ramped, frames, out, channels, c, to);
    }
  }
}

}  // namespace

const Decoder k_vbap_panner{"vbap_panner", k_state_floats, &vbap_supports, &vbap_decode,
                            k_table_floats, &vbap_prepare};

}  // namespace engine::audio
