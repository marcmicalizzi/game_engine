// Jump links: drops off ledges and jumps across gaps, found from a built tile and the solid
// columns its build kept. The method, its grounding and its limits are in
// docs/subsystems/nav.md, "Jump links"; the contract is in jump_links.h.
//
// Everything here is arithmetic on the tile's own data. There is no backend call: the polygon
// mesh is read from the tile's bytes and the voxels from `TileHeights`, so the file includes no
// Recast header and the function can run on any thread beside any other.

#include "nav_log.h"
#include "tile_format.h"

#include <core/base/assert.h>
#include <core/containers/vector.h>
#include <core/math/math.h>
#include <domain/nav/jump_links.h>
#include <domain/nav/region_graph.h>

#include <cmath>
#include <utility>

namespace engine::nav {
namespace {

using detail::TileMesh;

constexpr u16 k_no_vertex = 0xffff;     // Recast's RC_MESH_NULL_IDX: the end of a polygon's list
constexpr u16 k_no_neighbour = 0xffff;  // and, in the neighbour half, an edge with nothing past it
constexpr f32 k_span_eps = 1.0e-3f;     // a span touching an interval's end is not inside it
// The farthest a search may reach, in cells: 16 km at 0.25 m. Parameters that ask for more are
// refused, never cut short.
constexpr f32 k_max_search_cells = 65536.0f;
// The widest distance two links are compared at, in metres: its square in centimetres fits an i64.
constexpr f32 k_max_spacing = 1.0e6f;

constexpr f32 min_f(f32 a, f32 b) noexcept { return a < b ? a : b; }
constexpr f32 max_f(f32 a, f32 b) noexcept { return a > b ? a : b; }

// The centimetre grid every position is put on before anything compares two of them. Floor of a
// product and a division by a constant: correctly rounded on every toolchain, no library call.
f32 round_cm(f32 v) noexcept { return std::floor(v * 100.0f + 0.5f) / 100.0f; }
i64 to_cm(f32 v) noexcept { return static_cast<i64>(std::floor(v * 100.0f + 0.5f)); }

// One tile, decoded once for the call.
struct TileView {
  const NavTileData* data = nullptr;
  const TileHeights* heights = nullptr;
  TileMesh mesh;
  Vector<f32> box;     // per polygon: min x, min z, max x, max z, min y, max y (world)
  Vector<u8> corners;  // per polygon: how many vertices
  TileCoord coord{};
};

struct Ground {
  f32 y = 0.0f;
  u32 poly = 0;
};

struct Finder {
  const JumpLinkParams& params;
  Vector<TileView> views;
  u32 start = 0;
  Vec3 grid_origin{};
  f32 tile_size = 0.0f;
  f32 cs = 0.0f;
  f32 ch = 0.0f;
  f32 radius = 0.0f;
  f32 height = 0.0f;
  f32 climb = 0.0f;
  JumpLinkStats stats;
  bool met_unknown = false;  // the last clearance test met a column in no field

  const TileView* view_at(f32 x, f32 z) const noexcept {
    const TileCoord coord = tile_containing(Vec3(x, 0.0f, z), grid_origin, tile_size);
    for (const TileView& view : views) {
      if (view.coord == coord) return &view;
    }
    return nullptr;
  }

  Vec3 vertex(const TileView& view, u16 index) const noexcept {
    const u16* v = &view.mesh.verts[static_cast<u32>(index) * 3];
    const detail::TileHeader& h = view.mesh.header;
    return Vec3(h.bmin[0] + static_cast<f32>(v[0]) * h.cs,
                h.bmin[1] + static_cast<f32>(v[1]) * h.ch,
                h.bmin[2] + static_cast<f32>(v[2]) * h.cs);
  }

  // The field that says what is solid in the column holding (x, z): the field of the tile whose
  // square the point is in, else the start tile's own, whose border reaches a little past its
  // square. Null when neither covers it, which every caller reads as solid.
  const TileHeights* field_at(f32 x, f32 z, u32& column) const noexcept {
    const TileView* owner = view_at(x, z);
    const TileHeights* candidates[2] = {owner != nullptr ? owner->heights : nullptr,
                                        views[start].heights};
    for (const TileHeights* field : candidates) {
      if (field == nullptr || !field->built) continue;
      const i32 ix = floor_to_int((x - field->origin.x) / field->cell_size);
      const i32 iz = floor_to_int((z - field->origin.z) / field->cell_size);
      if (ix < 0 || iz < 0 || ix >= static_cast<i32>(field->width) ||
          iz >= static_cast<i32>(field->depth))
        continue;
      column = static_cast<u32>(iz) * field->width + static_cast<u32>(ix);
      return field;
    }
    return nullptr;
  }

