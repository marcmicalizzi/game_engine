// Meshes that come and go (docs/subsystems/renderer.md, "Meshes that come and go"; roadmap R142):
// the GPU scene's room for a tile's mesh, against the fixture rock generator (tests/support/
// tile_mesh_fixture.h), which builds a different rock for every recipe.
//
// What the cases hold: a mesh is not in the room before it is admitted and is gone after it is
// retired, in bytes; a tail may not name a slot with no mesh; a streamed scene whose rocks arrived
// one by one is the same scene read whole, pixel for pixel — depth and colour to the byte, and the
// ids once each is turned into (instance of the read, cluster of its mesh, triangle) — and is the
// same again when the rocks arrived in another order, through other slots, after a rock that came
// and went; the room's refusal is a sentence that names its bound and changes nothing; an admitted
// rock is traced like the prefix (the ray path's ids against the rasterizer's); and a room that
// moves its meshes to make a run for one (R222) draws, rasterized and traced, the words a room that
// moved none draws.
#include "../src/mesh_mover.h"
#include "../src/pending_copies.h"
#include "test_device.h"

#include <core/log/log.h>
#include <core/memory/memory.h>
#include <domain/gfx/device.h>
#include <domain/gfx/resources.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cstring>
#include <span>
#include <string>
#include <tile_mesh_fixture.h>

using namespace engine;
using namespace engine::renderer;

namespace {

constexpr u32 k_width = 320;
constexpr u32 k_height = 200;
constexpr u32 k_grid = 24;  // a rock's quads a side: 1,152 triangles, a dozen clusters and a DAG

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
    ok = true;
  }
  bool traces() const {
    return device.features().cluster_acceleration_structure && device.features().ray_query;
  }
};

// The scene's own mesh, and its one instance: a rock stretched into a slab the tiles' rocks stand
// on, large enough that the scene's bounds — what the lights and every bias scale with — are its
// own whether or not the rocks are in the load.
scene_gen::PlacementMesh slab() {
  scene_gen::PlacementMesh mesh;
  mesh.path = test::tile_rock_path(100, 100);
  mesh.name = "slab";
  mesh.recipe = test::tile_rock_recipe(100, 100, k_grid);
  return mesh;
}

scene_gen::PlacementMesh rock(u32 tile) {
  const i32 x = static_cast<i32>(tile % 2);
  const i32 z = static_cast<i32>(tile / 2);
  scene_gen::PlacementMesh mesh;
  mesh.path = test::tile_rock_path(x, z);
  mesh.name = "rock";
  mesh.recipe = test::tile_rock_recipe(x, z, k_grid);
  return mesh;
}

// Tile `tile`'s two instances of `mesh`: a function of the tile alone.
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

constexpr u32 k_tiles = 4;

// The scene's description: the slab alone (a streamed scene's load), or with every tile's rock and
// its instances (the same scene read whole).
SceneDesc describe(const test::TempDir& tmp, bool whole) {
  SceneDesc desc;
  const scene_gen::PlacementMesh base = slab();
  desc.meshes.push_back(base.path);
  desc.recipes.push_back(MeshRecipe{base.path, base.recipe});
  // A second mesh the load places nowhere, in both scenes: a scene of one mesh is not merged
  // (its clusters keep their container's order), so without it the slab's clusters would be
  // numbered one way in the streamed scene's load and another in the whole read's.
  const scene_gen::PlacementMesh spare = rock(k_tiles);
  desc.meshes.push_back(spare.path);
  desc.recipes.push_back(MeshRecipe{spare.path, spare.recipe});
  SceneInstance ground;
  ground.mesh = 0;
  ground.transform.scale = Vec3{9.0f, 0.15f, 9.0f};
  desc.instances.push_back(ground);
  if (whole) {
    for (u32 t = 0; t < k_tiles; ++t) {
      const scene_gen::PlacementMesh mesh = rock(t);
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
  // What the tail last handed over names, in the tail's order: each instance's rock.
  Vector<SceneInstance> tail;
  Vector<DynamicBlock> blocks;
  u32 slot_of_tile[k_tiles] = {~0u, ~0u, ~0u, ~0u};

  bool build(const gfx::Device& device, const SceneDesc& desc, RenderSettings settings,
             bool streamed) {
    if (!load_scene(desc, data, error)) return false;
    if (streamed) {
      // What the reader sets for a world one of whose generators hands meshes with its tiles.
      data.dynamic = true;
      data.tile_meshes = true;
    }
    resolve_settings(settings, device.features(), &data, resolved);
    if (!scene.create(device, data, resolved, &error)) return false;
    SceneRenderer::Desc rd;
    rd.width = k_width;
    rd.height = k_height;
    return renderer.create(device, scene, resolved, rd, &error);
  }

  bool admit(u32 tile, u32 slot) {
    PlacementMeshData built;
    if (!load_placement_mesh(rock(tile), data.mesh_options, built, error)) return false;
    if (!renderer.admit_mesh(scene.mesh_room().first_mesh + slot, built, &error)) return false;
    slot_of_tile[tile] = slot;
    return true;
  }

  // The tail: every tile in `order` whose rock is admitted, a block a tile keyed by it.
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
};

// A captured id as (instance of the whole read, cluster of its mesh, triangle): the whole read's
// instances are the slab and then the tiles' in tile order, which is the order every tail here is
// handed in; a streamed scene's slot is turned through the tail's own index.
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
    d.rock_pixels += named && ia[0] != k_no_id && ia[0] >= 1 ? 1u : 0u;
  }
  return d;
}

// The rock pixels of a reference picture, each block of the tail `rig` handed over counted apart
// and every one of them on screen: of the sum alone one rock could be the whole, and the picture
// would say nothing of the others.
u32 rocks_on_screen(const CapturedFrame& frame, const Rig& rig) {
  const Names names(rig);
  const u32 prefix = rig.scene.static_instance_count();
  u32 all = 0;
  for (const DynamicBlock& block : rig.blocks) {
    u32 pixels = 0;
    for (u32 p = 0; p < frame.width * frame.height; ++p) {
      u32 id[3];
      if (!names.name(&frame.ids[u64{p} * k_id_words], id) || id[0] == k_no_id) continue;
      const u32 at = id[0] - prefix - block.first;  // wraps past every count for one below
      pixels += at < block.count ? 1u : 0u;
    }
    MESSAGE("block " << block.key << " on " << pixels << " pixels");
    CHECK(pixels > 0);
    all += pixels;
  }
  return all;
}

RenderSettings plain() {
  RenderSettings settings;
  settings.shadows = ShadowMode::Off;
  settings.occlusion = false;
  return settings;
}

}  // namespace

TEST_CASE("mesh room: a mesh is not resident before it is admitted and is gone after, in bytes") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  test::TempDir tmp{"engine_renderer_mesh_room"};
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, describe(tmp, false), plain(), true), rig.error);
  const GpuScene::MeshRoom room = rig.scene.mesh_room();
  REQUIRE(room.slots != 0);
  REQUIRE(room.clusters != 0);
  CHECK(room.first_mesh == rig.data.parts.size());
  // Nothing of a rock exists yet: the room is reserved, and empty.
  GpuScene::MeshUse use = rig.scene.mesh_use();
  CHECK(use.meshes == 0);
  CHECK(use.clusters == 0);
  CHECK(use.bytes == 0);
  CHECK(use.largest_free == room.clusters);
  CHECK_FALSE(rig.scene.mesh_resident(room.first_mesh));

  // A tail may not name a slot no mesh was admitted into.
  rig.slot_of_tile[0] = 0;
  const u32 one[1] = {0};
  CHECK_FALSE(rig.hand_over(one));
  CHECK(rig.error.find("no mesh admitted") != std::string::npos);
  rig.slot_of_tile[0] = ~0u;

  PlacementMeshData built;
  REQUIRE_MESSAGE(load_placement_mesh(rock(0), rig.data.mesh_options, built, rig.error), rig.error);
  const u32 clusters = built.lod.mesh.clusters.size();
  REQUIRE(clusters > 1);
  REQUIRE_MESSAGE(rig.admit(0, 0), rig.error);
  use = rig.scene.mesh_use();
  CHECK(use.meshes == 1);
  CHECK(use.clusters == clusters);
  CHECK(use.bytes == u64{clusters} * room.cluster_bytes);
  CHECK(use.payload_bytes > 0);
  CHECK(use.payload_bytes <= use.bytes + 4096);
  CHECK(rig.scene.mesh_resident(room.first_mesh));
  CHECK(rig.scene.mesh_cluster_count(room.first_mesh) == clusters);
  MESSAGE("a rock of " << clusters << " clusters: " << use.payload_bytes << " bytes staged, "
                       << use.bytes << " reserved of the room's " << room.bytes);
  // A slot holds one mesh.
  CHECK_FALSE(rig.renderer.admit_mesh(room.first_mesh, built, &rig.error));
  CHECK(rig.scene.mesh_use().meshes == 1);

  REQUIRE_MESSAGE(rig.hand_over(one), rig.error);
  CapturedFrame with;
  REQUIRE_MESSAGE(rig.shoot(with), rig.error);
  u32 drawn = 0;
  for (u32 p = 0; p < k_width * k_height; ++p) {
    const u32 id = with.ids[u64{p} * k_id_words];
    drawn += id != k_no_id && id >= rig.scene.static_instance_count() ? 1u : 0u;
  }
  CHECK(drawn > 500);
  std::string why;
  CHECK_MESSAGE(rig.scene.validate_tables(&why), why);

  // Its tile goes, and then the mesh: the room is as it was, to the cluster.
  REQUIRE_MESSAGE(rig.hand_over({}), rig.error);
  REQUIRE(rig.renderer.retire_mesh(room.first_mesh, &rig.error));
  use = rig.scene.mesh_use();
  CHECK(use.meshes == 0);
  CHECK(use.clusters == 0);
  CHECK(use.bytes == 0);
  CHECK(use.payload_bytes == 0);
  CHECK(use.materials == 0);
  CHECK(use.largest_free == room.clusters);
  CHECK(use.admitted == 1);
  CHECK(use.retired == 1);
  CapturedFrame without;
  REQUIRE_MESSAGE(rig.shoot(without), rig.error);
  for (u32 p = 0; p < k_width * k_height; ++p) {
    const u32 id = without.ids[u64{p} * k_id_words];
    REQUIRE((id == k_no_id || id < rig.scene.static_instance_count()));
  }
}

