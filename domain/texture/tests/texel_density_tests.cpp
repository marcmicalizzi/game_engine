// A texture sized by its asset (texture.md, "Sized by the asset"; roadmap G14): the density
// measure, the option that caps level 0, and the rule that a capped texture's levels are the
// uncapped texture's own.
#include "fixtures.h"

#include <domain/geometry/cluster_lod.h>
#include <domain/geometry/material_sampling.h>
#include <domain/texture/texel_density.h>
#include <domain/texture/texture_build.h>
#include <domain/texture/texture_file.h>

#include <doctest/doctest.h>

#include <cstring>

using namespace engine;
using namespace engine::texture;

namespace {

// A square of `side` metres in the xz plane, UVs 0..`uv` along both axes, one material whose base
// colour is image 0 and whose normal map is image 1.
struct Quad {
  Vector<Vec3> positions;
  Vector<Vec2> uvs;
  Vector<u32> indices;
  Vector<u32> material;
  Vector<geometry::ClusterFileMaterial> materials;
};

Quad quad(f32 side, f32 uv_u, f32 uv_v) {
  Quad q;
  q.positions = {Vec3{0.0f, 0.0f, 0.0f}, Vec3{side, 0.0f, 0.0f}, Vec3{side, 0.0f, side},
                 Vec3{0.0f, 0.0f, side}};
  q.uvs = {Vec2{0.0f, 0.0f}, Vec2{uv_u, 0.0f}, Vec2{uv_u, uv_v}, Vec2{0.0f, uv_v}};
  q.indices = {0, 2, 1, 0, 3, 2};
  q.material = {0, 0};
  geometry::ClusterFileMaterial m;
  m.base_color_image = 0;
  m.normal_image = 1;
  q.materials.push_back(m);
  return q;
}

void measure(const Quad& q, Vector<ImageDensity>& out,
             std::span<const geometry::ClusterFileMaterialSampling> sampling = {}) {
  measure_image_density({q.positions.data(), q.positions.size()}, {q.uvs.data(), q.uvs.size()},
                        {q.indices.data(), q.indices.size()},
                        {q.material.data(), q.material.size()},
                        {q.materials.data(), q.materials.size()}, sampling, 3, out);
}

}  // namespace

TEST_CASE("texel density: a 20 cm box face mapped once is five UV units a metre") {
  Vector<ImageDensity> d;
  measure(quad(0.2f, 1.0f, 1.0f), d);
  REQUIRE(d.size() == 3);
  CHECK(d[0].triangles == 2);
  CHECK(d[0].surface_m2 == doctest::Approx(0.04).epsilon(1e-6));
  CHECK(d[0].uv_area == doctest::Approx(1.0).epsilon(1e-6));
  CHECK(d[0].uv_per_m == doctest::Approx(5.0).epsilon(1e-6));
  CHECK(d[0].uv_per_m_mean == doctest::Approx(5.0).epsilon(1e-6));
  CHECK(d[1].uv_per_m == doctest::Approx(5.0).epsilon(1e-6));  // the normal map, the same UVs
  CHECK(d[2].triangles == 0);                                  // nothing samples image 2
  CHECK(d[2].uv_per_m == 0.0);
  // A 2,048 image there is 10,240 texels a metre; at 2,000 texels a metre the view needs 400
  // texels a side, which the option keeps as 512: level 2 of the 2,048 chain.
  CHECK(needed_side(d[0].uv_per_m, 1.0, 2000.0) == 512);
  CHECK(texture_levels_dropped(2048, 2048, 512) == 2);
  // An instance twice the size needs twice the texels.
  CHECK(needed_side(d[0].uv_per_m, 2.0, 2000.0) == 1024);
}

