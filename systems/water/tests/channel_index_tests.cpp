// Many channels' stretches by place (roadmap W234; docs/subsystems/water_live.md, "Beside baked
// water"; channel.h, `ChannelIndex`): at every cell centre asked, `channel_at` over the span the
// index gives answers inside or outside the sheet exactly as the scan of the whole line does, round
// ends included, on the brook the live domain's meets cases stand beside and on a generated scene
// of several hundred channels; and the stretches the index has looked at, against the scan's. Held
// by counts, never by a clock. No device.
#include <core/math/world.h>
#include <domain/scene_gen/water_channel.h>
#include <systems/water/channel.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <schemas/scene.h>
#include <span>
#include <string>

using namespace engine;

namespace {

// One station of a solved channel written by hand: a place, its level, its wet reach either side.
struct Station {
  f64 x;
  f64 y;
  f64 z;
  f32 wet;
  u16 flags;
};

scene::WaterChannel solved(const std::string& name, const Vector<Station>& stations) {
  scene::WaterChannel c;
  c.name = name;
  for (const Station& s : stations) {
    c.points.push_back(WorldPos{s.x, s.y, s.z});
    c.width_m.push_back(2.0f * s.wet + 2.0f);
    c.depth_m.push_back(0.3f);
    c.slope.push_back(0.001f);
    c.discharge_m3s.push_back(0.4f);
    c.speed_mps.push_back(0.6f);
    c.froude.push_back(0.35f);
    c.wet_left_m.push_back(s.wet);
    c.wet_right_m.push_back(s.wet);
    c.flags.push_back(s.flags);
  }
  return c;
}

// The channels read, their lines, and their round ends set as the scene's reader and the live
// domain's host set them (S108: `channel_joins` once every channel is read, then the lines again).
struct Scene {
  Vector<water::Channel> channel;
  Vector<water::ChannelLine> line;
  u32 round_ends = 0;
};

void read_all(const Vector<scene::WaterChannel>& blocks, Scene& out) {
  const u32 n = static_cast<u32>(blocks.size());
  out.channel.resize(n, water::Channel{});
  out.line.resize(n, water::ChannelLine{});
  for (u32 k = 0; k < n; ++k) {
    std::string error;
    REQUIRE_MESSAGE(water::read_channel(blocks[k], out.channel[k], &error), error);
    out.line[k] = water::channel_line(out.channel[k]);
  }
  Vector<u8> caps(n * 2);
  const std::span<const water::Channel> channels(out.channel.data(), out.channel.size());
  const std::span<const water::ChannelLine> lines(out.line.data(), out.line.size());
  for (u32 k = 0; k < n; ++k) {
    bool head = false;
    bool tail = false;
    (void)water::channel_joins(channels, lines, k, head, tail);
    caps[2 * k] = head ? 1 : 0;
    caps[2 * k + 1] = tail ? 1 : 0;
  }
  for (u32 k = 0; k < n; ++k) {
    out.channel[k].cap_head = caps[2 * k] != 0;
    out.channel[k].cap_tail = caps[2 * k + 1] != 0;
    out.round_ends += caps[2 * k] + caps[2 * k + 1];
    out.line[k] = water::channel_line(out.channel[k]);
  }
}

// What a run of questions found: how many asked, how many the scan answered inside the sheet, how
// many the index answered otherwise, how many the index answered with no call, and the stretches
// each looked at.
struct Tally {
  u64 asked = 0;
  u64 inside = 0;
  u64 differ = 0;
  u64 none_near = 0;
  u64 scan_stretches = 0;
  u64 index_stretches = 0;
};

// The host's question (live_water_view.cpp, `baked_drawn_at`) both ways at world (x, z).
void ask(const Scene& s, const water::ChannelIndex& index, u32 k, f64 x, f64 z, Tally& t) {
  const water::Channel& c = s.channel[k];
  const u32 stretches = static_cast<u32>(c.points.size()) - 1;
  const f32 lx = static_cast<f32>(x - c.origin.x);
  const f32 lz = static_cast<f32>(z - c.origin.z);
  const bool scan = water::channel_at(c, s.line[k], lx, lz).inside > 0.0f;
  u32 first = 0;
  u32 last = 0;
  bool indexed = false;
  if (water::channel_index_span(index, k, x, z, first, last)) {
    last = std::min(last, stretches - 1);
    t.index_stretches += last - first + 1;
    indexed = water::channel_at(c, s.line[k], lx, lz, first, last).inside > 0.0f;
  } else {
    ++t.none_near;
  }
  ++t.asked;
  t.scan_stretches += stretches;
  if (scan) ++t.inside;
  if (scan != indexed) ++t.differ;
}

// Every cell centre of a grid of `cell` metres over [x0, x1] x [z0, z1] that lies within channel
// k's line bounds grown by `grow` (the rough footprint a host asks), or every one with `grow` < 0.
void ask_grid(const Scene& s, const water::ChannelIndex& index, u32 k, f64 x0, f64 z0, f64 x1,
              f64 z1, f64 cell, f64 grow, Tally& t) {
  const water::Channel& c = s.channel[k];
  const water::ChannelLine& l = s.line[k];
  const u32 nx = static_cast<u32>(std::round((x1 - x0) / cell));
  const u32 nz = static_cast<u32>(std::round((z1 - z0) / cell));
  for (u32 j = 0; j < nz; ++j) {
    const f64 z = z0 + (j + 0.5) * cell;
    const f64 lo_z = c.origin.z + static_cast<f64>(l.lo.y) - grow;
    const f64 hi_z = c.origin.z + static_cast<f64>(l.hi.y) + grow;
    if (grow >= 0.0 && (z < lo_z || z > hi_z)) continue;
    for (u32 i = 0; i < nx; ++i) {
      const f64 x = x0 + (i + 0.5) * cell;
      const f64 lo_x = c.origin.x + static_cast<f64>(l.lo.x) - grow;
      const f64 hi_x = c.origin.x + static_cast<f64>(l.hi.x) + grow;
      if (grow >= 0.0 && (x < lo_x || x > hi_x)) continue;
      ask(s, index, k, x, z, t);
    }
  }
}

// A generator of the same numbers on every toolchain (a 64-bit LCG, its high bits), in [0, 1).
struct Draw {
  u64 state = 0x2545f4914f6cdd1dull;
  f64 next() {
    state = state * 6364136223846793005ull + 1442695040888963407ull;
    return static_cast<f64>(state >> 11) * (1.0 / 9007199254740992.0);
  }
  f64 in(f64 lo, f64 hi) { return lo + (hi - lo) * next(); }
};

}  // namespace

