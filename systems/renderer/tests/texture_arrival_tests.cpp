// What the texture bound knows of a tile's mesh, with no device (roadmap W170; docs/subsystems/
// texture.md, "Stage 1: the bound, built", item 5; src/texture_bound_arrivals.h and the members of
// src/texture_bound_state.h that need no device).
//
// What the cases hold: the level an instance needs is the worked numbers' from its distance, its
// scale and its mesh's density, the same however far from the world's origin it stands, and level 0
// wherever nothing bounds it; the table of a room's meshes, reserved once, takes every mesh of the
// room in and out without an allocation and keeps nothing of the mesh a slot held before; the bound
// asks the same of a mesh a tile brought, evaluated or placed since, as of one of the load's; a
// tile that comes and goes leaves the bound as it found it; an arrival, asked about or not, only
// asks the reader, and allocates nothing on the frame's thread; the room's records are counted with
// the bound on as under a ceiling; a projected material's texture is whole on either kind of mesh
// (W446); and a tile's mesh built with the bound on carries its images' densities and the sphere
// round it, and built with it off carries neither. The pictures are mesh_texture_tests.cpp's.
// Beside them, the frame that waits for its reads (T475), which is the same state's; and the
// density under `renderer.textures.hit_floor` (W445): the level kept is never coarser than one a
// pixel or a ray's hit asks for, on random triangles; the fixture's simplified rocks have a
// density; the sampler takes no more taps than that density counts on; and the shader's floor is
// that density's size, is no less than any edge's stretch and is on both widths taken from a hit,
// read out of its source.
#include "../src/texture_bound_state.h"

#include <core/containers/vector.h>
#include <core/memory/memory.h>
#include <domain/geometry/cluster.h>
#include <domain/geometry/cluster_lod.h>
#include <domain/geometry/material_sampling.h>
#include <domain/gfx/bindless.h>
#include <domain/texture/texel_density.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/scene.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <tile_mesh_fixture.h>
#include <utility>
#include <vector>

namespace engine::renderer::detail {
// gpu_scene.cpp's, declared here as gpu_scene_textures.cpp declares it.
gfx::SamplerDesc material_sampler_desc(const geometry::TextureSampler& sampler, bool mipmapped);
}  // namespace engine::renderer::detail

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

// `count` textures of 1,024 texels a side held from level `floor_top`, as a load leaves them, after
// a first frame seen from the world's origin with a lead of 2 m. The reader's thread is not
// started, so what is asked of it stays in the queue; the files named are not there, so a read on
// this thread would fail.
void hold_textures(TextureBoundState& s, u32 count, u32 floor_top) {
  for (u32 t = 0; t < count; ++t) {
    TextureBoundState::Texture texture;
    texture.key = t + 1;
    texture.path = "no such file.tex";
    texture.width = texture.height = 1024;
    texture.levels = 11;
    texture.floor_top = floor_top;
    texture.resident_top = texture.wanted_top = texture.now_top = floor_top;
    texture.pair = t;
    texture.placed = true;
    s.textures.push_back(std::move(texture));
  }
  s.reads.bound = texture_read_slots(count);
  s.queue.reserve(s.reads.bound);
  s.bound = true;
  s.settled = true;
  s.eval = looking_from(WorldPos{0.0, 0.0, 0.0});
  s.eval_lead = 2.0;
}

// A mesh room from mesh 0 on, the scene having no other mesh.
void make_room(TextureBoundState& s, u32 slots) {
  s.tile_meshes.create(0, slots, slots);
  s.mesh_q.assign(slots, k_texture_never);
  s.mesh_q_now.assign(slots, k_texture_never);
}