TEST_CASE("texel density: the least stretched direction decides, and a slot's scale counts") {
  Vector<ImageDensity> d;
  // A 0.2 m face mapped to 4 by 1 UV units: 20 a metre along x, 5 along z.
  measure(quad(0.2f, 4.0f, 1.0f), d);
  CHECK(d[0].uv_per_m == doctest::Approx(5.0).epsilon(1e-6));        // 1 / 0.2 along z
  CHECK(d[0].uv_per_m_mean == doctest::Approx(10.0).epsilon(1e-6));  // sqrt(4 / 0.04)
  // KHR_texture_transform's scale of 3 on the base colour multiplies the density, and of every
  // slot: the renderer draws a material's slots with the one transform it keeps, the base
  // colour's, so the normal map's own scale of 1 is not what is drawn.
  geometry::TextureSlotSampling slots[geometry::k_material_slots];
  slots[geometry::k_slot_base_color].transform.scale = Vec2{3.0f, 3.0f};
  const geometry::ClusterFileMaterialSampling record =
      geometry::encode_material_sampling(slots, 1.0f);
  measure(quad(0.2f, 1.0f, 1.0f), d, {&record, 1});
  CHECK(d[0].uv_per_m == doctest::Approx(15.0).epsilon(1e-6));
  CHECK(d[1].uv_per_m == doctest::Approx(15.0).epsilon(1e-6));
}

TEST_CASE("texel density: a sliver under one percent of the surface does not hold the cap") {
  Quad q = quad(0.2f, 1.0f, 1.0f);
  // A triangle of a thousandth of the face's area whose UVs barely move: an exporter's squeezed
  // island. It alone would make the minimum near zero.
  const u32 base = static_cast<u32>(q.positions.size());
  q.positions.push_back(Vec3{0.0f, 0.1f, 0.0f});
  q.positions.push_back(Vec3{0.02f, 0.1f, 0.0f});
  q.positions.push_back(Vec3{0.0f, 0.1f, 0.004f});
  q.uvs.push_back(Vec2{0.5f, 0.5f});
  q.uvs.push_back(Vec2{0.5001f, 0.5f});
  q.uvs.push_back(Vec2{0.5f, 0.5001f});
  q.indices.push_back(base);
  q.indices.push_back(base + 2);
  q.indices.push_back(base + 1);
  q.material.push_back(0);
  Vector<ImageDensity> d;
  measure(q, d);
  CHECK(d[0].triangles == 3);
  CHECK(d[0].uv_per_m == doctest::Approx(5.0).epsilon(1e-6));
}

TEST_CASE("texel density: one triangle with no UV extent along a direction makes the least 0") {
  // Level 0 lies flat, one repeat over its 4 m along x and one over its 2 m along z: 1/4 and 1/2 a
  // metre, so the least is 0.25. Level 1's triangle stands upright, its three UVs on one line.
  geometry::ClusterLodMesh lod;
  lod.mesh.vertices = {Vec3{0.0f, 0.0f, 0.0f}, Vec3{4.0f, 0.0f, 0.0f}, Vec3{0.0f, 0.0f, 2.0f},
                       Vec3{0.0f, 0.0f, 0.0f}, Vec3{4.0f, 0.0f, 0.0f}, Vec3{2.0f, 3.0f, 0.0f}};
  const Vec2 uvs[6] = {Vec2{0.0f, 0.0f}, Vec2{1.0f, 0.0f}, Vec2{0.0f, 1.0f},
                       Vec2{0.0f, 0.0f}, Vec2{1.0f, 0.0f}, Vec2{0.5f, 0.0f}};
  for (const Vec2 uv : uvs) {
    geometry::VertexAttributes attributes;
    attributes.uv_half2 = geometry::encode_half2(uv);
    lod.mesh.attributes.push_back(attributes);
  }
  geometry::ClusterFileMaterial material;
  material.base_color_image = 0;
  Vector<f64> least;
  for (u32 level = 0; level < 2; ++level) {
    geometry::ClusterDesc cluster;
    cluster.vertex_offset = level * 3;
    cluster.triangle_offset = level;
    cluster.vertex_count = 3;
    cluster.triangle_count = 1;
    lod.mesh.clusters.push_back(cluster);
    lod.mesh.triangles.push_back(geometry::ClusterMesh::pack(0, 2, 1));
    geometry::ClusterLodDesc desc{};
    desc.level = level;
    lod.lod.push_back(desc);
    least_cluster_density(lod, {}, {&material, 1}, {}, 1, least);
    REQUIRE(least.size() == 1);
    CHECK(least[0] == (level == 0 ? 0.25 : 0.0));
  }
}

