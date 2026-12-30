#include "live_water_view.h"

#include "fly_camera.h"
#include "main_thread_call.h"
#include "walk.h"

#include <core/json/json.h>
#include <systems/renderer/scene.h>

#include <cmath>
#include <cstdio>
#include <memory>
#include <schemas/scene.h>

// docs/subsystems/water_live.md, "A scene's domain"; ADR-0081 decisions 5, 13 and 15. The one
// place engine-view reads ENGINE_VIEW_WATER_LIVE, once: the capability's half below, the build
// without it after the `#else`. The block comes from the renderer's one read of the scene's file
// (`renderer::SceneData::live_water`): this file opens no scene file of its own.

#if ENGINE_VIEW_WATER_LIVE

#include <domain/gfx/resources.h>
#include <domain/scene_gen/scene_gen.h>
#include <domain/scene_gen/tile_source.h>
#include <domain/sim/scheduler.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/frame_step.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/terrain.h>
#include <systems/renderer/terrain_tiles.h>
#include <systems/renderer/water_live_detail.h>
#include <systems/water_live/live_water.h>
#include <systems/water_live/mixed_area.h>
#include <systems/water_live/tile_bodies.h>
#include <systems/water_live/tiles.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <span>

namespace engine::view {
namespace {
// W246 and W273: what the first reading of a water took (the channels' read, round ends and index;
// a body's read, flood, footprint and rim's plan), the outline questions a body asked, and the
// ground that reading read: its reads and the world's tiles they fell in, counted, not timed.
struct FootprintCost {
  f64 read_ms = 0.0;
  u64 outline_tests = 0;
  u64 ground_reads = 0;
  u64 ground_tiles = 0;
  u32 rim_plans = 0;
};
}  // namespace
}  // namespace engine::view

#if ENGINE_VIEW_WATER
#include <core/containers/hash_set.h>
#include <systems/water/channel.h>
#include <systems/water/water.h>

namespace engine::view {
namespace {

// W273: the rule's ground, counted. Every read the footprints make of the ground goes through
// here; while `counting`, each read's tile of the world's tile grid (`tile_mm`, 0 for a ground
// not drawn from tiles) is kept, so a body's reading says how many tiles it touched.
struct CountedGround {
  scene_gen::Ground inner;
  u64 reads = 0;
  i64 tile_mm = 0;
  bool counting = false;
  HashSet<u64> tiles;
};

void count_read(CountedGround& g, i64 x_mm, i64 z_mm) {
  ++g.reads;
  if (!g.counting || g.tile_mm <= 0) return;
  const i64 tx = x_mm >= 0 ? x_mm / g.tile_mm : -((-x_mm + g.tile_mm - 1) / g.tile_mm);
  const i64 tz = z_mm >= 0 ? z_mm / g.tile_mm : -((-z_mm + g.tile_mm - 1) / g.tile_mm);
  (void)g.tiles.insert((static_cast<u64>(static_cast<u32>(tz)) << 32) | static_cast<u32>(tx));
}

f64 counted_surface(const void* context, i64 x_mm, i64 z_mm) noexcept {
  auto& g = *const_cast<CountedGround*>(static_cast<const CountedGround*>(context));
  count_read(g, x_mm, z_mm);
  return g.inner.surface_mm(x_mm, z_mm);
}

f64 counted_floor(const void* context, i64 x_mm, i64 z_mm) noexcept {
  auto& g = *const_cast<CountedGround*>(static_cast<const CountedGround*>(context));
  count_read(g, x_mm, z_mm);
  return g.inner.floor_mm(x_mm, z_mm);
}

// **Whether a baked water is drawn at a point** (W223; water_live.md, "Beside baked water"): the
// water capability's own footprint of what it draws there. A channel's sheet is `channel_at`'s
// `inside`: the wet reach and the margin under the bank, between the ends of its runs of drawn
// stretches, which the sheet's lattice is clipped to. A body's is its outline (`in_outline`: a
// circle's disc, a polygon's inside, a fill's region, flooded over the same ground the scene's
// reader flooded it over, as the walker's wading floods it), grown by the swash's rim a body with
// a wind or a tide draws past it (`water::Mesh::rim`), and an open body's sea past it wherever the
// ground is below its level (`depth_at`). A body is read the first time it is asked about, and
// the channels together the first time one is, so a load reads nothing of a water no domain comes
// near.
struct BakedFootprints {
  const renderer::SceneData* data = nullptr;
  std::span<const scene::WaterBody> bodies;
  std::span<const scene::WaterChannel> channels;
  Vector<water::Body> body;
  Vector<u8> body_state;  // 0 not read, 1 read, 2 refused
  Vector<water::Channel> channel;
  Vector<water::ChannelLine> line;
  Vector<u8> channel_state;
  bool channels_read = false;
  // W234: the channels' stretches by place over the places the rule asks (the domain and the open
  // edges' strips past it), so a cell asks only the stretches near it.
  f64 ask_x0 = 0.0;
  f64 ask_z0 = 0.0;
  f64 ask_x1 = 0.0;
  f64 ask_z1 = 0.0;
  water::ChannelIndex index;
  // W246, W273: what reading each water took the first time it was asked about, inside the rule's
  // own time for it (`FootprintCost`); a body's rim's plan, when a place first needs it, counts as
  // its reading.
  Vector<FootprintCost> body_cost;
  FootprintCost channels_cost;
  // W246, W273: each body's question prepared over the same places (`water::BodyFootprint`).
  Vector<water::BodyFootprint> footprint;
  // W273: the ground, the bed's own sampler where the domain takes its bed from the ground (one
  // open of the set a load), else one made on the first body's reading, timed apart.
  const renderer::TerrainSampler* shared = nullptr;
  std::unique_ptr<renderer::TerrainSampler> terrain;
  f64 sampler_ms = 0.0;
  CountedGround counted;
  scene_gen::Ground ground{};
  bool ground_made = false;
};

// Every channel at once, with its round ends as the scene's reader sets them (S108; channel.h,
// `Channel::cap_head`): an end that stands in another channel's water is drawn round, past its
// station as far as the sheet is wide, which a channel read alone draws square.
void read_channels(BakedFootprints& f) {
  f.channels_read = true;
  const u32 n = static_cast<u32>(f.channels.size());
  bool all = true;
  for (u32 k = 0; k < n; ++k) {
    const bool ok = water::read_channel(f.channels[k], f.channel[k], nullptr);
    f.channel_state[k] = ok ? 1 : 2;
    all = all && ok;
  }
  // A scene with a channel the water cannot read was refused by its reader first: judged drawn.
  if (!all) {
    for (u32 k = 0; k < n; ++k)
      f.channel_state[k] = 2;
    return;
  }
  for (u32 k = 0; k < n; ++k)
    f.line[k] = water::channel_line(f.channel[k]);
  const std::span<const water::Channel> all_channels(f.channel.data(), f.channel.size());
  const std::span<const water::ChannelLine> all_lines(f.line.data(), f.line.size());
  Vector<u8> caps(n * 2);
  for (u32 k = 0; k < n; ++k) {
    bool head = false;
    bool tail = false;
    (void)water::channel_joins(all_channels, all_lines, k, head, tail);
    caps[2 * k] = head ? 1 : 0;
    caps[2 * k + 1] = tail ? 1 : 0;
  }
  for (u32 k = 0; k < n; ++k) {
    f.channel[k].cap_head = caps[2 * k] != 0;
    f.channel[k].cap_tail = caps[2 * k + 1] != 0;
    f.line[k] = water::channel_line(f.channel[k]);  // a round head's line reaches before it
  }
  f.index = water::channel_index(all_channels, all_lines, f.ask_x0, f.ask_z0, f.ask_x1, f.ask_z1);
}

bool baked_drawn_at(const void* context, bool channel, u32 index, f64 x, f64 z) {
  // The context is this file's own (`make_footprints`), which the load holds non-const.
  auto& f = *const_cast<BakedFootprints*>(static_cast<const BakedFootprints*>(context));
  if (channel) {
    if (!f.channels_read) {
      const auto start = std::chrono::steady_clock::now();
      read_channels(f);
      f.channels_cost.read_ms =
          std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - start).count();
    }
    if (f.channel_state[index] != 1) return true;
    // W234: only the stretches near the place, which answer as the whole line does (channel.h,
    // `ChannelIndex`); none near it, dry with no call.
    u32 first = 0;
    u32 last = 0;
    if (!water::channel_index_span(f.index, index, x, z, first, last)) return false;
    const water::Channel& c = f.channel[index];
    return water::channel_at(c, f.line[index], static_cast<f32>(x - c.origin.x),
                             static_cast<f32>(z - c.origin.z), first, last)
               .inside > 0.0f;
  }
  FootprintCost& cost = f.body_cost[index];
  water::BodyFootprint& footprint = f.footprint[index];
  if (f.body_state[index] == 0) {
    water::Body& b = f.body[index];
    bool ok = water::read_body(f.bodies[index], b, nullptr);
    if (ok && !f.ground_made) {
      // W273: the bed's sampler where there is one; else one of the rule's own, its making timed
      // apart (`baked_sampler_ms`), not as the first body's reading.
      const auto made = std::chrono::steady_clock::now();
      f.ground_made = true;
      const renderer::TerrainSampler* sampler = f.shared;
      if (sampler == nullptr && f.data->terrain.enabled) {
        f.terrain = std::make_unique<renderer::TerrainSampler>(f.data->terrain);
        sampler = f.terrain.get();
        // Only a sampler made here is timed: where the bed's is shared, nothing was made and the
        // summary's `baked_sampler_ms` stays exactly 0.
        f.sampler_ms =
            std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - made).count();
      }
      if (sampler != nullptr && sampler->ok()) {
        f.counted.inner = sampler->provider().view();
        f.ground = scene_gen::Ground{};
        f.ground.surface_fn = &counted_surface;
        f.ground.floor_fn = &counted_floor;
        f.ground.context = &f.counted;
      }
    }
    const auto start = std::chrono::steady_clock::now();
    const u64 reads = f.counted.reads;
    f.counted.tiles.clear();
    f.counted.counting = true;
    if (ok && b.fill) ok = water::fill_body(b, f.ground, nullptr);
    // A rim is the mesh builder's to decide (water.cpp, `rim_height`: a wind, or an open body's
    // tide or swell), and its reach is taken from the rings' plan the builder lays its mesh from
    // (W249: the same bits as the built mesh's): the answer cannot drift from the builder's rule.
    // W273: the plan reads the ground along the whole outline, so it is made only when a place
    // within the most the rim can reach is first asked (`water::BodyFootprint`).
    if (ok) water::body_footprint(b, f.ground, f.ask_x0, f.ask_z0, f.ask_x1, f.ask_z1, footprint);
    f.counted.counting = false;
    f.body_state[index] = ok ? 1 : 2;
    cost.ground_reads += f.counted.reads - reads;
    cost.ground_tiles += f.counted.tiles.size();
    cost.read_ms +=
        std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - start).count();
  }
  if (f.body_state[index] != 1) return true;
  // The rim's plan, the first time a place within the most it can reach is asked: timed and
  // counted as the body's reading, and nothing at a place that does not need it.
  if (!footprint.rim_known && water::outline_near(footprint.index, x, z)) {
    const auto start = std::chrono::steady_clock::now();
    const u64 reads = f.counted.reads;
    f.counted.tiles.clear();
    f.counted.counting = true;
    (void)water::body_footprint_rim(f.body[index], footprint, f.ground, x, z);
    f.counted.counting = false;
    cost.ground_reads += f.counted.reads - reads;
    cost.ground_tiles += f.counted.tiles.size();
    cost.read_ms +=
        std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - start).count();
  }
  // The outline, its rim and an open body's sea (water.h, `body_drawn_at`); W246: a place the
  // outline cannot reach asks only the sea, the answer the same.
  return water::body_footprint_drawn_at(f.body[index], footprint, f.ground, x, z);
}

