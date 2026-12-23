// What the texture bound knows of a tile's mesh, with no device (roadmap W170; docs/subsystems/
// texture.md, "Stage 1: the bound, built", item 5; src/texture_bound_arrivals.h).
//
// What the cases hold: the level an instance needs is the worked numbers' from its distance, its
// scale and its mesh's density, the same however far from the world's origin it stands, and level 0
// wherever nothing bounds it; the table of a room's meshes, reserved once, takes every mesh of the
// room in and out without an allocation and keeps nothing of the mesh a slot held before; and a
// tile's mesh built with the bound on carries its images' densities and the sphere round it, and
// built with it off carries neither. The pictures are mesh_texture_tests.cpp's.
#include "../src/texture_bound_arrivals.h"

#include <core/containers/vector.h>
#include <core/memory/memory.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/scene.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <cmath>
#include <string>
#include <tile_mesh_fixture.h>

using namespace engine;
using namespace engine::renderer;

namespace {

// An instance of scale `scale` whose origin is `x` metres along x from the corner of `cell`.
gfx::InstanceDesc standing(Vec3i cell, f32 x, f32 scale) {
  gfx::InstanceDesc instance;
  instance.rows[0] = Vec4{scale, 0.0f, 0.0f, x};
  instance.rows[1] = Vec4{0.0f, scale, 0.0f, 0.0f};
  instance.rows[2] = Vec4{0.0f, 0.0f, scale, 0.0f};
  instance.cell = cell;
  return instance;
}

// 1,000 pixels a radian, and half for the corner's cos^2.
TextureView looking_from(WorldPos eye) {
  TextureView view;
  view.eye = eye;
  view.log2_c2_over_f = std::log2(0.5 / 1000.0);
  view.near_m = 0.01;
  return view;
}

constexpr f64 k_margin = 1.53125;                // the default's
constexpr Vec4 k_round{0.0f, 0.0f, 0.0f, 2.0f};  // a mesh in two metres round its origin

u32 level_of(const gfx::InstanceDesc& instance, const TextureView& view, f64 lead,
             f64 log2_texels_per_m) {
  const TextureReach reach = texture_instance_reach(instance, k_round, view.eye);
  REQUIRE(reach.drawn);
  return texture_level(log2_texels_per_m, texture_log2_side(1024, 2048),
                       texture_footprint(reach, view, lead), k_margin);
}

}  // namespace

TEST_CASE("texture arrivals: the level is the distance, the scale and the density's") {
  const TextureView view = looking_from(WorldPos{0.0, 0.0, 0.0});
  const f64 half = std::log2(0.5);  // half a repeat a metre of 1,024 texels: 512 texels a metre
  // 100 m off, 98 m to the sphere: a pixel is at least 98 * 0.5 / 1000 = 0.049 m, 25.1 texels,
  // log2 4.65, less the margin 3.12.
  const gfx::InstanceDesc far_one = standing(Vec3i{1, 0, 0}, 36.0f, 1.0f);
  CHECK(level_of(far_one, view, 0.0, half) == 3);
  // With 30 m of lead, 68 m: 17.4 texels, log2 4.12, less the margin 2.59.
  CHECK(level_of(far_one, view, 30.0, half) == 2);
  // Twice the size: 96 m to a sphere of 4 m, and half the texels a metre: 12.3, 3.62, 2.09.
  CHECK(level_of(standing(Vec3i{1, 0, 0}, 36.0f, 2.0f), view, 0.0, half) == 2);
  // An eye inside the sphere reads at the nearest a surface is taken to be: level 0.
  CHECK(level_of(standing(Vec3i{0, 0, 0}, 1.0f, 1.0f), view, 0.0, half) == 0);
  // A texture nothing bounds is whole at any distance, and so is any of a mesh that deforms.
  CHECK(level_of(standing(Vec3i{1000, 0, 0}, 0.0f, 1.0f), view, 0.0, -k_texture_never) == 0);
  gfx::InstanceDesc bent = standing(Vec3i{1000, 0, 0}, 0.0f, 1.0f);
  CHECK(level_of(bent, view, 0.0, half) > 3);
  bent.deform = 0;
  CHECK(level_of(bent, view, 0.0, half) == 0);
  // The same two places a million cells away: the same footprint, to the bit.
  const i32 away = 1 << 20;
  const TextureView there = looking_from(WorldPos{away * k_world_cell_m, 0.0, 0.0});
  const TextureReach here_reach = texture_instance_reach(far_one, k_round, view.eye);
  const TextureReach there_reach =
      texture_instance_reach(standing(Vec3i{away + 1, 0, 0}, 36.0f, 1.0f), k_round, there.eye);
  CHECK(texture_footprint(here_reach, view, 2.0) == texture_footprint(there_reach, there, 2.0));
  // An empty slot's record, of no size, asks nothing.
  CHECK_FALSE(
      texture_instance_reach(standing(Vec3i{0, 0, 0}, 1.0f, 0.0f), k_round, view.eye).drawn);
}