// A declared reflectance in a scene that did not say its tiles hand one (R234's masked rule) is
// dropped from the record and said once a mesh for the scene's life, by count: a mesh that comes
// and goes and comes back, through another slot, is one line; another mesh is a second. The drop
// is the pipeline queue's off side since batch 100 turned the queue on by default (the owner,
// 2026-12-19; R402, ADR-0087 decision 6), so the case sets it off before the load: on, the first
// admission is held until the declared lines are made and nothing is dropped or said.
TEST_CASE("mesh room: a dropped reflectance is said once a mesh, not once an admission") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  struct QueueOff {
    tunables::Tunable* tunable = nullptr;
    std::string previous;
    QueueOff() : tunable(tunables::find("renderer.pipelines.queue")) {
      REQUIRE(tunable != nullptr);
      tunable->append_value(previous);
      REQUIRE(tunable->set_from_text("false"));
    }
    ~QueueOff() {
      if (tunable != nullptr) (void)tunable->set_from_text(previous);
    }
  } queue_off;
  test::TempDir tmp{"engine_renderer_mesh_room_specular"};
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, describe(tmp, false), plain(), true), rig.error);
  REQUIRE_FALSE(rig.scene.has_specular_materials());
  const GpuScene::MeshRoom room = rig.scene.mesh_room();
  REQUIRE(room.slots >= 2);
  const auto declared = [&](u32 tile, PlacementMeshData& built) {
    REQUIRE_MESSAGE(load_placement_mesh(rock(tile), rig.data.mesh_options, built, rig.error),
                    rig.error);
    REQUIRE(built.source.data.materials.size() >= 2);
    for (assets::Material& m : built.source.data.materials) {
      m.extensions |= assets::k_ext_ior;  // a declared index: packs other than the stand-in's
      m.ior = 2.0f;
    }
  };
  struct CaptureLog {
    log::RingSink sink{512};
    CaptureLog() { log::add_sink(&sink); }
    ~CaptureLog() { log::remove_sink(&sink); }
  } capture;
  PlacementMeshData first;
  declared(0, first);
  for (u32 round = 0; round < 3; ++round) {  // admitted, retired, admitted again elsewhere
    const u32 slot = room.first_mesh + round % 2;
    REQUIRE_MESSAGE(rig.renderer.admit_mesh(slot, first, &rig.error), rig.error);
    REQUIRE_MESSAGE(rig.renderer.retire_mesh(slot, &rig.error), rig.error);
  }
  PlacementMeshData second;
  declared(1, second);
  REQUIRE_MESSAGE(rig.renderer.admit_mesh(room.first_mesh, second, &rig.error), rig.error);
  u32 lines = 0;
  capture.sink.for_each(0, [&](const log::RingSink::Entry& entry) {
    lines += entry.message == "a tile's material is drawn at the stand-in's reflectance" ? 1u : 0u;
  });
  CHECK(lines == 2);
  CHECK_FALSE(rig.scene.has_specular_materials());
}

// The case below compares a streamed scene with the same scene read whole word for word, and the
// stand-in lights stand at the scene's centre and orbit at its radius: the two loads must frame
// them alike to the bit. They hold different instances — the whole read the rocks too, inside the
// slab's bounds, two tiles' of them west of the origin and so in cells below its own — and when the
// bounds were measured in a float frame at the lowest cell the instances hold (R164-3) the two
// centres rounded micrometres apart, which drew one pixel a code apart on the Titan Xp (T171).
TEST_CASE("mesh room: the scene read whole and its load alone have the same bounds to the bit") {
  test::register_tile_rocks();
  test::TempDir tmp{"engine_renderer_mesh_room_bounds"};
  SceneData whole;
  SceneData streamed;
  std::string error;
  REQUIRE_MESSAGE(load_scene(describe(tmp, true), whole, error), error);
  REQUIRE_MESSAGE(load_scene(describe(tmp, false), streamed, error), error);
  REQUIRE(whole.instances.size() > streamed.instances.size());
  CHECK(whole.center == streamed.center);
  CHECK(whole.radius == streamed.radius);
}

// ---- a range given back takes its pending copies with it (R441; src/pending_copies.h) ----

namespace {

using GeometryCopy = GpuScene::TerrainUpdate::GeometryCopy;

constexpr u32 k_stream_buffers = 9;

// The scene's buffers a mesh's or a tile's copies land in, in the order an admission stages them.
void stream_buffers(GpuScene& scene, gfx::BufferResource* (&out)[k_stream_buffers]) {
  gfx::BufferResource* const buffers[k_stream_buffers] = {
      &scene.clusters,  &scene.lods,     &scene.quantized, &scene.attributes,
      &scene.triangles, &scene.vertices, &scene.indices8,  &scene.cluster_materials,
      &scene.materials};
  for (u32 b = 0; b < k_stream_buffers; ++b)
    out[b] = buffers[b];
}

// Which of them `buffer` is, or `k_stream_buffers`.
u32 stream_of(GpuScene& scene, gfx::BufferHandle buffer) {
  gfx::BufferResource* buffers[k_stream_buffers];
  stream_buffers(scene, buffers);
  u32 b = 0;
  while (b < k_stream_buffers && buffers[b]->buffer != buffer)
    ++b;
  return b;
}

// A scene whose buffers are names alone: no device made them, and a scene with no device frees
// nothing.
void name_buffers(GpuScene& scene) {
  gfx::BufferResource* buffers[k_stream_buffers];
  stream_buffers(scene, buffers);
  for (u32 b = 0; b < k_stream_buffers; ++b)
    buffers[b]->buffer = gfx::BufferHandle{u64{b} + 1};
}

// The copies of a mesh that holds `runs`, out of `source`, stream by stream as `admit_mesh` stages
// them: its clusters are not full, so its vertices and triangles stop short of the runs it owns.
void stage(const GpuScene& scene, const GivenBack& runs, u64 source, PendingGeometry& pending) {
  u64 at = 0;
  const auto copy = [&](const gfx::BufferResource& to, u64 first, u64 count, u64 stride) {
    if (count == 0) return;
    pending.push_back(GeometryCopy{gfx::BufferHandle{source}, to.buffer,
                                   gfx::BufferCopy{at, first * stride, count * stride}});
    at += (count * stride + 15) & ~u64{15};
  };
  const u64 vertices = runs.vertices.count - runs.vertices.count / 4;
  const u64 triangles = runs.triangles.count - runs.triangles.count / 4;
  copy(scene.clusters, runs.clusters.first, runs.clusters.count, sizeof(geometry::ClusterDesc));
  copy(scene.lods, runs.clusters.first, runs.clusters.count, sizeof(geometry::ClusterLodDesc));
  copy(scene.quantized, runs.vertices.first, vertices, 3 * sizeof(u16));
  copy(scene.attributes, runs.vertices.first, vertices, sizeof(geometry::VertexAttributes));
  copy(scene.triangles, runs.triangles.first, triangles, sizeof(u32));
  copy(scene.vertices, runs.vertices.first, vertices, sizeof(Vec3));
  copy(scene.indices8, runs.triangles.first, triangles, 3);
  // A tile has neither (its material is the ground's).
  if (runs.materials.count == 0) return;
  copy(scene.cluster_materials, runs.clusters.first, runs.clusters.count, sizeof(u32));
  copy(scene.materials, runs.materials.first, runs.materials.count, sizeof(gfx::ResolveMaterial));
}

// A mesh's runs in an arena of 64 vertices and 124 triangles a cluster.
GivenBack mesh_runs(u64 cluster, u64 clusters, u64 material, u64 materials) {
  GivenBack runs;
  runs.clusters = {cluster, clusters};
  runs.vertices = {cluster * 64, clusters * 64};
  runs.triangles = {cluster * 124, clusters * 124};
  runs.materials = {material, materials};
  return runs;
}

bool same_copy(const GeometryCopy& a, const GeometryCopy& b) {
  return a.src == b.src && a.dst == b.dst && a.region.src_offset == b.region.src_offset &&
         a.region.dst_offset == b.region.dst_offset && a.region.size == b.region.size;
}

bool same_copies(const PendingGeometry& a, const PendingGeometry& b) {
  bool same = a.size() == b.size();
  for (u32 i = 0; same && i < a.size(); ++i)
    same = same_copy(a[i], b[i]);
  return same;
}

// The pairs of copies that write a byte in common.
u32 shared_bytes(const PendingGeometry& copies) {
  u32 pairs = 0;
  for (u32 i = 0; i < copies.size(); ++i) {
    for (u32 j = i + 1; j < copies.size(); ++j) {
      const gfx::BufferCopy& a = copies[i].region;
      const gfx::BufferCopy& b = copies[j].region;
      pairs += copies[i].dst == copies[j].dst && a.dst_offset < b.dst_offset + b.size &&
                       b.dst_offset < a.dst_offset + a.size
                   ? 1u
                   : 0u;
    }
  }
  return pairs;
}

// Rock `tile` on a finer grid than the tiles' own.
bool load_rock(Rig& rig, u32 tile, u32 grid, PlacementMeshData& out) {
  scene_gen::PlacementMesh mesh = rock(tile);
  mesh.recipe =
      test::tile_rock_recipe(static_cast<i32>(tile % 2), static_cast<i32>(tile / 2), grid);
  return load_placement_mesh(mesh, rig.data.mesh_options, out, rig.error);
}

}  // namespace

// No device: the list alone. Neighbours on both sides of the range, a record of the scene's own
// and one of the retired mesh's, as a texture's swap rewrites them, show what goes and what stays.
TEST_CASE("mesh room: a mesh given back before a frame leaves none of its copies pending") {
  GpuScene scene;
  name_buffers(scene);
  const GivenBack before = mesh_runs(900, 100, 60, 4);
  const GivenBack first = mesh_runs(1000, 40, 64, 3);
  const GivenBack after = mesh_runs(1040, 10, 67, 2);
  const GivenBack second = mesh_runs(1000, 24, 64, 2);
  const u64 record = sizeof(gfx::ResolveMaterial);
  const auto rewrite = [&](u64 material, PendingGeometry& list) {
    list.push_back(GeometryCopy{gfx::BufferHandle{100}, scene.materials.buffer,
                                gfx::BufferCopy{0, material * record, record}});
  };
  PendingGeometry pending;
  stage(scene, before, 100, pending);
  rewrite(65, pending);  // the first mesh's second record, ahead of its own copies
  stage(scene, first, 100, pending);
  rewrite(5, pending);  // the scene's own
  stage(scene, after, 101, pending);
  PendingGeometry kept;
  stage(scene, before, 100, kept);
  rewrite(5, kept);
  stage(scene, after, 101, kept);

  const GeometryCopy* const storage = pending.data();
  CHECK(drop_pending_copies(pending, scene, first) == 10);
  CHECK(same_copies(pending, kept));
  // The next mesh in the same place, from another staging buffer: its copies alone land there.
  stage(scene, second, 102, pending);
  stage(scene, second, 102, kept);
  CHECK(same_copies(pending, kept));
  CHECK(shared_bytes(pending) == 0);
  CHECK(pending.data() == storage);  // edited in place
  // What the drop is for: the same walk without it writes every stream of the second mesh twice.
  PendingGeometry undropped;
  stage(scene, first, 100, undropped);
  stage(scene, second, 102, undropped);
  CHECK(shared_bytes(undropped) == k_stream_buffers);

  // A range nothing waits for, and an empty list.
  CHECK(drop_pending_copies(pending, scene, mesh_runs(2000, 8, 80, 1)) == 0);
  CHECK(same_copies(pending, kept));
  PendingGeometry none;
  CHECK(drop_pending_copies(none, scene, first) == 0);
}