// The host's answer for a live domain's rule beside baked water, or none for a scene with none.
void make_footprints(BakedFootprints& f, const renderer::SceneData& data,
                     const scene::LiveWater& block, water_live::DomainWaters& waters,
                     const renderer::TerrainSampler* shared) {
  if (waters.bodies.empty() && waters.channels.empty()) return;
  f.data = &data;
  f.shared = shared;
  // W273: a read's tile, on the world's tile grid where the ground is drawn from tiles.
  if (renderer::terrain_provider(data.terrain) == "tiles" || data.world.ground)
    f.counted.tile_mm = static_cast<i64>(std::llround(
        static_cast<f64>(renderer::terrain_tiles_desc(data.world).tile_size) * 1000.0));
  // The rule asks at the domain's cell centres and its open edges' at most `k_meet_rows` cells past
  // them; a place outside this is asked of the whole line, as before.
  const f64 past = static_cast<f64>(water_live::k_meet_rows) * static_cast<f64>(block.cell_m);
  f.ask_x0 = block.origin.x - past;
  f.ask_z0 = block.origin.z - past;
  f.ask_x1 = block.origin.x + static_cast<f64>(block.size.x) + past;
  f.ask_z1 = block.origin.z + static_cast<f64>(block.size.y) + past;
  f.bodies = waters.bodies;
  f.channels = waters.channels;
  const u32 bodies = static_cast<u32>(waters.bodies.size());
  const u32 channels = static_cast<u32>(waters.channels.size());
  f.body.resize(bodies, water::Body{});
  f.body_state.resize(bodies, 0);
  f.body_cost.resize(bodies, FootprintCost{});
  f.footprint.resize(bodies, water::BodyFootprint{});
  f.channel.resize(channels, water::Channel{});
  f.line.resize(channels, water::ChannelLine{});
  f.channel_state.resize(channels, 0);
  waters.drawn = water_live::BakedDrawn{&baked_drawn_at, &f};
}

// W246, W273: what the first reading of a water took (`BakedWaterCost` names the water).
FootprintCost footprint_cost(const BakedFootprints& f, const water_live::BakedWaterCost& cost) {
  if (cost.channels) return f.channels_cost;
  if (cost.index >= f.body_cost.size()) return FootprintCost{};
  FootprintCost out = f.body_cost[cost.index];
  out.outline_tests = f.footprint[cost.index].outline_tests;
  out.rim_plans = f.footprint[cost.index].rim_plans;
  return out;
}

// W273: what making the rule's own sampler took (0 where it is the bed's).
f64 footprint_sampler_ms(const BakedFootprints& f) { return f.sampler_ms; }

}  // namespace
}  // namespace engine::view
#else  // no water capability: a scene has no baked water to judge
namespace engine::view {
namespace {
struct BakedFootprints {};
void make_footprints(BakedFootprints&, const renderer::SceneData&, const scene::LiveWater&,
                     water_live::DomainWaters&, const renderer::TerrainSampler*) {}
FootprintCost footprint_cost(const BakedFootprints&, const water_live::BakedWaterCost&) {
  return FootprintCost{};
}
f64 footprint_sampler_ms(const BakedFootprints&) { return 0.0; }
}  // namespace
}  // namespace engine::view
#endif

