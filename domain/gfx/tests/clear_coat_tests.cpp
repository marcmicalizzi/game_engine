// A clear coat over a surface (R469; gfx.md, "A clear coat"; docs/experiments/clear-coat-grounding.md):
// what `KHR_materials_clearcoat` makes of the BSDF, checked five ways. All but the last need no
// device.
//
// - The coat's albedo, which scales what is under it, is the fit energy_fit.h holds to the lobe's
//   integral, and is under that integral by no more than the integral's own error.
// - **No more light out than in**: a surface under a white sky returns, with its coat, at most what
//   the coat returns and the surface returns of the rest. That is over one only where the surface
//   alone already is (gfx.md, "A dielectric's own reflectance", has by how much and why), so what is
//   held is the larger of one and the surface alone. The pair is reciprocal where its normals are one.
// - The path tracer's draw is unbiased where a normal map leans the surface away from the coat: its
//   mean is the response's integral.
// - The record: what is packed is read back, every word of it is a normal float, and a material whose
//   word is taken, or whose class has its own bit, is refused and unchanged.
// - The resolve draws a coated sphere as the reference does, within the shading test's 2 of 255; and
//   without the pipeline's constant it draws the surface alone, byte for byte.
#include "brdf_reference.h"
#include "energy_fit.h"
#include "raster_path.h"
#include "scene_fixture.h"

#include <domain/geometry/cluster.h>
#include <domain/gfx/backend/vulkan/vulkan.h>
#include <domain/gfx/bindless.h>
#include <domain/gfx/cluster_cull.h>
#include <domain/gfx/device.h>
#include <domain/gfx/frame.h>
#include <domain/gfx/render_graph.h>
#include <domain/gfx/visibility_resolve.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <shaders/visibility_resolve.spv.h>
#include <string>
#include <vector>

using namespace engine;
namespace ref = engine::brdf_ref;

namespace {

ref::Dvec3 view_at(double n_dot_v) {
  return ref::Dvec3{std::sqrt(1.0 - n_dot_v * n_dot_v), 0.0, n_dot_v};
}

double largest(ref::Dvec3 v) { return std::max(v.x, std::max(v.y, v.z)); }

// What a surface returns towards a view of a white sky, by the path tracer's own draw on a
// stratified grid of the direction's two numbers; the lobes' choices are two low-discrepancy
// sequences over it. `coat_normal` is in the surface's frame, z its shading normal.
constexpr u32 k_grid = 96;
double returned(ref::Surface s, double n_dot_v, ref::Dvec3 coat_normal) {
  s.normal = ref::Dvec3{0.0, 0.0, 1.0};
  s.view = view_at(n_dot_v);
  s.coat_normal = coat_normal;
  ref::Dvec3 sum{};
  for (u32 i = 0; i < k_grid; ++i) {
    for (u32 j = 0; j < k_grid; ++j) {
      const double index = static_cast<double>(i * k_grid + j);
      const double u[4] = {std::fmod(index * 0.7548776662466927, 1.0),
                           std::fmod(index * 0.5698402909980532, 1.0),
                           (static_cast<double>(i) + 0.5) / static_cast<double>(k_grid),
                           (static_cast<double>(j) + 0.5) / static_cast<double>(k_grid)};
      ref::BsdfSample sample;
      const bool drawn = s.coat > 0.0
                             ? ref::sample_coated_bsdf(s, s.view, coat_normal, u, sample)
                             : ref::sample_bsdf(s, s.view, u[1], u[2], u[3], sample);
      if (drawn) sum = sum + sample.weight;
    }
  }
  return largest(sum * (1.0 / static_cast<double>(k_grid * k_grid)));
}

// One coated material of the sphere: the surface, and the coat it states over it.
struct Coated {
  const char* name;
  Vec4 albedo;  // w the roughness
  f32 metallic;
  Vec3 emissive;
  f32 factor;
  f32 roughness;
};
constexpr Coated k_coated[] = {
    {"a rough dielectric, whole and smooth", {0.35f, 0.05f, 0.04f, 0.7f}, 0.0f, {}, 1.0f, 0.2f},
    {"a metal, half and rougher", {0.9f, 0.6f, 0.3f, 0.35f}, 1.0f, {}, 0.5f, 0.5f},
    {"a white wall that glows", {0.8f, 0.8f, 0.8f, 0.9f}, 0.0f, {0.2f, 0.1f, 0.05f}, 1.0f, 0.3f},
    {"a dark glossy one, whole and rough", {0.02f, 0.02f, 0.03f, 0.25f}, 0.0f, {}, 1.0f, 1.0f},
};
constexpr u32 k_count = sizeof(k_coated) / sizeof(k_coated[0]);

ref::Surface reference_surface(const gfx::ResolveMaterial& m) {
  ref::Surface s;
  s.albedo = ref::dvec3(m.albedo);
  s.roughness = static_cast<double>(m.albedo.w);
  s.metallic = static_cast<double>(m.emissive.w);
  const Vec2 coat = gfx::material_coat(m);
  s.coat = static_cast<double>(coat.x);
  s.coat_roughness = static_cast<double>(coat.y);
  return s;
}

}  // namespace