// No device: a terrain ring's slot, whose clusters are the slot's and whose vertices and triangles
// are wherever its arenas had room.
TEST_CASE("mesh room: a terrain slot given back before a frame leaves none of its copies pending") {
  struct Run {
    u64 offset = 0;
    u64 count = 0;
  };
  struct Slot {
    Run vertices;
    Run triangles;
    u32 clusters = 0;
  };
  struct Ring {
    u32 first_cluster = 500;
    u32 clusters_per_slot = 16;
    Slot slots[3];
  } ring;
  ring.slots[0] = Slot{Run{7000, 300}, Run{9000, 500}, 9};
  ring.slots[1] = Slot{Run{7300, 280}, Run{8400, 600}, 11};
  ring.slots[2] = Slot{Run{6000, 310}, Run{9500, 510}, 16};
  GpuScene scene;
  name_buffers(scene);
  const auto runs = [&](u32 s) {
    GivenBack out;
    out.clusters = {u64{ring.first_cluster} + u64{s} * ring.clusters_per_slot,
                    ring.slots[s].clusters};
    out.vertices = {ring.slots[s].vertices.offset, ring.slots[s].vertices.count};
    out.triangles = {ring.slots[s].triangles.offset, ring.slots[s].triangles.count};
    return out;
  };
  PendingGeometry pending;
  for (u32 s = 0; s < 3; ++s)
    stage(scene, runs(s), 100, pending);
  PendingGeometry kept;
  stage(scene, runs(0), 100, kept);
  stage(scene, runs(2), 100, kept);
  CHECK(drop_chunk_copies(pending, scene, ring, 1) == 7);
  CHECK(same_copies(pending, kept));
}

// The scene's own list, read as the frame would take it: a larger mesh admitted and retired, and
// another in its place, hand over what the other alone hands over. The list and not a picture: a
// device that carries copies out as they were recorded draws the right one with the stale copies
// still in it. A tile's slot is held the same way in terrain_tiles_gpu_tests.cpp.
TEST_CASE("mesh room: what a frame is handed after a mesh came and went is the next mesh's alone") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  test::TempDir tmp{"engine_renderer_mesh_room_pending"};
  Rig walked;
  REQUIRE_MESSAGE(walked.build(gpu.device, describe(tmp, false), plain(), true), walked.error);
  Rig alone;
  REQUIRE_MESSAGE(alone.build(gpu.device, describe(tmp, false), plain(), true), alone.error);
  PlacementMeshData first;
  REQUIRE_MESSAGE(load_rock(walked, 1, 2 * k_grid, first), walked.error);
  const u32 slot = walked.scene.mesh_room().first_mesh;
  REQUIRE(slot == alone.scene.mesh_room().first_mesh);
  REQUIRE_MESSAGE(walked.renderer.admit_mesh(slot, first, &walked.error), walked.error);
  REQUIRE_MESSAGE(walked.renderer.retire_mesh(slot, &walked.error), walked.error);
  REQUIRE_MESSAGE(walked.admit(0, 0), walked.error);
  REQUIRE_MESSAGE(alone.admit(0, 0), alone.error);
  REQUIRE(first.lod.mesh.clusters.size() > walked.scene.mesh_cluster_count(slot));
  // Taken as `record_frame` takes it. No frame is recorded after this: the scenes go.
  GpuScene::TerrainUpdate a;
  GpuScene::TerrainUpdate b;
  walked.scene.terrain_prepare(0, a);
  alone.scene.terrain_prepare(0, b);
  for (GpuScene::TerrainUpdate* update : {&a, &b}) {
    for (gfx::BufferResource& staging : update->retire)
      gfx::destroy_buffer(gpu.device, staging);
    update->retire.clear();
  }
  CHECK(shared_bytes(a.geometry) == 0);
  REQUIRE(b.geometry.size() > 0);
  REQUIRE(a.geometry.size() == b.geometry.size());
  for (u32 i = 0; i < a.geometry.size(); ++i) {
    const u32 stream = stream_of(walked.scene, a.geometry[i].dst);
    CHECK(stream < k_stream_buffers);
    CHECK(stream == stream_of(alone.scene, b.geometry[i].dst));
    CHECK(a.geometry[i].region.dst_offset == b.geometry[i].region.dst_offset);
    CHECK(a.geometry[i].region.size == b.geometry[i].region.size);
  }
}

TEST_CASE(
    "mesh room: a streamed scene is the scene read whole, whatever order its meshes came in") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  test::TempDir tmp{"engine_renderer_mesh_room_whole"};
  Rig whole;
  REQUIRE_MESSAGE(whole.build(gpu.device, describe(tmp, true), plain(), false), whole.error);
  Rig first;  // the rocks in tile order, into the slots in order
  REQUIRE_MESSAGE(first.build(gpu.device, describe(tmp, false), plain(), true), first.error);
  Rig second;  // another walk to the same place
  REQUIRE_MESSAGE(second.build(gpu.device, describe(tmp, false), plain(), true), second.error);
  const u32 in_order[k_tiles] = {0, 1, 2, 3};

  for (u32 t = 0; t < k_tiles; ++t)
    REQUIRE_MESSAGE(first.admit(t, t), first.error);
  REQUIRE_MESSAGE(first.hand_over(in_order), first.error);

  // The other walk: tile 3 first, drawn; then tile 1 comes and goes and its room is taken by tile
  // 0's rock; tiles 2 and 1 last, into whatever is free — other slots, other runs of the arena.
  CapturedFrame scratch;
  const u32 only3[1] = {3};
  REQUIRE_MESSAGE(second.admit(3, 2), second.error);
  REQUIRE_MESSAGE(second.hand_over(only3), second.error);
  REQUIRE_MESSAGE(second.shoot(scratch), second.error);
  REQUIRE_MESSAGE(second.admit(1, 0), second.error);
  const u32 three_one[2] = {1, 3};
  REQUIRE_MESSAGE(second.hand_over(three_one), second.error);
  REQUIRE_MESSAGE(second.shoot(scratch), second.error);
  REQUIRE_MESSAGE(second.hand_over(only3), second.error);
  REQUIRE(second.renderer.retire_mesh(second.scene.mesh_room().first_mesh + 0, &second.error));
  REQUIRE_MESSAGE(second.admit(0, 0), second.error);
  REQUIRE_MESSAGE(second.admit(2, 5), second.error);
  REQUIRE_MESSAGE(second.admit(1, 1), second.error);
  REQUIRE_MESSAGE(second.hand_over(in_order), second.error);
  // The two walks hold their rocks in different places.
  CHECK(
      first.scene.mesh_first_cluster(first.scene.mesh_room().first_mesh + first.slot_of_tile[3]) !=
      second.scene.mesh_first_cluster(second.scene.mesh_room().first_mesh +
                                      second.slot_of_tile[3]));

  CapturedFrame w;
  CapturedFrame a;
  CapturedFrame b;
  REQUIRE_MESSAGE(whole.shoot(w), whole.error);
  REQUIRE_MESSAGE(first.shoot(a), first.error);
  REQUIRE_MESSAGE(second.shoot(b), second.error);
  const Difference streamed = compare(w, whole, a, first);
  MESSAGE("read whole against streamed: " << streamed.depth << " depths, " << streamed.color
                                          << " colours, " << streamed.ids << " ids over "
                                          << streamed.rock_pixels << " rock pixels");
  CHECK(streamed.rock_pixels > 4000);
  CHECK(streamed.depth == 0);
  CHECK(streamed.color == 0);
  CHECK(streamed.ids == 0);
  const Difference walks = compare(a, first, b, second);
  MESSAGE("one walk against the other: " << walks.depth << " depths, " << walks.color
                                         << " colours, " << walks.ids << " ids");
  CHECK(walks.depth == 0);
  CHECK(walks.color == 0);
  CHECK(walks.ids == 0);
  std::string why;
  CHECK_MESSAGE(first.scene.validate_tables(&why), why);
  CHECK_MESSAGE(second.scene.validate_tables(&why), why);
}

