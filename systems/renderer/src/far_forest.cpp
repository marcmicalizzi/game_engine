// The far forest (far_forest.h, far_forest_build.h; docs/subsystems/renderer.md, "The far forest";
// ADR-0059): a streamed world's own trees past what its ring draws, merged per world tile into
// one rigid mesh of their coarsest forms and drawn as one prefix instance per tile, handed off
// with the tail by the tail's own block list.
#include "far_forest_build.h"

#include <core/hash/hash.h>
#include <core/jobs/job_system.h>
#include <core/log/log.h>
#include <core/time/time.h>
#include <domain/geometry/cluster.h>
#include <domain/geometry/cluster_lod.h>
#include <domain/gfx/cluster_cull.h>
#include <foundation/io/vfs.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/far_forest_handoff.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <renderer_log.h>
#include <string_view>

namespace engine::renderer {
namespace {

tunables::Float far_min_height{
    "renderer.far_forest.min_height_m", static_cast<f64>(k_far_min_height_m), 0.0, 1000.0,
    "An authored instance shorter than this (its fitted mesh's height times its largest scale) "
    "draws no far form past the world's ring: the understory (renderer.md, \"The far forest\")"};
tunables::Int far_max_triangles{
    "renderer.far_forest.max_triangles", static_cast<i64>(k_far_max_triangles), 1, 1 << 20,
    "A mesh whose coarsest form has more triangles than this is never merged into a far tile, and "
    "draws nothing past the ring unless unfit_as_ring_form draws it there (renderer.md, \"The far "
    "forest\")"};
// R537 (renderer.md, "A mesh its coarsest form does not stand for").
tunables::Bool far_unfit_as_ring_form{
    "renderer.far_forest.unfit_as_ring_form", false,
    "Past the world's ring, draw each instance of a mesh whose coarsest form's error is too large "
    "for the distance, or that is over max_triangles, as its outermost ring form; a mesh whose ring "
    "form carries motion stays as it was, merged or not drawn. Read at the load. Each one drawn so "
    "also takes pairs of the cap, parked or not, a second collision body, a second crown sound "
    "where it has leaves and a place on the overhead map (renderer.md, \"A mesh its coarsest form "
    "does not stand for\")"};
// R412 (renderer.md, "How it casts"): indexed by `FarStandLight`.
constexpr const char* k_stand_light_choices[] = {"off", "untraced", "statistics"};
static_assert(std::size(k_stand_light_choices) ==
              static_cast<usize>(FarStandLight::Statistics) + 1u);
tunables::Enum<FarStandLight> far_stand_light{
    "renderer.far_forest.stand_light", FarStandLight::Off, k_stand_light_choices,
    "How a far tile is lit, read at the load: off, a caster traced and cascaded as any rigid "
    "instance (ADR-0059); untraced, in no light's ray and no cascade, drawn as before (the "
    "measurement's arm); statistics, untraced with the stand's own light (not built yet, refused) "
    "(renderer.md, \"The far forest\", R412)"};

constexpr u32 k_entry_magic = 0x31544646u;  // "FFT1"

// ---- one mesh's coarsest form -----------------------------------------------------------------

// What a scene mesh draws from infinitely far — every cluster whose parent error is terminal, the
// roots of its DAG: a tree's whole-tree impostor star where its container has one (flora.md, "The
// impostor chain"), the decimated top of any other mesh — as triangles over vertices of its own,
// with the material each came from. For a star, the **cross**: the planes of two of its four
// directions, a right angle apart, and how far the dropped planes' vertices lie from the kept ones
// (the error the star's own level is held to in flora.md, measured the same way).
struct FarForm {
  bool usable = false;
  Vector<Vec3> positions;
  Vector<Vec3> normals;
  Vector<Vec2> uvs;
  Vector<u32> indices;
  Vector<i32> material;  // per triangle, the source mesh's material (-1: none)
  Vector<u8> cross;      // per triangle, 1 when the cross keeps it
  bool star = false;
  f32 cross_error = 0.0f;  // mesh space
  f32 height = 0.0f;       // the whole mesh's vertical extent, mesh space
  u64 hash = 0;            // over every field above: the tile entry's key takes it
  // R537, and in no hash: what the form is, not what it holds. Whether a root fails the LOD test
  // at the hand-off's distance, and the largest geometric error of those that do, mesh space.
  bool unfit = false;
  f32 unfit_error = 0.0f;
};

Vec3 face_normal(const Vec3& a, const Vec3& b, const Vec3& c) noexcept {
  const Vec3 n = cross(b - a, c - a);
  const f32 len = std::sqrt(dot(n, n));
  return len > 0.0f ? n * (1.0f / len) : Vec3{};
}

// `cut` is the hand-off's, in the mesh's own units: every root is held to it by the rule the ring
// forms are cut by (`lod_acceptable_from`, `lod_selects`'s and the cull pass's formula at the worst
// camera), its coverage error included. A root it refuses is one a cull pass that had something
// finer would not draw.
void make_form(const geometry::ClusterLodMesh& dag, const SourceMesh& source,
               const geometry::LodFormCut& cut, FarForm& out) {
  out = FarForm{};
  const geometry::ClusterMesh& mesh = dag.mesh;
  if (mesh.vertices.empty() || dag.lod.size() != mesh.clusters.size()) return;
  f32 lo = mesh.vertices[0].y, hi = lo;
  for (const Vec3& p : mesh.vertices) {
    lo = std::min(lo, p.y);
    hi = std::max(hi, p.y);
  }
  out.height = hi - lo;
  const bool attributes = mesh.attributes.size() == mesh.vertices.size();
  for (u32 c = 0; c < mesh.clusters.size(); ++c) {
    const geometry::ClusterLodDesc& lod = dag.lod[c];
    if (lod.parent_error < geometry::k_lod_terminal_error) continue;
    const f32 coverage = c < source.lod_coverage.size()
                             ? geometry::lod_coverage_own(source.lod_coverage[c])
                             : geometry::k_lod_terminal_error;
    if (!geometry::lod_acceptable_from(lod.own, lod.own_error, coverage, cut)) {
      out.unfit = true;
      out.unfit_error = std::max(out.unfit_error, lod.own_error);
    }
    const geometry::ClusterDesc& cluster = mesh.clusters[c];
    i32 material = -1;
    if (c < source.part_of_cluster.size()) {
      const u32 part = source.part_of_cluster[c];
      if (part < source.part_material.size()) material = source.part_material[part];
    }
    const u32 base = out.positions.size();
    for (u32 v = 0; v < cluster.vertex_count; ++v) {
      const u32 at = cluster.vertex_offset + v;
      out.positions.push_back(mesh.vertices[at]);
      out.normals.push_back(attributes ? geometry::decode_normal_oct(mesh.attributes[at].normal_oct)
                                       : Vec3{0.0f, 1.0f, 0.0f});
      out.uvs.push_back(attributes ? geometry::decode_half2(mesh.attributes[at].uv_half2)
                                   : Vec2{0.0f, 0.0f});
    }
    for (u32 t = 0; t < cluster.triangle_count; ++t) {
      const u32 packed = mesh.triangles[cluster.triangle_offset + t];
      for (u32 k = 0; k < 3; ++k)
        out.indices.push_back(base + geometry::ClusterMesh::unpack(packed, k));
      out.material.push_back(material);
    }
  }
  const u32 triangles = out.indices.size() / 3;
  if (triangles == 0) return;
  out.usable = true;
  // The star: every triangle a vertical plane, in at least three of four directions 45 degrees
  // apart (a plane and its reverse face are one direction).
  constexpr f32 k_quarter = 0.78539816f;
  constexpr f32 k_half_turn = 3.14159265f;
  out.cross.assign(triangles, u8{1});
  bool vertical = true;
  f32 first_azimuth = 0.0f;
  bool have_first = false;
  u32 seen = 0;
  Vector<u32> bin(triangles, 0u);
  for (u32 t = 0; t < triangles && vertical; ++t) {
    const Vec3 n =
        face_normal(out.positions[out.indices[t * 3]], out.positions[out.indices[t * 3 + 1]],
                    out.positions[out.indices[t * 3 + 2]]);
    if (std::fabs(n.y) > 0.2f || (n.x == 0.0f && n.z == 0.0f)) {
      vertical = false;
      break;
    }
    f32 azimuth = std::atan2(n.z, n.x);
    if (azimuth < 0.0f) azimuth += k_half_turn;
    if (azimuth >= k_half_turn) azimuth -= k_half_turn;
    if (!have_first) {
      first_azimuth = azimuth;
      have_first = true;
    }
    const i32 steps = static_cast<i32>(std::lround((azimuth - first_azimuth) / k_quarter));
    bin[t] = static_cast<u32>(((steps % 4) + 4) % 4);
    seen |= 1u << bin[t];
  }
  const u32 directions =
      static_cast<u32>((seen & 1u) + ((seen >> 1) & 1u) + ((seen >> 2) & 1u) + ((seen >> 3) & 1u));
  if (vertical && directions >= 3 && (seen & 5u) != 0) {
    // The kept planes, and how far every vertex of a dropped plane lies from the nearest.
    Vector<Vec4> planes;
    for (u32 t = 0; t < triangles; ++t) {
      out.cross[t] = (bin[t] == 0 || bin[t] == 2) ? u8{1} : u8{0};
      if (out.cross[t] == 0) continue;
      const Vec3 a = out.positions[out.indices[t * 3]];
      const Vec3 n = face_normal(a, out.positions[out.indices[t * 3 + 1]],
                                 out.positions[out.indices[t * 3 + 2]]);
      planes.push_back(Vec4{n.x, n.y, n.z, dot(n, a)});
    }
    f32 error = 0.0f;
    bool dropped = false;
    for (u32 t = 0; t < triangles; ++t) {
      if (out.cross[t] != 0) continue;
      dropped = true;
      for (u32 k = 0; k < 3; ++k) {
        const Vec3 p = out.positions[out.indices[t * 3 + k]];
        f32 nearest = 3.0e38f;
        for (const Vec4& plane : planes)
          nearest = std::min(nearest, std::fabs(dot(Vec3{plane.x, plane.y, plane.z}, p) - plane.w));
        error = std::max(error, nearest);
      }
    }
    if (dropped && !planes.empty() && error > 0.0f && error < 1.0e30f) {
      out.star = true;
      out.cross_error = error;
    }
  }
  if (!out.star) out.cross.assign(triangles, u8{1});
  u64 h = hash_combine(k_far_forest_version, triangles);
  h = hash_bytes(out.positions.data(), out.positions.size() * sizeof(Vec3), h);
  h = hash_bytes(out.normals.data(), out.normals.size() * sizeof(Vec3), h);
  h = hash_bytes(out.uvs.data(), out.uvs.size() * sizeof(Vec2), h);
  h = hash_bytes(out.indices.data(), out.indices.size() * sizeof(u32), h);
  h = hash_bytes(out.material.data(), out.material.size() * sizeof(i32), h);
  h = hash_bytes(out.cross.data(), out.cross.size(), h);
  u32 bits = 0;
  std::memcpy(&bits, &out.cross_error, sizeof(bits));
  out.hash = hash_combine(h, bits);
}

// ---- one far tile ------------------------------------------------------------------------------

// One part of a tile: a material of a mesh over the trees that have it and one tint (R261), so a
// tinted tree's part is a part of its own whose material is the product. Untinted, one part per
// (mesh, material) in the order it always was.
struct FarPart {
  u64 id = 0;    // mesh << 32 | material + 1
  u32 tint = 0;  // `FarForestInstance::tint`
  u32 mesh() const noexcept { return static_cast<u32>(id >> 32); }
  i32 material() const noexcept { return static_cast<i32>(static_cast<u32>(id)) - 1; }
};

struct TileJob {
  // In.
  i32 x = 0;
  i32 z = 0;
  WorldPos corner{};
  Vector<u32> trees;    // instance indices, in the scene's order
  Vector<f32> heights;  // each one's height, metres (W158)
  const FarForestInstance* instances = nullptr;
  const FarForestFit* fits = nullptr;
  const FarForm* forms = nullptr;
  const FarForestOptions* options = nullptr;
  // Out.
  geometry::ClusterLodMesh mesh;
  Vector<u32> part_of_cluster;
  Vector<FarPart> parts;  // by id, then tint: the tile's materials
  u64 key = 0;
  u32 triangles = 0;
  bool hit = false;
  bool ok = false;
  std::string error;
};

u64 part_id(u32 mesh, i32 material) noexcept {
  return (u64{mesh} << 32) | static_cast<u32>(material + 1);
}

// **How a far tile leans** (W158; renderer.md, "The far forest leans"): one shear holds every tree
// of the tile, so its pivot is the trees' foot height that leaves the least error, the mean
// weighted by each tree's height squared (a tree's vertices count in a least-squares shear by their
// height squared), and its lean is the trees' own by the same weights, a share per source mesh.
// Taken from the placements, which every load has whether its tiles were cached or built.
void tile_lean_mix(const TileJob& job, std::span<const FarForestInstance> instances,
                   Vector<FarTileMix>& mix, FarForestTile& tile) {
  tile.mix_begin = mix.size();
  f64 sum = 0.0;
  f64 foot = 0.0;
  for (u32 k = 0; k < job.trees.size(); ++k) {
    const FarForestInstance& instance = instances[job.trees[k]];
    const f64 w = static_cast<f64>(job.heights[k]) * static_cast<f64>(job.heights[k]);
    sum += w;
    foot += w * (instance.origin.y + static_cast<f64>(instance.transform.position.y));
    u32 at = tile.mix_begin;
    while (at < mix.size() && mix[at].mesh != instance.mesh)
      ++at;
    if (at == mix.size()) mix.push_back(FarTileMix{instance.mesh, 0.0f});
    mix[at].weight += static_cast<f32>(w);
  }
  tile.mix_count = mix.size() - tile.mix_begin;
  tile.foot_y = sum > 0.0 ? static_cast<f32>(foot / sum) : 0.0f;
  // The feet's spread about that pivot by the same weights (W158-2): what a lean slides them by.
  f64 spread = 0.0;
  for (u32 k = 0; k < job.trees.size() && sum > 0.0; ++k) {
    const FarForestInstance& instance = instances[job.trees[k]];
    const f64 w = static_cast<f64>(job.heights[k]) * static_cast<f64>(job.heights[k]);
    const f64 off = instance.origin.y + static_cast<f64>(instance.transform.position.y) -
                    static_cast<f64>(tile.foot_y);
    spread += w * off * off;
  }
  tile.foot_spread = sum > 0.0 ? static_cast<f32>(std::sqrt(spread / sum)) : 0.0f;
  for (u32 at = tile.mix_begin; at < mix.size(); ++at)
    mix[at].weight = sum > 0.0 ? static_cast<f32>(static_cast<f64>(mix[at].weight) / sum) : 0.0f;
}

// The linear part an instance's points go through (its rotation and scale after the mesh's fit)
// and its translation from the tile's corner, in metres, the sum taken in f64.
struct Placement {
  Mat4 linear;
  Vec3 offset;
  Vec3 inverse_scale;
  Quat rotation;
};
Placement placement_of(const FarForestInstance& instance, const FarForestFit& fit,
                       const WorldPos& corner) noexcept {
  Placement out;
  Transform3 t = instance.transform;
  const Vec3 position = t.position;
  t.position = Vec3{};
  out.linear =
      mat4_from_transform(t) * (scaling(Vec3{fit.scale, fit.scale, fit.scale}) *
                                translation(Vec3{-fit.anchor.x, -fit.anchor.y, -fit.anchor.z}));
  out.offset = Vec3{static_cast<f32>(instance.origin.x + static_cast<f64>(position.x) - corner.x),
                    static_cast<f32>(instance.origin.y + static_cast<f64>(position.y) - corner.y),
                    static_cast<f32>(instance.origin.z + static_cast<f64>(position.z) - corner.z)};
  const Vec3 s = instance.transform.scale;
  out.inverse_scale = Vec3{s.x != 0.0f ? 1.0f / s.x : 0.0f, s.y != 0.0f ? 1.0f / s.y : 0.0f,
                           s.z != 0.0f ? 1.0f / s.z : 0.0f};
  out.rotation = instance.transform.rotation;
  return out;
}

f32 largest_scale(const Vec3& s) noexcept {
  return std::max(std::fabs(s.x), std::max(std::fabs(s.y), std::fabs(s.z)));
}

u64 tile_key_of(const TileJob& job) noexcept {
  u64 h = hash_combine(k_far_forest_version, far_tile_key(job.x, job.z));
  u32 bits = 0;
  std::memcpy(&bits, &job.options->tile_size, sizeof(bits));
  h = hash_combine(h, bits);
  for (const u32 i : job.trees) {
    const FarForestInstance& instance = job.instances[i];
    const FarForestFit& fit = job.fits[instance.mesh];
    h = hash_combine(h, job.forms[instance.mesh].hash);
    h = hash_bytes(&fit.scale, sizeof(f32), h);
    h = hash_bytes(&fit.anchor, sizeof(Vec3), h);
    h = hash_bytes(&instance.transform.position, sizeof(Vec3), h);
    h = hash_bytes(&instance.transform.rotation, sizeof(Quat), h);
    h = hash_bytes(&instance.transform.scale, sizeof(Vec3), h);
    h = hash_bytes(&instance.origin, sizeof(WorldPos), h);
    // R261: a tint splits the tile's parts. Only where there is one, so an untinted tile's key and
    // its entry are what they were.
    if (instance.tint != 0) h = hash_combine(h, instance.tint);
  }
  return h;
}

std::string entry_path(const std::string& ddc, u64 key) {
  char name[40];
  std::snprintf(name, sizeof(name), "%016llx.far", static_cast<unsigned long long>(key));
  return io::join_path(io::join_path(ddc, "far_forest"), name);
}

template <typename T>
void put(std::string& out, const T* data, usize count) {
  const u32 n = static_cast<u32>(count);
  out.append(reinterpret_cast<const char*>(&n), sizeof(n));
  if (count > 0) out.append(reinterpret_cast<const char*>(data), count * sizeof(T));
}
template <typename T>
void put_one(std::string& out, const T& value) {
  out.append(reinterpret_cast<const char*>(&value), sizeof(T));
}

struct Reader {
  const std::string& bytes;
  usize at = 0;
  bool ok = true;
  template <typename T>
  void one(T& value) {
    if (!ok || at + sizeof(T) > bytes.size()) {
      ok = false;
      return;
    }
    std::memcpy(&value, bytes.data() + at, sizeof(T));
    at += sizeof(T);
  }
  template <typename T>
  void many(Vector<T>& out) {
    u32 n = 0;
    one(n);
    if (!ok || at + u64{n} * sizeof(T) > bytes.size()) {
      ok = false;
      return;
    }
    out.resize(n);
    if (n > 0) std::memcpy(out.data(), bytes.data() + at, u64{n} * sizeof(T));
    at += u64{n} * sizeof(T);
  }
};

bool read_entry(const std::string& path, u64 key, geometry::ClusterLodMesh& mesh,
                Vector<u32>& part_of_cluster) {
  std::string bytes;
  if (io::read_file(path, bytes) != io::Status::Ok) return false;
  Reader r{bytes};
  u32 magic = 0, version = 0;
  u64 stored = 0;
  r.one(magic);
  r.one(version);
  r.one(stored);
  if (!r.ok || magic != k_entry_magic || version != k_far_forest_version || stored != key)
    return false;
  geometry::ClusterLodMesh m;
  r.many(m.mesh.clusters);
  r.many(m.lod);
  r.many(m.level_cluster_counts);
  r.many(m.mesh.vertices);
  r.many(m.mesh.vertex_source);
  r.many(m.mesh.attributes);
  r.many(m.mesh.triangles);
  r.many(m.mesh.quantized);
  r.one(m.mesh.quant_origin);
  r.one(m.mesh.quant_scale);
  r.one(m.group_count);
  r.one(m.leaf_triangle_count);
  r.one(m.mesh.source_vertex_count);
  r.one(m.mesh.source_triangle_count);
  Vector<u32> parts;
  r.many(parts);
  if (!r.ok || r.at != bytes.size() || parts.size() != m.mesh.clusters.size() ||
      m.lod.size() != m.mesh.clusters.size() || m.mesh.attributes.size() != m.mesh.vertices.size())
    return false;
  // **A cluster's ranges against the streams, as a `.clusters` file's are** (T198; T187's class):
  // an entry is derived data whose key is no MAC, and its offsets become device addresses and CPU
  // indices once the tile is merged. A cluster past a stream, a triangle naming a vertex its
  // cluster lacks, or a quantized stream that is not three coordinates a vertex (and the one pad
  // word) is a miss, built again.
  const u64 coordinates = u64{m.mesh.vertices.size()} * 3;
  if (m.mesh.quantized.size() != coordinates && m.mesh.quantized.size() != coordinates + 1)
    return false;
  for (const geometry::ClusterDesc& cluster : m.mesh.clusters) {
    if (u64{cluster.vertex_offset} + cluster.vertex_count > m.mesh.vertices.size() ||
        u64{cluster.triangle_offset} + cluster.triangle_count > m.mesh.triangles.size())
      return false;
    for (u32 t = 0; t < cluster.triangle_count; ++t) {
      const u32 packed = m.mesh.triangles[cluster.triangle_offset + t];
      for (u32 k = 0; k < 3; ++k)
        if (geometry::ClusterMesh::unpack(packed, k) >= cluster.vertex_count) return false;
    }
  }
  mesh = std::move(m);
  part_of_cluster = std::move(parts);
  return true;
}

// One part of a tile — one material of one mesh, over every tree of the tile that has it and the
// part's tint — as a DAG: with a cross level when the mesh's form is a star (an element a tree, the
// cross held to the largest of its trees' measured errors), else one level of clusters that never
// coarsen, their error 0: **the finest the tile has**, not what the form is off the mesh by. That
// is what the mesh itself draws from the hand-off's distance only when its roots pass there
// (`FarForm::unfit`, R537).
bool build_part(const TileJob& job, const FarPart& part, geometry::ClusterLodMesh& out,
                u32& triangles, std::string& error) {
  const u32 mesh_index = part.mesh();
  const i32 material = part.material();
  const FarForm& form = job.forms[mesh_index];
  Vector<Vec3> positions;
  Vector<Vec3> normals;
  Vector<Vec2> uvs;
  Vector<u32> indices;
  Vector<u32> element;
  Vector<u32> cross_indices;
  Vector<u32> cross_element;
  u32 trees = 0;
  f32 cross_error = 0.0f;
  for (const u32 i : job.trees) {
    const FarForestInstance& instance = job.instances[i];
    if (instance.mesh != mesh_index || instance.tint != part.tint) continue;
    bool has = false;
    for (const i32 m : form.material)
      has = has || m == material;
    if (!has) continue;
    const Placement p = placement_of(instance, job.fits[mesh_index], job.corner);
    const u32 base = positions.size();
    for (u32 v = 0; v < form.positions.size(); ++v) {
      positions.push_back(transform_point(p.linear, form.positions[v]) + p.offset);
      const Vec3 n = form.normals[v];
      normals.push_back(
          normalize(rotate(p.rotation, Vec3{n.x * p.inverse_scale.x, n.y * p.inverse_scale.y,
                                            n.z * p.inverse_scale.z})));
      uvs.push_back(form.uvs[v]);
    }
    for (u32 t = 0; t < form.material.size(); ++t) {
      if (form.material[t] != material) continue;
      for (u32 k = 0; k < 3; ++k)
        indices.push_back(base + form.indices[t * 3 + k]);
      element.push_back(trees);
      if (form.star && form.cross[t] != 0) {
        for (u32 k = 0; k < 3; ++k)
          cross_indices.push_back(base + form.indices[t * 3 + k]);
        cross_element.push_back(trees);
      }
    }
    cross_error = std::max(cross_error, form.cross_error * job.fits[mesh_index].scale *
                                            largest_scale(instance.transform.scale));
    ++trees;
  }
  triangles = indices.size() / 3;
  geometry::AttributeSource attributes;
  attributes.normals = std::span<const Vec3>(normals.data(), normals.size());
  attributes.uvs = std::span<const Vec2>(uvs.data(), uvs.size());
  geometry::ClusterLodOptions options;
  options.normal_cones = false;  // the planes are two-sided: a cone would cull a seen face
  // Every tree of the part keeps a cross only when every one does (an element of the level is a
  // tree, and the level must hold every element).
  bool cross = form.star && cross_error > 0.0f && !cross_indices.empty();
  if (cross) {
    Vector<u8> has(trees, u8{0});
    for (const u32 e : cross_element)
      has[e] = 1;
    for (const u8 h : has)
      cross = cross && h != 0;
  }
  if (cross) {
    geometry::ClusterLodHierarchyLevel level;
    level.indices = std::span<const u32>(cross_indices.data(), cross_indices.size());
    level.element_of_triangle = std::span<const u32>(cross_element.data(), cross_element.size());
    level.elements = trees;
    level.error = cross_error;
    if (!geometry::build_cluster_lod_hierarchy(
            std::span<const Vec3>(positions.data(), positions.size()),
            std::span<const u32>(indices.data(), indices.size()),
            std::span<const u32>(element.data(), element.size()),
            std::span<const geometry::ClusterLodHierarchyLevel>(&level, 1), options, out, &error,
            attributes)) {
      return false;
    }
    return true;
  }
  geometry::ClusterBuildOptions build;
  build.max_vertices = options.max_vertices;
  build.max_triangles = options.max_triangles & ~3u;
  build.normal_cones = false;
  out = geometry::ClusterLodMesh{};
  if (!geometry::build_clusters(std::span<const Vec3>(positions.data(), positions.size()),
                                std::span<const u32>(indices.data(), indices.size()), build,
                                out.mesh, &error, attributes)) {
    return false;
  }
  for (u32 c = 0; c < out.mesh.clusters.size(); ++c) {
    const geometry::ClusterDesc& cluster = out.mesh.clusters[c];
    geometry::ClusterLodDesc lod;
    lod.own = Vec4{cluster.center.x, cluster.center.y, cluster.center.z, cluster.radius};
    lod.parent = lod.own;
    lod.own_error = 0.0f;
    lod.parent_error = geometry::k_lod_terminal_error;
    lod.level = 0;
    lod.group = c;
    out.lod.push_back(lod);
  }
  out.level_cluster_counts.push_back(out.mesh.clusters.size());
  out.group_count = out.mesh.clusters.size();
  out.leaf_triangle_count = triangles;
  return true;
}

void run_tile(void* data) {
  TileJob& job = *static_cast<TileJob*>(data);
  // The tile's parts, sorted: what the entry's part numbers and the composite materials mean.
  for (const u32 i : job.trees) {
    const FarForestInstance& instance = job.instances[i];
    for (const i32 m : job.forms[instance.mesh].material)
      job.parts.push_back(FarPart{part_id(instance.mesh, m), instance.tint});
  }
  std::sort(job.parts.begin(), job.parts.end(), [](const FarPart& a, const FarPart& b) {
    return a.id != b.id ? a.id < b.id : a.tint < b.tint;
  });
  job.parts.erase(std::unique(job.parts.begin(), job.parts.end(),
                              [](const FarPart& a, const FarPart& b) {
                                return a.id == b.id && a.tint == b.tint;
                              }),
                  job.parts.end());
  job.key = tile_key_of(job);
  const FarForestOptions& options = *job.options;
  const std::string path =
      options.cache && !options.ddc.empty() ? entry_path(options.ddc, job.key) : std::string();
  if (!path.empty() && read_entry(path, job.key, job.mesh, job.part_of_cluster)) {
    // Every cluster's part one of this tile's, compared as it is (T194): the count of parts used,
    // `p + 1`, wrapped to 0 for a part index of 0xFFFFFFFF and passed an entry naming a part 4
    // billion past the tile's.
    bool parts_known = true;
    for (const u32 p : job.part_of_cluster)
      parts_known = parts_known && p < job.parts.size();
    if (parts_known) {
      job.triangles = job.mesh.leaf_triangle_count;
      job.hit = true;
      job.ok = true;
      return;
    }
  }
  Vector<geometry::ClusterLodMesh> built(job.parts.size());
  job.triangles = 0;
  for (u32 p = 0; p < job.parts.size(); ++p) {
    u32 triangles = 0;
    if (!build_part(job, job.parts[p], built[p], triangles, job.error)) {
      job.error =
          "far tile (" + std::to_string(job.x) + ", " + std::to_string(job.z) + "): " + job.error;
      return;
    }
    job.triangles += triangles;
  }
  if (built.size() == 1) {
    job.mesh = std::move(built[0]);
    job.part_of_cluster.assign(job.mesh.mesh.clusters.size(), 0u);
  } else if (!geometry::merge_cluster_lod(
                 std::span<const geometry::ClusterLodMesh>(built.data(), built.size()), job.mesh,
                 &job.part_of_cluster, &job.error)) {
    job.error =
        "far tile (" + std::to_string(job.x) + ", " + std::to_string(job.z) + "): " + job.error;
    return;
  }
  job.mesh.leaf_triangle_count = job.triangles;
  geometry::quantize_positions(job.mesh.mesh);  // one grid over the merged parts
  job.ok = true;
  if (path.empty()) return;
  std::string bytes;
  put_one(bytes, k_entry_magic);
  put_one(bytes, k_far_forest_version);
  put_one(bytes, job.key);
  far_tile_bytes(job.mesh,
                 std::span<const u32>(job.part_of_cluster.data(), job.part_of_cluster.size()),
                 bytes);
  // A cache that cannot be written costs the next run a build and nothing else.
  if (io::make_directories(io::parent_path(path)) == io::Status::Ok)
    (void)io::write_file_atomic(path, bytes);
}

// The tile's materials as one source mesh: each part's material copied from its mesh with the
// images it samples, which keep their built textures' records and none of their bytes — the
// species' own mesh uploaded those textures, and the GPU scene finds them again by key
// (renderer.md, "One upload per distinct image"). With no derived-data cache there are no records
// to find them by, and the bytes are copied.
void make_source(const TileJob& job, std::span<const SourceMesh> sources, SourceMesh& out) {
  out = SourceMesh{};
  out.cache = "none";
  for (u32 p = 0; p < job.parts.size(); ++p) {
    const u32 mesh = job.parts[p].mesh();
    const i32 material = job.parts[p].material();
    out.part_material.push_back(material < 0 ? -1 : static_cast<i32>(out.data.materials.size()));
    if (material < 0) continue;
    const SourceMesh& source = sources[mesh];
    if (out.texture_ddc.empty()) out.texture_ddc = source.texture_ddc;
    assets::Material copy = source.data.materials[static_cast<u32>(material)];
    if (job.parts[p].tint != 0) {  // R261: the factor its instances' tint makes of it near
      const Vec3 tint = gfx::unpack_instance_tint(job.parts[p].tint);
      copy.base_color.x *= tint.x;
      copy.base_color.y *= tint.y;
      copy.base_color.z *= tint.z;
    }
    const bool records = source.textures.size() == source.data.images.size();
    for (i32* image : {&copy.base_color_image, &copy.metallic_roughness_image, &copy.normal_image,
                       &copy.occlusion_image, &copy.emissive_image}) {
      if (*image < 0 || static_cast<u32>(*image) >= source.data.images.size()) {
        *image = -1;
        continue;
      }
      const u32 original = static_cast<u32>(*image);
      const assets::ImageRef& ref = source.data.images[original];
      assets::ImageRef carried;
      carried.name = ref.name;
      carried.mime_type = ref.mime_type;
      // A path is relative to its own mesh's directory, which the composite does not have.
      carried.uri = ref.uri.empty() || source.image_dir.empty() || io::is_absolute_path(ref.uri)
                        ? ref.uri
                        : io::join_path(source.image_dir, ref.uri);
      if (!records || source.texture_ddc.empty()) carried.bytes = ref.bytes;
      *image = static_cast<i32>(out.data.images.size());
      out.data.images.push_back(std::move(carried));
      out.textures.push_back(records ? source.textures[original] : geometry::ClusterFileTexture{});
    }
    out.data.materials.push_back(std::move(copy));
  }
}

// ---- which instances, and the ones that stand for themselves (R537) ----------------------------

// An instance the far forest draws, and the key of the world tile it stands on.
struct Taken {
  u64 key = 0;
  u32 instance = 0;
  f32 height = 0.0f;  // metres, as placed (W158: the tile's lean weighs its trees by it)
};

u64 tile_of(const FarForestInstance& instance, f32 tile_size) noexcept {
  const f64 x = instance.origin.x + static_cast<f64>(instance.transform.position.x);
  const f64 z = instance.origin.z + static_cast<f64>(instance.transform.position.z);
  const f64 tile = static_cast<f64>(tile_size);
  return far_tile_key(static_cast<i32>(std::floor(x / tile)),
                      static_cast<i32>(std::floor(z / tile)));
}

// Whether the outermost ring's form `form` may be an instance of the prefix. Not one that carries
// the motion contract, whatever its ring says of it: `form_rigid` is the tail's word, and the
// prefix poses every instance of a mesh with motion (`GpuScene`'s records at the load), so each
// would hold a deform record and its padding for the whole run.
bool stands_in(const FarForestScene& scene, u32 form) noexcept {
  return form < scene.dags.size() && form < scene.sources.size() &&
         !scene.sources[form].has_motion();
}

// The stand-ins after the tiles' instances: one a streamed instance, its form placed exactly as the
// scene placed its mesh (a form is fitted as its source is), in tile order and the scene's within
// one, and each tile's run.
void append_stand_ins(Vector<Taken>& standing, std::span<const FarForestInstance> instances,
                      std::span<const FarForestFit> fits, const FarForestScene& scene,
                      FarForestData& out) {
  if (standing.empty()) return;
  std::stable_sort(standing.begin(), standing.end(),
                   [](const Taken& a, const Taken& b) { return a.key < b.key; });
  out.stand_ins.reserve(standing.size());
  for (const Taken& t : standing) {
    const FarForestInstance& instance = instances[t.instance];
    FarStandIn stand;
    stand.instance = scene.prefix.size();
    stand.mesh = fits[instance.mesh].ring_form;
    stand.tint = instance.tint;
    stand.transform = instance.transform;
    stand.origin = instance.origin;
    if (out.stand_in_tiles.empty() || out.stand_in_tiles.back().key != t.key)
      out.stand_in_tiles.push_back(FarStandInTile{t.key, out.stand_ins.size(), 0});
    ++out.stand_in_tiles.back().count;
    scene.prefix.push_back(far_stand_in_placement(stand, true));
    out.stand_ins.push_back(stand);
  }
}

// What the coarsest forms are worth at the hand-off, said once a load (R537): with the setting off
// too, so a scene's figures are in its log before anyone turns it on.
void log_fitness(const FarForestOptions& options, const FarForestScene& scene,
                 const FarForestStats& stats) {
  std::string_view worst;
  if (stats.worst_mesh < scene.mesh_info.size()) worst = scene.mesh_info[stats.worst_mesh].name;
  ENGINE_LOG_INFO(log_renderer, "far forest coarsest forms held to the hand-off",
                  log::field("distance_m", options.hand_off.distance),
                  log::field("proj_scale", options.hand_off.proj_scale),
                  log::field("threshold_px", options.hand_off.threshold_px),
                  log::field("unfit_meshes", stats.unfit_meshes),
                  log::field("unfit_instances", stats.unfit_instances),
                  log::field("worst_error_m", stats.worst_error_m), log::field("worst_mesh", worst),
                  log::field("heavy_meshes", stats.heavy_meshes),
                  log::field("heavy_instances", stats.skipped_heavy),
                  log::field("skipped_textures", stats.skipped_textures),
                  log::field("stand_ins", stats.stand_ins),
                  log::field("left_merged", stats.left_merged),
                  log::field("left_undrawn", stats.left_undrawn),
                  log::field("unfit_as_ring_form", options.unfit_as_ring_form));
}

}  // namespace

bool far_forest_tunables(FarForestOptions& out, std::string& error) {
  out.min_height_m = static_cast<f32>(far_min_height.get());
  out.max_triangles = static_cast<u32>(far_max_triangles.get());
  out.stand_light = far_stand_light.get();
  out.unfit_as_ring_form = far_unfit_as_ring_form.get();
  if (out.stand_light == FarStandLight::Statistics) {
    // Refused by name, never read as `untraced` (R412): the stand's term in the resolve is not
    // built, and a far stand with neither rays nor that term would be lit as if nothing stood
    // between its crowns and the sun.
    error =
        "renderer.far_forest.stand_light=statistics is not built yet (R412): the stand's own light "
        "is still to come; use off or untraced";
    return false;
  }
  return true;
}

u32 far_stand_policy(FarStandLight light) noexcept {
  if (light == FarStandLight::Off) return 0u;
  return gfx::k_instance_untraced | (1u << gfx::k_instance_cascade_shift);
}

void far_tile_bytes(const geometry::ClusterLodMesh& mesh, std::span<const u32> part_of_cluster,
                    std::string& out) {
  put(out, mesh.mesh.clusters.data(), mesh.mesh.clusters.size());
  put(out, mesh.lod.data(), mesh.lod.size());
  put(out, mesh.level_cluster_counts.data(), mesh.level_cluster_counts.size());
  put(out, mesh.mesh.vertices.data(), mesh.mesh.vertices.size());
  put(out, mesh.mesh.vertex_source.data(), mesh.mesh.vertex_source.size());
  put(out, mesh.mesh.attributes.data(), mesh.mesh.attributes.size());
  put(out, mesh.mesh.triangles.data(), mesh.mesh.triangles.size());
  put(out, mesh.mesh.quantized.data(), mesh.mesh.quantized.size());
  put_one(out, mesh.mesh.quant_origin);
  put_one(out, mesh.mesh.quant_scale);
  put_one(out, mesh.group_count);
  put_one(out, mesh.leaf_triangle_count);
  put_one(out, mesh.mesh.source_vertex_count);
  put_one(out, mesh.mesh.source_triangle_count);
  put(out, part_of_cluster.data(), part_of_cluster.size());
}

bool build_far_forest(std::span<const FarForestInstance> instances,
                      std::span<const FarForestFit> fits, const FarForestOptions& options,
                      FarForestScene scene, FarForestData& out, std::string& error) {
  const i64 started = time::monotonic_ns();
  out = FarForestData{};
  out.tile_size = options.tile_size;
  out.stand_light = options.stand_light;  // R412: a policy, never a mesh's bytes or key
  if (instances.empty() || !(options.tile_size > 0.0f)) return true;
  // Each mesh's coarsest form, once, and whether its instances may take it.
  const u32 mesh_count = scene.dags.size();
  Vector<FarForm> forms(mesh_count);
  Vector<u8> made(mesh_count, u8{0});
  Vector<u8> textured(mesh_count, u8{1});
  Vector<Taken> taken;
  Vector<Taken> standing;  // R537: the stand-ins; empty, and no allocation, with the setting off
  for (u32 i = 0; i < instances.size(); ++i) {
    const FarForestInstance& instance = instances[i];
    const u32 m = instance.mesh;
    if (m >= mesh_count || m >= fits.size() || m >= scene.sources.size()) continue;
    if (made[m] == 0) {
      made[m] = 1;
      // The hand-off's cut in the mesh's own units, as `stream_authored` takes a ring's (R537).
      geometry::LodFormCut cut = options.hand_off;
      cut.origin = fits[m].anchor;
      const f32 units = fits[m].scale * fits[m].scale_max;
      cut.distance = units > 0.0f ? options.hand_off.distance / units : 0.0f;
      make_form(scene.dags[m], scene.sources[m], cut, forms[m]);
      // The built textures a composite needs (`make_source`): every image the form's materials
      // sample has a record, or the load reads no cache and the bytes go along.
      const SourceMesh& source = scene.sources[m];
      if (!source.texture_ddc.empty() && source.textures.size() != source.data.images.size()) {
        for (const i32 material : forms[m].material) {
          if (material >= 0) textured[m] = 0;
        }
      }
    }
    const FarForm& form = forms[m];
    if (!form.usable) continue;
    const f32 height = form.height * fits[m].scale * largest_scale(instance.transform.scale);
    if (height < options.min_height_m) {
      ++out.stats.skipped_small;
      continue;
    }
    // R537: what the coarsest form does not stand for, counted whatever the setting says; a mesh
    // once, by the first instance of it that is tall enough.
    const bool heavy = form.indices.size() / 3 > options.max_triangles;
    if (made[m] == 1) {
      made[m] = 2;
      out.stats.heavy_meshes += heavy ? 1u : 0u;
      out.stats.unfit_meshes += form.unfit ? 1u : 0u;
      const f32 metres = form.unfit_error * fits[m].scale * fits[m].scale_max;
      if (form.unfit && form.unfit_error < geometry::k_lod_terminal_error &&
          (out.stats.worst_mesh == ~0u || metres > out.stats.worst_error_m)) {
        out.stats.worst_error_m = metres;
        out.stats.worst_mesh = m;
      }
    }
    out.stats.unfit_instances += form.unfit ? 1u : 0u;
    out.stats.skipped_heavy += heavy ? 1u : 0u;
    if (options.unfit_as_ring_form && (heavy || form.unfit)) {
      if (stands_in(scene, fits[m].ring_form)) {
        standing.push_back(Taken{tile_of(instance, options.tile_size), i, height});
        continue;
      }
      if (heavy || textured[m] == 0)
        ++out.stats.left_undrawn;
      else
        ++out.stats.left_merged;
    }
    if (heavy) continue;
    if (textured[m] == 0) {
      ++out.stats.skipped_textures;
      continue;
    }
    taken.push_back(Taken{tile_of(instance, options.tile_size), i, height});
  }
  out.stats.stand_ins = standing.size();
  log_fitness(options, scene, out.stats);
  if (taken.empty()) {
    append_stand_ins(standing, instances, fits, scene, out);
    return true;
  }
  // By tile, in the scene's order within one: a tile's mesh is a function of its trees in order.
  std::stable_sort(taken.begin(), taken.end(),
                   [](const Taken& a, const Taken& b) { return a.key < b.key; });
  Vector<TileJob> jobs;
  for (u32 i = 0; i < taken.size();) {
    TileJob job;
    const u64 key = taken[i].key;
    job.x = static_cast<i32>(static_cast<u32>(key >> 32) ^ 0x80000000u);
    job.z = static_cast<i32>(static_cast<u32>(key) ^ 0x80000000u);
    const f64 tile = static_cast<f64>(options.tile_size);
    job.corner = WorldPos{static_cast<f64>(job.x) * tile, 0.0, static_cast<f64>(job.z) * tile};
    job.instances = instances.data();
    job.fits = fits.data();
    job.forms = forms.data();
    job.options = &options;
    for (; i < taken.size() && taken[i].key == key; ++i) {
      job.trees.push_back(taken[i].instance);
      job.heights.push_back(taken[i].height);
    }
    jobs.push_back(std::move(job));
  }
  if (options.pool != nullptr && jobs.size() > 1) {
    Vector<jobs::Job> list;
    list.reserve(jobs.size());
    jobs::Counter counter;
    for (TileJob& job : jobs)
      list.push_back(jobs::Job{run_tile, &job, &counter});
    options.pool->schedule(jobs::Pool::Performance,
                           std::span<const jobs::Job>(list.data(), list.size()), counter);
    options.pool->wait(counter);
  } else {
    for (TileJob& job : jobs)
      run_tile(&job);
  }
  for (TileJob& job : jobs) {
    if (!job.ok) {
      error = job.error;
      return false;
    }
  }
  // Appended in tile order: a mesh, its description and its source, and its instance at its corner.
  Vector<u8> used(mesh_count, u8{0});
  for (TileJob& job : jobs) {
    FarForestTile tile;
    tile.key = far_tile_key(job.x, job.z);
    tile.x = job.x;
    tile.z = job.z;
    tile.mesh = scene.dags.size();
    tile.instance = scene.prefix.size();
    tile.trees = job.trees.size();
    tile.triangles = job.triangles;
    tile.corner = job.corner;
    tile_lean_mix(job, instances, out.mix, tile);
    SourceMesh source;
    make_source(job, std::span<const SourceMesh>(scene.sources.data(), scene.sources.size()),
                source);
    source.part_of_cluster = std::move(job.part_of_cluster);
    source.path = "far forest (" + std::to_string(job.x) + ", " + std::to_string(job.z) + ")";
    SceneMeshInfo info;
    info.name = source.path;
    info.origin = "far forest";
    out.stats.clusters += job.mesh.mesh.clusters.size();
    out.stats.triangles += job.triangles;
    out.stats.trees += tile.trees;
    out.stats.cache_hits += job.hit ? 1u : 0u;
    out.stats.cache_misses += job.hit ? 0u : 1u;
    for (const u32 i : job.trees)
      used[instances[i].mesh] = 1;
    scene.meshes.push_back(source.path);
    scene.mesh_info.push_back(std::move(info));
    scene.sources.push_back(std::move(source));
    scene.dags.push_back(std::move(job.mesh));
    if (!scene.form_source.empty()) {
      scene.form_source.push_back(tile.mesh);
      scene.form_rigid.push_back(1);
    }
    SceneInstance instance;
    instance.mesh = tile.mesh;
    instance.origin = tile.corner;
    scene.prefix.push_back(instance);
    out.tiles.push_back(tile);
  }
  append_stand_ins(standing, instances, fits, scene, out);
  for (const u8 u : used)
    out.stats.meshes += u;
  out.stats.tiles = out.tiles.size();
  out.stats.build_ms = static_cast<f64>(time::monotonic_ns() - started) / 1.0e6;
  ENGINE_LOG_INFO(
      log_renderer, "far forest built", log::field("tiles", out.stats.tiles),
      log::field("trees", out.stats.trees), log::field("meshes", out.stats.meshes),
      log::field("triangles", out.stats.triangles), log::field("clusters", out.stats.clusters),
      log::field("skipped_small", out.stats.skipped_small),
      log::field("skipped_heavy", out.stats.skipped_heavy),
      log::field("skipped_textures", out.stats.skipped_textures),
      log::field("cache_hits", out.stats.cache_hits),
      log::field("cache_misses", out.stats.cache_misses), log::field("ms", out.stats.build_ms),
      log::field("stand_light", k_stand_light_choices[static_cast<u32>(out.stand_light)]));
  return true;
}

// ---- the hand-off ------------------------------------------------------------------------------

SceneInstance far_tile_placement(const FarForestTile& tile, bool drawn) noexcept {
  SceneInstance out;
  out.mesh = tile.mesh;
  out.origin = drawn ? tile.corner : WorldPos{tile.corner.x, k_far_park_depth_m, tile.corner.z};
  return out;
}

SceneInstance far_stand_in_placement(const FarStandIn& stand, bool drawn) noexcept {
  SceneInstance out;
  out.mesh = stand.mesh;
  out.transform = stand.transform;
  out.origin = stand.origin;
  if (!drawn) out.origin.y = k_far_park_depth_m;
  return out;
}

void FarForestHandOff::reset(const FarForestData* data) {
  data_ = data;
  const u32 n = data != nullptr ? data->tiles.size() : 0u;
  const u32 runs = data != nullptr ? data->stand_in_tiles.size() : 0u;
  const u32 stand_ins = data != nullptr ? data->stand_ins.size() : 0u;
  drawn_.assign(n, u8{1});
  wanted_.assign(n, u8{1});
  run_drawn_.assign(runs, u8{1});
  run_wanted_.assign(runs, u8{1});
  indices_.clear();
  indices_.reserve(n + stand_ins);
  placements_.clear();
  placements_.reserve(n + stand_ins);
  drawn_count_ = n;
}

u32 FarForestHandOff::hand_over(std::span<const DynamicBlock> blocks) {
  indices_.clear();
  placements_.clear();
  if (!active()) return 0;
  const Vector<FarForestTile>& tiles = data_->tiles;
  for (u32 t = 0; t < tiles.size(); ++t)
    wanted_[t] = 1;
  for (const DynamicBlock& block : blocks) {
    if (block.count == 0) continue;
    // The tiles are sorted by key: a block names at most one.
    u32 lo = 0, hi = tiles.size();
    while (lo < hi) {
      const u32 mid = lo + (hi - lo) / 2;
      if (tiles[mid].key < block.key)
        lo = mid + 1;
      else
        hi = mid;
    }
    if (lo < tiles.size() && tiles[lo].key == block.key) wanted_[lo] = 0;
  }
  for (u32 t = 0; t < tiles.size(); ++t) {
    if (wanted_[t] == drawn_[t]) continue;
    indices_.push_back(tiles[t].instance);
    placements_.push_back(far_tile_placement(tiles[t], wanted_[t] != 0));
  }
  if (!data_->stand_in_tiles.empty()) hand_over_stand_ins(blocks);
  return indices_.size();
}

// R537: a tile's stand-ins move with it, by the same rule over the same blocks. Their runs are
// looked up apart from the tiles, since a tile may have either without the other.
void FarForestHandOff::hand_over_stand_ins(std::span<const DynamicBlock> blocks) {
  const Vector<FarStandInTile>& runs = data_->stand_in_tiles;
  for (u32 r = 0; r < runs.size(); ++r)
    run_wanted_[r] = 1;
  for (const DynamicBlock& block : blocks) {
    if (block.count == 0) continue;
    const FarStandInTile* at =
        std::lower_bound(runs.begin(), runs.end(), block.key,
                         [](const FarStandInTile& run, u64 key) { return run.key < key; });
    if (at == runs.end() || at->key != block.key) continue;
    run_wanted_[static_cast<u32>(at - runs.begin())] = 0;
  }
  for (u32 r = 0; r < runs.size(); ++r) {
    if (run_wanted_[r] == run_drawn_[r]) continue;
    for (u32 k = runs[r].first; k < runs[r].first + runs[r].count; ++k) {
      const FarStandIn& stand = data_->stand_ins[k];
      indices_.push_back(stand.instance);
      placements_.push_back(far_stand_in_placement(stand, run_wanted_[r] != 0));
    }
  }
}

void FarForestHandOff::commit() noexcept {
  drawn_count_ = 0;
  for (u32 t = 0; t < drawn_.size(); ++t) {
    drawn_[t] = wanted_[t];
    drawn_count_ += drawn_[t];
  }
  for (u32 r = 0; r < run_drawn_.size(); ++r)
    run_drawn_[r] = run_wanted_[r];
}

}  // namespace engine::renderer