TEST_CASE("clear coat: what scales the surface under it is the fit of the lobe's integral") {
  double apart = 0.0;    // the twin from energy_fit.h's own evaluation
  double under = -1.0;   // the coat's albedo under its integral
  double over = 0.0;     // and over it: what the surface loses that nothing returns
  double most = 0.0;
  for (u32 i = 0; i <= 20; ++i) {
    const double roughness = static_cast<double>(i) / 20.0;
    for (u32 j = 0; j <= 20; ++j) {
      const double root = static_cast<double>(j) / 20.0;
      const double x = std::max(root * root, 1e-4);
      const energy_fit::Fitted<double> fit =
          energy_fit::evaluate<double>(energy_fit::k_fit, roughness, x);
      const ref::LobeAlbedo lobe = ref::lobe_albedo(roughness, x);
      apart = std::max(apart, std::max(std::abs(lobe.e1 - fit.e1), std::abs(lobe.b - fit.b)));
      const energy_fit::Albedo truth = energy_fit::integrate_albedo(roughness, x);
      const double wanted = energy_fit::dielectric_albedo(ref::k_coat_f0, truth.e1, truth.b);
      const double got = ref::coat_albedo(roughness, x);
      under = std::max(under, wanted - got);
      over = std::max(over, got - wanted);
      most = std::max(most, got);
      CHECK(got >= 0.0);
      CHECK(got <= 1.0);
    }
  }
  MESSAGE("the twin is " << apart << " from the fit; the coat's albedo is under its integral by at "
                         << "most " << under << " and over it by at most " << over
                         << "; its largest is " << most);
  CHECK(apart < 1e-12);
  CHECK(under <= energy_fit::k_integral_error);
}

TEST_CASE("clear coat: no more light leaves than arrives from the eye's side") {
  // The draw alone first: over a black surface that reflects nothing it is the coat's own integral.
  for (const double roughness : {0.1, 0.4, 1.0}) {
    for (const double n_dot_v : {1.0, 0.5, 0.2, 0.05}) {
      ref::Surface bare;
      bare.roughness = 0.5;
      ref::specular_of(1.5, 0.0, ref::splat(1.0), bare.specular, bare.specular_w);
      bare.coat = 1.0;
      bare.coat_roughness = roughness;
      const energy_fit::Albedo truth = energy_fit::integrate_albedo(roughness, n_dot_v);
      const double wanted = energy_fit::dielectric_albedo(ref::k_coat_f0, truth.e1, truth.b);
      const double got = returned(bare, n_dot_v, ref::Dvec3{0.0, 0.0, 1.0});
      CHECK_MESSAGE(std::abs(got - wanted) < 0.01, "roughness " << roughness << " n.v " << n_dot_v
                                                                << ": drawn " << got
                                                                << ", integrated " << wanted);
    }
  }

  // Then white surfaces, dielectric and metal, under coats whose normal is the surface's and one
  // that a normal map has leaned the surface 20 degrees away from. The grid's own error is allowed
  // for on both sides; the coat's albedo is under its integral by at most k_integral_error.
  constexpr double k_grid_error = 0.01;
  const double lean = 20.0 * ref::k_pi / 180.0;
  const ref::Dvec3 normals[] = {{0.0, 0.0, 1.0}, {std::sin(lean), 0.0, std::cos(lean)}};
  double closest = -10.0;
  double largest_over_one = -10.0;
  std::string where;
  for (const double metallic : {0.0, 1.0}) {
    for (const double base : {0.1, 0.5, 1.0}) {
      for (const double n_dot_v : {1.0, 0.5, 0.2, 0.05}) {
        ref::Surface s;
        s.albedo = ref::splat(1.0);
        s.metallic = metallic;
        s.roughness = base;
        const double alone = returned(s, n_dot_v, normals[0]);
        for (const double strength : {0.5, 1.0}) {
          for (const double roughness : {0.1, 0.4}) {
            for (u32 n = 0; n < 2; ++n) {
              s.coat = strength;
              s.coat_roughness = roughness;
              s.view = view_at(n_dot_v);
              s.coat_normal = normals[n];
              const double share = ref::coat_share(s);
              const double whole = returned(s, n_dot_v, normals[n]);
              const double bound = share + strength * energy_fit::k_integral_error +
                                   (1.0 - share) * alone + k_grid_error;
              const std::string at = "metallic " + std::to_string(metallic) + " roughness " +
                                     std::to_string(base) + " n.v " + std::to_string(n_dot_v) +
                                     " coat " + std::to_string(strength) + " at " +
                                     std::to_string(roughness) + (n == 0 ? "" : " leaned");
              CHECK_MESSAGE(whole <= bound, at << ": returns " << whole << ", at most " << bound);
              CHECK_MESSAGE(whole <= std::max(1.0, alone) + energy_fit::k_integral_error +
                                         k_grid_error,
                            at << ": returns " << whole << ", the surface alone " << alone);
              largest_over_one = std::max(largest_over_one, whole - std::max(1.0, alone));
              if (whole - bound > closest) {
                closest = whole - bound;
                where = at;
              }
            }
            s.coat = 0.0;
          }
        }
      }
    }
  }
  MESSAGE("over the larger of one and the surface alone by at most " << largest_over_one
                                                                     << "; nearest its bound "
                                                                     << closest << " (" << where
                                                                     << ")");
}