gfx::InstanceDesc of_mesh(u32 mesh, gfx::InstanceDesc instance) {
  instance.mesh = mesh;
  return instance;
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

// The same meshes and the same instances three times: as the load's, as tiles', and as tiles'
// placed after an evaluation that saw none of them. Whatever the eye, all three want the same.
TEST_CASE("texture arrivals: a tile's instances ask what the load's would") {
  constexpr u32 k_meshes = 3;
  constexpr u32 k_textures = 4;
  constexpr u32 k_coarsest = 10;  // a floor of one texel, so that every level can be an answer
  struct Sampled {
    u32 mesh;
    u32 texture;
    f64 repeats_per_m;  // 0: nothing bounds it
  };
  const Sampled sampled[] = {{0, 0, 0.5}, {0, 1, 0.25}, {1, 1, 0.5}, {1, 2, 2.0}, {2, 3, 0.0}};
  const auto log2_of = [](f64 repeats) {
    return repeats > 0.0 ? std::log2(repeats) : -k_texture_never;
  };
  const gfx::InstanceDesc instances[] = {
      of_mesh(0, standing(Vec3i{1, 0, 0}, 36.0f, 1.0f)),   // 100 m
      of_mesh(0, standing(Vec3i{4, 0, 0}, 44.0f, 2.0f)),   // 300 m, twice the size
      of_mesh(1, standing(Vec3i{6, 0, 0}, 16.0f, 1.0f)),   // 400 m
      of_mesh(2, standing(Vec3i{78, 0, 0}, 8.0f, 1.0f))};  // 5,000 m

  TextureBoundState load;
  hold_textures(load, k_textures, k_coarsest);
  load.mesh_users.resize(k_meshes);
  load.mesh_sphere.assign(k_meshes, k_round);
  load.mesh_q.assign(k_meshes, k_texture_never);
  load.mesh_q_now.assign(k_meshes, k_texture_never);
  TextureBoundState tiles;
  TextureBoundState placed;
  for (TextureBoundState* s : {&tiles, &placed}) {
    hold_textures(*s, k_textures, k_coarsest);
    make_room(*s, k_meshes);
    for (u32 m = 0; m < k_meshes; ++m)
      s->tile_meshes.begin(m, m, 1, k_round);
  }
  for (const Sampled& one : sampled) {
    load.mesh_users[one.mesh].push_back(TextureUser{one.texture, log2_of(one.repeats_per_m)});
    tiles.tile_meshes.add(one.mesh, one.texture, log2_of(one.repeats_per_m));
    placed.tile_meshes.add(one.mesh, one.texture, log2_of(one.repeats_per_m));
  }

  u32 apart = 0;
  for (const f64 x : {0.0, 90.0, 210.0, 395.0, 2'000.0, 4'999.0}) {
    for (TextureBoundState* s : {&load, &tiles, &placed})
      s->eval = looking_from(WorldPos{x, 0.0, 0.0});
    load.evaluate(instances, k_margin);
    tiles.evaluate(instances, k_margin);
    placed.evaluate({}, k_margin);
    for (const gfx::InstanceDesc& instance : instances)
      placed.place(instance, k_margin);
    for (u32 t = 0; t < k_textures; ++t) {
      const TextureBoundState::Texture& want = load.textures[t];
      for (const TextureBoundState* s : {&tiles, &placed}) {
        if (s->textures[t].wanted_top != want.wanted_top) ++apart;
        if (s->textures[t].now_top != want.now_top) ++apart;
      }
    }
    if (x == 0.0) {
      // Two metres of lead. Texture 0: 96 m, 0.048 m a pixel, 24.6 texels, log2 4.62, less the
      // margin 3.09. Texture 1, half as dense on the same mesh: 2.09. Texture 2: 396 m, 405
      // texels, 8.66, 7.13. Texture 3: whole.
      CHECK(load.textures[0].wanted_top == 3);
      CHECK(load.textures[1].wanted_top == 2);
      CHECK(load.textures[2].wanted_top == 7);
      CHECK(load.textures[3].wanted_top == 0);
    }
  }
  CHECK(apart == 0);
}

// Into another slot each time, near enough to want level 0, and gone again before the next.
TEST_CASE("texture arrivals: a tile that comes and goes leaves the bound as it found it") {
  constexpr u32 k_slots = 4;
  constexpr u32 k_floor = 3;
  constexpr u32 k_rounds = 100;
  TextureBoundState s;
  hold_textures(s, 2, k_floor);
  make_room(s, k_slots);
  s.evaluate({}, k_margin);

  u32 wrong = 0;
  const u64 before = mem::allocations_on_thread();
  for (u32 round = 0; round < k_rounds; ++round) {
    const u32 mesh = round % k_slots;
    s.tile_meshes.begin(mesh, mesh, 1, k_round);
    s.tile_meshes.add(mesh, 0, std::log2(0.5));
    // 20 m: 0.008 m a pixel at the lead, 4.1 texels, less the margin 0.50: level 0.
    const gfx::InstanceDesc here = of_mesh(mesh, standing(Vec3i{0, 0, 0}, 20.0f, 1.0f));
    s.place(here, k_margin);
    if (s.textures[0].wanted_top != 0 || s.textures[1].wanted_top != k_floor) ++wrong;
    s.evaluate(std::span<const gfx::InstanceDesc>(&here, 1), k_margin);
    if (s.textures[0].wanted_top != 0 || s.textures[1].wanted_top != k_floor) ++wrong;
    if (!s.count_late(false)) ++wrong;
    s.ask_promotions(0);

    s.tile_meshes.forget(mesh);
    s.evaluate({}, k_margin);
    if (s.textures[0].wanted_top != k_floor || s.textures[0].now_top != k_floor) ++wrong;
    if (s.count_late(false)) ++wrong;
    for (u32 m = 0; m < k_slots; ++m)
      if (s.tile_meshes.holds(m) || s.mesh_q[m] != k_texture_never) ++wrong;
  }
  const u64 allocated = mem::allocations_on_thread() - before;
  CHECK(wrong == 0);
  CHECK(allocated == 0);
  CHECK(s.arrived == k_rounds);
  CHECK(s.use.late == k_rounds);  // once an arrival
  CHECK(s.queue.size() == 1);     // and one read asked, however often it came
  CHECK(s.reads.in_flight == 1);
}

// **What an arrival costs the frame's thread** (texture.md, "Stage 1: the bound, built", item 5):
// no file read, no allocation, and no buffer, since nothing it runs is given a device. The levels
// come from the reader and land as any promotion does.
TEST_CASE("texture arrivals: an arrival asks the reader and never reads on the frame's thread") {
  constexpr u32 k_floor = 3;
  TextureBoundState s;
  hold_textures(s, 2, k_floor);
  make_room(s, 2);
  s.evaluate({}, k_margin);
  const gfx::InstanceDesc first = of_mesh(0, standing(Vec3i{0, 0, 0}, 20.0f, 1.0f));
  const gfx::InstanceDesc second = of_mesh(1, standing(Vec3i{0, 0, 0}, 20.0f, 1.0f));

  const u64 before = mem::allocations_on_thread();
  // Asked about first: not ready, the reader asked for level 0, and nothing late while it waits.
  s.tile_meshes.begin(0, 0, 1, k_round);
  s.tile_meshes.add(0, 0, std::log2(0.5));
  const bool ready_at_once = s.ready_for(first, k_margin);
  const bool asked = s.ask_promotions(0);
  const bool late_waiting = s.count_late(false);
  const u32 queued = s.queue.size();
  const u32 asked_texture = queued == 1 ? s.queue[0].texture : ~0u;
  const u32 asked_level = queued == 1 ? s.queue[0].first : ~0u;
  // The reader's read lands, as an admission leaves the texture.
  s.queue.clear();
  s.reads.settle(1);
  s.textures[0].resident_top = 0;
  s.textures[0].asked_top = ~0u;
  const bool ready_then = s.ready_for(first, k_margin);
  s.place(first, k_margin);
  const u32 coarse_when_asked = s.arrived;
  const bool asked_again = s.ask_promotions(0);

  // Nobody asked: it is drawn from the floor, counted, and the reader is asked for the rest.
  s.tile_meshes.begin(1, 1, 1, k_round);
  s.tile_meshes.add(1, 1, std::log2(0.5));
  s.place(second, k_margin);
  const u32 coarse = s.arrived;
  const bool late = s.count_late(false);
  const bool asked_unasked = s.ask_promotions(0);
  const u32 unasked_texture = s.queue.size() == 1 ? s.queue[0].texture : ~0u;
  const u32 unasked_level = s.queue.size() == 1 ? s.queue[0].first : ~0u;
  const u64 allocated = mem::allocations_on_thread() - before;

  CHECK_FALSE(ready_at_once);
  CHECK(asked);
  CHECK_FALSE(late_waiting);
  CHECK(asked_texture == 0);
  CHECK(asked_level == 0);
  CHECK(ready_then);
  CHECK(coarse_when_asked == 0);
  CHECK_FALSE(asked_again);
  CHECK(coarse == 1);
  CHECK(late);
  CHECK(s.use.late == 1);
  CHECK(asked_unasked);
  CHECK(unasked_texture == 1);
  CHECK(unasked_level == 0);
  CHECK(s.textures[1].resident_top == k_floor);  // the frame brought nothing in
  CHECK_FALSE(s.textures[1].unread);             // and tried to read nothing
  CHECK(allocated == 0);
}

// An admitted mesh's records are kept by their place in the room, and swapped and staged with the
// load's: a list or a ring sized for them under a ceiling alone is written past with the bound on.
TEST_CASE("texture arrivals: the bound counts the room's records whether or not a ceiling does") {
  for (const bool bound : {false, true}) {
    for (const u64 ceiling : {u64{0}, u64{1}}) {
      TextureBoundState s;
      s.bound = bound;
      s.ceiling = ceiling;
      s.take_room(4, 64, u64{1} << 20);
      CHECK(s.room_records == 64);
      CHECK(s.copy_of_entry.size() == s.room_records);
      CHECK(s.arrivals != 0);
      s.take_room(0, 64, u64{1} << 20);  // no mesh room
      CHECK(s.room_records == 0);
      CHECK(s.copy_of_entry.empty());
      CHECK(s.arrivals == 0);
    }
  }
}

// **What a mesh's materials say of an image's density** (W446; texture.md, "Stage 1: the bound,
// built", item 1): one rule for a mesh of the load and for a tile's. A projected material does not
// sample by the UVs the density was measured on, so its textures are whole wherever they are seen.
// The case after it holds that the load's plan asks this function.
TEST_CASE("texture arrivals: a projected material's texture is whole on a load mesh as a tile's") {
  constexpr u32 k_projected = geometry::k_material_sampling_projected;
  SourceMesh mesh;
  mesh.data.images.resize(2);
  mesh.data.materials.resize(1);
  mesh.data.materials[0].base_color_image = 0;
  mesh.material_sampling_flags.push_back(k_projected);
  mesh.texture_least_density.push_back(0.25);
  mesh.texture_least_density.push_back(0.5);
  mesh.texture_sphere = Vec4{0.0f, 0.0f, 0.0f, 1.0f};
  CHECK(texture_source_density(mesh, 0) == -k_texture_never);
  CHECK(texture_source_density(mesh, 1) == -1.0);  // an image the material does not name
  mesh.material_sampling_flags[0] = 0;             // its twin, the flag alone cleared
  CHECK(texture_source_density(mesh, 0) == -2.0);
  mesh.material_sampling_flags[0] = geometry::k_material_sampling_stochastic;  // still its UVs
  CHECK(texture_source_density(mesh, 0) == -2.0);
  mesh.material_sampling_flags.clear();  // no flags: every material plain
  CHECK(texture_source_density(mesh, 0) == -2.0);

  // Every slot counts.
  mesh.material_sampling_flags.push_back(k_projected);
  i32 assets::Material::* const slots[geometry::k_material_slots] = {
      &assets::Material::base_color_image, &assets::Material::metallic_roughness_image,
      &assets::Material::normal_image, &assets::Material::occlusion_image,
      &assets::Material::emissive_image};
  for (u32 slot = 0; slot < geometry::k_material_slots; ++slot) {
    CAPTURE(slot);
    mesh.data.materials[0] = assets::Material{};
    mesh.data.materials[0].*slots[slot] = 0;
    mesh.material_sampling_flags[0] = k_projected;
    CHECK(texture_source_density(mesh, 0) == -k_texture_never);
    mesh.material_sampling_flags[0] = 0;
    CHECK(texture_source_density(mesh, 0) == -2.0);
  }

  // Two materials share the image and one of them is projected: whole for both.
  mesh.data.materials.resize(2);
  mesh.data.materials[1].normal_image = 0;
  mesh.material_sampling_flags.push_back(k_projected);
  CHECK(texture_source_density(mesh, 0) == -k_texture_never);
  mesh.material_sampling_flags[1] = 0;
  CHECK(texture_source_density(mesh, 0) == -2.0);

  // The rule's other two: an alpha-tested material's base colour, and that slot alone; and a mesh
  // that came unmeasured, or an image past the measured ones.
  mesh.data.materials[1].alpha_mode = assets::k_alpha_mask;
  CHECK(texture_source_density(mesh, 0) == -2.0);  // its normal map
  mesh.data.materials[1].base_color_image = 0;
  CHECK(texture_source_density(mesh, 0) == -k_texture_never);
  mesh.data.materials[1] = assets::Material{};
  CHECK(texture_source_density(mesh, 2) == -k_texture_never);
  mesh.texture_least_density.clear();
  CHECK(texture_source_density(mesh, 0) == -k_texture_never);
}

// **The load's plan asks that rule of each of its meshes** (W446). Two meshes share a texture, and
// the second's material is projected: one texture held, at the first's density through the first
// and whole through the second. A plan that read the measured density itself would bound both.
TEST_CASE("texture arrivals: the load's plan holds a shared texture whole for its projected mesh") {
  constexpr u64 k_shared = 0x446;
  SceneData data;
  data.sources.resize(2);
  data.mesh_info.resize(2);
  for (u32 m = 0; m < 2; ++m) {
    SourceMesh& mesh = data.sources[m];
    mesh.data.images.resize(1);
    mesh.data.materials.resize(1);
    mesh.data.materials[0].base_color_image = 0;
    mesh.textures.resize(1);
    mesh.textures[0].key = k_shared;
    mesh.texture_least_density.push_back(m == 0 ? 0.25 : 0.5);
    mesh.texture_sphere = Vec4{0.0f, 0.0f, 0.0f, 1.0f + static_cast<f32>(m)};
    mesh.texture_ddc = "ddc";
  }
  data.sources[1].material_sampling_flags.push_back(geometry::k_material_sampling_projected);
  gfx::InstanceDesc instances[2] = {standing(Vec3i{0, 0, 0}, 1.0f, 1.0f),
                                    standing(Vec3i{0, 0, 0}, 9.0f, 1.0f)};
  for (u32 m = 0; m < 2; ++m) {
    instances[m].mesh = m;
    instances[m].deform = gfx::k_invalid_deform;
  }
  {
    TextureBoundState s;
    texture_plan_meshes(data, instances, s);
    REQUIRE(s.textures.size() == 1);
    CHECK(s.textures[0].key == k_shared);
    REQUIRE(s.by_key.find_value(k_shared) != nullptr);
    CHECK(*s.by_key.find_value(k_shared) == 0);
    REQUIRE(s.mesh_users.size() == 2);
    REQUIRE(s.mesh_users[0].size() == 1);
    REQUIRE(s.mesh_users[1].size() == 1);
    CHECK(s.mesh_users[0][0].texture == 0);
    CHECK(s.mesh_users[1][0].texture == 0);
    CHECK(s.mesh_users[0][0].log2_texels_per_m == -2.0);
    CHECK(s.mesh_users[1][0].log2_texels_per_m == -k_texture_never);
    REQUIRE(s.mesh_sphere.size() == 2);
    CHECK(s.mesh_sphere[1].w == 2.0f);
  }
  {
    // Its twin, the flag alone cleared.
    data.sources[1].material_sampling_flags[0] = 0;
    TextureBoundState s;
    texture_plan_meshes(data, instances, s);
    REQUIRE(s.mesh_users.size() == 2);
    REQUIRE(s.mesh_users[1].size() == 1);
    CHECK(s.mesh_users[1][0].log2_texels_per_m == -1.0);
  }
  {
    // A mesh an instance deforms refuses the key for both.
    instances[1].deform = 0;
    TextureBoundState s;
    texture_plan_meshes(data, instances, s);
    CHECK(s.textures.empty());
    CHECK(s.by_key.find_value(k_shared) == nullptr);
  }
}

// `renderer.textures.read_wait` (roadmap T475; texture.md, "Stage 3", item 9), driven as the reader
// and a frame drive it, with no file. The read the reader has popped is in no list, so a wait that
// looks at the queue alone goes on without it; and a reader stopped at its bound is lifted by the
// frame's own admissions, so a frame that waited for it would wait for itself.
TEST_CASE("texture reads: a frame that waits has every read asked, but for a stopped reader's") {
  TextureBoundState s;
  s.in_hand_bound = 100;
  const auto ask = [&s](u32 texture) {
    TextureBoundState::Read read;
    read.texture = texture;
    s.queue.push_back(std::move(read));
  };
  CHECK(s.reads_landed());  // nothing asked
  ask(0);
  CHECK(s.may_read());
  CHECK_FALSE(s.reads_landed());
  TextureBoundState::Read read = s.begin_read();
  REQUIRE(s.queue.empty());
  CHECK_FALSE(s.reads_landed());  // popped, and in no list
  read.data.data.resize(100);
  s.finish_read(std::move(read));
  CHECK(s.done.size() == 1);
  CHECK(s.in_hand == 100);
  CHECK(s.reads_landed());

  ask(1);
  CHECK_FALSE(s.may_read());  // stopped at its bound
  REQUIRE(s.reads_landed());
  s.read_wait = true;
  s.take_done();  // so this returns, with the read asked still in the queue
  CHECK(s.done.empty());
  CHECK(s.taken.size() == 1);
  CHECK(s.queue.size() == 1);
  s.in_hand = 0;  // admitted
  CHECK(s.may_read());
  CHECK_FALSE(s.reads_landed());

  // Off, a frame takes what is done and goes on; on, it has the read that was under way.
  for (const bool wait : {false, true}) {
    s.read_wait = wait;
    s.taken.clear();
    s.in_hand = 0;
    if (s.queue.empty()) ask(2);
    TextureBoundState::Read slow = s.begin_read();
    if (!wait) {
      s.take_done();
      CHECK(s.taken.empty());
      s.finish_read(std::move(slow));
      s.take_done();
      CHECK(s.taken.size() == 1);
      continue;
    }
    std::thread disk([&s, &slow] {
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
      const std::lock_guard<std::mutex> lock(s.mutex);
      s.finish_read(std::move(slow));
    });
    s.take_done();
    const u32 taken = s.taken.size();
    disk.join();
    CHECK(taken == 1);
    CHECK(s.done.empty());
  }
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

// The premise of mesh_texture_tests.cpp's walk from 40 km, held with no device: each of its four
// rocks (tiles 0 to 3 on its 24 x 24 grid, in its look) is dense enough to leave level 0 out there.
TEST_CASE("texture arrivals: the device case's four rocks are dense enough to be bounded") {
  test::register_tile_rocks();
  test::TempDir tmp{"engine_renderer_texture_arrival_rocks"};
  PlacementMeshOptions options;
  options.ddc = tmp.file("ddc");
  options.cache = true;
  options.textures = true;
  tunables::Tunable* const bound = tunables::find("renderer.textures.bound");
  REQUIRE(bound != nullptr);
  const u32 look = test::k_tile_rock_textured | test::k_tile_rock_one_level;
  for (u32 tile = 0; tile < 4; ++tile) {
    const i32 x = static_cast<i32>(tile % 2);
    const i32 z = static_cast<i32>(tile / 2);
    scene_gen::PlacementMesh mesh;
    mesh.path = test::tile_rock_path(x, z);
    mesh.name = "rock";
    mesh.recipe =
        test::tile_rock_recipe(x, z, 24, look | ((tile % 2) << test::k_tile_rock_set_shift));
    std::string error;
    REQUIRE_MESSAGE(bound->set_from_text("true", &error), error);
    PlacementMeshData built;
    const bool ok = load_placement_mesh(mesh, options, built, error);
    bound->reset();
    REQUIRE_MESSAGE(ok, error);
    REQUIRE_MESSAGE(built.textures.size() == 2, built.textures_why);
    REQUIRE(built.source.texture_least_density.size() == built.source.data.images.size());
    for (const PlacementTexture& texture : built.textures) {
      const f64 density = built.source.texture_least_density[texture.image];
      MESSAGE("rock " << x << " " << z << " image " << texture.image << ": " << density
                      << " repeats a metre at the least");
      CHECK(density > 1.0 / 587.0);
    }
  }
}

// ---- the density under `renderer.textures.hit_floor` (W445; texture.md, "Stage 1: the bound,
// built", item 6) ---------------------------------------------------------------------------------

// The density counts on a sampler of at most sixteen taps. One of more would read finer than it
// says.
TEST_CASE("texture hit floor: the material sampler takes no more taps than the density counts on") {
  using geometry::TextureFilter;
  for (const TextureFilter min : {TextureFilter::linear, TextureFilter::nearest}) {
    for (const TextureFilter mip : {TextureFilter::linear, TextureFilter::nearest}) {
      for (const bool mipmapped : {false, true}) {
        geometry::TextureSampler sampler;
        sampler.min = min;
        sampler.mip = mip;
        const gfx::SamplerDesc desc =
            engine::renderer::detail::material_sampler_desc(sampler, mipmapped);
        CHECK(static_cast<f64>(desc.max_anisotropy) <= texture::k_sampler_max_anisotropy);
      }
    }
  }
}

namespace {

struct V3 {
  f64 x = 0.0;
  f64 y = 0.0;
  f64 z = 0.0;
};
V3 operator+(V3 a, V3 b) { return V3{a.x + b.x, a.y + b.y, a.z + b.z}; }
V3 operator-(V3 a, V3 b) { return V3{a.x - b.x, a.y - b.y, a.z - b.z}; }
V3 operator*(V3 a, f64 s) { return V3{a.x * s, a.y * s, a.z * s}; }
f64 dot3(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
V3 cross3(V3 a, V3 b) {
  return V3{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
f64 length3(V3 a) { return std::sqrt(dot3(a, a)); }

struct V2 {
  f64 u = 0.0;
  f64 v = 0.0;
};
V2 operator+(V2 a, V2 b) { return V2{a.u + b.u, a.v + b.v}; }
V2 operator*(V2 a, f64 s) { return V2{a.u * s, a.v * s}; }

// A seeded sequence of its own, so a failure comes again; `over` calls the C library's pow, whose
// last bits another toolchain may write otherwise.
struct Dice {
  u64 state = 0;
  f64 unit() {
    state += 0x9e3779b97f4a7c15ull;
    u64 z = state;
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    z ^= z >> 31;
    return static_cast<f64>(z >> 11) / 9007199254740992.0;
  }
  f64 between(f64 lo, f64 hi) { return lo + (hi - lo) * unit(); }
  // Even over the ratio of its ends.
  f64 over(f64 lo, f64 hi) { return lo * std::pow(hi / lo, unit()); }
};

// **The finest level a sample reads**, from its two UV derivatives, as an implementation may answer
// at its finest: each length from its larger component, and the sample count rounded up, to sixteen
// at most. It is the feedback's formula (texture_feedback.slang) with both of the specification's
// freedoms taken. A sample whose derivatives are nothing reads level 0.
u32 level_asked(V2 dx, V2 dy, u32 width, u32 height) {
  const auto rho = [&](V2 d) {
    return std::max(std::fabs(d.u) * static_cast<f64>(width),
                    std::fabs(d.v) * static_cast<f64>(height));
  };
  const f64 longer = std::max(rho(dx), rho(dy));
  const f64 shorter = std::min(rho(dx), rho(dy));
  if (!(longer > 0.0)) return 0;
  const f64 taps = shorter * 16.0 > longer ? std::ceil(longer / shorter) : 16.0;
  const f64 lambda = std::log2(longer / taps);
  return lambda <= 0.0 ? 0u : static_cast<u32>(std::floor(lambda));
}

// `hit_density_floor` (hit_shade.slang) in f64: the least length in UV of a hit's derivatives, a
// unit of footprint, for a triangle's edges `a` and `b` and its UV edges as sampled. `share` is
// that file's `k_hit_density_share`. The edges are in whole steps of the grid, so a triangle it
// closes has no area here. In the shader the area is a rounding there, over 0 or not, and no
// rounding takes the floor under the edges' stretch: this is the finest it can ask for.
f64 floor_per_unit(V3 a, V3 b, V2 h1, V2 h2, f64 share) {
  const auto stretch2 = [](V3 edge, V2 h) {
    const f64 length2 = dot3(edge, edge);
    return length2 > 0.0 ? (h.u * h.u + h.v * h.v) / length2 : 0.0;
  };
  const V3 normal = cross3(a, b);
  const f64 area2 = dot3(normal, normal);
  const V3 u = b * h1.u - a * h2.u;
  const V3 v = b * h1.v - a * h2.v;
  f64 mean2 = area2 > 0.0 ? (dot3(u, u) + dot3(v, v)) / area2 : 0.0;
  mean2 = std::max(mean2, stretch2(a, h1));
  mean2 = std::max(mean2, stretch2(b, h2));
  mean2 = std::max(mean2, stretch2(b - a, V2{h2.u - h1.u, h2.v - h1.v}));
  return std::sqrt(mean2 * share);
}

// The share the density takes: a sixteenth, squared, of the mean of two squares.
constexpr f64 k_density_share =
    1.0 / (2.0 * texture::k_sampler_max_anisotropy * texture::k_sampler_max_anisotropy);

// The grid closes the last two: `pair` has two corners on one place of it, `row` three on a line.
enum class Kind : u32 { healthy, sliver, line, point, pair, row };
constexpr u32 k_kinds = 6;

}  // namespace

// **No sample asks for a finer level than the bound keeps**, by the anisotropic density. A triangle
// a trial, on the 16-bit grid of a mesh sixteen metres across (a step of a quarter of a
// millimetre), placed by a random turn and three scales, seen through a random pixel of a 320 x 200
// view. The pixel's derivatives are exact, those of the plane through the grid's corners. The hit
// is hit_shade.slang's width in f64, with `hit_density_floor`, along a path at least as long as the
// eye is far. A third of the trials are triangles the grid closes, which a ray alone meets: their
// hit is given no width of its own, so what it asks for is the floor's alone, the finest a rounding
// can leave it. Where the floor decides it is held to the density itself, both ways. Not held here:
// the shader's own f32 arithmetic (the device's reflected quad is), a texture transform of two
// unequal scales at a hit, where the width without the floor already disagrees with the density
// (texture.md, item 6), and a pixel of a closed triangle under traced primaries (the same item's
// limits).
TEST_CASE("texture hit floor: no pixel and no hit asks for a finer level than the density keeps") {
  constexpr u32 k_trials = 30'000;
  constexpr f64 k_focal = 192.1;  // 200 rows over 55 degrees
  constexpr f64 k_half_w = 160.0;
  constexpr f64 k_half_h = 100.0;
  const f64 corner2 = (k_half_w * k_half_w + k_half_h * k_half_h) / (k_focal * k_focal);
  TextureView view;
  view.eye = WorldPos{0.0, 0.0, 0.0};
  view.log2_c2_over_f = std::log2(1.0 / ((1.0 + corner2) * k_focal));
  view.near_m = 0.01;

  geometry::ClusterFileMaterial material;
  material.base_color_image = 0;
  Dice dice{0x445};
  u32 finer_seen = 0;
  u32 finer_met = 0;
  u32 apart = 0;  // the density is not the floor where the floor decides, or is under it anywhere
  u32 trials[k_kinds] = {};
  u32 closed[k_kinds] = {};           // the grid left it no area: a ray alone meets it
  u32 coarse[k_kinds] = {};           // kept past level 0
  u32 unbounded[k_kinds] = {};        // a density of 0
  u32 minor_unbounded[k_kinds] = {};  // and by the rule the bound has without the switch
  u32 finer_without_floor[k_kinds] = {};
  for (u32 trial = 0; trial < k_trials; ++trial) {
    const Kind kind = static_cast<Kind>(trial % k_kinds);
    const u32 slot = static_cast<u32>(kind);
    // The mesh: a wide triangle that gives the grid its step, its UVs too dense to decide; and the
    // triangle of the trial.
    const f64 size = dice.over(0.05, 4.0);
    const V3 origin{dice.between(4.0, 12.0), dice.between(4.0, 12.0), dice.between(4.0, 12.0)};
    const auto away = [&] {
      return V3{dice.between(-1.0, 1.0), dice.between(-1.0, 1.0), dice.between(-1.0, 1.0)} * size;
    };
    const V3 first = away();
    V3 second = away();
    if (kind == Kind::sliver) {
      const f64 along_first = dice.between(0.2, 0.8);  // drawn in this order on every compiler
      const f64 aside_m = dice.over(1e-4, 1e-2);
      second = first * along_first + second * (aside_m / size);
    }
    V3 corners[3] = {origin, origin + first, origin + second};
    const bool to_close = kind == Kind::pair || kind == Kind::row;
    if (to_close) {
      // Whole steps of the grid along one line, and each corner under a third of a step off its
      // place, so that the float triangle has an area and the grid's has none.
      const auto whole = [&](f64 lo, f64 hi) { return std::floor(dice.between(lo, hi + 1.0)); };
      const V3 from{whole(2e4, 4e4), whole(2e4, 4e4), whole(2e4, 4e4)};
      const V3 stride{whole(1.0, 40.0), whole(-40.0, 40.0), whole(-40.0, 40.0)};
      const f64 nearer = whole(1.0, 20.0);
      const f64 last = nearer + whole(1.0, 20.0);
      // A pair is the first two corners or the last two.
      const f64 middle = kind == Kind::row ? nearer : dice.unit() < 0.5 ? 0.0 : last;
      const f64 places[3] = {0.0, middle, last};
      for (u32 k = 0; k < 3; ++k) {
        const V3 off{dice.between(-0.3, 0.3), dice.between(-0.3, 0.3), dice.between(-0.3, 0.3)};
        corners[k] = (from + stride * places[k] + off) * (16.0 / 65'535.0);
      }
    }
    const auto eighths = [&](u32 most) {
      return std::floor(dice.between(0.0, static_cast<f64>(most) + 1.0)) / 8.0;
    };
    V2 uvs[3];
    const V2 along{eighths(7), eighths(7) + 0.125};
    // Half of the closed triangles have their UVs on a line too, as a built mesh's often do.
    const bool on_a_line = kind == Kind::line || (to_close && dice.unit() < 0.5);
    for (u32 k = 0; k < 3; ++k) {
      if (on_a_line) {
        uvs[k] = along * (static_cast<f64>(k) + std::floor(dice.between(0.0, 2.0)) * 2.0);
      } else if (kind == Kind::point) {
        uvs[k] = along;
      } else {
        uvs[k] = V2{eighths(63), eighths(63)};
      }
    }
    geometry::ClusterLodMesh lod;
    const Vec3 wide[3] = {Vec3{0.0f, 0.0f, 0.0f}, Vec3{16.0f, 0.0f, 0.0f},
                          Vec3{0.0f, 16.0f, 16.0f}};
    const Vec2 wide_uv[3] = {Vec2{0.0f, 0.0f}, Vec2{32768.0f, 0.0f}, Vec2{0.0f, 32768.0f}};
    for (u32 v = 0; v < 6; ++v) {
      const V3 c = corners[v % 3];
      lod.mesh.vertices.push_back(
          v < 3 ? wide[v]
                : Vec3{static_cast<f32>(c.x), static_cast<f32>(c.y), static_cast<f32>(c.z)});
      geometry::VertexAttributes attributes;
      attributes.uv_half2 = geometry::encode_half2(
          v < 3 ? wide_uv[v]
                : Vec2{static_cast<f32>(uvs[v - 3].u), static_cast<f32>(uvs[v - 3].v)});
      lod.mesh.attributes.push_back(attributes);
    }
    for (u32 t = 0; t < 2; ++t) {
      geometry::ClusterDesc cluster;
      cluster.vertex_offset = t * 3;
      cluster.triangle_offset = t;
      cluster.vertex_count = 3;
      cluster.triangle_count = 1;
      lod.mesh.clusters.push_back(cluster);
      lod.mesh.triangles.push_back(geometry::ClusterMesh::pack(0, 1, 2));
      lod.lod.push_back(geometry::ClusterLodDesc{});
    }
    geometry::quantize_positions(lod.mesh);

    // A texture transform of one scale both ways and a turn, and a map of two unequal sides. The
    // scale is a whole number of sixteenths, so that UVs on a line stay on it to the bit.
    geometry::TextureSlotSampling slots[geometry::k_material_slots];
    const f32 uv_scale = static_cast<f32>(std::floor(dice.over(4.0, 64.0)) / 16.0);
    const f32 uv_turn = static_cast<f32>(dice.between(0.0, 6.28));
    slots[geometry::k_slot_base_color].transform.scale = Vec2{uv_scale, uv_scale};
    slots[geometry::k_slot_base_color].transform.rotation = uv_turn;
    const geometry::ClusterFileMaterialSampling sampling =
        geometry::encode_material_sampling(slots, 1.0f);
    const u32 width = 256u << static_cast<u32>(dice.between(0.0, 4.0));
    const u32 height = 256u << static_cast<u32>(dice.between(0.0, 4.0));

    Vector<f64> least;
    texture::least_cluster_density(lod, {}, {&material, 1}, {&sampling, 1}, 1, least);
    REQUIRE(least.size() == 1);
    minor_unbounded[slot] += least[0] > 0.0 ? 0u : 1u;
    texture::least_cluster_density(lod, {}, {&material, 1}, {&sampling, 1}, 1, least,
                                   texture::LeastDensity::anisotropic);
    const f64 density = least[0];

    // Placed so that a point of the triangle is under the pixel, `reach` metres off.
    const f64 q[4] = {dice.between(-1.0, 1.0), dice.between(-1.0, 1.0), dice.between(-1.0, 1.0),
                      dice.between(-1.0, 1.0)};
    const f64 norm = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    REQUIRE(norm > 0.0);
    const f64 x = q[0] / norm, y = q[1] / norm, z = q[2] / norm, w = q[3] / norm;
    const f64 scale[3] = {dice.over(0.25, 4.0), dice.over(0.25, 4.0), dice.over(0.25, 4.0)};
    gfx::InstanceDesc instance;
    instance.rows[0] = Vec4{static_cast<f32>((1.0 - 2.0 * (y * y + z * z)) * scale[0]),
                            static_cast<f32>(2.0 * (x * y - z * w) * scale[1]),
                            static_cast<f32>(2.0 * (x * z + y * w) * scale[2]), 0.0f};
    instance.rows[1] = Vec4{static_cast<f32>(2.0 * (x * y + z * w) * scale[0]),
                            static_cast<f32>((1.0 - 2.0 * (x * x + z * z)) * scale[1]),
                            static_cast<f32>(2.0 * (y * z - x * w) * scale[2]), 0.0f};
    instance.rows[2] = Vec4{static_cast<f32>(2.0 * (x * z - y * w) * scale[0]),
                            static_cast<f32>(2.0 * (y * z + x * w) * scale[1]),
                            static_cast<f32>((1.0 - 2.0 * (x * x + y * y)) * scale[2]), 0.0f};
    const auto turned = [&](V3 p) {
      const auto row = [&](const Vec4& r) {
        return static_cast<f64>(r.x) * p.x + static_cast<f64>(r.y) * p.y +
               static_cast<f64>(r.z) * p.z;
      };
      return V3{row(instance.rows[0]), row(instance.rows[1]), row(instance.rows[2])};
    };
    const auto on_grid = [&](u32 vertex) {
      const auto axis = [&](u32 k, f32 from) {
        return static_cast<f64>(from) + static_cast<f64>(lod.mesh.quantized[vertex * 3 + k]) *
                                            static_cast<f64>(lod.mesh.quant_scale);
      };
      return V3{axis(0, lod.mesh.quant_origin.x), axis(1, lod.mesh.quant_origin.y),
                axis(2, lod.mesh.quant_origin.z)};
    };
    const f64 s = dice.unit();
    const f64 t = dice.unit() * (1.0 - s);
    const V3 seen_local =
        on_grid(3) + (on_grid(4) - on_grid(3)) * s + (on_grid(5) - on_grid(3)) * t;
    const V3 ray{dice.between(-0.99, 0.99) * k_half_w / k_focal,
                 dice.between(-0.99, 0.99) * k_half_h / k_focal, 1.0};
    const f64 reach_m = dice.over(100.0, 100'000.0);
    const V3 origin_m = ray * (reach_m / length3(ray)) - turned(seen_local);
    const auto cell_of = [](f64 m) { return static_cast<i32>(std::floor(m / k_world_cell_m)); };
    instance.cell = Vec3i{cell_of(origin_m.x), cell_of(origin_m.y), cell_of(origin_m.z)};
    instance.rows[0].w = static_cast<f32>(origin_m.x - instance.cell.x * k_world_cell_m);
    instance.rows[1].w = static_cast<f32>(origin_m.y - instance.cell.y * k_world_cell_m);
    instance.rows[2].w = static_cast<f32>(origin_m.z - instance.cell.z * k_world_cell_m);
    const auto world = [&](V3 p) {
      return turned(p) +
             V3{instance.cell.x * k_world_cell_m + static_cast<f64>(instance.rows[0].w),
                instance.cell.y * k_world_cell_m + static_cast<f64>(instance.rows[1].w),
                instance.cell.z * k_world_cell_m + static_cast<f64>(instance.rows[2].w)};
    };

    // The edges in whole steps of the grid, then in metres in the world.
    const auto steps = [&](u32 vertex) {
      const u16* to = &lod.mesh.quantized[vertex * 3];
      const u16* from = &lod.mesh.quantized[9];
      return V3{static_cast<f64>(to[0]) - static_cast<f64>(from[0]),
                static_cast<f64>(to[1]) - static_cast<f64>(from[1]),
                static_cast<f64>(to[2]) - static_cast<f64>(from[2])};
    };
    const bool shut = !(length3(cross3(steps(4), steps(5))) > 0.0);
    closed[slot] += shut ? 1u : 0u;
    const V3 a = turned(steps(4) * static_cast<f64>(lod.mesh.quant_scale));
    const V3 b = turned(steps(5) * static_cast<f64>(lod.mesh.quant_scale));
    const V3 normal = cross3(a, b);
    const f64 area_m = length3(normal);  // twice the triangle's
    ++trials[slot];
    unbounded[slot] += density > 0.0 ? 0u : 1u;

    // The level the bound keeps: the engine's own functions.
    const Vec4 sphere{8.0f, 8.0f, 8.0f, 13.9f};  // round the sixteen metre cube
    const TextureReach reach = texture_instance_reach(instance, sphere, view.eye);
    REQUIRE(reach.drawn);
    const f64 log2_density = density > 0.0 ? std::log2(density) : -k_texture_never;
    const u32 kept = texture_level(log2_density, texture_log2_side(width, height),
                                   texture_footprint(reach, view, 0.0), k_margin);
    coarse[slot] += kept > 0 ? 1u : 0u;

    // The UVs as the sampler gets them: turned and scaled.
    const f64 co = std::cos(static_cast<f64>(uv_turn)) * static_cast<f64>(uv_scale);
    const f64 si = std::sin(static_cast<f64>(uv_turn)) * static_cast<f64>(uv_scale);
    const auto sampled = [&](V2 d) { return V2{d.u * co + d.v * si, d.v * co - d.u * si}; };
    const V2 e1{uvs[1].u - uvs[0].u, uvs[1].v - uvs[0].v};
    const V2 e2{uvs[2].u - uvs[0].u, uvs[2].v - uvs[0].v};
    const V2 h1 = sampled(e1);
    const V2 h2 = sampled(e2);

    // The pixel: the plane's point under it moves by the ray's own change and along the ray.
    const V3 at = world(seen_local);
    const V3 through = at * (1.0 / at.z);
    const f64 facing = dot3(normal, through);
    if (!shut && facing != 0.0) {
      const auto moved = [&](V3 step) {
        const V3 dp = (step - through * (dot3(normal, step) / facing)) * at.z;
        const f64 alpha = dot3(cross3(dp, b), normal) / (area_m * area_m);
        const f64 beta = dot3(cross3(a, dp), normal) / (area_m * area_m);
        return h1 * alpha + h2 * beta;
      };
      const u32 asked = level_asked(moved(V3{1.0 / k_focal, 0.0, 0.0}),
                                    moved(V3{0.0, 1.0 / k_focal, 0.0}), width, height);
      finer_seen += asked < kept ? 1u : 0u;
    }

    // The hit: shade_hit's width, then the floor, on the mesh's own edges over the instance's
    // largest axis scale.
    const f64 path = length3(at) * dice.between(1.0, 3.0);
    const f64 footprint_m = path / k_focal;
    const f64 area_uv = std::fabs(e1.u * e2.v - e1.v * e2.u);
    const f64 spread = shut ? 0.0 : footprint_m * std::sqrt(area_uv / area_m);
    V2 dx = sampled(V2{spread, 0.0});
    V2 dy = sampled(V2{0.0, spread});
    finer_without_floor[slot] += level_asked(dx, dy, width, height) < kept ? 1u : 0u;
    if (h1.u != 0.0 || h1.v != 0.0 || h2.u != 0.0 || h2.v != 0.0) {
      const f64 per_m = floor_per_unit(steps(4), steps(5), h1, h2, k_density_share) /
                        static_cast<f64>(lod.mesh.quant_scale);
      // The mesh's other triangle, 32,768 repeats over 16 m and over 16 times the root of 2: what
      // the mesh has where the trial's is denser still.
      const f64 wide_per_m = 32'768.0 / std::sqrt(2.0) * static_cast<f64>(uv_scale) /
                             (65'535.0 * static_cast<f64>(lod.mesh.quant_scale));
      const bool decides = kind == Kind::line || shut;  // the lesser singular value is 0
      apart += density < std::min(per_m, wide_per_m) * (1.0 - 1e-9) ||
                       (decides && density > per_m * (1.0 + 1e-9))
                   ? 1u
                   : 0u;
      const f64 floor_uv = footprint_m * per_m / std::exp2(reach.log2_scale);
      const V2 one_u = sampled(V2{1.0, 0.0}) * (1.0 / static_cast<f64>(uv_scale));
      const V2 one_v = sampled(V2{0.0, 1.0}) * (1.0 / static_cast<f64>(uv_scale));
      if (std::hypot(dx.u, dx.v) < floor_uv) dx = one_u * floor_uv;
      if (std::hypot(dy.u, dy.v) < floor_uv) dy = one_v * floor_uv;
    }
    finer_met += level_asked(dx, dy, width, height) < kept ? 1u : 0u;
  }
  const u32 healthy = static_cast<u32>(Kind::healthy);
  const u32 sliver = static_cast<u32>(Kind::sliver);
  const u32 line = static_cast<u32>(Kind::line);
  const u32 point = static_cast<u32>(Kind::point);
  const u32 pair = static_cast<u32>(Kind::pair);
  const u32 row = static_cast<u32>(Kind::row);
  const std::string names[k_kinds] = {
      "healthy", "slivers", "UVs on a line", "UVs on a point", "a pair on one place", "a row"};
  for (u32 k = 0; k < k_kinds; ++k) {
    MESSAGE(names[k] << ": " << trials[k] << " trials, " << closed[k] << " closed by the grid, "
                     << coarse[k] << " kept past level 0, " << finer_without_floor[k]
                     << " asked finer by a hit without the floor");
  }
  // What the case is about came up: triangles of five kinds the bound holds past level 0, the last
  // two closed by the grid every time; UVs on a line that the rule without the switch holds whole;
  // and hits on them, and on the closed ones, that with no floor ask for a level the bound does not
  // keep.
  REQUIRE(coarse[healthy] > 0);
  REQUIRE(coarse[sliver] > 0);
  REQUIRE(coarse[line] > 0);
  REQUIRE(minor_unbounded[line] == trials[line]);
  REQUIRE(trials[point] > 0);
  REQUIRE(finer_without_floor[line] > 0);
  for (const u32 k : {pair, row}) {
    CAPTURE(names[k]);
    REQUIRE(closed[k] == trials[k]);
    REQUIRE(coarse[k] > 0);
    REQUIRE(finer_without_floor[k] > 0);
  }
  // And the rule.
  CHECK(finer_seen == 0);
  CHECK(finer_met == 0);
  CHECK(apart == 0);
  CHECK(unbounded[line] == 0);
  CHECK(unbounded[pair] == 0);
  CHECK(unbounded[row] == 0);
  CHECK(unbounded[point] == trials[point]);
  CHECK(coarse[point] == 0);
}

namespace {

// The shader sources, or empty where a packaged run has none.
std::string shader_dir() {
  std::string dir = test::data_path(ENGINE_SOURCE_DIR "/domain/gfx/shaders", "domain/gfx/shaders");
  if (!test::path_exists(dir + "/hit_shade.slang")) {
    MESSAGE("no shader sources here (" << dir << "): nothing to read");
    dir.clear();
  }
  return dir;
}

std::vector<std::string> read_lines(const std::string& path) {
  std::vector<std::string> lines;
  std::ifstream in(path);
  std::string line;
  while (std::getline(in, line))
    lines.push_back(line);
  return lines;
}

}  // namespace

// **How large the shader's floor is.** The case above holds the density to a floor written here; a
// device's mirror holds that the shader has one, and would not see it eight times too small (it
// asks for level 5 where 1 is kept). So the shader's own share is read out of its source and held
// to the density's, and then put where an eighth of the floor shows: the stretched quad of
// texture_tests.cpp, 0.354 repeats a metre at the least of 1,024 texels, 26 m off in a view of
// 1,276 pixels a radian and 0.98 for the corner's cos^2. Kept: 22.6 m past the sphere and the lead,
// 6.28 texels, log2 2.65, less the margin 1.12: level 1. Asked at 26 m: 7.38 texels, level 2; an
// eighth of it, level 0. What a card would add is the shader's arithmetic round the share: a mirror
// that draws this quad at this place, the picture against the whole scene's.
TEST_CASE("texture hit floor: the shader's floor is the density's and an eighth of it asks finer") {
  f64 share = k_density_share;
  if (const std::string dir = shader_dir(); !dir.empty()) {
    const std::string named = "static const float k_hit_density_share = 1.0 / ";
    u32 found = 0;
    for (const std::string& line : read_lines(dir + "/hit_shade.slang")) {
      if (line.compare(0, named.size(), named) != 0) continue;
      share = 1.0 / std::strtod(line.c_str() + named.size(), nullptr);
      ++found;
    }
    REQUIRE(found == 1);
  }
  CHECK(share == k_density_share);

  constexpr u32 k_side = 1024;
  constexpr f64 k_focal = 1276.0;
  constexpr f64 k_away_m = 26.0;
  TextureView view = looking_from(WorldPos{0.0, 0.0, 0.0});
  view.log2_c2_over_f = std::log2(0.98 / k_focal);
  const V3 across{2.0, 0.0, 0.0};
  const V3 over{2.0, 2.0, 0.0};
  const V2 repeats{16.0, 0.0};
  const f64 density = floor_per_unit(across, over, repeats, repeats, k_density_share);
  REQUIRE(density == doctest::Approx(0.35355339059327373).epsilon(1e-12));
  const gfx::InstanceDesc quad = standing(Vec3i{0, 0, 0}, static_cast<f32>(k_away_m), 1.0f);
  const TextureReach reach = texture_instance_reach(quad, Vec4{0.0f, 0.0f, 0.0f, 1.42f}, view.eye);
  const u32 kept = texture_level(std::log2(density), texture_log2_side(k_side, k_side),
                                 texture_footprint(reach, view, 2.0), k_margin);
  REQUIRE(kept == 1);
  const auto asked = [&](f64 of) {
    const f64 uv = k_away_m / k_focal * floor_per_unit(across, over, repeats, repeats, of);
    return level_asked(V2{uv, 0.0}, V2{0.0, uv}, k_side, k_side);
  };
  REQUIRE(asked(k_density_share / 64.0) < kept);  // the place shows an eighth
  CHECK(asked(share) == 2);
}

// **The shader's floor is no less than any edge's stretch.** Of a triangle the grid closes the
// edges are all that bounds the floor (texel_density.cpp, `anisotropic_density`), and nothing else
// holds the shader to them: `floor_per_unit` above is a copy, and no device case draws such a
// triangle. So the lines are read out of the source, in their order: the mean, the larger of it and
// each edge's squared stretch, and what is taken of that. It holds the text and not the arithmetic.
TEST_CASE("texture hit floor: the shader's floor is no less than any edge's stretch") {
  const std::string dir = shader_dir();
  if (dir.empty()) return;
  const std::vector<std::string> lines = read_lines(dir + "/hit_shade.slang");
  const auto text_of = [&](std::size_t at) {
    const std::size_t start = at < lines.size() ? lines[at].find_first_not_of(' ') : 0;
    return at < lines.size() && start != std::string::npos ? lines[at].substr(start)
                                                           : std::string();
  };
  const std::vector<std::vector<std::string>> runs = {
      {"float hit_edge_stretch2(float3 edge, float2 uv) {",
       "const float length2 = dot(edge, edge);",
       "return length2 > 0.0 ? dot(uv, uv) / length2 : 0.0;"},
      {"float mean2 = area2 > 0.0 ? (dot(u, u) + dot(v, v)) / area2 : 0.0;",
       "mean2 = max(mean2, hit_edge_stretch2(a, h1));",
       "mean2 = max(mean2, hit_edge_stretch2(b, h2));",
       "mean2 = max(mean2, hit_edge_stretch2(b - a, h2 - h1));",
       "least = footprint_m * sqrt(mean2 * k_hit_density_share) / instance.scale_max;"}};
  for (const std::vector<std::string>& run : runs) {
    INFO("after the line: " << run[0]);
    u32 found = 0;
    std::size_t first = 0;
    for (std::size_t i = 0; i < lines.size(); ++i) {
      if (text_of(i) != run[0]) continue;
      ++found;
      first = i;
    }
    REQUIRE(found == 1);
    for (std::size_t k = 1; k < run.size(); ++k)
      CHECK(text_of(first + k) == run[k]);
  }
}

// **Every width taken from a ray's hit is floored**: `shade_hit`'s and the water's refraction's,
// which has its own copy of the lines. A copy without the floor reads level 0 of a stretched
// triangle the bound has released. The device's cases are the mirror's (texture_tests.cpp) and the
// pool's (water's refract_scene_tests.cpp).
TEST_CASE("texture hit floor: what takes a width from a ray's hit floors it") {
  const std::string dir = shader_dir();
  if (dir.empty()) return;
  std::vector<std::string> files;
  for (const auto& entry : std::filesystem::directory_iterator(dir)) {
    if (entry.path().extension() != ".slang") continue;
    const std::vector<std::string> lines = read_lines(entry.path().string());
    for (std::size_t i = 0; i < lines.size(); ++i) {
      if (lines[i].find("sqrt(area_uv / max(area_m, 1e-12))") == std::string::npos) continue;
      const std::string name = entry.path().filename().string();
      INFO(name << " line " << i + 1);
      files.push_back(name);
      REQUIRE(i + 4 < lines.size());
      CHECK(lines[i + 1].find("duv_dx = material_duv(material, float2(width, 0.0)") !=
            std::string::npos);
      CHECK(lines[i + 2].find("duv_dy = material_duv(material, float2(0.0, width)") !=
            std::string::npos);
      CHECK(lines[i + 3].find("if (k_hit_density_floor)") != std::string::npos);
      CHECK(lines[i + 4].find("hit_density_floor(material, instance, tri, e1, e2, footprint_m, "
                              "duv_dx, duv_dy);") != std::string::npos);
    }
  }
  std::sort(files.begin(), files.end());
  REQUIRE(files.size() == 2);
  CHECK(files[0] == "hit_shade.slang");
  CHECK(files[1] == "water_refract.slang");
}

// The fixture's rocks as the simplifier leaves them (mesh_texture_tests.cpp builds its four at one
// level because of this): without the switch one of their levels has a triangle with its UVs on a
// line. 1/147 is the density at which a 32-texel map drawn at 320 x 200 is held from level 3 at
// 40 km, which that file's case with the switch asks for.
TEST_CASE("texture hit floor: the simplified rocks leave level 0 with the switch on") {
  test::register_tile_rocks();
  test::TempDir tmp{"engine_renderer_texture_hit_floor_rocks"};
  PlacementMeshOptions options;
  options.ddc = tmp.file("ddc");
  options.cache = true;
  options.textures = true;
  tunables::Tunable* const bound = tunables::find("renderer.textures.bound");
  tunables::Tunable* const hit_floor = tunables::find("renderer.textures.hit_floor");
  REQUIRE(bound != nullptr);
  REQUIRE(hit_floor != nullptr);
  struct Reset {
    tunables::Tunable* bound;
    tunables::Tunable* hit_floor;
    ~Reset() {
      bound->reset();
      hit_floor->reset();
    }
  } reset{bound, hit_floor};
  std::string error;
  REQUIRE_MESSAGE(bound->set_from_text("true", &error), error);
  u32 whole_without = 0;
  for (u32 tile = 0; tile < 4; ++tile) {
    const i32 x = static_cast<i32>(tile % 2);
    const i32 z = static_cast<i32>(tile / 2);
    scene_gen::PlacementMesh mesh;
    mesh.path = test::tile_rock_path(x, z);
    mesh.name = "rock";
    mesh.recipe = test::tile_rock_recipe(
        x, z, 24, test::k_tile_rock_textured | ((tile % 2) << test::k_tile_rock_set_shift));
    for (const bool on : {false, true}) {
      REQUIRE_MESSAGE(hit_floor->set_from_text(on ? "true" : "false", &error), error);
      PlacementMeshData built;
      REQUIRE_MESSAGE(load_placement_mesh(mesh, options, built, error), error);
      REQUIRE_MESSAGE(built.textures.size() == 2, built.textures_why);
      REQUIRE(built.source.texture_least_density.size() == built.source.data.images.size());
      for (const PlacementTexture& texture : built.textures) {
        const f64 density = built.source.texture_least_density[texture.image];
        MESSAGE("rock " << x << " " << z << " image " << texture.image << " with the switch "
                        << std::string(on ? "on: " : "off: ") << density
                        << " repeats a metre at the least");
        if (on) {
          CHECK(density > 1.0 / 147.0);
        } else {
          whole_without += density > 0.0 ? 0u : 1u;
        }
      }
    }
  }
  REQUIRE_MESSAGE(whole_without > 0, "no rock is held whole without the switch: nothing is shown");
}
