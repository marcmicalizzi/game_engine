// Textures that arrive after the load (docs/subsystems/texture.md, "Textures that arrive after the
// load"; roadmap R147): a tile's mesh admitted with its textures, against the fixture rock
// generator's looks (tests/support/tile_mesh_fixture.h) — a base colour map and a normal map on a
// rock's first material, an alpha-tested map on its second.
//
// What the cases hold: a streamed scene whose textured rocks arrived one by one is the scene read
// whole, to the byte, rasterized, whatever order they came in, and is not the same scene drawn
// from its materials' constants; a texture two meshes share is uploaded once and leaves after the
// second, its image a few recorded frames later, in bytes; a texture let go and wanted again
// before then comes back without an upload; the room's refusal names its bound and the mesh draws
// its constants; an alpha-tested rock draws its holes, as the whole read does, only in a scene
// told to expect one; on the ray path the textured rocks are the whole read's; a foliage material a
// tile hands after the first frame is lit from both sides whatever was declared; and under a
// texture ceiling a tile's mesh shares the load's held textures, follows their swaps, and allocates
// nothing as it arrives.
#include "../src/texture_bound_reserve.h"
#include "test_device.h"

#include <core/memory/memory.h>
#include <core/time/time.h>
#include <domain/gfx/device.h>
#include <domain/gfx/resources.h>
#include <domain/texture/texture_build.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_facts.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <span>
#include <string>
#include <thread>
#include <tile_mesh_fixture.h>

using namespace engine;
using namespace engine::renderer;

namespace {

constexpr u32 k_width = 320;
constexpr u32 k_height = 200;
constexpr u32 k_grid = 24;
constexpr u32 k_tiles = 4;

struct Gpu {
  gfx::Device device;
  std::string why;
  bool ok = false;
  Gpu() {
    test::register_tile_rocks();
    std::string error;
    if (!device.create(renderer_test::device_options(), &error)) {
      why = "no Vulkan device: " + error;
      return;
    }
    if (!device.features().buffer_int64_atomics) {
      why = std::string(device.adapter().name) + " has no 64-bit buffer atomics";
      return;
    }
    if (!device.features().texture_compression_bc) {
      why = std::string(device.adapter().name) + " has no textureCompressionBC";
      return;
    }
    ok = true;
  }
  bool traces() const {
    return device.features().cluster_acceleration_structure && device.features().ray_query;
  }
};

scene_gen::PlacementMesh slab() {
  scene_gen::PlacementMesh mesh;
  mesh.path = test::tile_rock_path(100, 100);
  mesh.name = "slab";
  mesh.recipe = test::tile_rock_recipe(100, 100, k_grid);
  return mesh;
}

// Tile `tile`'s rock with `look`: tiles 0 and 2 are dealt one base colour map and 1 and 3 another,
// and all four share the normal map — three textures for four rocks.
scene_gen::PlacementMesh rock(u32 tile, u32 look) {
  const i32 x = static_cast<i32>(tile % 2);
  const i32 z = static_cast<i32>(tile / 2);
  scene_gen::PlacementMesh mesh;
  mesh.path = test::tile_rock_path(x, z);
  mesh.name = "rock";
  const u32 dealt = (look & test::k_tile_rock_textured) != 0
                        ? look | ((tile % 2) << test::k_tile_rock_set_shift)
                        : look;
  mesh.recipe = test::tile_rock_recipe(x, z, k_grid, dealt);
  return mesh;
}

void place(u32 tile, u32 mesh, Vector<SceneInstance>& out) {
  const f64 x = static_cast<f64>(tile % 2) * 9.0 - 4.5;
  const f64 z = static_cast<f64>(tile / 2) * 9.0 - 4.5;
  for (u32 k = 0; k < 2; ++k) {
    SceneInstance placed;
    placed.mesh = mesh;
    placed.origin = WorldPos{x + 3.0 * k, 0.4, z + 2.5 * k};
    if (k == 1) {
      placed.transform.rotation = quat_from_axis_angle(Vec3{0.0f, 1.0f, 0.0f}, 0.7f);
      placed.transform.scale = Vec3{0.6f, 0.6f, 0.6f};
    }
    out.push_back(placed);
  }
}

// The slab and a spare (so both loads are merged, as mesh_room_tests.cpp explains), and with
// `whole` every tile's rock and its instances.
// With `spare_look` the spare carries that look, so the load holds the textures a tile dealt the
// same set names (W167).
SceneDesc describe(const test::TempDir& tmp, bool whole, u32 look, u32 spare_look = 0) {
  SceneDesc desc;
  const scene_gen::PlacementMesh base = slab();
  desc.meshes.push_back(base.path);
  desc.recipes.push_back(MeshRecipe{base.path, base.recipe});
  scene_gen::PlacementMesh spare;
  spare.path = test::tile_rock_path(50, 50);
  spare.recipe = test::tile_rock_recipe(50, 50, k_grid, spare_look);
  desc.meshes.push_back(spare.path);
  desc.recipes.push_back(MeshRecipe{spare.path, spare.recipe});
  SceneInstance ground;
  ground.mesh = 0;
  ground.transform.scale = Vec3{9.0f, 0.15f, 9.0f};
  desc.instances.push_back(ground);
  if (whole) {
    for (u32 t = 0; t < k_tiles; ++t) {
      const scene_gen::PlacementMesh mesh = rock(t, look);
      desc.meshes.push_back(mesh.path);
      desc.recipes.push_back(MeshRecipe{mesh.path, mesh.recipe});
      place(t, 2 + t, desc.instances);
    }
  }
  desc.ddc = tmp.file("ddc");
  desc.cache = true;
  return desc;
}

struct Rig {
  SceneData data;
  ResolvedSettings resolved;
  GpuScene scene;
  SceneRenderer renderer;
  std::string error;
  u32 look = 0;
  Vector<SceneInstance> tail;
  Vector<DynamicBlock> blocks;
  u32 slot_of_tile[k_tiles] = {~0u, ~0u, ~0u, ~0u};

  bool build(const gfx::Device& device, const SceneDesc& desc, RenderSettings settings,
             bool streamed, u32 rocks_look, bool masked = false, bool specular = false) {
    look = rocks_look;
    if (!load_scene(desc, data, error)) return false;
    if (streamed) {
      // What the reader sets for a world one of whose generators hands meshes with its tiles —
      // and, with `masked`, says they may be alpha-tested (`tile_meshes_masked`).
      data.dynamic = true;
      data.tile_meshes = true;
      data.tile_meshes_masked = masked;
      data.tile_meshes_specular = specular;  // or declare a reflectance (R234)
    }
    resolve_settings(settings, device.features(), &data, resolved);
    if (!scene.create(device, data, resolved, &error)) return false;
    SceneRenderer::Desc rd;
    rd.width = k_width;
    rd.height = k_height;
    return renderer.create(device, scene, resolved, rd, &error);
  }

  // A tile's rock built with its textures, off any device.
  bool make(u32 tile, PlacementMeshData& built) {
    PlacementMeshOptions options = data.mesh_options;
    options.textures = true;
    return load_placement_mesh(rock(tile, look), options, built, error);
  }

  // The world's order: every texture in, then the mesh, then the caller's own references back.
  // `textures` false admits the mesh without them, as a refusal leaves it. `transmission` at zero
  // or more makes every material of the mesh two-sided with that diffuse transmission, which is
  // foliage optics from 0 up (gpu_scene_textures.cpp, `fill_material`).
  bool admit(u32 tile, u32 slot, bool textures = true, f32 transmission = -1.0f, f32 ior = -1.0f) {
    PlacementMeshData built;
    if (!make(tile, built)) return false;
    if (ior >= 0.0f) {  // every material states KHR_materials_ior (R234)
      for (assets::Material& material : built.source.data.materials) {
        material.extensions |= assets::k_ext_ior;
        material.ior = ior;
      }
    }
    if (transmission >= 0.0f) {
      for (assets::Material& material : built.source.data.materials) {
        material.double_sided = true;
        material.transmission = transmission;
      }
    }
    if (!built.textures_why.empty()) {
      error = built.textures_why;
      return false;
    }
    if (!textures) built.textures.clear();
    for (const PlacementTexture& texture : built.textures) {
      if (renderer.acquire_texture(texture, &error) != GpuScene::TextureAdmit::held) return false;
    }
    const bool ok = renderer.admit_mesh(scene.mesh_room().first_mesh + slot, built, &error);
    for (const PlacementTexture& texture : built.textures)
      renderer.release_texture(texture.key);
    if (ok) slot_of_tile[tile] = slot;
    return ok;
  }

  bool hand_over(std::span<const u32> order) {
    tail.clear();
    blocks.clear();
    for (const u32 t : order) {
      DynamicBlock block;
      block.key = 1000 + t;
      block.first = tail.size();
      place(t, scene.mesh_room().first_mesh + slot_of_tile[t], tail);
      block.count = tail.size() - block.first;
      blocks.push_back(block);
    }
    return renderer.set_dynamic_instances(
        std::span<const SceneInstance>(tail.data(), tail.size()),
        std::span<const DynamicBlock>(blocks.data(), blocks.size()), &error);
  }