  // True when the cylinder of the agent's radius about (x, z), from `lo` to `hi`, is free of
  // every solid span. Every cell the disc reaches into is read, and the cell its axis stands in
  // whatever the radius, so a mover of no width still meets the wall it is in. That cell is known
  // by its index and not by a distance of zero, which rounding can miss for a point on a cell's
  // line. A wall is at least a cell thick here and the callers step half a cell, so none slips
  // between two samples. An unknown column is not free.
  bool cylinder_clear(f32 x, f32 z, f32 lo, f32 hi) noexcept {
    const TileHeights& frame = *views[start].heights;
    const i32 i0 = floor_to_int((x - radius - frame.origin.x) / cs);
    const i32 i1 = floor_to_int((x + radius - frame.origin.x) / cs);
    const i32 j0 = floor_to_int((z - radius - frame.origin.z) / cs);
    const i32 j1 = floor_to_int((z + radius - frame.origin.z) / cs);
    const i32 own_i = floor_to_int((x - frame.origin.x) / cs);
    const i32 own_j = floor_to_int((z - frame.origin.z) / cs);
    const f32 r2 = radius * radius;
    for (i32 j = j0; j <= j1; ++j) {
      const f32 cell_z0 = frame.origin.z + static_cast<f32>(j) * cs;
      const f32 dz = z < cell_z0 ? cell_z0 - z : (z > cell_z0 + cs ? z - (cell_z0 + cs) : 0.0f);
      for (i32 i = i0; i <= i1; ++i) {
        const f32 cell_x0 = frame.origin.x + static_cast<f32>(i) * cs;
        const f32 dx = x < cell_x0 ? cell_x0 - x : (x > cell_x0 + cs ? x - (cell_x0 + cs) : 0.0f);
        const bool own = i == own_i && j == own_j;
        if (!own && !(dx * dx + dz * dz < r2)) continue;
        u32 column = 0;
        const TileHeights* field = field_at(cell_x0 + cs * 0.5f, cell_z0 + cs * 0.5f, column);
        if (field == nullptr) {
          met_unknown = true;
          return false;
        }
        if (field->column_first.empty()) continue;
        const u32 first = field->column_first[column];
        const u32 last = field->column_first[column + 1];
        for (u32 s = first; s < last; ++s) {
          const f32 bottom =
              field->origin.y + static_cast<f32>(field->spans[s * 2]) * field->cell_height;
          const f32 top =
              field->origin.y + static_cast<f32>(field->spans[s * 2 + 1]) * field->cell_height;
          if (top > lo + k_span_eps && bottom < hi - k_span_eps) return false;
        }
      }
    }
    return true;
  }

  // The floors in the column at (x, z) whose tops lie in [lo, hi] with the agent's height free
  // above them, highest first: at most `capacity` of them. A floor is a span's top.
  u32 floors_at(f32 x, f32 z, f32 lo, f32 hi, f32* out, u32 capacity) const noexcept {
    u32 column = 0;
    const TileHeights* field = field_at(x, z, column);
    if (field == nullptr || field->column_first.empty()) return 0;
    const u32 first = field->column_first[column];
    const u32 last = field->column_first[column + 1];
    u32 count = 0;
    for (u32 s = last; s > first && count < capacity; --s) {
      const u32 at = s - 1;
      const f32 top =
          field->origin.y + static_cast<f32>(field->spans[at * 2 + 1]) * field->cell_height;
      if (top > hi || top < lo) continue;
      if (at + 1 < last) {
        const f32 above =
            field->origin.y + static_cast<f32>(field->spans[(at + 1) * 2]) * field->cell_height;
        if (above - top < height - k_span_eps) continue;
      }
      out[count++] = top;
    }
    return count;
  }

  bool in_polygon(const TileView& view, u32 poly, f32 x, f32 z) const noexcept {
    const f32* b = &view.box[poly * 6];
    if (x < b[0] || x > b[2] || z < b[1] || z > b[3]) return false;
    const u32 nvp = view.mesh.header.nvp;
    const u16* p = &view.mesh.polys[poly * 2 * nvp];
    const u32 n = view.corners[poly];
    // Crossing number. A point exactly on an edge may fall either side; every caller that needs
    // an end firmly on the mesh steps it a cell inside first.
    bool inside = false;
    for (u32 i = 0, j = n - 1; i < n; j = i++) {
      const Vec3 a = vertex(view, p[i]);
      const Vec3 c = vertex(view, p[j]);
      if ((a.z > z) != (c.z > z) && x < (c.x - a.x) * (z - a.z) / (c.z - a.z) + a.x)
        inside = !inside;
    }
    return inside;
  }