TEST_CASE("mesh room: the room's refusal names its bound and changes nothing") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  struct Restore {
    ~Restore() {
      (void)tunables::apply_overrides("renderer.meshes.budget_mib=256");
      (void)tunables::apply_overrides("renderer.meshes.max_clusters=4096");
    }
  } restore;
  test::TempDir tmp{"engine_renderer_mesh_room_budget"};
  {
    // A megabyte holds a few rocks and no more.
    REQUIRE(tunables::apply_overrides("renderer.meshes.budget_mib=1"));
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, describe(tmp, false), plain(), true), rig.error);
    const GpuScene::MeshRoom room = rig.scene.mesh_room();
    CHECK(room.bytes <= (u64{1} << 20) + u64{room.slots} * 64 +
                            u64{room.materials} * sizeof(gfx::ResolveMaterial));
    PlacementMeshData built;
    REQUIRE_MESSAGE(load_placement_mesh(rock(0), rig.data.mesh_options, built, rig.error),
                    rig.error);
    const u32 clusters = built.lod.mesh.clusters.size();
    const u32 fit = room.clusters / clusters;
    REQUIRE(fit >= 1);
    REQUIRE(fit + 1 < room.slots);
    for (u32 s = 0; s < fit; ++s) {
      CHECK(rig.scene.mesh_fits(clusters, GpuScene::mesh_materials(built)));
      REQUIRE_MESSAGE(rig.renderer.admit_mesh(room.first_mesh + s, built, &rig.error), rig.error);
    }
    const GpuScene::MeshUse full = rig.scene.mesh_use();
    CHECK(full.meshes == fit);
    CHECK_FALSE(rig.scene.mesh_fits(clusters, GpuScene::mesh_materials(built)));
    std::string refused;
    CHECK_FALSE(rig.renderer.admit_mesh(room.first_mesh + fit, built, &refused));
    MESSAGE("refused: " << refused);
    CHECK(refused.find("renderer.meshes.budget_mib") != std::string::npos);
    const GpuScene::MeshUse after = rig.scene.mesh_use();
    CHECK(after.meshes == full.meshes);
    CHECK(after.clusters == full.clusters);
    CHECK(after.materials == full.materials);
    CHECK_FALSE(rig.scene.mesh_resident(room.first_mesh + fit));
    // One goes, and the refused one has room.
    REQUIRE(rig.renderer.retire_mesh(room.first_mesh, &rig.error));
    CHECK_MESSAGE(rig.renderer.admit_mesh(room.first_mesh + fit, built, &refused), refused);
  }
  {
    // A mesh past the most one may have is refused by name, whatever is free.
    REQUIRE(tunables::apply_overrides("renderer.meshes.budget_mib=256"));
    REQUIRE(tunables::apply_overrides("renderer.meshes.max_clusters=2"));
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, describe(tmp, false), plain(), true), rig.error);
    PlacementMeshData built;
    REQUIRE_MESSAGE(load_placement_mesh(rock(1), rig.data.mesh_options, built, rig.error),
                    rig.error);
    std::string refused;
    CHECK_FALSE(rig.renderer.admit_mesh(rig.scene.mesh_room().first_mesh, built, &refused));
    CHECK(refused.find("renderer.meshes.max_clusters") != std::string::npos);
    CHECK(rig.scene.mesh_use().meshes == 0);
  }
  {
    // R218: what other meshes being built again reserve is held to the room's free total, never to
    // the limit one mesh has. An empty room whose meshes may each be one rock takes a rock beside
    // three rocks' reservations, and refuses one beside reservations of every free cluster.
    REQUIRE(tunables::apply_overrides("renderer.meshes.max_clusters=4096"));
    PlacementMeshData built;
    {
      Rig rig;  // the rock's clusters, under the scene's own options
      REQUIRE_MESSAGE(rig.build(gpu.device, describe(tmp, false), plain(), true), rig.error);
      REQUIRE_MESSAGE(load_placement_mesh(rock(2), rig.data.mesh_options, built, rig.error),
                      rig.error);
    }
    const u32 clusters = built.lod.mesh.clusters.size();
    const u32 materials = GpuScene::mesh_materials(built);
    REQUIRE(tunables::apply_overrides("renderer.meshes.max_clusters=" + std::to_string(clusters)));
    Rig one;
    REQUIRE_MESSAGE(one.build(gpu.device, describe(tmp, false), plain(), true), one.error);
    const GpuScene::MeshRoom room = one.scene.mesh_room();
    REQUIRE(room.max_clusters == clusters);
    REQUIRE(room.clusters > 4 * clusters);
    CHECK(one.scene.mesh_fits(clusters, materials, 3u * clusters, 3u * materials));
    CHECK_FALSE(one.scene.mesh_fits(clusters, materials, room.clusters - clusters + 1, 0));
    CHECK_FALSE(one.scene.mesh_fits(clusters, materials, 0, room.materials - materials + 1));
    // Resident meshes count too: with one in, the same reservations of every other free cluster.
    REQUIRE_MESSAGE(one.renderer.admit_mesh(room.first_mesh, built, &one.error), one.error);
    CHECK(one.scene.mesh_fits(clusters, materials, room.clusters - 2 * clusters, 0));
    CHECK_FALSE(one.scene.mesh_fits(clusters, materials, room.clusters - 2 * clusters + 1, 0));
  }
  {
    // A scene none of whose generators hands a mesh with a tile reserves nothing, and says so.
    Rig rig;
    SceneDesc desc = describe(tmp, false);
    REQUIRE(load_scene(desc, rig.data, rig.error));
    rig.data.dynamic = true;
    resolve_settings(plain(), gpu.device.features(), &rig.data, rig.resolved);
    REQUIRE_MESSAGE(rig.scene.create(gpu.device, rig.data, rig.resolved, &rig.error), rig.error);
    CHECK(rig.scene.mesh_room().slots == 0);
    CHECK(rig.scene.mesh_room().bytes == 0);
    PlacementMeshData built;
    REQUIRE_MESSAGE(load_placement_mesh(rock(1), rig.data.mesh_options, built, rig.error),
                    rig.error);
    std::string refused;
    CHECK_FALSE(rig.scene.admit_mesh(rig.data.parts.size(), built, &refused));
    CHECK(refused.find("no room") != std::string::npos);
  }
}

// ---- the arena compacts (R222; renderer.md, "The arena compacts") ----

namespace {

// A smaller rock, placed nowhere: what the fragmented room below is made of.
scene_gen::PlacementMesh filler() {
  scene_gen::PlacementMesh mesh;
  mesh.path = test::tile_rock_path(200, 200);
  mesh.name = "filler";
  mesh.recipe = test::tile_rock_recipe(200, 200, 16);
  return mesh;
}

struct CompactRestore {
  ~CompactRestore() {
    (void)tunables::apply_overrides("renderer.meshes.budget_mib=256");
    (void)tunables::apply_overrides("renderer.meshes.compact_clusters=0");
    (void)tunables::apply_overrides("renderer.meshes.slots=4096");
  }
};

// **A room whose free clusters would hold tile 3's rock and whose longest run would not.** A
// filler before, between and after the rocks of tiles 0, 1 and 2, then rocks and fillers until the
// arena takes neither; the three tiles drawn, so every table set of the frames in flight holds the
// places their rocks have now; and the four fillers retired. `guest` is tile 3's rock.
void fragment(Rig& rig, PlacementMeshData& guest) {
  const GpuScene::MeshRoom room = rig.scene.mesh_room();
  PlacementMeshData small;
  REQUIRE_MESSAGE(load_placement_mesh(filler(), rig.data.mesh_options, small, rig.error),
                  rig.error);
  REQUIRE_MESSAGE(load_placement_mesh(rock(3), rig.data.mesh_options, guest, rig.error), rig.error);
  const u32 small_clusters = small.lod.mesh.clusters.size();
  const u32 guest_clusters = guest.lod.mesh.clusters.size();
  MESSAGE("a rock of " << guest_clusters << " clusters, a filler of " << small_clusters
                       << ", an arena of " << room.clusters);
  REQUIRE(small_clusters < guest_clusters);
  REQUIRE(4 * small_clusters >= guest_clusters);
  // Slots 0 to 2 are the tiles', 3 the guest's, 4 to 7 the fillers that go, 8 and up what stays.
  for (u32 t = 0; t < 3; ++t) {
    REQUIRE_MESSAGE(rig.renderer.admit_mesh(room.first_mesh + 4 + t, small, &rig.error), rig.error);
    REQUIRE_MESSAGE(rig.admit(t, t), rig.error);
  }
  REQUIRE_MESSAGE(rig.renderer.admit_mesh(room.first_mesh + 7, small, &rig.error), rig.error);
  u32 slot = 8;
  for (const PlacementMeshData* data : {&guest, &small}) {
    while (rig.scene.mesh_fits(data->lod.mesh.clusters.size(), GpuScene::mesh_materials(*data))) {
      REQUIRE(slot < room.slots);
      REQUIRE_MESSAGE(rig.renderer.admit_mesh(room.first_mesh + slot, *data, &rig.error),
                      rig.error);
      ++slot;
    }
  }
  const u32 three[3] = {0, 1, 2};
  REQUIRE_MESSAGE(rig.hand_over(three), rig.error);
  CapturedFrame frame;
  for (u32 f = 0; f < 3; ++f)
    REQUIRE_MESSAGE(rig.shoot(frame), rig.error);
  for (u32 s = 4; s < 8; ++s)
    REQUIRE_MESSAGE(rig.renderer.retire_mesh(room.first_mesh + s, &rig.error), rig.error);
  const GpuScene::MeshUse use = rig.scene.mesh_use();
  REQUIRE(use.largest_free < guest_clusters);
  REQUIRE(use.clusters + guest_clusters <= room.clusters);
  REQUIRE_FALSE(rig.scene.mesh_fits(guest_clusters, GpuScene::mesh_materials(guest)));
}

// The room makes the guest its run, a frame between two answers of `moving`; the guest goes in,
// before that run's last copies are recorded; and every frame after is the picture of a room that
// was never fragmented and never moved: depth, colour and ids to the word, ids by the cluster of
// their mesh (`Names`), which is the pair a visibility id names. `bound` 0: one rock's clusters, so
// a plan of two takes two frames.
void moved_room_draws_the_same(const gfx::Device& device, const test::TempDir& tmp,
                               const RenderSettings& settings, u32 bound) {
  const u32 all[k_tiles] = {0, 1, 2, 3};
  Rig still;  // the switch off, the default room, every rock where it was admitted
  REQUIRE_MESSAGE(still.build(device, describe(tmp, false), settings, true), still.error);
  REQUIRE(still.scene.mesh_mover() == nullptr);
  for (u32 t = 0; t < k_tiles; ++t)
    REQUIRE_MESSAGE(still.admit(t, t), still.error);
  REQUIRE_MESSAGE(still.hand_over(all), still.error);
  CapturedFrame want;
  REQUIRE_MESSAGE(still.shoot(want), still.error);
  const u32 seen = rocks_on_screen(want, still);  // the four tiles', the three that move among them

  if (bound == 0) {
    for (u32 t = 0; t < k_tiles; ++t) {
      bound =
          std::max(bound, still.scene.mesh_cluster_count(still.scene.mesh_room().first_mesh + t));
    }
  }
  REQUIRE(tunables::apply_overrides("renderer.meshes.budget_mib=2"));
  REQUIRE(tunables::apply_overrides("renderer.meshes.compact_clusters=" + std::to_string(bound)));
  Rig moved;
  REQUIRE_MESSAGE(moved.build(device, describe(tmp, false), settings, true), moved.error);
  REQUIRE(moved.scene.mesh_mover() != nullptr);
  const GpuScene::MeshRoom room = moved.scene.mesh_room();
  // The scratch is inside the budget.
  CHECK(room.bytes <=
        (u64{2} << 20) + u64{room.slots} * 64 + u64{room.materials} * sizeof(gfx::ResolveMaterial));
  PlacementMeshData guest;
  fragment(moved, guest);
  u32 before[3];
  for (u32 t = 0; t < 3; ++t)
    before[t] = moved.scene.mesh_first_cluster(room.first_mesh + t);
  const u32 clusters = guest.lod.mesh.clusters.size();
  const u32 materials = GpuScene::mesh_materials(guest);
  CapturedFrame got;
  MeshRun run = MeshRun::none;
  u32 rounds = 0;
  u64 allocations = 0;  // the questions' own, the planning ones among them
  u64 device_buffers = 0;
  for (; rounds < 8; ++rounds) {
    const u64 allocations_before = mem::allocations_on_thread();
    const u64 buffers_before = gfx::buffers_created_on_thread();
    run = moved.renderer.make_mesh_run(clusters, materials, 0, 0);
    allocations += mem::allocations_on_thread() - allocations_before;
    device_buffers += gfx::buffers_created_on_thread() - buffers_before;
    if (run != MeshRun::moving) break;
    // A frame of three tiles, some of whose rocks have moved and some not.
    REQUIRE_MESSAGE(moved.shoot(got), moved.error);
    std::string why;
    CHECK_MESSAGE(moved.scene.validate_tables(&why), why);
  }
  REQUIRE(run == MeshRun::made);
  const MeshMoveStats& stats = moved.scene.mesh_moves();
  MESSAGE(stats.meshes << " meshes of " << stats.clusters << " clusters moved in " << stats.plans
                       << " plans, " << rounds << " frames between them; " << stats.instances
                       << " instances written again; " << allocations << " allocations and "
                       << device_buffers << " device buffers in the questions");
  // Every answer `moving` that did not wait made a plan, and the last, `made`, made one too. The
  // rocks in the way are three at most, each no longer than the bound, so no more than two frames
  // stand between the plans: the loop's eight is only a stop.
  CHECK(stats.waited == 0);
  CHECK(stats.plans == rounds + 1);
  CHECK(rounds <= 2);
  CHECK(stats.clusters <= u64{bound} * stats.plans);
  // A moved rock a tile draws has its instance written again, whatever the bound on clusters.
  CHECK(stats.instances > 0);
  // The lists had their room at the load: a plan is between two frames, and takes nothing.
  CHECK(allocations == 0);
  CHECK(device_buffers == 0);
  CHECK(moved.scene.mesh_fits(clusters, materials));
  // A drawn rock moved, by less than its own length: the copy no one pass can make.
  u32 slid = 0;
  for (u32 t = 0; t < 3; ++t) {
    const u32 now = moved.scene.mesh_first_cluster(room.first_mesh + t);
    CHECK(now <= before[t]);
    if (now < before[t] && now + moved.scene.mesh_cluster_count(room.first_mesh + t) > before[t])
      ++slid;
  }
  REQUIRE(slid > 0);

  REQUIRE_MESSAGE(moved.admit(3, 3), moved.error);
  REQUIRE_MESSAGE(moved.hand_over(all), moved.error);
  // Four frames: every table set is flipped to, and the last draw with nothing staged.
  for (u32 f = 0; f < 4; ++f) {
    REQUIRE_MESSAGE(moved.shoot(got), moved.error);
    const Difference d = compare(want, still, got, moved);
    MESSAGE("frame " << f << " after the move: " << d.depth << " depths, " << d.color
                     << " colours, " << d.ids << " ids over " << d.rock_pixels << " rock pixels");
    CHECK(d.rock_pixels > 4000);
    CHECK(d.rock_pixels == seen);
    CHECK(d.depth == 0);
    CHECK(d.color == 0);
    CHECK(d.ids == 0);
  }
  std::string why;
  CHECK_MESSAGE(moved.scene.validate_tables(&why), why);
}

}  // namespace