  bool shoot(CapturedFrame& out) {
    FrameDesc frame;
    frame.camera.position = WorldPos{-9.0, 13.0, 17.0};
    frame.camera.target = WorldPos{1.0, 0.5, 1.0};
    CaptureChannels channels;
    channels.color = true;
    channels.ids = true;
    channels.depth = true;
    return renderer.capture(frame, channels, out, &error);
  }
};

struct Difference {
  u32 depth = 0;
  u32 color = 0;
  u32 ids = 0;
  u32 rock_pixels = 0;
  u32 rock_color = 0;  // colour differences on pixels both name a rock at
};

struct Names {
  const Rig* rig = nullptr;
  Vector<u32> tail_index;
  explicit Names(const Rig& r) : rig(&r) {
    if (r.scene.dynamic()) r.scene.tail_indices(tail_index);
  }
  bool name(const u32* id, u32 out[3]) const {
    out[0] = out[1] = out[2] = k_no_id;
    if (id[0] == k_no_id) return true;
    const u32 prefix = rig->scene.static_instance_count();
    u32 mesh = 0;
    if (!rig->scene.dynamic() || id[0] < prefix) {
      if (id[0] >= rig->data.instances.size()) return false;
      out[0] = id[0];
      mesh = rig->data.instances[id[0]].mesh;
    } else {
      if (id[0] >= tail_index.size() || tail_index[id[0]] == ~0u) return false;
      const u32 at = tail_index[id[0]];
      if (at >= rig->tail.size()) return false;
      out[0] = prefix + at;
      mesh = rig->tail[at].mesh;
    }
    const u32 first = rig->scene.mesh_first_cluster(mesh);
    if (id[1] < first || id[1] - first >= rig->scene.mesh_cluster_count(mesh)) return false;
    out[1] = id[1] - first;
    out[2] = id[2];
    return true;
  }
};

Difference compare(const CapturedFrame& a, const Rig& ra, const CapturedFrame& b, const Rig& rb) {
  Difference d;
  const Names na(ra);
  const Names nb(rb);
  for (u32 p = 0; p < a.width * a.height; ++p) {
    d.depth += a.depth[p] != b.depth[p] ? 1u : 0u;
    bool colour = false;
    for (u32 c = 0; c < 4; ++c)
      colour = colour || a.color[u64{p} * 4 + c] != b.color[u64{p} * 4 + c];
    d.color += colour ? 1u : 0u;
    u32 ia[3];
    u32 ib[3];
    const bool named =
        na.name(&a.ids[u64{p} * k_id_words], ia) && nb.name(&b.ids[u64{p} * k_id_words], ib);
    d.ids += !named || ia[0] != ib[0] || ia[1] != ib[1] || ia[2] != ib[2] ? 1u : 0u;
    const bool rock = named && ia[0] != k_no_id && ia[0] >= 1;
    d.rock_pixels += rock ? 1u : 0u;
    d.rock_color += rock && ib[0] == ia[0] && colour ? 1u : 0u;
  }
  return d;
}

// Pixels of `frame` that name a rock (anything but the slab, instance 0).
u32 rock_pixels(const CapturedFrame& frame) {
  u32 count = 0;
  for (u32 p = 0; p < frame.width * frame.height; ++p) {
    const u32 id = frame.ids[u64{p} * k_id_words];
    count += id != k_no_id && id >= 1 ? 1u : 0u;
  }
  return count;
}

RenderSettings plain() {
  RenderSettings settings;
  settings.shadows = ShadowMode::Off;
  settings.occlusion = false;
  return settings;
}

const u32 k_in_order[k_tiles] = {0, 1, 2, 3};

// A tunable set for one scope, back to its default after.
struct Scope {
  tunables::Tunable* tunable;
  Scope(const char* name, const char* value) : tunable(tunables::find(name)) {
    REQUIRE(tunable != nullptr);
    std::string error;
    REQUIRE_MESSAGE(tunable->set_from_text(value, &error), error);
  }
  ~Scope() { tunable->reset(); }
};

}  // namespace

TEST_CASE("mesh textures: a textured tile mesh is the scene read whole, in any order") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const u32 look = test::k_tile_rock_textured;
  test::TempDir tmp{"engine_renderer_mesh_textures_whole"};
  Rig whole;
  REQUIRE_MESSAGE(whole.build(gpu.device, describe(tmp, true, look), plain(), false, look),
                  whole.error);
  // The whole read drew built textures: three distinct ones for its four rocks.
  CHECK(whole.scene.textures_built() == 3);
  CHECK(whole.scene.textures_decoded() == 0);
  Rig first;
  REQUIRE_MESSAGE(first.build(gpu.device, describe(tmp, false, look), plain(), true, look),
                  first.error);
  Rig second;
  REQUIRE_MESSAGE(second.build(gpu.device, describe(tmp, false, look), plain(), true, look),
                  second.error);
  REQUIRE(first.scene.texture_room().pairs != 0);

  for (u32 t = 0; t < k_tiles; ++t)
    REQUIRE_MESSAGE(first.admit(t, t), first.error);
  REQUIRE_MESSAGE(first.hand_over(k_in_order), first.error);
  // Four rocks, eight references, three uploads: two base colour maps and the one normal map.
  const GpuScene::TextureUse use = first.scene.texture_use();
  CHECK(use.textures == 3);
  CHECK(use.uploaded == 3);
  CHECK(use.references == 8);
  CHECK(use.bytes > 0);

  // The other walk: tile 3 first and drawn; tile 1 comes and goes — its base colour map with it,
  // since nobody else holds that one yet — and comes back last, after its room went to tile 0.
  CapturedFrame scratch;
  const u32 only3[1] = {3};
  REQUIRE_MESSAGE(second.admit(3, 2), second.error);
  REQUIRE_MESSAGE(second.hand_over(only3), second.error);
  REQUIRE_MESSAGE(second.shoot(scratch), second.error);
  REQUIRE_MESSAGE(second.admit(0, 0), second.error);
  const u32 zero_three[2] = {0, 3};
  REQUIRE_MESSAGE(second.hand_over(zero_three), second.error);
  REQUIRE_MESSAGE(second.shoot(scratch), second.error);
  REQUIRE_MESSAGE(second.hand_over(only3), second.error);
  REQUIRE(second.renderer.retire_mesh(second.scene.mesh_room().first_mesh + 0, &second.error));
  CHECK(second.scene.texture_use().leaving == 1);  // tile 0's base colour map
  for (u32 f = 0; f < 5; ++f)
    REQUIRE_MESSAGE(second.shoot(scratch), second.error);
  CHECK(second.scene.texture_use().leaving == 0);
  REQUIRE_MESSAGE(second.admit(2, 0), second.error);
  REQUIRE_MESSAGE(second.admit(1, 5), second.error);
  REQUIRE_MESSAGE(second.admit(0, 1), second.error);
  REQUIRE_MESSAGE(second.hand_over(k_in_order), second.error);
  CHECK(second.scene.texture_use().textures == 3);
  CHECK(second.scene.texture_use().uploaded == 4);  // tile 0's map went and came back

  CapturedFrame w;
  CapturedFrame a;
  CapturedFrame b;
  REQUIRE_MESSAGE(whole.shoot(w), whole.error);
  REQUIRE_MESSAGE(first.shoot(a), first.error);
  REQUIRE_MESSAGE(second.shoot(b), second.error);
  const Difference streamed = compare(w, whole, a, first);
  MESSAGE("textured, read whole against streamed: "
          << streamed.depth << " depths, " << streamed.color << " colours, " << streamed.ids
          << " ids over " << streamed.rock_pixels << " rock pixels");
  CHECK(streamed.rock_pixels > 4000);
  CHECK(streamed.depth == 0);
  CHECK(streamed.color == 0);
  CHECK(streamed.ids == 0);
  const Difference walks = compare(a, first, b, second);
  MESSAGE("textured, one walk against the other: " << walks.depth << " depths, " << walks.color
                                                   << " colours, " << walks.ids << " ids");
  CHECK(walks.depth == 0);
  CHECK(walks.color == 0);
  CHECK(walks.ids == 0);

  // And it is the textures that are drawn: the same rocks admitted without them draw their
  // materials' constants, which is another picture on the textured halves and the same geometry.
  Rig bare;
  REQUIRE_MESSAGE(bare.build(gpu.device, describe(tmp, false, look), plain(), true, look),
                  bare.error);
  for (u32 t = 0; t < k_tiles; ++t)
    REQUIRE_MESSAGE(bare.admit(t, t, false), bare.error);
  REQUIRE_MESSAGE(bare.hand_over(k_in_order), bare.error);
  CHECK(bare.scene.texture_use().textures == 0);
  CapturedFrame c;
  REQUIRE_MESSAGE(bare.shoot(c), bare.error);
  const Difference constants = compare(a, first, c, bare);
  MESSAGE("textured against its constants: " << constants.rock_color << " of "
                                             << constants.rock_pixels << " rock pixels differ");
  CHECK(constants.depth == 0);
  CHECK(constants.ids == 0);
  CHECK(constants.rock_color > 1000);
  std::string why;
  CHECK_MESSAGE(first.scene.validate_tables(&why), why);
  CHECK_MESSAGE(second.scene.validate_tables(&why), why);
}