TEST_CASE("channel index: the brook beside the live domain answers as the scan, cell for cell") {
  // The meets cases' brook (apps/engine_view/tests/live_water_meets_tests.cpp): along world x at
  // z = 3, a wet reach of 1 m either side, three stations 16 m apart; the domain from (-6, -2),
  // 12 m along x and here 6 m along z so its sheet is inside, of 0.25 m cells, indexed as the host
  // indexes it: the domain grown by the open edges' two rows of cells.
  Vector<scene::WaterChannel> blocks;
  blocks.push_back(solved(
      "brook", {{-16.0, 0.2, 3.0, 1.0f, 0}, {0.0, 0.2, 3.0, 1.0f, 0}, {16.0, 0.2, 3.0, 1.0f, 0}}));
  Scene s;
  read_all(blocks, s);
  const f64 cell = 0.25;
  const f64 past = 2.0 * cell;
  const water::ChannelIndex index =
      water::channel_index(std::span<const water::Channel>(s.channel.data(), s.channel.size()),
                           std::span<const water::ChannelLine>(s.line.data(), s.line.size()),
                           -6.0 - past, -2.0 - past, 6.0 + past, 4.0 + past);
  Tally t;
  ask_grid(s, index, 0, -6.0 - past, -2.0 - past, 6.0 + past, 4.0 + past, cell, -1.0, t);
  MESSAGE("brook: " << t.asked << " asked, " << t.inside << " inside the sheet, " << t.none_near
                    << " with no stretch near; stretches the scan looked at " << t.scan_stretches
                    << ", the index " << t.index_stretches);
  CHECK(t.asked == 52u * 28u);
  CHECK(t.inside > 0u);
  CHECK(t.inside < t.asked);
  CHECK(t.differ == 0u);
  // Outside the index's rectangle the whole line is asked: the same answers.
  Tally far;
  ask_grid(s, index, 0, -16.0, 1.0, -8.0, 5.0, cell, -1.0, far);
  CHECK(far.differ == 0u);
  CHECK(far.inside > 0u);
  CHECK(far.index_stretches == far.scan_stretches);
}