TEST_CASE("texture arrivals: a room's meshes come and go in the tables the load reserved") {
  constexpr u32 k_first = 7;
  constexpr u32 k_slots = 64;
  constexpr u32 k_records = 2 * k_slots;  // a material and the default, as the room counts them
  TextureArrivals arrivals;
  arrivals.create(k_first, k_slots, k_records);
  CHECK_FALSE(arrivals.holds(0));  // a mesh of the load
  CHECK_FALSE(arrivals.holds(k_first));
  CHECK(arrivals.users(k_first + k_slots).empty());  // past the room

  u32 wrong = 0;
  const u64 before = mem::allocations_on_thread();
  for (u32 round = 0; round < 3; ++round) {
    for (u32 s = 0; s < k_slots; ++s) {
      const u32 mesh = k_first + s;
      // Each round a mesh's records are elsewhere in the arena, and its textures others.
      const u32 at = (s + round * 5) % k_slots * 2;
      arrivals.begin(mesh, at, 2, Vec4{0.0f, 0.0f, 0.0f, 1.0f + static_cast<f32>(round)});
      for (u32 k = 0; k < 2 * TextureArrivals::k_users_a_record; ++k)
        arrivals.add(mesh, 100 * round + s + k, static_cast<f64>(k));
      arrivals.add(mesh, 100 * round + s + 3, -4.0);  // again, thinner: once, at the lesser
      arrivals.add(mesh, 100 * round + s + 3, 9.0);   // and again, denser: as it was
    }
    for (u32 s = 0; s < k_slots; ++s) {
      const u32 mesh = k_first + s;
      const std::span<const TextureUser> users = arrivals.users(mesh);
      if (users.size() != 2 * TextureArrivals::k_users_a_record) {
        ++wrong;
        continue;
      }
      for (u32 k = 0; k < users.size(); ++k) {
        const f64 density = k == 3 ? -4.0 : static_cast<f64>(k);
        if (users[k].texture != 100 * round + s + k || users[k].log2_texels_per_m != density)
          ++wrong;
      }
      if (arrivals.sphere(mesh).w != 1.0f + static_cast<f32>(round)) ++wrong;
    }
    for (u32 s = 0; s < k_slots; ++s) {
      arrivals.forget(k_first + s);
      if (arrivals.holds(k_first + s) || !arrivals.users(k_first + s).empty()) ++wrong;
    }
  }
  const u64 allocated = mem::allocations_on_thread() - before;
  CHECK(wrong == 0);
  CHECK(allocated == 0);
}

TEST_CASE("texture arrivals: a tile's mesh is measured as it is built, with the bound on alone") {
  test::register_tile_rocks();
  test::TempDir tmp{"engine_renderer_texture_arrivals"};
  scene_gen::PlacementMesh mesh;
  mesh.path = test::tile_rock_path(0, 0);
  mesh.name = "rock";
  mesh.recipe = test::tile_rock_recipe(0, 0, 12, test::k_tile_rock_textured);
  PlacementMeshOptions options;
  options.ddc = tmp.file("ddc");
  options.cache = true;
  options.textures = true;

  std::string error;
  PlacementMeshData off;
  REQUIRE_MESSAGE(load_placement_mesh(mesh, options, off, error), error);
  REQUIRE_MESSAGE(off.textures.size() == 2, off.textures_why);
  CHECK(off.source.texture_least_density.empty());

  tunables::Tunable* const bound = tunables::find("renderer.textures.bound");
  REQUIRE(bound != nullptr);
  REQUIRE_MESSAGE(bound->set_from_text("true", &error), error);
  PlacementMeshData on;
  const bool built = load_placement_mesh(mesh, options, on, error);
  bound->reset();
  REQUIRE_MESSAGE(built, error);
  REQUIRE(on.textures.size() == 2);
  REQUIRE(on.source.texture_least_density.size() == on.source.data.images.size());
  for (const PlacementTexture& texture : on.textures) {
    // The rock maps three repeats over its six metres, so half a repeat a metre on the flat, and
    // less along a slope's steepest line.
    const f64 density = on.source.texture_least_density[texture.image];
    MESSAGE("image " << texture.image << ": " << density << " repeats a metre at the least");
    CHECK(density > 0.0);
    CHECK(density < 0.51);
  }
  const Vec4 sphere = on.source.texture_sphere;
  u32 outside = 0;
  for (const Vec3& v : on.lod.mesh.vertices) {
    const Vec3 d = v - Vec3{sphere.x, sphere.y, sphere.z};
    outside += dot(d, d) > sphere.w * sphere.w ? 1u : 0u;
  }
  REQUIRE(on.lod.mesh.vertices.size() > 0);
  CHECK(outside == 0);
  // The measure is all that differs: the mesh and its textures are the same build.
  CHECK(on.source.source_hash == off.source.source_hash);
  CHECK(on.textures[0].key == off.textures[0].key);
  CHECK(on.textures[1].key == off.textures[1].key);
}