// The path tracer's draw on a coated surface whose normal map leans it (path_trace.slang, mirrored by
// brdf_reference.h's `sample_coated_bsdf`): under a white sky the mean of its weights is the integral
// of the response times the cosine over the surface's hemisphere.
//
// What it is for: the coat's draw may go under the coat's own plane and still be over the surface's.
// Such a direction is kept, so the mixture's density has to hold the coat's share of it. With that
// share left out the mean is over the integral by
//   integral of f cos * p g / ((1 - p) q)  over the directions between the two planes,
// p how often the coat is drawn, g the density of its reflections there and q the surface's own two
// lobes'. By quadrature that is 0.0022, 0.0027 and 0.0035 of the sky for the three surfaces below,
// which the furnace case above cannot see: it allows 0.01 for its grid.
//
// The bound is a third of the least of the three, 0.0007. What it has to cover: the quadrature moves
// by 2e-6 from 256 steps a side to 800, and the draw on 512 by 512 strata, its two choices
// low-discrepancy sequences, was read within 1.1e-4 of it.
TEST_CASE("clear coat: the path tracer's draw is unbiased where the normals lean apart") {
  struct Leaned {
    std::string name;
    double albedo, roughness, metallic;
    double strength, coat_roughness;
    double lean_degrees, n_dot_v;
  };
  const Leaned surfaces[] = {
      {"a white dielectric, a whole coat", 1.0, 0.5, 0.0, 1.0, 0.4, 10.0, 0.13},
      {"a dull dielectric, half a rough coat", 0.8, 0.9, 0.0, 0.5, 1.0, 30.0, 0.2},
      {"a metal, half a rough coat", 1.0, 0.5, 1.0, 0.5, 1.0, 30.0, 0.2},
  };
  constexpr double k_bound = 0.0007;
  constexpr u32 k_steps = 256;   // the quadrature's, a side
  constexpr u32 k_strata = 512;  // the draw's, a side
  for (const Leaned& c : surfaces) {
    CAPTURE(c.name);
    const double lean = c.lean_degrees * ref::k_pi / 180.0;
    ref::Surface s;
    s.albedo = ref::splat(c.albedo);
    s.roughness = c.roughness;
    s.metallic = c.metallic;
    s.normal = ref::Dvec3{0.0, 0.0, 1.0};
    s.view = view_at(c.n_dot_v);
    s.coat = c.strength;
    s.coat_roughness = c.coat_roughness;
    s.coat_normal = ref::Dvec3{std::sin(lean), 0.0, std::cos(lean)};

    double integral = 0.0;
    for (u32 i = 0; i < k_steps; ++i) {
      const double z = (static_cast<double>(i) + 0.5) / static_cast<double>(k_steps);
      const double side = std::sqrt(1.0 - z * z);
      for (u32 j = 0; j < k_steps; ++j) {
        const double turn =
            2.0 * ref::k_pi * (static_cast<double>(j) + 0.5) / static_cast<double>(k_steps);
        const ref::Dvec3 l{side * std::cos(turn), side * std::sin(turn), z};
        integral += ref::direct(s, l, ref::splat(1.0)).x;
      }
    }
    integral *= 2.0 * ref::k_pi / static_cast<double>(k_steps * k_steps);

    double mean = 0.0;
    u32 between = 0;  // draws kept under the coat's plane and over the surface's
    for (u32 i = 0; i < k_strata; ++i) {
      for (u32 j = 0; j < k_strata; ++j) {
        const double index = static_cast<double>(i * k_strata + j);
        const double u[4] = {std::fmod(index * 0.7548776662466927, 1.0),
                             std::fmod(index * 0.5698402909980532, 1.0),
                             (static_cast<double>(i) + 0.5) / static_cast<double>(k_strata),
                             (static_cast<double>(j) + 0.5) / static_cast<double>(k_strata)};
        ref::BsdfSample sample;
        if (!ref::sample_coated_bsdf(s, s.view, s.coat_normal, u, sample)) continue;
        mean += sample.weight.x;
        if (ref::dot(sample.direction, s.coat_normal) < 0.0) ++between;
      }
    }
    mean /= static_cast<double>(k_strata * k_strata);
    MESSAGE(c.name << ": the draw's mean " << mean << ", the integral " << integral << ", apart "
                   << mean - integral << "; " << between << " draws between the planes");
    // A surface with no draw between the planes would say nothing.
    CHECK(between > k_strata * k_strata / 100);
    CHECK(std::abs(mean - integral) < k_bound);
  }
}