TEST_CASE("channel index: several hundred channels answer as the scan, round ends included") {
  // 360 channels over a square 200 m a side round a domain 48 m a side at its centre: straight and
  // bent, three to nine stations 4 to 12 m apart, a wet reach of 0.3 to 3 m; every third starts on
  // a station of an earlier channel and every fifth ends on one (so `channel_joins` makes round
  // ends there), a few stations stand over a bank (stretches not drawn, no margin), and many lie
  // wholly outside the domain.
  Draw draw;
  Vector<scene::WaterChannel> blocks;
  for (u32 k = 0; k < 360; ++k) {
    Vector<Station> st;
    const u32 count = 3 + static_cast<u32>(draw.in(0.0, 7.0));
    f64 x = draw.in(-100.0, 100.0);
    f64 z = draw.in(-100.0, 100.0);
    if (k % 3 == 1 && !blocks.empty()) {
      const scene::WaterChannel& o =
          blocks[static_cast<u32>(draw.in(0.0, static_cast<f64>(blocks.size())))];
      const WorldPos p =
          o.points[static_cast<u32>(draw.in(0.0, static_cast<f64>(o.points.size())))];
      x = p.x;
      z = p.z;
    }
    f64 heading = draw.in(0.0, 6.283185307179586);
    const f64 bend = k % 4 == 0 ? 0.0 : draw.in(0.1, 0.7);
    const f32 wet = static_cast<f32>(draw.in(0.3, 3.0));
    f64 y = 5.0;
    for (u32 i = 0; i < count; ++i) {
      const u16 flags =
          static_cast<u16>((k % 7 == 3 && (i == 1 || i == 2)) ? scene_gen::k_channel_over_bank : 0);
      st.push_back(Station{x, y, z, wet, flags});
      const f64 step = draw.in(4.0, 12.0);
      heading += bend * draw.in(-1.0, 1.0);
      x += step * std::cos(heading);
      z += step * std::sin(heading);
      y -= 0.01 * step;
    }
    if (k % 5 == 2 && !blocks.empty()) {
      const scene::WaterChannel& o =
          blocks[static_cast<u32>(draw.in(0.0, static_cast<f64>(blocks.size())))];
      const WorldPos p =
          o.points[static_cast<u32>(draw.in(0.0, static_cast<f64>(o.points.size())))];
      const Station& before = st[st.size() - 1];
      if (std::hypot(p.x - before.x, p.z - before.z) > 0.5)
        st.push_back(Station{p.x, before.y - 0.05, p.z, wet, 0});
    }
    blocks.push_back(solved("c" + std::to_string(k), st));
  }
  Scene s;
  read_all(blocks, s);
  MESSAGE("generated: " << s.channel.size() << " channels, " << s.round_ends << " round ends");
  CHECK(s.round_ends >= 50u);
  const f64 cell = 0.5;
  const f64 past = 2.0 * cell;
  const f64 x0 = -24.0 - past, z0 = -24.0 - past, x1 = 24.0 + past, z1 = 24.0 + past;
  const water::ChannelIndex index = water::channel_index(
      std::span<const water::Channel>(s.channel.data(), s.channel.size()),
      std::span<const water::ChannelLine>(s.line.data(), s.line.size()), x0, z0, x1, z1);
  // Each channel at the cells its rough footprint covers (its line's bounds grown by its reach and
  // a metre), as a host asks it.
  Tally t;
  u32 near = 0;
  for (u32 k = 0; k < static_cast<u32>(s.channel.size()); ++k) {
    const f64 grow =
        static_cast<f64>(s.line[k].widest) + static_cast<f64>(water::k_channel_under_bank_m) + 1.0;
    const u64 before = t.asked;
    ask_grid(s, index, k, x0, z0, x1, z1, cell, grow, t);
    if (t.asked > before) ++near;
  }
  const f64 ratio = static_cast<f64>(t.index_stretches) / static_cast<f64>(t.scan_stretches);
  MESSAGE("generated: " << near << " channels near the domain, " << t.asked << " asked, "
                        << t.inside << " inside a sheet, " << t.none_near
                        << " with no stretch near; stretches the scan looked at "
                        << t.scan_stretches << ", the index " << t.index_stretches << " (ratio "
                        << ratio << ")");
  CHECK(near >= 40u);
  CHECK(near < s.channel.size());
  CHECK(t.inside > 1000u);
  CHECK(t.differ == 0u);
  // A scan looks at every stretch of every question (ratio 1); the index at a few near each.
  CHECK(t.index_stretches * 3 <= t.scan_stretches);
  // Every 24th channel at every cell of the indexed rectangle and a ring 8 m past it, which the
  // index does not hold (asked of the whole line there).
  Tally all;
  for (u32 k = 0; k < static_cast<u32>(s.channel.size()); k += 24)
    ask_grid(s, index, k, x0 - 8.0, z0 - 8.0, x1 + 8.0, z1 + 8.0, cell, -1.0, all);
  CHECK(all.differ == 0u);
  CHECK(all.none_near > 0u);
}
