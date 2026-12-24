#pragma once

// **A live grid body's levels fit to its state** (roadmap W241;
// docs/experiments/live-grid-levels.md;
// docs/subsystems/water.md, "A body drawn from the live state"). A grid body's rest pose is
// parked flat, so the cluster DAG built from it measures nothing in any collapse; since W226 the
// body is built at one level and a far body draws every cell. This is the rule that gives a DAG
// of the body errors the state cannot break: every transition's error is the larger of the
// builder's and the **span of heights the pool's water stage can stand a vertex at** over the
// transition's sphere, read this frame from the state. A coarse cluster's surface interpolates
// original vertices, each standing within that span, and so does the finest surface over the
// same ground, so the two differ by no more than the span: a still lake's open water spans its
// level's rounding and coarsens to the levels its shore allows, and a bank or a front keeps its
// cells.
//
// The rule is the CPU half, with no device: the per-cell range mirrors `live_water_vertex`
// (domain/gfx/shaders/deform.slang) operation for operation, a min/max pyramid over the cells, a
// cover of at most two texels a side for a sphere, and the errors written into a copy of the
// builder's table. The pass is the renderer's (systems/renderer/live_fit.h), recorded each frame
// for a scene with a fitted body; none is fitted unless `renderer.water.live_levels` is set.
//
// **Why the errors stay a DAG's**: a transition's two readers (the finer side's parent and the
// coarser side's own) hold the same sphere and the same builder error, so they compute the same
// float; and each transition then takes the larger of its span and its children's own errors,
// children first, so errors grow towards the root on every path by construction, whether or not
// the builder's float spheres nest to the bit (they nest within its 1e-5 slack, and a cover read
// from a sphere that pokes out of its parent's could otherwise read a cell the parent's does not).
// The cut stays one cluster on each path, crack-free.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/math/math.h>
#include <domain/geometry/cluster_lod.h>

#include <span>
#include <string>