TEST_CASE("mesh textures: a shared texture is uploaded once and leaves after the last mesh") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const u32 look = test::k_tile_rock_textured;
  test::TempDir tmp{"engine_renderer_mesh_textures_shared"};
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, describe(tmp, false, look), plain(), true, look),
                  rig.error);
  const GpuScene::TextureRoom room = rig.scene.texture_room();
  REQUIRE(room.pairs != 0);
  const u32 first_mesh = rig.scene.mesh_room().first_mesh;
  // Before: nothing of a texture.
  GpuScene::TextureUse use = rig.scene.texture_use();
  CHECK(use.textures == 0);
  CHECK(use.bytes == 0);
  CHECK(use.staged_bytes == 0);

  // Tiles 0 and 2 are dealt the same base colour map, and every rock the one normal map.
  PlacementMeshData built;
  REQUIRE_MESSAGE(rig.make(0, built), rig.error);
  REQUIRE(built.textures.size() == 2);
  CHECK_FALSE(rig.scene.texture_resident(built.textures[0].key));
  const u64 keys[2] = {built.textures[0].key, built.textures[1].key};
  REQUIRE_MESSAGE(rig.admit(0, 0), rig.error);
  use = rig.scene.texture_use();
  CHECK(use.textures == 2);
  CHECK(use.uploaded == 2);
  CHECK(use.references == 2);  // the mesh's; the caller's own went back
  CHECK(rig.scene.texture_resident(keys[0]));
  CHECK(rig.scene.texture_resident(keys[1]));
  const u64 with_bytes = use.bytes;
  const u64 staged = use.staged_bytes;
  CHECK(with_bytes > 0);
  // A build that asks finds them resident and reads nothing.
  {
    PlacementMeshOptions options = rig.data.mesh_options;
    options.textures = true;
    options.texture_context = &rig.scene;
    options.texture_resident = [](void* context, u64 key) {
      return static_cast<const GpuScene*>(context)->texture_resident(key);
    };
    PlacementMeshData asked;
    REQUIRE_MESSAGE(load_placement_mesh(rock(2, look), options, asked, rig.error), rig.error);
    REQUIRE(asked.textures.size() == 2);
    CHECK(asked.textures[0].key == keys[0]);
    CHECK(asked.textures[0].data.levels.empty());
    CHECK(asked.textures[0].staged_bytes() == 0);
  }
  // What an admission costs the committing thread — the frame's, in a windowed host — counted as
  // the frame loop's allocation test counts (renderer.md, "The frame loop allocates nothing"): an
  // admission is not steady state and has its allowance, so these are stated, and bounded by what
  // the code makes (the kept scratch's growth, the pending copies', the key list's): no device
  // buffer while the staging ring has room, since an image is not one. Under a texture ceiling
  // they are reserved at the load (W385), which the last case of this file holds at zero.
  PlacementMeshData second_rock;
  REQUIRE_MESSAGE(rig.make(2, second_rock), rig.error);
  const u64 allocations_before = mem::allocations_on_thread();
  const u64 buffers_before = gfx::buffers_created_on_thread();
  for (const PlacementTexture& texture : second_rock.textures) {
    REQUIRE(rig.renderer.acquire_texture(texture, &rig.error) == GpuScene::TextureAdmit::held);
  }
  REQUIRE_MESSAGE(rig.renderer.admit_mesh(first_mesh + 1, second_rock, &rig.error), rig.error);
  for (const PlacementTexture& texture : second_rock.textures)
    rig.renderer.release_texture(texture.key);
  const u64 admission_allocations = mem::allocations_on_thread() - allocations_before;
  const u64 admission_buffers = gfx::buffers_created_on_thread() - buffers_before;
  rig.slot_of_tile[2] = 1;
  MESSAGE("admitting a rock whose two textures are resident: "
          << admission_allocations << " allocations, " << admission_buffers << " device buffers");
  CHECK(admission_buffers == 0);
  CHECK(admission_allocations <= 16);
  use = rig.scene.texture_use();
  CHECK(use.textures == 2);
  CHECK(use.uploaded == 2);  // once
  CHECK(use.references == 4);
  CHECK(use.bytes == with_bytes);
  CHECK(use.staged_bytes == staged);
  MESSAGE("two rocks sharing a base colour map and a normal map: "
          << use.textures << " textures, " << use.bytes << " device bytes, " << use.staged_bytes
          << " staged");
  const u32 both[2] = {0, 2};
  REQUIRE_MESSAGE(rig.hand_over(both), rig.error);
  CapturedFrame frame;
  REQUIRE_MESSAGE(rig.shoot(frame), rig.error);

  // The first mesh goes: the textures stay, held by the second.
  const u32 only2[1] = {2};
  REQUIRE_MESSAGE(rig.hand_over(only2), rig.error);
  REQUIRE(rig.renderer.retire_mesh(first_mesh + 0, &rig.error));
  use = rig.scene.texture_use();
  CHECK(use.textures == 2);
  CHECK(use.references == 2);
  CHECK(use.leaving == 0);
  // The second goes: out of the table at once, their images until the frames in flight are done.
  REQUIRE_MESSAGE(rig.hand_over({}), rig.error);
  REQUIRE(rig.renderer.retire_mesh(first_mesh + 1, &rig.error));
  use = rig.scene.texture_use();
  CHECK(use.textures == 0);
  CHECK(use.references == 0);
  CHECK(use.bytes == 0);
  CHECK(use.leaving == 2);
  CHECK(use.leaving_bytes == with_bytes);
  CHECK(use.released == 2);
  CHECK_FALSE(rig.scene.texture_resident(keys[0]));
  // Wanted again before its image went: back without an upload.
  REQUIRE_MESSAGE(rig.shoot(frame), rig.error);
  REQUIRE_MESSAGE(rig.admit(0, 0), rig.error);
  use = rig.scene.texture_use();
  CHECK(use.textures == 2);
  CHECK(use.uploaded == 2);
  CHECK(use.revived == 2);
  CHECK(use.leaving == 0);
  CHECK(use.bytes == with_bytes);
  REQUIRE(rig.renderer.retire_mesh(first_mesh + 0, &rig.error));
  CHECK(rig.scene.texture_use().leaving == 2);
  // After: one more recorded frame than can be in flight, and nothing of them is left.
  for (u32 f = 0; f < k_joint_slots; ++f) {
    REQUIRE_MESSAGE(rig.shoot(frame), rig.error);
    CHECK(rig.scene.texture_use().leaving == 2);
  }
  REQUIRE_MESSAGE(rig.shoot(frame), rig.error);
  use = rig.scene.texture_use();
  CHECK(use.leaving == 0);
  CHECK(use.leaving_bytes == 0);
  CHECK(use.bytes == 0);
  // Their pairs are free again: the same rocks come back into them.
  REQUIRE_MESSAGE(rig.admit(0, 0), rig.error);
  CHECK(rig.scene.texture_use().uploaded == 4);
  CHECK(rig.scene.texture_use().bytes == with_bytes);
}

TEST_CASE("mesh textures: the room's refusal names its bound and the mesh draws its constants") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  struct Restore {
    ~Restore() {
      (void)tunables::apply_overrides("renderer.textures.slots=1024");
      (void)tunables::apply_overrides("renderer.textures.budget_mib=1024");
    }
  } restore;
  const u32 look = test::k_tile_rock_textured;
  test::TempDir tmp{"engine_renderer_mesh_textures_refused"};
  {
    // One pair: the rock's base colour map takes it, and its normal map is refused by name.
    REQUIRE(tunables::apply_overrides("renderer.textures.slots=1"));
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, describe(tmp, false, look), plain(), true, look),
                    rig.error);
    CHECK(rig.scene.texture_room().pairs == 1);
    PlacementMeshData built;
    REQUIRE_MESSAGE(rig.make(0, built), rig.error);
    REQUIRE(built.textures.size() == 2);
    std::string refused;
    CHECK(rig.renderer.acquire_texture(built.textures[0], &refused) ==
          GpuScene::TextureAdmit::held);
    CHECK(rig.renderer.acquire_texture(built.textures[1], &refused) ==
          GpuScene::TextureAdmit::refused);
    MESSAGE("refused: " << refused);
    CHECK(refused.find("renderer.textures.slots") != std::string::npos);
    CHECK(rig.scene.texture_use().textures == 1);
    CHECK(rig.scene.texture_use().refused == 1);
    // What the world does then: the references back, and the mesh in with its constants.
    rig.renderer.release_texture(built.textures[0].key);
    built.textures.clear();
    built.textures_why = refused;
    REQUIRE_MESSAGE(rig.renderer.admit_mesh(rig.scene.mesh_room().first_mesh, built, &rig.error),
                    rig.error);
    rig.slot_of_tile[0] = 0;
    const u32 one[1] = {0};
    REQUIRE_MESSAGE(rig.hand_over(one), rig.error);
    CapturedFrame frame;
    REQUIRE_MESSAGE(rig.shoot(frame), rig.error);
    CHECK(rock_pixels(frame) > 1000);  // it is drawn
    CHECK(rig.scene.texture_use().references == 0);
  }
  {
    // No budget at all: no room, said with both of its bounds.
    REQUIRE(tunables::apply_overrides("renderer.textures.slots=1024"));
    REQUIRE(tunables::apply_overrides("renderer.textures.budget_mib=0"));
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, describe(tmp, false, look), plain(), true, look),
                    rig.error);
    CHECK(rig.scene.texture_room().pairs == 0);
    PlacementMeshData built;
    REQUIRE_MESSAGE(rig.make(0, built), rig.error);
    std::string refused;
    CHECK(rig.renderer.acquire_texture(built.textures[0], &refused) ==
          GpuScene::TextureAdmit::refused);
    CHECK(refused.find("renderer.textures.budget_mib") != std::string::npos);
  }
}

namespace {

// A built texture of `size` x `size` in BC7 with its whole chain, its blocks a pattern nobody
// looks at: what a 2K map costs to admit is its bytes, not its picture.
PlacementTexture synthetic(u32 size, u64 key) {
  PlacementTexture texture;
  texture.key = key;
  texture::TextureData& t = texture.data;
  t.format = texture::TextureFormat::bc7;
  t.color_space = texture::ColorSpace::srgb;
  t.width = t.height = size;
  t.build_key = key;
  u64 offset = 0;
  for (u32 s = size;; s /= 2) {
    texture::TextureFileLevel level;
    level.width = level.height = s;
    level.offset = offset;
    level.bytes = texture::texture_level_bytes(t.format, s, s);
    offset += level.bytes;
    t.levels.push_back(level);
    if (s == 1) break;
  }
  t.data.resize(static_cast<u32>(offset));
  for (u32 i = 0; i < t.data.size(); ++i)
    t.data[i] = static_cast<u8>(i * 31u + (i >> 9));
  return texture;
}

}  // namespace