TEST_CASE("clear coat: reciprocal where the normals are one and nothing at strength zero") {
  const ref::Dvec3 up{0.0, 0.0, 1.0};
  double worst = 0.0;
  u32 pairs = 0;
  for (u32 i = 1; i <= 8; ++i) {
    for (u32 j = 1; j <= 8; ++j) {
      const double cos_a = static_cast<double>(i) / 8.0;
      const double cos_b = static_cast<double>(j) / 8.0;
      const double turn = 0.7 * static_cast<double>(i + 3 * j);
      const double side = std::sqrt(1.0 - cos_b * cos_b);
      const ref::Dvec3 a = view_at(cos_a);
      const ref::Dvec3 b{side * std::cos(turn), side * std::sin(turn), cos_b};
      ref::Surface s;
      s.albedo = ref::Dvec3{0.7, 0.3, 0.1};
      s.roughness = 0.5;
      s.metallic = 0.25;
      s.normal = up;
      s.coat = 0.8;
      s.coat_roughness = 0.2;
      s.coat_normal = up;
      s.view = a;
      const ref::Dvec3 there = ref::direct(s, b, ref::splat(1.0)) * (1.0 / cos_b);
      s.view = b;
      const ref::Dvec3 back = ref::direct(s, a, ref::splat(1.0)) * (1.0 / cos_a);
      worst = std::max(worst, std::abs(there.x - back.x) / std::max(there.x, 1e-9));
      ++pairs;

      // Strength zero is the surface alone, whatever else the coat's fields hold.
      ref::Surface none = s;
      none.coat = 0.0;
      const ref::Dvec3 bare = ref::direct(none, a, ref::splat(3.0));
      const ref::Dvec3 sheet = ref::sheet_direct(none, a, ref::splat(3.0));
      CHECK(bare.x == sheet.x);
      CHECK(bare.y == sheet.y);
      CHECK(bare.z == sheet.z);
      CHECK(ref::coat_share(none) == 0.0);
    }
  }
  CHECK(pairs == 64u);
  CHECK(worst < 1e-9);
}

TEST_CASE("clear coat: the record holds it in a word no copy can change") {
  // Every roughness code, at the least and the most strength: the word is a normal finite float.
  u32 odd_words = 0;
  u32 misread = 0;
  for (u32 code = 0; code <= gfx::k_coat_roughness_steps; ++code) {
    const f32 roughness = static_cast<f32>(code) / static_cast<f32>(gfx::k_coat_roughness_steps);
    for (const f32 factor : {1.0f / 65535.0f, 1.0f}) {
      gfx::ResolveMaterial m;
      if (gfx::set_clear_coat(m, factor, roughness) != nullptr || !gfx::material_coated(m) ||
          !std::isnormal(m.uv_offset.w))
        ++odd_words;
      const Vec2 read = gfx::material_coat(m);
      if (std::abs(read.x - factor) > 1e-6f || std::abs(read.y - roughness) > 1e-6f) ++misread;
    }
  }
  CHECK(odd_words == 0u);
  CHECK(misread == 0u);

  // Out of range is the range's end, as the importer reads it, and no strength is no coat.
  gfx::ResolveMaterial m;
  CHECK(gfx::set_clear_coat(m, 3.0f, -1.0f) == nullptr);
  CHECK(gfx::material_coat(m).x == 1.0f);
  CHECK(gfx::material_coat(m).y == 0.0f);
  const gfx::ResolveMaterial plain;
  for (const f32 none : {0.0f, -1.0f, std::numeric_limits<f32>::quiet_NaN()}) {
    gfx::ResolveMaterial same;
    CHECK(gfx::set_clear_coat(same, none, 0.5f) == nullptr);
    CHECK_FALSE(gfx::material_coated(same));
    CHECK(std::memcmp(&same, &plain, sizeof(same)) == 0);
  }

  // Whose word or whose bit it is not: refused with a reason, and the bytes they were.
  gfx::ResolveMaterial masked;
  gfx::set_alpha_mask(masked, 0.5f, 0.75f);
  gfx::ResolveMaterial pane;
  REQUIRE(gfx::set_transmission(pane, 0.5f));
  gfx::ResolveMaterial leaf;
  gfx::set_foliage_optics(leaf, 0.5f, 0.0f);
  gfx::ResolveMaterial sea;
  sea.flags = gfx::k_material_water | gfx::k_material_water_open;
  gfx::ResolveMaterial ground;
  ground.flags = gfx::k_material_terrain_layers;
  for (const gfx::ResolveMaterial* taken : {&masked, &pane, &leaf, &sea, &ground}) {
    INFO("flags " << taken->flags);
    gfx::ResolveMaterial tried = *taken;
    CHECK(gfx::set_clear_coat(tried, 1.0f, 0.1f) != nullptr);
    CHECK_FALSE(gfx::material_coated(tried));
    CHECK(gfx::material_coat(tried).x == 0.0f);
    CHECK(std::memcmp(&tried, taken, sizeof(tried)) == 0);
  }

  // A layered ground's layer writes numbers of its own over the word, so the upload clears the bit
  // before it (`GpuScene::upload_materials`); a layer made that way is no coat.
  gfx::ResolveMaterial layer;
  REQUIRE(gfx::set_clear_coat(layer, 1.0f, 0.1f) == nullptr);
  REQUIRE(gfx::material_coated(layer));
  layer.flags &= ~gfx::k_material_coat;
  gfx::set_terrain_layer(layer, gfx::TerrainLayerFields{});
  CHECK_FALSE(gfx::material_coated(layer));
}

