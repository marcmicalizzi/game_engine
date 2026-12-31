// Puddles (standing_water.h; docs/subsystems/terrain.md, "Standing water"; roadmap W409): the
// hollows of a rectangle of heights, the level the water of each stands at, and the buffer the
// shaders read. The filled surface is Priority-Flood's (Barnes, Lehman and Mulla 2014, as read for
// docs/experiments/puddles-grounding.md): from every outlet inwards, the lowest point first, each
// point's way out is the higher of itself and the way it was reached by. The level in a hollow is
// the volume balance over its sorted heights (Barnes, Callaghan and Wickert 2021, the same page).

#include "renderer_log.h"

#include <core/profiling/startup_trace.h>
#include <domain/gfx/standing_water.h>
#include <domain/scene_gen/exclusion.h>
#include <domain/scene_gen/scene_gen.h>
#include <systems/renderer/standing_water.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>

namespace engine::renderer {

namespace {

// Heights and depths are whole tenths of a millimetre.
constexpr f64 k_units_per_m = 10000.0;
constexpr i32 k_body_units = k_standing_water_body_mm * 10;
// A height past this has no whole number of units in 32 bits.
constexpr f64 k_max_height_m = 200000.0;
// Past this a tile's number would leave 32 bits at the smallest cell.
constexpr f64 k_max_reach_m = 1e9;
constexpr i32 k_no_level = std::numeric_limits<i32>::min();

i64 floor_div(i64 a, i64 b) noexcept { return a >= 0 ? a / b : -((-a + b - 1) / b); }

bool refuse(std::string* error, const std::string& why) {
  if (error != nullptr) *error = "terrain.standing_water: " + why;
  return false;
}

// Calls `f` with each of the point's neighbours, eight or fewer at the rectangle's edge.
template <class F>
void for_neighbours(u32 p, u32 nx, u32 nz, F&& f) {
  const u32 x = p % nx, z = p / nx;
  const u32 x0 = x == 0 ? 0 : x - 1, x1 = std::min(x + 1, nx - 1);
  const u32 z0 = z == 0 ? 0 : z - 1, z1 = std::min(z + 1, nz - 1);
  for (u32 b = z0; b <= z1; ++b)
    for (u32 a = x0; a <= x1; ++a)
      if (a != x || b != z) f(b * nx + a);
}

// Every point's lowest way out: the highest ground on the lowest path from it to an outlet, or its
// own height where nothing round it is higher.
void ways_out(const Vector<i32>& ground, std::span<const u8> drains, u32 nx, u32 nz,
              Vector<i32>& out) {
  const u32 n = ground.size();
  out.assign(n, 0);
  Vector<u8> reached;
  reached.assign(n, u8{0});
  Vector<std::pair<i32, u32>> open;  // a binary heap, lowest first, a tie to the smaller index
  const auto later = [](const std::pair<i32, u32>& a, const std::pair<i32, u32>& b) {
    return a > b;
  };
  const auto push = [&](i32 level, u32 p) {
    out[p] = level;
    reached[p] = 1;
    open.push_back({level, p});
    std::push_heap(open.begin(), open.end(), later);
  };
  for (u32 p = 0; p < n; ++p) {
    const u32 x = p % nx, z = p / nx;
    const bool edge = x == 0 || z == 0 || x + 1 == nx || z + 1 == nz;
    if (edge || (!drains.empty() && drains[p] != 0)) push(ground[p], p);
  }
  while (!open.empty()) {
    std::pop_heap(open.begin(), open.end(), later);
    const std::pair<i32, u32> at = open.back();
    open.pop_back();
    for_neighbours(at.second, nx, nz, [&](u32 q) {
      if (reached[q] == 0) push(std::max(ground[q], at.first), q);
    });
  }
}

// The level `volume` (units over points) stands at over the ascending heights of one hollow, which
// hold more than it.
i32 level_of(const Vector<i32>& sorted, i64 volume) {
  const u32 n = sorted.size();
  i64 sum = 0;
  u32 k = 0;
  while (k < n) {
    sum += sorted[k];
    ++k;
    if (k < n && static_cast<i64>(k) * sorted[k] - sum >= volume) break;
  }
  return static_cast<i32>(floor_div(volume + sum, static_cast<i64>(k)));
}

}  // namespace

bool find_standing_water(const StandingWaterGrid& grid, std::span<const f32> heights,
                         std::span<const u8> drains, f32 amount_mm, StandingWaterField& out,
                         std::string* error) {
  out = StandingWaterField{};
  out.grid = grid;
  const u64 points = u64{grid.nx} * grid.nz;
  if (points == 0 || points > 0xFFFFFFFFull || grid.cell_mm <= 0 || heights.size() != points ||
      (!drains.empty() && drains.size() != points))
    return refuse(error, "the heights and the drains must be the lattice's points");
  if (!(amount_mm >= k_standing_water_min_amount_mm && amount_mm <= k_standing_water_max_amount_mm))
    return refuse(error, "amount_mm must be 0.1 to 100");
  const u32 n = static_cast<u32>(points);
  const i64 amount = static_cast<i64>(std::floor(static_cast<f64>(amount_mm) * 10.0 + 0.5));
  Vector<i32> ground;
  ground.resize(n);
  for (u32 p = 0; p < n; ++p) {
    const f64 h = static_cast<f64>(heights[p]);
    if (!(std::abs(h) <= k_max_height_m)) return refuse(error, "a height of the ground is no number");
    ground[p] = static_cast<i32>(std::floor(h * k_units_per_m + 0.5));
  }
  Vector<i32> way_out;
  ways_out(ground, drains, grid.nx, grid.nz, way_out);

  // A hollow is a connected set of points under their way out, and has one: two neighbours both
  // under theirs can each leave by the other's.
  Vector<i32> level;  // of the water over a point, k_no_level where none stands
  level.assign(n, k_no_level);
  Vector<u8> seen;
  seen.assign(n, u8{0});
  Vector<u32> members;
  Vector<i32> sorted;
  for (u32 first = 0; first < n; ++first) {
    if (seen[first] != 0 || way_out[first] <= ground[first]) continue;
    const i32 rim = way_out[first];
    members.clear();
    sorted.clear();
    members.push_back(first);
    seen[first] = 1;
    i64 capacity = 0;
    for (u32 m = 0; m < members.size(); ++m) {
      const u32 p = members[m];
      capacity += static_cast<i64>(rim) - ground[p];
      sorted.push_back(ground[p]);
      for_neighbours(p, grid.nx, grid.nz, [&](u32 q) {
        if (seen[q] != 0 || way_out[q] <= ground[q]) return;
        seen[q] = 1;
        members.push_back(q);
      });
    }
    std::sort(sorted.begin(), sorted.end());
    const i64 volume = amount * members.size();
    const i32 stands = volume >= capacity ? rim : level_of(sorted, volume);
    const i32 deepest = stands - sorted[0];
    if (deepest > k_body_units) {
      ++out.left_to_bodies;
      continue;
    }
    ++out.hollows;
    if (volume > capacity) ++out.spilled;
    out.deepest = std::max(out.deepest, deepest);
    for (const u32 p : members)
      if (ground[p] < stands) level[p] = stands;
  }

  // The signed depth, and beside the water how far the ground stands above its level: a neighbour
  // that holds none is never under it, so the sign changes where the ground meets the level.
  out.depth.assign(n, static_cast<i16>(gfx::k_standing_water_dry));
  for (u32 p = 0; p < n; ++p) {
    if (level[p] == k_no_level) continue;
    ++out.wet_points;
    out.depth[p] = static_cast<i16>(level[p] - ground[p]);  // at most k_body_units
    for_neighbours(p, grid.nx, grid.nz, [&](u32 q) {
      if (level[q] != k_no_level) return;
      const i64 under = static_cast<i64>(level[p]) - ground[q];
      const i32 dry = static_cast<i32>(std::clamp<i64>(under, -32767, -1));
      out.depth[q] = static_cast<i16>(std::max<i32>(out.depth[q], dry));
    });
  }
  return true;
}

void pack_standing_water(const StandingWaterField& field, StandingWaterUpload& out) {
  out = StandingWaterUpload{};
  out.hollows = field.hollows;
  out.spilled = field.spilled;
  out.left_to_bodies = field.left_to_bodies;
  out.deepest = field.deepest;
  if (field.wet_points == 0) return;
  constexpr i64 cells = k_standing_water_tile_cells;
  constexpr u32 side = k_standing_water_tile_cells + 1u;
  const StandingWaterGrid& g = field.grid;
  gfx::StandingWaterParams head;
  const i64 tx0 = floor_div(g.i0, cells), tx1 = floor_div(g.i0 + g.nx - 1, cells);
  const i64 tz0 = floor_div(g.j0, cells), tz1 = floor_div(g.j0 + g.nz - 1, cells);
  head.tile_x0 = static_cast<i32>(tx0);
  head.tile_z0 = static_cast<i32>(tz0);
  head.tiles_x = static_cast<u32>(tx1 - tx0 + 1);
  head.tiles_z = static_cast<u32>(tz1 - tz0 + 1);
  head.spacing_mm = static_cast<u32>(g.cell_mm);
  head.cells = k_standing_water_tile_cells;
  head.tile_words = gfx::standing_water_tile_words(k_standing_water_tile_cells);
  constexpr u32 head_words = sizeof(gfx::StandingWaterParams) / sizeof(u32);
  const u32 pages = head.tiles_x * head.tiles_z;
  out.words.assign(head_words + pages, gfx::k_standing_water_no_tile);
  std::memcpy(out.words.data(), &head, sizeof(head));
  Vector<u32> tile;
  for (u32 t = 0; t < pages; ++t) {
    const i64 i = (tx0 + t % head.tiles_x) * cells - g.i0;  // the tile's first point in the grid
    const i64 j = (tz0 + t / head.tiles_x) * cells - g.j0;
    tile.assign(head.tile_words, 0u);
    bool wet = false;
    for (u32 b = 0; b < side; ++b)
      for (u32 a = 0; a < side; ++a) {
        const i64 x = i + a, z = j + b;
        i32 depth = gfx::k_standing_water_dry;
        if (x >= 0 && z >= 0 && x < static_cast<i64>(g.nx) && z < static_cast<i64>(g.nz))
          depth = field.depth[static_cast<u32>(z * g.nx + x)];
        wet = wet || depth > 0;
        const u32 k = b * side + a;
        tile[k >> 1] |= (static_cast<u32>(depth) & 0xFFFFu) << ((k & 1u) * 16u);
      }
    if (!wet) continue;
    out.words[head_words + t] = out.tiles++;
    for (const u32 word : tile)
      out.words.push_back(word);
  }
}

bool standing_water_stated(const TerrainDesc& terrain) noexcept {
  return terrain.enabled && terrain.standing_water.has_value();
}

bool check_standing_water(const TerrainDesc& terrain, std::string* error) {
  if (!standing_water_stated(terrain)) return true;
  const scene::TerrainStandingWater& w = *terrain.standing_water;
  if (!terrain.materials.has_value())
    return refuse(error, "it is drawn on a ground of layers; give the terrain materials");
  if (terrain_moves(terrain))
    return refuse(error, "this ground moves with the hour, and its hollows with it");
  if (!(w.amount_mm >= k_standing_water_min_amount_mm &&
        w.amount_mm <= k_standing_water_max_amount_mm))
    return refuse(error, "amount_mm must be 0.1 to 100");
  if (w.cell_mm < k_standing_water_min_cell_mm || w.cell_mm > k_standing_water_max_cell_mm)
    return refuse(error, "cell_mm must be 50 to 1000");
  if (!(w.half_m > 0.0f && std::isfinite(w.half_m))) return refuse(error, "half_m must be above 0");
  if (static_cast<f64>(w.half_m) * 2000.0 >
      static_cast<f64>(w.cell_mm) * static_cast<f64>(k_standing_water_max_cells))
    return refuse(error, "the square holds more than " +
                             std::to_string(k_standing_water_max_cells) +
                             " cells a side; make it smaller or cell_mm larger");
  if (!(std::abs(w.center.x) <= k_max_reach_m && std::abs(w.center.z) <= k_max_reach_m))
    return refuse(error, "center must be within a million kilometres of the origin");
  return true;
}

bool prepare_standing_water(const TerrainDesc& terrain, StandingWaterUpload& out,
                            std::string* error) {
  out = StandingWaterUpload{};
  if (!standing_water_stated(terrain)) return true;
  if (!check_standing_water(terrain, error)) return false;
  ENGINE_STARTUP_STAGE("standing water");
  const scene::TerrainStandingWater& w = *terrain.standing_water;
  const TerrainSampler sampler(terrain);
  if (!sampler.ok()) return refuse(error, sampler.error());
  // The square's lattice points, its edges rounded outwards.
  const i64 cell = w.cell_mm;
  const i64 x_mm = scene_gen::nearest_mm(w.center.x), z_mm = scene_gen::nearest_mm(w.center.z);
  const i64 half_mm = scene_gen::nearest_mm(static_cast<f64>(w.half_m));
  StandingWaterGrid grid;
  grid.cell_mm = cell;
  grid.i0 = floor_div(x_mm - half_mm, cell);
  grid.j0 = floor_div(z_mm - half_mm, cell);
  grid.nx = static_cast<u32>(-floor_div(-(x_mm + half_mm), cell) - grid.i0 + 1);
  grid.nz = static_cast<u32>(-floor_div(-(z_mm + half_mm), cell) - grid.j0 + 1);
  // The heights a strip of rows at a time, so the places asked never hold more than the answer.
  constexpr u32 k_rows = 64;
  Vector<f32> heights;
  heights.resize(grid.nx * grid.nz);
  Vector<i64> xs, zs;
  for (u32 row = 0; row < grid.nz; row += k_rows) {
    const u32 rows = std::min(k_rows, grid.nz - row);
    xs.clear();
    zs.clear();
    for (u32 b = 0; b < rows; ++b)
      for (u32 a = 0; a < grid.nx; ++a) {
        xs.push_back((grid.i0 + a) * cell);
        zs.push_back((grid.j0 + row + b) * cell);
      }
    scene_gen::heights_by_place(sampler.provider(), terrain.time_s,
                                std::span<const i64>(xs.data(), xs.size()),
                                std::span<const i64>(zs.data(), zs.size()),
                                std::span<f32>(heights.data() + row * grid.nx, xs.size()));
  }
  // What takes a film's place or lets it out: a hole, a channel, a body's water.
  Vector<u8> drains;
  if (!terrain.exclusion.empty()) {
    constexpr u32 kinds =
        scene_gen::k_exclude_holes | scene_gen::k_exclude_channels | scene_gen::k_exclude_water;
    const scene_gen::Ground ground = sampler.provider().view();
    drains.assign(heights.size(), u8{0});
    for (u32 p = 0; p < drains.size(); ++p) {
      const i64 x = (grid.i0 + p % grid.nx) * cell, z = (grid.j0 + p / grid.nx) * cell;
      drains[p] = terrain.exclusion.excluded_mm(ground, x, z, kinds) ? 1 : 0;
    }
  }
  StandingWaterField field;
  if (!find_standing_water(grid, std::span<const f32>(heights.data(), heights.size()),
                           std::span<const u8>(drains.data(), drains.size()), w.amount_mm, field,
                           error))
    return false;
  pack_standing_water(field, out);
  ENGINE_LOG_INFO(log_renderer, "standing water", log::field("hollows", out.hollows),
                  log::field("spilled", out.spilled),
                  log::field("left_to_bodies", out.left_to_bodies),
                  log::field("deepest_mm", static_cast<f64>(out.deepest) * 0.1),
                  log::field("tiles", out.tiles),
                  log::field("bytes", u64{out.words.size()} * sizeof(u32)));
  if (out.left_to_bodies != 0)
    ENGINE_LOG_WARN(log_renderer, "a hollow is too deep for a puddle: state a body of water there",
                    log::field("hollows", out.left_to_bodies));
  return true;
}

bool upload_standing_water(const gfx::Device& device, const TerrainDesc& terrain,
                           gfx::BufferResource& out, std::string* error) {
  StandingWaterUpload upload;
  if (!prepare_standing_water(terrain, upload, error)) return false;
  return upload.words.empty() ||
         gfx::upload_buffer(device, upload.words.data(), u64{upload.words.size()} * sizeof(u32),
                            gfx::BufferUsage::Storage, out, error);
}

void scene_standing_water_specialize(gfx::Specialization& spec, bool stated) noexcept {
  if (stated) spec.set(gfx::k_spec_scene_standing_water, 1u);
}

}  // namespace engine::renderer