TEST_CASE("mesh textures: what a 2K texture costs a commit, and the byte budget's refusal") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  struct Restore {
    ~Restore() { (void)tunables::apply_overrides("renderer.textures.budget_mib=1024"); }
  } restore;
  // Eight MiB holds one 2K map (5.33 MiB with its chain) and not two.
  REQUIRE(tunables::apply_overrides("renderer.textures.budget_mib=8"));
  test::TempDir tmp{"engine_renderer_mesh_textures_2k"};
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, describe(tmp, false, 0), plain(), true, 0), rig.error);
  const PlacementTexture first = synthetic(2048, 0x2001);
  const PlacementTexture second = synthetic(2048, 0x2002);
  CHECK(first.staged_bytes() == 5'592'432);  // texture.md's table: 2048 squared, 12 levels
  CapturedFrame frame;
  REQUIRE_MESSAGE(rig.shoot(frame), rig.error);
  // Timed three times over: the first admission of a scene also pays for what it grows.
  i64 best = 0;
  for (u32 turn = 0; turn < 3; ++turn) {
    const i64 start = time::monotonic_ns();
    std::string why;
    REQUIRE_MESSAGE(rig.renderer.acquire_texture(first, &why) == GpuScene::TextureAdmit::held, why);
    const i64 took = time::monotonic_ns() - start;
    best = turn == 0 || took < best ? took : best;
    // The byte budget: a second 2K map is past it, and is refused by its name.
    if (turn == 0) {
      CHECK(rig.renderer.acquire_texture(second, &why) == GpuScene::TextureAdmit::refused);
      MESSAGE("refused: " << why);
      CHECK(why.find("renderer.textures.budget_mib") != std::string::npos);
      CHECK(rig.scene.texture_use().textures == 1);
    }
    REQUIRE_MESSAGE(rig.shoot(frame), rig.error);  // the frame that copies it
    rig.renderer.release_texture(first.key);
    for (u32 f = 0; f <= k_joint_slots; ++f)
      REQUIRE_MESSAGE(rig.shoot(frame), rig.error);
    CHECK(rig.scene.texture_use().leaving == 0);
  }
  const GpuScene::TextureUse use = rig.scene.texture_use();
  CHECK(use.uploaded == 3);
  CHECK(use.staged_bytes == 3 * first.staged_bytes());
  MESSAGE("admitting one 2K BC7 texture (an image made, "
          << first.staged_bytes() << " bytes staged) took the committing thread "
          << static_cast<f64>(best) / 1.0e6 << " ms at best of three, in this build");
}

TEST_CASE(
    "mesh textures: an alpha-tested tile mesh draws its coverage where the scene expects one") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const u32 look = test::k_tile_rock_textured | test::k_tile_rock_masked;
  test::TempDir tmp{"engine_renderer_mesh_textures_masked"};
  Rig whole;
  REQUIRE_MESSAGE(whole.build(gpu.device, describe(tmp, true, look), plain(), false, look),
                  whole.error);
  REQUIRE(whole.scene.has_masked());
  Rig told;  // its generator said its tiles may hand an alpha-tested mesh
  REQUIRE_MESSAGE(told.build(gpu.device, describe(tmp, false, look), plain(), true, look, true),
                  told.error);
  CHECK(told.scene.has_masked());
  Rig untold;
  REQUIRE_MESSAGE(untold.build(gpu.device, describe(tmp, false, look), plain(), true, look),
                  untold.error);
  CHECK_FALSE(untold.scene.has_masked());
  for (Rig* rig : {&told, &untold}) {
    for (u32 t = 0; t < k_tiles; ++t)
      REQUIRE_MESSAGE(rig->admit(t, t), rig->error);
    REQUIRE_MESSAGE(rig->hand_over(k_in_order), rig->error);
  }
  CapturedFrame w;
  CapturedFrame a;
  CapturedFrame o;
  REQUIRE_MESSAGE(whole.shoot(w), whole.error);
  REQUIRE_MESSAGE(told.shoot(a), told.error);
  REQUIRE_MESSAGE(untold.shoot(o), untold.error);
  const Difference streamed = compare(w, whole, a, told);
  MESSAGE("alpha-tested, read whole against streamed: "
          << streamed.depth << " depths, " << streamed.color << " colours, " << streamed.ids
          << " ids over " << streamed.rock_pixels << " rock pixels");
  CHECK(streamed.depth == 0);
  CHECK(streamed.color == 0);
  CHECK(streamed.ids == 0);
  // The holes are holes: a scene not told to expect one draws the same rocks solid.
  const u32 cut = rock_pixels(a);
  const u32 solid = rock_pixels(o);
  MESSAGE("rock pixels with the coverage drawn: " << cut << ", drawn opaque: " << solid);
  CHECK(cut > 3000);
  CHECK(cut + 150 < solid);
}

TEST_CASE("mesh textures: a textured tile mesh on the ray path is the whole read's") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  if (!gpu.traces()) {
    MESSAGE(gpu.device.adapter().name << " has no cluster acceleration structures; skipped");
    return;
  }
  test::TempDir tmp{"engine_renderer_mesh_textures_rt"};
  RenderSettings traced;
  traced.raster = RasterMode::RayTrace;
  traced.shadows = ShadowMode::RayTraced;
  traced.shadow_casters = true;
  traced.occlusion = false;
  {
    const u32 look = test::k_tile_rock_textured;
    Rig whole;
    REQUIRE_MESSAGE(whole.build(gpu.device, describe(tmp, true, look), traced, false, look),
                    whole.error);
    Rig streamed;
    REQUIRE_MESSAGE(streamed.build(gpu.device, describe(tmp, false, look), traced, true, look),
                    streamed.error);
    REQUIRE(streamed.resolved.ray_path);
    for (u32 t = 0; t < k_tiles; ++t)
      REQUIRE_MESSAGE(streamed.admit(t, t), streamed.error);
    REQUIRE_MESSAGE(streamed.hand_over(k_in_order), streamed.error);
    CapturedFrame w;
    CapturedFrame s;
    REQUIRE_MESSAGE(whole.shoot(w), whole.error);
    REQUIRE_MESSAGE(streamed.shoot(s), streamed.error);
    const Difference d = compare(w, whole, s, streamed);
    MESSAGE("traced and textured, read whole against streamed: "
            << d.depth << " depths, " << d.color << " colours, " << d.ids << " ids over "
            << d.rock_pixels << " rock pixels");
    CHECK(d.rock_pixels > 4000);
    // The picture is a function of the scene and the eye on the ray path too: the same triangles
    // under the same tie rule, shaded from the same texels, wherever the rocks' clusters and
    // textures landed.
    CHECK(d.depth == 0);
    CHECK(d.color == 0);
    CHECK(d.ids == 0);
  }
  {
    // Alpha-tested on the ray path: the traced cut over the rocks is the rasterizer's, holes
    // included, and neither is the solid rock.
    const u32 look = test::k_tile_rock_textured | test::k_tile_rock_masked;
    RenderSettings raster = traced;
    raster.raster = RasterMode::Hardware;
    Rig r;
    REQUIRE_MESSAGE(r.build(gpu.device, describe(tmp, false, look), raster, true, look, true),
                    r.error);
    Rig t;
    REQUIRE_MESSAGE(t.build(gpu.device, describe(tmp, false, look), traced, true, look, true),
                    t.error);
    Rig solid;
    REQUIRE_MESSAGE(solid.build(gpu.device, describe(tmp, false, look), traced, true, look),
                    solid.error);
    for (Rig* rig : {&r, &t, &solid}) {
      for (u32 tile = 0; tile < k_tiles; ++tile)
        REQUIRE_MESSAGE(rig->admit(tile, tile), rig->error);
      REQUIRE_MESSAGE(rig->hand_over(k_in_order), rig->error);
    }
    CapturedFrame rs;
    CapturedFrame ts;
    CapturedFrame ss;
    REQUIRE_MESSAGE(r.shoot(rs), r.error);
    REQUIRE_MESSAGE(t.shoot(ts), t.error);
    REQUIRE_MESSAGE(solid.shoot(ss), solid.error);
    const u32 rastered = rock_pixels(rs);
    const u32 rayed = rock_pixels(ts);
    const u32 opaque = rock_pixels(ss);
    MESSAGE("alpha-tested rock pixels: " << rastered << " rasterized, " << rayed << " traced, "
                                         << opaque << " traced as solid");
    const u32 apart = rastered > rayed ? rastered - rayed : rayed - rastered;
    CHECK(static_cast<f64>(apart) < 0.03 * static_cast<f64>(rastered));
    CHECK(rayed + 150 < opaque);
  }
}