namespace engine::view {

namespace {

constexpr const char* k_zone = "water_live";

// An edge's kind as a scene names it (W279; water_live.md, "An edge's kind"), for the load's lines
// and the summary's inflows.
const char* edge_kind_name(water_state::Edge kind) {
  switch (kind) {
    case water_state::Edge::closed: return "wall";
    case water_state::Edge::open: return "open";
    case water_state::Edge::outflow: return "outflow-only";
    case water_state::Edge::flux: return "flux";
    case water_state::Edge::stage: return "stage";
    case water_state::Edge::critical: return "critical";
  }
  return "wall";
}

// W335 (docs/experiments/water-tile-bodies.md): ADR-0083 decision 6(b)'s switch, off, read once a
// load, by `live_water_claims` for the scene's read.
tunables::Bool g_look{"water_live.mixed.look", false,
                      "Step a mixed area's first live reach as W253's tiles and draw each awake "
                      "tile by its grid body, for looking (ADR-0083 decision 6(b); W335): its "
                      "channels' sheets are not drawn while it is on"};
// The switch as `live_water_claims` read it for the scene's read; the load follows it, so the
// tunable is read once a load and the reader and the host never disagree (off under `--stream`).
bool g_look_claimed = false;
// What the switch lacks, said once at the load.
constexpr const char* k_look_lacks =
    "for looking only (ADR-0083 decision 6(b)): it lacks its ripples (R274), white water (W193) "
    "and the ground's store (W197); its tiles step on the host as the reference does (W253's card "
    "form is not built); each tile line shows a dry strip a cell wide, a body's vertices being at "
    "its cells' centres; and a channel that runs into the area is not drawn while it is on, so its "
    "banks and plunges go with its sheet, a sleeping tile's stretch shows no water, and a reach "
    "after the first, or a steep channel with no live reach, is neither stepped nor drawn (W254 "
    "(c) "
    "cuts the sheets at the tile lines)";

// ---- W211: the drawn ground under a domain, the scene's baked water
// ------------------------------

// The drawn ground over the domain's footprint (water_live.md, "A domain over a scene's own
// ground"): the window of the finest drawn lattice's points under it, asked for once, and the cell
// of that lattice under a point split by the grid's diagonal, as walk.cpp's `drawn_at` holds the
// walker to the drawn ground.
struct DrawnWindow {
  scene_gen::Lattice lattice;
  bool tiled = false;
  i64 i0 = 0;
  i64 j0 = 0;
  u32 nx = 0;
  u32 nz = 0;
  Vector<f32> heights;
};

bool drawn_height(const void* context, f64 x, f64 z, f64& out) {
  const auto& w = *static_cast<const DrawnWindow*>(context);
  const scene_gen::Lattice& l = w.lattice;
  const f64 fx =
      w.tiled ? (x * 1000.0) / static_cast<f64>(l.spacing_mm) : (x - l.origin_x) / l.spacing;
  const f64 fz =
      w.tiled ? (z * 1000.0) / static_cast<f64>(l.spacing_mm) : (z - l.origin_z) / l.spacing;
  const i64 i = static_cast<i64>(std::floor(fx));
  const i64 j = static_cast<i64>(std::floor(fz));
  const i64 li = i - w.i0;
  const i64 lj = j - w.j0;
  if (li < 0 || lj < 0 || li + 1 >= i64{w.nx} || lj + 1 >= i64{w.nz}) return false;
  const u32 row = w.nx;
  const u32 at = static_cast<u32>(lj) * row + static_cast<u32>(li);
  const f32 h[4] = {w.heights[at], w.heights[at + 1], w.heights[at + row], w.heights[at + row + 1]};
  for (const f32 corner : h)
    if (!(corner == corner)) return false;
  out = static_cast<f64>(drawn_triangle(h, static_cast<f32>(fx - static_cast<f64>(i)),
                                        static_cast<f32>(fz - static_cast<f64>(j))));
  return true;
}

// Whether the ground is drawn from the world's tiles: a tiles ground (the forest's kind), or a
// world that asks for its ground as tiles.
// Asked of the terrain and the world, not the scene's data, since W224's mask region asks it of
// the read's composed ground before there is a `SceneData`.
bool drawn_from_tiles(const renderer::TerrainDesc& terrain, const renderer::WorldDesc& world) {
  return renderer::terrain_provider(terrain) == "tiles" || world.ground;
}

// The finest drawn lattice's index of world metres `m` along one axis.
i64 lattice_index(const DrawnWindow& w, f64 m, bool z_axis) {
  const scene_gen::Lattice& l = w.lattice;
  const f64 f = w.tiled ? (m * 1000.0) / static_cast<f64>(l.spacing_mm)
                        : (m - (z_axis ? l.origin_z : l.origin_x)) / l.spacing;
  return static_cast<i64>(std::floor(f));
}

// The window of the finest drawn lattice under the domain, asked for once: a tiles ground's tile
// source at its finest world ring's spacing, a terrain grid's provider on its own lattice (the
// part of the window off the grid is left NaN, so a cell there refuses the load by name).
bool make_window(const renderer::TerrainDesc& terrain, const renderer::WorldDesc& world,
                 const scene::LiveWater& block, const renderer::TerrainSampler& sampler,
                 DrawnWindow& w, std::string* error) {
  w.tiled = drawn_from_tiles(terrain, world);
  if (w.tiled) {
    const renderer::TerrainTilesDesc tiles = renderer::terrain_tiles_desc(world);
    const i64 tile_mm = static_cast<i64>(std::llround(static_cast<f64>(tiles.tile_size) * 1000.0));
    const u32 cells = renderer::terrain_tile_cells(tiles, 0);
    w.lattice = renderer::terrain_ring_lattice(tile_mm / static_cast<i64>(cells == 0 ? 1 : cells));
  } else {
    w.lattice = renderer::terrain_scene_lattice(terrain);
  }
  const f64 x1 = block.origin.x + static_cast<f64>(block.size.x);
  const f64 z1 = block.origin.z + static_cast<f64>(block.size.y);
  w.i0 = lattice_index(w, block.origin.x, false);
  w.j0 = lattice_index(w, block.origin.z, true);
  const i64 nx = lattice_index(w, x1, false) + 2 - w.i0;
  const i64 nz = lattice_index(w, z1, true) + 2 - w.j0;
  constexpr i64 k_most_points = i64{1} << 26;  // 256 MiB of heights
  if (nx < 2 || nz < 2 || nx * nz > k_most_points) {
    if (error != nullptr)
      *error =
          "live_water.bed_from_ground: the domain's footprint spans too many of the ground's "
          "points";
    return false;
  }
  w.nx = static_cast<u32>(nx);
  w.nz = static_cast<u32>(nz);
  w.heights.resize(static_cast<u32>(nx * nz), std::numeric_limits<f32>::quiet_NaN());
  const f64 time = terrain.time_s;
  if (w.tiled) {
    const scene_gen::TileSource source = sampler.provider().tiles();
    if (!source.valid()) {
      if (error != nullptr)
        *error = "live_water.bed_from_ground: the ground is drawn from tiles, but its provider \"" +
                 std::string(renderer::terrain_provider(terrain)) +
                 "\" gives no tile source to sample";
      return false;
    }
    constexpr i64 k_i32 = std::numeric_limits<i32>::max();
    if (w.i0 < -k_i32 || w.j0 < -k_i32 || w.i0 + nx > k_i32 || w.j0 + nz > k_i32 ||
        !source.heights(time, w.lattice.spacing_mm, static_cast<i32>(w.i0), static_cast<i32>(w.j0),
                        w.nx, w.nz, std::span<f32>(w.heights.data(), w.heights.size()))) {
      // The set has nothing somewhere under the window: each cell then asks for its own corners,
      // and the first with none refuses the load by name.
      std::fill(w.heights.begin(), w.heights.end(), std::numeric_limits<f32>::quiet_NaN());
      for (i64 j = 0; j + 1 < nz; ++j) {
        for (i64 i = 0; i + 1 < nx; ++i) {
          f32 corners[4];
          if (!source.heights(time, w.lattice.spacing_mm, static_cast<i32>(w.i0 + i),
                              static_cast<i32>(w.j0 + j), 2, 2, std::span<f32>(corners, 4)))
            continue;
          const u32 at = static_cast<u32>(j * nx + i);
          w.heights[at] = corners[0];
          w.heights[at + 1] = corners[1];
          w.heights[at + w.nx] = corners[2];
          w.heights[at + w.nx + 1] = corners[3];
        }
      }
    }
    return true;
  }
  // The grid: the part of the window on it, row by row.
  const i64 size = static_cast<i64>(w.lattice.size);
  const i64 a0 = std::max<i64>(w.i0, 0);
  const i64 a1 = std::min<i64>(w.i0 + nx, size);
  const i64 b0 = std::max<i64>(w.j0, 0);
  const i64 b1 = std::min<i64>(w.j0 + nz, size);
  if (a1 <= a0 || b1 <= b0) return true;
  Vector<f32> part;
  part.resize(static_cast<u32>((a1 - a0) * (b1 - b0)), 0.0f);
  sampler.provider().grid(w.lattice, static_cast<i32>(a0), static_cast<i32>(b0),
                          static_cast<u32>(a1 - a0), static_cast<u32>(b1 - b0),
                          std::span<f32>(part.data(), part.size()));
  for (i64 j = b0; j < b1; ++j)
    for (i64 i = a0; i < a1; ++i)
      w.heights[static_cast<u32>((j - w.j0) * nx + (i - w.i0))] =
          part[static_cast<u32>((j - b0) * (a1 - a0) + (i - a0))];
  return true;
}

struct State {
  std::string name;
  bool live = false;
  bool mixed = false;  // W252: a mixed area, carried baked (ADR-0083 decision 6)
  std::string baked;   // why a live domain runs baked, or empty
  water_live::DomainGrid grid;
  water_live::LiveWater water;
  std::unique_ptr<sim::SimScheduler> scheduler;
  bool registered = false;
  // A session's tick observer (live_water_attach).
  FlySession::TickObserver next = nullptr;
  void* next_user = nullptr;
  u32 session_hz = 0;
  // W211: what the bed was taken from and what it cost (water_live.md, "A domain over a scene's
  // own ground").
  bool bed_from_ground = false;
  bool bed_tiled = false;
  f64 bed_spacing_m = 0.0;
  u64 bed_points = 0;
  f64 bed_load_ms = 0.0;
  f64 domain_load_ms = 0.0;  // W240: the domain's whole making, the bed and the rule within it
  f64 bed_point_diff_max_m = 0.0;
  std::string start_body;
  bool start_claimed = false;  // R266: the reader made no mesh of it (`live_water_start`)
  std::string start_baked;     // R266: why an unclaimed start body stays drawn baked, or empty
  std::string body_not_drawn;  // W212: why the scene's grid body stays parked, or empty
  // W224: whether a mask region named this area at the read, and whether the outline it took is
  // this domain's water at tick 0, cell for cell (`mask_cells` in the summary).
  bool mask_cells_checked = false;
  bool mask_cells_match = false;
  u64 mask_wet_cells = 0;
  // W223: what the rule beside baked water asked of the water's footprints, and took.
  u64 baked_cells_asked = 0;
  f64 baked_check_ms = 0.0;
  // W246: the same by water, and of each water's time what its first reading took.
  Vector<water_live::BakedWaterCost> baked_by_water;
  Vector<FootprintCost> baked_cost;
  f64 baked_sampler_ms = 0.0;      // W273: the rule's own sampler's making, 0 where it is the bed's
  water_live::EdgeMeets meets[4];  // W223: what each open edge hands its outflow to
  Vector<water_live::EdgeInflow> inflows;  // W223: the streams that run in
  const f64* world_rate = nullptr;
  bool said_freeze = false;
  // W192: the renderer, and the scene's body drawn from this domain (its live body index), or ~0u.
  renderer::SceneRenderer* renderer = nullptr;
  u32 body = ~0u;
  // W335 (docs/experiments/water-tile-bodies.md): the switch for looking. The mixed area's first
  // live reach, stepped as W253's tiles on the host, each awake tile drawn by its grid body (the
  // scene's live body `bodies.body_of(tile)`), whose bed and per-slot depths are made here.
  bool look = false;
  bool look_registered = false;
  water_live::DomainDesc look_desc;
  std::unique_ptr<water_live::TiledArea> tiles;
  water_live::TileBodies bodies;
  std::string reach;
  u32 reaches = 0;
  const gfx::Device* device = nullptr;
  Vector<gfx::BufferResource> look_bed;        // by tile; empty for a tile with no body
  Vector<gfx::BufferResource> look_depth;      // by tile, then frame place (R420)
  Vector<water_live::TileObserver> stand_ins;  // a tile's centre each, where no walker observes
  const FlySession* session = nullptr;         // a walking session's walker is the one observer
  u64 look_ticks = 0;
  u64 look_recordings = 0;
  u64 look_mismatches = 0;  // recordings whose live bodies were not the awake tiles with one
  u32 look_stray = 0;       // grid bodies on no tile's square, parked throughout
  u64 look_walker_ticks = 0;
  f64 look_tick_ms_max = 0.0;  // the slowest tick with no wake, and with one
  f64 look_wake_ms_max = 0.0;
};

std::unique_ptr<State> g_state;
bool record_step(const renderer::FrameStepContext& context, void* user, std::string* error) {
  State& state = *static_cast<State*>(user);
  if (!state.water.record(*context.graph, context.timer, k_zone, context.slot, error)) return false;
  // W192 (water.md, "A body drawn from the live state"): the body's grid reads this recording's
  // current copy, and the pool pass declares the step's buffers as reads. The grid's copy is the
  // frame's place's, never the slot's (R419): the next frame reads it as last frame's.
  if (state.body != ~0u && state.renderer != nullptr) {
    const water_live::StateView view = state.water.reader(*context.graph);
    const renderer::GpuScene& scene = state.renderer->scene();
    scene.set_water_live_source(state.body, view.state_address, view.bed_address, context.place,
                                water_live::StepParams{}.dry_depth_m);  // the solver's default
    scene.set_water_live_reads(context.graph, view.state, view.bed);
  }
  return true;
}

void commit_step(const renderer::FrameStepCommit& commit, void* user) {
  static_cast<State*>(user)->water.commit(commit.slot);
}

// The owner's decision A, said once (ADR-0081): the first freeze, and what it dropped from.
void arm(State& s) {
  s.water.prepare();
  if (s.said_freeze || s.water.owed().freezes() == 0) return;
  s.said_freeze = true;
  std::fprintf(stderr,
               "engine-view: live water \"%s\" fell a quarter second behind its ticks and froze "
               "at tick %llu: ticks owed while it is frozen are dropped and counted\n",
               s.name.c_str(), static_cast<unsigned long long>(s.water.owed().first_dropped()));
}

// After the observers chained before it, as the animated world's clock does (animation.h): step k
// of the world falls due at session tick k * session_hz / 60, integer arithmetic.
void observe_tick(void* user, const FlySession& session, const input::InputState& input) {
  auto* s = static_cast<State*>(user);
  if (s->next != nullptr) s->next(s->next_user, session, input);
  const u64 due = session.tick().value * water_live::k_tick_hz / s->session_hz;
  while (s->scheduler->tick().value < due) {
    if (s->world_rate != nullptr) s->water.set_world_rate(*s->world_rate);
    s->scheduler->step();
  }
}

// ---- W335: the switch for looking (docs/experiments/water-tile-bodies.md) ----------------------

// One 60 Hz tick of the reach's tiles at `rate`: a walking session's walker is the one observer
// (ADR-0081 decision 5), and with none the switch's stand-ins, one at each tile's centre, wake and
// hold the reach whole. Never the camera. A tick past four times the world rate has no length, as
// a live domain's has none.
void look_tick(State& s, f64 rate) {
  const auto start = std::chrono::steady_clock::now();
  const u64 wakes = s.tiles->account().wakes;
  water_live::TileObserver walker;
  water_live::TileTick t;
  t.tick = ++s.look_ticks;
  t.world_rate = rate;
  t.length_s = rate > 0.0 && rate <= water_live::k_fastest_world_rate
                   ? rate / static_cast<f64>(water_live::k_tick_hz)
                   : 0.0;
  if (s.session != nullptr && s.session->walking() && s.session->walker() != nullptr) {
    const WorldPos feet = s.session->walker()->feet();
    walker = water_live::TileObserver{feet.x, feet.z};
    t.observers = {&walker, 1};
    ++s.look_walker_ticks;
  } else {
    t.observers = {s.stand_ins.data(), s.stand_ins.size()};
  }
  s.tiles->tick(t);
  s.bodies.place(*s.tiles);
  const f64 ms =
      std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - start).count();
  f64& slowest = s.tiles->account().wakes != wakes ? s.look_wake_ms_max : s.look_tick_ms_max;
  slowest = std::max(slowest, ms);
}

// The frame step: each body of an awake tile is pointed at its tile's depth plane of this frame's
// place, written now, and every other body at the GPU scene's zero buffer, parked under the
// ground. It records no pass: the planes are host-visible and written before the recording is
// submitted. By the place and never the frame slot (R420; renderer.md, "The frame's place"): the
// next frame's second pool write reads this plane through last frame's grid copy, and by slot the
// frame after was writing it.
bool record_look(const renderer::FrameStepContext& context, void* user, std::string* error) {
  (void)error;  // nothing here fails: a place is always one of the planes
  State& s = *static_cast<State*>(user);
  const u32 place = context.place.index();  // which of a tile's planes this frame writes
  const renderer::GpuScene& scene = s.renderer->scene();
  const f32 dry = water_live::StepParams{}.dry_depth_m;
  u32 live = 0;
  u32 owed = 0;
  for (u32 t = 0; t < s.bodies.tiles(); ++t) {
    const u32 body = s.bodies.body_of(t);
    if (body == ~0u) continue;
    if (s.tiles->awake(t)) ++owed;
    if (!s.bodies.drawn(t)) {
      (void)scene.set_water_live_source(body, 0, 0, context.place);
      continue;
    }
    const gfx::BufferResource& depth = s.look_depth[t * renderer::FramePlaces::k_places + place];
    s.bodies.depths(*s.tiles, t,
                    {static_cast<f32*>(depth.mapped),
                     usize{water_live::k_tile_cells} * water_live::k_tile_cells});
    (void)scene.set_water_live_source(body, depth.address, s.look_bed[t].address, context.place,
                                      dry);
    ++live;
  }
  ++s.look_recordings;
  if (live != owed) ++s.look_mismatches;
  return true;
}

void commit_look(const renderer::FrameStepCommit&, void*) {}

// A window's or a replay's session: the tiles' ticks fall due as a live domain's do.
void observe_look_tick(void* user, const FlySession& session, const input::InputState& input) {
  auto* s = static_cast<State*>(user);
  if (s->next != nullptr) s->next(s->next_user, session, input);
  const u64 due = session.tick().value * water_live::k_tick_hz / s->session_hz;
  while (s->look_ticks < due)
    look_tick(*s, s->world_rate != nullptr ? *s->world_rate : 1.0);
}

// The reach's tiles from the domain, every tile asleep, and the bodies matched to them.
bool look_start(State& s, std::string* error) {
  s.tiles = std::make_unique<water_live::TiledArea>();
  s.look_ticks = 0;
  s.look_recordings = 0;  // a repeat's summary is that repeat's alone, as its ticks are
  s.look_mismatches = 0;
  s.look_walker_ticks = 0;
  if (!s.tiles->create(s.look_desc, water_live::tile_ranges(), error)) return false;
  const renderer::GpuScene& scene = s.renderer->scene();
  Vector<water_live::TileBodyGrid> grids;
  for (u32 k = 0; k < scene.water_live_count(); ++k) {
    const gfx::WaterLiveGrid* g = scene.water_live_grid(k);
    grids.push_back(water_live::TileBodyGrid{scene.water_live_corner(k), g->nx, g->ny, g->cell_m});
  }
  if (!s.bodies.create(*s.tiles, s.look_desc, {grids.data(), grids.size()}, error)) return false;
  // A grid body on no tile's square stays parked while the switch draws (a square has at most one).
  s.look_stray = static_cast<u32>(grids.size()) - s.bodies.bodied();
  return true;
}

// The switch's load: the tiles, the bodies' storage (a bed and a depth plane a frame place, 64²
// floats each, host-visible), the stand-ins and the frame step. Everything a frame touches is made
// here.
bool look_load(State& s, const gfx::Device& device, renderer::SceneRenderer& renderer,
               std::string* error) {
  s.device = &device;
  s.renderer = &renderer;
  if (!look_start(s, error)) return false;
  const u32 tiles = s.bodies.tiles();
  const u64 bytes = u64{water_live::k_tile_cells} * water_live::k_tile_cells * sizeof(f32);
  const gfx::BufferUsage usage = gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress;
  // R274: with the flow's detail on, the resolve reads the momenta behind the depths of a grid that
  // names a Manning's n, which a tile's body does where the area is that one tile. The tiled area
  // hands no momenta out, so they are zero there: still water, whose surface has no ripples.
  const u64 look_planes = renderer::water_live_detail_tunable() ? 3 : 1;
  s.look_bed.resize(tiles, gfx::BufferResource{});
  s.look_depth.resize(tiles * renderer::FramePlaces::k_places, gfx::BufferResource{});
  for (u32 t = 0; t < tiles; ++t) {
    if (s.bodies.body_of(t) == ~0u) continue;
    if (!gfx::create_buffer(device, bytes, usage, true, s.look_bed[t], error)) return false;
    s.bodies.beds(s.look_desc, t,
                  {static_cast<f32*>(s.look_bed[t].mapped),
                   usize{water_live::k_tile_cells} * water_live::k_tile_cells});
    for (u32 p = 0; p < renderer::FramePlaces::k_places; ++p) {
      gfx::BufferResource& depth = s.look_depth[t * renderer::FramePlaces::k_places + p];
      if (!gfx::create_buffer(device, look_planes * bytes, usage, true, depth, error)) return false;
      if (look_planes > 1) std::memset(depth.mapped, 0, look_planes * bytes);
    }
  }
  // A stand-in observer at each tile's centre, for a run with no walker: the reach awake whole.
  const f64 cell = static_cast<f64>(s.look_desc.grid.cell_m);
  for (u32 t = 0; t < tiles; ++t) {
    const water_live::TileRect r = s.tiles->rect(t);
    s.stand_ins.push_back(water_live::TileObserver{
        s.look_desc.grid.origin.x + (static_cast<f64>(r.x0) + 0.5 * r.nx) * cell,
        s.look_desc.grid.origin.z + (static_cast<f64>(r.y0) + 0.5 * r.ny) * cell});
  }
  if (!renderer.add_frame_step(&record_look, &commit_look, &s, k_zone, error)) {
    if (error != nullptr) *error = "live water: " + *error;
    return false;
  }
  s.look_registered = true;
  s.look = true;
  return true;
}

// The bodies' storage, given back (the device is idle: `live_water_end`, or a load that failed).
void look_free(State& s) {
  if (s.device == nullptr) return;
  for (gfx::BufferResource& b : s.look_bed)
    if (b.size != 0) gfx::destroy_buffer(*s.device, b);
  for (gfx::BufferResource& b : s.look_depth)
    if (b.size != 0) gfx::destroy_buffer(*s.device, b);
  s.look_bed.clear();
  s.look_depth.clear();
}

// The summary's `look` block: the tiles, the bodies, the ticks and the area's account (tiles.h:
// volume == woken - retired + source - edge_out - seam_out + roundoff), its drift against the
// rounding W253's cases bound it by, (4 s + n) 2^-53 V over s sub-steps and n cells.
JsonValue look_summary(const State& s) {
  const water_live::TiledArea& tiles = *s.tiles;
  const water_live::TileAccount& a = tiles.account();
  JsonValue out = JsonValue::object();
  out.set("reach", s.reach);
  out.set("reaches", u64{s.reaches});
  out.set("tiles", u64{s.bodies.tiles()});
  out.set("tiles_bodied", u64{s.bodies.bodied()});
  out.set("bodies_stray", u64{s.look_stray});
  out.set("tiles_awake", u64{tiles.awake_count()});
  // W405: the tiles no coarse range can take to twice the cell, whether or not one is set.
  out.set("tiles_ground_fine", u64{tiles.ground_fine_count()});
  out.set("bodies_drawn", u64{s.bodies.drawn_count()});
  out.set("most_bodies_drawn", u64{s.bodies.most_drawn()});
  out.set("bodies_appeared", s.bodies.appeared());
  out.set("bodies_left", s.bodies.left());
  out.set("recordings", s.look_recordings);
  out.set("recordings_mismatched", s.look_mismatches);
  out.set("ticks", s.look_ticks);
  out.set("walker_ticks", s.look_walker_ticks);
  out.set("tick_ms_max", s.look_tick_ms_max);
  out.set("wake_tick_ms_max", s.look_wake_ms_max);
  out.set("pages_made", u64{tiles.pages_made()});
  out.set("page_bytes", tiles.page_bytes());
  out.set("wakes", a.wakes);
  out.set("retires", a.retires);
  out.set("substeps", a.substeps);
  JsonValue levels = JsonValue::array();
  for (u32 t = 0; t < s.bodies.tiles(); ++t) {
    const water_live::TileSquare& q = s.bodies.square(t);
    JsonValue item = JsonValue::object();
    item.set("body", s.bodies.body_of(t) == ~0u ? -1.0 : static_cast<f64>(s.bodies.body_of(t)));
    item.set("wet", q.wet);
    item.set("level_min_m", q.level_min_m);
    item.set("level_max_m", q.level_max_m);
    levels.push_back(std::move(item));
  }
  out.set("tile_levels", std::move(levels));
  const f64 volume = tiles.volume_m3();
  const f64 drift = volume - (a.woken_m3 - a.retired_m3 + a.source_m3 - a.edge_out_m3 -
                              a.seam_out_m3 + a.roundoff_m3);
  const f64 cells =
      static_cast<f64>(s.bodies.tiles()) * water_live::k_tile_cells * water_live::k_tile_cells;
  out.set("volume_m3", volume);
  out.set("woken_m3", a.woken_m3);
  out.set("retired_m3", a.retired_m3);
  out.set("balance_m3", a.balance_m3);
  out.set("source_m3", a.source_m3);
  out.set("edge_out_m3", a.edge_out_m3);
  out.set("seam_out_m3", a.seam_out_m3);
  out.set("account_drift_m3", drift);
  out.set("account_bound_m3", (4.0 * static_cast<f64>(a.substeps) + cells) *
                                  1.1102230246251565e-16 * std::max(a.woken_m3, volume));
  return out;
}

// W227 (water_live.md, "Beside baked water"; ADR-0081 decision 12): the reader's question before
// it claims a start body, answered by making the domain's step on this run's device and letting it
// go. A refusal's sentence is the one `live_water_load` then prints and the summary carries. The
// step's making submits to the device's queue and waits, so it runs on the main thread: here when
// the read runs there, else handed over (`main`, the window's load; main_thread_call.h).
struct TrialHost {
  const gfx::Device* device = nullptr;
  MainThreadCall* main = nullptr;
};
TrialHost g_trial_host;  // set by `live_water_claims` before the read that asks it

struct TrialAsk {
  const gfx::Device* device;
  const scene::LiveWater* area;
};

bool trial_on_this_thread(void* context, std::string& why) {
  const TrialAsk& ask = *static_cast<const TrialAsk*>(context);
  return water_live::try_live_step(*ask.device, *ask.area, water_live::LiveOptions{}, &why);
}

bool try_domain(const void* context, const scene::LiveWater& area, std::string& why) {
  const TrialHost& host = *static_cast<const TrialHost*>(context);
  TrialAsk ask{host.device, &area};  // lives until the answer: `ask` waits for it
  if (host.main == nullptr) return trial_on_this_thread(&ask, why);
  return host.main->ask(&trial_on_this_thread, &ask, why);
}

// W224: the outline the last mask region naming a live area took at the read, and the area's
// name, for the load to hold against the domain it makes.
scene::TerrainMaskCells g_mask_cells;
std::string g_mask_area;
bool g_mask_cells_made = false;

// W224 (water_live.md, "A mask region over a live domain"): a ground mask region's outline, the
// area's wet cells at tick 0, made as `live_water_load` makes the domain: its bed from the
// composed ground when it asks, on the same drawn lattice, and its start body from the file's
// bodies. The rule beside baked water is the load's to ask, not the outline's. **A live area
// only**: a baked one draws its start body baked with a floor bed (`live_water_load` clears
// `bed_from_ground`), and a mixed one starts as its channels' reach, so neither starts as the
// state this would make, and the outline would not be the water drawn.
// W372: with a seed, the one piece of those cells holding the seed's cell (`wet_piece`), found
// on the same start state; the load's check below holds the area's whole outline.
bool start_cells(const void*, const scene::LiveWater& area,
                 std::span<const scene::WaterBody> bodies, const renderer::TerrainDesc& terrain,
                 const renderer::WorldDesc& world, const WorldPos* seed,
                 scene::TerrainMaskCells& out, std::string& why) {
  if (area.tier == scene::LiveWaterTier::Mixed) {
    why = "a mixed area's water at tick 0 is its channels' reach, which no mask outline takes yet";
    return false;
  }
  if (area.tier == scene::LiveWaterTier::Baked) {
    why = "a baked area draws its start body as it is, which the body's own outline gives";
    return false;
  }
  scene::LiveWater live = area;
  live.tier = scene::LiveWaterTier::Live;
  std::unique_ptr<renderer::TerrainSampler> sampler;
  DrawnWindow window;
  water_live::DomainGround ground;
  std::string error;
  if (live.bed_from_ground && terrain.enabled) {
    sampler = std::make_unique<renderer::TerrainSampler>(terrain);
    if (!sampler->ok()) {
      why = "live_water.bed_from_ground: " + sampler->error();
      return false;
    }
    if (!make_window(terrain, world, live, *sampler, window, &error)) {
      why = error;
      return false;
    }
    ground = water_live::DomainGround{&drawn_height, &window};
  }
  Vector<scene::WaterBody> start;  // the start body alone: the only body the outline reads
  for (const scene::WaterBody& body : bodies)
    if (!live.start_body.empty() && body.name == live.start_body && !body.shape.grid.has_value())
      start.push_back(body);
  water_live::DomainWaters waters;
  waters.bodies = {start.data(), start.size()};
  water_live::DomainDesc domain;
  if (!water_live::domain_from_block(live, domain, &error, ground.height ? &ground : nullptr,
                                     &waters)) {
    why = error;
    return false;
  }
  if (water_live::wet_cells(domain, out) == 0) {
    why =
        "its water at tick 0 wets no cell, so it has no outline to give (an area that fills "
        "later is the outline following the state, which is not built)";
    return false;
  }
  g_mask_cells = out;  // the whole area's, which the load holds its domain against
  g_mask_area = area.name;
  g_mask_cells_made = true;
  if (seed != nullptr) {
    u64 piece = 0;
    if (!water_live::wet_piece(domain, seed->x, seed->z, out, piece, &error)) {
      why = "its live_seed: " + error;
      return false;
    }
  }
  return true;
}

}  // namespace
void live_water_claims(bool lifts_grid, const gfx::Device& device, MainThreadCall* main_thread,
                       renderer::SceneFileOptions& options) noexcept {
  options.live_water = lifts_grid;
  // W224: asked for a mask region naming a live area, whatever this run does with the area.
  options.live_water_cells = {&start_cells, nullptr};
  g_mask_cells_made = false;
  // W227: asked by the reader only where it would claim a start body, on the main thread.
  g_trial_host = TrialHost{&device, main_thread};
  options.live_water_trial = {lifts_grid ? &try_domain : nullptr, &g_trial_host};
  g_look_claimed = lifts_grid && g_look.get();  // W335: read once; the load follows it
  options.live_water_look = g_look_claimed;
}
bool live_water_flight(bool restart_here, bool recorded, f64 world_rate, std::string* error) {
  if (g_state && g_state->look) {  // W335: every repeat starts the tiles again from the load
    if (restart_here && !look_start(*g_state, error)) return false;
    if (recorded) look_tick(*g_state, world_rate);
    return true;
  }
  if (!g_state || !g_state->scheduler) return true;
  State& s = *g_state;
  if (restart_here && !s.water.restart(error)) return false;
  if (recorded) {
    s.water.set_world_rate(world_rate);
    s.scheduler->step();
  }
  arm(s);
  return true;
}