  // The walkable polygon of `view` under (x, z) whose own heights are within a climb of `y`.
  bool polygon_at(const TileView& view, f32 x, f32 z, f32 y, u32& poly) const noexcept {
    const f32 slack = climb + ch;
    const u32 count = view.mesh.header.poly_count;
    for (u32 i = 0; i < count; ++i) {
      const f32* b = &view.box[i * 6];
      if (y < b[4] - slack || y > b[5] + slack) continue;
      if (!in_polygon(view, i, x, z)) continue;
      poly = i;
      return true;
    }
    return false;
  }

  // A drop: level from the start to above the landing, then straight down onto it. Both legs are
  // swept at the full radius, from a climb above the feet (what the legs step over) to the head.
  bool drop_clear(Vec3 from, Vec3 to, f32 dx, f32 dz, f32 distance) noexcept {
    const f32 step = cs * 0.5f;
    const u32 n = static_cast<u32>(std::ceil(distance / step));
    for (u32 k = 0; k <= n; ++k) {
      const f32 d = k == n ? distance : static_cast<f32>(k) * step;
      if (!cylinder_clear(from.x + dx * d, from.z + dz * d, from.y + climb, from.y + height))
        return false;
    }
    return cylinder_clear(to.x, to.z, to.y + climb, from.y + height);
  }

  // Where the ground ends under the line from `from` to `to`: `takeoff` is how far out from the
  // start the floor runs unbroken within a climb of the start's height, `landing` how far out the
  // floor within a climb of the landing's height begins and then runs unbroken to the end. The
  // two are the **lips** as the kept voxels show them. A link's ends are not the lips: the tile
  // builder erodes the walkable area by the agent's radius, so each end stands a setback behind
  // its lip (`mesh_setback`), and what a mover has to clear is the air between the lips, not the
  // length between the ends.
  //
  // `takeoff >= landing` means the line never leaves the ground: the two ends are one walk,
  // parted only by the band the erosion took beside a step or a kerb, and there is nothing to
  // jump. Otherwise `gap` is the air, with a cell added for the rasterizer, which marks every
  // cell a face touches, so the two lips together read about a cell nearer than they are. Along
  // the grid's axes the figure is good to a cell either way. On a diagonal a touched cell reaches
  // up to its own diagonal past the face, at both lips, so the air can read up to
  // 2 * sqrt(2) - 0.5 = 2.33 cells narrower than it is, and a gap that much over a limit can pass.
  struct Lips {
    f32 takeoff = 0.0f;
    f32 landing = 0.0f;
    f32 gap = 0.0f;
    bool apart = false;
  };

  Lips find_lips(Vec3 from, Vec3 to, f32 dx, f32 dz, f32 distance) const noexcept {
    const f32 step = cs * 0.5f;
    const u32 n = static_cast<u32>(std::ceil(distance / step));
    const f32 slack = climb + k_span_eps;
    auto along = [&](u32 k) { return k == n ? distance : static_cast<f32>(k) * step; };
    auto floor_near = [&](u32 k, f32 y) {
      const f32 d = along(k);
      f32 floor_y[1];
      return floors_at(from.x + dx * d, from.z + dz * d, y - slack, y + slack, floor_y, 1) != 0;
    };
    u32 last_under = 0;  // the start stands on a floor by construction
    while (last_under < n && floor_near(last_under + 1, from.y))
      ++last_under;
    u32 first_over = n;  // and so does the landing
    while (first_over > 0 && floor_near(first_over - 1, to.y))
      --first_over;
    Lips lips;
    lips.takeoff = along(last_under);
    lips.landing = along(first_over);
    lips.apart = last_under < first_over;
    if (lips.apart) lips.gap = lips.landing - lips.takeoff + (cs - step);
    return lips;
  }