TEST_CASE("mesh textures: a tile's foliage material arriving after the first frame is two-sided") {
  // Review finding A7 (R177): the resolve's foliage lines are a specialization constant fixed when
  // the scene's pipelines are made. A scene with a mesh room keeps them whatever its generators
  // declared, so foliage a tile hands later is lit as main lit it: the same picture as in a scene
  // whose generator said its tiles may be alpha-tested (which kept them on the branch too), and
  // not the picture of the same rocks with no foliage optics. A closed scene with no foliage
  // material still drops them (the rock field's and the erg's saving).
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const u32 look = 0;
  test::TempDir tmp{"engine_renderer_mesh_textures_foliage"};
  Rig closed;
  REQUIRE_MESSAGE(closed.build(gpu.device, describe(tmp, true, look), plain(), false, look),
                  closed.error);
  CHECK_FALSE(closed.scene.has_foliage_materials());
  Rig undeclared;  // no generator said anything about its tiles' meshes
  REQUIRE_MESSAGE(undeclared.build(gpu.device, describe(tmp, false, look), plain(), true, look),
                  undeclared.error);
  CHECK(undeclared.scene.has_foliage_materials());
  Rig declared;
  REQUIRE_MESSAGE(declared.build(gpu.device, describe(tmp, false, look), plain(), true, look, true),
                  declared.error);
  Rig sheet;  // the same rocks two-sided with no transmission: no foliage optics
  REQUIRE_MESSAGE(sheet.build(gpu.device, describe(tmp, false, look), plain(), true, look),
                  sheet.error);
  CapturedFrame first;
  for (Rig* rig : {&undeclared, &declared, &sheet}) {
    REQUIRE_MESSAGE(rig->shoot(first), rig->error);  // a frame drawn before any tile arrived
    const f32 transmission = rig == &sheet ? 0.0f : 0.4f;
    for (u32 t = 0; t < k_tiles; ++t)
      REQUIRE_MESSAGE(rig->admit(t, t, true, transmission), rig->error);
    REQUIRE_MESSAGE(rig->hand_over(k_in_order), rig->error);
  }
  CapturedFrame u;
  CapturedFrame d;
  CapturedFrame s;
  REQUIRE_MESSAGE(undeclared.shoot(u), undeclared.error);
  REQUIRE_MESSAGE(declared.shoot(d), declared.error);
  REQUIRE_MESSAGE(sheet.shoot(s), sheet.error);
  const Difference same = compare(u, undeclared, d, declared);
  MESSAGE("foliage tiles, undeclared against declared: " << same.depth << " depths, " << same.color
                                                         << " colours, " << same.ids << " ids over "
                                                         << same.rock_pixels << " rock pixels");
  CHECK(same.rock_pixels > 3000);
  CHECK(same.depth == 0);
  CHECK(same.ids == 0);
  CHECK(same.color == 0);
  const Difference optics = compare(u, undeclared, s, sheet);
  MESSAGE("foliage tiles against the same sheets with no optics: "
          << optics.rock_color << " of " << optics.rock_pixels << " rock pixels differ");
  CHECK(optics.ids == 0);
  CHECK(optics.rock_color > 1000);
}

TEST_CASE("mesh textures: a tile's declared reflectance is drawn only where a generator said so") {
  // R234's masked rule: the resolve's declared lines are chosen when the scene is made. A scene
  // whose generator said its tiles may hand a declared reflectance (`tile_meshes_specular`) draws
  // a tile's ior 3.0 as such; one that did not draws it at the stand-in's 4 %, the record zeroed,
  // which is the same rocks stating nothing to the byte. A closed scene declares none.
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  // The stand-in's 4 % is the pipeline queue's off side since batch 100 turned the queue on by
  // default (the owner, 2026-12-19): on, the untold scene holds its tiles for the declared lines.
  struct QueueBack {
    ~QueueBack() { (void)tunables::apply_overrides("renderer.pipelines.queue=true"); }
  } queue_back;
  REQUIRE(tunables::apply_overrides("renderer.pipelines.queue=false"));
  const u32 look = 0;
  test::TempDir tmp{"engine_renderer_mesh_textures_specular"};
  Rig closed;
  REQUIRE_MESSAGE(closed.build(gpu.device, describe(tmp, true, look), plain(), false, look),
                  closed.error);
  CHECK_FALSE(closed.scene.has_specular_materials());
  Rig told;
  REQUIRE_MESSAGE(
      told.build(gpu.device, describe(tmp, false, look), plain(), true, look, false, true),
      told.error);
  CHECK(told.scene.has_specular_materials());
  Rig untold;
  REQUIRE_MESSAGE(untold.build(gpu.device, describe(tmp, false, look), plain(), true, look),
                  untold.error);
  CHECK_FALSE(untold.scene.has_specular_materials());
  Rig stated_none;  // the same rocks stating nothing, in a scene told to expect a reflectance
  REQUIRE_MESSAGE(
      stated_none.build(gpu.device, describe(tmp, false, look), plain(), true, look, false, true),
      stated_none.error);
  for (Rig* rig : {&told, &untold, &stated_none}) {
    const f32 ior = rig == &stated_none ? -1.0f : 3.0f;
    for (u32 t = 0; t < k_tiles; ++t)
      REQUIRE_MESSAGE(rig->admit(t, t, true, -1.0f, ior), rig->error);
    REQUIRE_MESSAGE(rig->hand_over(k_in_order), rig->error);
  }
  CapturedFrame a;
  CapturedFrame u;
  CapturedFrame n;
  REQUIRE_MESSAGE(told.shoot(a), told.error);
  REQUIRE_MESSAGE(untold.shoot(u), untold.error);
  REQUIRE_MESSAGE(stated_none.shoot(n), stated_none.error);
  const Difference zeroed = compare(u, untold, n, stated_none);
  MESSAGE("ior 3.0 tiles in a scene not told, against the same rocks stating nothing: "
          << zeroed.depth << " depths, " << zeroed.color << " colours, " << zeroed.ids
          << " ids over " << zeroed.rock_pixels << " rock pixels");
  CHECK(zeroed.rock_pixels > 3000);
  CHECK(zeroed.depth == 0);
  CHECK(zeroed.ids == 0);
  CHECK(zeroed.color == 0);
  const Difference drawn = compare(a, told, n, stated_none);
  MESSAGE("ior 3.0 tiles in a scene told, against the same rocks stating nothing: "
          << drawn.rock_color << " of " << drawn.rock_pixels << " rock pixels differ");
  CHECK(drawn.ids == 0);
  CHECK(drawn.rock_color > 1000);
}

// The same rule's other side, the default since the owner's answer of 2026-12-19 (R402, ADR-0087
// decision 6): with the pipeline queue on, the untold scene holds its ior 3.0 tiles rather than
// zero them, its queue makes the declared lines, and once a frame's boundary puts them in the
// tiles admit with their records whole and draw what the told scene draws, to the byte, which is
// not the rocks stating nothing. The arm: `facts.specular` left out of `request_fact_set` makes
// the set without the declared lines, so the untold picture is no longer the told one (the
// CHECK on `same.color`).
TEST_CASE("mesh textures: with the pipeline queue an untold scene draws a declared reflectance") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  struct QueueOn {
    tunables::Tunable* tunable = nullptr;
    std::string previous;
    QueueOn() : tunable(tunables::find("renderer.pipelines.queue")) {
      REQUIRE(tunable != nullptr);
      tunable->append_value(previous);
      REQUIRE(tunable->set_from_text("true"));
    }
    ~QueueOn() {
      if (tunable != nullptr) (void)tunable->set_from_text(previous);
    }
  } queue_on;
  const u32 look = 0;
  test::TempDir tmp{"engine_renderer_mesh_textures_specular_queue"};
  Rig told;
  REQUIRE_MESSAGE(
      told.build(gpu.device, describe(tmp, false, look), plain(), true, look, false, true),
      told.error);
  CHECK(told.scene.has_specular_materials());
  Rig untold;
  REQUIRE_MESSAGE(untold.build(gpu.device, describe(tmp, false, look), plain(), true, look),
                  untold.error);
  REQUIRE(untold.renderer.pipeline_queue_on());
  CHECK_FALSE(untold.scene.has_specular_materials());
  Rig stated_none;  // the same rocks stating nothing, in a scene told to expect a reflectance
  REQUIRE_MESSAGE(
      stated_none.build(gpu.device, describe(tmp, false, look), plain(), true, look, false, true),
      stated_none.error);

  CHECK_FALSE(untold.admit(0, 0, true, -1.0f, 3.0f));  // held by the gate, nothing staged
  CHECK(untold.scene.admit_held() == k_scene_fact_specular);
  CHECK_FALSE(untold.scene.mesh_resident(untold.scene.mesh_room().first_mesh));
  untold.renderer.drain_pipeline_queue();              // the case's wait; never the frame's thread
  CHECK_FALSE(untold.scene.has_specular_materials());  // made, not yet drawn
  untold.renderer.begin_frame();                       // the frame's boundary puts the set in
  untold.renderer.abort_frame();
  CHECK(untold.scene.has_specular_materials());
  untold.error.clear();

  for (Rig* rig : {&told, &untold, &stated_none}) {
    const f32 ior = rig == &stated_none ? -1.0f : 3.0f;
    for (u32 t = 0; t < k_tiles; ++t)
      REQUIRE_MESSAGE(rig->admit(t, t, true, -1.0f, ior), rig->error);
    REQUIRE_MESSAGE(rig->hand_over(k_in_order), rig->error);
  }
  CHECK(untold.scene.admit_held() == 0);
  CapturedFrame a;
  CapturedFrame u;
  CapturedFrame n;
  REQUIRE_MESSAGE(told.shoot(a), told.error);
  REQUIRE_MESSAGE(untold.shoot(u), untold.error);
  REQUIRE_MESSAGE(stated_none.shoot(n), stated_none.error);
  const Difference same = compare(u, untold, a, told);
  MESSAGE("ior 3.0 tiles in a scene not told, its set made by the queue, against the told scene: "
          << same.depth << " depths, " << same.color << " colours, " << same.ids << " ids over "
          << same.rock_pixels << " rock pixels");
  CHECK(same.rock_pixels > 3000);
  CHECK(same.depth == 0);
  CHECK(same.ids == 0);
  CHECK(same.color == 0);
  const Difference drawn = compare(u, untold, n, stated_none);
  MESSAGE("the same, against the rocks stating nothing: "
          << drawn.rock_color << " of " << drawn.rock_pixels << " rock pixels differ");
  CHECK(drawn.ids == 0);
  CHECK(drawn.rock_color > 1000);
}