void live_water_attach(FlySession& session, u32 session_hz, const f64* world_rate) {
  if (!g_state || (!g_state->scheduler && !g_state->look)) return;
  State& s = *g_state;
  s.session_hz = session_hz > 0 ? session_hz : 1u;
  s.world_rate = world_rate;
  s.next = session.tick_observer();
  s.next_user = session.tick_observer_user();
  s.session = &session;  // W335: its walker, when it walks, wakes the tiles
  session.set_tick_observer(s.look ? &observe_look_tick : &observe_tick, &s);
}

bool live_water_load(const renderer::SceneData& data, const std::string& scene_path,
                     const gfx::Device& device, renderer::SceneRenderer& renderer,
                     std::string* error) {
  if (data.live_water.empty()) {
    // W192: a water body whose shape is a grid is drawn from a live domain, and with none it would
    // stand parked under the ground for the whole run: refused, as a grid no domain matches is.
    if (renderer.scene().water_live_count() > 0) {
      if (error != nullptr)
        *error = scene_path +
                 ": a water body's shape is a grid, which is drawn from a live domain, " +
                 "and the scene names none (its live_water block)";
      return false;
    }
    return true;
  }
  // W252: the scene's areas. This host runs one area, awake whole: the one whose tier is not
  // `Baked` (two such are refused until W253 tiles them); with none, the first, carried baked.
  const scene::LiveWater* chosen = nullptr;
  for (const scene::LiveWater& area : data.live_water) {
    if (area.tier == scene::LiveWaterTier::Baked) continue;
    if (chosen != nullptr) {
      if (error != nullptr)
        *error = scene_path + ": live_water names two areas that are not baked, \"" + chosen->name +
                 "\" and \"" + area.name + "\": this build runs one area, awake whole (W253)";
      return false;
    }
    chosen = &area;
  }
  if (chosen == nullptr) chosen = &data.live_water.front();
  // W335: the switch for looking steps and draws a mixed area's first reach live anyway.
  const bool look = chosen->tier == scene::LiveWaterTier::Mixed && g_look_claimed;
  // ADR-0083 decision 6 (W252): a mixed area keeps its channels' reaches baked, and so steps
  // nothing, until the live water draws what the baked water does (W254); its shape is checked.
  std::string mixed;
  if (chosen->tier == scene::LiveWaterTier::Mixed) {
    if (!water_live::check_mixed_area(*chosen, error)) {
      if (error != nullptr) *error = scene_path + ": " + *error;
      return false;
    }
    if (!look) mixed = water_live::k_mixed_kept_baked;
  }
  // A baked block steps nothing, so it takes nothing from the ground.
  scene::LiveWater local = *chosen;
  if (local.tier != scene::LiveWaterTier::Live && !look) local.bed_from_ground = false;
  const scene::LiveWater* block = &local;
  auto state = std::make_unique<State>();
  // W211: the bed from the drawn ground, the scene's baked water (water_live.md, "A domain over a
  // scene's own ground"). Only for a block that asks, so a scene with none samples nothing.
  std::unique_ptr<renderer::TerrainSampler> sampler;
  std::unique_ptr<DrawnWindow> window;
  water_live::DomainGround ground;
  const auto bed_start = std::chrono::steady_clock::now();
  if (block->bed_from_ground && data.terrain.enabled) {
    sampler = std::make_unique<renderer::TerrainSampler>(data.terrain);
    if (!sampler->ok()) {
      if (error != nullptr)
        *error = scene_path + ": live_water.bed_from_ground: " + sampler->error();
      return false;
    }
    window = std::make_unique<DrawnWindow>();
    if (!make_window(data.terrain, data.world, *block, *sampler, *window, error)) {
      if (error != nullptr) *error = scene_path + ": " + *error;
      return false;
    }
    ground = water_live::DomainGround{&drawn_height, window.get()};
  }
  // W240: the sampler's making and the window's read, the bed's part before the domain is made.
  const f64 window_ms =
      std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - bed_start).count();
  Vector<scene::WaterBody> bodies;
  Vector<scene::WaterChannel> channels;
  std::string grid_body;
  for (const renderer::SceneMeshInfo& info : data.mesh_info) {
    if (!info.water) continue;
    if (info.water->channel)
      channels.push_back(info.water->channel_source);
    else if (!info.water->body.shape.grid)  // W192's grid body is the domain's drawing, not baked
      bodies.push_back(info.water->body);
    else if (grid_body.empty())
      grid_body = info.water->body.name;
  }
  // R266: the body the domain starts from, which the reader left out of the drawing for it.
  if (data.live_water_start) bodies.push_back(*data.live_water_start);
  water_live::DomainWaters waters;
  waters.bodies = {bodies.data(), bodies.size()};
  waters.channels = {channels.data(), channels.size()};
  // W223: the rule beside baked water judged by where each is drawn (water_live.md, "Beside baked
  // water"); a scene with no baked water makes nothing here.
  BakedFootprints footprints;
  make_footprints(footprints, data, *block, waters, sampler.get());
  water_live::DomainDesc domain;
  if (look) {
    // W335: the area's first live reach (W252, W306), its tiles the host's below.
    Vector<water_live::MixedReach> reaches;
    water_live::mixed_reaches(*block, waters.channels, reaches);
    if (reaches.empty()) {
      if (error != nullptr)
        *error = scene_path + ": live water \"" + block->name +
                 "\" has no live reach for water_live.mixed.look to step";
      return false;
    }
    if (!water_live::mixed_domain(*block, {reaches.data(), reaches.size()}, 0, waters, ground,
                                  domain, nullptr, error)) {
      if (error != nullptr) *error = scene_path + ": " + *error;
      return false;
    }
    state->reaches = static_cast<u32>(reaches.size());
    state->reach = reaches[0].channel;
    domain.live = false;        // no card domain: the tiles step on the host
    state->look_desc = domain;  // a copy: `domain` is read below
  } else if (!water_live::domain_from_block(*block, domain, error,
                                            ground.height ? &ground : nullptr, &waters)) {
    if (error != nullptr) *error = scene_path + ": " + *error;
    return false;
  }
  // W224: a mask region named this area at the read; the outline it took is this domain's water at
  // tick 0 cell for cell when the read made the bed as the load does (the world filled first).
  if (g_mask_cells_made && g_mask_area == chosen->name) {
    scene::TerrainMaskCells now;
    state->mask_wet_cells = water_live::wet_cells(domain, now);
    state->mask_cells_checked = true;
    bool same = now.nx == g_mask_cells.nx && now.nz == g_mask_cells.nz &&
                std::bit_cast<u32>(now.cell_m) == std::bit_cast<u32>(g_mask_cells.cell_m) &&
                std::bit_cast<u64>(now.corner.x) == std::bit_cast<u64>(g_mask_cells.corner.x) &&
                std::bit_cast<u64>(now.corner.z) == std::bit_cast<u64>(g_mask_cells.corner.z) &&
                now.runs.size() == g_mask_cells.runs.size();
    for (u32 k = 0; same && k < now.runs.size(); ++k)
      same = now.runs[k] == g_mask_cells.runs[k];
    state->mask_cells_match = same;
  }
  // W240 (water_live.md, "When."): the domain's whole making, of which the bed is the sampler, the
  // window and the centres alone, and the rule beside baked water `baked_check_ms`.
  state->domain_load_ms =
      std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - bed_start).count();
  if (window) {
    state->bed_from_ground = true;
    state->bed_tiled = window->tiled;
    state->bed_spacing_m = window->tiled ? static_cast<f64>(window->lattice.spacing_mm) / 1000.0
                                         : window->lattice.spacing;
    state->bed_points = u64{window->nx} * window->nz;
    state->bed_load_ms = window_ms + domain.bed_ms;
    // How far the provider's own surface at the cells' centres (what the ground-follow stands on)
    // lies from the drawn ground the bed is: at most 65,536 cells, evenly strided.
    const u32 cells = domain.grid.nx * domain.grid.ny;
    const u32 stride = cells > 65536u ? cells / 65536u : 1u;
    const f64 cell = static_cast<f64>(domain.grid.cell_m);
    for (u32 c = 0; c < cells; c += stride) {
      const f64 x = block->origin.x + (c % domain.grid.nx + 0.5) * cell;
      const f64 z = block->origin.z + (c / domain.grid.nx + 0.5) * cell;
      const f64 point = static_cast<f64>(sampler->provider().height_mm(
          data.terrain.time_s, scene_gen::nearest_mm(x), scene_gen::nearest_mm(z)));
      const f64 diff = std::fabs(point - (domain.bed_m[c] + block->origin.y));
      state->bed_point_diff_max_m = std::max(state->bed_point_diff_max_m, diff);
    }
  }
  state->start_body = domain.start_body;
  state->start_claimed = data.live_water_start.has_value();
  state->name = domain.name;
  state->live = domain.live;
  if (!mixed.empty()) {
    state->mixed = true;
    state->baked = mixed;
    std::fprintf(stderr, "engine-view: live water \"%s\" is a mixed area: %s\n",
                 domain.name.c_str(), mixed.c_str());
  }
  state->grid = domain.grid;
  state->baked_cells_asked = domain.baked_cells_asked;
  state->baked_check_ms = domain.baked_check_ms;
  state->baked_by_water = domain.baked_by_water;
  for (const water_live::BakedWaterCost& cost : domain.baked_by_water)
    state->baked_cost.push_back(footprint_cost(footprints, cost));
  state->baked_sampler_ms = footprint_sampler_ms(footprints);
  // W223 (water_live.md, "A stream that runs in" and "An open edge meets the water beside it"):
  // said once at the load, each stream that runs in and each edge that is not a wall that gives its
  // water to baked water, each edge named by its kind (W279).
  const water_state::Edge kinds[4] = {domain.edges.west, domain.edges.east, domain.edges.south,
                                      domain.edges.north};
  state->inflows = domain.inflows;
  for (const water_live::EdgeInflow& in : domain.inflows)
    if (in.taken)
      std::fprintf(stderr,
                   "engine-view: live water \"%s\": the baked channel \"%s\" runs in through its "
                   "%s edge, %.4g m^3/s over %u of its cells, a source\n",
                   domain.name.c_str(), in.channel.c_str(), water_live::k_edge_names[in.edge],
                   in.discharge_m3s, in.last - in.first + 1);
    else
      std::fprintf(stderr,
                   "engine-view: live water \"%s\": the baked channel \"%s\" ends at its %s %s "
                   "edge and is not taken in: an edge that is neither a wall nor outflow-only "
                   "brings water in of its own (W229, W279)\n",
                   domain.name.c_str(), in.channel.c_str(), edge_kind_name(kinds[in.edge]),
                   water_live::k_edge_names[in.edge]);
  for (u32 e = 0; e < 4; ++e) {
    state->meets[e] = domain.meets[e];
    const water_live::EdgeMeets& m = domain.meets[e];
    if (!domain.live || m.name.empty()) continue;
    std::fprintf(stderr,
                 "engine-view: live water \"%s\": its %s %s edge hands what crosses it to the "
                 "baked %s \"%s\" (%u of its %u cells), counted; the baked water does nothing "
                 "with it yet (W194)\n",
                 domain.name.c_str(), edge_kind_name(kinds[e]), water_live::k_edge_names[e],
                 m.channel ? "channel" : "body", m.name.c_str(), m.cells, m.edge_cells);
  }
  if (domain.live) {
    // W227: the read's trial refused the domain (`live_water_claims`), so its start body is drawn
    // baked and the domain is not made a second time; the same sentence stands for both.
    std::string why = data.live_water_refused;
    const bool refused_at_read = !why.empty();
    if (refused_at_read || !state->water.create(device, domain, water_live::LiveOptions{}, &why)) {
      // R266: the body it starts from was left out of the scene's drawing for the live domain, so
      // running baked would draw that pool nowhere: refused, naming both. Since W227 only a device
      // that made the step at the read's trial and refuses it now comes here.
      if (state->start_claimed) {
        if (error != nullptr)
          *error = scene_path + ": live water \"" + domain.name +
                   "\" cannot run live on this device (" + why + "), and the baked body \"" +
                   domain.start_body +
                   "\" it starts from is not drawn baked while its domain is live: set the "
                   "domain's tier to Baked to draw the body";
        return false;
      }
      // ADR-0081 decision 12: said once, and the scene runs without it; W227: with its start body
      // drawn baked, which the summary's block says too (`start_body_baked_because`).
      state->baked = why;
      if (refused_at_read) state->start_baked = "the device refused the domain: " + why;
      std::fprintf(stderr, "engine-view: live water \"%s\" runs baked: %s%s%s%s\n",
                   domain.name.c_str(), why.c_str(), refused_at_read ? "; the baked body \"" : "",
                   refused_at_read ? domain.start_body.c_str() : "",
                   refused_at_read ? "\" it starts from is drawn baked" : "");
    } else {
      // ADR-0081 decision 5: a scheduler only where a capability installs a system in it.
      sim::SimSchedulerConfig config;
      config.hz = water_live::k_tick_hz;
      state->scheduler = std::make_unique<sim::SimScheduler>(config);
      state->water.install(*state->scheduler);
      if (!renderer.add_frame_step(&record_step, &commit_step, state.get(), k_zone, error)) {
        if (error != nullptr) *error = "live water: " + *error;
        return false;
      }
      state->registered = true;
      // W192: the body drawn from this domain is the grid body whose grid is the domain's.
      const renderer::GpuScene& scene = renderer.scene();
      u32 lifted = ~0u;
      for (u32 k = 0; k < scene.water_live_count(); ++k) {
        const gfx::WaterLiveGrid* g = scene.water_live_grid(k);
        const WorldPos c = scene.water_live_corner(k);
        const bool same = g->nx == domain.grid.nx && g->ny == domain.grid.ny &&
                          g->cell_m == domain.grid.cell_m &&
                          std::fabs(c.x - domain.grid.origin.x) < 1e-6 &&
                          std::fabs(c.y - domain.grid.origin.y) < 1e-6 &&
                          std::fabs(c.z - domain.grid.origin.z) < 1e-6;
        if (same) {
          lifted = k;
          break;
        }
      }
      if (scene.water_live_count() > 0 && lifted == ~0u) {
        if (error != nullptr)
          *error = scene_path + ": no water body's grid is live domain \"" + domain.name +
                   "\"'s (the same corner, cells and cell size)";
        renderer.remove_frame_step(&record_step, state.get());
        return false;
      }
      state->renderer = &renderer;
      // R266: a start body the read kept (streaming was asked for) is drawn baked, so a grid body
      // the run lifted after all (streaming refused) stays parked rather than draw the pool twice.
      if (state->start_claimed || domain.start_body.empty()) state->body = lifted;
      // R266: said once, what the scene's drawing left out; the reader claims the body only where
      // a grid body draws the domain, so an unclaimed one stays drawn baked, and why is said.
      if (state->start_claimed)
        std::fprintf(stderr,
                     "engine-view: live water \"%s\" starts from the baked body \"%s\", which is "
                     "its water at tick 0 and is not drawn baked\n",
                     domain.name.c_str(), domain.start_body.c_str());
      else if (!domain.start_body.empty() && state->body == ~0u) {
        state->start_baked = grid_body.empty() ? "the scene has no grid body"
                             : lifted == ~0u   ? "this run lifts no grid body"
                                               : "streaming was asked for, so the grid body "
                                                 "the run lifted after all is left parked";
        std::fprintf(stderr,
                     "engine-view: live water \"%s\" starts from the baked body \"%s\", which "
                     "stays drawn baked: nothing draws the live domain (%s)\n",
                     domain.name.c_str(), domain.start_body.c_str(), state->start_baked.c_str());
      }
    }
  }
  // W212: a grid body nothing lifts stays parked under the ground; said, not silent. The state
  // still steps where it can.
  if (!grid_body.empty() && state->body == ~0u && !look) {
    // R266: lifted, and kept parked under the start body drawn baked.
    const bool kept = !state->start_baked.empty() && renderer.scene().water_live_count() > 0;
    state->body_not_drawn = !domain.live            ? "the domain's tier is baked"
                            : !state->baked.empty() ? "the domain runs baked: " + state->baked
                            : kept ? "the baked body \"" + domain.start_body + "\" is drawn instead"
                                   : "this run lifts no grid body (a streamed scene's pool pass "
                                     "does not)";
    std::fprintf(stderr, "engine-view: water body \"%s\" is not drawn: %s\n", grid_body.c_str(),
                 state->body_not_drawn.c_str());
  }
  // W335 (docs/experiments/water-tile-bodies.md): the switch for looking, said once at the load.
  if (look) {
    state->mixed = true;
    if (!look_load(*state, device, renderer, error)) {
      if (error != nullptr) *error = scene_path + ": live water \"" + domain.name + "\": " + *error;
      look_free(*state);
      return false;
    }
    std::fprintf(
        stderr,
        "engine-view: live water \"%s\" is a mixed area stepped and drawn live by "
        "water_live.mixed.look, its reach \"%s\" (the first of %u) in %u tiles, %u of them "
        "with a grid body to draw them, and %u grid bodies on no tile's square, parked: "
        "%s\n",
        domain.name.c_str(), state->reach.c_str(), state->reaches, state->bodies.tiles(),
        state->bodies.bodied(), state->look_stray, k_look_lacks);
  }
  g_state = std::move(state);
  return true;
}