TEST_CASE("mesh room: a moved mesh draws the words it drew, and the room holds what it refused") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const CompactRestore restore;
  test::TempDir tmp{"engine_renderer_mesh_room_compact"};
  moved_room_draws_the_same(gpu.device, tmp, plain(), 0);
}

TEST_CASE("mesh room: a moved mesh is traced as it was, and casts as it did") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  if (!gpu.traces()) {
    MESSAGE(gpu.device.adapter().name << " has no cluster acceleration structures; skipped");
    return;
  }
  const CompactRestore restore;
  test::TempDir tmp{"engine_renderer_mesh_room_compact_rt"};
  RenderSettings traced;
  traced.raster = RasterMode::RayTrace;
  traced.shadows = ShadowMode::RayTraced;
  traced.shadow_casters = true;
  traced.occlusion = false;
  moved_room_draws_the_same(gpu.device, tmp, traced, 4096);  // every rock of a plan at once
}

// The default: no mover, the arena the budget always held, and a question that only counts.
TEST_CASE("mesh room: with the compaction off nothing moves and the arena is the whole budget") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const CompactRestore restore;
  test::TempDir tmp{"engine_renderer_mesh_room_compact_off"};
  REQUIRE(tunables::apply_overrides("renderer.meshes.budget_mib=2"));
  REQUIRE(tunables::apply_overrides("renderer.meshes.compact_clusters=0"));
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, describe(tmp, false), plain(), true), rig.error);
  const GpuScene::MeshRoom room = rig.scene.mesh_room();
  CHECK(rig.scene.mesh_mover() == nullptr);
  CHECK(room.clusters == (u64{2} << 20) / room.cluster_bytes);
  PlacementMeshData guest;
  fragment(rig, guest);
  const u32 clusters = guest.lod.mesh.clusters.size();
  const u32 materials = GpuScene::mesh_materials(guest);
  const u32 first = rig.scene.mesh_first_cluster(room.first_mesh);
  CHECK(rig.renderer.make_mesh_run(clusters, materials, 0, 0) == MeshRun::none);
  CHECK(rig.scene.mesh_first_cluster(room.first_mesh) == first);
  CHECK_FALSE(rig.scene.mesh_fits(clusters, materials));
  // Why it was refused is counted, and each reason apart.
  CHECK(rig.scene.mesh_moves().refused_run == 1);
  CHECK(rig.scene.mesh_moves().refused_clusters == 0);
  CHECK(rig.renderer.make_mesh_run(clusters, materials, room.clusters, 0) == MeshRun::none);
  CHECK(rig.scene.mesh_moves().refused_clusters == 1);
  CHECK(rig.scene.mesh_moves().refused_run == 1);
  CHECK(rig.scene.mesh_moves().plans == 0);
}

// What a place holds, by kind (renderer.md, "What a place holds"): the scratch is in the room's
// bytes and in none of the geometry buffers, so it counts with the tiles and is not taken from the
// load's geometry. Few slots, so that the room's materials, which those buffers do not hold either,
// leave the load's own bytes above zero: at zero the count is clamped and would say nothing.
TEST_CASE("mesh room: the compaction's scratch is counted with the tiles and not the geometry") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const CompactRestore restore;
  test::TempDir tmp{"engine_renderer_mesh_room_compact_place"};
  REQUIRE(tunables::apply_overrides("renderer.meshes.budget_mib=1"));
  REQUIRE(tunables::apply_overrides("renderer.meshes.slots=16"));
  REQUIRE(tunables::apply_overrides("renderer.meshes.compact_clusters=64"));
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, describe(tmp, false), plain(), true), rig.error);
  const GpuScene& s = rig.scene;
  REQUIRE(s.mesh_mover() != nullptr);
  const u64 scratch = s.mesh_mover()->scratch.size;
  const u64 arenas = s.mesh_room().bytes + s.terrain_ring_bytes();
  REQUIRE(scratch > 0);
  REQUIRE(arenas > scratch);
  const u64 buffers = s.clusters.size + s.quantized.size + s.vertices.size + s.triangles.size +
                      s.lods.size + s.attributes.size + s.meshes.size;
  REQUIRE(buffers > arenas - scratch);
  const PlaceBytes place = s.place_bytes();
  CHECK(place.geometry == buffers - (arenas - scratch));
  CHECK(place.tiles >= arenas);
}

// ---- a mesh retired, one slid and one admitted between two frames (R222 over R441) ----