// **Under a texture ceiling a tile's mesh shares the load's held texture, and a swap moves its
// records too** (W167; texture.md, "Stage 3: the bytes go back to the device", item 5). The spare
// the load holds carries tile 0's look, so the load holds the base colour map tiles 0 and 2 are
// dealt and the normal map all four share (held by level under a floor of 4 texels, since the
// fixture's maps are small). Under a ceiling of 1 KiB with a hold of 0.25 s, the
// four rocks admitted upload only tile 1's and 3's base colour map — the other two are the load's,
// at their current pair. Looking away longer than the hold, the trim swaps the held textures down
// to their floor; looking back, promotions bring them in again. The last frame is the scene read
// whole, byte for byte: every
// tile record naming a held texture followed its swaps (a record left on a pair that went would
// sample the residency's placeholder).
TEST_CASE("mesh textures: under a texture ceiling a tile mesh shares the load's held texture") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const u32 look = test::k_tile_rock_textured;
  test::TempDir tmp{"engine_renderer_mesh_textures_held"};
  Rig whole;
  REQUIRE_MESSAGE(whole.build(gpu.device, describe(tmp, true, look, look), plain(), false, look),
                  whole.error);
  CapturedFrame w;
  REQUIRE_MESSAGE(whole.shoot(w), whole.error);
  const Scope cap("renderer.textures.ceiling_mib", "0.001");
  const Scope hold("renderer.textures.hold_s", "0.25");
  // The fixture's maps are small: a floor of 4 texels holds them by level, so the trim has levels
  // to take.
  const Scope floor("renderer.textures.floor", "4");
  Rig held;
  REQUIRE_MESSAGE(held.build(gpu.device, describe(tmp, false, look, look), plain(), true, look),
                  held.error);
  REQUIRE(held.scene.texture_bound_active());
  for (u32 t = 0; t < k_tiles; ++t)
    REQUIRE_MESSAGE(held.admit(t, t), held.error);
  REQUIRE_MESSAGE(held.hand_over(k_in_order), held.error);
  const GpuScene::TextureUse use = held.scene.texture_use();
  MESSAGE("tile textures uploaded " << use.uploaded << ", shared " << use.shared << "; held "
                                    << held.scene.texture_bound_use().managed);
  CHECK(held.scene.texture_bound_use().managed == 2);
  CHECK(use.uploaded == 1);  // tile 1's and 3's base colour map; the rest is the load's
  // The fixture's maps are magnified from the rig's camera, which asks their level 0 every frame;
  // looking away for longer than the hold lets the trim take every held level to the floor, and
  // looking back brings them in again — both swaps of the tiles' records.
  const auto away = [&] {
    FrameDesc frame;
    frame.camera.position = WorldPos{-9.0, 13.0, 17.0};
    frame.camera.target = WorldPos{-19.0, 25.0, 33.0};
    CaptureChannels channels;
    channels.color = true;
    CapturedFrame scratch;
    REQUIRE_MESSAGE(held.renderer.capture(frame, channels, scratch, &held.error), held.error);
  };
  for (u32 f = 0; f < 60; ++f)
    away();
  const u64 trimmed = held.scene.texture_bound_use().demotions;
  CapturedFrame last;
  for (u32 f = 0; f < 90; ++f)
    REQUIRE_MESSAGE(held.shoot(last), held.error);
  const TextureBoundUse& bound = held.scene.texture_bound_use();
  const Difference d = compare(w, whole, last, held);
  MESSAGE("after " << bound.demotions << " demotions and " << bound.promotions
                   << " promotions: " << d.depth << " depths, " << d.color << " colours, " << d.ids
                   << " ids over " << d.rock_pixels << " rock pixels");
  CHECK(trimmed >= 1);
  CHECK(bound.promotions >= 1);
  CHECK(d.depth == 0);
  CHECK(d.ids == 0);
  CHECK(d.color == 0);
}

// **A swap in the frame that also copies a tile's block of records writes into the block** (W167's
// L12, W169; texture.md, "Stage 3: the bytes go back to the device", item 5). The case above, with
// tile 2's rock retired and admitted again into another slot before every frame, so that every
// frame with a swap has a block of records pending that names both held textures: the swap finds
// the record's staged bytes by the record (`MaterialCopy::staged`) and adds no second copy into the
// block. A record the block's own bytes won for would name a pair that has gone, and draw the
// residency's placeholder; the last frame is the scene read whole.
TEST_CASE("mesh textures: a held texture swapped in the frame a tile's mesh arrives keeps both") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const u32 look = test::k_tile_rock_textured;
  test::TempDir tmp{"engine_renderer_mesh_textures_swap"};
  Rig whole;
  REQUIRE_MESSAGE(whole.build(gpu.device, describe(tmp, true, look, look), plain(), false, look),
                  whole.error);
  CapturedFrame w;
  REQUIRE_MESSAGE(whole.shoot(w), whole.error);
  const Scope cap("renderer.textures.ceiling_mib", "0.001");
  const Scope hold("renderer.textures.hold_s", "0.25");
  const Scope floor("renderer.textures.floor", "4");
  Rig held;
  REQUIRE_MESSAGE(held.build(gpu.device, describe(tmp, false, look, look), plain(), true, look),
                  held.error);
  REQUIRE(held.scene.texture_bound_active());
  REQUIRE(held.scene.texture_bound_use().managed == 2);
  for (u32 t = 0; t < k_tiles; ++t)
    REQUIRE_MESSAGE(held.admit(t, t), held.error);
  REQUIRE_MESSAGE(held.hand_over(k_in_order), held.error);
  // Tile 2's rock out of its slot and into the other of 2 and 4, both before the next frame.
  const u32 without[3] = {0, 1, 3};
  const auto again = [&] {
    const u32 from = held.slot_of_tile[2];
    REQUIRE_MESSAGE(held.hand_over(without), held.error);
    REQUIRE_MESSAGE(
        held.renderer.retire_mesh(held.scene.mesh_room().first_mesh + from, &held.error),
        held.error);
    REQUIRE_MESSAGE(held.admit(2, from == 2 ? 4 : 2), held.error);
    REQUIRE_MESSAGE(held.hand_over(k_in_order), held.error);
  };
  for (u32 f = 0; f < 60; ++f) {  // looking away, past the hold: the trim's swaps
    again();
    FrameDesc frame;
    frame.camera.position = WorldPos{-9.0, 13.0, 17.0};
    frame.camera.target = WorldPos{-19.0, 25.0, 33.0};
    CaptureChannels channels;
    channels.color = true;
    CapturedFrame scratch;
    REQUIRE_MESSAGE(held.renderer.capture(frame, channels, scratch, &held.error), held.error);
  }
  const u64 trimmed = held.scene.texture_bound_use().demotions;
  CapturedFrame last;
  for (u32 f = 0; f < 90; ++f) {  // and back: the promotions'
    again();
    REQUIRE_MESSAGE(held.shoot(last), held.error);
  }
  const TextureBoundUse& bound = held.scene.texture_bound_use();
  const Difference d = compare(w, whole, last, held);
  MESSAGE("after " << bound.demotions << " demotions and " << bound.promotions
                   << " promotions, each beside an arrival: " << d.depth << " depths, " << d.color
                   << " colours, " << d.ids << " ids over " << d.rock_pixels << " rock pixels");
  CHECK(trimmed >= 1);
  CHECK(bound.promotions >= 1);
  CHECK(d.rock_pixels > 3000);
  CHECK(d.depth == 0);
  CHECK(d.ids == 0);
  CHECK(d.color == 0);
}

