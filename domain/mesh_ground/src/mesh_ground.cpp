#include <domain/mesh_ground/mesh_ground.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

// The units (docs/subsystems/mesh_ground.md, "The edge rule"). A corner is a whole number of
// **steps** from the ground's origin, at most 2^24 of them; a query's point is a whole number of
// millimetres. A thousandth of a step measures both exactly: a corner is 1000 times its steps, a
// point its millimetres times the steps in a metre. So an edge function, two products of an edge in
// steps (2^25 at most) and a corner to the point in thousandths (1000 * 2^25, and a step), is under
// 2.3e18 whichever way it falls, and an i64 holds it with room for four.

namespace engine::mesh_ground {
namespace {

constexpr i64 k_mm_per_metre = 1000;

// The quotient rounded down, for `b` above 0. C++ rounds towards zero, which would lay the cells
// either side of the origin on top of each other.
constexpr i64 floor_div(i64 a, i64 b) noexcept { return a / b - ((a % b != 0 && a < 0) ? 1 : 0); }

constexpr i64 magnitude(i64 v) noexcept { return v < 0 ? -v : v; }

bool finite(Vec3 v) noexcept {
  return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

std::string named(usize mesh) { return "ground mesh " + std::to_string(mesh); }

// A position turned and scaled, from where the mesh's origin stands (`from`): f64 throughout.
DVec3 place(const GroundMesh& mesh, DVec3 from, Vec3 p) noexcept {
  const DVec3 x{mesh.linear.c[0]}, y{mesh.linear.c[1]}, z{mesh.linear.c[2]};
  return from +
         (x * static_cast<f64>(p.x) + y * static_cast<f64>(p.y) + z * static_cast<f64>(p.z));
}

// The nearest whole step, halves up.
i64 nearest(f64 steps) noexcept { return static_cast<i64>(std::floor(steps + 0.5)); }

// A stored coordinate back in steps, exact: a whole number of them divided by a power of two.
i64 to_steps(f32 metres, f32 steps) noexcept { return static_cast<i64>(metres * steps); }

// The steps a triangle's footprint covers, one more on every side: the box a query must be in, and
// what decides the cells a triangle is listed in, so no cell misses one a query in it would meet.
struct Box {
  i64 low_x, high_x, low_z, high_z;
};
Box box_of(const GroundTriangle& t, f32 steps) noexcept {
  const f32 low_x = std::min(std::min(t.x[0], t.x[1]), t.x[2]);
  const f32 high_x = std::max(std::max(t.x[0], t.x[1]), t.x[2]);
  const f32 low_z = std::min(std::min(t.z[0], t.z[1]), t.z[2]);
  const f32 high_z = std::max(std::max(t.z[0], t.z[1]), t.z[2]);
  return {to_steps(low_x, steps) - 1, to_steps(high_x, steps) + 1, to_steps(low_z, steps) - 1,
          to_steps(high_z, steps) + 1};
}

// The cells a box touches, counted from the ground's origin.
struct CellSpan {
  i64 low_x, high_x, low_z, high_z;
  u64 count() const noexcept {
    return static_cast<u64>(high_x - low_x + 1) * static_cast<u64>(high_z - low_z + 1);
  }
};
CellSpan cells_of(const Box& box, i64 steps_per_metre, i64 cell_mm) noexcept {
  const auto cell = [steps_per_metre, cell_mm](i64 steps) {
    return floor_div(floor_div(steps * k_mm_per_metre, steps_per_metre), cell_mm);
  };
  return {cell(box.low_x), cell(box.high_x), cell(box.low_z), cell(box.high_z)};
}

// Where a triangle covers the point (thousandths of a step), its height there, metres from the
// ground's origin. Covered: inside the box, and no further outside any edge than two roundings of
// one line can stand apart, which across the edge is a step along x or z and up to the square root
// of two of them on a diagonal.
bool surface_at(const GroundTriangle& t, f32 steps, i64 px, i64 pz, f64& y) noexcept {
  const Box box = box_of(t, steps);
  if (px < box.low_x * k_mm_per_metre || px > box.high_x * k_mm_per_metre ||
      pz < box.low_z * k_mm_per_metre || pz > box.high_z * k_mm_per_metre)
    return false;
  const i64 x[3] = {to_steps(t.x[0], steps), to_steps(t.x[1], steps), to_steps(t.x[2], steps)};
  const i64 z[3] = {to_steps(t.z[0], steps), to_steps(t.z[1], steps), to_steps(t.z[2], steps)};
  // edge[k], from corner k to the next: positive on the triangle's side, and a thousand times the
  // doubled area at the corner across from it, so it is that corner's weight. The three sum to a
  // thousand doubled areas at every point.
  i64 edge[3];
  for (u32 k = 0; k < 3; ++k) {
    const u32 next = k == 2 ? 0 : k + 1;
    const i64 dx = x[next] - x[k], dz = z[next] - z[k];
    edge[k] = dx * (pz - z[k] * k_mm_per_metre) - dz * (px - x[k] * k_mm_per_metre);
    if (edge[k] < -k_mm_per_metre * (magnitude(dx) + magnitude(dz))) return false;
  }
  const f64 whole = static_cast<f64>(edge[0] + edge[1] + edge[2]);
  const f64 y0 = static_cast<f64>(t.y[0]), y1 = static_cast<f64>(t.y[1]);
  const f64 y2 = static_cast<f64>(t.y[2]);
  const f64 at =
      y0 + (static_cast<f64>(edge[2]) * (y1 - y0) + static_cast<f64>(edge[0]) * (y2 - y0)) / whole;
  // Within the triangle's own heights: a point a step outside a steep one is on its edge, not on
  // the plane carried on past it.
  y = std::clamp(at, std::min(std::min(y0, y1), y2), std::max(std::max(y0, y1), y2));
  return true;
}

}  // namespace

bool MeshGround::build(std::span<const GroundMesh> meshes, const MeshGroundConfig& config,
                       std::string& error) {
  if (config.max_cells < k_least_cells || config.max_cells > k_most_cells) {
    error = "a mesh ground was given " + std::to_string(config.max_cells) +
            " cells at most, and takes from " + std::to_string(k_least_cells) + " to " +
            std::to_string(k_most_cells);
    return false;
  }

  // What is handed in, and the **anchor** every place is first measured from: the meshes' least
  // translation, in whole metres. Measured from there and not from the world's origin, a ground
  // moved by whole metres is the same numbers all the way down; and the least is the same whatever
  // the meshes' order.
  constexpr f64 k_far = std::numeric_limits<f64>::infinity();
  u64 count = 0;
  DVec3 least{k_far, k_far, k_far};
  for (usize m = 0; m < meshes.size(); ++m) {
    const GroundMesh& mesh = meshes[m];
    if (mesh.indices.size() % 3 != 0) {
      error = named(m) + " has " + std::to_string(mesh.indices.size()) +
              " indices, which is not three a triangle";
      return false;
    }
    if (!world_cell_valid(mesh.translation)) {
      error = named(m) +
              " stands at no place in the world: its translation is not finite, or too far";
      return false;
    }
    if (!finite(mesh.linear.c[0]) || !finite(mesh.linear.c[1]) || !finite(mesh.linear.c[2])) {
      error = named(m) + " is turned or scaled by a number that is not finite";
      return false;
    }
    if (mesh.indices.empty()) continue;
    count += mesh.indices.size() / 3;
    least.x = std::min(least.x, mesh.translation.x);
    least.y = std::min(least.y, mesh.translation.y);
    least.z = std::min(least.z, mesh.translation.z);
  }
  if (count > k_most_triangles) {
    error = "a mesh ground of " + std::to_string(count) + " triangles is more than the " +
            std::to_string(k_most_triangles) + " one ground holds: build it as several";
    return false;
  }
  MeshGround made;
  if (count == 0) {
    *this = std::move(made);
    return true;
  }
  const WorldPos anchor{std::floor(least.x), std::floor(least.y), std::floor(least.z)};

  DVec3 low{k_far, k_far, k_far}, high{-k_far, -k_far, -k_far};
  for (usize m = 0; m < meshes.size(); ++m) {
    const GroundMesh& mesh = meshes[m];
    const DVec3 from = mesh.translation - anchor;
    for (usize i = 0; i < mesh.indices.size(); ++i) {
      const u32 at = mesh.indices[i];
      if (at >= mesh.positions.size()) {
        error = named(m) + ": index " + std::to_string(i) + " names position " +
                std::to_string(at) + ", and the mesh has " +
                std::to_string(mesh.positions.size());
        return false;
      }
      if (!finite(mesh.positions[at])) {
        error = named(m) + ": position " + std::to_string(at) + " is not finite";
        return false;
      }
      const DVec3 p = place(mesh, from, mesh.positions[at]);
      low = {std::min(low.x, p.x), std::min(low.y, p.y), std::min(low.z, p.z)};
      high = {std::max(high.x, p.x), std::max(high.y, p.y), std::max(high.z, p.z)};
    }
  }
  if (!world_cell_valid(anchor + low) || !world_cell_valid(anchor + high)) {
    error = "a mesh ground reaches past the farthest place in the world";
    return false;
  }

  // The origin, whole metres near the middle, and the steps: the finest power of two to the metre
  // that keeps every corner within 2^24 of them, so a float32 holds each exactly.
  const DVec3 middle{std::floor(0.5 * (low.x + high.x)), std::floor(0.5 * (low.y + high.y)),
                     std::floor(0.5 * (low.z + high.z))};
  const f64 reach = std::max(std::max(high.x - middle.x, middle.x - low.x),
                             std::max(high.z - middle.z, middle.z - low.z));
  if (reach > k_most_reach_m) {
    error = "a mesh ground reaches " + std::to_string(static_cast<i64>(std::ceil(reach))) +
            " m from its middle, and one ground reaches " +
            std::to_string(static_cast<i64>(k_most_reach_m)) + " m at most: build it as several";
    return false;
  }
  u32 exponent = 0;
  while (reach > static_cast<f64>(1u << exponent))
    ++exponent;
  made.steps_per_metre_ = 1u << (24u - exponent);
  made.origin_ = anchor + middle;
  made.origin_x_mm_ = static_cast<i64>(made.origin_.x) * k_mm_per_metre;
  made.origin_z_mm_ = static_cast<i64>(made.origin_.z) * k_mm_per_metre;

  // The triangles, on the grid of steps, those with a footprint alone.
  const i64 per_metre = static_cast<i64>(made.steps_per_metre_);
  const f64 steps = static_cast<f64>(made.steps_per_metre_);
  const f32 steps_f32 = static_cast<f32>(made.steps_per_metre_);
  made.triangles_.reserve(static_cast<u32>(count));
  constexpr i64 k_most = std::numeric_limits<i64>::max();
  Box all{k_most, -k_most, k_most, -k_most};
  u64 spans = 0;  // the sum of the footprints' longer sides, steps
  for (const GroundMesh& mesh : meshes) {
    const DVec3 from = mesh.translation - anchor;
    for (usize i = 0; i < mesh.indices.size(); i += 3) {
      i64 x[3], z[3];
      f32 y[3];
      for (u32 k = 0; k < 3; ++k) {
        const DVec3 p = place(mesh, from, mesh.positions[mesh.indices[i + k]]) - middle;
        x[k] = nearest(p.x * steps);
        z[k] = nearest(p.z * steps);
        y[k] = static_cast<f32>(p.y);
      }
      const i64 doubled = (x[1] - x[0]) * (z[2] - z[0]) - (z[1] - z[0]) * (x[2] - x[0]);
      i64 longest = 0;
      for (u32 k = 0; k < 3; ++k) {
        const u32 next = k == 2 ? 0 : k + 1;
        longest = std::max(longest, magnitude(x[next] - x[k]) + magnitude(z[next] - z[k]));
      }
      // No footprint: what three corners on one line can come to once each is rounded to a step
      // (mesh_ground.md, "What has no footprint").
      if (magnitude(doubled) <= longest + 4) {
        ++made.upright_;
        continue;
      }
      if (doubled < 0) {
        std::swap(x[1], x[2]);
        std::swap(z[1], z[2]);
        std::swap(y[1], y[2]);
      }
      GroundTriangle t;
      for (u32 k = 0; k < 3; ++k) {
        t.x[k] = static_cast<f32>(static_cast<f64>(x[k]) / steps);
        t.z[k] = static_cast<f32>(static_cast<f64>(z[k]) / steps);
        t.y[k] = y[k];
      }
      made.triangles_.push_back(t);
      const Box box = box_of(t, steps_f32);
      all.low_x = std::min(all.low_x, box.low_x);
      all.high_x = std::max(all.high_x, box.high_x);
      all.low_z = std::min(all.low_z, box.low_z);
      all.high_z = std::max(all.high_z, box.high_z);
      spans += static_cast<u64>(std::max(box.high_x - box.low_x, box.high_z - box.low_z) - 2);
    }
  }
  made.triangles_.shrink_to_fit();
  if (made.triangles_.empty()) {
    *this = std::move(made);
    return true;
  }

  // The cells (mesh_ground.md, "The index"): a side of the footprints' mean longer side, made
  // longer until neither the cells nor what they list is more than the triangles pay for. It ends:
  // cells as long as the ground are four at the most, and list a triangle four times at the most.
  const u64 kept = made.triangles_.size();
  const u64 most_cells = std::min<u64>(config.max_cells, std::max<u64>(k_least_cells, 2 * kept));
  const u64 divisor = kept * made.steps_per_metre_;
  const u64 spans_mm = spans * static_cast<u64>(k_mm_per_metre);  // times the steps in a metre
  i64 side_mm = static_cast<i64>((spans_mm + divisor - 1) / divisor);
  CellSpan grid{};
  u64 listed = 0;
  for (;;) {
    grid = cells_of(all, per_metre, side_mm);
    if (grid.count() > most_cells) {
      side_mm += side_mm / 4 + 1;
      continue;
    }
    listed = 0;
    for (const GroundTriangle& t : made.triangles_)
      listed += cells_of(box_of(t, steps_f32), per_metre, side_mm).count();
    if (listed <= 8 * kept + grid.count()) break;
    side_mm *= 2;
  }
  made.cell_mm_ = side_mm;
  made.first_cell_x_ = grid.low_x;
  made.first_cell_z_ = grid.low_z;
  made.cells_x_ = static_cast<u32>(grid.high_x - grid.low_x + 1);
  made.cells_z_ = static_cast<u32>(grid.high_z - grid.low_z + 1);
  made.low_x_mm_ = made.origin_x_mm_ + floor_div(all.low_x * k_mm_per_metre, per_metre);
  made.high_x_mm_ = made.origin_x_mm_ + floor_div(all.high_x * k_mm_per_metre, per_metre);
  made.low_z_mm_ = made.origin_z_mm_ + floor_div(all.low_z * k_mm_per_metre, per_metre);
  made.high_z_mm_ = made.origin_z_mm_ + floor_div(all.high_z * k_mm_per_metre, per_metre);

  // Compressed rows, in two passes over the triangles: each cell's count, summed to where the cell
  // ends, and then the triangles from the last to the first, each put before its cell's end — which
  // leaves the cell's start there, and the triangles in it ascending.
  const u32 cells = made.cells_x_ * made.cells_z_;
  made.offsets_.resize_exact(cells + 1);
  made.references_.resize_exact(static_cast<u32>(listed));
  const auto each_cell = [&](u32 triangle, auto&& visit) {
    const CellSpan span =
        cells_of(box_of(made.triangles_[triangle], steps_f32), per_metre, side_mm);
    for (i64 cz = span.low_z; cz <= span.high_z; ++cz) {
      for (i64 cx = span.low_x; cx <= span.high_x; ++cx)
        visit(static_cast<u32>((cz - grid.low_z) * static_cast<i64>(made.cells_x_) +
                               (cx - grid.low_x)));
    }
  };
  for (u32 t = 0; t < made.triangles_.size(); ++t)
    each_cell(t, [&](u32 cell) { ++made.offsets_[cell]; });
  u32 sum = 0;
  for (u32 cell = 0; cell < cells; ++cell) {
    sum += made.offsets_[cell];
    made.offsets_[cell] = sum;
  }
  made.offsets_[cells] = sum;
  for (u32 t = made.triangles_.size(); t-- > 0;)
    each_cell(t, [&](u32 cell) { made.references_[--made.offsets_[cell]] = t; });

  *this = std::move(made);
  return true;
}

bool MeshGround::height(i64 x_mm, i64 z_mm, f64& out) const noexcept {
  return height_below(x_mm, z_mm, std::numeric_limits<f64>::infinity(), out);
}

// Reads three arrays by index and writes locals: nothing here allocates, locks or changes a member.
bool MeshGround::height_below(i64 x_mm, i64 z_mm, f64 below_y, f64& out) const noexcept {
  // Before any subtraction, so a point anywhere an i64 names overflows nothing.
  if (x_mm < low_x_mm_ || x_mm > high_x_mm_ || z_mm < low_z_mm_ || z_mm > high_z_mm_) return false;
  const i64 local_x_mm = x_mm - origin_x_mm_, local_z_mm = z_mm - origin_z_mm_;
  const i64 cell_x = floor_div(local_x_mm, cell_mm_) - first_cell_x_;
  const i64 cell_z = floor_div(local_z_mm, cell_mm_) - first_cell_z_;
  const u32 cell = static_cast<u32>(cell_z * static_cast<i64>(cells_x_) + cell_x);
  const i64 px = local_x_mm * static_cast<i64>(steps_per_metre_);
  const i64 pz = local_z_mm * static_cast<i64>(steps_per_metre_);
  const f32 steps = static_cast<f32>(steps_per_metre_);
  bool found = false;
  f64 best = 0.0;
  const u32 end = offsets_[cell + 1];
  for (u32 r = offsets_[cell]; r < end; ++r) {
    f64 y = 0.0;
    if (!surface_at(triangles_[references_[r]], steps, px, pz, y)) continue;
    y += origin_.y;
    if (y <= below_y && (!found || y > best)) {
      best = y;
      found = true;
    }
  }
  if (found) out = best;
  return found;
}

u64 MeshGround::bytes() const noexcept {
  return sizeof(MeshGround) + u64{triangles_.capacity()} * sizeof(GroundTriangle) +
         (u64{offsets_.capacity()} + u64{references_.capacity()}) * sizeof(u32);
}

f64 GroundHeight::at(const void* context, i64 x_mm, i64 z_mm) noexcept {
  const GroundHeight& self = *static_cast<const GroundHeight*>(context);
  f64 y = 0.0;
  if (self.ground != nullptr && self.ground->height(x_mm, z_mm, y)) return y;
  return self.fallback != nullptr ? self.fallback(self.fallback_context, x_mm, z_mm)
                                  : self.fallback_y;
}

}  // namespace engine::mesh_ground