TEST_CASE("clear coat: the resolve draws the reference's coated sphere and only when told to") {
  gfx::Device device;
  std::string error;
  if (!gfx_test::open_device(device)) return;
  if (!gfx_test::require(device, {gfx_test::Need::VisibilityBuffer})) return;

  // The dielectric case's sphere (dielectric_specular_tests.cpp): radius 1, no vertex normals, so
  // the surface's normal and the coat's are the triangle's plane.
  constexpr u32 k_segments = 32;
  constexpr u32 k_rings = 16;
  std::vector<Vec3> positions;
  std::vector<u32> indices;
  for (u32 i = 0; i <= k_rings; ++i) {
    const f64 theta = ref::k_pi * i / k_rings;
    for (u32 j = 0; j <= k_segments; ++j) {
      const f64 phi = 2.0 * ref::k_pi * j / k_segments;
      positions.push_back(Vec3{static_cast<f32>(std::sin(theta) * std::cos(phi)),
                               static_cast<f32>(std::cos(theta)),
                               static_cast<f32>(std::sin(theta) * std::sin(phi))});
    }
  }
  for (u32 i = 0; i < k_rings; ++i) {
    for (u32 j = 0; j < k_segments; ++j) {
      const u32 a = i * (k_segments + 1) + j;
      const u32 b = a + k_segments + 1;
      if (i != 0) indices.insert(indices.end(), {a, a + 1, b});
      if (i + 1 != k_rings) indices.insert(indices.end(), {a + 1, b + 1, b});
    }
  }
  geometry::ClusterMesh mesh;
  REQUIRE(geometry::build_clusters(std::span<const Vec3>(positions.data(), positions.size()),
                                   std::span<const u32>(indices.data(), indices.size()),
                                   geometry::ClusterBuildOptions{}, mesh, &error));
  const u32 clusters = static_cast<u32>(mesh.clusters.size());
  REQUIRE(clusters > 1);

  constexpr u32 k_size = 128;
  constexpr gfx::BufferUsage k_storage = gfx::BufferUsage::Storage;
  gfx::BufferResource cluster_buffer;
  gfx::BufferResource triangles;
  gfx_test::SingleInstance scene;
  gfx::BufferResource materials;
  gfx::BufferResource cluster_materials;
  gfx::BufferResource lights;
  REQUIRE(gfx::upload_buffer(device, mesh.clusters.data(),
                             mesh.clusters.size() * sizeof(geometry::ClusterDesc), k_storage,
                             cluster_buffer, &error));
  REQUIRE(scene.create(device, mesh, clusters, &error));
  REQUIRE(gfx::upload_buffer(device, mesh.triangles.data(), mesh.triangles.size() * sizeof(u32),
                             k_storage, triangles, &error));
  // Block b is material b with its coat, block k_count + b the same material without.
  constexpr u32 k_blocks = 2 * k_count;
  gfx::ResolveMaterial table[k_blocks];
  std::vector<u32> material_index(u64{k_blocks} * clusters);
  for (u32 b = 0; b < k_blocks; ++b) {
    const Coated& stated = k_coated[b % k_count];
    table[b].albedo = stated.albedo;
    table[b].emissive = Vec4{stated.emissive, stated.metallic};
    if (b < k_count)
      REQUIRE(gfx::set_clear_coat(table[b], stated.factor, stated.roughness) == nullptr);
    CHECK(gfx::material_coated(table[b]) == (b < k_count));
    for (u32 c = 0; c < clusters; ++c)
      material_index[u64{b} * clusters + c] = b;
  }
  REQUIRE(gfx::upload_buffer(device, table, sizeof(table), k_storage, materials, &error));
  REQUIRE(gfx::upload_buffer(device, material_index.data(), material_index.size() * sizeof(u32),
                             k_storage, cluster_materials, &error));
  gfx::ResolveLight light_table[1];
  light_table[0].position_radius = Vec4{-2.0f, 1.5f, 3.0f, 12.0f};
  light_table[0].color_intensity = Vec4{1.0f, 0.85f, 0.7f, 20.0f};
  REQUIRE(gfx::upload_buffer(device, light_table, sizeof(light_table), k_storage, lights, &error));

  const Vec3 eye{0.0f, 0.4f, 3.2f};
  const Vec3 target{};
  const Vec3 up{0.0f, 1.0f, 0.0f};
  const f32 fov_y = radians(45.0f);
  const Mat4 view_proj = perspective_reversed_z(fov_y, 1.0f, 0.1f) * look_at(eye, target, up);
  gfx::BufferResource vis;
  gfx::BufferResource params;
  gfx::BufferResource host_color;
  REQUIRE(gfx::create_buffer(
      device, u64{k_size} * k_size * sizeof(u64),
      k_storage | gfx::BufferUsage::ShaderDeviceAddress | gfx::BufferUsage::TransferDst, true, vis,
      &error));
  REQUIRE(gfx::create_buffer(device, sizeof(gfx::ResolveParams) * k_blocks,
                             k_storage | gfx::BufferUsage::ShaderDeviceAddress, true, params,
                             &error));
  // Each block twice: by the pipeline unset, then by one made with `k_spec_scene_coat`.
  constexpr u32 k_targets = 2 * k_blocks;
  REQUIRE(gfx::create_buffer(device, u64{k_size} * k_size * 4 * k_targets,
                             gfx::BufferUsage::TransferDst, true, host_color, &error));

  gfx::FrameContext frames;
  REQUIRE(frames.create(device, 2, &error));
  gfx::BindlessSet bindless;
  REQUIRE(bindless.create(device, gfx::BindlessConfig{}, &error));
  gfx::ShaderModuleHandle resolve_module =
      gfx::create_shader_module(device, shaders::k_visibility_resolve_spirv,
                                shaders::k_visibility_resolve_spirv_size, &error);
  REQUIRE(resolve_module.valid());
  gfx_test::ClusterRaster raster;
  REQUIRE_MESSAGE(raster.create(device, bindless.pipeline_layout(),
                                geometry::ClusterBuildOptions{}.max_triangles, &error),
                  error);
  gfx::GraphicsPipelineDesc resolve_desc;
  resolve_desc.vertex = resolve_module;
  resolve_desc.vertex_entry = "vs_fullscreen";
  resolve_desc.fragment = resolve_module;
  resolve_desc.fragment_entry = "fs_resolve";
  resolve_desc.layout = bindless.pipeline_layout();
  resolve_desc.color_format = gfx::Format::R8G8B8A8Unorm;
  gfx::PipelineHandle unset_pipeline = {};
  REQUIRE_MESSAGE(gfx::create_graphics_pipeline(device, resolve_desc, unset_pipeline, &error),
                  error);
  gfx::PipelineHandle coat_pipeline = {};
  resolve_desc.specialization.set(gfx::k_spec_scene_coat, 1u);
  REQUIRE_MESSAGE(gfx::create_graphics_pipeline(device, resolve_desc, coat_pipeline, &error),
                  error);

  gfx::ClusterDrawParams draw{};
  draw.view_proj = view_proj;
  draw.clusters = cluster_buffer.address;
  draw.mesh = scene.meshes.address;
  draw.instances = scene.instances.address;
  draw.triangles = triangles.address;
  draw.visibility = vis.address;
  draw.extent = gfx::draw_extent(k_size, k_size);

  const Vec4 sky{0.2f, 0.3f, 0.4f, 1.0f};
  const Vec3 sun_dir = normalize(Vec3{0.6f, 0.7f, 0.4f});
  gfx::ResolveParams base{};
  base.sky = sky;
  base.sun = Vec4{sun_dir, 1.0f};
  base.camera = Vec4{eye, 0.0f};
  base.view_proj = view_proj;
  base.visibility = vis.address;
  base.clusters = cluster_buffer.address;
  base.mesh = scene.meshes.address;
  base.instances = scene.instances.address;
  base.triangles = triangles.address;
  base.materials = materials.address;
  base.lights = lights.address;
  base.light_count = 1;
  base.width = k_size;
  base.height = k_size;
  auto* blocks = static_cast<gfx::ResolveParams*>(params.mapped);
  u64 block_address[k_blocks];
  for (u32 b = 0; b < k_blocks; ++b) {
    blocks[b] = base;
    blocks[b].cluster_materials = cluster_materials.address + u64{b} * clusters * sizeof(u32);
    block_address[b] = params.address + u64{b} * sizeof(gfx::ResolveParams);
  }

  gfx::RenderGraph graph(device);
  const gfx::RgBuffer rg_vis = graph.import_buffer("vis", vis);
  const gfx::RgBuffer rg_host = graph.import_buffer("host", host_color);
  gfx::RgImage targets[k_targets];
  for (u32 b = 0; b < k_targets; ++b) {
    targets[b] = graph.create_image(
        "resolved", {k_size, k_size, gfx::Format::R8G8B8A8Unorm,
                     gfx::ImageUsage::ColorAttachment | gfx::ImageUsage::TransferSrc});
  }
  graph.add_pass(
      "clear", gfx::PassKind::Transfer,
      [&](gfx::PassBuilder& p) { p.write(rg_vis, gfx::Access::TransferWrite); },
      [&](gfx::CommandList cb, gfx::RenderGraph&) {
        cb.fill_buffer(vis.buffer, 0, gfx::k_whole_size, 0);
      });
  graph.add_pass(
      "visibility", gfx::PassKind::Raster,
      [&](gfx::PassBuilder& p) {
        p.render_area(k_size, k_size);
        p.write(rg_vis, gfx::Access::FragmentReadWrite);
      },
      [&](gfx::CommandList cb, gfx::RenderGraph&) { raster.draw(cb, bindless, draw, clusters); });
  for (u32 b = 0; b < k_targets; ++b) {
    graph.add_pass(
        "resolve", gfx::PassKind::Raster,
        [&, b](gfx::PassBuilder& p) {
          gfx::ClearColor clear{};
          p.color_attachment(targets[b], gfx::LoadOp::Clear, clear);
          p.read(rg_vis, gfx::Access::FragmentRead);
        },
        [&, b](gfx::CommandList cb, gfx::RenderGraph&) {
          cb.bind_pipeline(gfx::BindPoint::Graphics, b < k_blocks ? unset_pipeline : coat_pipeline);
          bindless.bind(cb, gfx::BindPoint::Graphics);
          cb.push_constants(bindless.pipeline_layout(), gfx::ShaderStage::All, 0, sizeof(u64),
                            &block_address[b % k_blocks]);
          cb.draw(3, 1, 0, 0);
        });
  }
  graph.add_pass(
      "readback", gfx::PassKind::Transfer,
      [&](gfx::PassBuilder& p) {
        for (u32 b = 0; b < k_targets; ++b)
          p.read(targets[b], gfx::Access::TransferRead);
        p.read(rg_vis, gfx::Access::TransferRead);
        p.write(rg_host, gfx::Access::TransferWrite);
      },
      [&](gfx::CommandList cb, gfx::RenderGraph& g) {
        for (u32 b = 0; b < k_targets; ++b) {
          VkBufferImageCopy region{};
          region.bufferOffset = u64{k_size} * k_size * 4 * b;
          region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
          region.imageExtent = {k_size, k_size, 1};
          vkCmdCopyImageToBuffer(gfx::vk::native(cb), gfx::vk::native(g.image(targets[b]).image),
                                 gfx::vk::native(g.image_layout(targets[b])),
                                 gfx::vk::native(host_color.buffer), 1, &region);
        }
      });
  REQUIRE_MESSAGE(graph.compile(&error), error);
  gfx::CommandList commands = frames.begin_frame();
  graph.execute(commands);
  REQUIRE(frames.wait(frames.end_frame()));

  const auto* ids = static_cast<const u64*>(vis.mapped);
  const auto pixel = [&](u32 block, u32 x, u32 y) {
    return static_cast<const u8*>(host_color.mapped) +
           (u64{k_size} * k_size * block + u64{y} * k_size + x) * 4;
  };
  const auto apart = [](const u8* a, const u8* b) {
    int most = 0;
    for (u32 c = 0; c < 3; ++c)
      most = std::max(most, std::abs(int{a[c]} - int{b[c]}));
    return most;
  };
  const ref::Dvec3 eye_d = ref::dvec3(eye);
  const ref::Dvec3 sun_ref = ref::dvec3(sun_dir);
  const ref::Dvec3 sky_ref = ref::dvec3(sky);
  const ref::Dvec3 ground_ref = ref::dvec3(base.ground);
  ref::Light light;
  light.position = ref::dvec3(light_table[0].position_radius);
  light.radius = static_cast<double>(light_table[0].position_radius.w);
  light.color = ref::dvec3(light_table[0].color_intensity);
  light.intensity = static_cast<double>(light_table[0].color_intensity.w);

  int worst = 0;           // the coated pipeline against the reference, coated and not
  int worst_uncoated = 0;  // an uncoated material by the two pipelines
  u32 covered = 0;
  u32 unset_differs = 0;         // a coated record by the unset pipeline against the same uncoated
  u32 coat_shows[k_count] = {};  // pixels the coat moved by more than the tolerance
  for (u32 y = 0; y < k_size; ++y) {
    for (u32 x = 0; x < k_size; ++x) {
      for (u32 b = 0; b < k_count; ++b) {
        if (std::memcmp(pixel(b, x, y), pixel(k_count + b, x, y), 4) != 0) ++unset_differs;
      }
      const u64 id = ids[u64{y} * k_size + x];
      if (id == 0) continue;
      const u32 word = static_cast<u32>(id & 0xffffffffull);
      const u32 cluster = word >> 8;
      REQUIRE(cluster < clusters);
      const geometry::ClusterDesc& desc = mesh.clusters[cluster];
      const u32 packed = mesh.triangles[desc.triangle_offset + (word & 0xffu)];
      ref::Dvec3 corner[3];
      for (u32 k = 0; k < 3; ++k) {
        corner[k] = ref::dvec3(
            mesh.vertices[desc.vertex_offset + geometry::ClusterMesh::unpack(packed, k)]);
      }
      const ref::Dvec3 direction = ref::pixel_direction(
          eye_d, ref::dvec3(target), ref::dvec3(up), static_cast<double>(fov_y), 1.0, k_size,
          k_size, static_cast<double>(x) + 0.5, static_cast<double>(y) + 0.5);
      const ref::TriangleHit hit = ref::pixel_on_triangle(eye_d, direction, corner);
      ref::Dvec3 normal = ref::normalize(ref::cross(corner[1] - corner[0], corner[2] - corner[0]));
      const ref::Dvec3 view = ref::normalize(eye_d - hit.position);
      if (ref::dot(normal, view) < 0.0) normal = -normal;
      ++covered;
      for (u32 b = 0; b < k_blocks; ++b) {
        ref::Surface s = reference_surface(table[b]);
        s.position = hit.position;
        s.normal = normal;
        s.coat_normal = normal;
        s.view = view;
        const ref::Dvec3 linear = ref::shade(s, sun_ref, 1.0, sky_ref, ground_ref, &light, 1,
                                             ref::dvec3(table[b].emissive));
        const u8 expect[3] = {ref::display(linear.x), ref::display(linear.y),
                              ref::display(linear.z)};
        const u8* got = pixel(k_blocks + b, x, y);
        const int here = apart(got, expect);
        worst = std::max(worst, here);
        if (here > 2) {
          CHECK_MESSAGE(here <= 2, std::string(k_coated[b % k_count].name)
                                       << std::string(b < k_count ? "" : ", uncoated") << " at "
                                       << x << "," << y << ": gpu " << int{got[0]} << ","
                                       << int{got[1]} << "," << int{got[2]} << " reference "
                                       << int{expect[0]} << "," << int{expect[1]} << ","
                                       << int{expect[2]});
        }
        if (b < k_count) {
          if (apart(got, pixel(k_blocks + k_count + b, x, y)) > 2) ++coat_shows[b];
        } else {
          worst_uncoated = std::max(worst_uncoated, apart(got, pixel(b, x, y)));
        }
      }
    }
  }
  CHECK(covered > k_size * k_size / 5);
  // The default's pipeline draws a coated record as the same material with none, byte for byte.
  CHECK(unset_differs == 0u);
  // A scene with one coated material draws its others as before, to a code: the constant leaves the
  // branch in the program, and a compiler may round its other side another way.
  CHECK(worst_uncoated <= 1);
  for (u32 b = 0; b < k_count; ++b) {
    CAPTURE(std::string(k_coated[b].name));
    CHECK(coat_shows[b] > 500u);
  }
  MESSAGE("coated sphere, " << std::string(raster.name()) << " path on "
                            << std::string(device.adapter().name) << ": " << covered
                            << " covered pixels, " << k_count << " coats, worst " << worst
                            << " of 255 (tolerance 2), an uncoated material by the two pipelines "
                            << worst_uncoated << " apart");

  graph.reset();
  gfx::destroy_pipeline(device, coat_pipeline);
  gfx::destroy_pipeline(device, unset_pipeline);
  raster.destroy(device);
  gfx::destroy_shader_module(device, resolve_module);
  bindless.destroy();
  scene.destroy(device);
  for (gfx::BufferResource* b :
       {&host_color, &params, &vis, &lights, &cluster_materials, &materials, &triangles,
        &cluster_buffer}) {
    gfx::destroy_buffer(device, *b);
  }
  frames.destroy();
  device.destroy();
}