namespace {

// The rocks of the gap, by mesh slot of the room. The arena holds them in the order `edge`, `post`,
// `a`, `b`, `filler`, and fillers behind until it takes no more; the edge and the post are fillers.
constexpr u32 k_gap_a = 0;
constexpr u32 k_gap_b = 1;
constexpr u32 k_gap_filler = 2;
constexpr u32 k_gap_edge = 3;
constexpr u32 k_gap_post = 4;

struct GapRocks {
  PlacementMeshData a;       // retired in the gap
  PlacementMeshData b;       // slid, onto the run `a` had
  PlacementMeshData c;       // admitted, behind `b` and over where `b` was
  PlacementMeshData early;   // admitted into `a`'s run before the room is asked for one
  PlacementMeshData filler;  // retired with `a`, and what fills the arena
};

u32 clusters_of(const PlacementMeshData& data) { return data.lod.mesh.clusters.size(); }

bool load_gap_rocks(const SceneData& data, GapRocks& out, std::string& error) {
  const auto load = [&](u32 tile, u32 grid, PlacementMeshData& into) {
    scene_gen::PlacementMesh mesh = rock(tile);
    mesh.recipe =
        test::tile_rock_recipe(static_cast<i32>(tile % 2), static_cast<i32>(tile / 2), grid);
    return load_placement_mesh(mesh, data.mesh_options, into, error);
  };
  return load(0, k_grid, out.a) && load(1, 28, out.b) && load(2, 28, out.c) &&
         load(2, 20, out.early) &&
         load_placement_mesh(filler(), data.mesh_options, out.filler, error);
}

// What the gap needs of the rocks' lengths, by name: a case whose rocks do not have it is empty.
void require_gap_lengths(const GapRocks& r) {
  const u32 a = clusters_of(r.a);
  const u32 b = clusters_of(r.b);
  const u32 c = clusters_of(r.c);
  const u32 early = clusters_of(r.early);
  const u32 small = clusters_of(r.filler);
  MESSAGE("clusters: a " << a << ", b " << b << ", c " << c << ", early " << early << ", a filler "
                         << small);
  REQUIRE(b > a);           // slid by less than its length: over its own old place
  REQUIRE(c > a);           // neither hole holds c,
  REQUIRE(c > small);       // nor what is left behind the last filler,
  REQUIRE(c <= a + small);  // and the two together do
  REQUIRE(early > small);   // past the edge's hole,
  REQUIRE(early <= a);      // and into a's
}

// The rocks into an empty room, in the arena's order, and fillers until it takes no more. The
// slots taken are the first so many.
u32 lay_out_gap(Rig& rig, const GapRocks& r) {
  const u32 first_mesh = rig.scene.mesh_room().first_mesh;
  const auto admit = [&](u32 slot, const PlacementMeshData& data) {
    REQUIRE_MESSAGE(rig.renderer.admit_mesh(first_mesh + slot, data, &rig.error), rig.error);
  };
  admit(k_gap_edge, r.filler);
  admit(k_gap_post, r.filler);
  admit(k_gap_a, r.a);
  admit(k_gap_b, r.b);
  admit(k_gap_filler, r.filler);
  u32 slots = 5;
  while (rig.scene.mesh_fits(clusters_of(r.filler), GpuScene::mesh_materials(r.filler))) {
    REQUIRE(slots < rig.scene.mesh_room().slots);
    admit(slots++, r.filler);
  }
  REQUIRE(rig.scene.mesh_first_cluster(first_mesh + k_gap_b) ==
          rig.scene.mesh_first_cluster(first_mesh + k_gap_a) + clusters_of(r.a));
  REQUIRE(rig.scene.mesh_first_cluster(first_mesh + k_gap_filler) ==
          rig.scene.mesh_first_cluster(first_mesh + k_gap_b) + clusters_of(r.b));
  return slots;
}

ClusterRun run_of(const Rig& rig, u32 slot) {
  const u32 mesh = rig.scene.mesh_room().first_mesh + slot;
  return ClusterRun{rig.scene.mesh_first_cluster(mesh), rig.scene.mesh_cluster_count(mesh)};
}

bool overlap(const ClusterRun& a, const ClusterRun& b) {
  return a.first < b.first + b.count && b.first < a.first + a.count;
}

// The pairs of resident meshes, of the first `slots`, that share a cluster of the arena.
u32 shared_runs(const Rig& rig, u32 slots) {
  u32 shared = 0;
  for (u32 s = 0; s < slots; ++s)
    for (u32 o = s + 1; o < slots; ++o)
      shared += overlap(run_of(rig, s), run_of(rig, o)) ? 1u : 0u;
  return shared;
}

// The copies staged since the last call, as `record_frame` takes them, and no frame recorded.
void take_copies(Rig& rig, const gfx::Device& device, GpuScene::TerrainUpdate& out) {
  rig.scene.terrain_prepare(0, out);
  for (gfx::BufferResource& staging : out.retire)
    gfx::destroy_buffer(device, staging);
  out.retire.clear();
}

// Every mesh out of the room, with nothing staged for it.
void empty_room(Rig& rig, const gfx::Device& device, u32 slots) {
  const GpuScene::MeshRoom room = rig.scene.mesh_room();
  for (u32 s = 0; s < slots; ++s) {
    if (rig.scene.mesh_resident(room.first_mesh + s))
      REQUIRE_MESSAGE(rig.renderer.retire_mesh(room.first_mesh + s, &rig.error), rig.error);
  }
  GpuScene::TerrainUpdate dropped;
  take_copies(rig, device, dropped);
  REQUIRE(rig.scene.mesh_use().largest_free == room.clusters);
}

// Bytes that are not the mesh's own once a frame's copies have landed.
struct Astray {
  u64 slid = 0;      // of the run the slid mesh has now, in every stream
  u64 admitted = 0;  // of what the admitted mesh staged, read where the mesh is now
};

// **The frame's copies carried out on the host**: a byte for each the arena's streams hold on the
// card, whose value is the mesh it belongs to. The gather, the scatter and the admission's upload
// in the frame's order, or with `upload_first` in the other one. What the scene says of each mesh
// is where it was when the last frame drew it (`slid_from`; the admitted mesh was nowhere) and
// where it is now.
Astray replay(const GpuScene& scene, const ClusterRun& slid_from, const ClusterRun& slid_to,
              const ClusterRun& admitted_to, const PendingGeometry& uploads, bool upload_first) {
  constexpr u8 k_slid = 1;
  constexpr u8 k_admitted = 2;
  const MeshMover& mover = *scene.mesh_mover();
  const MeshMover::Batch& batch = mover.handed;
  const u64 arena = scene.mesh_room().clusters;
  const u64 arena_first = mover.streams[0].base / sizeof(geometry::ClusterLodDesc);
  // The streams a move carries through the scratch, and the descriptors behind them.
  struct Side {
    gfx::BufferHandle buffer;
    u64 base = 0;
    u64 stride = 0;
    Vector<u8> bytes;
  };
  Side sides[MeshMover::k_streams + 1];
  const u32 descriptors = mover.stream_count;
  for (u32 s = 0; s < mover.stream_count; ++s) {
    sides[s].buffer = mover.streams[s].buffer;
    sides[s].base = mover.streams[s].base;
    sides[s].stride = mover.streams[s].stride;
  }
  sides[descriptors].buffer = mover.clusters;
  sides[descriptors].base = arena_first * sizeof(geometry::ClusterDesc);
  sides[descriptors].stride = sizeof(geometry::ClusterDesc);
  for (u32 s = 0; s <= descriptors; ++s) {
    Side& side = sides[s];
    side.bytes.resize(static_cast<u32>(arena * side.stride), u8{0});
    std::memset(side.bytes.data() + (slid_from.first - arena_first) * side.stride, k_slid,
                static_cast<usize>(slid_from.count * side.stride));
  }
  Vector<u8> scratch(static_cast<u32>(mover.scratch.size), u8{0});

  // A region of `side` as bytes of the host, and inside the arena.
  const auto at = [](Side& side, u64 offset, u64 size) {
    REQUIRE(offset >= side.base);
    REQUIRE(offset - side.base + size <= side.bytes.size());
    return side.bytes.data() + (offset - side.base);
  };
  const auto move = [&] {
    for (u32 s = 0; s < mover.stream_count; ++s) {
      for (const gfx::BufferCopy& c : batch.gather[s]) {
        REQUIRE(c.dst_offset + c.size <= scratch.size());
        std::memcpy(scratch.data() + c.dst_offset, at(sides[s], c.src_offset, c.size),
                    static_cast<usize>(c.size));
      }
    }
    for (u32 s = 0; s < mover.stream_count; ++s) {
      for (const gfx::BufferCopy& c : batch.scatter[s]) {
        REQUIRE(c.src_offset + c.size <= scratch.size());
        std::memcpy(at(sides[s], c.dst_offset, c.size), scratch.data() + c.src_offset,
                    static_cast<usize>(c.size));
      }
    }
    for (const gfx::BufferCopy& c : batch.clusters)  // patched and staged by the CPU
      std::memset(at(sides[descriptors], c.dst_offset, c.size), k_slid, static_cast<usize>(c.size));
  };
  const auto side_of = [&](gfx::BufferHandle buffer) {
    u32 s = 0;
    while (s <= descriptors && sides[s].buffer != buffer)
      ++s;
    return s;  // past the descriptors: the materials, which no move carries
  };
  const auto upload = [&] {
    for (const GeometryCopy& c : uploads) {
      const u32 s = side_of(c.dst);
      if (s > descriptors) continue;
      std::memset(at(sides[s], c.region.dst_offset, c.region.size), k_admitted,
                  static_cast<usize>(c.region.size));
    }
  };
  if (upload_first) {
    upload();
    move();
  } else {
    move();
    upload();
  }

  Astray astray;
  const auto count = [](const u8* bytes, u64 size, u8 tag) {
    u64 others = 0;
    for (u64 b = 0; b < size; ++b)
      others += bytes[b] != tag ? 1u : 0u;
    return others;
  };
  if (slid_to.count != 0) {
    for (u32 s = 0; s <= descriptors; ++s) {
      Side& side = sides[s];
      const u64 size = slid_to.count * side.stride;
      astray.slid += count(at(side, side.base + (slid_to.first - arena_first) * side.stride, size),
                           size, k_slid);
    }
  }
  // Where the admission's run began when it staged: a move planned since would have taken it on.
  u64 staged_first = 0;
  for (const GeometryCopy& c : uploads) {
    if (side_of(c.dst) == descriptors)
      staged_first = c.region.dst_offset / sizeof(geometry::ClusterDesc);
  }
  for (const GeometryCopy& c : uploads) {
    const u32 s = side_of(c.dst);
    if (s > descriptors) continue;
    Side& side = sides[s];
    const u64 now =
        c.region.dst_offset - staged_first * side.stride + admitted_to.first * side.stride;
    astray.admitted += count(at(side, now, c.region.size), c.region.size, k_admitted);
  }
  return astray;
}

// **The lists.** A room that records no frame, whose copies are taken as a frame takes them: what
// it hands over for a gap, and what that leaves in the arena when it is carried out in the order
// the frame records it, and in the other order, which has to be wrong or the case shows nothing.
void gap_hands_over(const gfx::Device& device, const test::TempDir& tmp) {
  REQUIRE(tunables::apply_overrides("renderer.meshes.budget_mib=2"));
  REQUIRE(tunables::apply_overrides("renderer.meshes.compact_clusters=4096"));
  Rig rig;
  REQUIRE_MESSAGE(rig.build(device, describe(tmp, false), plain(), true), rig.error);
  GapRocks rocks;
  REQUIRE_MESSAGE(load_gap_rocks(rig.data, rocks, rig.error), rig.error);
  require_gap_lengths(rocks);
  const u32 first_mesh = rig.scene.mesh_room().first_mesh;
  const u32 a = clusters_of(rocks.a);
  const u32 b = clusters_of(rocks.b);
  const u32 c = clusters_of(rocks.c);
  const u32 early = clusters_of(rocks.early);
  const u32 small = clusters_of(rocks.filler);
  const u32 materials = GpuScene::mesh_materials(rocks.c);
  REQUIRE(rig.scene.mesh_mover() != nullptr);
  const MeshMover& mover = *rig.scene.mesh_mover();
  REQUIRE(mover.bound >= small + early + b);  // one plan is never cut short here
  const MeshMoveStats& stats = rig.scene.mesh_moves();
  // The rooms' rocks in, and their copies taken: twice, since the staging ring gives a frame's
  // share back when the frame after it takes its own.
  const auto lay_out = [&] {
    const u32 slots = lay_out_gap(rig, rocks);
    GpuScene::TerrainUpdate landed;
    take_copies(rig, device, landed);
    take_copies(rig, device, landed);
    return slots;
  };
  const auto retire = [&](u32 slot) {
    REQUIRE_MESSAGE(rig.renderer.retire_mesh(first_mesh + slot, &rig.error), rig.error);
  };
  const auto admit = [&](u32 slot, const PlacementMeshData& data) {
    REQUIRE_MESSAGE(rig.renderer.admit_mesh(first_mesh + slot, data, &rig.error), rig.error);
  };

  {
    INFO("a retired, b slid, c admitted");
    const u32 slots = lay_out();
    const ClusterRun hole = run_of(rig, k_gap_a);
    const ClusterRun was = run_of(rig, k_gap_b);
    retire(k_gap_a);
    retire(k_gap_filler);
    REQUIRE_FALSE(rig.scene.mesh_fits(c, materials));
    const MeshMoveStats before = stats;
    const u64 staged_unmoved = rig.scene.mesh_use().staged_bytes;
    REQUIRE(rig.renderer.make_mesh_run(c, materials, 0, 0) == MeshRun::made);
    REQUIRE(stats.plans - before.plans == 1);
    REQUIRE(stats.meshes - before.meshes == 1);
    CHECK(stats.clusters - before.clusters == b);
    // The room's own count has the slide's patched descriptors, before anything is admitted.
    const u64 staged_before = rig.scene.mesh_use().staged_bytes;
    CHECK(staged_before - staged_unmoved == b * sizeof(geometry::ClusterDesc));
    admit(k_gap_a, rocks.c);
    const u64 staged_c = rig.scene.mesh_use().staged_bytes - staged_before;
    const ClusterRun slid = run_of(rig, k_gap_b);
    const ClusterRun admitted = run_of(rig, k_gap_a);
    REQUIRE(slid.first == hole.first);
    REQUIRE(slid.count == was.count);
    REQUIRE(admitted.first == slid.first + slid.count);
    REQUIRE(overlap(slid, was));      // over its own old place, which one copy cannot do
    REQUIRE(overlap(admitted, was));  // and c over it too, or the order would not matter
    CHECK(shared_runs(rig, slots) == 0);

    GpuScene::TerrainUpdate frame;
    take_copies(rig, device, frame);
    const MeshMover::Batch& batch = mover.handed;
    // b alone, whole: a region a stream out of its old run, one into its new, one of descriptors.
    REQUIRE(mover.stream_count >= 5);
    const u64 arena_first = mover.streams[0].base / sizeof(geometry::ClusterLodDesc);
    for (u32 s = 0; s < mover.stream_count; ++s) {
      CAPTURE(s);
      const MeshMover::Stream& stream = mover.streams[s];
      REQUIRE(batch.gather[s].size() == 1);
      REQUIRE(batch.scatter[s].size() == 1);
      CHECK(batch.gather[s][0].src_offset ==
            stream.base + (was.first - arena_first) * stream.stride);
      CHECK(batch.gather[s][0].dst_offset == batch.scatter[s][0].src_offset);
      CHECK(batch.scatter[s][0].dst_offset ==
            stream.base + (slid.first - arena_first) * stream.stride);
      CHECK(batch.gather[s][0].size == b * stream.stride);
      CHECK(batch.scatter[s][0].size == b * stream.stride);
    }
    REQUIRE(batch.clusters.size() == 1);
    CHECK(batch.clusters[0].dst_offset == slid.first * sizeof(geometry::ClusterDesc));
    CHECK(batch.clusters[0].size == b * sizeof(geometry::ClusterDesc));
    REQUIRE(frame.geometry.size() > 0);
    CHECK(shared_bytes(frame.geometry) == 0);
    // **What the frame says it uploads**: c's streams, each staged from a multiple of sixteen, and
    // b's patched descriptors, the one part of a slide that comes from the host.
    u64 admission_bytes = 0;
    for (const GeometryCopy& copy : frame.geometry)
      admission_bytes += (copy.region.size + 15) & ~u64{15};
    CHECK(admission_bytes == staged_c);
    CHECK(frame.geometry_bytes == admission_bytes + b * sizeof(geometry::ClusterDesc));

    const Astray right = replay(rig.scene, was, slid, admitted, frame.geometry, false);
    CHECK(right.slid == 0);
    CHECK(right.admitted == 0);
    const Astray wrong = replay(rig.scene, was, slid, admitted, frame.geometry, true);
    MESSAGE("with the upload first " << wrong.slid << " bytes of b's run are not b's");
    REQUIRE(wrong.slid > 0);
    empty_room(rig, device, slots);
  }
  {
    INFO("a retired, b slid and then retired itself, c admitted where b had gone");
    const u32 slots = lay_out();
    const ClusterRun was = run_of(rig, k_gap_b);
    retire(k_gap_a);
    retire(k_gap_filler);
    REQUIRE(rig.renderer.make_mesh_run(c, materials, 0, 0) == MeshRun::made);
    const ClusterRun slid = run_of(rig, k_gap_b);
    REQUIRE(slid.first < was.first);
    retire(k_gap_b);
    admit(k_gap_a, rocks.c);
    const ClusterRun admitted = run_of(rig, k_gap_a);
    REQUIRE(admitted.first == slid.first);
    CHECK(shared_runs(rig, slots) == 0);
    GpuScene::TerrainUpdate frame;
    take_copies(rig, device, frame);
    // The slide's copies go with nothing (R441's list is the upload's): they land first.
    REQUIRE_FALSE(mover.handed.empty());
    CHECK(replay(rig.scene, was, ClusterRun{}, admitted, frame.geometry, false).admitted == 0);
    REQUIRE(replay(rig.scene, was, ClusterRun{}, admitted, frame.geometry, true).admitted > 0);
    empty_room(rig, device, slots);
  }
  {
    // A mesh admitted before the question: its bytes are not on the card until the frame, so no
    // plan may read them. The run asked for is one only a plan that moves it would make.
    INFO("a retired, a mesh admitted into its run, and then the room asked for one");
    const u32 slots = lay_out();
    const ClusterRun hole = run_of(rig, k_gap_a);
    const ClusterRun was = run_of(rig, k_gap_b);
    retire(k_gap_edge);
    retire(k_gap_a);
    retire(k_gap_filler);
    admit(k_gap_a, rocks.early);
    REQUIRE(run_of(rig, k_gap_a).first == hole.first);
    const u32 wanted = small + (a - early) + small;
    const MeshMoveStats before = stats;
    CHECK(rig.renderer.make_mesh_run(wanted, materials, 0, 0) == MeshRun::moving);
    CHECK(stats.plans == before.plans);
    CHECK(stats.waited - before.waited == 1);
    CHECK(run_of(rig, k_gap_a).first == hole.first);
    CHECK(shared_runs(rig, slots) == 0);
    GpuScene::TerrainUpdate frame;
    take_copies(rig, device, frame);
    const Astray astray =
        replay(rig.scene, was, run_of(rig, k_gap_b), run_of(rig, k_gap_a), frame.geometry, false);
    CHECK(astray.slid == 0);
    CHECK(astray.admitted == 0);
    // Once a frame has taken its copies it moves like any other: the post, it and b.
    const u64 plans = stats.plans;
    const u64 meshes = stats.meshes;
    CHECK(rig.renderer.make_mesh_run(wanted, materials, 0, 0) == MeshRun::made);
    CHECK(stats.plans - plans == 1);
    CHECK(stats.meshes - meshes == 3);
    CHECK(shared_runs(rig, slots) == 0);
    empty_room(rig, device, slots);
  }
}

// **The picture.** `a` and `b` drawn, then the gap, then four frames of `b` and `c`: a room that
// was never full and never moved a mesh draws the same depth, colour and ids.
void gap_draws_the_same(const gfx::Device& device, const test::TempDir& tmp,
                        const RenderSettings& settings) {
  // Tile 1's rock is b and tile 2's is c, wherever each room has them.
  const auto admit = [](Rig& rig, u32 tile, u32 slot, const PlacementMeshData& data) {
    REQUIRE_MESSAGE(
        rig.renderer.admit_mesh(rig.scene.mesh_room().first_mesh + slot, data, &rig.error),
        rig.error);
    rig.slot_of_tile[tile] = slot;
  };
  const u32 after[2] = {1, 2};
  REQUIRE(tunables::apply_overrides("renderer.meshes.budget_mib=256"));
  REQUIRE(tunables::apply_overrides("renderer.meshes.compact_clusters=0"));
  Rig still;
  REQUIRE_MESSAGE(still.build(device, describe(tmp, false), settings, true), still.error);
  REQUIRE(still.scene.mesh_mover() == nullptr);
  GapRocks rocks;
  REQUIRE_MESSAGE(load_gap_rocks(still.data, rocks, still.error), still.error);
  require_gap_lengths(rocks);
  admit(still, 1, 1, rocks.b);
  admit(still, 2, 2, rocks.c);
  REQUIRE_MESSAGE(still.hand_over(after), still.error);
  CapturedFrame want;
  REQUIRE_MESSAGE(still.shoot(want), still.error);
  const u32 seen = rocks_on_screen(want, still);  // b, the slid one, and c, the admitted

  REQUIRE(tunables::apply_overrides("renderer.meshes.budget_mib=2"));
  REQUIRE(tunables::apply_overrides("renderer.meshes.compact_clusters=4096"));
  Rig moved;
  REQUIRE_MESSAGE(moved.build(device, describe(tmp, false), settings, true), moved.error);
  REQUIRE(moved.scene.mesh_mover() != nullptr);
  const u32 first_mesh = moved.scene.mesh_room().first_mesh;
  const u32 clusters = clusters_of(rocks.c);
  const u32 materials = GpuScene::mesh_materials(rocks.c);
  REQUIRE(moved.scene.mesh_mover()->bound >= clusters_of(rocks.b));
  const u32 slots = lay_out_gap(moved, rocks);
  moved.slot_of_tile[0] = k_gap_a;
  moved.slot_of_tile[1] = k_gap_b;
  const u32 before[2] = {0, 1};
  REQUIRE_MESSAGE(moved.hand_over(before), moved.error);
  CapturedFrame got;
  for (u32 f = 0; f < 3; ++f)
    REQUIRE_MESSAGE(moved.shoot(got), moved.error);

  // The gap: no frame from here until the tail names c.
  const ClusterRun hole = run_of(moved, k_gap_a);
  const ClusterRun was = run_of(moved, k_gap_b);
  const u32 without_a[1] = {1};
  REQUIRE_MESSAGE(moved.hand_over(without_a), moved.error);
  REQUIRE_MESSAGE(moved.renderer.retire_mesh(first_mesh + k_gap_a, &moved.error), moved.error);
  REQUIRE_MESSAGE(moved.renderer.retire_mesh(first_mesh + k_gap_filler, &moved.error), moved.error);
  REQUIRE_FALSE(moved.scene.mesh_fits(clusters, materials));
  // One question answered `made`: no frame stands between two plans here, so there are no rounds to
  // hold as `moved_room_draws_the_same` holds them.
  REQUIRE(moved.renderer.make_mesh_run(clusters, materials, 0, 0) == MeshRun::made);
  const MeshMoveStats& stats = moved.scene.mesh_moves();
  REQUIRE(stats.plans == 1);
  REQUIRE(stats.meshes == 1);
  // Tile 1's two, whose pairs name b's clusters. Left unmarked they show in the colours alone: the
  // cull takes a cluster from the mesh's record, and only the resolve reads the pair table.
  CHECK(stats.instances == 2);
  admit(moved, 2, k_gap_a, rocks.c);
  REQUIRE_MESSAGE(moved.hand_over(after), moved.error);
  REQUIRE(run_of(moved, k_gap_b).first == hole.first);
  REQUIRE(overlap(run_of(moved, k_gap_b), was));
  REQUIRE(overlap(run_of(moved, k_gap_a), was));
  CHECK(shared_runs(moved, slots) == 0);

  // Four frames: every table set is flipped to, and the last draw with nothing staged.
  for (u32 f = 0; f < 4; ++f) {
    REQUIRE_MESSAGE(moved.shoot(got), moved.error);
    const Difference d = compare(want, still, got, moved);
    MESSAGE("frame " << f << " after the gap: " << d.depth << " depths, " << d.color << " colours, "
                     << d.ids << " ids over " << d.rock_pixels << " rock pixels");
    CHECK(d.rock_pixels > 2000);
    CHECK(d.rock_pixels == seen);
    CHECK(d.depth == 0);
    CHECK(d.color == 0);
    CHECK(d.ids == 0);
  }
  std::string why;
  CHECK_MESSAGE(moved.scene.validate_tables(&why), why);
}

}  // namespace

