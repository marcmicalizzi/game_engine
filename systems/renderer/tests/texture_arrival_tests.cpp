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
// Beside them, the frame that waits for its reads (T475), which is the same state's.
#include "../src/texture_bound_state.h"

#include <core/containers/vector.h>
#include <core/memory/memory.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/scene.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <chrono>
#include <cmath>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <tile_mesh_fixture.h>
#include <utility>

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
// What this does not see: the load's plan returns at its first line with no device, so that it
// asks this function of the load's meshes is held by reading, not by this case.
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