namespace {

struct Corner {
  Vec3 position;
  Vec2 uv;
};

// A mesh of one cluster a triangle, three corners each, whose one material samples image 0. With
// `grid` it has its 16-bit positions, as every mesh a load measures has.
geometry::ClusterLodMesh triangles_of(std::span<const Corner> corners, bool grid) {
  geometry::ClusterLodMesh lod;
  for (const Corner& corner : corners) {
    lod.mesh.vertices.push_back(corner.position);
    geometry::VertexAttributes attributes;
    attributes.uv_half2 = geometry::encode_half2(corner.uv);
    lod.mesh.attributes.push_back(attributes);
  }
  for (u32 t = 0; t < corners.size() / 3; ++t) {
    geometry::ClusterDesc cluster;
    cluster.vertex_offset = t * 3;
    cluster.triangle_offset = t;
    cluster.vertex_count = 3;
    cluster.triangle_count = 1;
    lod.mesh.clusters.push_back(cluster);
    lod.mesh.triangles.push_back(geometry::ClusterMesh::pack(0, 1, 2));
    lod.lod.push_back(geometry::ClusterLodDesc{});
  }
  if (grid) geometry::quantize_positions(lod.mesh);
  return lod;
}

// `uv_scale` is the material's texture transform's.
f64 least_of(const geometry::ClusterLodMesh& lod, LeastDensity rule,
             Vec2 uv_scale = Vec2{1.0f, 1.0f}) {
  geometry::ClusterFileMaterial material;
  material.base_color_image = 0;
  geometry::TextureSlotSampling slots[geometry::k_material_slots];
  slots[geometry::k_slot_base_color].transform.scale = uv_scale;
  const geometry::ClusterFileMaterialSampling sampling =
      geometry::encode_material_sampling(slots, 1.0f);
  Vector<f64> least;
  least_cluster_density(lod, {}, {&material, 1}, {&sampling, 1}, 1, least, rule);
  REQUIRE(least.size() == 1);
  return least[0];
}

}  // namespace

// W445 (texture.md, "Stage 1: the bound, built", item 6). By hand: the upright triangle's UVs run
// one repeat over its 4 m along x and not at all up, so its two singular values are 1/4 and 0,
// their root mean square 1/4 over the root of 2, and a sixteenth of that is 0.0110485.
TEST_CASE("texel density: UVs on a line have a sixteenth of the mean stretch and on a point none") {
  const Corner flat[3] = {{Vec3{0.0f, 0.0f, 0.0f}, Vec2{0.0f, 0.0f}},
                          {Vec3{4.0f, 0.0f, 0.0f}, Vec2{1.0f, 0.0f}},
                          {Vec3{0.0f, 0.0f, 2.0f}, Vec2{0.0f, 1.0f}}};
  const Corner upright[3] = {{Vec3{0.0f, 0.0f, 0.0f}, Vec2{0.0f, 0.0f}},
                             {Vec3{4.0f, 0.0f, 0.0f}, Vec2{1.0f, 0.0f}},
                             {Vec3{2.0f, 3.0f, 0.0f}, Vec2{0.5f, 0.0f}}};
  const Corner point[3] = {{Vec3{0.0f, 0.0f, 0.0f}, Vec2{0.5f, 0.5f}},
                           {Vec3{4.0f, 0.0f, 0.0f}, Vec2{0.5f, 0.5f}},
                           {Vec3{2.0f, 3.0f, 0.0f}, Vec2{0.5f, 0.5f}}};
  // Healthy: a quarter and a half a metre, and the lesser is far over the sixteenth: to the bit.
  CHECK(least_of(triangles_of(flat, false), LeastDensity::minor) == 0.25);
  CHECK(least_of(triangles_of(flat, false), LeastDensity::anisotropic) == 0.25);
  // The premise: today's rule finds nothing on the line, and the default is today's rule.
  REQUIRE(least_of(triangles_of(upright, false), LeastDensity::minor) == 0.0);
  CHECK(least_of(triangles_of(upright, false), LeastDensity::anisotropic) ==
        doctest::Approx(0.011048543456039806).epsilon(1e-12));
  // A point is asked for at level 0 by every pixel of it, so it stays whole.
  CHECK(least_of(triangles_of(point, false), LeastDensity::minor) == 0.0);
  CHECK(least_of(triangles_of(point, false), LeastDensity::anisotropic) == 0.0);
}