// **A tile's admission under a ceiling allocates nothing in the frame loop** (roadmap W385;
// texture.md, "Stage 3: the bytes go back to the device", item 8). The renderer's half, counted on
// the frame's thread over the hand-over, the retirement, the textures, the mesh and the frame:
// tile 2's rock, whose two maps are the load's held ones, goes out and in again before every frame,
// and every eighth frame tiles 1 and 3 go, with the map the scene had no other use for, to come
// back five frames later, when its image has gone and it is uploaded again. All the while the
// camera looks away past the hold and back, so the held textures are trimmed and promoted beside
// the arrivals. The first pass is the warm-up, as in engine-view's frame loop flights; the second
// makes no engine allocation and no device buffer. The meshes are built outside the count, as a
// world builds them on its workers. The last frame is the scene read whole.
//
// With neither a ceiling nor the bound nothing of this is reserved: the same scene's ring is the
// terrain's own size, and its pending lists have not the room the admissions' bound asks for.
//
// `by_runs`: the ceiling's frames record their copies by runs (R440), whose two lists take their
// room from the pending list's own.
//
// `bounded`: the bound on and no ceiling (W170), which reserves the same. Nothing is trimmed there
// and a level is brought in once, so the counted pass is given the one swap it has: tile 0's base
// colour map, which tile 2 names too, is out of the cache through the first pass, asked for every
// frame and not found, and back in its place before the second, which promotes it beside the
// arrivals. The first frame settles the normal map, the first pass's swap.
enum class Admitting { under_a_ceiling, by_runs, bounded };
static void admit_beside_swaps(Admitting how) {
  const bool bounded = how == Admitting::bounded;
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const u32 look = test::k_tile_rock_textured;
  test::TempDir tmp{"engine_renderer_mesh_textures_admission"};
  Rig whole;
  REQUIRE_MESSAGE(whole.build(gpu.device, describe(tmp, true, look, look), plain(), false, look),
                  whole.error);
  CapturedFrame w;
  REQUIRE_MESSAGE(whole.shoot(w), whole.error);
  Rig none;
  REQUIRE_MESSAGE(none.build(gpu.device, describe(tmp, false, look, look), plain(), true, look),
                  none.error);
  REQUIRE_FALSE(none.scene.texture_bound_active());
  const Scope cap("renderer.textures.ceiling_mib", bounded ? "0" : "0.001");
  const Scope on("renderer.textures.bound", bounded ? "true" : "false");
  const Scope hold("renderer.textures.hold_s", "0.25");
  const Scope floor("renderer.textures.floor", "4");
  const Scope runs("renderer.flight_only.geometry_copy_runs",
                   how == Admitting::by_runs ? "true" : "false");
  Rig held;
  REQUIRE_MESSAGE(held.build(gpu.device, describe(tmp, false, look, look), plain(), true, look),
                  held.error);
  REQUIRE(held.scene.texture_bound_active());
  REQUIRE(held.scene.texture_bound_use().managed == 2);
  const GpuScene::MeshRoom& room = held.scene.mesh_room();
  const u64 arrival_copies = mesh_arrival_copies(room.slots, room.clusters);
  CHECK(held.scene.pending_copy_room() >= arrival_copies);
  CHECK(none.scene.pending_copy_room() < arrival_copies);
  CHECK(held.scene.terrain_staging_bytes() > none.scene.terrain_staging_bytes());

  PlacementMeshData built[k_tiles];
  for (u32 t = 0; t < k_tiles; ++t) {
    REQUIRE_MESSAGE(held.make(t, built[t]), held.error);
    REQUIRE_MESSAGE(built[t].textures.size() == 2, built[t].textures_why);
  }
  // `bounded`: the map tiles 0 and 2 have to themselves, out of the reader's reach for now. Every
  // mesh is built, so nothing else looks for the file.
  std::string kept;
  for (const PlacementTexture& texture : built[0].textures)
    if (texture.key != built[1].textures[0].key && texture.key != built[1].textures[1].key)
      kept = texture::texture_cache_path(tmp.file("ddc"), texture.key);
  const std::string away_from_it = kept + ".away";
  if (bounded) {
    REQUIRE_FALSE(kept.empty());
    std::filesystem::rename(kept, away_from_it);
  }
  // The world's order, with no build in it.
  const auto put_in = [&](u32 tile, u32 slot) {
    for (const PlacementTexture& texture : built[tile].textures) {
      REQUIRE_MESSAGE(
          held.renderer.acquire_texture(texture, &held.error) == GpuScene::TextureAdmit::held,
          held.error);
    }
    REQUIRE_MESSAGE(held.renderer.admit_mesh(room.first_mesh + slot, built[tile], &held.error),
                    held.error);
    for (const PlacementTexture& texture : built[tile].textures)
      held.renderer.release_texture(texture.key);
    held.slot_of_tile[tile] = slot;
  };
  const auto take_out = [&](u32 tile) {
    REQUIRE_MESSAGE(
        held.renderer.retire_mesh(room.first_mesh + held.slot_of_tile[tile], &held.error),
        held.error);
  };
  for (u32 t = 0; t < k_tiles; ++t)
    put_in(t, t);
  REQUIRE_MESSAGE(held.hand_over(k_in_order), held.error);

  u32 step = 0;
  const auto fly_one = [&](bool away) {
    const u32 phase = step++ % 8;
    const u32 only_0[1] = {0};
    const u32 all_but_2[3] = {0, 1, 3};
    const u32 all_but_pair[2] = {0, 2};
    // What stays drawn while tile 2's mesh goes: tiles 1 and 3 too, unless they are out or going.
    REQUIRE_MESSAGE(held.hand_over(phase > 5 ? std::span<const u32>(all_but_2)
                                             : std::span<const u32>(only_0)),
                    held.error);
    if (phase == 0) {
      take_out(1);
      take_out(3);
    }
    const u32 from = held.slot_of_tile[2];
    take_out(2);
    put_in(2, from == 2 ? 4 : 2);
    if (phase == 5) {
      put_in(1, 1);
      put_in(3, 3);
    }
    REQUIRE_MESSAGE(held.hand_over(phase < 5 ? std::span<const u32>(all_but_pair)
                                             : std::span<const u32>(k_in_order)),
                    held.error);
    FrameDesc frame;
    frame.camera.position = WorldPos{-9.0, 13.0, 17.0};
    frame.camera.target = away ? WorldPos{-19.0, 25.0, 33.0} : WorldPos{1.0, 0.5, 1.0};
    held.renderer.begin_frame();
    REQUIRE_MESSAGE(held.renderer.submit_frame(frame, &held.error) != 0, held.error);
  };
  // Away until the trim has swapped, and back until the promotions have: at least a second each on
  // the residency's clock (1/60 s a frame), four times the hold, and as many whole rounds of eight
  // as the reader's thread takes to bring the levels.
  struct Pass {
    u64 demotions = 0;
    u64 promotions = 0;
    u64 uploaded = 0;
    u32 frames = 0;
  };
  const auto pass = [&] {
    constexpr u32 k_least = 64;
    constexpr u32 k_most = 8000;
    const TextureBoundUse& bound = held.scene.texture_bound_use();
    const u64 demotions = bound.demotions;
    const u64 promotions = bound.promotions;
    const u64 uploaded = held.scene.texture_use().uploaded;
    const u32 from = step;
    for (u32 f = 0;
         f < k_least || f % 8 != 0 || (!bounded && f < k_most && bound.demotions == demotions); ++f)
      fly_one(true);
    for (u32 f = 0; f < k_least || f % 8 != 0 || (f < k_most && bound.promotions == promotions);
         ++f)
      fly_one(false);
    return Pass{bound.demotions - demotions, bound.promotions - promotions,
                held.scene.texture_use().uploaded - uploaded, step - from};
  };
  const Pass first = pass();
  if (bounded) {
    CHECK(first.promotions == 1);  // the normal map's, by the first frame's settle
    std::filesystem::rename(away_from_it, kept);
  }
  const u64 overflows = held.scene.terrain_staging_overflows();
  const u64 allocations_before = mem::allocations_on_thread();
  const u64 buffers_before = gfx::buffers_created_on_thread();
  const Pass second = pass();
  const u64 allocations = mem::allocations_on_thread() - allocations_before;
  const u64 buffers = gfx::buffers_created_on_thread() - buffers_before;
  MESSAGE("the second pass, " << second.frames << " frames (the first " << first.frames
                              << "), each with a mesh out and in: " << second.uploaded
                              << " textures uploaded, " << second.demotions << " demotions, "
                              << second.promotions << " promotions; " << allocations
                              << " allocations and " << buffers << " device buffers");
  // The premises: both kinds of swap (with the bound alone, the one there is), and a tile's own
  // texture, came inside the counted pass.
  if (bounded) {
    CHECK(second.demotions == 0);
    CHECK(second.promotions == 1);
    CHECK(held.scene.texture_bound_use().settles == 1);
  } else {
    CHECK(second.demotions >= 1);
    CHECK(second.promotions >= 1);
  }
  CHECK(second.uploaded >= second.frames / 8);
  CHECK(allocations == 0);
  CHECK(buffers == 0);
  CHECK(held.scene.terrain_staging_overflows() == overflows);
  std::string why;
  CHECK_MESSAGE(held.scene.validate_tables(&why), why);

  // Every tile is in at the end of a round of eight; the levels the picture asks for settle.
  CapturedFrame last;
  for (u32 f = 0; f < 90; ++f)
    REQUIRE_MESSAGE(held.shoot(last), held.error);
  const Difference d = compare(w, whole, last, held);
  MESSAGE("against the whole read: " << d.depth << " depths, " << d.color << " colours, " << d.ids
                                     << " ids over " << d.rock_pixels << " rock pixels");
  CHECK(d.rock_pixels > 3000);
  CHECK(d.depth == 0);
  CHECK(d.ids == 0);
  CHECK(d.color == 0);
}

TEST_CASE("mesh textures: under a ceiling a tile's admission allocates nothing in a second pass") {
  admit_beside_swaps(Admitting::under_a_ceiling);
}

TEST_CASE("mesh textures: an admission under a ceiling allocates nothing recorded by runs either") {
  admit_beside_swaps(Admitting::by_runs);
}

TEST_CASE("mesh textures: with the bound on a tile's admission allocates nothing in a second pass") {
  admit_beside_swaps(Admitting::bounded);
}