void live_water_frame(u64 world_ticks, f64 world_rate) {
  if (g_state && g_state->look) {  // W335: one tile tick a world tick, as a live domain's
    while (g_state->look_ticks < world_ticks)
      look_tick(*g_state, world_rate);
    return;
  }
  if (!g_state || !g_state->scheduler) return;
  g_state->water.set_world_rate(world_rate);
  while (g_state->scheduler->tick().value < world_ticks)
    g_state->scheduler->step();
  arm(*g_state);
}

JsonValue live_water_summary() {
  if (!g_state) return JsonValue::null();
  State& s = *g_state;
  JsonValue out = JsonValue::object();
  out.set("name", s.name);
  out.set("tier", s.mixed ? "mixed" : (s.live && s.baked.empty() ? "live" : "baked"));
  if (!s.baked.empty()) out.set("baked_because", s.baked);
  if (!s.body_not_drawn.empty()) out.set("body_not_drawn", s.body_not_drawn);  // W212
  if (s.mask_cells_checked) {                                                  // W224
    JsonValue cells = JsonValue::object();
    cells.set("wet_cells", s.mask_wet_cells);
    cells.set("matches_start", s.mask_cells_match);
    out.set("mask_cells", std::move(cells));
  }
  out.set("nx", u64{s.grid.nx});
  out.set("ny", u64{s.grid.ny});
  out.set("cell_m", static_cast<f64>(s.grid.cell_m));
  JsonValue origin = JsonValue::array();
  origin.push_back(s.grid.origin.x);
  origin.push_back(s.grid.origin.y);
  origin.push_back(s.grid.origin.z);
  out.set("origin", std::move(origin));
  if (s.look) out.set("look", look_summary(s));  // W335
  if (!s.water.stepping()) return out;
  s.water.finish();
  const water_live::LiveStats& st = s.water.stats();
  const water_live::OwedTicks& owed = s.water.owed();
  out.set("world_ticks", s.scheduler ? s.scheduler->tick().value : u64{0});
  out.set("ticks_owed", st.ticks_owed);
  out.set("ticks_committed", st.ticks_committed);
  out.set("ticks_stepped", st.ticks_read);
  out.set("ticks_still", st.ticks_still);
  out.set("ticks_dropped", owed.dropped());
  out.set("first_dropped", owed.first_dropped());
  out.set("freezes", owed.freezes());
  out.set("ticks_waiting", u64{owed.size()});
  out.set("last_tick", st.last_tick_read);
  out.set("substeps", st.substeps);
  out.set("most_substeps", u64{st.most_substeps});
  out.set("overruns", st.overruns);
  out.set("most_lag_ticks", u64{st.most_lag});
  out.set("time_s", st.time_s);
  out.set("recordings", st.recordings);
  out.set("commits", st.commits);
  out.set("restarts", u64{st.restarts});
  out.set("ticks_unread", st.ticks_unread);
  out.set("slots_per_tick", u64{s.water.options().slots_per_tick});
  out.set("max_slots", u64{s.water.options().max_slots});
  out.set("freeze_lag_ticks", u64{water_live::k_freeze_lag_ticks});
  out.set("volume_m3_tick0", s.water.initial_volume_m3());
  // W211 (water_live.md, "A domain over a scene's own ground"): the bed, the edges, the sources
  // and the whole account.
  out.set("bed", s.bed_from_ground ? "ground" : "floor");
  if (s.bed_from_ground) {
    out.set("bed_ground", s.bed_tiled ? "tiles" : "grid");
    out.set("bed_spacing_m", s.bed_spacing_m);
    out.set("bed_points", s.bed_points);
    out.set("bed_load_ms", s.bed_load_ms);
    out.set("bed_point_diff_max_m", s.bed_point_diff_max_m);
  }
  const water_state::Edges& edges = s.water.edges();
  std::string open;
  const auto edge = [&open](water_state::Edge e, const char* name) {
    if (e != water_state::Edge::open) return;
    if (!open.empty()) open += ",";
    open += name;
  };
  edge(edges.west, "west");
  edge(edges.east, "east");
  edge(edges.south, "south");
  edge(edges.north, "north");
  out.set("open_edges", open);
  // W223: the rule beside baked water's questions and what they took (0 for a scene with none).
  out.set("baked_cells_asked", s.baked_cells_asked);
  out.set("baked_check_ms", s.baked_check_ms);
  out.set("domain_load_ms", s.domain_load_ms);  // W240: holds the bed's and the rule's
  // W273: the rule's own sampler's making, inside the first body's `ms` and outside its `read_ms`
  // (0 where the rule reads the bed's sampler).
  out.set("baked_sampler_ms", s.baked_sampler_ms);
  // W246: the same by water, the channels together and each body by name, in the order met.
  JsonValue by_water = JsonValue::array();
  for (u32 k = 0; k < static_cast<u32>(s.baked_by_water.size()); ++k) {
    const water_live::BakedWaterCost& cost = s.baked_by_water[k];
    JsonValue item = JsonValue::object();
    item.set("kind", cost.channels ? "channels" : "body");
    if (!cost.channels) item.set("water", cost.name);
    item.set("cells_asked", cost.cells_asked);
    item.set("ms", cost.ms);
    const FootprintCost& read = s.baked_cost[k];
    item.set("read_ms", read.read_ms);
    if (!cost.channels) {
      item.set("outline_tests", read.outline_tests);  // W246's bound
      // W273: the ground the body's reading read (its flood, its rim's plan), counted, and the
      // world's tiles those reads fell in; whether its rim's reach was planned at all.
      item.set("ground_reads", read.ground_reads);
      item.set("ground_tiles", read.ground_tiles);
      item.set("rim_planned", read.rim_plans != 0);
    }
    by_water.push_back(std::move(item));
  }
  out.set("baked_by_water", std::move(by_water));
  // W223: each edge that is not a wall (W279: whatever its kind), what it meets and what crossed
  // it; the card's ledger keeps a sum an edge (W228), so each edge's own volume is reported
  // whatever the count of such edges, and their sum is `open_out_m3`.
  const water_state::Edge sides[4] = {edges.west, edges.east, edges.south, edges.north};
  JsonValue crossings = JsonValue::array();
  for (u32 e = 0; e < 4; ++e) {
    if (sides[e] == water_state::Edge::closed) continue;
    const water_live::EdgeMeets& m = s.meets[e];
    JsonValue item = JsonValue::object();
    item.set("edge", water_live::k_edge_names[e]);
    item.set("meets", m.name.empty() ? "nothing" : m.name);
    item.set("meets_kind", m.name.empty() ? "nothing" : (m.channel ? "channel" : "body"));
    item.set("cells_met", u64{m.cells});
    item.set("cells", u64{m.edge_cells});
    item.set("out_m3", st.open_edge_m3[e]);
    crossings.push_back(std::move(item));
  }
  out.set("edges", std::move(crossings));
  // W223: the streams that run in (their discharge is in `discharge_m3s` and the sources' sums).
  JsonValue inflows = JsonValue::array();
  for (const water_live::EdgeInflow& in : s.inflows) {
    JsonValue item = JsonValue::object();
    item.set("edge", water_live::k_edge_names[in.edge]);
    item.set("channel", in.channel);
    item.set("discharge_m3s", in.discharge_m3s);
    item.set("cells", u64{in.last - in.first + 1});
    item.set("taken", in.taken);
    if (!in.taken) item.set("why", std::string(edge_kind_name(sides[in.edge])) + " edge");
    inflows.push_back(std::move(item));
  }
  out.set("inflows", std::move(inflows));
  out.set("discharge_m3s", s.water.discharge_m3s());
  out.set("source_m3", st.source_m3);
  out.set("source_owed_m3", s.water.discharge_m3s() * st.time_s);
  out.set("open_out_m3", st.open_out_m3);
  out.set("roundoff_m3", st.roundoff_m3);
  if (!s.start_body.empty()) {
    out.set("start_body", s.start_body);
    out.set("start_body_claimed", s.start_claimed);  // R266: not drawn baked
    if (!s.start_baked.empty()) out.set("start_body_baked_because", s.start_baked);
  }
  water_live::Account account;
  std::string error;
  if (s.water.read_account(account, &error)) {
    const f64 volume = account.volume_m3;
    out.set("volume_m3", volume);
    out.set("volume_drift_m3", volume - s.water.initial_volume_m3());
    out.set("volume_drift_relative",
            s.water.initial_volume_m3() > 0.0
                ? (volume - s.water.initial_volume_m3()) / s.water.initial_volume_m3()
                : 0.0);
    out.set("source_remainder_m3", account.remainder_m3);
    out.set("max_depth_m", account.max_depth_m);
    out.set("wet_cells", account.wet_cells);
    // held + out == tick 0 + sources + round-off, to the update's own rounding (water_live.md,
    // "Invariants": S x cells x 2^-24 x h_max x area).
    out.set("account_drift_m3",
            volume + st.open_out_m3 - s.water.initial_volume_m3() - st.source_m3 - st.roundoff_m3);
    const f64 area = static_cast<f64>(s.grid.cell_m) * static_cast<f64>(s.grid.cell_m);
    out.set("account_bound_m3", static_cast<f64>(st.substeps) * static_cast<f64>(s.grid.nx) *
                                    static_cast<f64>(s.grid.ny) * account.max_depth_m * area /
                                    16777216.0);
    // W225 (water_live.md, "Where the water ends"): what tells an author the water reached an
    // edge of the domain, and where it stands. Read once at the end, from the copy just summed.
    const u32 nx = s.grid.nx;
    const u32 ny = s.grid.ny;
    Vector<f32> planes;
    planes.resize(s.water.step().state_planes() * nx * ny, 0.0f);
    if (s.water.step().read_state_bits({planes.data(), planes.size()}, &error)) {
      // The deepest water in each edge's row of cells: on a wall, water standing against it; on an
      // open edge, water crossing it as the run ends (`edges`' `out_m3` is what crossed in all).
      f64 edge_m[4] = {0.0, 0.0, 0.0, 0.0};  // west, east, south, north
      for (u32 y = 0; y < ny; ++y) {
        edge_m[0] = std::max(edge_m[0], static_cast<f64>(planes[y * nx]));
        edge_m[1] = std::max(edge_m[1], static_cast<f64>(planes[y * nx + nx - 1]));
      }
      for (u32 x = 0; x < nx; ++x) {
        edge_m[2] = std::max(edge_m[2], static_cast<f64>(planes[x]));
        edge_m[3] = std::max(edge_m[3], static_cast<f64>(planes[(ny - 1) * nx + x]));
      }
      JsonValue edge_depth = JsonValue::object();
      edge_depth.set("west", edge_m[0]);
      edge_depth.set("east", edge_m[1]);
      edge_depth.set("south", edge_m[2]);
      edge_depth.set("north", edge_m[3]);
      out.set("edge_depth_m", std::move(edge_depth));
      // Where water stands: each connected run (four neighbours) of cells deeper than k_pool_m
      // whose Froude number |u| / sqrt(g h) is under k_pool_froude, so a pond, a current through it
      // included, and the sheet running down to it or out of it are told apart (on a slope of two
      // per cent or more, Manning's n 0.04 runs a sheet 5 to 20 cm deep at a Froude number of 0.7
      // or more); largest first, at most k_pools, each with its volume, deepest cell and world
      // rectangle.
      constexpr f32 k_pool_m = 0.05f;
      constexpr f32 k_pool_froude = 0.3f;
      constexpr f32 k_gravity = 9.81f;
      constexpr u32 k_pools = 8;
      const u32 cells = nx * ny;
      const auto standing = [&planes, cells](u32 i) {
        const f32 h = planes[i];
        if (!(h > k_pool_m)) return false;
        const f32 hu = planes[cells + i];
        const f32 hv = planes[2 * cells + i];
        return hu * hu + hv * hv < k_pool_froude * k_pool_froude * k_gravity * h * h * h;
      };
      struct Pool {
        f64 volume_m3 = 0.0;
        f64 deepest_m = 0.0;
        u32 count = 0;
        u32 x0 = 0, x1 = 0, y0 = 0, y1 = 0;
      };
      Vector<Pool> pools;
      Vector<u32> label;
      label.resize(nx * ny, 0u);
      Vector<u32> stack;
      for (u32 i = 0; i < nx * ny; ++i) {
        if (label[i] != 0u || !standing(i)) continue;
        pools.push_back(Pool{});
        Pool& p = pools.back();
        p.x0 = p.x1 = i % nx;
        p.y0 = p.y1 = i / nx;
        label[i] = static_cast<u32>(pools.size());
        stack.push_back(i);
        while (!stack.empty()) {
          const u32 c = stack.back();
          stack.pop_back();
          const u32 cx = c % nx;
          const u32 cy = c / nx;
          p.volume_m3 += static_cast<f64>(planes[c]) * area;
          p.deepest_m = std::max(p.deepest_m, static_cast<f64>(planes[c]));
          ++p.count;
          p.x0 = std::min(p.x0, cx);
          p.x1 = std::max(p.x1, cx);
          p.y0 = std::min(p.y0, cy);
          p.y1 = std::max(p.y1, cy);
          const u32 next[4] = {cx > 0 ? c - 1 : c, cx + 1 < nx ? c + 1 : c, cy > 0 ? c - nx : c,
                               cy + 1 < ny ? c + nx : c};
          for (const u32 n : next) {
            if (label[n] != 0u || !standing(n)) continue;
            label[n] = static_cast<u32>(pools.size());
            stack.push_back(n);
          }
        }
      }
      // Stable, so pools of equal volume (a fixture mirrored about an axis makes them) keep the
      // scan's row-major order: the list, and which eight survive the cut, are the state's alone
      // and not the standard library's (std::sort leaves equal elements in any order).
      std::stable_sort(pools.begin(), pools.end(),
                       [](const Pool& a, const Pool& b) { return a.volume_m3 > b.volume_m3; });
      JsonValue list = JsonValue::array();
      const f64 cell = static_cast<f64>(s.grid.cell_m);
      for (u32 k = 0; k < pools.size() && k < k_pools; ++k) {
        const Pool& p = pools[k];
        JsonValue pool = JsonValue::object();
        pool.set("volume_m3", p.volume_m3);
        pool.set("deepest_m", p.deepest_m);
        pool.set("cells", u64{p.count});
        JsonValue low = JsonValue::array();
        low.push_back(s.grid.origin.x + static_cast<f64>(p.x0) * cell);
        low.push_back(s.grid.origin.z + static_cast<f64>(p.y0) * cell);
        JsonValue high = JsonValue::array();
        high.push_back(s.grid.origin.x + static_cast<f64>(p.x1 + 1) * cell);
        high.push_back(s.grid.origin.z + static_cast<f64>(p.y1 + 1) * cell);
        pool.set("min", std::move(low));
        pool.set("max", std::move(high));
        list.push_back(std::move(pool));
      }
      out.set("pools", std::move(list));
    }
  } else {
    out.set("volume_error", error);
  }
  // The state's bytes (FNV-1a over every plane), for a case comparing two runs on one device.
  char hash[17];
  std::snprintf(hash, sizeof hash, "%016llx",
                static_cast<unsigned long long>(s.water.step().state_hash(&error)));
  out.set("state_hash", std::string(hash));
  return out;
}

