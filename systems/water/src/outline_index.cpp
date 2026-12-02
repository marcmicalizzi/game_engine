// A body's outline bounded beside a live domain (roadmap W246; docs/subsystems/water_live.md,
// "Beside baked water"): the question whether a body is drawn at a place, which the live domain's
// host asks at every cell its rough footprint holds, and the index that lets a place far from the
// outline skip the outline's two walks over every edge with the same answer.
#include <systems/water/water.h>

#include <algorithm>
#include <cmath>
#include <span>

namespace engine::water {

OutlineIndex outline_index(const Body& body, f32 reach_m, f64 x0, f64 z0, f64 x1, f64 z1) {
  OutlineIndex out;
  const u32 n = static_cast<u32>(body.polygon.size());
  if (body.fill || body.grid || n < 3 || !(x1 > x0) || !(z1 > z0)) return out;
  f64 cell = k_outline_index_cell_m;
  while ((x1 - x0) / cell > 512.0 || (z1 - z0) / cell > 512.0)
    cell *= 2.0;
  out.x0 = x0;
  out.z0 = z0;
  out.cell_m = cell;
  out.nx = std::max(1u, static_cast<u32>(std::ceil((x1 - x0) / cell)));
  out.nz = std::max(1u, static_cast<u32>(std::ceil((z1 - z0) / cell)));
  out.near.resize(out.nx * out.nz, 0);
  const f64 cx = body.center.x;
  const f64 cz = body.center.z;
  const f64 ex = x0 + out.nx * cell;
  const f64 ez = z0 + out.nz * cell;
  // The slack: a metre, and four f32 steps at the grid's furthest place from the centre, since a
  // question is asked in f32 metres from the centre (the place, its pull towards the centre).
  const f64 furthest = std::max(std::max(std::fabs(x0 - cx), std::fabs(ex - cx)),
                                std::max(std::fabs(z0 - cz), std::fabs(ez - cz)));
  const f64 grow = static_cast<f64>(reach_m) + 1.0 + 4.0 * furthest * 1.1920928955078125e-7;
  // Every cell a box of the world touches, the box clipped to the grid.
  const auto mark = [&out, x0, z0, ex, ez, cell](f64 lo_x, f64 lo_z, f64 hi_x, f64 hi_z) {
    if (hi_x < x0 || lo_x > ex || hi_z < z0 || lo_z > ez) return;
    const auto at = [cell](f64 v, f64 origin, u32 count) {
      const f64 f = std::floor((v - origin) / cell);
      return f <= 0.0 ? 0u : (f >= static_cast<f64>(count) ? count - 1 : static_cast<u32>(f));
    };
    const u32 i0 = at(lo_x, x0, out.nx);
    const u32 i1 = at(hi_x, x0, out.nx);
    const u32 j0 = at(lo_z, z0, out.nz);
    const u32 j1 = at(hi_z, z0, out.nz);
    for (u32 j = j0; j <= j1; ++j)
      for (u32 i = i0; i <= i1; ++i)
        out.near[j * out.nx + i] = 1;
  };
  // Within the reach of an edge: the edge's bounds grown by it.
  for (u32 i = 0; i < n; ++i) {
    const WorldPos& a = body.polygon[i];
    const WorldPos& b = body.polygon[i + 1 < n ? i + 1 : 0];
    mark(cx + std::min(a.x, b.x) - grow, cz + std::min(a.z, b.z) - grow,
         cx + std::max(a.x, b.x) + grow, cz + std::max(a.z, b.z) + grow);
  }
  // Within the reach of the centre, where the rim's question answers yes outright.
  mark(cx - grow, cz - grow, cx + grow, cz + grow);
  // Inside the outline: a cell no edge comes near lies wholly on one side of it, the side of its
  // centre, found by even-odd along its row.
  Vector<f64> crossings;
  for (u32 j = 0; j < out.nz; ++j) {
    const f64 z = z0 + (j + 0.5) * cell - cz;
    crossings.clear();
    for (u32 i = 0, k = n - 1; i < n; k = i++) {
      const f64 zi = body.polygon[i].z;
      const f64 zk = body.polygon[k].z;
      if ((zi > z) != (zk > z))
        crossings.push_back(body.polygon[k].x +
                            (z - zk) * (body.polygon[i].x - body.polygon[k].x) / (zi - zk));
    }
    std::sort(crossings.data(), crossings.data() + crossings.size());
    u32 left = 0;
    for (u32 i = 0; i < out.nx; ++i) {
      const f64 x = x0 + (i + 0.5) * cell - cx;
      while (left < crossings.size() && crossings[left] < x)
        ++left;
      if ((left & 1u) != 0) out.near[j * out.nx + i] = 1;
    }
  }
  return out;
}

bool outline_near(const OutlineIndex& index, f64 x, f64 z) noexcept {
  if (index.nx == 0) return true;
  const f64 fx = std::floor((x - index.x0) / index.cell_m);
  const f64 fz = std::floor((z - index.z0) / index.cell_m);
  if (!(fx >= 0.0) || !(fz >= 0.0) || fx >= static_cast<f64>(index.nx) ||
      fz >= static_cast<f64>(index.nz))
    return true;
  return index.near[static_cast<u32>(fz) * index.nx + static_cast<u32>(fx)] != 0;
}

f32 rim_reach(const Mesh& mesh) noexcept {
  if (mesh.rim == 0 || mesh.positions.size() < u64{mesh.rim + 1} * mesh.edge) return 0.0f;
  f32 reach = 0.0f;
  for (u32 j = 0; j < mesh.edge; ++j) {
    const Vec3& out = mesh.positions[j];
    const Vec3& edge = mesh.positions[mesh.rim * mesh.edge + j];
    reach = std::max(reach, std::sqrt(out.x * out.x + out.z * out.z) -
                                std::sqrt(edge.x * edge.x + edge.z * edge.z));
  }
  return reach;
}

bool body_drawn_at(const Body& body, f32 rim_m, const scene_gen::Ground& ground,
                   const OutlineIndex* index, f64 x, f64 z, u64* outline_tests) noexcept {
  if (index == nullptr || outline_near(*index, x, z)) {
    const f32 px = static_cast<f32>(x - body.center.x);
    const f32 pz = static_cast<f32>(z - body.center.z);
    if (outline_tests != nullptr) ++*outline_tests;
    if (in_outline(body, px, pz)) return true;
    // Within the rim's reach of the outline along the ray from the centre, as the rim's rings are
    // laid (the widest sample's reach on every ray, so the rim is never left out).
    if (rim_m > 0.0f) {
      const f32 d = std::sqrt(px * px + pz * pz);
      if (d <= rim_m) return true;
      const f32 s = (d - rim_m) / d;
      if (outline_tests != nullptr) ++*outline_tests;
      if (in_outline(body, px * s, pz * s)) return true;
    }
  }
  return body.open &&
         depth_at(std::span<const Body>(&body, 1), ground, WorldPos{x, body.level_m, z}) > 0.0f;
}

}  // namespace engine::water