namespace engine::water {

// The numbers of the grid the pool's water stage stands a live body on: `gfx::WaterLiveGrid`
// without its two addresses, field for field (the water capability does not depend on gfx).
// Cell (x, z) is index `z * nx + x` of the bed and the depth, and spans [origin + x cell_m,
// origin + (x + 1) cell_m) in mesh space.
struct LiveLevelGrid {
  u32 nx = 0;
  u32 nz = 0;
  f32 cell_m = 0.0f;
  f32 level_offset = 0.0f;  // the datum less the body's level
  f32 origin_x = 0.0f;
  f32 origin_z = 0.0f;
  f32 dry_depth_m = 0.0f;  // a cell at or below this depth is dry
  f32 park_m = 0.0f;       // how far under its bed a dry vertex with no wet neighbour stands
};

// Where a cell's vertex can stand this frame, mesh-space y, both ends included.
struct LiveHeightRange {
  f32 lo = 0.0f;
  f32 hi = 0.0f;
};

// The range of cell (x, z)'s vertex under the pool's rule. A wet cell (depth over the dry depth)
// stands at `level_offset + bed + h`, in that order: lo = hi, the stage's own float. A dry cell
// with no wet cell among the six the stage reads (the four neighbours and the two the mesh's
// diagonal joins) parks at `level_offset + bed - park`: lo = hi again. A dry cell beside a wet one
// stands at its ground or under it, never under the lower of its ground less the park and a wet
// neighbour's level less the park: [that, ground]. The bed and the depth hold `nx * nz` floats.
LiveHeightRange live_vertex_range(const LiveLevelGrid& grid, std::span<const f32> bed,
                                  std::span<const f32> depth, u32 x, u32 z) noexcept;

// Level 0 is a texel a cell (`live_vertex_range`); level k + 1 halves level k's sides (rounding
// up), a texel the lowest lo and the highest hi of the four (or fewer) below it; the last level is
// one texel.
struct LiveLevelPyramid {
  Vector<u32> width;   // per level
  Vector<u32> height;  // per level
  Vector<u32> first;   // the level's first texel in `texels`
  Vector<LiveHeightRange> texels;
};

// Builds the pyramid of the state; false with a sentence when the grid is empty or the bed or the
// depth does not hold `nx * nz` floats.
bool build_live_level_pyramid(const LiveLevelGrid& grid, std::span<const f32> bed,
                              std::span<const f32> depth, LiveLevelPyramid& out,
                              std::string* error = nullptr);

// The texels a sphere's heights are read from: at `level`, x in [x0, x1] and z in [z0, z1], each at
// most two wide. The sphere's square in (x, z) grown by a cell on every side (a point at its edge
// lies in a finest triangle whose corners may be the next cell out), clamped to the grid; then the
// least level whose texel is as wide as that range's longer side, so the range meets at most two
// texels a side. A sphere inside another reads a cover inside the other's.
struct LiveLevelCover {
  u32 level = 0;
  u32 x0 = 0;
  u32 x1 = 0;
  u32 z0 = 0;
  u32 z1 = 0;
};

LiveLevelCover live_level_cover(const LiveLevelGrid& grid, const LiveLevelPyramid& pyramid,
                                Vec4 sphere) noexcept;

// The highest hi less the lowest lo over the cover's texels, metres; never negative.
f32 live_level_span(const LiveLevelPyramid& pyramid, const LiveLevelCover& cover) noexcept;

// **Assumes no caster rung**: every parent error under `k_lod_terminal_error` is read as a
// transition's (the index's children and the fit alike), which would take a caster rung's negative
// errors (G274) for one. No water body carries a rung; one that did needs them told apart first.

// One transition's error: the builder's where it is terminal (`k_lod_terminal_error`), else the
// larger of the builder's and the span over its sphere.
f32 live_transition_error(const LiveLevelGrid& grid, const LiveLevelPyramid& pyramid, Vec4 sphere,
                          f32 built_error) noexcept;

// One transition of a built table: its children, a run of `LiveLevelIndex::children`; the clusters
// it made, a run of `LiveLevelIndex::made`; and the deepest child's level, which orders the runs.
struct LiveLevelRun {
  u32 first;
  u32 end;
  u32 made_first;
  u32 made_end;
  u32 depth;
};

// The transitions of a built table, found once where the table is built, so the fit a frame runs
// allocates nothing. A transition is named by its bound's bits (sphere and error), which its
// children carry as their parent and the clusters it made as their own. Two groups whose bounds
// match to the bit share a run and both take the larger error: still in order, a little coarse.
struct LiveLevelIndex {
  u32 cluster_count = 0;      // the table it was built from
  Vector<u32> children;       // clusters with a parent, by their parent bound's bits
  Vector<u32> made;           // clusters above level 0, by their own bound's bits
  Vector<LiveLevelRun> runs;  // one a transition, children first
};

// Builds `out` from a built table, replacing what it held.
void build_live_level_index(std::span<const geometry::ClusterLodDesc> built, LiveLevelIndex& out);

// The builder's table with every transition's error fitted to the state: each cluster's parent
// error from its parent sphere, and its own error from its own sphere unless it is original
// geometry (level 0, own error the builder's 0); then every transition, children first, is raised
// to its children's own errors where the span left it under them, on both its sides. Spheres,
// levels and groups are copied as they are. `index` is `built`'s (a table of another length is
// left untouched); `built` and `fitted` are the same length and may not overlap. Allocates nothing.
// A table built at one level (`ClusterLodOptions::finest_only`) comes back the same bytes: every
// parent terminal, every own 0.
void fit_live_levels(const LiveLevelGrid& grid, const LiveLevelPyramid& pyramid,
                     const LiveLevelIndex& index, std::span<const geometry::ClusterLodDesc> built,
                     std::span<geometry::ClusterLodDesc> fitted) noexcept;
}  // namespace engine::water
