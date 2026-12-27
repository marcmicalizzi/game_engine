// How many texels a metre an image puts on its mesh (texel_density.h).
#include <domain/geometry/cluster.h>
#include <domain/geometry/cluster_lod.h>
#include <domain/geometry/material_sampling.h>
#include <domain/texture/texel_density.h>
#include <domain/texture/texture_build.h>

#include <algorithm>
#include <cmath>

namespace engine::texture {

namespace {

// One triangle's share of one image: the smaller singular value of the surface-to-UV map, its
// area on the surface and in UV, and its index (the quantile's tie-break).
struct Sample {
  f64 sigma = 0.0;
  f64 area = 0.0;
  u32 order = 0;
};

// The images a material samples, with each slot's transform scale, image -1 for an empty slot.
struct MaterialSlots {
  i32 image[geometry::k_material_slots] = {-1, -1, -1, -1, -1};
  f64 scale_u[geometry::k_material_slots] = {1.0, 1.0, 1.0, 1.0, 1.0};
  f64 scale_v[geometry::k_material_slots] = {1.0, 1.0, 1.0, 1.0, 1.0};
};

void material_slots(std::span<const geometry::ClusterFileMaterial> materials,
                    std::span<const geometry::ClusterFileMaterialSampling> sampling,
                    Vector<MaterialSlots>& out) {
  out.assign(static_cast<u32>(materials.size()), MaterialSlots{});
  for (u32 m = 0; m < materials.size(); ++m) {
    const geometry::ClusterFileMaterial& material = materials[m];
    const geometry::ClusterFileMaterialSampling record =
        m < sampling.size() ? sampling[m] : geometry::ClusterFileMaterialSampling{};
    geometry::TextureSlotSampling slots[geometry::k_material_slots];
    f32 strength = 1.0f;
    geometry::decode_material_sampling(record, slots, strength);
    // The slot order of `k_slot_*` (material_sampling.h), as `image_edges` reads it.
    const i32 images[geometry::k_material_slots] = {
        material.base_color_image,
        geometry::decode_optional_image(material.metallic_roughness_image), material.normal_image,
        geometry::decode_optional_image(material.occlusion_image),
        geometry::decode_optional_image(material.emissive_image)};
    // The renderer keeps **one transform a material**, the base colour's or the first textured
    // slot's (texture.md, "Samplers and texture transforms"), and every slot draws with it, so that
    // is the one measured.
    u32 kept = 0;
    while (kept < geometry::k_material_slots && images[kept] < 0)
      ++kept;
    if (kept == geometry::k_material_slots) kept = 0;
    for (u32 s = 0; s < geometry::k_material_slots; ++s) {
      out[m].image[s] = images[s];
      out[m].scale_u[s] = std::fabs(static_cast<f64>(slots[kept].transform.scale.x));
      out[m].scale_v[s] = std::fabs(static_cast<f64>(slots[kept].transform.scale.y));
    }
  }
}

struct Accumulator {
  Vector<MaterialSlots> slots;
  Vector<Vector<Sample>> samples;  // per image
  Vector<ImageDensity> density;    // per image
  u32 next = 0;                    // triangle order
};

// One triangle of material `material`: for each image its slots name, the smaller singular value
// of the map from the triangle's plane to its (scaled) UVs. With the world edges a, b and the UV
// edges du, dv, the squared singular values are the roots of det(H - l G) = 0 for the Gram matrices
// G = [a.a a.b; a.b b.b] and H likewise of du, dv; the smaller root is taken as
// 2 det H / (B + sqrt(B^2 - 4 det G det H)), which does not cancel when det H is small.
void add_triangle(Accumulator& acc, Vec3 p0, Vec3 p1, Vec3 p2, Vec2 t0, Vec2 t1, Vec2 t2,
                  u32 material) {
  const u32 order = acc.next++;
  if (material >= acc.slots.size()) return;
  const f64 ax = static_cast<f64>(p1.x) - static_cast<f64>(p0.x);
  const f64 ay = static_cast<f64>(p1.y) - static_cast<f64>(p0.y);
  const f64 az = static_cast<f64>(p1.z) - static_cast<f64>(p0.z);
  const f64 bx = static_cast<f64>(p2.x) - static_cast<f64>(p0.x);
  const f64 by = static_cast<f64>(p2.y) - static_cast<f64>(p0.y);
  const f64 bz = static_cast<f64>(p2.z) - static_cast<f64>(p0.z);
  const f64 g11 = ax * ax + ay * ay + az * az;
  const f64 g12 = ax * bx + ay * by + az * bz;
  const f64 g22 = bx * bx + by * by + bz * bz;
  const f64 det_g = g11 * g22 - g12 * g12;
  if (!(det_g > 0.0)) return;  // no area on the surface: nothing to sample
  const f64 area = 0.5 * std::sqrt(det_g);
  const f64 du0 = static_cast<f64>(t1.x) - static_cast<f64>(t0.x);
  const f64 dv0 = static_cast<f64>(t1.y) - static_cast<f64>(t0.y);
  const f64 du1 = static_cast<f64>(t2.x) - static_cast<f64>(t0.x);
  const f64 dv1 = static_cast<f64>(t2.y) - static_cast<f64>(t0.y);
  const MaterialSlots& slots = acc.slots[material];
  // An image two slots of one material name counts the triangle once, at the smaller density.
  i32 seen_image[geometry::k_material_slots];
  f64 seen_sigma[geometry::k_material_slots];
  f64 seen_uv[geometry::k_material_slots];
  u32 seen = 0;
  for (u32 s = 0; s < geometry::k_material_slots; ++s) {
    const i32 image = slots.image[s];
    if (image < 0 || static_cast<u32>(image) >= acc.density.size()) continue;
    const f64 su = slots.scale_u[s];
    const f64 sv = slots.scale_v[s];
    const f64 eu0 = du0 * su, ev0 = dv0 * sv, eu1 = du1 * su, ev1 = dv1 * sv;
    const f64 h11 = eu0 * eu0 + ev0 * ev0;
    const f64 h12 = eu0 * eu1 + ev0 * ev1;
    const f64 h22 = eu1 * eu1 + ev1 * ev1;
    f64 det_h = h11 * h22 - h12 * h12;
    det_h = det_h > 0.0 ? det_h : 0.0;
    const f64 b = h11 * g22 + h22 * g11 - 2.0 * h12 * g12;
    f64 disc = b * b - 4.0 * det_g * det_h;
    disc = disc > 0.0 ? disc : 0.0;
    const f64 denominator = b + std::sqrt(disc);
    const f64 lambda = denominator > 0.0 ? 2.0 * det_h / denominator : 0.0;
    const f64 sigma = std::sqrt(lambda > 0.0 ? lambda : 0.0);
    const f64 uv_area = 0.5 * std::sqrt(det_h);
    u32 k = 0;
    while (k < seen && seen_image[k] != image)
      ++k;
    if (k == seen) {
      seen_image[k] = image;
      seen_sigma[k] = sigma;
      seen_uv[k] = uv_area;
      ++seen;
    } else if (sigma < seen_sigma[k]) {
      seen_sigma[k] = sigma;
      seen_uv[k] = uv_area;
    }
  }
  for (u32 k = 0; k < seen; ++k) {
    const u32 i = static_cast<u32>(seen_image[k]);
    ImageDensity& d = acc.density[i];
    ++d.triangles;
    d.surface_m2 += area;
    d.uv_area += seen_uv[k];
    acc.samples[i].push_back(Sample{seen_sigma[k], area, order});
  }
}

void finish(Accumulator& acc, Vector<ImageDensity>& out) {
  for (u32 i = 0; i < acc.density.size(); ++i) {
    ImageDensity& d = acc.density[i];
    Vector<Sample>& samples = acc.samples[i];
    if (samples.empty() || !(d.surface_m2 > 0.0)) continue;
    d.uv_per_m_mean = std::sqrt(d.uv_area / d.surface_m2);
    // A total order: by density, then by the triangle's place, so equal densities sort the same on
    // every toolchain and the quantile does not depend on the sort's algorithm.
    std::sort(samples.begin(), samples.end(), [](const Sample& a, const Sample& b) {
      return a.sigma < b.sigma || (a.sigma == b.sigma && a.order < b.order);
    });
    const f64 floor_area = d.surface_m2 * k_density_surface_share;
    f64 below = 0.0;
    u32 at = 0;
    // The first sample at which the area below it reaches the share: everything from it on is at
    // least its density, and what is under it is less than the share.
    while (at + 1 < samples.size() && below + samples[at].area <= floor_area) {
      below += samples[at].area;
      ++at;
    }
    d.uv_per_m = samples[at].sigma;
  }
  out = std::move(acc.density);
}

void begin(Accumulator& acc, std::span<const geometry::ClusterFileMaterial> materials,
           std::span<const geometry::ClusterFileMaterialSampling> sampling, u32 image_count) {
  material_slots(materials, sampling, acc.slots);
  acc.samples.clear();
  acc.samples.resize(image_count);
  acc.density.assign(image_count, ImageDensity{});
}

// ---- LeastDensity::anisotropic ------------------------------------------------------------------
// A path of its own beside `add_triangle`, whose figures a cap and a cache key hold to the bit.

struct F3 {
  f64 x = 0.0;
  f64 y = 0.0;
  f64 z = 0.0;
};

f64 squared_length(const F3& a) noexcept { return a.x * a.x + a.y * a.y + a.z * a.z; }

F3 cross_of(const F3& a, const F3& b) noexcept {
  return F3{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

F3 float_edge(const geometry::ClusterMesh& mesh, u32 from, u32 to) noexcept {
  const Vec3 p = mesh.vertices[from];
  const Vec3 q = mesh.vertices[to];
  return F3{static_cast<f64>(q.x) - static_cast<f64>(p.x),
            static_cast<f64>(q.y) - static_cast<f64>(p.y),
            static_cast<f64>(q.z) - static_cast<f64>(p.z)};
}

// In steps of the mesh's grid: whole numbers under 2^16, so their products are exact and a triangle
// has an area here exactly when it has one on the grid.
F3 grid_edge(const geometry::ClusterMesh& mesh, u32 from, u32 to) noexcept {
  const u16* p = &mesh.quantized[from * 3];
  const u16* q = &mesh.quantized[to * 3];
  return F3{static_cast<f64>(q[0]) - static_cast<f64>(p[0]),
            static_cast<f64>(q[1]) - static_cast<f64>(p[1]),
            static_cast<f64>(q[2]) - static_cast<f64>(p[2])};
}

// The squared stretch of one edge, its UV length over its length: 0 for one of no length.
f64 edge_stretch2(const F3& edge, f64 u, f64 v) noexcept {
  const f64 length2 = squared_length(edge);
  return length2 > 0.0 ? (u * u + v * v) / length2 : 0.0;
}

// The density of one triangle for one slot, per unit of its edges a and b, `area2` the squared
// length of their cross product, (u1, v1) and (u2, v2) their scaled UV edges: max(lesser singular
// value, D / 16), D the root mean square of the two. `add_triangle`'s terms, but each taken as the
// squares it is made of, so none cancels: B is |u1 b - u2 a|^2 + |v1 b - v2 a|^2, and over `area2`
// is the sum of the squared singular values, `mean2`.
//
// **That sum is no less than any edge's own stretch squared**, since no direction is stretched by
// more than the larger singular value. For a triangle with an area the three edges add nothing;
// for one the grid closes they are all there is. They are in the expression because the hit's
// floor needs them: in 32 bits a closed triangle's area is a rounding, over 0 or not as it falls,
// and only the edges bound what the quotient above says of it. **The floor is this expression, term
// for term** (hit_shade.slang, `hit_density_floor`), less the lesser singular value, which a hit's
// own width is never under.
//
// **The same terms, not the same numbers**: the area here is exact, and the shader's is not. A
// triangle whose height is under about a hundredth of a step on an edge of hundreds of steps has an
// area here and can have none there, so it counts at its quotient, far over the edges' stretch its
// hit falls to, and that hit can ask finer than is kept (texture.md, item 6's limits).
f64 anisotropic_density(const F3& a, const F3& b, f64 area2, f64 u1, f64 v1, f64 u2,
                        f64 v2) noexcept {
  const F3 along_u{u1 * b.x - u2 * a.x, u1 * b.y - u2 * a.y, u1 * b.z - u2 * a.z};
  const F3 along_v{v1 * b.x - v2 * a.x, v1 * b.y - v2 * a.y, v1 * b.z - v2 * a.z};
  const f64 sum = squared_length(along_u) + squared_length(along_v);
  f64 mean2 = area2 > 0.0 ? sum / area2 : 0.0;
  mean2 = std::max(mean2, edge_stretch2(a, u1, v1));
  mean2 = std::max(mean2, edge_stretch2(b, u2, v2));
  mean2 = std::max(mean2, edge_stretch2(F3{b.x - a.x, b.y - a.y, b.z - a.z}, u2 - u1, v2 - v1));
  const f64 share = mean2 / (2.0 * k_sampler_max_anisotropy * k_sampler_max_anisotropy);
  f64 lesser = 0.0;
  if (area2 > 0.0) {
    const f64 uv_area = u1 * v2 - v1 * u2;
    const f64 uv_area2 = uv_area * uv_area;
    f64 disc = sum * sum - 4.0 * area2 * uv_area2;
    disc = disc > 0.0 ? disc : 0.0;
    const f64 denominator = sum + std::sqrt(disc);
    lesser = denominator > 0.0 ? 2.0 * uv_area2 / denominator : 0.0;
  }
  return std::sqrt(share > lesser ? share : lesser);
}

// **On the 16-bit grid** where the mesh has one, which is where a pixel and a ray's hit read a
// triangle's corners. A triangle with no area there is drawn by no rasterizer, but a ray meets the
// float one. **Under traced primaries a pixel's own ray does**, and it is not covered: the resolve
// takes that pixel's derivatives on the grid's plane, which such a triangle has not got, so they
// are 0 and it reads level 0 whatever is counted here. It is a sliver under a step or so of the
// grid wide, a speck where it is seen at all (texture.md, item 6's limits). What follows is of the
// ray that brings a hit back.
//
// With its UVs on a point it reads level 0, so it counts, at 0; with its UVs apart it counts at its
// edges' stretch, the finest its hit can ask for; and with all three corners on one place it has no
// edge, its hit reads a whole repeat of the texture (`hit_density_floor`), a level the bound always
// keeps, and it is left out.
void least_anisotropic(const geometry::ClusterLodMesh& lod, std::span<const u32> cluster_material,
                       std::span<const MaterialSlots> materials, Vector<f64>& out) {
  Vector<u8> sampled;
  sampled.assign(out.size(), u8{0});
  const geometry::ClusterMesh& mesh = lod.mesh;
  if (mesh.attributes.size() != mesh.vertices.size()) return;
  const bool on_grid = u64{mesh.quantized.size()} >= u64{mesh.vertices.size()} * 3;
  const f64 step = on_grid ? static_cast<f64>(mesh.quant_scale) : 1.0;
  for (u32 c = 0; c < mesh.clusters.size(); ++c) {
    const geometry::ClusterDesc& cluster = mesh.clusters[c];
    const u32 material = c < cluster_material.size() ? cluster_material[c] : 0u;
    if (material >= materials.size()) continue;
    const MaterialSlots& slots = materials[material];
    for (u32 t = 0; t < cluster.triangle_count; ++t) {
      const u32 packed = mesh.triangles[cluster.triangle_offset + t];
      u32 v[3];
      bool inside = true;
      for (u32 k = 0; k < 3; ++k) {
        v[k] = cluster.vertex_offset + geometry::ClusterMesh::unpack(packed, k);
        inside = inside && v[k] < mesh.vertices.size();
      }
      if (!inside) continue;
      const Vec2 t0 = geometry::decode_half2(mesh.attributes[v[0]].uv_half2);
      const Vec2 t1 = geometry::decode_half2(mesh.attributes[v[1]].uv_half2);
      const Vec2 t2 = geometry::decode_half2(mesh.attributes[v[2]].uv_half2);
      const Vec2 e1{t1.x - t0.x, t1.y - t0.y};
      const Vec2 e2{t2.x - t0.x, t2.y - t0.y};
      const F3 a = on_grid ? grid_edge(mesh, v[0], v[1]) : float_edge(mesh, v[0], v[1]);
      const F3 b = on_grid ? grid_edge(mesh, v[0], v[2]) : float_edge(mesh, v[0], v[2]);
      const f64 area2 = squared_length(cross_of(a, b));
      const bool closed = !(area2 > 0.0);
      if (closed && !on_grid) continue;  // no area at all: nothing draws it or meets it
      const bool one_place = closed && !(squared_length(a) > 0.0) && !(squared_length(b) > 0.0);
      const bool met = !closed || squared_length(cross_of(float_edge(mesh, v[0], v[1]),
                                                          float_edge(mesh, v[0], v[2]))) > 0.0;
      for (u32 s = 0; s < geometry::k_material_slots; ++s) {
        const i32 image = slots.image[s];
        if (image < 0 || static_cast<u32>(image) >= out.size()) continue;
        const u32 i = static_cast<u32>(image);
        // The UV edges as the slot scales them: a scale of 0 makes a point of any of them.
        const f64 u1 = static_cast<f64>(e1.x) * slots.scale_u[s];
        const f64 v1 = static_cast<f64>(e1.y) * slots.scale_v[s];
        const f64 u2 = static_cast<f64>(e2.x) * slots.scale_u[s];
        const f64 v2 = static_cast<f64>(e2.y) * slots.scale_v[s];
        const bool point = u1 == 0.0 && v1 == 0.0 && u2 == 0.0 && v2 == 0.0;
        if (point ? !met : one_place) continue;
        const f64 density = anisotropic_density(a, b, area2, u1, v1, u2, v2) / step;
        if (sampled[i] == 0 || density < out[i]) out[i] = density;
        sampled[i] = 1;
      }
    }
  }
}

}  // namespace

void measure_image_density(std::span<const Vec3> positions, std::span<const Vec2> uvs,
                           std::span<const u32> indices, std::span<const u32> triangle_material,
                           std::span<const geometry::ClusterFileMaterial> materials,
                           std::span<const geometry::ClusterFileMaterialSampling> sampling,
                           u32 image_count, Vector<ImageDensity>& out) {
  Accumulator acc;
  begin(acc, materials, sampling, image_count);
  const usize triangles = indices.size() / 3;
  for (usize t = 0; t < triangles; ++t) {
    const u32 i0 = indices[t * 3 + 0], i1 = indices[t * 3 + 1], i2 = indices[t * 3 + 2];
    if (i0 >= positions.size() || i1 >= positions.size() || i2 >= positions.size() ||
        i0 >= uvs.size() || i1 >= uvs.size() || i2 >= uvs.size()) {
      ++acc.next;
      continue;
    }
    const u32 material = t < triangle_material.size() ? triangle_material[t] : 0u;
    add_triangle(acc, positions[i0], positions[i1], positions[i2], uvs[i0], uvs[i1], uvs[i2],
                 material);
  }
  finish(acc, out);
}

void measure_cluster_density(const geometry::ClusterLodMesh& lod,
                             std::span<const u32> cluster_material,
                             std::span<const geometry::ClusterFileMaterial> materials,
                             std::span<const geometry::ClusterFileMaterialSampling> sampling,
                             u32 image_count, Vector<ImageDensity>& out) {
  Accumulator acc;
  begin(acc, materials, sampling, image_count);
  const geometry::ClusterMesh& mesh = lod.mesh;
  const bool have_uvs = mesh.attributes.size() == mesh.vertices.size();
  for (u32 c = 0; c < mesh.clusters.size(); ++c) {
    if (c < lod.lod.size() && lod.lod[c].level != 0) continue;
    const geometry::ClusterDesc& cluster = mesh.clusters[c];
    const u32 material = c < cluster_material.size() ? cluster_material[c] : 0u;
    for (u32 t = 0; t < cluster.triangle_count; ++t) {
      const u32 packed = mesh.triangles[cluster.triangle_offset + t];
      u32 v[3];
      bool inside = have_uvs;
      for (u32 k = 0; k < 3; ++k) {
        v[k] = cluster.vertex_offset + geometry::ClusterMesh::unpack(packed, k);
        inside = inside && v[k] < mesh.vertices.size();
      }
      if (!inside) {
        ++acc.next;
        continue;
      }
      add_triangle(acc, mesh.vertices[v[0]], mesh.vertices[v[1]], mesh.vertices[v[2]],
                   geometry::decode_half2(mesh.attributes[v[0]].uv_half2),
                   geometry::decode_half2(mesh.attributes[v[1]].uv_half2),
                   geometry::decode_half2(mesh.attributes[v[2]].uv_half2), material);
    }
  }
  finish(acc, out);
}

void least_cluster_density(const geometry::ClusterLodMesh& lod,
                           std::span<const u32> cluster_material,
                           std::span<const geometry::ClusterFileMaterial> materials,
                           std::span<const geometry::ClusterFileMaterialSampling> sampling,
                           u32 image_count, Vector<f64>& out, LeastDensity rule) {
  if (rule == LeastDensity::anisotropic) {
    Vector<MaterialSlots> slots;
    material_slots(materials, sampling, slots);
    out.assign(image_count, 0.0);
    least_anisotropic(lod, cluster_material, {slots.data(), slots.size()}, out);
    return;
  }
  // The triangles go through the quantile's own accumulator, one triangle at a time, so the
  // singular value is the measure's to the bit; only the reduction differs (a minimum, every
  // level).
  Accumulator acc;
  begin(acc, materials, sampling, image_count);
  const geometry::ClusterMesh& mesh = lod.mesh;
  const bool have_uvs = mesh.attributes.size() == mesh.vertices.size();
  for (u32 c = 0; c < mesh.clusters.size(); ++c) {
    const geometry::ClusterDesc& cluster = mesh.clusters[c];
    const u32 material = c < cluster_material.size() ? cluster_material[c] : 0u;
    for (u32 t = 0; t < cluster.triangle_count; ++t) {
      const u32 packed = mesh.triangles[cluster.triangle_offset + t];
      u32 v[3];
      bool inside = have_uvs;
      for (u32 k = 0; k < 3; ++k) {
        v[k] = cluster.vertex_offset + geometry::ClusterMesh::unpack(packed, k);
        inside = inside && v[k] < mesh.vertices.size();
      }
      if (!inside) continue;
      add_triangle(acc, mesh.vertices[v[0]], mesh.vertices[v[1]], mesh.vertices[v[2]],
                   geometry::decode_half2(mesh.attributes[v[0]].uv_half2),
                   geometry::decode_half2(mesh.attributes[v[1]].uv_half2),
                   geometry::decode_half2(mesh.attributes[v[2]].uv_half2), material);
    }
  }
  out.assign(image_count, 0.0);
  for (u32 i = 0; i < image_count; ++i) {
    const Vector<Sample>& samples = acc.samples[i];
    if (samples.empty()) continue;
    f64 least = samples[0].sigma;
    for (const Sample& s : samples)
      least = s.sigma < least ? s.sigma : least;
    out[i] = least;
  }
}

u32 needed_side(f64 uv_per_m, f64 scale, f64 texels_per_m) noexcept {
  if (!(uv_per_m > 0.0) || !(scale > 0.0) || !(texels_per_m > 0.0)) return 0;
  const f64 side = texels_per_m * scale / uv_per_m;
  u32 power = 1;
  while (static_cast<f64>(power) < side) {
    if (power >= k_max_needed_side) return 0;
    power <<= 1;
  }
  return power;
}

}  // namespace engine::texture