// No device: that the rocks of the case below are of the lengths it needs, and what the plan says
// of the two gaps, the second with a copy waiting and without one. **It is the plan's cover and not
// the slide's**: with the copies, the patched offsets, the free runs or the marked instances wrong
// it stays green, and those are the device case's alone.
TEST_CASE("mesh room: the rocks of a gap with a slide in it leave the one window it needs") {
  test::register_tile_rocks();
  test::TempDir tmp{"engine_renderer_mesh_room_gap_lengths"};
  SceneData data;
  std::string error;
  REQUIRE_MESSAGE(load_scene(describe(tmp, false), data, error), error);
  GapRocks rocks;
  REQUIRE_MESSAGE(load_gap_rocks(data, rocks, error), error);
  require_gap_lengths(rocks);
  const u64 a = clusters_of(rocks.a);
  const u64 b = clusters_of(rocks.b);
  const u64 c = clusters_of(rocks.c);
  const u64 early = clusters_of(rocks.early);
  const u64 small = clusters_of(rocks.filler);
  constexpr u64 k_arena = 1000;
  constexpr u64 k_bound = k_arena / 8;
  REQUIRE(small + early + b <= k_bound);
  const u64 at_a = 2 * small;
  const u64 at_b = at_a + a;
  const u64 at_rest = at_b + b + small;
  // What stays behind the filler that goes, until less than a filler is free.
  Vector<MeshPlace> residents;
  const auto rest = [&] {
    u32 slot = 5;
    for (u64 at = at_rest; at + small <= k_arena; at += small)
      residents.push_back(MeshPlace{slot++, at, small});
  };
  const auto plan = [&](std::span<const ClusterRun> written, u64 wanted, Vector<MeshMove>& moves) {
    return plan_mesh_moves(ClusterRun{0, k_arena},
                           std::span<const MeshPlace>(residents.data(), residents.size()), written,
                           wanted, k_bound, moves);
  };
  Vector<MeshMove> moves;
  moves.reserve(16);
  residents.push_back(MeshPlace{k_gap_edge, 0, small});
  residents.push_back(MeshPlace{k_gap_post, small, small});
  residents.push_back(MeshPlace{k_gap_b, at_b, b});
  rest();
  REQUIRE(plan({}, c, moves) == MeshRun::made);
  REQUIRE(moves.size() == 1);
  CHECK(moves[0].slot == k_gap_b);
  CHECK(moves[0].from == at_b);
  CHECK(moves[0].to == at_a);

  residents.clear();
  residents.push_back(MeshPlace{k_gap_post, small, small});
  residents.push_back(MeshPlace{k_gap_a, at_a, early});
  residents.push_back(MeshPlace{k_gap_b, at_b, b});
  rest();
  const u64 wanted = small + (a - early) + small;
  const ClusterRun written[1] = {ClusterRun{at_a, early}};
  CHECK(plan(written, wanted, moves) == MeshRun::none);
  CHECK(moves.size() == 0);
  REQUIRE(plan({}, wanted, moves) == MeshRun::made);
  CHECK(moves.size() == 3);  // the waiting copy is what stands in its way
}