// The positions a pixel is shaded from are the grid's. The first triangle spans 65,535 steps of
// 1/64 m, so every position on the grid is exact in a float; its UVs are dense enough that it never
// decides against the second, which is a few steps wide.
TEST_CASE("texel density: the anisotropic rule takes the grid and by its edges what it closes") {
  const Corner wide[3] = {{Vec3{0.0f, 0.0f, 0.0f}, Vec2{0.0f, 0.0f}},
                          {Vec3{1023.984375f, 0.0f, 0.0f}, Vec2{32768.0f, 0.0f}},
                          {Vec3{0.0f, 0.0f, 512.0f}, Vec2{0.0f, 32768.0f}}};
  const f64 alone = least_of(triangles_of(wide, true), LeastDensity::anisotropic);
  REQUIRE(alone > 31.0);
  const auto beside_wide = [&](const Corner(&small_one)[3], bool grid) {
    const Corner both[6] = {wide[0], wide[1], wide[2], small_one[0], small_one[1], small_one[2]};
    return triangles_of(both, grid);
  };

  // 20 mm by 50 mm, which the grid makes 1 step by 3: 20 repeats a metre along the longer edge as
  // floats, 64/3 on the grid.
  const Corner thin[3] = {{Vec3{10.0f, 0.0f, 10.0f}, Vec2{0.0f, 0.0f}},
                          {Vec3{10.02f, 0.0f, 10.0f}, Vec2{1.0f, 0.0f}},
                          {Vec3{10.0f, 0.0f, 10.05f}, Vec2{0.0f, 1.0f}}};
  const geometry::ClusterLodMesh on_grid = beside_wide(thin, true);
  REQUIRE(on_grid.mesh.quant_scale == 1.0f / 64.0f);
  Corner snapped[3] = {thin[0], thin[1], thin[2]};
  for (u32 k = 0; k < 3; ++k)
    snapped[k].position = geometry::dequantize_position(on_grid.mesh, 3 + k);
  REQUIRE(snapped[1].position.x == 10.015625f);
  REQUIRE(snapped[2].position.z == 10.046875f);
  CHECK(least_of(on_grid, LeastDensity::minor) == doctest::Approx(20.0).epsilon(1e-4));
  const f64 measured = least_of(on_grid, LeastDensity::anisotropic);
  CHECK(measured == doctest::Approx(64.0 / 3.0).epsilon(1e-12));
  CHECK(measured == least_of(beside_wide(snapped, false), LeastDensity::anisotropic));

  // The second triangle's corners in whole steps from its first, along x and along z.
  const auto steps_of = [](const geometry::ClusterLodMesh& lod, u32 corner, u32 axis) {
    return i32{lod.mesh.quantized[(3 + corner) * 3 + axis]} - i32{lod.mesh.quantized[9 + axis]};
  };

  // A millimetre across is one place on the grid. A ray that meets it reads a whole repeat, a level
  // always held, but for UVs on a point, where it reads level 0; and a transform that scales the
  // one direction its UVs have by 0 makes a point of them.
  Corner closed[3] = {{Vec3{10.0f, 0.0f, 10.0f}, Vec2{0.0f, 0.0f}},
                      {Vec3{10.001f, 0.0f, 10.0f}, Vec2{1.0f, 0.0f}},
                      {Vec3{10.0f, 0.0f, 10.001f}, Vec2{2.0f, 0.0f}}};
  const geometry::ClusterLodMesh gone = beside_wide(closed, true);
  for (u32 k = 1; k < 3; ++k) {
    for (u32 axis = 0; axis < 3; ++axis)
      REQUIRE(steps_of(gone, k, axis) == 0);
  }
  CHECK(least_of(gone, LeastDensity::minor) == 0.0);
  CHECK(least_of(gone, LeastDensity::anisotropic) == alone);
  CHECK(least_of(gone, LeastDensity::anisotropic, Vec2{0.0f, 1.0f}) == 0.0);
  for (Corner& corner : closed)
    corner.uv = Vec2{0.5f, 0.5f};
  CHECK(least_of(beside_wide(closed, true), LeastDensity::anisotropic) == 0.0);

  // Two corners on one place, one repeat apart, and the third a metre off with the first's UV. The
  // hit's area there is a rounding, so it can ask for as fine as the edges say: the metre from the
  // second corner to the third holds one repeat, 1 over the root of 512 a metre.
  const Corner pair[3] = {{Vec3{10.0f, 0.0f, 10.0f}, Vec2{0.0f, 0.0f}},
                          {Vec3{10.001f, 0.0f, 10.0f}, Vec2{1.0f, 0.0f}},
                          {Vec3{10.0f, 0.0f, 11.0f}, Vec2{0.0f, 0.0f}}};
  const geometry::ClusterLodMesh paired = beside_wide(pair, true);
  REQUIRE(steps_of(paired, 1, 0) == 0);
  REQUIRE(steps_of(paired, 1, 2) == 0);
  REQUIRE(steps_of(paired, 2, 2) == 64);
  CHECK(least_of(paired, LeastDensity::anisotropic) ==
        doctest::Approx(0.044194173824159220).epsilon(1e-12));
  CHECK(least_of(paired, LeastDensity::anisotropic, Vec2{0.0f, 1.0f}) == 0.0);

  // Three places on a line, a half metre apart, a repeat between the first two and half a one
  // between the others: the greatest of 2, 1.5 and 1 repeats a metre, over the root of 512.
  const Corner row[3] = {{Vec3{10.0f, 0.0f, 10.0f}, Vec2{0.0f, 0.0f}},
                         {Vec3{10.5f, 0.0f, 10.0f}, Vec2{1.0f, 0.0f}},
                         {Vec3{11.0f, 0.0f, 10.001f}, Vec2{1.5f, 0.0f}}};
  const geometry::ClusterLodMesh in_a_row = beside_wide(row, true);
  REQUIRE(steps_of(in_a_row, 1, 0) == 32);
  REQUIRE(steps_of(in_a_row, 2, 0) == 64);
  REQUIRE(steps_of(in_a_row, 2, 2) == 0);
  CHECK(least_of(in_a_row, LeastDensity::anisotropic) ==
        doctest::Approx(0.088388347648318440).epsilon(1e-12));
}

