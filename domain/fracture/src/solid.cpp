#include "solid.h"

#include <core/containers/hash_map.h>
#include <core/hash/hash.h>

#include <algorithm>
#include <bit>

namespace engine::fracture {

namespace {

// How far a second triangle's attributes may stray from the first's map over one flat face: a
// thousandth of a UV, and normals a degree apart. Wider than an importer's rounding, narrower than
// a seam or a crease.
constexpr f32 k_uv_tolerance = 1.0e-3f;
constexpr f32 k_normal_tolerance = 0.02f;

// The grid's coordinates stay this far inside the starting box, so that a corner two facets make a
// little outside the vertices is still inside it.
constexpr f64 k_grid_extent = static_cast<f64>(2 * k_grid_half - 2048);

bool finite(const Vec3& v) noexcept {
  return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

// Rows along, up made square to it, and across = along x up. The default frame comes out exact.
bool make_frame(const FractureLaw& law, f64 (&frame)[3][3]) noexcept {
  f64 u[3] = {};
  f64 v[3] = {};
  f64 uu = 0.0;
  for (usize k = 0; k < 3; ++k) {
    u[k] = static_cast<f64>(law.along[k]);
    v[k] = static_cast<f64>(law.up[k]);
    uu += u[k] * u[k];
  }
  if (!(uu > 0.0)) return false;
  const f64 u_length = std::sqrt(uu);
  f64 uv = 0.0;
  f64 v_before = 0.0;
  for (usize k = 0; k < 3; ++k) {
    u[k] /= u_length;
    uv += u[k] * v[k];
    v_before += v[k] * v[k];
  }
  f64 vv = 0.0;
  for (usize k = 0; k < 3; ++k) {
    v[k] -= uv * u[k];
    vv += v[k] * v[k];
  }
  if (!(vv > 1.0e-6 * v_before)) return false;  // `up` runs along `along`
  const f64 v_length = std::sqrt(vv);
  for (usize k = 0; k < 3; ++k) {
    v[k] /= v_length;
    frame[0][k] = u[k];
    frame[1][k] = v[k];
  }
  frame[2][0] = u[1] * v[2] - u[2] * v[1];
  frame[2][1] = u[2] * v[0] - u[0] * v[2];
  frame[2][2] = u[0] * v[1] - u[1] * v[0];
  return true;
}

i32 to_grid(f64 v) noexcept { return static_cast<i32>(std::floor(v + 0.5)); }

i64 beyond(const Plane& p, const Vec3i& v) noexcept {
  return p.a * v.x + p.b * v.y + p.c * v.z - p.d;
}

// The plane through three grid points, its normal by their winding.
Plane plane_of(const Vec3i& a, const Vec3i& b, const Vec3i& c) noexcept {
  const Vec3i e = b - a;
  const Vec3i f = c - a;
  Plane p;
  p.a = i64{e.y} * f.z - i64{e.z} * f.y;
  p.b = i64{e.z} * f.x - i64{e.x} * f.z;
  p.c = i64{e.x} * f.y - i64{e.y} * f.x;
  p.d = p.a * a.x + p.b * a.y + p.c * a.z;
  return p;
}

// A facet's plane, from the source's corners as they were before the grid took them (`p`, steps): a
// unit normal scaled to 2^36 and rounded, which is finer than an f32's corner by thousands. From
// the rounded corners it would lean by a step over its triangle and by several over a wide flat
// face. Exact for a face square to the frame.
constexpr f64 k_normal_scale = 68719476736.0;  // 2^36

bool facet_plane(const f64 (&p)[3][3], Plane& out) noexcept {
  const f64 e[3] = {p[1][0] - p[0][0], p[1][1] - p[0][1], p[1][2] - p[0][2]};
  const f64 f[3] = {p[2][0] - p[0][0], p[2][1] - p[0][1], p[2][2] - p[0][2]};
  f64 n[3] = {e[1] * f[2] - e[2] * f[1], e[2] * f[0] - e[0] * f[2], e[0] * f[1] - e[1] * f[0]};
  const f64 size = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
  if (!(size > 0.0)) return false;
  for (f64& v : n)
    v = std::floor(v / size * k_normal_scale + 0.5);
  out.a = static_cast<i64>(n[0]);
  out.b = static_cast<i64>(n[1]);
  out.c = static_cast<i64>(n[2]);
  out.d = static_cast<i64>(std::floor(n[0] * p[0][0] + n[1] * p[0][1] + n[2] * p[0][2] + 0.5));
  return true;
}

f64 length_of(const Plane& p) noexcept {
  const f64 a = static_cast<f64>(p.a);
  const f64 b = static_cast<f64>(p.b);
  const f64 c = static_cast<f64>(p.c);
  return std::sqrt(a * a + b * b + c * c);
}

// Whether `triangle` carries on the attributes of the facet's first triangle.
bool same_surface(const SolidSource& source, u32 first, u32 triangle) noexcept {
  if (!source.triangle_materials.empty() &&
      source.triangle_materials[first] != source.triangle_materials[triangle])
    return false;
  if (source.normals.empty() && source.uvs.empty()) return true;
  const SurfaceMap map(source, first);
  for (usize k = 0; k < 3; ++k) {
    const u32 v = source.indices[usize{triangle} * 3 + k];
    f64 w[3] = {};
    map.weights(source.positions[v], w);
    if (!source.normals.empty() &&
        length(map.normal(source, w) - normalize(source.normals[v])) > k_normal_tolerance)
      return false;
    if (!source.uvs.empty()) {
      const Vec2 off = map.uv(source, w) - source.uvs[v];
      if (!(length(off) <= k_uv_tolerance)) return false;
    }
  }
  return true;
}

u64 fold(u64 key, f64 v) noexcept { return hash_combine(key, std::bit_cast<u64>(v)); }

u64 fold(u64 key, const Vec3& v) noexcept {
  key = fold(key, static_cast<f64>(v.x));
  key = fold(key, static_cast<f64>(v.y));
  return fold(key, static_cast<f64>(v.z));
}

u64 law_key(u64 key, const FractureLaw& law) noexcept {
  key = hash_combine(key, static_cast<u64>(law.kind));
  key = fold(key, law.along);
  key = fold(key, law.up);
  key = fold(key, static_cast<f64>(law.top_size_m));
  key = fold(key, static_cast<f64>(law.dimension));
  key = hash_combine(key, law.levels);
  key = fold(key, static_cast<f64>(law.grain_stretch));
  key = fold(key, law.unit_m);
  key = hash_combine(key, law.cells_per_unit);
  key = hash_combine(key, law.course_shift);
  key = fold(key, law.centre_m);
  key = hash_combine(key, law.sectors);
  key = fold(key, static_cast<f64>(law.first_ring_m));
  key = fold(key, static_cast<f64>(law.ring_growth));
  return fold(key, static_cast<f64>(law.radial_jitter));
}

struct Sized {
  f64 area = 0.0;
  u32 triangle = 0;
};

}  // namespace

Refusal build_solid(const SolidSource& source, const FractureLaw& law,
                    const FractureOptions& options, Solid& out, FractureReport& report) {
  const usize vertex_count = source.positions.size();
  const usize triangle_count = source.indices.size() / 3;
  if (triangle_count == 0 || source.indices.size() % 3 != 0 ||
      vertex_count > 0x3fffffffull || source.indices.size() > 0x3fffffffull ||
      (!source.normals.empty() && source.normals.size() != vertex_count) ||
      (!source.uvs.empty() && source.uvs.size() != vertex_count) ||
      (!source.triangle_materials.empty() && source.triangle_materials.size() != triangle_count))
    return Refusal::empty_mesh;
  for (const u32 index : source.indices)
    if (index >= vertex_count) return Refusal::bad_index;
  if (!finite(law.along) || !finite(law.up)) return Refusal::not_finite;
  if (!make_frame(law, out.frame)) return Refusal::bad_law;

  // Into the law's frame, over the vertices a triangle uses.
  Vector<f64> turned;
  turned.resize(static_cast<u32>(vertex_count) * 3, 0.0);
  f64 lo[3] = {}, hi[3] = {};
  f64 reach = 0.0;
  bool first = true;
  for (const u32 index : source.indices) {
    const Vec3 p = source.positions[index];
    if (!finite(p)) return Refusal::not_finite;
    for (u32 r = 0; r < 3; ++r) {
      f64 t = 0.0;
      for (usize k = 0; k < 3; ++k)
        t += out.frame[r][k] * static_cast<f64>(p[k]);
      turned[index * 3 + r] = t;
      lo[r] = first ? t : std::min(lo[r], t);
      hi[r] = first ? t : std::max(hi[r], t);
      reach = std::max(reach, std::fabs(static_cast<f64>(p[usize{r}])));
    }
    first = false;
  }
  const f64 extent = std::max(hi[0] - lo[0], std::max(hi[1] - lo[1], hi[2] - lo[2]));
  if (!(extent > 0.0)) return Refusal::inside_out;

  // A power of two for the step: coordinates that are round in binary stay exactly themselves, and
  // so does every lattice point as an f32 while the solid stands within `reach` of its origin.
  f64 step = 1.0;
  while (extent > step * k_grid_extent)
    step *= 2.0;
  while (extent <= step * 0.5 * k_grid_extent)
    step *= 0.5;
  if (reach > step * 1048576.0) return Refusal::far_from_origin;  // 2^20 steps
  out.step = step;
  for (u32 r = 0; r < 3; ++r)
    out.origin[r] = std::floor((lo[r] + hi[r]) * 0.5 / step) * step;

  // Vertices at one grid point are one vertex.
  Vector<Vec3i> points;
  Vector<u32> corners;
  corners.reserve(static_cast<u32>(source.indices.size()));
  {
    HashMap<u64, u32> weld;
    for (const u32 index : source.indices) {
      const Vec3i p{to_grid((turned[index * 3] - out.origin[0]) / step),
                    to_grid((turned[index * 3 + 1] - out.origin[1]) / step),
                    to_grid((turned[index * 3 + 2] - out.origin[2]) / step)};
      const u64 name = pack_point(p);
      if (const u32* const known = weld.find_value(name)) {
        corners.push_back(*known);
        continue;
      }
      weld.insert(name, points.size());
      corners.push_back(points.size());
      points.push_back(p);
    }
  }

  // Closed: every edge is walked once each way.
  {
    HashMap<u64, i32> edges;
    for (u32 t = 0; t < corners.size(); t += 3) {
      for (u32 k = 0; k < 3; ++k) {
        const u32 u = corners[t + k];
        const u32 v = corners[t + (k + 1) % 3];
        if (u == v) continue;
        const u64 name = u < v ? (u64{u} << 32) | v : (u64{v} << 32) | u;
        edges[name] += u < v ? 1 : -1;
      }
    }
    for (const i32 balance : edges.values())
      if (balance != 0) return Refusal::open_mesh;
  }

  // Volume, area, and the key; the facets then grow from the largest triangle down, so that a
  // facet's plane comes from its best-conditioned one.
  u64 key = hash_combine(k_hash_seed, k_fracture_version);
  key = law_key(key, law);
  key = hash_combine(key, options.seed);
  key = fold(key, static_cast<f64>(options.min_half_thickness_m));
  key = fold(key, step);
  for (const f64 o : out.origin)
    key = fold(key, o);
  Wide six = to_wide(0);
  Vector<Sized> order;
  order.reserve(corners.size() / 3);
  f64 area = 0.0;
  out.lo = out.hi = points[0];
  for (const Vec3i& p : points) {
    out.lo = Vec3i{std::min(out.lo.x, p.x), std::min(out.lo.y, p.y), std::min(out.lo.z, p.z)};
    out.hi = Vec3i{std::max(out.hi.x, p.x), std::max(out.hi.y, p.y), std::max(out.hi.z, p.z)};
  }
  for (u32 t = 0; t < corners.size() / 3; ++t) {
    const Vec3i& a = points[corners[t * 3]];
    const Vec3i& b = points[corners[t * 3 + 1]];
    const Vec3i& c = points[corners[t * 3 + 2]];
    // The positions themselves, not their grid points: a facet's plane is finer than the grid.
    for (u32 k = 0; k < 3; ++k)
      key = fold(key, source.positions[source.indices[usize{t} * 3 + k]]);
    six = six + to_wide(six_volume(a, b, c));
    const f64 doubled = length_of(plane_of(a, b, c));
    area += doubled * 0.5;
    if (doubled > 0.0) order.push_back(Sized{doubled, t});
  }
  out.key = key;
  if (sign_of(six) <= 0) return Refusal::inside_out;
  const f64 step3 = step * step * step;
  out.volume_m3 = to_f64(six) / 6.0 * step3;
  out.area_m2 = area * step * step;
  report.solid_volume_m3 = out.volume_m3;
  report.volume_bound_m3 = k_volume_steps * step * out.area_m2;

  std::sort(order.begin(), order.end(), [](const Sized& a, const Sized& b) {
    return a.area != b.area ? a.area > b.area : a.triangle < b.triangle;
  });
  for (const Sized& next : order) {
    const Vec3i& a = points[corners[next.triangle * 3]];
    const Vec3i& b = points[corners[next.triangle * 3 + 1]];
    const Vec3i& c = points[corners[next.triangle * 3 + 2]];
    f64 before[3][3] = {};
    for (u32 k = 0; k < 3; ++k)
      for (u32 r = 0; r < 3; ++r)
        before[k][r] =
            (turned[source.indices[usize{next.triangle} * 3 + k] * 3 + r] - out.origin[r]) / step;
    Plane own;
    if (!facet_plane(before, own)) continue;
    bool joined = false;
    for (u32 f = 0; f < out.planes.size() && !joined; ++f) {
      const Plane& p = out.planes[f];
      const f64 off = k_facet_tolerance * out.plane_lengths[f];
      const f64 facing = static_cast<f64>(p.a) * static_cast<f64>(own.a) +
                         static_cast<f64>(p.b) * static_cast<f64>(own.b) +
                         static_cast<f64>(p.c) * static_cast<f64>(own.c);
      if (!(facing > 0.0) || std::fabs(static_cast<f64>(beyond(p, a))) > off ||
          std::fabs(static_cast<f64>(beyond(p, b))) > off ||
          std::fabs(static_cast<f64>(beyond(p, c))) > off)
        continue;
      if (!same_surface(source, out.facets[f].source_triangle, next.triangle))
        return Refusal::split_attributes;
      joined = true;
    }
    if (joined) continue;
    if (out.planes.size() == options.max_facets) return Refusal::too_many_facets;
    const f64 n = length_of(own);
    Facet facet;
    facet.source_triangle = next.triangle;
    f64 turned_back[3] = {};
    for (usize k = 0; k < 3; ++k)
      turned_back[k] = (out.frame[0][k] * static_cast<f64>(own.a) +
                        out.frame[1][k] * static_cast<f64>(own.b) +
                        out.frame[2][k] * static_cast<f64>(own.c)) /
                       n;
    facet.normal = Vec3{static_cast<f32>(turned_back[0]), static_cast<f32>(turned_back[1]),
                        static_cast<f32>(turned_back[2])};
    out.planes.push_back(own);
    out.plane_lengths.push_back(n);
    out.facets.push_back(facet);
  }
  report.facets = out.planes.size();

  // Convex: every vertex on or inside every facet's plane, to the tolerance a facet is flat to.
  for (u32 f = 0; f < out.planes.size(); ++f) {
    const f64 off = k_facet_tolerance * out.plane_lengths[f];
    for (const Vec3i& p : points)
      if (static_cast<f64>(beyond(out.planes[f], p)) > off) return Refusal::not_convex;
  }

  // The body the chunks are cut from. It is bounded by facets alone, or the mesh was not the
  // surface of one convex solid; and it holds the source's volume, or it was not this solid's.
  CutScratch scratch;
  out.body.reset_box();
  for (u32 f = 0; f < out.planes.size(); ++f) {
    const CutResult cut = cut_cell(out.body, out.planes[f], k_facet_label | f, scratch);
    if (cut == CutResult::emptied) return Refusal::not_convex;
    if (cut == CutResult::broken) return Refusal::inconsistent;
  }
  Wide body_six = to_wide(0);
  for (const CellFace& face : out.body.faces) {
    if (face.label == k_box_label) return Refusal::not_convex;
    const u32* const ring = out.body.loop.data() + face.first;
    const Vec3i a = lattice_point(out.body.corners[ring[0]]);
    for (u32 k = 1; k + 1 < face.count; ++k)
      body_six = body_six + to_wide(six_volume(a, lattice_point(out.body.corners[ring[k]]),
                                               lattice_point(out.body.corners[ring[k + 1]])));
  }
  const f64 body_volume = to_f64(body_six) / 6.0 * step3 / 512.0;
  if (!(std::fabs(body_volume - out.volume_m3) <= report.volume_bound_m3))
    return Refusal::not_convex;

  i64 sum[3] = {0, 0, 0};
  for (const Vec3i& p : points) {
    sum[0] += p.x;
    sum[1] += p.y;
    sum[2] += p.z;
  }
  const i64 count = points.size();
  out.middle = Vec3i{static_cast<i32>(sum[0] / count), static_cast<i32>(sum[1] / count),
                     static_cast<i32>(sum[2] / count)};
  return Refusal::none;
}

}  // namespace engine::fracture