// **Everything that can happen to the arena between two frames, in one gap**: a mesh goes, its
// neighbour is slid onto its run, and another comes in where the neighbour was. The slide's copies
// and the admission's are in two passes that write the same bytes, so the picture rests on their
// order, which is the order `SceneRenderer::record_frame` adds them in. First the lists, replayed
// on the host in both orders; then the picture, rasterized and traced.
//
// Not shown here: a missing barrier. A device that carries copies out as they were recorded draws
// the right picture without one, and a capture waits for its frame, so none is in flight beside it.
TEST_CASE("mesh room: a mesh retired, one slid and one admitted between two frames") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const CompactRestore restore;
  test::TempDir tmp{"engine_renderer_mesh_room_gap"};
  gap_hands_over(gpu.device, tmp);
  gap_draws_the_same(gpu.device, tmp, plain());
  if (!gpu.traces()) {
    MESSAGE(gpu.device.adapter().name << " has no cluster acceleration structures; raster alone");
    return;
  }
  RenderSettings traced;
  traced.raster = RasterMode::RayTrace;
  traced.shadows = ShadowMode::RayTraced;
  traced.shadow_casters = true;
  traced.occlusion = false;
  gap_draws_the_same(gpu.device, tmp, traced);
}

TEST_CASE("mesh room: an admitted mesh is traced like the prefix") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  if (!gpu.traces()) {
    MESSAGE(gpu.device.adapter().name << " has no cluster acceleration structures; skipped");
    return;
  }
  test::TempDir tmp{"engine_renderer_mesh_room_rt"};
  RenderSettings raster;
  raster.raster = RasterMode::Hardware;
  raster.shadows = ShadowMode::RayTraced;
  raster.shadow_casters = true;
  raster.occlusion = false;
  RenderSettings traced = raster;
  traced.raster = RasterMode::RayTrace;
  Rig r;
  REQUIRE_MESSAGE(r.build(gpu.device, describe(tmp, false), raster, true), r.error);
  Rig t;
  REQUIRE_MESSAGE(t.build(gpu.device, describe(tmp, false), traced, true), t.error);
  REQUIRE(r.resolved.rt_chain);
  REQUIRE(t.resolved.ray_path);
  const u32 in_order[k_tiles] = {0, 1, 2, 3};
  for (Rig* rig : {&r, &t}) {
    for (u32 tile = 0; tile < k_tiles; ++tile)
      REQUIRE_MESSAGE(rig->admit(tile, tile), rig->error);
    REQUIRE_MESSAGE(rig->hand_over(in_order), rig->error);
  }
  CapturedFrame rs;
  CapturedFrame ts;
  REQUIRE_MESSAGE(r.shoot(rs), r.error);
  REQUIRE_MESSAGE(t.shoot(ts), t.error);
  // The ray path's cut over the admitted rocks is the rasterizer's, held as the streamed tail's
  // is (streamed_tail_tests.cpp): where both hit a rock, the same instance and cluster; coverage
  // within 1 % of the rocks' pixels and triangles within 2 %, which is what a ray and a rasterized
  // edge disagree about on any mesh.
  u32 pixels = 0;
  u32 coverage = 0;
  u32 words = 0;
  u32 triangles = 0;
  const u32 prefix = r.scene.static_instance_count();
  for (u32 p = 0; p < k_width * k_height; ++p) {
    const u32* ri = &rs.ids[u64{p} * k_id_words];
    const u32* ti = &ts.ids[u64{p} * k_id_words];
    const bool r_rock = ri[0] != k_no_id && ri[0] >= prefix;
    const bool t_rock = ti[0] != k_no_id && ti[0] >= prefix;
    if (!r_rock && !t_rock) continue;
    ++pixels;
    if (r_rock != t_rock) {
      ++coverage;
    } else if (ri[0] != ti[0] || ri[1] != ti[1]) {
      ++words;
    } else if (ri[2] != ti[2]) {
      ++triangles;
    }
  }
  MESSAGE("admitted rocks traced against rasterized over "
          << pixels << " pixels: " << coverage << " coverage, " << words << " instance or cluster, "
          << triangles << " triangle differences");
  CHECK(pixels > 4000);
  CHECK(words == 0);
  CHECK(static_cast<f64>(coverage) < 0.01 * static_cast<f64>(pixels));
  CHECK(static_cast<f64>(triangles) < 0.02 * static_cast<f64>(pixels));
  // And they cast: with traced shadows on, some of the slab is darker than the slab alone.
  Rig bare;
  REQUIRE_MESSAGE(bare.build(gpu.device, describe(tmp, false), raster, true), bare.error);
  CapturedFrame ground;
  REQUIRE_MESSAGE(bare.shoot(ground), bare.error);
  u32 darker = 0;
  for (u32 p = 0; p < k_width * k_height; ++p) {
    const u32 id = rs.ids[u64{p} * k_id_words];
    if (id == k_no_id || id >= prefix) continue;
    const u32 with = rs.color[u64{p} * 4] + rs.color[u64{p} * 4 + 1] + rs.color[u64{p} * 4 + 2];
    const u32 without =
        ground.color[u64{p} * 4] + ground.color[u64{p} * 4 + 1] + ground.color[u64{p} * 4 + 2];
    darker += with + 30 < without ? 1u : 0u;
  }
  MESSAGE("shadowed slab pixels: " << darker);
  CHECK(darker > 20);
}
