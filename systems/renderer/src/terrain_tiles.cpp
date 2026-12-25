// The ground from the world's tiles (terrain_tiles.h; docs/subsystems/renderer.md, "The ground from
// the world's tiles"; ADR-0050, ADR-0092).
#include <core/base/assert.h>
#include <core/containers/hash_map.h>
#include <core/hash/hash.h>
#include <core/jobs/job_system.h>
#include <core/profiling/startup_trace.h>
#include <core/time/time.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/terrain_tiles.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <limits>
#include <renderer_log.h>
#include <string>

namespace engine::renderer {

namespace {

// Read when the tiles are built (renderer.md, "The ground from the world's tiles").
tunables::Float tile_slack{"renderer.terrain.tile_slack", 1.5, 1.0, 8.0,
                           "How much room each world tile's GPU slot and its level's arenas keep "
                           "above the largest tile the first layout built, as a factor"};
// Read when a host makes its tile description (renderer.md, "Ground to the horizon"). Six: on the
// endless desert the last reaches 77.8 km from the worst place its window lets the camera stand,
// past where flat ground meets the planet's horizon line from up to 1.9 km, so the ground runs to
// the horizon and the sky's planet shows below it from no height a flight reaches (five reached
// 38.9 km, and from 2,000 m left a band of the planet's flat colour under the horizon).
tunables::Int far_levels_tunable{
    "renderer.terrain.far_levels", 6, 0, static_cast<i64>(k_max_far_levels),
    "How many coarser levels of ground the world's tiles draw past their outermost ring, each "
    "twice the spacing and the reach of the one inside it (RenderSettings::terrain_far_levels -1)"};

tunables::Float far_error_px{"renderer.terrain.far_error_px", 0.0, 0.0, 1024.0,
                             "Far lattice's allowed measured error in pixels; zero keeps ratio 4"};
tunables::Float far_error_per_m{
    "renderer.terrain.far_error_per_m", 0.0, 0.0, 1024.0,
    "Per-scene measured far-height error envelope, metres per metre of lattice spacing"};
tunables::Int far_ratio_tunable{
    "renderer.terrain.far_ratio", 0, 0, 128,
    "Explicit far spacing / outer-ring spacing; zero derives or uses 4"};
// Read when a host makes its tile description, as the far levels' count is.
tunables::Bool far_whole_tunable{
    "renderer.terrain.far_whole_tiles", false,
    "Draw a tile of the finest far level whole or not at all: the rings leave it their tiles "
    "until they can draw every one under it, so coarser ground starts up to its diagonal nearer"};
tunables::Bool seam_coarse_tunable{
    "renderer.terrain.seam_coarse_side", false,
    "Between two rings' tiles the coarser one meets the finer one's whole edge with fans, so a "
    "tile is not built again when a coarser ring's tile beside it changes; false drops the finer "
    "edge onto the coarser lattice"};

i64 floor_div(i64 a, i64 b) noexcept {
  const i64 q = a / b;
  return (a % b != 0 && ((a < 0) != (b < 0))) ? q - 1 : q;
}

// Millimetres as a sentence says them: "4 m", "0.5 m".
std::string metres(i64 mm) {
  if (mm % 1000 == 0) return std::to_string(mm / 1000) + " m";
  char text[32];
  std::snprintf(text, sizeof(text), "%g m", static_cast<f64>(mm) / 1000.0);
  return text;
}

// **A far level the source has no ground for** (renderer.md, "The ground from the world's
// tiles"): the sentence names the level, the lattice it asks for and where that came from — the
// outermost ring's spacing, which the world block's rings and cells decide — and what a tile set
// would have to be built for to answer it. Until 2026-10-24 a world of four rings over a set built
// for three stopped with "a tile's heights or its cluster LOD could not be made" (roadmap W77).
std::string far_level_refusal(const TerrainTilesDesc& t, u32 k) {
  const TerrainFarLevel f = terrain_far_level(t, k);
  const u32 outer = t.ring_count - 1;
  const u32 cells = terrain_tile_cells(t, outer);
  const i64 tile_mm = std::llround(static_cast<f64>(t.tile_size) * 1000.0);
  const i64 outer_mm = tile_mm / static_cast<i64>(cells);
  std::string s = "world tiles: far level " + std::to_string(k) + " of " +
                  std::to_string(t.far_levels) + " asks the ground for heights every " +
                  metres(f.spacing) + ", filtered to " + metres(f.spacing) + " (" +
                  std::to_string(t.far_ratio) + " times ring " + std::to_string(outer) + "'s " +
                  metres(outer_mm) + ", the outermost ring's: " + metres(tile_mm) + " tiles at " +
                  std::to_string(cells) + " cells";
  if (k > 1) s += ", doubled " + std::to_string(k - 1) + (k == 2 ? " time" : " times");
  s += "), and the tile source has none: a tile set holds the far levels it was built for — a "
       "terrain `tiles` block's `ring_spacing_mm`, `far_ratio` and `far_levels`, 2000, 4 and 6 by "
       "default — so build it for this world's outermost ring (`ring_spacing_mm` " +
       std::to_string(outer_mm) + ", `far_ratio` " + std::to_string(t.far_ratio) +
       ", `far_levels` " + std::to_string(t.far_levels) + ") or draw fewer far levels";
  return s;
}

// **A tile that could not be made**, said by what failed: the source's heights for it (asked again
// for its first point, which costs one point) or, with them, its cluster LOD.
std::string tile_refusal(const scene_gen::TileSource& source, const TerrainTileMeshSpec& spec,
                         i64 filter_mm, f64 time_s, const std::string& level) {
  f32 h = 0.0f;
  const i32 i0 = spec.x * static_cast<i32>(spec.cells) - 1;
  const i32 j0 = spec.z * static_cast<i32>(spec.cells) - 1;
  const bool heights =
      source.filtered(time_s, spec.spacing_mm, filter_mm, i0, j0, 1, 1, std::span<f32>(&h, 1));
  std::string s = "world tiles: " + level + "'s tile (" + std::to_string(spec.x) + ", " +
                  std::to_string(spec.z) + ") ";
  Vector<f32> fans;
  if (heights && !terrain_fan_heights(spec, source, time_s, fans))
    return s + "has its heights, and none from the tile source at a finer ring's spacing along the "
               "edge it meets that ring at";
  if (heights) return s + "has its heights, and its cluster LOD could not be made";
  s += "has no heights from the tile source every " + metres(spec.spacing_mm);
  if (filter_mm != 0) s += ", filtered to " + metres(filter_mm);
  return s;
}

// The world's tile order: x, then z, signed (world.md, "Why this shape").
bool tile_before(const TerrainTile& a, const TerrainTile& b) noexcept {
  return a.x < b.x || (a.x == b.x && a.z < b.z);
}

u64 packed(i32 x, i32 z) noexcept {
  return (static_cast<u64>(static_cast<u32>(x)) << 32) | static_cast<u64>(static_cast<u32>(z));
}

TerrainTile tile_of(u64 key, u8 ring) noexcept {
  return TerrainTile{static_cast<i32>(static_cast<u32>(key >> 32)),
                     static_cast<i32>(static_cast<u32>(key & 0xFFFFFFFFu)), ring};
}

// Every tile's level, by its packed coordinates.
using LevelMap = HashMap<u64, u8>;

u8 level_at(const LevelMap& map, i32 x, i32 z) noexcept {
  const u8* level = map.find_value(packed(x, z));
  return level != nullptr ? *level : u8{0};
}

// The coarser of two levels, where 0 is "no tile": the smaller non-zero one.
u8 coarsest(u8 a, u8 b) noexcept {
  if (a == 0) return b;
  if (b == 0) return a;
  return std::min(a, b);
}

// **What decides a tile's edge and its corners** (ADR-0050 decision 3; ADR-0092), read by its key
// and its mesh alike, so that a key says what its mesh is.
//
// Whether the coarser of two levels' tiles carries the seam between them. Every entry of `fans_to`
// is 0 while the finer one does.
bool coarse_carries(const TerrainTileMeshSpec& spec, u8 coarse, u8 fine) noexcept {
  return coarse != 0 && spec.fans_to[coarse] >= fine;
}

// The level beside edge `e` that changes the tile's mesh, 0 for none: a coarser one whose lattice
// the edge drops onto, or a finer one whose vertices it meets with fans.
u8 edge_decides(const TerrainTileMeshSpec& spec, u32 e) noexcept {
  const u8 n = spec.neighbours.edge[e];
  if (n == 0 || n == spec.level) return 0;
  if (n < spec.level) return coarse_carries(spec, n, spec.level) ? u8{0} : n;
  return coarse_carries(spec, spec.level, n) ? n : u8{0};
}

// The level that draws corner `k` where it is not the tile's own, else 0: the coarsest of the four
// tiles round it, or the finest where the coarser side carries and all four are rings'
// (`fans_to` has an entry for each; `corner` is then the finest of the other three).
u8 corner_decides(const TerrainTileMeshSpec& spec, u32 k) noexcept {
  const u8 n = spec.neighbours.corner[k];
  const bool rings = n != 0 && spec.fans_to[n] != 0 && spec.fans_to[spec.level] != 0;
  const u8 draws = rings ? std::max(n, spec.level) : coarsest(n, spec.level);
  return draws != spec.level ? draws : u8{0};
}

}  // namespace

u32 terrain_tile_cells(const TerrainTilesDesc& desc, u32 ring) noexcept {
  if (ring < k_max_tile_rings && desc.cells[ring] != 0) return desc.cells[ring];
  return std::max<u32>(8u, 64u >> std::min<u32>(ring, 3u));
}

u32 terrain_far_levels_default() noexcept { return static_cast<u32>(far_levels_tunable.get()); }

TerrainTilesDesc terrain_tiles_desc(const WorldDesc& world, i32 far_levels) noexcept {
  TerrainTilesDesc t;
  t.far_levels = far_levels < 0 ? terrain_far_levels_default()
                                : std::min<u32>(static_cast<u32>(far_levels), k_max_far_levels);
  t.far_whole_tiles = far_whole_tunable.get() ? 1u : 0u;
  t.seam_coarse_side = seam_coarse_tunable.get() ? 1u : 0u;
  if (!world.enabled) return t;
  t.tile_size = world.tile_size;
  t.hysteresis = world.hysteresis;
  if (world.ring_count > 0) {
    t.ring_count = std::min<u32>(world.ring_count, k_max_tile_rings);
    for (u32 r = 0; r < k_max_tile_rings; ++r) {
      t.radius[r] = r < t.ring_count ? world.radius[r] : 0.0f;
      t.cells[r] = r < t.ring_count ? world.ground_cells[r] : 0u;
    }
  }
  return t;
}

bool validate_terrain_tiles(const TerrainTilesDesc& desc, std::string* error) {
  const auto fail = [&](std::string sentence) {
    if (error != nullptr) *error = "world tiles: " + std::move(sentence);
    return false;
  };
  const f64 tile_mm_f = static_cast<f64>(desc.tile_size) * 1000.0;
  const i64 tile_mm = std::llround(tile_mm_f);
  if (!(desc.tile_size > 0.0f) || std::abs(tile_mm_f - static_cast<f64>(tile_mm)) > 1.0e-3)
    return fail("the tile's edge must be a positive whole number of millimetres");
  if (desc.ring_count < 1 || desc.ring_count > k_max_tile_rings)
    return fail("between 1 and " + std::to_string(k_max_tile_rings) + " rings");
  if (!(desc.hysteresis >= 0.0f)) return fail("the hysteresis must not be negative");
  for (u32 r = 0; r < desc.ring_count; ++r) {
    const std::string where = "ring " + std::to_string(r);
    if (!(desc.radius[r] > 0.0f) || (r > 0 && !(desc.radius[r] > desc.radius[r - 1])))
      return fail(where + ": every radius must be positive and larger than the one inside it");
    const u32 cells = terrain_tile_cells(desc, r);
    if (cells < 1 || tile_mm % static_cast<i64>(cells) != 0)
      return fail(where + ": " + std::to_string(cells) +
                  " cells a side do not cut the tile into whole millimetres");
    if (r > 0) {
      const u32 inner = terrain_tile_cells(desc, r - 1);
      if (cells > inner || inner % cells != 0) {
        return fail(where + ": its " + std::to_string(cells) + " cells a side must divide the " +
                    std::to_string(inner) +
                    " of the ring inside it, so a coarser tile's lattice is part of a finer one's");
      }
    }
  }
  if (desc.far_levels > k_max_far_levels)
    return fail("at most " + std::to_string(k_max_far_levels) + " far levels");
  if (desc.far_levels > 0) {
    // The first far level's lattice must hold the world tiles' edges (its holes are world tiles)
    // and the outermost ring's lattice must hold its (the ring's edges collapse onto it); a far
    // tile must be whole world tiles, and few enough of them that its hole is a 64-bit mask.
    const i64 outer = tile_mm / static_cast<i64>(terrain_tile_cells(desc, desc.ring_count - 1));
    if (desc.far_ratio < 1 || desc.far_ratio > terrain_tile_cells(desc, desc.ring_count - 1))
      return fail(
          "the first far level's ratio must be positive and its spacing divide a world tile");
    const i64 first = outer * static_cast<i64>(desc.far_ratio);
    const i64 far_tile = first * static_cast<i64>(desc.far_cells);
    if (desc.far_cells < 1 || tile_mm % first != 0 || far_tile % tile_mm != 0 ||
        (far_tile / tile_mm) * (far_tile / tile_mm) > 64) {
      return fail("a far tile of " + std::to_string(desc.far_cells) + " cells " +
                  std::to_string(first) +
                  " mm apart must be at most eight world tiles a side, cut on a lattice the world "
                  "tile's edges are on");
    }
  }
  return true;
}

TerrainFarLevel terrain_far_level(const TerrainTilesDesc& desc, u32 k) noexcept {
  TerrainFarLevel f;
  if (k == 0 || k > desc.far_levels || desc.ring_count == 0) return f;
  const i64 tile = std::llround(static_cast<f64>(desc.tile_size) * 1000.0);
  const i64 outer = tile / static_cast<i64>(terrain_tile_cells(desc, desc.ring_count - 1));
  const i64 first = outer * static_cast<i64>(desc.far_ratio);
  const i64 first_tile = first * static_cast<i64>(desc.far_cells);
  const i64 first_snap = 2 * first_tile;
  // The first level's half-side: every tile the rings can hold — the outermost radius past its
  // hysteresis, a tile's half-diagonal, and a tile beyond for the neighbours its border is drawn
  // against — seen from a centre as far from the camera as a margin (a quarter of the half-side)
  // and half a snap; and at least six of the next level's tiles, which keeps every level's square
  // inside the next one's wherever the camera is (a centre is at most a margin and half a snap from
  // the camera, so two centres are at most 3/4 of the finer half-side and 1.5 coarser tiles apart).
  const f64 reach = (static_cast<f64>(desc.radius[desc.ring_count - 1]) *
                         (1.0 + static_cast<f64>(desc.hysteresis)) +
                     0.75 + 1.0) *
                    static_cast<f64>(tile);
  const f64 need = (reach + static_cast<f64>(first_snap) / 2.0) / 0.75;
  i64 first_half = static_cast<i64>(std::ceil(need / static_cast<f64>(first_snap))) * first_snap;
  first_half = std::max(first_half, 6 * first_snap);
  f.spacing = first << (k - 1);
  f.tile = first_tile << (k - 1);
  f.snap = first_snap << (k - 1);
  f.half = first_half << (k - 1);
  f.margin = f.half / 4;
  return f;
}

u32 terrain_far_block(const TerrainTilesDesc& desc) noexcept {
  const i64 tile = std::llround(static_cast<f64>(desc.tile_size) * 1000.0);
  return tile > 0 ? static_cast<u32>(terrain_far_level(desc, 1).tile / tile) : 0u;
}

bool terrain_whole_far_tiles(const TerrainTilesDesc& desc) noexcept {
  if (desc.far_whole_tiles == 0 || desc.far_levels == 0 || desc.ring_count == 0) return false;
  const u32 side = terrain_far_block(desc);
  if (side < 2) return false;  // a far tile of one world tile is whole or absent already
  // The outermost ring at least a block's diagonal thick; and no inner tile ever held back: the
  // tile a block waits for has its centre past the outermost radius, the block's others have theirs
  // at most the diagonal between its corner tiles' centres nearer, and the inner ring keeps a tile
  // out to its radius past the hysteresis.
  const u32 outer = desc.ring_count - 1;
  const f64 radius = static_cast<f64>(desc.radius[outer]);
  const f64 inner = outer > 0 ? static_cast<f64>(desc.radius[outer - 1]) : 0.0;
  const f64 diagonal = std::sqrt(2.0);
  return radius - inner >= diagonal * static_cast<f64>(side) &&
         radius - inner * (1.0 + static_cast<f64>(desc.hysteresis)) >=
             diagonal * static_cast<f64>(side - 1);
}

f64 terrain_far_reach_m(const TerrainTilesDesc& desc) noexcept {
  if (desc.far_levels == 0 || desc.ring_count == 0)
    return static_cast<f64>(desc.radius[desc.ring_count == 0 ? 0 : desc.ring_count - 1]) *
           static_cast<f64>(desc.tile_size);
  const TerrainFarLevel f = terrain_far_level(desc, desc.far_levels);
  return static_cast<f64>(f.half - f.margin - f.snap / 2) / 1000.0;
}

f64 terrain_extent_m(const TerrainTilesDesc& desc) noexcept {
  if (desc.ring_count == 0) return 0.0;
  // `terrain_far_level`'s own reach of the rings: the outermost radius past its hysteresis, a
  // tile's half-diagonal rounded up, and a tile more for one the budget has not let go yet.
  const f64 rings = (static_cast<f64>(desc.radius[desc.ring_count - 1]) *
                         (1.0 + static_cast<f64>(desc.hysteresis)) +
                     0.75 + 1.0) *
                    static_cast<f64>(desc.tile_size);
  if (desc.far_levels == 0) return rings;
  // The last square's corner, its centre a margin and half a snap from the camera on both axes.
  const TerrainFarLevel f = terrain_far_level(desc, desc.far_levels);
  const f64 side = static_cast<f64>(f.half + f.margin + f.snap / 2) / 1000.0;
  return std::max(rings, std::sqrt(2.0) * side);
}

f32 swept_ground_m(const TerrainLevelSet* levels, bool streamed_tail,
                   const WorldDesc& world) noexcept {
  if (!shadow_sweep_ground_tunable()) return 0.0f;
  f64 reach = levels != nullptr ? levels->extent_m() : 0.0;
  if (streamed_tail) reach = std::max(reach, terrain_extent_m(terrain_tiles_desc(world)));
  return static_cast<f32>(reach);
}

f64 terrain_far_start_m(const TerrainTilesDesc& desc, u32 k) noexcept {
  if (k == 0 || k > desc.far_levels || desc.ring_count == 0) return 0.0;
  if (k == 1) {
    // Inward hysteresis and a tile's half-diagonal rounded upwards, on the circular rings' edge;
    // and with whole far tiles the block's diagonal, how far inside that edge one may begin.
    const f64 block = terrain_whole_far_tiles(desc)
                          ? std::sqrt(2.0) * static_cast<f64>(terrain_far_block(desc))
                          : 0.0;
    return std::max(0.0, (static_cast<f64>(desc.radius[desc.ring_count - 1]) *
                              (1.0 - static_cast<f64>(desc.hysteresis)) -
                          0.75 - block) *
                             static_cast<f64>(desc.tile_size));
  }
  const TerrainFarLevel inner = terrain_far_level(desc, k - 1);
  return static_cast<f64>(inner.half - inner.margin - inner.snap / 2) / 1000.0;
}

bool derive_terrain_far(TerrainTilesDesc& desc, std::span<const TerrainFarError> measured,
                        f64 error_px, f64 proj_scale, u32 ratio_override, std::string* error) {
  const auto fail = [&](const std::string& sentence) {
    if (error != nullptr) *error = "world tiles: " + sentence;
    return false;
  };
  if (!std::isfinite(error_px) || error_px < 0.0)
    return fail("terrain_far_error_px must be finite and nonnegative");
  if (!validate_terrain_tiles(desc, error)) return false;
  if (ratio_override != 0) {
    TerrainTilesDesc explicit_desc = desc;
    explicit_desc.far_ratio = ratio_override;
    if (!validate_terrain_tiles(explicit_desc, error)) return false;
    desc = explicit_desc;
    return true;
  }
  if (error_px == 0.0 || desc.far_levels == 0) return true;
  if (!std::isfinite(proj_scale) || !(proj_scale > 0.0))
    return fail("the far error rule needs a positive finite view projection scale");
  for (const TerrainFarError& e : measured)
    if (e.spacing_mm <= 0 || !std::isfinite(e.bound_m) || e.bound_m < 0.0)
      return fail("the far error table needs positive spacings and finite nonnegative bounds");
  const f64 reach = terrain_far_reach_m(desc);
  bool exceeded = false;
  u32 needed = 0;
  TerrainTilesDesc best;
  bool found = false;
  const u32 most = terrain_tile_cells(desc, desc.ring_count - 1);
  for (u32 ratio = 1; ratio != 0 && ratio <= most; ratio *= 2) {
    TerrainTilesDesc candidate = desc;
    candidate.far_ratio = ratio;
    candidate.far_levels = 1;
    while (terrain_far_reach_m(candidate) < reach && candidate.far_levels <= k_max_far_levels)
      ++candidate.far_levels;
    TerrainTilesDesc geometry = candidate;
    geometry.far_levels = std::min(candidate.far_levels, k_max_far_levels);
    if (!validate_terrain_tiles(geometry)) continue;
    bool fits = true;
    for (u32 k = 1; k <= candidate.far_levels && fits; ++k) {
      const i64 spacing = terrain_far_level(candidate, k).spacing;
      bool held = false;
      for (const TerrainFarError& e : measured) {
        if (e.spacing_mm != spacing) continue;
        held = true;
        fits = fits && e.bound_m * proj_scale <= error_px * terrain_far_start_m(candidate, k);
      }
      fits = fits && held;
    }
    if (fits) {
      if (candidate.far_levels > k_max_far_levels ||
          1 + candidate.ring_count + candidate.far_levels > k_max_terrain_levels) {
        exceeded = true;
        needed = std::max(needed, candidate.far_levels);
      } else {
        best = candidate;
        found = true;
      }
    }
    if (ratio > most / 2) break;
  }
  if (!found) {
    if (exceeded)
      return fail("derived far ground needs " + std::to_string(needed) +
                  " far levels; at most eight fit the sixteen-level layout reserved for the grid, "
                  "seven rings and eight far levels (k_max_terrain_levels); other legal spacings "
                  "do not meet the measured error or are missing from the table");
    return fail(
        "no legal far spacing meets terrain_far_error_px with the supplied measured "
        "bounds; refine the outermost ring, supply measured reconstruction errors, relax "
        "the error, or explicitly override far_ratio");
  }
  desc = best;
  return true;
}

bool terrain_far_settings(TerrainTilesDesc& desc, const RenderSettings& settings, u32 height,
                          f32 fov_y, std::string* error) {
  if (!validate_terrain_tiles(desc, error)) return false;
  const f64 px = settings.terrain_far_error_px != 0.0f
                     ? static_cast<f64>(settings.terrain_far_error_px)
                     : far_error_px.get();
  const f64 per_m = settings.terrain_far_error_per_m != 0.0f
                        ? static_cast<f64>(settings.terrain_far_error_per_m)
                        : far_error_per_m.get();
  const u32 ratio = settings.terrain_far_ratio != 0 ? settings.terrain_far_ratio
                                                    : static_cast<u32>(far_ratio_tunable.get());
  TerrainFarError measured[16];
  usize count = 0;
  if (px > 0.0 && ratio == 0 && desc.far_levels > 0) {
    if (!(per_m > 0.0) || !std::isfinite(per_m)) {
      if (error != nullptr)
        *error =
            "world tiles: terrain_far_error_px needs a positive measured per-scene "
            "terrain_far_error_per_m; the tile source stores no height-range mip";
      return false;
    }
    const i64 outer = std::llround(static_cast<f64>(desc.tile_size) * 1000.0) /
                      static_cast<i64>(terrain_tile_cells(desc, desc.ring_count - 1));
    for (u32 k = 0; k < 16; ++k) {
      const i64 spacing = outer * (i64{1} << k);
      measured[count++] = {spacing, per_m * static_cast<f64>(spacing) / 1000.0};
    }
  }
  const f64 projection = static_cast<f64>(height) / (2.0 * std::tan(static_cast<f64>(fov_y) / 2.0));
  return derive_terrain_far(desc, std::span<const TerrainFarError>(measured, count), px, projection,
                            ratio, error);
}

bool terrain_uv_frame(const TerrainDesc& desc, TerrainUvFrame& out, std::string* error) {
  out = TerrainUvFrame{};
  const f64 extent_mm = static_cast<f64>(desc.extent) * 1000.0;
  // The GPU takes the corner as an i32 and the side as a u32 (`ResolveParams::terrain_uv_*`).
  constexpr f64 k_most_mm = 2147483647.0;
  const i64 extent = extent_mm > 0.0 && extent_mm <= k_most_mm ? std::llround(extent_mm) : 0;
  if (extent <= 0 || std::abs(extent_mm - static_cast<f64>(extent)) > 1.0e-3) {
    if (error != nullptr) {
      *error =
          "terrain: the scene grid's half-side must be whole millimetres and at most 2,147 km: "
          "its UV frame, which the ground's maps are baked over, is in millimetres";
    }
    return false;
  }
  out.x0_mm = -extent;
  out.z0_mm = -extent;
  out.size_mm = 2 * extent;
  return true;
}

void terrain_tiles_round(const TerrainTilesDesc& desc, WorldPos camera, Vector<TerrainTile>& out) {
  out.clear();
  if (desc.ring_count == 0) return;
  const f64 t = static_cast<f64>(desc.tile_size);
  const f64 reach = static_cast<f64>(desc.radius[desc.ring_count - 1]) * t;
  const i64 x0 = static_cast<i64>(std::floor((camera.x - reach) / t)) - 1;
  const i64 x1 = static_cast<i64>(std::floor((camera.x + reach) / t)) + 1;
  const i64 z0 = static_cast<i64>(std::floor((camera.z - reach) / t)) - 1;
  const i64 z1 = static_cast<i64>(std::floor((camera.z + reach) / t)) + 1;
  for (i64 i = x0; i <= x1; ++i) {
    for (i64 j = z0; j <= z1; ++j) {
      // The centre from the camera: the tile's corner is whole tiles, exact in f64 to 1e15 m.
      const f64 dx = (static_cast<f64>(i) + 0.5) * t - camera.x;
      const f64 dz = (static_cast<f64>(j) + 0.5) * t - camera.z;
      const f64 d = std::sqrt(dx * dx + dz * dz);
      for (u32 r = 0; r < desc.ring_count; ++r) {
        if (d < static_cast<f64>(desc.radius[r]) * t) {
          out.push_back(TerrainTile{static_cast<i32>(i), static_cast<i32>(j), static_cast<u8>(r)});
          break;
        }
      }
    }
  }
}

// ---- a tile's mesh ------------------------------------------------------------------------------

namespace {
// The terrain's holes for a tile's spec: null where it has none.
const scene_gen::TerrainHoles* holes_of(const TerrainDesc* desc) noexcept {
  return desc != nullptr && !desc->holes.empty() ? &desc->holes : nullptr;
}

// The tiles world ring `ring` can hold, counted with the camera anywhere in its tile: those whose
// centre is within its radius past its hysteresis and a tile's half-diagonal. What a level reserves
// slots for, and over the rings the most tiles the world holds at once.
u64 ring_reach_tiles(const TerrainTilesDesc& tiles, u32 ring) noexcept {
  const f64 reach =
      static_cast<f64>(tiles.radius[ring]) * (1.0 + static_cast<f64>(tiles.hysteresis)) + 0.7072;
  const i32 span = static_cast<i32>(std::ceil(reach)) + 1;
  u64 count = 0;
  for (i32 i = -span; i <= span; ++i) {
    for (i32 j = -span; j <= span; ++j)
      count += std::hypot(static_cast<f64>(i), static_cast<f64>(j)) <= reach ? 1u : 0u;
  }
  return count;
}
}  // namespace

u64 terrain_tile_key(const TerrainTileMeshSpec& spec) noexcept {
  u64 h = hash_combine(packed(spec.x, spec.z), static_cast<u64>(spec.level));
  h = hash_combine(h, static_cast<u64>(spec.cells));
  h = hash_combine(h, static_cast<u64>(spec.spacing_mm));
  // Only what changes the mesh: a neighbour coarser than the tile (its edge is collapsed onto that
  // neighbour's lattice and drawn from its level), and a corner a coarser tile draws; with the
  // coarser side carrying (ADR-0092), a finer ring's edge and corner in a coarser ring's place.
  for (u32 e = 0; e < 4; ++e)
    h = hash_combine(h, static_cast<u64>(edge_decides(spec, e)));
  for (u32 c = 0; c < 4; ++c)
    h = hash_combine(h, static_cast<u64>(corner_decides(spec, c)));
  // A far tile's hole: the world tiles the rings draw inside it.
  if (spec.hole_mask != 0) h = hash_combine(h, spec.hole_mask);
  // The terrain's holes: the tile's hole cells, only where it has some (W87).
  if (spec.ground_holes != nullptr) {
    const u64 holes = spec.ground_holes->window_hash(
        spec.spacing_mm, static_cast<i64>(spec.x) * spec.cells,
        static_cast<i64>(spec.z) * spec.cells, spec.cells, spec.cells);
    if (holes != 0) h = hash_combine(hash_combine(h, 0x484F4C4553ull), holes);
  }
  return h;
}

TerrainTileFan terrain_tile_fan(const TerrainTileMeshSpec& spec, u32 edge) noexcept {
  TerrainTileFan fan;
  const u8 n = edge_decides(spec, edge);
  if (n <= spec.level) return fan;
  // By the spacings where the spec gives them, else by the cells of two tiles of one size, as the
  // collapse's ratio is (`build_terrain_tile_mesh`).
  const i64 ns = spec.level_spacing_mm[n];
  const u32 nc = spec.level_cells[n];
  if (ns > 0 && spec.spacing_mm % ns == 0) {
    fan.pieces = static_cast<u32>(spec.spacing_mm / ns);
  } else if (ns <= 0 && nc != 0 && nc % spec.cells == 0) {
    fan.pieces = nc / spec.cells;
  }
  fan.level = fan.pieces != 0 ? n : u8{0};
  return fan;
}

// One fanned edge's lattice points at the finer level's spacing, both corners in. Edges 0 and 1 run
// along z, 2 and 3 along x.
static gfx::TerrainField fan_window(const TerrainTileMeshSpec& spec, u32 edge,
                                    u32 pieces) noexcept {
  const i32 across = static_cast<i32>(spec.cells * pieces);
  gfx::TerrainField w{};
  w.i0 = (spec.x + (edge == 1 ? 1 : 0)) * across;
  w.j0 = (spec.z + (edge == 3 ? 1 : 0)) * across;
  w.nx = edge < 2 ? 1u : static_cast<u32>(across) + 1u;
  w.nz = edge < 2 ? static_cast<u32>(across) + 1u : 1u;
  return w;
}

bool terrain_fan_heights(const TerrainTileMeshSpec& spec, const scene_gen::TileSource& source,
                         f64 time_s, Vector<f32>& out) {
  out.clear();
  for (u32 e = 0; e < 4; ++e) {
    const TerrainTileFan fan = terrain_tile_fan(spec, e);
    if (fan.level == 0) continue;
    const gfx::TerrainField w = fan_window(spec, e, fan.pieces);
    const u32 at = out.size();
    const u32 count = w.nx * w.nz;
    out.resize(at + count);
    // A ring's lattice, so the ground at the point itself (filter 0): where the two lattices share
    // a point it has the height the tile's own has.
    if (!source.filtered(time_s, spec.spacing_mm / static_cast<i64>(fan.pieces), 0, w.i0, w.j0,
                         w.nx, w.nz, std::span<f32>(out.data() + at, count)))
      return false;
  }
  return true;
}

void build_terrain_tile_mesh(const TerrainTileMeshSpec& spec, std::span<const f32> heights,
                             TerrainTileMesh& out, std::span<const f32> fan_heights) {
  const u32 c = spec.cells;
  const u32 n = c + 1;  // vertices a side
  const u32 a = c + 3;  // heights a side, with a point of apron
  const i64 s = spec.spacing_mm;
  const i32 i0 = spec.x * static_cast<i32>(c);
  const i32 j0 = spec.z * static_cast<i32>(c);
  const auto h = [&](i32 i, i32 j) {  // tile-local lattice indices, -1..c+1
    return heights[static_cast<usize>(j + 1) * a + static_cast<usize>(i + 1)];
  };
  // Along each edge: the level a coarser neighbour is drawn at and how many of this tile's cells
  // one of its cells is (1: not collapsed). Edges -x, +x, -z, +z. A finer neighbour's edge that
  // this tile meets with fans (ADR-0092) is drawn from that level and not collapsed.
  u8 edge_level[4] = {};
  u32 ratio[4] = {1, 1, 1, 1};
  TerrainTileFan fan[4];
  bool fanned = false;
  for (u32 e = 0; e < 4; ++e) {
    const u8 nl = edge_decides(spec, e);
    if (nl == 0) continue;
    if (nl > spec.level) {
      fan[e] = terrain_tile_fan(spec, e);
      edge_level[e] = fan[e].level;
      fanned = fanned || fan[e].pieces > 1;
      continue;
    }
    // How many of this tile's cells one of the coarser lattice's is: by the spacings where the
    // spec gives them (a far level's tiles are larger than the world's), else by the cells of two
    // tiles of one size.
    const i64 ns = spec.level_spacing_mm[nl];
    u32 r = 0;
    if (ns > 0) {
      if (ns % s != 0) continue;
      r = static_cast<u32>(ns / s);
    } else {
      const u32 nc = spec.level_cells[nl];
      if (nc == 0 || c % nc != 0) continue;
      r = c / nc;
    }
    if (r <= 1 || c % r != 0) continue;
    edge_level[e] = nl;
    ratio[e] = r;
  }
  // A far tile's hole: the cells under the world tiles the rings draw.
  // And the terrain's holes (W87; terrain.md, "Holes"): a cell wholly inside one, by the tile's own
  // lattice, so a far tile whose cells are larger than a hole closes it. Asked only of a tile whose
  // square a hole reaches, and outside the tile's cells (the lock's look past the border) never.
  const bool ground_holes =
      spec.ground_holes != nullptr &&
      spec.ground_holes->touches_mm(
          static_cast<f64>(i0) * static_cast<f64>(s), static_cast<f64>(j0) * static_cast<f64>(s),
          static_cast<f64>(i0 + static_cast<i32>(c)) * static_cast<f64>(s),
          static_cast<f64>(j0 + static_cast<i32>(c)) * static_cast<f64>(s));
  const auto hole = [&](u32 i, u32 j) {
    if (ground_holes && i < c && j < c &&
        spec.ground_holes->cell(s, static_cast<i64>(i0) + i, static_cast<i64>(j0) + j))
      return true;
    if (spec.hole_mask == 0 || spec.hole_cells == 0) return false;
    const u32 bit = (j / spec.hole_cells) * spec.hole_side + i / spec.hole_cells;
    return ((spec.hole_mask >> bit) & 1u) != 0;
  };
  u8 corner_level[4] = {};
  for (u32 k = 0; k < 4; ++k)
    corner_level[k] = corner_decides(spec, k);
  // Which grid vertex each one is drawn as: itself, or — on an edge along a coarser tile, between
  // two of its lattice points — the nearer of them (the lower on a tie).
  const auto rep = [&](u32 i, u32 j) -> u32 {
    const auto collapse = [](u32 k, u32 r) {
      const u32 k0 = k / r * r;
      return k - k0 <= r / 2 ? k0 : k0 + r;
    };
    if (j == 0 && ratio[2] > 1) i = collapse(i, ratio[2]);
    if (j == c && ratio[3] > 1) i = collapse(i, ratio[3]);
    if (i == 0 && ratio[0] > 1) j = collapse(j, ratio[0]);
    if (i == c && ratio[1] > 1) j = collapse(j, ratio[1]);
    return j * n + i;
  };
  // The triangles, two counter-clockwise a cell with the scene grid's diagonal (`build_terrain_
  // mesh`: a, c, b and b, c, d), every corner drawn as its representative; the ones that leaves
  // with two corners at one vertex are dropped.
  Vector<u32> tri;
  tri.reserve(static_cast<usize>(c) * c * 6);
  for (u32 j = 0; j < c; ++j) {
    for (u32 i = 0; i < c; ++i) {
      if (hole(i, j)) continue;
      const u32 va = rep(i, j);
      const u32 vb = rep(i + 1, j);
      const u32 vc = rep(i, j + 1);
      const u32 vd = rep(i + 1, j + 1);
      // **The corner cell of two collapsed edges** (2026-10-03, found by the far levels' tiling
      // test): b and c are pulled to the lattice points either side of the corner, so a, c, b lie
      // on one line — a triangle of no area — and a is on b d c's long edge, a T-junction. The
      // cell's other diagonal splits it into two triangles that meet the collapsed edges' fans.
      const i64 ax = va % n, az = va / n;
      const i64 cross = (static_cast<i64>(vc % n) - ax) * (static_cast<i64>(vb / n) - az) -
                        (static_cast<i64>(vc / n) - az) * (static_cast<i64>(vb % n) - ax);
      if (va != vb && va != vc && vb != vc && vd != va && cross == 0) {
        if (vc != vd) {
          tri.push_back(va);
          tri.push_back(vc);
          tri.push_back(vd);
        }
        if (vd != vb) {
          tri.push_back(va);
          tri.push_back(vd);
          tri.push_back(vb);
        }
        continue;
      }
      if (va != vc && vc != vb && va != vb) {
        tri.push_back(va);
        tri.push_back(vc);
        tri.push_back(vb);
      }
      if (vb != vc && vc != vd && vb != vd) {
        tri.push_back(vb);
        tri.push_back(vc);
        tri.push_back(vd);
      }
    }
  }
  // **The fans** (ADR-0092): every triangle side lying on a fanned edge is split at the finer
  // tile's vertices along it. A fan's vertices are numbered after the grid's, an edge's from
  // `fan_first`: point k of it stands k finer cells along, and its height is
  // `fan_heights[fan_at + k]`. The points the two lattices share stay the grid's vertices.
  u32 fan_first[4] = {};
  u32 fan_at[4] = {};
  u32 fan_points = 0;
  for (u32 e = 0; e < 4; ++e) {
    fan_at[e] = fan_points;
    fan_first[e] = n * n + fan_points;
    if (fan[e].pieces != 0) fan_points += c * fan[e].pieces + 1;
  }
  ENGINE_ASSERT(!fanned || fan_heights.size() == fan_points,
                "a tile with a fanned edge needs that edge's heights");
  if (fanned) {
    // The corner cell of two fanned edges at (-x, -z) or (+x, +z), where the diagonal leaves both
    // edges to one triangle: the other diagonal gives each its own, and no fan starts from a point
    // a finer cell away from the edge it covers. Such a cell's corners are all its own, since no
    // collapsed edge moves one of them, so where it is no hole it is the first or the last cell
    // above: two triangles, a c b and b c d, turned here into a c d and a d b. A tile of one cell
    // is both, and is turned once.
    const auto turn = [&](u32 at) {
      const u32 vb = tri[at + 2];
      const u32 vd = tri[at + 5];
      tri[at + 2] = vd;
      tri[at + 3] = tri[at];
      tri[at + 4] = vd;
      tri[at + 5] = vb;
    };
    const bool low = fan[0].pieces > 1 && fan[2].pieces > 1 && !hole(0, 0);
    const bool high = fan[1].pieces > 1 && fan[3].pieces > 1 && !hole(c - 1, c - 1);
    if (low) turn(0);
    if (high && !(low && c == 1)) turn(tri.size() - 6);
    const auto on_edge = [&](u32 v, u32 e) {
      const u32 at = e < 2 ? v % n : v / n;
      return at == (e == 1 || e == 3 ? c : 0u);
    };
    // The points of side p to q: both ends, and the fan's between them.
    const auto side = [&](u32 p, u32 q, Vector<u32>& points) {
      points.clear();
      points.push_back(p);
      for (u32 e = 0; e < 4; ++e) {
        const u32 r = fan[e].pieces;
        if (r <= 1 || !on_edge(p, e) || !on_edge(q, e)) continue;
        const u32 from = (e < 2 ? p / n : p % n) * r;
        const u32 to = (e < 2 ? q / n : q % n) * r;
        for (u32 k = 1; k < r; ++k)
          points.push_back(fan_first[e] + (to > from ? from + k : from - k));
        break;
      }
      points.push_back(q);
    };
    Vector<u32> split;
    split.reserve(tri.size() + 6 * static_cast<usize>(fan_points));
    const auto triangle = [&](u32 p, u32 q, u32 r) {
      split.push_back(p);
      split.push_back(q);
      split.push_back(r);
    };
    Vector<u32> first;
    Vector<u32> second;
    for (u32 t = 0; t < tri.size(); t += 3) {
      bool is_split[3] = {};
      for (u32 k = 0; k < 3; ++k) {
        side(tri[t + k], tri[t + (k + 1) % 3], first);
        is_split[k] = first.size() > 2;
      }
      if (!is_split[0] && !is_split[1] && !is_split[2]) {
        triangle(tri[t], tri[t + 1], tri[t + 2]);
        continue;
      }
      // From a split side, and of two (a tile of one cell) from the one the other follows: three
      // never are, since a cell's diagonal lies on no edge.
      u32 k0 = 0;
      while (!is_split[k0] || is_split[(k0 + 2) % 3])
        ++k0;
      const u32 v[3] = {tri[t + k0], tri[t + (k0 + 1) % 3], tri[t + (k0 + 2) % 3]};
      side(v[0], v[1], first);
      side(v[1], v[2], second);
      if (second.size() == 2) {
        for (u32 k = 0; k + 1 < first.size(); ++k)
          triangle(first[k], first[k + 1], v[2]);
        continue;
      }
      // Two sides from v[1]: the first's fan stands on v[2] but for its last piece, and the
      // second's on the point before v[1].
      const u32 last = first[first.size() - 2];
      for (u32 k = 0; k + 2 < first.size(); ++k)
        triangle(first[k], first[k + 1], v[2]);
      for (u32 k = 0; k + 1 < second.size(); ++k)
        triangle(second[k], second[k + 1], last);
    }
    tri = std::move(split);
  }
  // The vertices the triangles use, in grid order, and then the fans'.
  Vector<u32> slot(static_cast<usize>(n) * n + fan_points, ~0u);
  for (const u32 v : tri)
    slot[v] = 0;
  out.positions.clear();
  out.normals.clear();
  out.uvs.clear();
  out.locked.clear();
  out.indices.clear();
  out.lattice_i.clear();
  out.lattice_j.clear();
  out.drawn_from.clear();
  out.corner_x_mm = static_cast<i64>(i0) * s;
  out.corner_z_mm = static_cast<i64>(j0) * s;
  const f64 uv_scale = 1.0 / static_cast<f64>(spec.uv_size_mm);
  const f64 spacing_m = static_cast<f64>(s) / 1000.0;
  for (u32 j = 0; j < n; ++j) {
    for (u32 i = 0; i < n; ++i) {
      u32& v = slot[j * n + i];
      if (v == ~0u) continue;
      v = out.positions.size();
      const i32 li = i0 + static_cast<i32>(i);
      const i32 lj = j0 + static_cast<i32>(j);
      const i64 xm = static_cast<i64>(li) * s;
      const i64 zm = static_cast<i64>(lj) * s;
      const f32 y = h(static_cast<i32>(i), static_cast<i32>(j));
      // From the tile's corner (renderer.md, "The ground's tiles are placed at their corners"):
      // whole millimetres, rounded to float32 once at the size of the tile.
      out.positions.push_back(
          Vec3{static_cast<f32>(static_cast<f64>(xm - out.corner_x_mm) / 1000.0), y,
               static_cast<f32>(static_cast<f64>(zm - out.corner_z_mm) / 1000.0)});
      // The UVs from the corner too, at the grid's UV scale: the material adds the corner's place
      // in the grid's frame (`gfx::terrain_uv_offset`), so nothing here depends on where the tile
      // is, and a UV a tile wide is as fine as a half float is near zero.
      out.uvs.push_back(Vec2{static_cast<f32>(static_cast<f64>(xm - out.corner_x_mm) * uv_scale),
                             static_cast<f32>(static_cast<f64>(zm - out.corner_z_mm) * uv_scale)});
      // The border, and a far tile's hole's: every DAG level keeps the vertices a finer tile meets.
      bool border = i == 0 || j == 0 || i == c || j == c;
      for (u32 dj = 0; !border && dj < 2; ++dj) {
        for (u32 di = 0; !border && di < 2; ++di)
          border = hole(i + di - 1, j + dj - 1);
      }
      out.locked.push_back(border ? u8{1} : u8{0});
      out.lattice_i.push_back(li);
      out.lattice_j.push_back(lj);
      // Which level draws it: a corner the tile `corner_decides` says, an edge along a coarser tile
      // or a fanned one that tile, anything else this tile. A heightfield normal by central
      // differences over the apron, or the drawing level named in a downward one.
      u8 from = spec.level;
      const bool on_x0 = i == 0, on_x1 = i == c, on_z0 = j == 0, on_z1 = j == c;
      if ((on_x0 || on_x1) && (on_z0 || on_z1)) {
        const u8 k = corner_level[(on_x1 ? 1u : 0u) + (on_z1 ? 2u : 0u)];
        if (k != 0) from = k;
      } else if (on_x0 && edge_level[0] != 0) {
        from = edge_level[0];
      } else if (on_x1 && edge_level[1] != 0) {
        from = edge_level[1];
      } else if (on_z0 && edge_level[2] != 0) {
        from = edge_level[2];
      } else if (on_z1 && edge_level[3] != 0) {
        from = edge_level[3];
      }
      out.drawn_from.push_back(from);
      if (from != spec.level) {
        out.normals.push_back(gfx::terrain_level_normal(from));
      } else {
        const i32 ii = static_cast<i32>(i);
        const i32 jj = static_cast<i32>(j);
        const f64 dx = static_cast<f64>(h(ii + 1, jj) - h(ii - 1, jj)) / (2.0 * spacing_m);
        const f64 dz = static_cast<f64>(h(ii, jj + 1) - h(ii, jj - 1)) / (2.0 * spacing_m);
        const f64 len = std::sqrt(dx * dx + 1.0 + dz * dz);
        out.normals.push_back(Vec3{static_cast<f32>(-dx / len), static_cast<f32>(1.0 / len),
                                   static_cast<f32>(-dz / len)});
      }
    }
  }
  out.own_vertices = out.positions.size();
  // The fans' vertices: on the border, drawn from the finer level, at its lattice points.
  for (u32 e = 0; e < 4; ++e) {
    if (fan[e].pieces <= 1) continue;
    const gfx::TerrainField w = fan_window(spec, e, fan[e].pieces);
    const i64 fs = s / static_cast<i64>(fan[e].pieces);
    for (u32 k = 0; k < c * fan[e].pieces; ++k) {
      u32& v = slot[fan_first[e] + k];
      if (v == ~0u) continue;
      v = out.positions.size();
      const i32 li = w.i0 + (e < 2 ? 0 : static_cast<i32>(k));
      const i32 lj = w.j0 + (e < 2 ? static_cast<i32>(k) : 0);
      const f64 xm = static_cast<f64>(static_cast<i64>(li) * fs - out.corner_x_mm);
      const f64 zm = static_cast<f64>(static_cast<i64>(lj) * fs - out.corner_z_mm);
      out.positions.push_back(Vec3{static_cast<f32>(xm / 1000.0), fan_heights[fan_at[e] + k],
                                   static_cast<f32>(zm / 1000.0)});
      out.uvs.push_back(Vec2{static_cast<f32>(xm * uv_scale), static_cast<f32>(zm * uv_scale)});
      out.locked.push_back(u8{1});
      out.lattice_i.push_back(li);
      out.lattice_j.push_back(lj);
      out.drawn_from.push_back(fan[e].level);
      out.normals.push_back(gfx::terrain_level_normal(fan[e].level));
    }
  }
  out.indices.reserve(tri.size());
  for (const u32 v : tri)
    out.indices.push_back(slot[v]);
}

// ---- the set ------------------------------------------------------------------------------------

TerrainTileSet::TerrainTileSet() = default;
TerrainTileSet::~TerrainTileSet() = default;

Vec4 TerrainTileSet::grid_hole(const TerrainRingLayout&) const noexcept {
  // The whole world: every cluster of the grid is wholly inside and culled.
  constexpr f32 k_far = 1.0e9f;
  return Vec4{-k_far, -k_far, k_far, k_far};
}

TerrainRingLayout TerrainTileSet::layout() const noexcept { return layout_; }

void TerrainTileSet::window_centre(u32 level, WorldPos camera, i64& cx, i64& cz) const noexcept {
  if (is_far(level)) {
    // On the next coarser level's tile grid, nearest the camera, so the square's border is on that
    // level's lattice and the square it leaves out of it is whole tiles of it.
    const f64 snap = static_cast<f64>(far_snap_mm_[level]) / 1000.0;
    cx = static_cast<i64>(std::floor(camera.x / snap + 0.5)) * far_snap_mm_[level];
    cz = static_cast<i64>(std::floor(camera.z / snap + 0.5)) * far_snap_mm_[level];
    return;
  }
  const f64 t = static_cast<f64>(tile_mm_) / 1000.0;
  cx = static_cast<i64>(std::floor(camera.x / t)) * tile_mm_;
  cz = static_cast<i64>(std::floor(camera.z / t)) * tile_mm_;
}

u8 TerrainTileSet::far_level_at(const TerrainRingLayout& layout, i32 x, i32 z) const noexcept {
  const i64 x0 = static_cast<i64>(x) * tile_mm_;
  const i64 z0 = static_cast<i64>(z) * tile_mm_;
  for (u32 level = far_; level >= 1; --level) {
    const i64 half = layout.half[level];
    if (x0 >= layout.cx[level] - half && x0 + tile_mm_ <= layout.cx[level] + half &&
        z0 >= layout.cz[level] - half && z0 + tile_mm_ <= layout.cz[level] + half)
      return static_cast<u8>(level);
  }
  return 0;
}

bool TerrainTileSet::far_tile(u32 level, const TerrainRingLayout& layout,
                              const HashMap<u64, u8>& level_of, i32 x, i32 z, FarWant& out) const {
  const i64 t = far_tile_mm_[level];
  const i64 x0 = static_cast<i64>(x) * t;
  const i64 z0 = static_cast<i64>(z) * t;
  const i64 cx = layout.cx[level];
  const i64 cz = layout.cz[level];
  const i64 half = layout.half[level];
  if (x0 < cx - half || x0 + t > cx + half || z0 < cz - half || z0 + t > cz + half) return false;
  TerrainTileMeshSpec& spec = out.spec;
  spec = TerrainTileMeshSpec{};
  if (level < far_) {
    // Inside the next finer far level's square: that level's.
    const u32 f = level + 1;
    const i64 fh = layout.half[f];
    if (x0 >= layout.cx[f] - fh && x0 + t <= layout.cx[f] + fh && z0 >= layout.cz[f] - fh &&
        z0 + t <= layout.cz[f] + fh)
      return false;
  } else {
    // The finest: the world tiles the rings draw inside it are its hole.
    const u32 side = static_cast<u32>(t / tile_mm_);
    u64 mask = 0;
    for (u32 b = 0; b < side; ++b) {
      for (u32 a = 0; a < side; ++a) {
        const i32 wx = x * static_cast<i32>(side) + static_cast<i32>(a);
        const i32 wz = z * static_cast<i32>(side) + static_cast<i32>(b);
        if (level_of.find_value(packed(wx, wz)) != nullptr) mask |= u64{1} << (b * side + a);
      }
    }
    if (side * side == 64 ? mask == ~u64{0} : mask == (u64{1} << (side * side)) - 1) return false;
    spec.hole_mask = mask;
    spec.hole_side = side;
    spec.hole_cells = static_cast<u32>(tile_mm_ / lattice_[level].spacing_mm);
  }
  spec.x = x;
  spec.z = z;
  spec.level = static_cast<u8>(level);
  spec.cells = level_cells_[level];
  spec.spacing_mm = lattice_[level].spacing_mm;
  for (u32 l = 0; l < levels_; ++l) {
    spec.level_cells[l] = level_cells_[l];
    spec.level_spacing_mm[l] = l == 0 ? 0 : lattice_[l].spacing_mm;
  }
  spec.uv_size_mm = uv_size_mm_;
  spec.ground_holes = holes_of(desc_);
  // Its neighbours: this level inside its square, the next coarser far level past its border (none
  // past the coarsest's), and whatever is finer inside — which does not change its mesh.
  const u8 outside = static_cast<u8>(level - 1);
  const bool west = x0 == cx - half;
  const bool east = x0 + t == cx + half;
  const bool south = z0 == cz - half;
  const bool north = z0 + t == cz + half;
  const u8 own = static_cast<u8>(level);
  spec.neighbours.edge[0] = west ? outside : own;
  spec.neighbours.edge[1] = east ? outside : own;
  spec.neighbours.edge[2] = south ? outside : own;
  spec.neighbours.edge[3] = north ? outside : own;
  spec.neighbours.corner[0] = west || south ? outside : own;
  spec.neighbours.corner[1] = east || south ? outside : own;
  spec.neighbours.corner[2] = west || north ? outside : own;
  spec.neighbours.corner[3] = east || north ? outside : own;
  out.key = terrain_tile_key(spec);
  return true;
}

bool TerrainTileSet::chunk_spec(u32 level, u32 index, TerrainTileMeshSpec& out) const {
  if (level == 0 || level >= levels_ || index >= chunks_[level].size()) return false;
  const TerrainChunk& chunk = chunks_[level][index];
  if (is_far(level)) {
    FarWant w;
    if (!far_tile(level, layout_, level_of_, chunk.i, chunk.j, w)) return false;
    out = w.spec;
    return true;
  }
  out = spec_of(chunk.i, chunk.j, static_cast<u8>(level), level_of_, layout_);
  return true;
}

void TerrainTileSet::far_tiles(u32 level, const TerrainRingLayout& layout,
                               const HashMap<u64, u8>& level_of, Vector<FarWant>& out) const {
  out.clear();
  const i64 t = far_tile_mm_[level];
  const i64 half = layout.half[level];
  const i32 x0 = static_cast<i32>(floor_div(layout.cx[level] - half, t));
  const i32 x1 = static_cast<i32>(floor_div(layout.cx[level] + half, t));
  const i32 z0 = static_cast<i32>(floor_div(layout.cz[level] - half, t));
  const i32 z1 = static_cast<i32>(floor_div(layout.cz[level] + half, t));
  FarWant w;
  for (i32 x = x0; x < x1; ++x) {
    for (i32 z = z0; z < z1; ++z) {
      if (far_tile(level, layout, level_of, x, z, w)) out.push_back(w);
    }
  }
}

gfx::TerrainField TerrainTileSet::field_window(u32 level,
                                               const TerrainRingLayout& layout) const noexcept {
  gfx::TerrainField w{};
  if (level == 0 || level >= levels_) {
    w.nx = 1;
    w.nz = 1;
    return w;
  }
  const i64 s = lattice_[level].spacing_mm;
  const i64 half = layout.half[level];
  w.i0 = static_cast<i32>(floor_div(layout.cx[level] - half, s) - 1);
  w.j0 = static_cast<i32>(floor_div(layout.cz[level] - half, s) - 1);
  w.nx = static_cast<u32>(2 * half / s + 3);
  w.nz = w.nx;
  return w;
}

u64 TerrainTileSet::field_capacity(u32 level) const noexcept {
  if (level == 0) return 1;
  if (level >= levels_) return 0;
  const u64 side = static_cast<u64>(2 * half_mm_[level] / lattice_[level].spacing_mm + 3);
  return side * side;
}

bool TerrainTileSet::covers(u32 level, const TerrainRingLayout& layout, i32 x,
                            i32 z) const noexcept {
  // The tile's square, and a point of apron round it for its normals, inside the window's square.
  const i64 half = layout.half[level];
  const i64 x0 = static_cast<i64>(x) * tile_mm_;
  const i64 z0 = static_cast<i64>(z) * tile_mm_;
  return x0 >= layout.cx[level] - half && x0 + tile_mm_ <= layout.cx[level] + half &&
         z0 >= layout.cz[level] - half && z0 + tile_mm_ <= layout.cz[level] + half;
}

bool TerrainTileSet::inside_far(const TerrainRingLayout& layout, i32 x, i32 z) const noexcept {
  if (far_ == 0) return true;
  // With far levels, a ring's tile is drawn only a tile inside the finest far level's square, so
  // every tile round it is drawn — a ring's or that far level's — and its border has something
  // to meet. A world whose ring holds tiles past that (a budget behind a fast camera) has them
  // drawn by the far levels until the square comes to them.
  const i64 x0 = static_cast<i64>(x) * tile_mm_;
  const i64 z0 = static_cast<i64>(z) * tile_mm_;
  const i64 fh = layout.half[far_];
  return x0 - tile_mm_ >= layout.cx[far_] - fh && x0 + 2 * tile_mm_ <= layout.cx[far_] + fh &&
         z0 - tile_mm_ >= layout.cz[far_] - fh && z0 + 2 * tile_mm_ <= layout.cz[far_] + fh;
}

TerrainRingLayout TerrainTileSet::next_layout(WorldPos camera,
                                              const TerrainRingLayout& from) const noexcept {
  TerrainRingLayout out = from;
  if (!valid()) return out;
  out.generation = generation_;
  for (u32 level = 1; level < levels_; ++level) {
    i64 cx = 0;
    i64 cz = 0;
    window_centre(level, camera, cx, cz);
    if (is_far(level)) {
      // A far level's square follows the camera by the same margin rule, on its snap; nothing the
      // world holds moves it (its finest level's square holds every tile the rings can).
      if (std::max(std::abs(cx - from.cx[level]), std::abs(cz - from.cz[level])) >
              margin_mm_[level] ||
          from.half[level] != half_mm_[level]) {
        out.cx[level] = cx;
        out.cz[level] = cz;
      }
      out.half[level] = half_mm_[level];
      continue;
    }
    // The camera has gone more than the margin from the window's centre, or a tile the world holds
    // at this level is outside it: the window moves to the camera.
    bool move =
        std::max(std::abs(cx - from.cx[level]), std::abs(cz - from.cz[level])) > margin_mm_[level];
    // What the world holds outside it: the tiles the last rebuild withheld for its window, and the
    // changes since — not every tile held, which this asked every frame until 2026-10-03.
    if (!move && from == layout_ && window_withheld_[level] > 0) move = true;
    for (u32 k = 0; !move && k < changes_.size(); ++k) {
      const TerrainTile& t = changes_[k];
      move =
          t.ring != k_tile_gone && level_of_ring(t.ring) == level && !covers(level, from, t.x, t.z);
    }
    if (!move && !(from == layout_)) {
      // Asked of another layout than the one built last (a test's): every tile held.
      for (u32 k = 0; !move && k < held_.size(); ++k) {
        const TerrainTile t = tile_of(held_.key_at(k), held_.value_at(k));
        move = level_of_ring(t.ring) == level && !covers(level, from, t.x, t.z);
      }
    }
    if (move) {
      out.cx[level] = cx;
      out.cz[level] = cz;
    }
    out.half[level] = half_mm_[level];
  }
  return out;
}

bool TerrainTileSet::set_tiles(std::span<const TerrainTile> tiles) {
  // The whole set: what differs from the tiles held becomes changes (a tile named twice keeps its
  // first ring), and a tile held and not named is let go. Linear in the set; a world's ring hands
  // its changes instead (`change_tiles`), which cost what changed.
  incoming_.clear();
  incoming_.reserve(static_cast<u32>(tiles.size()));
  // Told by a flag, not by the list's size: a compaction inside `push_change` can leave the list
  // as long as it was though tiles changed.
  bool changed = false;
  for (const TerrainTile& t : tiles) {
    const u64 key = packed(t.x, t.z);
    if (incoming_.find_value(key) != nullptr) continue;
    incoming_.insert(key, t.ring);
    const u8* held = held_.find_value(key);
    if (held != nullptr && *held == t.ring) continue;
    held_.insert_or_assign(key, t.ring);
    push_change(t);
    changed = true;
  }
  for (u32 k = 0; k < held_.size();) {
    const u64 key = held_.key_at(k);
    if (incoming_.find_value(key) != nullptr) {
      ++k;
      continue;
    }
    push_change(tile_of(key, k_tile_gone));
    changed = true;
    held_.erase(key);  // the map compacts: the next key is at k
  }
  if (!changed) return false;
  ++generation_;
  return true;
}

u32 compact_tile_changes(Vector<TerrainTile>& changes, HashMap<u64, u32>& place) {
  // Linear through `place`, a tile to where it was kept, so a list that stays nearly full and
  // compacts again at its next push costs a pass each time and never a pass a tile: 26,000 entries
  // (an endless desert's 13,000 held tiles, twice) took 3.5 ms in msvc-debug on a busy machine
  // (`world tiles: a change list compacts in one pass and allocates nothing`, 2026-12-06).
  place.clear();
  u32 kept = 0;
  for (u32 i = 0; i < changes.size(); ++i) {
    const TerrainTile t = changes[i];
    const u64 key = packed(t.x, t.z);
    const u32* at = place.find_value(key);
    if (at != nullptr) {
      changes[*at].ring = t.ring;
    } else {
      place.insert(key, kept);
      changes[kept++] = t;
    }
  }
  changes.resize(kept);
  return kept;
}

bool TerrainTileSet::change_tiles(std::span<const TerrainTile> changes) {
  bool changed = false;
  for (const TerrainTile& t : changes) {
    const u64 key = packed(t.x, t.z);
    const u8* held = held_.find_value(key);
    if (t.ring == k_tile_gone) {
      if (held == nullptr) continue;
      held_.erase(key);
    } else {
      if (held != nullptr && *held == t.ring) continue;
      held_.insert_or_assign(key, t.ring);
    }
    push_change(t);
    changed = true;
  }
  if (changed) ++generation_;
  return changed;
}

void TerrainTileSet::push_change(const TerrainTile& t) {
  if (changes_.size() == changes_.capacity() && most_held_ > 0) compact_changes();
  changes_.push_back(t);
}

// The frame's change list at its reserve: hand-overs that came while the worker still had the last
// rebuild (a window whose worker lags several of them). A tile named more than once keeps its first
// place and its last ring, which is all a rebuild reads of it (`rebuild_changes` asks a touched
// tile's key once, from its ring before the rebuild, and takes its last ring), so the rebuild is
// the same; only a ring a tile held between two hand-overs is gone, which no layout needs. The
// layout `next_layout` asks for may differ, though: a window it would have moved for a tile that
// came and went between rebuilds no longer moves. A list still full after it — more distinct tiles
// changed than the ring can hold twice over — grows, with one warning.
void TerrainTileSet::compact_changes() {
  const u32 kept = compact_tile_changes(changes_, change_at_);
  if (kept == changes_.capacity() && !changes_full_said_) {
    changes_full_said_ = true;
    ENGINE_LOG_WARN(log_renderer, "world tiles: more tiles changed between rebuilds than reserved",
                    log::field("changes", kept), log::field("most_held", most_held_));
  }
}

void TerrainTileSet::prepare(const TerrainRingLayout& target) {
  (void)target;
  // The changes since the last rebuild are the worker's from here. Both lists were reserved at the
  // build for every change the ring can hand over (`most_held_`), so the frame's is never left the
  // smaller one to grow again.
  std::swap(taken_, changes_);
  changes_.clear();
}

bool TerrainTileSet::find(i32 x, i32 z, u32& level, u32& index) const noexcept {
  const u32* at = chunk_at_.find_value(packed(x, z));
  if (at == nullptr) return false;
  level = *at >> 24;
  index = *at & 0xFFFFFFu;
  return true;
}

std::span<const u32> TerrainTileSet::added(u32 level) const noexcept {
  if (level >= k_max_terrain_levels) return {};
  return std::span<const u32>(added_[level].data(), added_[level].size());
}

std::span<const u32> TerrainTileSet::released(u32 level) const noexcept {
  if (level >= k_max_terrain_levels) return {};
  return std::span<const u32>(released_[level].data(), released_[level].size());
}

f64 TerrainTileSet::padding_added(u32 level, std::span<const f32> field,
                                  const gfx::TerrainField& window) const {
  if (level == 0 || level >= levels_) return 0.0;
  std::lock_guard<std::mutex> lock(mutex_);
  f64 most = 0.0;
  for (const u32 c : added_[level]) {
    if (c >= chunks_[level].size()) continue;
    most = std::max(
        most, padding_of(std::span<const TerrainChunk>(&chunks_[level][c], 1), field, window));
  }
  return std::max(most, fan_padding(level, field, window, true));
}

// Under the lock `padding` takes.
f64 TerrainTileSet::fan_padding(u32 level, std::span<const f32> field,
                                const gfx::TerrainField& window, bool added_only) const {
  f64 most = 0.0;
  if (tiles_.seam_coarse_side == 0) return most;
  const auto chunk = [&](const TerrainChunk& c) {
    for (const TerrainFanRest& f : c.fans) {
      if (f.level != level) continue;
      const std::span<const f32> rest(f.rest.data(), f.rest.size());
      most = std::max(most, padding_of(f.window, rest, field, window));
    }
  };
  for (u32 coarser = far_ + 1; coarser < level; ++coarser) {
    if (added_only) {
      for (const u32 c : added_[coarser])
        if (c < chunks_[coarser].size()) chunk(chunks_[coarser][c]);
      continue;
    }
    for (const TerrainChunk& c : chunks_[coarser])
      chunk(c);
    for (const TerrainChunk& c : previous_[coarser])
      chunk(c);
  }
  return most;
}

u32 TerrainTileSet::fan_levels(const TerrainChunk& chunk) noexcept {
  u32 levels = 0;
  for (const TerrainFanRest& f : chunk.fans)
    levels |= 1u << f.level;
  return levels;
}

// **How fine a ring's tiles go to meet a neighbour** (ADR-0092): the ring inside it, and any ring
// further in that a tile of its own could stand beside while the world is in step — the ring
// between them narrower than a tile. A ring's tile is past the radius of the ring inside it, and an
// inner ring's within its own past the hysteresis. A pair no such world makes (a budget holding a
// ring back) is not a coarser tile's to carry, and its finer tile drops its edge: a slot is sized
// for a tile fanned to this level on every side, one that passed its slot would stop the rings for
// good, and slots sized for the finest ring whatever the world does are pairs every frame's cull
// would visit.
void TerrainTileSet::fill_fans() {
  for (u8& to : fans_to_)
    to = 0;
  if (tiles_.seam_coarse_side == 0) return;
  for (u32 level = far_ + 1; level < levels_; ++level) {
    const u32 ring = ring_of_level(level);
    fans_to_[level] = static_cast<u8>(level);
    if (ring == 0) continue;
    const f64 from = static_cast<f64>(tiles_.radius[ring - 1]);
    for (u32 inner = ring; inner-- > 0;) {
      const f64 reach =
          static_cast<f64>(tiles_.radius[inner]) * (1.0 + static_cast<f64>(tiles_.hysteresis));
      if (inner + 1 < ring && reach + 1.0 < from) break;
      fans_to_[level] = static_cast<u8>(level_of_ring(inner));
    }
  }
}

// The incremental model from the chunk lists as they stand (after the first fill or a whole
// rebuild): every drawn tile's level and place, every held tile's ring, the window's withholdings.
void TerrainTileSet::index_chunks() {
  level_of_.clear();
  chunk_at_.clear();
  for (u32 level = 1; level < levels_; ++level) {
    count_[level] = chunks_[level].size();
    if (is_far(level)) {
      far_at_[level].clear();
      for (u32 c = 0; c < chunks_[level].size(); ++c)
        far_at_[level].insert(packed(chunks_[level][c].i, chunks_[level][c].j), c);
      continue;
    }
    for (u32 c = 0; c < chunks_[level].size(); ++c) {
      const u64 key = packed(chunks_[level][c].i, chunks_[level][c].j);
      level_of_.insert(key, static_cast<u8>(level));
      chunk_at_.insert(key, (level << 24) | c);
    }
  }
  built_ring_.clear();
  for (u32 k = 0; k < building_.size(); ++k)
    built_ring_.insert(packed(building_[k].x, building_[k].z), building_[k].ring);
  if (!whole_tiles_) return;
  // With whole far tiles a ring's level counts the tiles it may draw, drawn or held back, so the
  // slots' budget sees what it sees without the rule.
  for (u32 level = far_ + 1; level < levels_; ++level)
    count_[level] = 0;
  for (u32 k = 0; k < drawable_.size(); ++k)
    ++count_[drawable_.value_at(k)];
  held_back_ = drawable_.size() - level_of_.size();
}

u64 TerrainTileSet::block_of(u64 tile) const noexcept {
  const TerrainTile t = tile_of(tile, 0);
  return packed(static_cast<i32>(floor_div(t.x, block_side_)),
                static_cast<i32>(floor_div(t.z, block_side_)));
}

bool TerrainTileSet::whole_block(u32 drawable) const noexcept {
  return drawable == static_cast<u32>(block_side_ * block_side_);
}

u8 TerrainTileSet::drawn_level(u64 tile) const noexcept {
  const u8* level = drawable_.find_value(tile);
  if (level == nullptr) return 0;
  const FarBlock* b = blocks_.find_value(block_of(tile));
  return b != nullptr && b->drawn ? *level : u8{0};
}

void TerrainTileSet::note_drawable(u64 tile, u8 level) {
  const u8* held = drawable_.find_value(tile);
  const u8 before = held != nullptr ? *held : u8{0};
  if (level == before) return;
  if (before != 0) --count_[before];
  if (level != 0) {
    ++count_[level];
    drawable_.insert_or_assign(tile, level);
  } else {
    drawable_.erase(tile);
  }
  if (before != 0 && level != 0) return;  // another ring's now: its block holds as many
  const u64 block = block_of(tile);
  FarBlock& b = blocks_[block];
  if (level != 0) {
    ++b.drawable;
  } else {
    --b.drawable;
  }
  block_keys_.push_back(block);
}

void TerrainTileSet::turn_blocks() {
  std::sort(block_keys_.begin(), block_keys_.end());
  block_keys_.erase(std::unique(block_keys_.begin(), block_keys_.end()), block_keys_.end());
  for (const u64 key : block_keys_) {
    FarBlock& b = blocks_[key];
    const bool drawn = whole_block(b.drawable);
    if (drawn != b.drawn) {
      b.drawn = drawn;
      // Its other tiles changed hands too, though nothing else about them did.
      const TerrainTile first = tile_of(key, 0);
      for (i32 z = 0; z < block_side_; ++z) {
        for (i32 x = 0; x < block_side_; ++x)
          touched_.insert(packed(first.x * block_side_ + x, first.z * block_side_ + z),
                          k_tile_gone);
      }
    }
    if (b.drawable == 0) blocks_.erase(key);
  }
  block_keys_.clear();
  for (u32 k = 0; k < touched_.size(); ++k) {
    const u64 key = touched_.key_at(k);
    const u8 level = drawn_level(key);
    const u8* drawn = level_of_.find_value(key);
    if (level == (drawn != nullptr ? *drawn : u8{0})) continue;
    if (level != 0) {
      level_of_.insert_or_assign(key, level);
    } else {
      level_of_.erase(key);
    }
    changed_keys_.push_back(key);
  }
}

void TerrainTileSet::hold_part_blocks(HashMap<u64, u8>& level_of) {
  drawable_.clear();
  blocks_.clear();
  for (u32 k = 0; k < level_of.size(); ++k) {
    drawable_.insert(level_of.key_at(k), level_of.value_at(k));
    ++blocks_[block_of(level_of.key_at(k))].drawable;
  }
  for (u32 k = 0; k < blocks_.size(); ++k)
    blocks_.value_at(k).drawn = whole_block(blocks_.value_at(k).drawable);
  for (u32 k = 0; k < drawable_.size(); ++k) {
    if (drawn_level(drawable_.key_at(k)) == 0) level_of.erase(drawable_.key_at(k));
  }
}

f64 TerrainTileSet::padding(u32 level, std::span<const f32> field,
                            const gfx::TerrainField& window) const {
  if (level == 0 || level >= levels_) return 0.0;
  std::lock_guard<std::mutex> lock(mutex_);
  const f64 now = padding_of(
      std::span<const TerrainChunk>(chunks_[level].data(), chunks_[level].size()), field, window);
  const f64 before =
      padding_of(std::span<const TerrainChunk>(previous_[level].data(), previous_[level].size()),
                 field, window);
  return std::max(std::max(now, before), fan_padding(level, field, window, false));
}

bool TerrainTileSet::build(const TerrainDesc& terrain, const TerrainTilesDesc& tiles,
                           const scene_gen::TileSource& source, WorldPos camera,
                           jobs::JobSystem* jobs, std::string* error) {
  levels_ = 0;
  for (u32 l = 0; l < k_max_terrain_levels; ++l) {
    chunks_[l].clear();
    previous_[l].clear();
    capacity_[l] = Capacity{};
    empty_[l] = 0;
  }
  empty_said_ = false;
  const auto fail = [&](std::string sentence) {
    if (error != nullptr) *error = std::move(sentence);
    return false;
  };
  if (!terrain.enabled) return fail("world tiles: the scene has no terrain");
  if (!validate_terrain_tiles(tiles, error)) return false;
  if (!source.valid()) return fail("world tiles: the tile source has no heights");
  TerrainUvFrame uv;
  if (!terrain_uv_frame(terrain, uv, error)) return false;
  const i64 started = time::monotonic_ns();
  desc_ = &terrain;
  tiles_ = tiles;
  source_ = source;
  // A tile is a piece of a heightfield: its levels are built never to fold over the ground
  // (geometry.md, "Heightfield levels never fold").
  options_ = geometry::ClusterLodOptions{};
  options_.up = Vec3{0.0f, 1.0f, 0.0f};
  tile_mm_ = std::llround(static_cast<f64>(tiles.tile_size) * 1000.0);
  uv_size_mm_ = uv.size_mm;
  far_ = tiles.far_levels;
  levels_ = far_ + tiles.ring_count + 1;
  whole_tiles_ = terrain_whole_far_tiles(tiles);
  block_side_ = static_cast<i32>(terrain_far_block(tiles));
  if (whole_tiles_) {
    ENGINE_LOG_INFO(log_renderer, "far tiles are drawn whole or not at all",
                    log::field("block_tiles", static_cast<u32>(block_side_)));
  } else if (tiles.far_whole_tiles != 0 && block_side_ > 1) {
    ENGINE_LOG_WARN(log_renderer,
                    "far tiles keep their holes: the outermost ring is too thin to draw them whole",
                    log::field("block_tiles", static_cast<u32>(block_side_)),
                    log::field("outer_radius_tiles", tiles.radius[tiles.ring_count - 1]));
  }
  lattice_[0] = terrain_scene_lattice(terrain);
  level_cells_[0] = 0;
  const f64 t = static_cast<f64>(tiles.tile_size);
  for (u32 level = 1; level <= far_; ++level) {
    // A far level: its lattice filtered to its spacing (the source answers with what it can
    // carry), its square and the snap its centre stands on.
    const TerrainFarLevel f = terrain_far_level(tiles, far_index(level));
    level_cells_[level] = tiles.far_cells;
    lattice_[level] = terrain_ring_lattice(f.spacing, f.spacing);
    half_mm_[level] = f.half;
    margin_mm_[level] = f.margin;
    far_tile_mm_[level] = f.tile;
    far_snap_mm_[level] = f.snap;
    far_at_[level].clear();
  }
  for (u32 level = far_ + 1; level < levels_; ++level) {
    const u32 ring = ring_of_level(level);
    level_cells_[level] = terrain_tile_cells(tiles, ring);
    lattice_[level] = terrain_ring_lattice(tile_mm_ / static_cast<i64>(level_cells_[level]));
    // The window: every tile the ring can hold with the camera within the margin of the centre (a
    // tile's centre within the radius past its hysteresis, the tile's half beyond that), rounded
    // out to whole tiles.
    const f64 margin_tiles = std::max(2.0, static_cast<f64>(tiles.radius[ring]) / 4.0);
    const f64 reach_tiles =
        static_cast<f64>(tiles.radius[ring]) * (1.0 + static_cast<f64>(tiles.hysteresis)) + 0.5 +
        margin_tiles;
    margin_mm_[level] = std::llround(margin_tiles * t * 1000.0);
    half_mm_[level] = static_cast<i64>(std::ceil(reach_tiles)) * tile_mm_;
  }
  fill_fans();
  if (tiles.seam_coarse_side != 0) {
    ENGINE_LOG_INFO(log_renderer, "between two rings the coarser tile carries the seam",
                    log::field("outer_ring_fans_to_ring",
                               ring_of_level(static_cast<u32>(fans_to_[far_ + 1]))));
  }
  // **Every far level is one the source answers** (roadmap W77), asked once at the camera's
  // lattice point before anything is built: a tile set holds the filtered lattices it was built
  // for, and a far level it lacks would otherwise be found by its first tile, seconds into the
  // build, as a tile that "could not be made".
  for (u32 level = 1; level <= far_; ++level) {
    const i64 s = lattice_[level].spacing_mm;
    const i64 i = floor_div(static_cast<i64>(std::floor(camera.x * 1000.0)), s);
    const i64 j = floor_div(static_cast<i64>(std::floor(camera.z * 1000.0)), s);
    f32 h = 0.0f;
    const bool fits = i >= std::numeric_limits<i32>::min() && i < std::numeric_limits<i32>::max() &&
                      j >= std::numeric_limits<i32>::min() && j < std::numeric_limits<i32>::max();
    if (fits && !source.filtered(terrain.time_s, s, lattice_[level].filter_mm, static_cast<i32>(i),
                                 static_cast<i32>(j), 1, 1, std::span<f32>(&h, 1))) {
      levels_ = 0;
      return fail(far_level_refusal(tiles, far_index(level)));
    }
  }
  // The first layout: every window on the camera's tile, the world ring's first fill round it.
  layout_ = TerrainRingLayout{};
  for (u32 level = 1; level < levels_; ++level) {
    window_centre(level, camera, layout_.cx[level], layout_.cz[level]);
    layout_.half[level] = half_mm_[level];
  }
  Vector<TerrainTile> first;
  terrain_tiles_round(tiles, camera, first);
  // **No hand-over grows a list on the frame's thread** (F28; renderer.md, "The frame loop
  // allocates nothing"): the held tiles and the two change lists that take turns (`changes_` the
  // frame's, `taken_` the worker's, swapped by `prepare`) are reserved here for the most tiles the
  // ring can hold, and the held tiles and a change list for twice that: one hand-over can let every
  // held tile go and take as many in, and names what entered before what left, so for a moment the
  // map holds both. Never for what a flight reached. With no reserve in either change list, a swap
  // left the frame the smaller one, which grew again at the next change. The bound is one
  // observer's at weight 1 under the ring's default caps on what an update may activate and
  // deactivate, which is what `world::DrawnTiles` hands this; several observers, or two teleports
  // within one rebuild's lag, can pass it, and then a list grows once and says so.
  most_held_ = 0;
  for (u32 r = 0; r < tiles.ring_count; ++r)
    most_held_ = std::max(most_held_, static_cast<u32>(ring_reach_tiles(tiles, r)));
  most_held_ = std::max(most_held_, static_cast<u32>(first.size()));
  held_.clear();
  held_.reserve(2 * most_held_);
  incoming_.reserve(most_held_);
  changes_.clear();
  changes_.reserve(2 * most_held_);
  taken_.clear();
  taken_.reserve(2 * most_held_);
  change_at_.clear();
  change_at_.reserve(2 * most_held_);
  changes_full_said_ = false;
  drawable_.clear();
  blocks_.clear();
  block_keys_.clear();
  held_back_ = 0;
  if (whole_tiles_) {
    // The blocks the outermost ring's reach can touch, and both maps twice over as the held tiles
    // are: a jump's new tiles are noted before its old ones go.
    const f64 reach = static_cast<f64>(tiles.radius[tiles.ring_count - 1]) *
                          (1.0 + static_cast<f64>(tiles.hysteresis)) +
                      0.7072;
    const u32 across =
        static_cast<u32>(std::ceil(2.0 * reach / static_cast<f64>(block_side_))) + 1u;
    drawable_.reserve(2 * most_held_);
    blocks_.reserve(2 * across * across);
    block_keys_.reserve(2 * most_held_);
  }
  generation_ = 0;
  set_tiles(std::span<const TerrainTile>(first.data(), first.size()));
  changes_.clear();  // the first fill is built whole, below
  layout_.generation = generation_;
  building_.assign(first.begin(), first.end());
  u32 moved = 0;
  if (!rebuild(layout_, terrain.time_s, jobs, moved, error)) {
    levels_ = 0;
    return false;
  }
  index_chunks();
  for (u32 level = 1; level < levels_; ++level)
    previous_[level].clear();
  // What the GPU scene reserves a level: two slots for every tile its ring can hold (one drawn and
  // one replacing it), counted with the camera anywhere in its tile, each slot and the arenas room
  // for the largest tile built here with `renderer.terrain.tile_slack` on top.
  const f64 slack = tile_slack.get();
  for (u32 level = 1; level < levels_; ++level) {
    const bool far = is_far(level);
    const u32 ring = far ? 0u : ring_of_level(level);
    u64 most_tiles = 0;
    if (far) {
      // Its square's tiles, less the square of the next finer far level (the finest's hole is
      // the rings' tiles, which it is not counted short by: a hole is a mask, not a tile less).
      const u64 side = static_cast<u64>(2 * half_mm_[level] / far_tile_mm_[level]);
      most_tiles = side * side - (level < far_ ? (side / 2) * (side / 2) : 0u);
    } else {
      most_tiles = ring_reach_tiles(tiles, ring);
    }
    u32 clusters = 0;
    u64 vertices = 0;
    u64 triangles = 0;
    for (const TerrainChunk& chunk : chunks_[level]) {
      clusters = std::max<u32>(clusters, chunk.lod.mesh.clusters.size());
      vertices = std::max<u64>(vertices, chunk.lod.mesh.vertices.size());
      triangles = std::max<u64>(triangles, chunk.lod.mesh.triangles.size());
    }
    // **Where the coarser tile carries the seam, a tile is its largest with a fan on every side**
    // (ADR-0092), which no tile of the first layout need have: one is built for its size, where the
    // ring already has one.
    const bool fans = fans_to_[level] > level;
    if (clusters == 0 || fans) {
      // No tile of this ring in the first layout (a ring narrower than a tile's half-diagonal):
      // one built where the camera is, for its size alone.
      TerrainTileMeshSpec spec;
      spec.level = static_cast<u8>(level);
      spec.cells = level_cells_[level];
      spec.spacing_mm = lattice_[level].spacing_mm;
      spec.uv_size_mm = uv_size_mm_;
      if (fans) {
        if (!chunks_[level].empty()) {
          spec.x = chunks_[level][0].i;
          spec.z = chunks_[level][0].j;
        }
        for (u32 l = 0; l < k_max_terrain_levels; ++l) {
          spec.level_cells[l] = level_cells_[l];
          spec.fans_to[l] = fans_to_[l];
        }
        for (u32 e = 0; e < 4; ++e) {
          spec.neighbours.edge[e] = fans_to_[level];
          spec.neighbours.corner[e] = fans_to_[level];
        }
      }
      const u32 a = spec.cells + 3;
      Vector<f32> h(static_cast<usize>(a) * a);
      if (!source_.filtered(terrain.time_s, spec.spacing_mm, lattice_[level].filter_mm,
                            spec.x * static_cast<i32>(spec.cells) - 1,
                            spec.z * static_cast<i32>(spec.cells) - 1, a, a,
                            std::span<f32>(h.data(), h.size())))
        return fail(
            "world tiles: the source refused an empty ring's sizing tile (missing tile or "
            "unsupported filter)");
      // The fans' heights are the edge's own, drawn straight between its points: a tile set built
      // ahead may hold the finer lattice only where a finer tile can stand, and the edge is locked
      // at every level of the DAG whatever its heights.
      Vector<f32> along;
      for (u32 e = 0; e < 4 && fans; ++e) {
        const u32 pieces = terrain_tile_fan(spec, e).pieces;
        if (pieces == 0) continue;
        for (u32 k = 0; k <= spec.cells * pieces; ++k) {
          const u32 k0 = std::min(k / pieces, spec.cells - 1);
          const u32 across = e == 1 || e == 3 ? spec.cells + 1 : 1u;
          const auto at = [&](u32 p) {
            return e < 2 ? h[(p + 1) * a + across] : h[across * a + p + 1];
          };
          const f32 t1 = static_cast<f32>(k - k0 * pieces) / static_cast<f32>(pieces);
          along.push_back(at(k0) + (at(k0 + 1) - at(k0)) * t1);
        }
      }
      TerrainTileMesh mesh;
      build_terrain_tile_mesh(spec, std::span<const f32>(h.data(), h.size()), mesh,
                              std::span<const f32>(along.data(), along.size()));
      geometry::ClusterLodMesh lod;
      geometry::AttributeSource attributes;
      attributes.normals = std::span<const Vec3>(mesh.normals.data(), mesh.normals.size());
      attributes.uvs = std::span<const Vec2>(mesh.uvs.data(), mesh.uvs.size());
      attributes.locked = std::span<const u8>(mesh.locked.data(), mesh.locked.size());
      if (!geometry::build_cluster_lod(
              std::span<const Vec3>(mesh.positions.data(), mesh.positions.size()),
              std::span<const u32>(mesh.indices.data(), mesh.indices.size()), options_, lod, error,
              attributes)) {
        levels_ = 0;
        return false;
      }
      clusters = std::max<u32>(clusters, lod.mesh.clusters.size());
      vertices = std::max<u64>(vertices, lod.mesh.vertices.size());
      triangles = std::max<u64>(triangles, lod.mesh.triangles.size());
    }
    Capacity& c = capacity_[level];
    c.slots = static_cast<u32>(2 * most_tiles);
    // A slot holds the largest tile built here with the slack on top, and never fewer clusters than
    // a tile that did not simplify at all could have (its grid's triangles in clusters of at least
    // 64, doubled for the DAG's levels above its leaves): a tile over rougher sand than any the
    // first layout held must not find its slot too small. Rounded to four, not to the sixteen it
    // was: a slot's run is pairs the cull pass visits every frame whether the tile fills it or
    // not, and a coarse ring's tile is one or two clusters, so sixteen was eight times its pairs
    // over the ring with the most slots. A fan adds a triangle for each vertex it adds, on four
    // sides at most.
    const u32 fan_triangles = fans ? 4 * (level_cells_[fans_to_[level]] - level_cells_[level]) : 0u;
    const u32 grid_triangles = 2 * level_cells_[level] * level_cells_[level] + fan_triangles;
    const u32 unsimplified = 2 * ((grid_triangles + 63) / 64);
    c.clusters_per_slot =
        (std::max(static_cast<u32>(std::ceil(static_cast<f64>(clusters) * slack)), unsimplified) +
         3u) /
        4u * 4u;
    c.vertices = static_cast<u64>(static_cast<f64>(vertices) * slack) * c.slots + 1024;
    c.triangles = static_cast<u64>(static_cast<f64>(triangles) * slack) * c.slots + 1024;
    ENGINE_LOG_INFO(
        log_renderer, far ? "far tile level" : "world tile level", log::field("level", level),
        log::field("ring", far ? -static_cast<i64>(far_index(level)) : static_cast<i64>(ring)),
        log::field("cells", level_cells_[level]), log::field("spacing_m", lattice_[level].spacing),
        log::field("tiles", chunks_[level].size()), log::field("empty", empty_[level]),
        log::field("slots", c.slots), log::field("clusters_per_slot", c.clusters_per_slot),
        log::field("vertices", c.vertices), log::field("triangles", c.triangles),
        log::field("window_m", 2.0 * static_cast<f64>(half_mm_[level]) / 1000.0));
  }
  last_build_ms_ = static_cast<f64>(time::monotonic_ns() - started) / 1.0e6;
  return true;
}

bool TerrainTileSet::update(WorldPos camera, f64 time_s, const TerrainRingLayout& target,
                            std::span<const Heights> fields, jobs::JobSystem* jobs, u32& moved,
                            std::string* error) {
  (void)camera;
  (void)fields;
  moved = 0;
  if (!valid()) return true;
  const i64 started = time::monotonic_ns();
  if (!rebuild_changes(target, time_s, jobs, moved, error)) return false;
  last_build_ms_ = static_cast<f64>(time::monotonic_ns() - started) / 1.0e6;
  return true;
}

TerrainTileMeshSpec TerrainTileSet::spec_of(i32 x, i32 z, u8 level,
                                            const HashMap<u64, u8>& level_of,
                                            const TerrainRingLayout& layout) const noexcept {
  TerrainTileMeshSpec spec;
  spec.x = x;
  spec.z = z;
  spec.level = level;
  spec.cells = level_cells_[level];
  spec.spacing_mm = lattice_[level].spacing_mm;
  for (u32 l = 0; l < levels_; ++l) {
    spec.level_cells[l] = level_cells_[l];
    spec.level_spacing_mm[l] = l == 0 ? 0 : lattice_[l].spacing_mm;
  }
  spec.uv_size_mm = uv_size_mm_;
  spec.ground_holes = holes_of(desc_);
  // A tile no ring draws is the far level's whose square holds it (none without far levels).
  const auto at = [&](i32 i, i32 j) {
    const u8 l = level_at(level_of, i, j);
    return l != 0 || far_ == 0 ? l : far_level_at(layout, i, j);
  };
  spec.neighbours.edge[0] = at(x - 1, z);
  spec.neighbours.edge[1] = at(x + 1, z);
  spec.neighbours.edge[2] = at(x, z - 1);
  spec.neighbours.edge[3] = at(x, z + 1);
  const i32 dx[4] = {-1, 1, -1, 1};
  const i32 dz[4] = {-1, -1, 1, 1};
  for (u32 c = 0; c < 4; ++c) {
    const u8 a = at(x + dx[c], z), b = at(x, z + dz[c]), d = at(x + dx[c], z + dz[c]);
    u8 corner = coarsest(coarsest(a, b), d);
    // All rings, with the coarser side carrying: the finest draws it (`corner_decides`).
    if (fans_to_[corner] != 0) corner = std::max(std::max(a, b), d);
    spec.neighbours.corner[c] = corner;
  }
  for (u32 l = 0; l < k_max_terrain_levels; ++l)
    spec.fans_to[l] = fans_to_[l];
  return spec;
}

// **A rebuild that costs what changed** (renderer.md, "What a frame waits for"): the world's
// changes since the last one, and the tiles of each level whose window moved, are the tiles whose
// drawn level may change; those that did change, and their eight neighbours (whose keys name their
// levels), are the only tiles whose keys are asked again, and of those only the ones whose key
// changed are built. A level that would hold more than half its slots — a world whose budget
// deferred deactivations — falls back to the whole rebuild, which withholds its farthest tiles.
// Until 2026-10-03 every rebuild derived every held tile's key and searched every level's chunk
// list twice: 7.5 ms of the 27 a rebuild took at 100 m/s, and 3.8 ms more to put the lists back.
bool TerrainTileSet::rebuild_changes(const TerrainRingLayout& target, f64 time_s,
                                     jobs::JobSystem* jobs, u32& moved, std::string* error) {
  const i64 rebuild_started = time::monotonic_ns();
  moved = 0;
  for (u32 level = 0; level < k_max_terrain_levels; ++level) {
    added_[level].clear();
    released_[level].clear();
  }
  // Every tile whose drawn level may change, with its ring before this rebuild.
  touched_.clear();
  const auto touch = [&](u64 key) {
    if (touched_.find_value(key) != nullptr) return;
    const u8* ring = built_ring_.find_value(key);
    touched_.insert(key, ring != nullptr ? *ring : k_tile_gone);
  };
  for (const TerrainTile& t : taken_) {
    const u64 key = packed(t.x, t.z);
    touch(key);
    if (t.ring == k_tile_gone) {
      built_ring_.erase(key);
    } else {
      built_ring_.insert_or_assign(key, t.ring);
    }
  }
  taken_.clear();
  const auto moved_level = [&](u32 level) {
    return target.cx[level] != layout_.cx[level] || target.cz[level] != layout_.cz[level] ||
           target.half[level] != layout_.half[level];
  };
  // A level's window moving, or the finest far level's square (which lets a ring's tile be drawn
  // or holds it back, `inside_far`), changes a held tile's drawn level only where it changes
  // whether the window covers the tile or the square holds it: those tiles are asked again, and no
  // others. One pass of arithmetic over the held tiles; until 2026-10-03 every held tile of a moved
  // level, and with the finest far square every held tile, was asked again — the 13,000 of the
  // endless desert's rings a few times a kilometre, most of a far square's 2.5 ms scan.
  const bool finest_far_moved = far_ > 0 && moved_level(far_);
  u32 far_moved = 0;  // the far levels whose square moved, for the phases
  for (u32 level = 1; level <= far_; ++level)
    far_moved |= moved_level(level) ? 1u << level : 0u;
  u32 ring_moved = 0;
  for (u32 level = far_ + 1; level < levels_; ++level)
    ring_moved |= moved_level(level) ? 1u << level : 0u;
  // Tiles the last whole rebuild held back for a level's slots (a world whose budget deferred its
  // deactivations) are drawn by neither predicate's change, so while there are any, every held tile
  // of a moved level is asked again, as before.
  if (ring_moved != 0 || finest_far_moved) {
    const bool ask_all = budget_withheld_ > 0;
    for (u32 k = 0; k < built_ring_.size(); ++k) {
      const u32 level = level_of_ring(built_ring_.value_at(k));
      if ((ring_moved & (1u << level)) == 0 && !finest_far_moved) continue;
      const TerrainTile t = tile_of(built_ring_.key_at(k), 0);
      if (ask_all || covers(level, layout_, t.x, t.z) != covers(level, target, t.x, t.z) ||
          inside_far(layout_, t.x, t.z) != inside_far(target, t.x, t.z))
        touch(built_ring_.key_at(k));
    }
    budget_withheld_ = 0;  // asked again; a whole rebuild below counts them afresh
  }
  // Each touched tile's level now; the ones that changed.
  changed_keys_.clear();
  for (u32 k = 0; k < touched_.size(); ++k) {
    const u64 key = touched_.key_at(k);
    const u8 old_ring = touched_.value_at(k);
    const TerrainTile t = tile_of(key, 0);
    const u8* drawn = level_of_.find_value(key);
    const u8 old_level = drawn != nullptr ? *drawn : u8{0};
    if (old_ring != k_tile_gone && old_level == 0) {
      const u32 l = level_of_ring(old_ring);
      if (!covers(l, layout_, t.x, t.z) && window_withheld_[l] > 0) --window_withheld_[l];
    }
    const u8* ring = built_ring_.find_value(key);
    u8 new_level = 0;
    if (ring != nullptr) {
      const u32 l = level_of_ring(*ring);
      if (!covers(l, target, t.x, t.z)) {
        ++window_withheld_[l];
      } else if (inside_far(target, t.x, t.z)) {
        new_level = static_cast<u8>(l);
      }
    }
    if (whole_tiles_) {
      note_drawable(key, new_level);  // the level it may be drawn at: its block decides, below
      continue;
    }
    if (new_level == old_level) continue;
    if (old_level != 0) {
      level_of_.erase(key);
      --count_[old_level];
    }
    if (new_level != 0) {
      level_of_.insert(key, new_level);
      ++count_[new_level];
    }
    changed_keys_.push_back(key);
  }
  if (whole_tiles_) turn_blocks();
  for (u32 level = 1; level < levels_; ++level) {
    if (capacity_[level].slots != 0 && count_[level] > capacity_[level].slots / 2) {
      // Past half a level's slots: the whole rebuild decides which to withhold.
      building_.clear();
      for (u32 k = 0; k < built_ring_.size(); ++k)
        building_.push_back(tile_of(built_ring_.key_at(k), built_ring_.value_at(k)));
      std::sort(building_.begin(), building_.end(), tile_before);
      whole_last_ = true;
      if (!rebuild(target, time_s, jobs, moved, error)) return false;
      index_chunks();
      return true;
    }
  }
  whole_last_ = false;
  // The tiles whose key may have changed: those whose level did, and their neighbours.
  dirty_.clear();
  for (const u64 key : changed_keys_) {
    const TerrainTile t = tile_of(key, 0);
    for (i32 dz = -1; dz <= 1; ++dz) {
      for (i32 dx = -1; dx <= 1; ++dx)
        dirty_.push_back(packed(t.x + dx, t.z + dz));
    }
  }
  std::sort(dirty_.begin(), dirty_.end());
  dirty_.erase(std::unique(dirty_.begin(), dirty_.end()), dirty_.end());
  struct Want {
    TerrainTileMeshSpec spec;
    u64 key = 0;
  };
  Vector<Want> todo;
  drops_.clear();  // (level << 24 | index) of every chunk let go
  for (const u64 key : dirty_) {
    const TerrainTile t = tile_of(key, 0);
    const u8* level = level_of_.find_value(key);
    const u32* at = chunk_at_.find_value(key);
    if (level == nullptr) {
      if (at != nullptr) drops_.push_back(*at);
      continue;
    }
    Want w;
    w.spec = spec_of(t.x, t.z, *level, level_of_, target);
    w.key = terrain_tile_key(w.spec);
    if (at != nullptr && (*at >> 24) == *level && chunks_[*level][*at & 0xFFFFFFu].key == w.key)
      continue;
    if (at != nullptr) drops_.push_back(*at);
    todo.push_back(w);
  }
  // **The far levels** (renderer.md, "Ground to the horizon"). A level whose square moved, or whose
  // hole did (the next finer far level's square), is laid out again whole — a few hundred tiles,
  // a few times a kilometre — and its tiles kept, built or let go by key. Otherwise only the finest
  // can change, where the rings' tiles did: each far tile holding a world tile whose drawn level
  // changed is asked again, since its hole is the world tiles the rings draw.
  for (u32 level = 1; level <= far_; ++level) {
    const bool whole = moved_level(level) || (level < far_ && moved_level(level + 1));
    const HashMap<u64, u32>& at = far_at_[level];
    if (whole) {
      far_tiles(level, target, level_of_, far_want_);
      far_seen_.clear();
      for (const FarWant& w : far_want_) {
        const u64 key = packed(w.spec.x, w.spec.z);
        far_seen_.insert(key, u8{1});
        const u32* index = at.find_value(key);
        if (index != nullptr && chunks_[level][*index].key == w.key) continue;
        if (index != nullptr) drops_.push_back((level << 24) | *index);
        todo.push_back(Want{w.spec, w.key});
      }
      for (u32 c = 0; c < chunks_[level].size(); ++c) {
        if (far_seen_.find_value(packed(chunks_[level][c].i, chunks_[level][c].j)) == nullptr)
          drops_.push_back((level << 24) | c);
      }
      continue;
    }
    if (level != far_ || changed_keys_.empty()) continue;
    const i32 side = static_cast<i32>(far_tile_mm_[level] / tile_mm_);
    far_keys_.clear();
    for (const u64 key : changed_keys_) {
      const TerrainTile t = tile_of(key, 0);
      far_keys_.push_back(
          packed(static_cast<i32>(floor_div(t.x, side)), static_cast<i32>(floor_div(t.z, side))));
    }
    std::sort(far_keys_.begin(), far_keys_.end());
    far_keys_.erase(std::unique(far_keys_.begin(), far_keys_.end()), far_keys_.end());
    for (const u64 key : far_keys_) {
      const TerrainTile f = tile_of(key, 0);
      FarWant w;
      const bool draws = far_tile(level, target, level_of_, f.x, f.z, w);
      const u32* index = at.find_value(key);
      if (draws && index != nullptr && chunks_[level][*index].key == w.key) continue;
      if (index != nullptr) drops_.push_back((level << 24) | *index);
      if (draws) todo.push_back(Want{w.spec, w.key});
    }
  }
  const i64 scanned = time::monotonic_ns();
  Vector<TerrainChunk> built(todo.size());
  Vector<u8> failed(todo.size(), u8{0});
  std::atomic<i64> heights_ns{0};
  std::atomic<i64> mesh_ns{0};
  const auto run = [&](u32 begin, u32 end) {
    TerrainTileMesh mesh;
    Vector<f32> h;
    for (u32 t = begin; t < end; ++t) {
      if (!build_tile(todo[t].spec, todo[t].key, time_s, built[t], h, mesh, heights_ns, mesh_ns))
        failed[t] = 1;
    }
  };
  if (jobs == nullptr || todo.size() < 2) {
    run(0, todo.size());
  } else {
    jobs->parallel_for(jobs::Pool::Performance, todo.size(), 1,
                       [&](u32 begin, u32 end) { run(begin, end); });
  }
  for (u32 t = 0; t < failed.size(); ++t) {
    if (failed[t] != 0) {
      if (error != nullptr) *error = refusal_of(todo[t].spec, time_s);
      return false;
    }
  }
  const i64 built_at = time::monotonic_ns();
  // Under the lock `padding` takes: the drops (by swap with each level's last chunk, the largest
  // index first so no index still to drop moves), then the new chunks at the ends.
  std::lock_guard<std::mutex> lock(mutex_);
  std::sort(drops_.begin(), drops_.end(), [](u32 a, u32 b) { return a > b; });
  u32 touched_levels = 0;
  for (const u32 d : drops_)
    touched_levels |= 1u << (d >> 24);
  for (const Want& w : todo)
    touched_levels |= 1u << w.spec.level;
  for (u32 level = 1; level < levels_; ++level) {
    if ((touched_levels & (1u << level)) != 0) previous_[level].clear();
  }
  // Where a chunk's place is kept: a ring's tile in `chunk_at_` by its world tile, a far tile in
  // its level's `far_at_` by its own coordinates.
  const auto place = [&](u32 level, i32 i, i32 j, u32 index) {
    if (is_far(level)) {
      far_at_[level].insert_or_assign(packed(i, j), index);
    } else {
      chunk_at_.insert_or_assign(packed(i, j), (level << 24) | index);
    }
  };
  for (const u32 d : drops_) {
    const u32 level = d >> 24;
    const u32 index = d & 0xFFFFFFu;
    Vector<TerrainChunk>& list = chunks_[level];
    TerrainChunk& gone = list[index];
    if (is_far(level)) {
      far_at_[level].erase(packed(gone.i, gone.j));
    } else {
      chunk_at_.erase(packed(gone.i, gone.j));
    }
    if (gone.slot != ~0u) released_[level].push_back(gone.slot);
    if (gone.grid_vertices == 0) --empty_[level];
    previous_[level].push_back(std::move(gone));
    const u32 last = list.size() - 1;
    if (index != last) {
      list[index] = std::move(list[last]);
      place(level, list[index].i, list[index].j, index);
    }
    list.pop_back();
  }
  for (u32 t = 0; t < todo.size(); ++t) {
    const u32 level = todo[t].spec.level;
    Vector<TerrainChunk>& list = chunks_[level];
    const u32 index = list.size();
    place(level, todo[t].spec.x, todo[t].spec.z, index);
    if (built[t].grid_vertices == 0) ++empty_[level];
    // A level a new tile's fans are drawn from has its fields measured against them, though its own
    // tiles may be the ones it had. Its `previous_` above is left as it is.
    touched_levels |= fan_levels(built[t]);
    list.push_back(std::move(built[t]));
    added_[level].push_back(index);
  }
  moved = touched_levels & ~1u;
  layout_ = target;
  withheld_ = 0;
  for (u32 level = 1; level < levels_; ++level)
    withheld_ += window_withheld_[level];
  held_back_ = whole_tiles_ ? drawable_.size() - level_of_.size() : 0u;
  last_built_ = todo.size();
  last_kept_ = 0;
  for (u32 level = 1; level < levels_; ++level)
    last_kept_ += chunks_[level].size();
  last_kept_ -= std::min<u32>(last_kept_, todo.size());
  last_phases_.scan_ms = static_cast<f64>(scanned - rebuild_started) / 1.0e6;
  last_phases_.build_ms = static_cast<f64>(built_at - scanned) / 1.0e6;
  last_phases_.heights_cpu_ms = static_cast<f64>(heights_ns.load()) / 1.0e6;
  last_phases_.mesh_cpu_ms = static_cast<f64>(mesh_ns.load()) / 1.0e6;
  last_phases_.swap_ms = static_cast<f64>(time::monotonic_ns() - built_at) / 1.0e6;
  last_phases_.far_built = 0;
  for (const Want& w : todo)
    last_phases_.far_built += is_far(w.spec.level) ? 1u : 0u;
  last_phases_.far_moved = far_moved;
  say_empty();
  ENGINE_LOG_DEBUG(
      log_renderer, "world tiles rebuilt", log::field("built", last_built_),
      log::field("kept", last_kept_), log::field("empty", empty_tiles()),
      log::field("scan_ms", last_phases_.scan_ms), log::field("build_ms", last_phases_.build_ms),
      log::field("heights_cpu_ms", last_phases_.heights_cpu_ms),
      log::field("mesh_cpu_ms", last_phases_.mesh_cpu_ms),
      log::field("swap_ms", last_phases_.swap_ms), log::field("far_built", last_phases_.far_built),
      log::field("far_moved", last_phases_.far_moved));
  return true;
}

u32 TerrainTileSet::empty_tiles() const noexcept {
  u32 n = 0;
  for (u32 level = 0; level < k_max_terrain_levels; ++level)
    n += empty_[level];
  return n;
}

void TerrainTileSet::say_empty() {
  if (empty_said_) return;
  const u32 n = empty_tiles();
  if (n == 0) return;
  ENGINE_LOG_INFO(log_renderer, "world tiles inside the terrain's holes draw nothing",
                  log::field("tiles", n));
  empty_said_ = true;
}

std::string TerrainTileSet::refusal_of(const TerrainTileMeshSpec& spec, f64 time_s) const {
  const std::string level = is_far(spec.level)
                                ? "far level " + std::to_string(far_index(spec.level))
                                : "ring " + std::to_string(ring_of_level(spec.level));
  return tile_refusal(source_, spec, lattice_[spec.level].filter_mm, time_s, level);
}

bool TerrainTileSet::build_tile(const TerrainTileMeshSpec& spec, u64 key, f64 time_s,
                                TerrainChunk& chunk, Vector<f32>& h, TerrainTileMesh& mesh,
                                std::atomic<i64>& heights_ns, std::atomic<i64>& mesh_ns) const {
  const u32 a = spec.cells + 3;
  h.assign(static_cast<usize>(a) * a, 0.0f);
  const i32 i0 = spec.x * static_cast<i32>(spec.cells) - 1;
  const i32 j0 = spec.z * static_cast<i32>(spec.cells) - 1;
  const i64 t0 = time::monotonic_ns();
  // The level's own answer: a far level's lattice filtered to its spacing, as its fields are. Its
  // rest heights are what the padding measures the fields against and what its DAG simplifies; from
  // the ground at each point (filter 0, as this asked until 2026-10-03) a far tile's padding was
  // the gap between the filtered and the point-sampled ground (a metre on the test's dunes), and a
  // set built ahead, which keeps the finest lattice only where it was built, answered zeros past it
  // — flat rest meshes, three metres of padding, and a different cut of the rings beside them.
  if (!source_.filtered(time_s, spec.spacing_mm, lattice_[spec.level].filter_mm, i0, j0, a, a,
                        std::span<f32>(h.data(), h.size())))
    return false;
  Vector<f32> fans;  // empty, and nothing asked, for a tile with no fanned edge
  if (!terrain_fan_heights(spec, source_, time_s, fans)) return false;
  const i64 t1 = time::monotonic_ns();
  heights_ns.fetch_add(t1 - t0, std::memory_order_relaxed);
  build_terrain_tile_mesh(spec, std::span<const f32>(h.data(), h.size()), mesh,
                          std::span<const f32>(fans.data(), fans.size()));
  chunk.i = spec.x;
  chunk.j = spec.z;
  chunk.corner_x_mm = mesh.corner_x_mm;
  chunk.corner_z_mm = mesh.corner_z_mm;
  chunk.key = key;
  chunk.slot = ~0u;
  chunk.grid_vertices = mesh.positions.size();  // no skirts
  chunk.rest_time_s = time_s;
  // **A tile the holes leave without a triangle** (W189; terrain.md, "Holes"): held and keyed as
  // any tile, so its neighbours' seams and the far levels' masks still count it, and drawn as
  // nothing: no DAG (the GPU scene stages no chunk without one), no rest heights (the padding
  // measures none) and `grid_vertices` 0, which is how `empty_tiles` knows it after an upload has
  // emptied every other chunk's DAG. A tile with no triangles that no hole cell reaches is a fault
  // of the mesher, not a hole, and stays a refusal.
  if (mesh.indices.empty() && spec.ground_holes != nullptr) {
    u32 hole_cells = 0;
    (void)spec.ground_holes->window_hash(spec.spacing_mm, static_cast<i64>(spec.x) * spec.cells,
                                         static_cast<i64>(spec.z) * spec.cells, spec.cells,
                                         spec.cells, &hole_cells);
    if (hole_cells != 0) {
      chunk.grid_vertices = 0;
      chunk.lod = geometry::ClusterLodMesh{};
      chunk.rest_window = gfx::TerrainField{};
      chunk.rest.clear();
      chunk.fans.clear();
      mesh_ns.fetch_add(time::monotonic_ns() - t1, std::memory_order_relaxed);
      return true;
    }
  }
  geometry::AttributeSource attributes;
  attributes.normals = std::span<const Vec3>(mesh.normals.data(), mesh.normals.size());
  attributes.uvs = std::span<const Vec2>(mesh.uvs.data(), mesh.uvs.size());
  attributes.locked = std::span<const u8>(mesh.locked.data(), mesh.locked.size());
  if (!geometry::build_cluster_lod(
          std::span<const Vec3>(mesh.positions.data(), mesh.positions.size()),
          std::span<const u32>(mesh.indices.data(), mesh.indices.size()), options_, chunk.lod,
          nullptr, attributes)) {
    return false;
  }
  // The rest heights: the tile's lattice points at the level's spacing, which every vertex of every
  // level of its DAG is one of (a vertex drawn from a coarser level too: that lattice is part of
  // this one) but a fan's, whose edge keeps its own, over the lattice of the level that draws it.
  chunk.rest_window = gfx::TerrainField{};
  chunk.rest_window.i0 = i0 + 1;
  chunk.rest_window.j0 = j0 + 1;
  chunk.rest_window.nx = spec.cells + 1;
  chunk.rest_window.nz = spec.cells + 1;
  chunk.rest.resize(static_cast<usize>(spec.cells + 1) * (spec.cells + 1));
  for (u32 j = 0; j <= spec.cells; ++j) {
    for (u32 i = 0; i <= spec.cells; ++i)
      chunk.rest[j * (spec.cells + 1) + i] = h[(j + 1) * a + i + 1];
  }
  chunk.fans.clear();
  for (u32 e = 0, at = 0; e < 4 && !fans.empty(); ++e) {
    const TerrainTileFan fan = terrain_tile_fan(spec, e);
    if (fan.level == 0) continue;
    TerrainFanRest rest;
    rest.level = fan.level;
    rest.window = fan_window(spec, e, fan.pieces);
    rest.rest.resize(rest.window.nx * rest.window.nz);
    for (u32 k = 0; k < rest.rest.size(); ++k)
      rest.rest[k] = fans[at + k];
    at += rest.rest.size();
    chunk.fans.push_back(std::move(rest));
  }
  mesh_ns.fetch_add(time::monotonic_ns() - t1, std::memory_order_relaxed);
  return true;
}

// The tiles `building_` holds, laid out for `target`: every tile's key from its level and its
// neighbours'; a chunk whose tile and key are unchanged kept with its slot and rest, the rest built
// from the source at `time_s` on `jobs`; the lists swapped under the lock `padding` takes, and what
// they replace kept as `previous_` until the next rebuild.
bool TerrainTileSet::rebuild(const TerrainRingLayout& target, f64 time_s, jobs::JobSystem* jobs,
                             u32& moved, std::string* error) {
  ENGINE_STARTUP_STAGE("tile rebuild");
  const i64 rebuild_started = time::monotonic_ns();
  moved = 0;
  LevelMap level_of;
  level_of.reserve(building_.size());
  u32 withheld = 0;
  // A tile its level's window does not cover is withheld: nothing could draw it right.
  Vector<u8> tile_level(building_.size(), u8{0});
  u32 covered[k_max_terrain_levels] = {};  // each level's tiles, before its budget
  for (u32& w : window_withheld_)
    w = 0;
  for (u32 k = 0; k < building_.size(); ++k) {
    const TerrainTile& tile = building_[k];
    const u32 level = level_of_ring(tile.ring);
    if (!covers(level, target, tile.x, tile.z)) {
      ++withheld;
      ++window_withheld_[level];
      continue;
    }
    if (!inside_far(target, tile.x, tile.z)) {
      ++withheld;  // a far level draws it
      continue;
    }
    tile_level[k] = static_cast<u8>(level);
    ++covered[level];
    level_of.insert(packed(tile.x, tile.z), static_cast<u8>(level));
  }
  // A level draws at most half its slots' worth of tiles, so a rebuild's new tiles always find
  // free slots beside the ones drawn: past it — a world whose budget deferred the deactivations
  // behind a fast camera — the tiles farthest from the level's window centre are withheld.
  // **Before any tile's spec is asked** (R442; renderer.md, "Slots and room"): a spec names what
  // draws the ground beside its tile, and beside a withheld one that is the far level. Asked before
  // this, as it was until 2026-12-22, a kept tile kept its own spacing along the far level's.
  budget_withheld_ = 0;
  for (u32 level = far_ + 1; level < levels_; ++level) {
    const u32 most = capacity_[level].slots / 2;
    if (most == 0 || covered[level] <= most) continue;
    Vector<std::pair<i64, u32>> by_distance;  // and the tile's place in `building_`
    by_distance.reserve(covered[level]);
    for (u32 k = 0; k < building_.size(); ++k) {
      if (tile_level[k] != level) continue;
      const TerrainTile& tile = building_[k];
      const i64 dx = (static_cast<i64>(tile.x) * tile_mm_ + tile_mm_ / 2) - target.cx[level];
      const i64 dz = (static_cast<i64>(tile.z) * tile_mm_ + tile_mm_ / 2) - target.cz[level];
      by_distance.push_back({dx * dx + dz * dz, k});
    }
    std::sort(by_distance.begin(), by_distance.end());
    for (u32 d = most; d < by_distance.size(); ++d) {
      const u32 k = by_distance[d].second;
      ++withheld;
      ++budget_withheld_;
      tile_level[k] = 0;
      level_of.erase(packed(building_[k].x, building_[k].z));  // the far level draws it
    }
  }
  // **Whole far tiles, after the budget and before the specs**: a tile the budget withheld takes
  // its whole block with it, and a tile held back is out of `level_of` when its neighbours ask.
  if (whole_tiles_) hold_part_blocks(level_of);
  // Each level's tiles in tile order, with their specs and keys.
  struct Want {
    TerrainTileMeshSpec spec;
    u64 key = 0;
  };
  Vector<Want> want[k_max_terrain_levels];
  for (u32 k = 0; k < building_.size(); ++k) {
    if (tile_level[k] == 0) continue;
    const TerrainTile& tile = building_[k];
    if (whole_tiles_ && level_of.find_value(packed(tile.x, tile.z)) == nullptr) continue;
    Want w;
    w.spec = spec_of(tile.x, tile.z, tile_level[k], level_of, target);
    w.key = terrain_tile_key(w.spec);
    want[w.spec.level].push_back(w);
  }
  // The far levels round what the rings draw (renderer.md, "Ground to the horizon").
  for (u32 level = 1; level <= far_; ++level) {
    far_tiles(level, target, level_of, far_want_);
    want[level].reserve(far_want_.size());
    for (const FarWant& w : far_want_)
      want[level].push_back(Want{w.spec, w.key});
  }
  // Keep what is unchanged; build the rest.
  struct Job {
    u32 level = 0;
    u32 index = 0;
  };
  Vector<Job> todo;
  Vector<TerrainChunk> next[k_max_terrain_levels];
  Vector<u8> taken[k_max_terrain_levels];
  u32 kept = 0;
  for (u32 level = 1; level < levels_; ++level) {
    const Vector<TerrainChunk>& old = chunks_[level];
    taken[level].assign(old.size(), u8{0});
    HashMap<u64, u32> old_at;
    old_at.reserve(old.size());
    for (u32 o = 0; o < old.size(); ++o)
      old_at.insert(packed(old[o].i, old[o].j), o);
    next[level].resize(want[level].size());
    for (u32 w = 0; w < want[level].size(); ++w) {
      const Want& wanted = want[level][w];
      const u32* o = old_at.find_value(packed(wanted.spec.x, wanted.spec.z));
      if (o != nullptr && old[*o].key == wanted.key) {
        taken[level][*o] = 1;
        ++kept;
        continue;
      }
      todo.push_back(Job{level, w});
    }
  }
  Vector<u8> failed(todo.size(), u8{0});
  const i64 scanned = time::monotonic_ns();
  std::atomic<i64> heights_ns{0};
  std::atomic<i64> mesh_ns{0};
  const auto run = [&](u32 begin, u32 end) {
    TerrainTileMesh mesh;
    Vector<f32> h;
    for (u32 t = begin; t < end; ++t) {
      const Job& job = todo[t];
      const auto& wanted = want[job.level][job.index];
      if (!build_tile(wanted.spec, wanted.key, time_s, next[job.level][job.index], h, mesh,
                      heights_ns, mesh_ns))
        failed[t] = 1;
    }
  };
  if (jobs == nullptr || todo.size() < 2) {
    run(0, todo.size());
  } else {
    jobs->parallel_for(jobs::Pool::Performance, todo.size(), 1,
                       [&](u32 begin, u32 end) { run(begin, end); });
  }
  const i64 built_at = time::monotonic_ns();
  last_phases_.scan_ms = static_cast<f64>(scanned - rebuild_started) / 1.0e6;
  last_phases_.build_ms = static_cast<f64>(built_at - scanned) / 1.0e6;
  last_phases_.heights_cpu_ms = static_cast<f64>(heights_ns.load()) / 1.0e6;
  last_phases_.mesh_cpu_ms = static_cast<f64>(mesh_ns.load()) / 1.0e6;
  last_phases_.far_built = 0;
  last_phases_.far_moved = 0;
  for (const Job& job : todo)
    last_phases_.far_built += is_far(job.level) ? 1u : 0u;
  for (u32 level = 1; level <= far_; ++level) {
    const bool m = target.cx[level] != layout_.cx[level] || target.cz[level] != layout_.cz[level];
    last_phases_.far_moved |= m ? 1u << level : 0u;
  }
  for (u32 t = 0; t < failed.size(); ++t) {
    if (failed[t] != 0) {
      if (error != nullptr) *error = refusal_of(want[todo[t].level][todo[t].index].spec, time_s);
      return false;
    }
  }
  // The kept chunks into their places and the lists swapped, all under the lock `padding` takes:
  // the field worker may be measuring a field against these chunks' rests meanwhile.
  std::lock_guard<std::mutex> lock(mutex_);
  for (u32 level = 1; level < levels_; ++level) {
    Vector<TerrainChunk>& old = chunks_[level];
    HashMap<u64, u32> old_at;
    old_at.reserve(old.size());
    for (u32 o = 0; o < old.size(); ++o)
      old_at.insert(packed(old[o].i, old[o].j), o);
    bool changed = want[level].size() != old.size();
    for (u32 w = 0; w < want[level].size(); ++w) {
      const Want& wanted = want[level][w];
      const u32* o = old_at.find_value(packed(wanted.spec.x, wanted.spec.z));
      if (o != nullptr && taken[level][*o] != 0 && old[*o].key == wanted.key) {
        next[level][w] = std::move(old[*o]);
      } else {
        changed = true;
      }
    }
    Vector<TerrainChunk> replaced;
    for (u32 o = 0; o < old.size(); ++o) {
      if (taken[level][o] == 0) replaced.push_back(std::move(old[o]));
    }
    chunks_[level] = std::move(next[level]);
    empty_[level] = 0;
    for (const TerrainChunk& chunk : chunks_[level])
      empty_[level] += chunk.grid_vertices == 0 ? 1u : 0u;
    // A level with nothing changed keeps what it replaced last: that is still what its fields may
    // be drawn over until the swap of the rebuild that replaced it.
    if (!changed && replaced.empty()) continue;
    previous_[level] = std::move(replaced);
    moved |= 1u << level;
  }
  // And the levels the new tiles' fans are drawn from, as the rebuild of what changed has it.
  for (const Job& job : todo)
    moved |= fan_levels(chunks_[job.level][job.index]);
  layout_ = target;
  layout_.generation = target.generation;
  withheld_ = withheld;
  last_built_ = todo.size();
  last_kept_ = kept;
  last_phases_.swap_ms = static_cast<f64>(time::monotonic_ns() - built_at) / 1.0e6;
  say_empty();
  ENGINE_LOG_DEBUG(log_renderer, "world tiles rebuilt", log::field("built", last_built_),
                   log::field("kept", last_kept_), log::field("empty", empty_tiles()),
                   log::field("scan_ms", last_phases_.scan_ms),
                   log::field("build_ms", last_phases_.build_ms),
                   log::field("heights_cpu_ms", last_phases_.heights_cpu_ms),
                   log::field("mesh_cpu_ms", last_phases_.mesh_cpu_ms),
                   log::field("swap_ms", last_phases_.swap_ms));
  return true;
}

}  // namespace engine::renderer
