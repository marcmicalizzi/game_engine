// From sites to chunks: each site's cell by itself, then one merge that names every corner once.

#include "cell.h"
#include "sites.h"
#include "solid.h"

#include <core/containers/hash_map.h>
#include <core/hash/hash.h>
#include <core/jobs/job_system.h>
#include <domain/fracture/fracture.h>

#include <algorithm>
#include <bit>
#include <cmath>

namespace engine::fracture {

namespace {

// How many of a site's neighbours are sorted at a time: a random site has 15 or 16, and a few more
// have to be looked at before the search may stop.
constexpr u32 k_neighbour_block = 32;

constexpr u32 k_site_bits = 14;
static_assert(k_max_chunks == 1u << k_site_bits);

constexpr f64 k_eighth = 0.125;

// One site's cell with its corners rounded to the lattice, in its own numbering.
struct RoundCell {
  Vector<CellFace> faces;
  Vector<Vec3i> loop;
  f64 inner_steps = 0.0;
  u32 slivers = 0;
  bool broken = false;
};

struct Workspace {
  ConvexCell cell;
  CutScratch scratch;
  Vector<u64> order;
  Vector<Vec3i> rounded;
};

i64 weighed(const i64 (&metric)[3], const Vec3i& p, const Vec3i& q) noexcept {
  const i64 dx = i64{q.x} - p.x;
  const i64 dy = i64{q.y} - p.y;
  const i64 dz = i64{q.z} - p.z;
  return metric[0] * dx * dx + metric[1] * dy * dy + metric[2] * dz * dz;
}

// What is nearer to p than to q.
Plane bisector(const i64 (&metric)[3], const Vec3i& p, const Vec3i& q) noexcept {
  Plane plane;
  plane.a = 2 * metric[0] * (i64{q.x} - p.x);
  plane.b = 2 * metric[1] * (i64{q.y} - p.y);
  plane.c = 2 * metric[2] * (i64{q.z} - p.z);
  const Vec3i zero{0, 0, 0};
  plane.d = weighed(metric, zero, q) - weighed(metric, zero, p);
  return plane;
}

// The farthest corner from the site, squared, in the metric.
f64 reach_squared(const ConvexCell& cell, const Vec3i& site, const i64 (&metric)[3]) noexcept {
  const f64 px = static_cast<f64>(site.x);
  const f64 py = static_cast<f64>(site.y);
  const f64 pz = static_cast<f64>(site.z);
  const f64 mx = static_cast<f64>(metric[0]);
  const f64 my = static_cast<f64>(metric[1]);
  const f64 mz = static_cast<f64>(metric[2]);
  f64 most = 0.0;
  for (u32 v = 0; v < cell.x.size(); ++v) {
    const f64 dx = cell.x[v] - px;
    const f64 dy = cell.y[v] - py;
    const f64 dz = cell.z[v] - pz;
    most = std::max(most, mx * dx * dx + my * dy * dy + mz * dz * dz);
  }
  return most;
}

void round_cell(const ConvexCell& cell, const Vec3i& site, Vector<Vec3i>& rounded,
                RoundCell& out) {
  rounded.clear();
  for (const Corner& corner : cell.corners)
    rounded.push_back(lattice_point(corner));
  out.inner_steps = 1.0e30;
  for (u32 f = 0; f < cell.faces.size(); ++f) {
    const Plane& p = cell.planes[f];
    const f64 a = static_cast<f64>(p.a);
    const f64 b = static_cast<f64>(p.b);
    const f64 c = static_cast<f64>(p.c);
    const f64 inside = static_cast<f64>(p.d - p.a * site.x - p.b * site.y - p.c * site.z);
    out.inner_steps = std::min(out.inner_steps, inside / std::sqrt(a * a + b * b + c * c));

    // Corners that met on the lattice are one corner. A side left with two is a sliver thinner than
    // the lattice: its two edges are one edge now, so its neighbours still meet, and the chunk
    // across drops the same side by the same rule.
    const CellFace& face = cell.faces[f];
    CellFace kept{out.loop.size(), 0, face.label};
    for (u32 k = 0; k < face.count; ++k) {
      const Vec3i& at = rounded[cell.loop[face.first + k]];
      if (out.loop.size() > kept.first && out.loop.back() == at) continue;
      out.loop.push_back(at);
    }
    while (out.loop.size() > kept.first + 1 && out.loop.back() == out.loop[kept.first])
      out.loop.pop_back();
    kept.count = out.loop.size() - kept.first;
    if (kept.count < 3) {
      while (out.loop.size() > kept.first)
        out.loop.pop_back();
      ++out.slivers;
      continue;
    }
    // The ring starts at its least corner, from both sides of a wall. Rounded corners do not quite
    // lie in one plane, so where the fan starts moves its volume a little: from one corner, what
    // the face gives one chunk it takes from the other exactly, and the chunks' sum is the solid's.
    Vec3i* const ring = out.loop.data() + kept.first;
    std::rotate(ring, std::min_element(ring, ring + kept.count), ring + kept.count);
    out.faces.push_back(kept);
  }
}

// The part of the body nearer to site `self` than to any other: cut by its neighbours nearest
// first, until none that is left can reach it. A plane that cannot reach changes nothing, so the
// cell does not depend on where the search stops.
void build_cell(const Solid& solid, const Vector<Site>& sites, const i64 (&metric)[3], u32 self,
                Workspace& work, RoundCell& out) {
  const Vec3i at = sites[self].at;
  work.cell = solid.body;
  Vector<u64>& order = work.order;
  order.clear();
  order.reserve(sites.size());
  for (u32 s = 0; s < sites.size(); ++s)
    if (s != self)
      order.push_back((static_cast<u64>(weighed(metric, at, sites[s].at)) << k_site_bits) | s);

  f64 reach = reach_squared(work.cell, at, metric);
  bool done = false;
  for (u32 sorted = 0; sorted < order.size() && !done;) {
    const u32 left = order.size() - sorted;
    const u32 take = std::min(left, std::max(k_neighbour_block, sorted));
    u64* const from = order.data() + sorted;
    if (take < left) std::nth_element(from, from + take, order.data() + order.size());
    std::sort(from, from + take);
    for (u32 k = 0; k < take; ++k) {
      const f64 squared = static_cast<f64>(from[k] >> k_site_bits);
      if (squared > 4.0 * reach * (1.0 + 1.0e-9)) {
        done = true;
        break;
      }
      const u32 other = static_cast<u32>(from[k] & (k_max_chunks - 1));
      const Plane plane = bisector(metric, at, sites[other].at);
      const CutResult cut = cut_cell(work.cell, plane, other, work.scratch);
      if (cut == CutResult::untouched) continue;
      if (cut != CutResult::cut) {
        out.broken = true;
        return;
      }
      reach = reach_squared(work.cell, at, metric);
    }
    sorted += take;
  }
  round_cell(work.cell, at, work.rounded, out);
}

// A lattice point in the solid's own space. Adding zero turns -0 into 0, so a hash of the floats
// is a hash of the points.
Vec3 to_solid(const Fracture& f, const Vec3i& p) noexcept {
  const f64 t[3] = {static_cast<f64>(p.x) * k_eighth * f.step_m + f.origin_m[0],
                    static_cast<f64>(p.y) * k_eighth * f.step_m + f.origin_m[1],
                    static_cast<f64>(p.z) * k_eighth * f.step_m + f.origin_m[2]};
  Vec3 out;
  for (usize k = 0; k < 3; ++k)
    out[k] = static_cast<f32>(f.frame[0][k] * t[0] + f.frame[1][k] * t[1] + f.frame[2][k] * t[2] +
                              0.0);
  return out;
}

struct Measure {
  Wide six = to_wide(0);
  f64 moment[3] = {};
  f64 weight = 0.0;
};

// Adds a face to its chunk's volume and first moment, about the site; returns its area in steps^2.
f64 measure_face(const Vec3i* ring, u32 count, const Vec3i& site, Measure& sum) noexcept {
  f64 area[3] = {};
  const Vec3i& a = ring[0];
  const f64 ax = static_cast<f64>(a.x) * k_eighth - static_cast<f64>(site.x);
  const f64 ay = static_cast<f64>(a.y) * k_eighth - static_cast<f64>(site.y);
  const f64 az = static_cast<f64>(a.z) * k_eighth - static_cast<f64>(site.z);
  for (u32 k = 1; k + 1 < count; ++k) {
    const Vec3i& b = ring[k];
    const Vec3i& c = ring[k + 1];
    sum.six = sum.six + to_wide(six_volume(a, b, c));
    const f64 ux = static_cast<f64>(b.x - a.x) * k_eighth;
    const f64 uy = static_cast<f64>(b.y - a.y) * k_eighth;
    const f64 uz = static_cast<f64>(b.z - a.z) * k_eighth;
    const f64 vx = static_cast<f64>(c.x - a.x) * k_eighth;
    const f64 vy = static_cast<f64>(c.y - a.y) * k_eighth;
    const f64 vz = static_cast<f64>(c.z - a.z) * k_eighth;
    const f64 nx = uy * vz - uz * vy;
    const f64 ny = uz * vx - ux * vz;
    const f64 nz = ux * vy - uy * vx;
    area[0] += nx;
    area[1] += ny;
    area[2] += nz;
    const f64 volume = ax * nx + ay * ny + az * nz;
    sum.weight += volume;
    sum.moment[0] += volume * (3.0 * ax + ux + vx);
    sum.moment[1] += volume * (3.0 * ay + uy + vy);
    sum.moment[2] += volume * (3.0 * az + uz + vz);
  }
  return 0.5 * std::sqrt(area[0] * area[0] + area[1] * area[1] + area[2] * area[2]);
}

// Names every corner once, in chunk order, and lays the faces down.
Refusal merge_cells(const Solid& solid, const Vector<Site>& sites, const Vector<RoundCell>& cells,
                    const FractureOptions& options, Fracture& out, FractureReport& report) {
  HashMap<u64, u32> known;
  Wide six = to_wide(0);
  const f64 step = solid.step;
  const f64 volume_scale = step * step * step / (6.0 * 512.0);
  for (u32 c = 0; c < cells.size(); ++c) {
    const RoundCell& cell = cells[c];
    if (cell.broken) return Refusal::inconsistent;
    report.slivers_closed += cell.slivers;
    Chunk chunk;
    chunk.first_face = out.faces.size();
    chunk.face_count = cell.faces.size();
    chunk.first_vertex = out.chunk_vertices.size();
    chunk.unit = sites[c].unit;
    chunk.inner_radius_m = static_cast<f32>(cell.inner_steps * step);
    Measure sum;
    for (const CellFace& from : cell.faces) {
      ChunkFace face;
      face.first = out.loops.size();
      face.count = from.count;
      if (from.label == k_box_label) return Refusal::inconsistent;
      if ((from.label & k_facet_label) != 0) {
        face.other = from.label & ~k_facet_label;
      } else {
        face.other = from.label;
        face.flags = k_face_interior;
        if (sites[from.label].unit != sites[c].unit) face.flags |= k_face_between_units;
      }
      const Vec3i* const ring = cell.loop.data() + from.first;
      face.area_m2 = static_cast<f32>(measure_face(ring, from.count, sites[c].at, sum) * step *
                                      step);
      for (u32 k = 0; k < from.count; ++k) {
        const u64 name = pack_point(ring[k]);
        u32 index = out.positions.size();
        if (const u32* const at = known.find_value(name)) {
          index = *at;
        } else {
          known.insert(name, index);
          out.lattice.push_back(ring[k]);
          out.positions.push_back(to_solid(out, ring[k]));
        }
        out.loops.push_back(index);
        out.chunk_vertices.push_back(index);
      }
      out.faces.push_back(face);
    }
    u32* const first = out.chunk_vertices.data() + chunk.first_vertex;
    u32* const last = out.chunk_vertices.data() + out.chunk_vertices.size();
    std::sort(first, last);
    chunk.vertex_count = static_cast<u32>(std::unique(first, last) - first);
    out.chunk_vertices.resize(chunk.first_vertex + chunk.vertex_count);
    if (chunk.vertex_count > options.max_chunk_vertices) return Refusal::chunk_too_detailed;
    if (chunk.vertex_count < 4 || sign_of(sum.six) <= 0 || !(sum.weight > 0.0))
      return Refusal::inconsistent;
    six = six + sum.six;
    chunk.volume_m3 = static_cast<f32>(to_f64(sum.six) * volume_scale);
    f64 middle[3] = {static_cast<f64>(sites[c].at.x), static_cast<f64>(sites[c].at.y),
                     static_cast<f64>(sites[c].at.z)};
    for (u32 r = 0; r < 3; ++r)
      middle[r] = (middle[r] + sum.moment[r] / (4.0 * sum.weight)) * step + solid.origin[r];
    for (usize k = 0; k < 3; ++k)
      chunk.centroid_m[k] =
          static_cast<f32>(solid.frame[0][k] * middle[0] + solid.frame[1][k] * middle[1] +
                           solid.frame[2][k] * middle[2] + 0.0);
    out.chunks.push_back(chunk);
    out.sites.push_back(sites[c].at);
  }
  report.chunks_volume_m3 = to_f64(six) * volume_scale;
  if (!(std::fabs(report.chunks_volume_m3 - report.solid_volume_m3) <= report.volume_bound_m3))
    return Refusal::inconsistent;
  return Refusal::none;
}

// Pairs each interior face with the one across it, and starts both at the same corner. The two were
// cut separately; that they are the same corners in reverse is checked here, on every build.
Refusal pair_faces(Fracture& out) noexcept {
  for (u32 c = 0; c < out.chunks.size(); ++c) {
    const Chunk& chunk = out.chunks[c];
    for (u32 f = chunk.first_face; f < chunk.first_face + chunk.face_count; ++f) {
      ChunkFace& face = out.faces[f];
      if ((face.flags & k_face_interior) == 0 || face.twin != k_no_chunk) continue;
      const Chunk& across = out.chunks[face.other];
      u32 t = across.first_face;
      const u32 end = across.first_face + across.face_count;
      while (t < end && ((out.faces[t].flags & k_face_interior) == 0 || out.faces[t].other != c))
        ++t;
      if (t == end || out.faces[t].count != face.count) return Refusal::inconsistent;
      ChunkFace& twin = out.faces[t];
      const u32* const ring = out.loops.data() + face.first;
      u32* const back = out.loops.data() + twin.first;
      const u32 n = face.count;
      bool same = false;
      for (u32 turn = 0; turn < n && !same; ++turn) {
        same = true;
        for (u32 k = 0; k < n && same; ++k)
          same = back[(turn + k) % n] == ring[(n - k) % n];
      }
      if (!same) return Refusal::inconsistent;
      for (u32 k = 0; k < n; ++k)
        back[k] = ring[(n - k) % n];
      twin.area_m2 = face.area_m2;
      face.twin = t;
      twin.twin = f;
    }
  }
  return Refusal::none;
}

template <class T>
u64 bytes_of(const Vector<T>& v) noexcept {
  return u64{v.size()} * sizeof(T);
}

template <class T>
u64 fold(u64 key, const Vector<T>& v) noexcept {
  key = hash_combine(key, v.size());
  return v.empty() ? key : hash_combine(key, hash_bytes(v.data(), usize{v.size()} * sizeof(T)));
}

Refusal build(const SolidSource& source, const FractureLaw& law, const FractureOptions& options,
              Fracture& out, FractureReport& report) {
  Refusal refusal = check_law(law);
  if (refusal != Refusal::none) return refusal;
  Solid solid;
  refusal = build_solid(source, law, options, solid, report);
  if (refusal != Refusal::none) return refusal;
  law_metric(law, out.metric);
  Vector<Site> sites;
  refusal = place_sites(solid, law, options, out.metric, sites, report);
  if (refusal != Refusal::none) return refusal;

  // Each cell is a function of the solid and the sites alone and lands at its own index, so
  // neither the thread that builds it nor when it does can show.
  Vector<RoundCell> cells;
  cells.resize(sites.size());
  const auto build_range = [&](u32 begin, u32 end) {
    Workspace work;
    for (u32 s = begin; s < end; ++s)
      build_cell(solid, sites, out.metric, s, work, cells[s]);
  };
  if (options.jobs != nullptr) {
    options.jobs->parallel_for(jobs::Pool::Performance, sites.size(), 8,
                               [&](u32 begin, u32 end) { build_range(begin, end); });
  } else {
    build_range(0, sites.size());
  }

  out.step_m = solid.step;
  for (u32 r = 0; r < 3; ++r) {
    out.origin_m[r] = solid.origin[r];
    for (u32 k = 0; k < 3; ++k)
      out.frame[r][k] = solid.frame[r][k];
  }
  out.content_key = solid.key;
  out.facets = solid.facets;
  refusal = merge_cells(solid, sites, cells, options, out, report);
  if (refusal != Refusal::none) return refusal;
  refusal = pair_faces(out);
  report.bytes = bytes_of(out.positions) + bytes_of(out.lattice) + bytes_of(out.loops) +
                 bytes_of(out.faces) + bytes_of(out.chunks) + bytes_of(out.chunk_vertices) +
                 bytes_of(out.sites) + bytes_of(out.facets);
  return refusal;
}

}  // namespace

Refusal fracture_solid(const SolidSource& source, const FractureLaw& law,
                       const FractureOptions& options, Fracture& out, FractureReport* report) {
  FractureReport local;
  FractureReport& told = report != nullptr ? *report : local;
  told = FractureReport{};
  out = Fracture{};
  const Refusal refusal = build(source, law, options, out, told);
  told.refusal = refusal;
  if (refusal != Refusal::none) out = Fracture{};
  return refusal;
}

u64 fracture_hash(const Fracture& fracture) noexcept {
  // Every element type here is plain words with no padding (tests/size_table.cpp).
  u64 key = hash_combine(k_hash_seed, fracture.content_key);
  key = hash_combine(key, std::bit_cast<u64>(fracture.step_m));
  for (usize r = 0; r < 3; ++r) {
    key = hash_combine(key, std::bit_cast<u64>(fracture.origin_m[r]));
    key = hash_combine(key, std::bit_cast<u64>(fracture.metric[r]));
    for (usize k = 0; k < 3; ++k)
      key = hash_combine(key, std::bit_cast<u64>(fracture.frame[r][k]));
  }
  key = fold(key, fracture.lattice);
  key = fold(key, fracture.positions);
  key = fold(key, fracture.loops);
  key = fold(key, fracture.faces);
  key = fold(key, fracture.chunks);
  key = fold(key, fracture.chunk_vertices);
  key = fold(key, fracture.sites);
  return fold(key, fracture.facets);
}

}  // namespace engine::fracture