// The quad the device cases stretch (texture_tests.cpp, "a quad with its UVs on a line ..."), by
// itself: 2 m square, 16 repeats across and none down. Its singular values are 8 and 0, so 8 over
// the root of 2 over 16. That file holds the quad its own loader reads to the same figure.
TEST_CASE("texel density: a quad stretched to 8 repeats a metre and none has a density of 0.354") {
  const Corner corners[6] = {
      {Vec3{-1.0f, -1.0f, 0.0f}, Vec2{0.0f, 0.0f}}, {Vec3{1.0f, -1.0f, 0.0f}, Vec2{16.0f, 0.0f}},
      {Vec3{1.0f, 1.0f, 0.0f}, Vec2{16.0f, 0.0f}},  {Vec3{-1.0f, -1.0f, 0.0f}, Vec2{0.0f, 0.0f}},
      {Vec3{1.0f, 1.0f, 0.0f}, Vec2{16.0f, 0.0f}},  {Vec3{-1.0f, 1.0f, 0.0f}, Vec2{0.0f, 0.0f}}};
  for (const bool grid : {false, true}) {
    CAPTURE(grid);
    const geometry::ClusterLodMesh lod = triangles_of(corners, grid);
    REQUIRE(lod.mesh.quantized.empty() == !grid);
    CHECK(least_of(lod, LeastDensity::minor) == 0.0);
    CHECK(least_of(lod, LeastDensity::anisotropic) ==
          doctest::Approx(0.35355339059327373).epsilon(1e-7));
  }
}

TEST_CASE("texel density: needed_side rounds up to a power of two and gives up past the largest") {
  CHECK(needed_side(5.0, 1.0, 5.0) == 1);
  CHECK(needed_side(5.0, 1.0, 5.1) == 2);
  CHECK(needed_side(1.0, 1.0, 16384.0) == 16384);
  CHECK(needed_side(1.0, 1.0, 16385.0) == 0);
  CHECK(needed_side(0.0, 1.0, 100.0) == 0);
  CHECK(needed_side(5.0, 0.0, 100.0) == 0);
  CHECK(needed_side(5.0, 1.0, 0.0) == 0);
}

TEST_CASE("texture cap: levels dropped follow the shorter side and stop at the chain's end") {
  CHECK(texture_levels_dropped(2048, 2048, 0) == 0);
  CHECK(texture_levels_dropped(2048, 2048, 4096) == 0);
  CHECK(texture_levels_dropped(2048, 2048, 2048) == 0);
  CHECK(texture_levels_dropped(2048, 2048, 1024) == 1);
  CHECK(texture_levels_dropped(2048, 2048, 600) == 1);  // kept as 1,024
  CHECK(texture_levels_dropped(2048, 512, 256) == 1);   // 1,024 x 256
  CHECK(texture_levels_dropped(1500, 1500, 1024) == 0);
  CHECK(texture_levels_dropped(1500, 1500, 512) == 1);  // 750
  CHECK(texture_levels_dropped(64, 64, 1) == 6);        // the 1x1 level is the last
  CHECK(texture_levels_dropped(64, 16, 1) == 6);        // 1x1 too: the longer side decides
}

