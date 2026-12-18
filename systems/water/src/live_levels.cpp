// A live grid body's levels fit to its state (roadmap W241; live_levels.h has the rule and why it
// keeps the DAG's two properties; docs/experiments/live-grid-levels.md has the choice behind it).
#include <systems/water/live_levels.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>

namespace engine::water {

namespace {

// The stage's cell level and wetness (`live_cell_level`, deform.slang): `level_offset + bed + h`,
// in that order (contraction is off on every target), wet where the depth is over the dry depth.
bool cell_level(const LiveLevelGrid& grid, std::span<const f32> bed, std::span<const f32> depth,
                u32 x, u32 z, f32& level) noexcept {
  const u32 i = z * grid.nx + x;
  const f32 h = depth[i];
  level = grid.level_offset + bed[i] + h;
  return h > grid.dry_depth_m;
}

// The six cells a dry vertex reads, in the stage's order: -x, +x, -z, +z, then the mesh's
// diagonal (+x, -z) and (-x, +z) (water::build_grid_mesh cuts each quad from (i + 1, j) to
// (i, j + 1)).
constexpr i32 k_step_x[6] = {-1, 1, 0, 0, 1, -1};
constexpr i32 k_step_z[6] = {0, 0, -1, 1, -1, 1};

}  // namespace

LiveHeightRange live_vertex_range(const LiveLevelGrid& grid, std::span<const f32> bed,
                                  std::span<const f32> depth, u32 x, u32 z) noexcept {
  f32 self = 0.0f;
  if (cell_level(grid, bed, depth, x, z, self)) return LiveHeightRange{self, self};
  // A dry vertex (`live_water_vertex`): on a bank it stands at the lowest carried level of its
  // banks, none over its ground, and a carried level is never under its neighbour's level less the
  // park (the stage's `max(..., n_level - park_m)`); on a dry floor it stands under its ground by
  // the park at most; with no wet neighbour it parks, `ground - park_m`, the stage's own float.
  const f32 ground = grid.level_offset + bed[z * grid.nx + x];
  LiveHeightRange range{ground - grid.park_m, ground - grid.park_m};
  for (u32 k = 0; k < 6; ++k) {
    const i32 cx = static_cast<i32>(x) + k_step_x[k];
    const i32 cz = static_cast<i32>(z) + k_step_z[k];
    if (cx < 0 || cz < 0 || cx >= static_cast<i32>(grid.nx) || cz >= static_cast<i32>(grid.nz))
      continue;
    f32 level = 0.0f;
    if (!cell_level(grid, bed, depth, static_cast<u32>(cx), static_cast<u32>(cz), level)) continue;
    range.lo = std::min(range.lo, level - grid.park_m);
    range.hi = ground;
  }
  return range;
}

bool build_live_level_pyramid(const LiveLevelGrid& grid, std::span<const f32> bed,
                              std::span<const f32> depth, LiveLevelPyramid& out,
                              std::string* error) {
  out.width.clear();
  out.height.clear();
  out.first.clear();
  out.texels.clear();
  if (grid.nx == 0 || grid.nz == 0 || !(grid.cell_m > 0.0f)) {
    if (error != nullptr) *error = "live levels: the grid has no cells";
    return false;
  }
  // A body's grid stops at water::k_max_vertices cells; the bound here only keeps every index a
  // u32.
  const u64 cells = u64{grid.nx} * u64{grid.nz};
  if (cells > (u64{1} << 30)) {
    if (error != nullptr) *error = "live levels: the grid has more cells than a pyramid indexes";
    return false;
  }
  if (bed.size() != cells || depth.size() != cells) {
    if (error != nullptr) *error = "live levels: the bed and the depth must hold a float a cell";
    return false;
  }
  out.texels.reserve(static_cast<u32>(cells + cells / 2 + 64));
  u32 w = grid.nx;
  u32 h = grid.nz;
  out.width.push_back(w);
  out.height.push_back(h);
  out.first.push_back(0);
  for (u32 z = 0; z < h; ++z)
    for (u32 x = 0; x < w; ++x)
      out.texels.push_back(live_vertex_range(grid, bed, depth, x, z));
  while (w > 1 || h > 1) {
    const u32 below = out.first.back();
    const u32 below_w = w;
    const u32 below_h = h;
    w = (w + 1) / 2;
    h = (h + 1) / 2;
    out.width.push_back(w);
    out.height.push_back(h);
    out.first.push_back(out.texels.size());
    for (u32 tz = 0; tz < h; ++tz) {
      for (u32 tx = 0; tx < w; ++tx) {
        // Copied, never a reference: the push below may move the texels.
        LiveHeightRange merged = out.texels[below + (2 * tz) * below_w + 2 * tx];
        for (u32 dz = 0; dz < 2; ++dz) {
          for (u32 dx = 0; dx < 2; ++dx) {
            const u32 sx = 2 * tx + dx;
            const u32 sz = 2 * tz + dz;
            if (sx >= below_w || sz >= below_h) continue;
            const LiveHeightRange s = out.texels[below + sz * below_w + sx];
            merged.lo = std::min(merged.lo, s.lo);
            merged.hi = std::max(merged.hi, s.hi);
          }
        }
        out.texels.push_back(merged);
      }
    }
  }
  return true;
}

LiveLevelCover live_level_cover(const LiveLevelGrid& grid, const LiveLevelPyramid& pyramid,
                                Vec4 sphere) noexcept {
  LiveLevelCover cover;
  if (pyramid.width.empty() || grid.nx == 0 || grid.nz == 0) return cover;
  // The cell of a mesh-space coordinate as the stage finds a vertex's, floor((v - origin) / cell)
  // in f32, moved by `grow` cells and clamped to the grid. Floor, a subtraction and a division are
  // each monotone, so a square inside another gives a range inside the other's.
  const auto cell_of = [&grid](f32 v, f32 origin, u32 count, f32 grow) noexcept -> u32 {
    const f32 f = std::floor((v - origin) / grid.cell_m) + grow;
    return static_cast<u32>(std::clamp(f, 0.0f, static_cast<f32>(count - 1)));
  };
  const u32 x0 = cell_of(sphere.x - sphere.w, grid.origin_x, grid.nx, -1.0f);
  const u32 x1 = cell_of(sphere.x + sphere.w, grid.origin_x, grid.nx, 1.0f);
  const u32 z0 = cell_of(sphere.z - sphere.w, grid.origin_z, grid.nz, -1.0f);
  const u32 z1 = cell_of(sphere.z + sphere.w, grid.origin_z, grid.nz, 1.0f);
  // The least level whose texels are as wide as the range's longer side: then the range meets at
  // most two texels a side. A longer range never takes a lower level, and a texel of a higher
  // level holds the texels of every lower one it lies over, so a range inside another reads texels
  // inside the other's.
  const u32 extent = std::max(x1 - x0 + 1, z1 - z0 + 1);
  const u32 top = pyramid.width.size() - 1;
  u32 level = 0;
  while (level < top && (u32{1} << level) < extent) ++level;
  cover.level = level;
  cover.x0 = x0 >> level;
  cover.x1 = x1 >> level;
  cover.z0 = z0 >> level;
  cover.z1 = z1 >> level;
  return cover;
}

f32 live_level_span(const LiveLevelPyramid& pyramid, const LiveLevelCover& cover) noexcept {
  if (cover.level >= pyramid.width.size()) return 0.0f;
  const u32 w = pyramid.width[cover.level];
  const u32 base = pyramid.first[cover.level];
  f32 lo = pyramid.texels[base + cover.z0 * w + cover.x0].lo;
  f32 hi = pyramid.texels[base + cover.z0 * w + cover.x0].hi;
  for (u32 z = cover.z0; z <= cover.z1; ++z) {
    for (u32 x = cover.x0; x <= cover.x1; ++x) {
      const LiveHeightRange& t = pyramid.texels[base + z * w + x];
      lo = std::min(lo, t.lo);
      hi = std::max(hi, t.hi);
    }
  }
  return std::max(hi - lo, 0.0f);
}

f32 live_transition_error(const LiveLevelGrid& grid, const LiveLevelPyramid& pyramid, Vec4 sphere,
                          f32 built_error) noexcept {
  if (built_error >= geometry::k_lod_terminal_error) return built_error;
  const f32 span = live_level_span(pyramid, live_level_cover(grid, pyramid, sphere));
  return std::max(built_error, span);
}

void build_live_level_index(std::span<const geometry::ClusterLodDesc> built,
                            LiveLevelIndex& out) {
  out.children.clear();
  out.made.clear();
  out.runs.clear();
  out.cluster_count = static_cast<u32>(built.size());
  // A transition is named by its bound's bits: its children carry it as their parent and the
  // clusters it made as their own (`cluster_lod.cpp` copies both from one bound).
  const auto key_less = [](Vec4 a, f32 ea, Vec4 b, f32 eb) noexcept {
    const u32 ka[5] = {std::bit_cast<u32>(a.x), std::bit_cast<u32>(a.y), std::bit_cast<u32>(a.z),
                       std::bit_cast<u32>(a.w), std::bit_cast<u32>(ea)};
    const u32 kb[5] = {std::bit_cast<u32>(b.x), std::bit_cast<u32>(b.y), std::bit_cast<u32>(b.z),
                       std::bit_cast<u32>(b.w), std::bit_cast<u32>(eb)};
    return std::lexicographical_compare(ka, ka + 5, kb, kb + 5);
  };
  for (u32 i = 0; i < out.cluster_count; ++i) {
    if (built[i].parent_error < geometry::k_lod_terminal_error) out.children.push_back(i);
    if (built[i].level != 0) out.made.push_back(i);
  }
  const auto by_parent = [&](u32 a, u32 b) noexcept {
    return key_less(built[a].parent, built[a].parent_error, built[b].parent, built[b].parent_error);
  };
  const auto by_own = [&](u32 a, u32 b) noexcept {
    return key_less(built[a].own, built[a].own_error, built[b].own, built[b].own_error);
  };
  std::sort(out.children.begin(), out.children.end(), by_parent);
  std::sort(out.made.begin(), out.made.end(), by_own);
  for (u32 r = 0; r < out.children.size();) {
    const u32 c = out.children[r];
    u32 e = r + 1;
    u32 depth = built[c].level;
    while (e < out.children.size() && !by_parent(c, out.children[e])) {
      depth = std::max(depth, built[out.children[e]].level);
      ++e;
    }
    // The clusters this transition made: the run of `made` whose own bound is its bits.
    const auto made_less = [&](u32 m, u32 unused) noexcept {
      static_cast<void>(unused);
      return key_less(built[m].own, built[m].own_error, built[c].parent, built[c].parent_error);
    };
    const u32 made_first = static_cast<u32>(
        std::lower_bound(out.made.begin(), out.made.end(), c, made_less) - out.made.begin());
    u32 made_end = made_first;
    while (made_end < out.made.size() &&
           !key_less(built[c].parent, built[c].parent_error, built[out.made[made_end]].own,
                     built[out.made[made_end]].own_error))
      ++made_end;
    out.runs.push_back(LiveLevelRun{r, e, made_first, made_end, depth});
    r = e;
  }
  // By the deepest child: a child's own transition made it, so its deepest child is shallower
  // and it comes first.
  std::stable_sort(out.runs.begin(), out.runs.end(),
                   [](const LiveLevelRun& a, const LiveLevelRun& b) noexcept {
                     return a.depth < b.depth;
                   });
}

void fit_live_levels(const LiveLevelGrid& grid, const LiveLevelPyramid& pyramid,
                     const LiveLevelIndex& index,
                     std::span<const geometry::ClusterLodDesc> built,
                     std::span<geometry::ClusterLodDesc> fitted) noexcept {
  if (built.size() != index.cluster_count || fitted.size() != index.cluster_count) return;
  // Each transition's span, read by both its sides from the same sphere and error bits.
  for (u32 i = 0; i < index.cluster_count; ++i) {
    geometry::ClusterLodDesc lod = built[i];
    if (lod.level != 0)
      lod.own_error = live_transition_error(grid, pyramid, lod.own, lod.own_error);
    lod.parent_error = live_transition_error(grid, pyramid, lod.parent, lod.parent_error);
    fitted[i] = lod;
  }
  // Then each transition takes the larger of its span and its children's own errors, children
  // first, on both its sides, so an error never falls towards the root whether or not the
  // builder's float spheres nest to the bit.
  for (const LiveLevelRun& run : index.runs) {
    f32 value = fitted[index.children[run.first]].parent_error;
    for (u32 k = run.first; k < run.end; ++k)
      value = std::max(value, fitted[index.children[k]].own_error);
    for (u32 k = run.first; k < run.end; ++k) fitted[index.children[k]].parent_error = value;
    for (u32 k = run.made_first; k < run.made_end; ++k) fitted[index.made[k]].own_error = value;
  }
}
}  // namespace engine::water