void live_water_end(renderer::SceneRenderer& renderer) {
  if (!g_state) return;
  if (g_state->registered) renderer.remove_frame_step(&record_step, g_state.get());
  if (g_state->look_registered) renderer.remove_frame_step(&record_look, g_state.get());
  look_free(*g_state);
  g_state.reset();
}

water_live::LiveWater* live_water() noexcept {
  return g_state && g_state->water.stepping() ? &g_state->water : nullptr;
}

}  // namespace engine::view

#else  // a build without the capability: a baked block is carried, a live one refused

namespace engine::view {

bool live_water_load(const renderer::SceneData& data, const std::string& scene_path,
                     const gfx::Device&, renderer::SceneRenderer&, std::string* error) {
  // A mixed area draws its baked water until W254, so it is carried as a baked one is (W252).
  for (const scene::LiveWater& area : data.live_water) {
    if (area.tier != scene::LiveWaterTier::Live) continue;
    if (error != nullptr)
      *error = scene_path +
               ": live_water names a live domain, which this build does not have: its capability "
               "(water_live) is switched off or not linked into this executable";
    return false;
  }
  return true;
}

void live_water_claims(bool, const gfx::Device&, MainThreadCall*,
                       renderer::SceneFileOptions& options) noexcept {
  options.live_water = false;
  options.live_water_look = false;
}
void live_water_frame(u64, f64) {}
bool live_water_flight(bool, bool, f64, std::string*) { return true; }
void live_water_attach(FlySession&, u32, const f64*) {}
JsonValue live_water_summary() { return JsonValue::null(); }
void live_water_end(renderer::SceneRenderer&) {}
water_live::LiveWater* live_water() noexcept { return nullptr; }

}  // namespace engine::view

#endif