TEST_CASE("texture cap: packed in its own bits, absent from every word that states none") {
  TextureBuildOptions options;
  options.format = FormatChoice::bc7;
  const u32 uncapped = pack_texture_options(options);
  CHECK((uncapped & 0xf000u) == 0);
  options.needed_side = 512;
  const u32 capped = pack_texture_options(options);
  CHECK(capped == (uncapped | (10u << 12)));
  TextureBuildOptions back;
  REQUIRE(unpack_texture_options(capped, back));
  CHECK(back.needed_side == 512);
  options.needed_side = 600;  // not a power of two: kept as the next one up
  REQUIRE(unpack_texture_options(pack_texture_options(options), back));
  CHECK(back.needed_side == 1024);
  options.needed_side = 1;
  REQUIRE(unpack_texture_options(pack_texture_options(options), back));
  CHECK(back.needed_side == 1);
  options.needed_side = 20000;  // past the largest side: nothing can be left out
  CHECK(pack_texture_options(options) == uncapped);
  options.needed_side = 0;
  CHECK(texture_cache_key(0x1234u, options) != 0);
  TextureBuildOptions capped_options = options;
  capped_options.needed_side = 16;
  CHECK(texture_cache_key(0x1234u, capped_options) != texture_cache_key(0x1234u, options));
}

TEST_CASE("texture cap: the kept levels are the uncapped texture's own, byte for byte") {
  struct Case {
    bool normal;
    bool srgb;
    u8 cutoff;
  };
  const Case cases[] = {{false, true, 0}, {true, false, 0}, {false, true, 128}};
  for (const Case& c : cases) {
    CAPTURE(c.normal);
    CAPTURE(static_cast<u32>(c.cutoff));
    Vector<u8> image;
    if (c.normal) {
      test_fixtures::normal_image(64, 32, image);
    } else {
      test_fixtures::colour_image(64, 32, c.cutoff != 0, image);
    }
    TextureBuildOptions options;
    options.normal_map = c.normal;
    options.color_space = c.srgb ? ColorSpace::srgb : ColorSpace::linear;
    options.alpha_cutoff = c.cutoff;
    options.edge_x = EdgeMode::repeat;
    TextureData full;
    std::string error;
    REQUIRE_MESSAGE(
        build_texture({image.data(), image.size()}, 64, 32, 4, options, full, nullptr, &error),
        error);
    options.needed_side = 8;  // 64 x 32 -> 16 x 8: two levels left out
    TextureData capped;
    REQUIRE_MESSAGE(
        build_texture({image.data(), image.size()}, 64, 32, 4, options, capped, nullptr, &error),
        error);
    REQUIRE(full.levels.size() == 7);
    REQUIRE(capped.levels.size() == 5);
    CHECK(capped.width == 16);
    CHECK(capped.height == 8);
    CHECK(capped.format == full.format);
    CHECK(capped.flags == full.flags);
    for (u32 i = 0; i < capped.levels.size(); ++i) {
      const std::span<const u8> a = capped.level_bytes(i);
      const std::span<const u8> b = full.level_bytes(i + 2);
      REQUIRE(a.size() == b.size());
      CHECK(std::memcmp(a.data(), b.data(), a.size()) == 0);
    }
    if (c.normal) {
      // The normal-variance chain loses the same two levels.
      REQUIRE(!full.normal_variance.empty());
      CHECK(capped.normal_variance.size() < full.normal_variance.size());
    }
    // Without mips the kept level alone, the same bytes again.
    options.mips = false;
    TextureData single;
    REQUIRE(
        build_texture({image.data(), image.size()}, 64, 32, 4, options, single, nullptr, &error));
    REQUIRE(single.levels.size() == 1);
    const std::span<const u8> a = single.level_bytes(0);
    const std::span<const u8> b = full.level_bytes(2);
    REQUIRE(a.size() == b.size());
    CHECK(std::memcmp(a.data(), b.data(), a.size()) == 0);
  }
}