// **With the bound on, a tile's mesh shares the load's held texture and its instances are seen**
// (W170; texture.md, "Stage 1: the bound, built", item 5). The rigs are the ceiling's cases'
// without a ceiling: the spare holds tile 0's two maps and is placed nowhere, so nothing of the
// load asks a level finer than the floor of 4 texels (level 3 of 32 texels) and every finer level
// is a tile's instance's to ask. Three walks, each ending on the scene read whole, byte for byte:
//
//  - drawn first from 40 km, where the two maps stay without their level 0: the spread of the
//    rocks' density is wide, so the check is only that it is not the whole chain. A pixel there is
//    at least 40,000 * 0.0026 = 106 m, so level 1 needs 5.8 texels in it, and one repeat of 32
//    texels in 587 m is enough. That is asked of every rock first, because three repeats in 6 m do
//    not give it: one triangle at any level with no UV extent along a direction makes the density
//    0 and holds the texture whole at every distance, and these rocks simplified have such
//    triangles, so they are built at one level. Then from the rig's camera: a jump.
//  - tiles handed over under the rig's camera with nobody asking: the frame that first draws them
//    reads nothing and draws them from the floor, counted late; the reader's levels land in the
//    frames after it as any promotion does, with no settle.
//  - and asked about first, as the world asks: the frames between read the levels, and the frame
//    that first draws the tiles brings in nothing.
TEST_CASE("mesh textures: with the bound on a tile mesh shares the load's held texture, exactly") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const u32 look = test::k_tile_rock_textured | test::k_tile_rock_one_level;
  test::TempDir tmp{"engine_renderer_mesh_textures_bound"};
  Rig whole;
  REQUIRE_MESSAGE(whole.build(gpu.device, describe(tmp, true, look, look), plain(), false, look),
                  whole.error);
  CapturedFrame w;
  REQUIRE_MESSAGE(whole.shoot(w), whole.error);
  const Scope on("renderer.textures.bound", "true");
  const Scope floor("renderer.textures.floor", "4");
  const auto start = [&](Rig& rig) {
    REQUIRE_MESSAGE(rig.build(gpu.device, describe(tmp, false, look, look), plain(), true, look),
                    rig.error);
    REQUIRE(rig.scene.texture_bound_active());
    REQUIRE(rig.scene.texture_bound_use().managed == 2);
  };
  const auto admit_all = [&](Rig& rig) {
    for (u32 t = 0; t < k_tiles; ++t)
      REQUIRE_MESSAGE(rig.admit(t, t), rig.error);
    // Tile 1's and 3's base colour map; the rest is the load's.
    CHECK(rig.scene.texture_use().uploaded == 1);
    CHECK(rig.scene.texture_bound_use().arrivals == k_tiles);
  };
  // The finest level resident of the two held maps.
  const auto finest = [&](const Rig& rig) {
    Vector<GpuScene::TextureRecord> records;
    rig.scene.texture_records(records);
    u32 top = ~0u;
    for (const GpuScene::TextureRecord& record : records)
      if (!record.admitted) top = std::min(top, record.top);
    return top;
  };
  const auto is_whole = [&](Rig& rig, const char* walk) {
    CapturedFrame last;
    REQUIRE_MESSAGE(rig.shoot(last), rig.error);
    const Difference d = compare(w, whole, last, rig);
    MESSAGE(walk << ": " << d.depth << " depths, " << d.color << " colours, " << d.ids
                 << " ids over " << d.rock_pixels << " rock pixels");
    CHECK(d.rock_pixels > 3000);
    CHECK(d.depth == 0);
    CHECK(d.ids == 0);
    CHECK(d.color == 0);
    CHECK(finest(rig) == 0);
  };

  {
    Rig rig;
    start(rig);
    for (u32 t = 0; t < k_tiles; ++t) {
      PlacementMeshData built;
      REQUIRE_MESSAGE(rig.make(t, built), rig.error);
      REQUIRE(built.textures.size() == 2);
      REQUIRE(built.source.texture_least_density.size() == built.source.data.images.size());
      for (const PlacementTexture& texture : built.textures) {
        const f64 density = built.source.texture_least_density[texture.image];
        REQUIRE_MESSAGE(density > 1.0 / 587.0,
                        "rock " << t << " has " << density
                                << " repeats a metre at the least: at 0 a triangle has no UV extent"
                                   " along a direction, and its texture is whole at any distance");
      }
    }
    admit_all(rig);
    REQUIRE_MESSAGE(rig.hand_over(k_in_order), rig.error);
    FrameDesc frame;
    frame.camera.position = WorldPos{0.0, 20'000.0, 34'641.0};
    frame.camera.target = WorldPos{0.0, 0.0, 0.0};
    CaptureChannels channels;
    channels.color = true;
    CapturedFrame scratch;
    for (u32 f = 0; f < 3; ++f)
      REQUIRE_MESSAGE(rig.renderer.capture(frame, channels, scratch, &rig.error), rig.error);
    MESSAGE("from 40 km the held maps are resident from level " << finest(rig));
    CHECK(finest(rig) >= 1);
    is_whole(rig, "far, then near");
    CHECK(rig.scene.texture_bound_use().settles == 2);  // the first frame's, and the jump's
    CHECK(rig.scene.texture_bound_use().late == 0);
    CHECK(rig.scene.texture_bound_use().coarse_arrivals == 0);
  }
  {
    Rig rig;
    start(rig);
    CapturedFrame scratch;
    REQUIRE_MESSAGE(rig.shoot(scratch), rig.error);
    CHECK(finest(rig) == 3);  // nothing placed samples them
    admit_all(rig);
    REQUIRE_MESSAGE(rig.hand_over(k_in_order), rig.error);
    // The frame that first draws them asks the reader after it has taken what the reader had done,
    // so no level can land in it.
    REQUIRE_MESSAGE(rig.shoot(scratch), rig.error);
    CHECK(finest(rig) == 3);
    CHECK(rig.scene.texture_bound_use().promotions == 0);
    CHECK(rig.scene.texture_bound_use().coarse_arrivals >= 1);
    const u64 late = rig.scene.texture_bound_use().late;
    CHECK(late >= 1);
    // Both held maps whole, by the frames alone.
    u32 frames = 1;
    while (frames < 2000 && rig.scene.texture_bound_use().promotions < 2) {
      REQUIRE_MESSAGE(rig.shoot(scratch), rig.error);
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      ++frames;
    }
    MESSAGE("the unasked tiles were drawn coarse for up to " << frames << " frames");
    REQUIRE(frames < 2000);
    is_whole(rig, "handed over unasked");
    CHECK(rig.scene.texture_bound_use().settles == 1);  // the first frame's alone
    CHECK(rig.scene.texture_bound_use().late == late);
    CHECK(rig.scene.texture_bound_use().arrival_waits == 0);
    const u64 promotions = rig.scene.texture_bound_use().promotions;
    // Past the sixty frames an evaluation is due after: it sees the tail itself.
    for (u32 f = 0; f < 70; ++f)
      REQUIRE_MESSAGE(rig.shoot(scratch), rig.error);
    CHECK(rig.scene.texture_bound_use().evaluations >= 2);
    CHECK(rig.scene.texture_bound_use().promotions == promotions);
    is_whole(rig, "and after the bound was worked out again");
  }
  {
    Rig rig;
    start(rig);
    CapturedFrame scratch;
    REQUIRE_MESSAGE(rig.shoot(scratch), rig.error);
    admit_all(rig);
    Vector<SceneInstance> coming;
    for (u32 t = 0; t < k_tiles; ++t)
      place(t, rig.scene.mesh_room().first_mesh + rig.slot_of_tile[t], coming);
    const std::span<const SceneInstance> asked(coming.data(), coming.size());
    CHECK_FALSE(rig.renderer.textures_ready(asked));
    u32 frames = 0;
    while (frames < 2000 && !rig.renderer.textures_ready(asked)) {
      REQUIRE_MESSAGE(rig.shoot(scratch), rig.error);
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      ++frames;
    }
    MESSAGE("the tiles waited " << frames << " frames for their levels");
    REQUIRE(frames < 2000);
    CHECK(finest(rig) == 0);
    REQUIRE_MESSAGE(rig.hand_over(k_in_order), rig.error);
    is_whole(rig, "asked about first");
    CHECK(rig.scene.texture_bound_use().settles == 1);
    CHECK(rig.scene.texture_bound_use().late == 0);
    CHECK(rig.scene.texture_bound_use().coarse_arrivals == 0);
    CHECK(rig.scene.texture_bound_use().arrival_waits >= 1);
  }
}

// **The same rocks as the simplifier leaves them** (W445; texture.md, "Stage 1: the bound, built",
// item 6): some of their triangles have their UVs on a line, which holds both maps whole at 40 km
// without `renderer.textures.hit_floor`. With it they stay at the floor there: the case above needs
// one repeat in 587 m for level 1, so one in 147 m is level 3, and every rock is asked for that
// first. At 40 km a rock is under a tenth of a pixel, so its picture shows nothing: what is checked
// there is the level held, and the picture from the rig's camera, where the maps are whole.
TEST_CASE("mesh textures: with the hit floor on simplified rocks leave level 0 from far away") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const u32 look = test::k_tile_rock_textured;
  test::TempDir tmp{"engine_renderer_mesh_textures_hit_floor"};
  const Scope with("renderer.textures.hit_floor", "true");
  Rig whole;
  REQUIRE_MESSAGE(whole.build(gpu.device, describe(tmp, true, look, look), plain(), false, look),
                  whole.error);
  CapturedFrame w;
  REQUIRE_MESSAGE(whole.shoot(w), whole.error);
  const Scope on("renderer.textures.bound", "true");
  const Scope floor("renderer.textures.floor", "4");
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, describe(tmp, false, look, look), plain(), true, look),
                  rig.error);
  REQUIRE(rig.scene.texture_bound_active());
  REQUIRE(rig.scene.texture_bound_use().managed == 2);
  for (u32 t = 0; t < k_tiles; ++t) {
    PlacementMeshData built;
    REQUIRE_MESSAGE(rig.make(t, built), rig.error);
    REQUIRE(built.textures.size() == 2);
    REQUIRE(built.source.texture_least_density.size() == built.source.data.images.size());
    for (const PlacementTexture& texture : built.textures) {
      const f64 density = built.source.texture_least_density[texture.image];
      REQUIRE_MESSAGE(density > 1.0 / 147.0,
                      "rock " << t << " has " << density << " repeats a metre at the least");
    }
  }
  for (u32 t = 0; t < k_tiles; ++t)
    REQUIRE_MESSAGE(rig.admit(t, t), rig.error);
  REQUIRE_MESSAGE(rig.hand_over(k_in_order), rig.error);
  // The finest level resident of the two held maps.
  const auto finest = [&] {
    Vector<GpuScene::TextureRecord> records;
    rig.scene.texture_records(records);
    u32 top = ~0u;
    for (const GpuScene::TextureRecord& record : records)
      if (!record.admitted) top = std::min(top, record.top);
    return top;
  };
  FrameDesc frame;
  frame.camera.position = WorldPos{0.0, 20'000.0, 34'641.0};
  frame.camera.target = WorldPos{0.0, 0.0, 0.0};
  CaptureChannels channels;
  channels.color = true;
  CapturedFrame scratch;
  for (u32 f = 0; f < 3; ++f)
    REQUIRE_MESSAGE(rig.renderer.capture(frame, channels, scratch, &rig.error), rig.error);
  CHECK(finest() == 3);
  CapturedFrame last;
  REQUIRE_MESSAGE(rig.shoot(last), rig.error);
  const Difference d = compare(w, whole, last, rig);
  CHECK(d.rock_pixels > 3000);
  CHECK(d.depth == 0);
  CHECK(d.ids == 0);
  CHECK(d.color == 0);
  CHECK(finest() == 0);
  CHECK(rig.scene.texture_bound_use().late == 0);
}