  // A jump: a run from the start to its lip, the parabola from lip to lip at the mover's takeoff
  // speed, and a run from the far lip to the end. False when the far lip is higher than the jump
  // goes, the air between the lips is wider than the mover's limit or than its run can carry
  // the arc, or anything solid is in the way. `back` flies the same gap the other way.
  //
  // The body is swept from the feet to the head. On the two runs, and within a radius of either
  // lip, the feet are taken a climb higher, because there the legs are on ground whose own
  // roughness the mesh has accepted; in the air between there is no stepping over anything, and
  // a bar the feet would clip refuses the link.
  //
  // Each sample is tested from the lowest to the highest the body stands anywhere within a step of
  // it, the arc's top included. Over a narrow gap the arc climbs steeply: tested at the samples'
  // own heights alone, a fast jump's head passes a slab between one sample and the next.
  bool jump_clear(Vec3 from, Vec3 to, f32 dx, f32 dz, f32 distance, const Lips& lips,
                  bool back) noexcept {
    const f32 v0 = params.jump_speed;
    const f32 g = params.gravity;
    const f32 y_off = back ? to.y : from.y;  // the height the arc leaves from
    const f32 y_on = back ? from.y : to.y;   // and the height it comes down on
    const f32 under_root = v0 * v0 - 2.0f * g * (y_on - y_off);
    if (!(under_root >= 0.0f)) return false;  // higher than the jump goes
    const f32 air_time = (v0 + std::sqrt(under_root)) / g;
    if (!(air_time > 0.0f)) return false;
    if (params.max_jump_distance > 0.0f && lips.gap > params.max_jump_distance + k_span_eps)
      return false;
    if (lips.gap / air_time > params.run_speed + 1.0e-4f) return false;

    const f32 step = cs * 0.5f;
    const f32 span = lips.landing - lips.takeoff;
    // Where the feet are at `d` along the line: the run, the arc from the lip it left, the run.
    auto feet_at = [&](f32 d) -> f32 {
      if (d <= lips.takeoff) return from.y;
      if (d >= lips.landing) return to.y;
      const f32 f = (back ? lips.landing - d : d - lips.takeoff) / span;
      const f32 t = air_time * f;
      return y_off + v0 * t - 0.5f * g * t * t;
    };
    // The arc's top, v0 / g seconds after the takeoff, and where along the line it is.
    const f32 top_y = y_off + v0 * v0 / (2.0f * g);
    const f32 top_out = span * (v0 / g / air_time);
    const f32 top_d = back ? lips.landing - top_out : lips.takeoff + top_out;

    const u32 n = static_cast<u32>(std::ceil(distance / step));
    for (u32 k = 0; k <= n; ++k) {
      const f32 d = k == n ? distance : static_cast<f32>(k) * step;
      const f32 here = feet_at(d);
      const f32 before = feet_at(d - step);
      const f32 after = feet_at(d + step);
      const f32 low = min_f(here, min_f(before, after));
      f32 high = max_f(here, max_f(before, after));
      if (top_d > d - step && top_d < d + step) high = max_f(high, top_y);
      const bool in_the_air = d - lips.takeoff > radius && lips.landing - d > radius;
      const f32 lo = in_the_air ? low : low + climb;
      if (!cylinder_clear(from.x + dx * d, from.z + dz * d, lo, high + height)) return false;
    }
    return true;
  }
};

struct Sample {
  JumpLink link;
  bool found = false;
};

bool same_stretch(const JumpLink& a, const JumpLink& b, f32 climb) noexcept {
  return a.kind == b.kind && a.bidirectional == b.bidirectional && a.end_tile == b.end_tile &&
         std::abs(a.end.y - b.end.y) <= climb;
}

i64 distance2_cm(Vec3 a, Vec3 b) noexcept {
  const i64 dx = to_cm(a.x) - to_cm(b.x);
  const i64 dy = to_cm(a.y) - to_cm(b.y);
  const i64 dz = to_cm(a.z) - to_cm(b.z);
  return dx * dx + dy * dy + dz * dz;
}

// True when `b` is `a` again within `spacing`: the same ends, or for two both-way links the same
// ends swapped.
bool near_links(const JumpLink& a, const JumpLink& b, f32 spacing, bool mirrored_only) noexcept {
  if (a.kind != b.kind) return false;
  const i64 limit = to_cm(spacing) * to_cm(spacing);
  if (!mirrored_only && distance2_cm(a.start, b.start) < limit &&
      distance2_cm(a.end, b.end) < limit)
    return true;
  return a.bidirectional && b.bidirectional && distance2_cm(a.start, b.end) < limit &&
         distance2_cm(a.end, b.start) < limit;
}

bool same_build(const detail::TileHeader& a, const detail::TileHeader& b) noexcept {
  return a.cs == b.cs && a.ch == b.ch && a.walkable_height == b.walkable_height &&
         a.walkable_radius == b.walkable_radius && a.walkable_climb == b.walkable_climb &&
         a.grid_tile_size == b.grid_tile_size && a.grid_origin[0] == b.grid_origin[0] &&
         a.grid_origin[1] == b.grid_origin[1] && a.grid_origin[2] == b.grid_origin[2];
}

}  // namespace

const char* jump_link_kind_name(JumpLinkKind kind) noexcept {
  switch (kind) {
    case JumpLinkKind::Drop: return "Drop";
    case JumpLinkKind::Jump: return "Jump";
  }
  return "Unknown";
}

bool validate(const JumpLinkParams& params) noexcept {
  if (!(params.jump_speed > 0.0f) || !(params.gravity > 0.0f) || !(params.run_speed > 0.0f))
    return false;
  if (!(params.max_drop_height >= 0.0f) || !(params.drop_reach >= 0.0f)) return false;
  if (!(params.max_jump_distance >= 0.0f)) return false;
  // A step under a millimetre or a spacing past a thousand kilometres is a mistake, and either
  // would overflow the integers they are counted in. How far out the search goes depends on the
  // tile's cells too, and `find_jump_links` bounds it (`k_max_search_cells`).
  if (!(params.sample_step >= 1.0e-3f) || !(params.link_spacing >= 0.0f)) return false;
  // A flight whose height is not a finite number would be compared with nothing and read as
  // clear, so the takeoff speed and the gravity are bounded where every arc still is one.
  if (!(params.jump_speed < 1.0e3f) || !(params.gravity >= 1.0e-3f)) return false;
  return params.max_drop_height < 1.0e3f && params.run_speed < 1.0e3f &&
         params.link_spacing < k_max_spacing;
}

// How far behind a real lip a mesh edge stands, from the tile's own numbers: `build_tile` erodes
// the walkable area by the agent's radius rounded up to whole cells (its `walkableRadius`), and
// its ledge filter takes the lip's own cell as well. The one place the setback is computed; a
// link's ends are inside the mesh, so every physical limit is reached this much later on each
// side. Contour simplification moves an edge by a further cell or so either way, which is why
// the lips themselves are read from the voxels (`find_lips`) and this only bounds the search and
// places a drop's landing.
f32 mesh_setback(f32 agent_radius, f32 cell_size) noexcept {
  return (std::ceil(agent_radius / cell_size) + 1.0f) * cell_size;
}

f32 jump_reach(const JumpLinkParams& params) noexcept {
  const f32 by_arc = params.run_speed * (2.0f * params.jump_speed / params.gravity);
  return params.max_jump_distance > 0.0f ? min_f(by_arc, params.max_jump_distance) : by_arc;
}

OffMeshLink to_off_mesh_link(const JumpLink& link, f32 radius) noexcept {
  OffMeshLink out;
  out.start = link.start;
  out.end = link.end;
  out.radius = radius;
  out.flags = k_flag_jump;
  out.area = Area::Jump;
  out.bidirectional = link.bidirectional;
  return out;
}

Status find_jump_links(const JumpLinkParams& params, TileCoord start,
                       std::span<const JumpLinkTile> tiles, Vector<JumpLink>& out,
                       JumpLinkStats* stats) {
  out.clear();
  if (stats != nullptr) *stats = JumpLinkStats{};
  if (!validate(params)) return Status::InvalidArgument;

  Finder finder{params, {}, 0, {}, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, {}, false};

  // --- the tiles, in tile order, so nothing below can depend on the order they were handed in
  const JumpLinkTile* start_tile = nullptr;
  for (const JumpLinkTile& tile : tiles) {
    if (tile.mesh == nullptr) return Status::InvalidArgument;
    // A tile with no geometry has no bytes and so no coordinate of its own; its heights carry it.
    const bool has_mesh = !tile.mesh->empty();
    if (!has_mesh && (tile.heights == nullptr || !tile.heights->built))
      return Status::InvalidArgument;
    const TileCoord coord = has_mesh ? tile.mesh->coord() : tile.heights->coord;
    if (tile.heights != nullptr && tile.heights->built && tile.heights->coord != coord)
      return Status::InvalidArgument;
    if (coord == start) start_tile = &tile;
  }
  if (start_tile == nullptr) return Status::NotFound;
  if (start_tile->heights == nullptr || !start_tile->heights->built) return Status::InvalidArgument;
  if (start_tile->mesh->empty() || !start_tile->mesh->walkable()) return Status::Ok;

  finder.views.reserve(static_cast<u32>(tiles.size()));
  for (const JumpLinkTile& tile : tiles) {
    TileView view;
    view.data = tile.mesh;
    view.heights = tile.heights;
    if (tile.mesh->empty()) {
      view.coord = tile.heights->coord;
    } else {
      if (!detail::decode_tile(tile.mesh->bytes(), view.mesh)) return Status::InvalidArgument;
      view.coord = tile.mesh->coord();
    }
    for (const TileView& other : finder.views) {
      if (other.coord == view.coord) return Status::InvalidArgument;
    }
    // Insertion by tile key: nine tiles at most in any sensible call.
    u32 at = finder.views.size();
    finder.views.push_back(std::move(view));
    while (at > 0 && tile_key(finder.views[at].coord) < tile_key(finder.views[at - 1].coord)) {
      std::swap(finder.views[at], finder.views[at - 1]);
      --at;
    }
  }
  for (u32 i = 0; i < finder.views.size(); ++i) {
    if (finder.views[i].coord == start) finder.start = i;
  }

  const detail::TileHeader& head = finder.views[finder.start].mesh.header;
  for (TileView& view : finder.views) {
    const detail::TileHeader& h = view.mesh.header;
    if (!view.data->empty() && !same_build(h, head)) return Status::InvalidArgument;
    if (view.heights != nullptr && view.heights->built &&
        (view.heights->cell_size != head.cs || view.heights->cell_height != head.ch))
      return Status::InvalidArgument;
    const u32 nvp = h.nvp;
    view.box.resize(h.poly_count * 6);
    view.corners.resize(h.poly_count);
    for (u32 i = 0; i < h.poly_count; ++i) {
      const u16* p = &view.mesh.polys[i * 2 * nvp];
      u32 n = 0;
      f32* b = &view.box[i * 6];
      b[0] = b[1] = b[4] = 3.4e38f;
      b[2] = b[3] = b[5] = -3.4e38f;
      while (n < nvp && p[n] != k_no_vertex) {
        const Vec3 v = finder.vertex(view, p[n]);
        b[0] = min_f(b[0], v.x);
        b[1] = min_f(b[1], v.z);
        b[2] = max_f(b[2], v.x);
        b[3] = max_f(b[3], v.z);
        b[4] = min_f(b[4], v.y);
        b[5] = max_f(b[5], v.y);
        ++n;
      }
      view.corners[i] = static_cast<u8>(n);
    }
  }

  finder.grid_origin = Vec3(head.grid_origin[0], head.grid_origin[1], head.grid_origin[2]);
  finder.tile_size = head.grid_tile_size;
  finder.cs = head.cs;
  finder.ch = head.ch;
  finder.radius = head.walkable_radius;
  finder.height = head.walkable_height;
  finder.climb = head.walkable_climb;

  const TileView& home = finder.views[finder.start];
  const f32 cs = finder.cs;
  const f32 climb = finder.climb;
  const f32 slack = climb + finder.ch;

  // How far out a landing can be. Both limits are physical — a drop's reach out from its lip,
  // a jump's air from lip to lip — and the ends stand a setback behind the lips, so the search
  // goes that much farther on each side. The longest jump is the one that ends
  // `max_drop_height` lower.
  const f32 setback = mesh_setback(finder.radius, cs);
  const f32 v0 = params.jump_speed;
  const f32 longest_air =
      (v0 + std::sqrt(v0 * v0 + 2.0f * params.gravity * params.max_drop_height)) / params.gravity;
  f32 widest_gap = params.run_speed * longest_air;
  if (params.max_jump_distance > 0.0f) widest_gap = min_f(widest_gap, params.max_jump_distance);
  const f32 drop_limit = setback + params.drop_reach;
  const f32 search = 2.0f * setback + max_f(params.drop_reach, widest_gap);
  const f32 search_cells = std::floor(search / cs);
  if (!(search_cells < k_max_search_cells)) return Status::InvalidArgument;
  const u32 last_step = static_cast<u32>(search_cells);

  Vector<Sample> samples;
  Vector<JumpLink> kept;
  const u32 nvp = head.nvp;

  for (u32 poly = 0; poly < head.poly_count; ++poly) {
    const u16* p = &home.mesh.polys[poly * 2 * nvp];
    const u32 corners = home.corners[poly];
    if (corners < 3) continue;
    Vec3 centre(0.0f, 0.0f, 0.0f);
    for (u32 j = 0; j < corners; ++j)
      centre = centre + finder.vertex(home, p[j]);
    centre = centre / static_cast<f32>(corners);

    for (u32 edge = 0; edge < corners; ++edge) {
      if (p[nvp + edge] != k_no_neighbour) continue;  // a neighbour, or a tile border's portal
      const Vec3 a = finder.vertex(home, p[edge]);
      const Vec3 b = finder.vertex(home, p[(edge + 1) % corners]);
      const f32 ex = b.x - a.x;
      const f32 ez = b.z - a.z;
      const f32 length = std::sqrt(ex * ex + ez * ez);
      if (!(length > 0.0f)) continue;
      finder.stats.open_edges += 1;

      // Outward: the perpendicular that points away from the polygon's middle.
      f32 nx = ez / length;
      f32 nz = -ex / length;
      const f32 mid_x = (a.x + b.x) * 0.5f;
      const f32 mid_z = (a.z + b.z) * 0.5f;
      if (nx * (mid_x - centre.x) + nz * (mid_z - centre.z) < 0.0f) {
        nx = -nx;
        nz = -nz;
      }

      const u32 count = length < params.sample_step
                            ? 1u
                            : static_cast<u32>(std::floor(length / params.sample_step));
      samples.clear();
      samples.resize(count);
      for (u32 k = 0; k < count; ++k) {
        finder.stats.samples += 1;
        const f32 t = (static_cast<f32>(k) + 0.5f) / static_cast<f32>(count);
        // One cell in from the edge, so the end stands on the polygon and not on its rim.
        const f32 sx = a.x + ex * t - nx * cs;
        const f32 sz = a.z + ez * t - nz * cs;
        if (!finder.in_polygon(home, poly, sx, sz)) continue;
        const f32* box = &home.box[poly * 6];
        f32 floor_y[1];
        if (finder.floors_at(sx, sz, box[4] - slack, box[5] + slack, floor_y, 1) == 0) continue;
        const Vec3 from(sx, floor_y[0], sz);

        for (u32 step = 2; step <= last_step && !samples[k].found; ++step) {
          const f32 distance = static_cast<f32>(step + 1) * cs;  // from the inset start
          const f32 lx = sx + nx * distance;
          const f32 lz = sz + nz * distance;
          const TileView* there = finder.view_at(lx, lz);
          if (there == nullptr || there->mesh.header.poly_count == 0) continue;
          u32 column = 0;
          if (finder.field_at(lx, lz, column) == nullptr) {
            // Ground may be there, but nobody handed over what stands on it or over it.
            finder.stats.unknown_columns += 1;
            continue;
          }
          // Every floor of the column in reach, highest first, however many storeys there are.
          const f32 lowest = from.y - params.max_drop_height - k_span_eps;
          f32 highest = from.y + climb + k_span_eps;
          while (!samples[k].found && finder.floors_at(lx, lz, lowest, highest, floor_y, 1) != 0) {
            highest = floor_y[0] - finder.ch * 0.5f;  // the next is a cell or more under this one
            u32 landing_poly = 0;
            if (!finder.polygon_at(*there, lx, lz, floor_y[0], landing_poly)) continue;
            // The start's own polygon again is the ground the ray has not left yet.
            if (there == &home && landing_poly == poly) continue;
            const Vec3 to(lx, floor_y[0], lz);
            const f32 fall = from.y - to.y;
            finder.stats.landings_tested += 1;
            finder.met_unknown = false;

            JumpLink link;
            bool ok = false;
            const Finder::Lips lips = finder.find_lips(from, to, nx, nz, distance);
            // A drop lands where the mesh first lets an agent stand at the foot of the face,
            // which is a setback out from it; its reach is measured from the lip it steps off.
            if (fall > climb && distance - lips.takeoff <= drop_limit + k_span_eps &&
                finder.drop_clear(from, to, nx, nz, distance)) {
              link.kind = JumpLinkKind::Drop;
              link.bidirectional = false;
              ok = true;
            } else if (lips.apart && finder.jump_clear(from, to, nx, nz, distance, lips, false)) {
              link.kind = JumpLinkKind::Jump;
              // Both ways when the way back is a jump the mover can make: no more than a climb
              // higher, and its own arc — a different parabola when the lips differ in height —
              // as clear.
              link.bidirectional =
                  fall <= climb && finder.jump_clear(from, to, nx, nz, distance, lips, true);
              ok = true;
            }
            if (!ok) {
              finder.stats.blocked += 1;
              if (finder.met_unknown) finder.stats.unknown_columns += 1;
              continue;
            }
            link.start = Vec3(round_cm(from.x), round_cm(from.y), round_cm(from.z));
            link.end = Vec3(round_cm(to.x), round_cm(to.y), round_cm(to.z));
            link.start_tile = start;
            link.end_tile = there->coord;
            link.poly = poly;
            link.edge = static_cast<u8>(edge);
            samples[k].link = link;
            samples[k].found = true;
          }
        }
      }

      // --- neighbouring samples that agree are one stretch, and its middle sample is the link
      u32 k = 0;
      while (k < count) {
        if (!samples[k].found) {
          ++k;
          continue;
        }
        u32 end = k + 1;
        while (end < count && samples[end].found &&
               same_stretch(samples[end - 1].link, samples[end].link, climb))
          ++end;
        finder.stats.stretches += 1;
        const JumpLink& link = samples[k + (end - k) / 2].link;
        bool merged = false;
        for (const JumpLink& other : kept) {
          if (near_links(other, link, params.link_spacing, false)) {
            merged = true;
            break;
          }
        }
        if (merged) {
          finder.stats.merged += 1;
        } else {
          kept.push_back(link);
          if (link.kind == JumpLinkKind::Drop)
            finder.stats.drops += 1;
          else
            finder.stats.jumps += 1;
        }
        k = end;
      }
    }
  }

  out = std::move(kept);
  if (stats != nullptr) *stats = finder.stats;
  return Status::Ok;
}

// --- JumpLinkSet --------------------------------------------------------------------------

JumpLinkReport JumpLinkSet::add(NavMesh& mesh, RegionGraph* graph, std::span<const JumpLink> links,
                                f32 radius, f32 mirror_distance) {
  JumpLinkReport report;
  // The caller's own number, which no `validate` has seen: bounded before it is counted in
  // centimetres. Negative or not a number finds no mirror.
  const f32 within = mirror_distance >= 0.0f ? min_f(mirror_distance, k_max_spacing) : 0.0f;
  for (usize i = 0; i < links.size(); ++i) {
    const JumpLink& link = links[i];
    bool mirrored = false;
    if (link.bidirectional) {
      for (const Entry& entry : entries_) {
        if (near_links(entry.link, link, within, true)) {
          mirrored = true;
          break;
        }
      }
    }
    if (mirrored) {
      report.mirrored += 1;
      continue;
    }
    OffMeshLinkId id;
    const Status status = mesh.add_off_mesh_link(to_off_mesh_link(link, radius), id);
    if (status != Status::Ok) {
      // Full, or the mesh refused: this link and the rest of the list are dropped, in the list's
      // order, and nothing already added moves to make room.
      report.dropped = static_cast<u32>(links.size() - i);
      report.cap_reached = status == Status::LimitReached;
      ENGINE_LOG_WARN(log_nav, "jump links dropped: the mesh took no more",
                      log::field("status", status_name(status)),
                      log::field("added", static_cast<i64>(report.added)),
                      log::field("dropped", static_cast<i64>(report.dropped)),
                      log::field("cap", static_cast<i64>(mesh.options().max_off_mesh_links)));
      break;
    }
    Entry entry;
    entry.link = link;
    entry.id = id;
    if (graph != nullptr && link.bidirectional) {
      graph->add_link(id.handle.to_u64(), link.start, link.end);
      entry.in_graph = true;
      report.in_graph += 1;
    }
    entries_.push_back(entry);
    report.added += 1;
  }
  return report;
}

u32 JumpLinkSet::remove_tile(NavMesh& mesh, RegionGraph* graph, TileCoord coord) {
  u32 removed = 0;
  u32 write = 0;
  for (u32 read = 0; read < entries_.size(); ++read) {
    const Entry& entry = entries_[read];
    if (entry.link.start_tile == coord || entry.link.end_tile == coord) {
      mesh.remove_off_mesh_link(entry.id);
      if (graph != nullptr && entry.in_graph) graph->remove_link(entry.id.handle.to_u64());
      ++removed;
      continue;
    }
    if (write != read) entries_[write] = entries_[read];
    ++write;
  }
  entries_.resize(write);
  return removed;
}

u32 JumpLinkSet::clear(NavMesh& mesh, RegionGraph* graph) {
  const u32 removed = entries_.size();
  for (const Entry& entry : entries_) {
    mesh.remove_off_mesh_link(entry.id);
    if (graph != nullptr && entry.in_graph) graph->remove_link(entry.id.handle.to_u64());
  }
  entries_.clear();
  return removed;
}

u32 JumpLinkSet::count_touching(TileCoord coord) const noexcept {
  u32 count = 0;
  for (const Entry& entry : entries_) {
    if (entry.link.start_tile == coord || entry.link.end_tile == coord) ++count;
  }
  return count;
}

}  // namespace engine::nav
