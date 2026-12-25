// Instances added and removed between frames (GpuScene::set_dynamic_instances,
// SceneRenderer::set_dynamic_instances; docs/subsystems/renderer.md, "Instances that come and go").
//
// The contract a streamed world relies on: a scene loaded with a prefix of instances and given a
// tail of more between frames draws **exactly** what a scene loaded with the prefix and the tail
// from the start draws — the same ids, the same depths, the same colours — through every change:
// a tail added, grown past the per-pair buffers so they are made again (twice), shrunk, and taken
// away. The ids can be the same because a tail handed over as one block follows the prefix in both
// scenes, so every (instance, cluster) pair has the same number in both. Occlusion culling is on,
// so the flags that survive a change (and the ones that do not) are exercised; they may cost a
// frame of culling, never a pixel. The CPU half — the pair cap and the placement — needs no device.
//
// **A tail handed over tile by tile** (`DynamicBlock`) puts each tile in a block of its own, which
// is wherever the layout found room: arrivals, departures that leave holes, a hole reused, a tile
// rewritten in place, a compaction asked for and one the holes bring on, and the same changes on
// consecutive frames none of which is waited for. Depth and colour are still compared word for word
// with the loaded scene; the ids are compared once each instance slot is turned into its place in
// the tail (`GpuScene::tail_indices`), which is the loaded scene's numbering. The layout's own
// arithmetic is `tile_layout_tests.cpp`'s.
#include "test_device.h"

#include <core/math/math.h>
#include <core/memory/memory.h>
#include <core/profiling/startup_trace.h>
#include <domain/anim/skeleton.h>
#include <domain/geometry/cluster.h>
#include <domain/geometry/cluster_lod.h>
#include <domain/geometry/stress_mesh.h>
#include <domain/gfx/commands.h>
#include <domain/gfx/device.h>
#include <domain/gfx/dispatch.h>
#include <domain/gfx/frame.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/resources.h>
#include <domain/gfx/shader_library.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/view_set.h>

#include <doctest/doctest.h>

#include <cmath>
#include <cstring>
#include <shaders/pair_expand.spv.h>
#include <span>
#include <string>

using namespace engine;
using namespace engine::renderer;

namespace {

struct Gpu {
  gfx::Device device;
  std::string why;
  bool ok = false;
  Gpu() {
    std::string error;
    // ENGINE_GFX_TEST_DEVICE runs the case as a weaker card (test_device.h, T153): a forced
    // profile that yields no device fails the case rather than skipping it.
    if (!device.create(renderer_test::device_options(), &error)) {
      why = "no Vulkan device: " + error;
      if (!renderer_test::device_profile().empty()) {
        FAIL_CHECK("ENGINE_GFX_TEST_DEVICE=" << renderer_test::device_profile() << ": " << why);
      }
      return;
    }
    if (!device.features().buffer_int64_atomics) {
      why = std::string(device.adapter().name) + " has no 64-bit buffer atomics";
      return;
    }
    ok = true;
  }
};

struct MeshSource {
  Vector<Vec3> positions;
  Vector<Vec3> normals;
  Vector<u32> indices;
};

void add_face(MeshSource& m, Vec3 origin, Vec3 du, Vec3 dv, u32 n) {
  const Vec3 normal = normalize(cross(du, dv));
  const u32 base = m.positions.size();
  for (u32 j = 0; j <= n; ++j) {
    for (u32 i = 0; i <= n; ++i) {
      const f32 s = static_cast<f32>(i) / static_cast<f32>(n);
      const f32 t = static_cast<f32>(j) / static_cast<f32>(n);
      m.positions.push_back(origin + du * s + dv * t);
      m.normals.push_back(normal);
    }
  }
  for (u32 j = 0; j < n; ++j) {
    for (u32 i = 0; i < n; ++i) {
      const u32 a = base + j * (n + 1) + i;
      const u32 quad[6] = {a, a + 1, a + n + 2, a, a + n + 2, a + n + 1};
      for (const u32 q : quad)
        m.indices.push_back(q);
    }
  }
}

// A cube of half-size 1, each face 8 x 8 quads: 768 triangles, a handful of leaf clusters.
MeshSource box_mesh() {
  MeshSource m;
  constexpr u32 n = 8;
  const Vec3 x{2.0f, 0.0f, 0.0f};
  const Vec3 y{0.0f, 2.0f, 0.0f};
  const Vec3 z{0.0f, 0.0f, 2.0f};
  add_face(m, Vec3{1.0f, -1.0f, -1.0f}, y, z, n);
  add_face(m, Vec3{-1.0f, -1.0f, -1.0f}, z, y, n);
  add_face(m, Vec3{-1.0f, 1.0f, -1.0f}, z, x, n);
  add_face(m, Vec3{-1.0f, -1.0f, -1.0f}, x, z, n);
  add_face(m, Vec3{-1.0f, -1.0f, 1.0f}, x, y, n);
  add_face(m, Vec3{-1.0f, -1.0f, -1.0f}, y, x, n);
  return m;
}

// A flat square of side 2 facing up: the ground.
MeshSource sheet_mesh() {
  MeshSource m;
  add_face(m, Vec3{-1.0f, 0.0f, -1.0f}, Vec3{0.0f, 0.0f, 2.0f}, Vec3{2.0f, 0.0f, 0.0f}, 16);
  return m;
}

// The LOD builder's leaves as roots, so every threshold draws the same cut
// (visibility_tie_tests.cpp explains the construction): the comparison is about which instances
// exist, not about LOD.
bool leaves_as_roots(const MeshSource& source, geometry::ClusterLodMesh& out, std::string& error) {
  geometry::AttributeSource attributes;
  attributes.normals = std::span<const Vec3>(source.normals.data(), source.normals.size());
  if (!geometry::build_cluster_lod(
          std::span<const Vec3>(source.positions.data(), source.positions.size()),
          std::span<const u32>(source.indices.data(), source.indices.size()),
          geometry::ClusterLodOptions{}, out, &error, attributes)) {
    return false;
  }
  const u32 leaves = out.level_cluster_counts[0];
  out.mesh.clusters.resize(leaves);
  out.lod.resize(leaves);
  for (u32 c = 0; c < leaves; ++c) {
    geometry::ClusterLodDesc& lod = out.lod[c];
    lod.parent = lod.own;
    lod.own_error = 0.0f;
    lod.parent_error = geometry::k_lod_terminal_error;
    lod.group = c;
  }
  out.level_cluster_counts.resize(1);
  out.group_count = leaves;
  return true;
}

SceneInstance placed(u32 mesh, Vec3 at, f32 scale, f32 yaw = 0.0f) {
  SceneInstance instance;
  instance.mesh = mesh;
  instance.transform.position = at;
  instance.transform.rotation = quat_from_axis_angle(Vec3{0.0f, 1.0f, 0.0f}, yaw);
  instance.transform.scale = Vec3{scale, scale, scale};
  return instance;
}

// Two meshes (the box, then the ground) and `instances` placed through `make_instance`, the
// placement a tail gets too. `dynamic` marks the scene as one that takes a tail.
bool make_scene(std::span<const SceneInstance> instances, bool dynamic, SceneData& out,
                std::string& error) {
  geometry::ClusterLodMesh parts[2];
  if (!leaves_as_roots(box_mesh(), parts[0], error)) return false;
  if (!leaves_as_roots(sheet_mesh(), parts[1], error)) return false;
  if (!geometry::merge_cluster_meshes(std::span<const geometry::ClusterLodMesh>(parts, 2), out.lod,
                                      out.parts, &error)) {
    return false;
  }
  for (u32 m = 0; m < 2; ++m) {
    SourceMesh source;
    source.part_material.push_back(-1);
    source.part_of_cluster.resize(out.parts[m].cluster_count, 0u);
    out.sources.push_back(std::move(source));
    out.mesh_fit.push_back(Mat4::identity());
  }
  for (const SceneInstance& source : instances) {
    gfx::InstanceDesc instance;
    std::string why;
    if (!make_instance(out, source, out.pair_count, instance, &why)) {
      error = why;
      return false;
    }
    out.pair_count += out.parts[source.mesh].cluster_count;
    out.instances.push_back(instance);
  }
  out.dynamic = dynamic;
  update_scene_bounds(out);
  // Every scene of the comparison frames the same box: the bounds are the prefix's only in the
  // dynamic one, and the lights scale with them (FrameLighting), so they are pinned.
  out.center = WorldPos{};
  out.radius = 14.0f;
  return true;
}

constexpr u32 k_width = 200;
constexpr u32 k_height = 150;

struct Rig {
  SceneData data;
  ResolvedSettings resolved;
  GpuScene scene;
  SceneRenderer renderer;
  std::string error;
  bool tinted = false;         // the scene declared a tint (R261)
  Vector<InstanceTint> tints;  // and its streamed instances', by their places in the whole read

  bool build(const gfx::Device& device, std::span<const SceneInstance> instances, bool dynamic,
             const RenderSettings& settings, u32 frames_in_flight = 2) {
    data.tinted = tinted;
    data.tail_tints = tints;
    if (!make_scene(instances, dynamic, data, error)) return false;
    resolve_settings(settings, device.features(), &data, resolved);
    if (!scene.create(device, data, resolved, &error)) return false;
    SceneRenderer::Desc rd;
    rd.width = k_width;
    rd.height = k_height;
    rd.frames_in_flight = frames_in_flight;
    return renderer.create(device, scene, resolved, rd, &error);
  }
};

FrameDesc frame_at(Vec3 eye) {
  FrameDesc frame;
  frame.camera.position = absolute(WorldPos::origin(), eye);
  frame.camera.target = absolute(WorldPos::origin(), Vec3{0.0f, 0.0f, 0.0f});
  return frame;
}

const Vec3 k_eye{0.0f, 11.0f, 16.0f};

struct Difference {
  u32 ids = 0;
  u32 depth = 0;
  u32 color = 0;
};

Difference compare(const CapturedFrame& a, const CapturedFrame& b) {
  Difference d;
  const u32 pixels = a.width * a.height;
  for (u32 p = 0; p < pixels; ++p) {
    bool id = false;
    for (u32 w = 0; w < k_id_words; ++w)
      id = id || a.ids[u64{p} * k_id_words + w] != b.ids[u64{p} * k_id_words + w];
    d.ids += id ? 1u : 0u;
    d.depth += a.depth[p] != b.depth[p] ? 1u : 0u;
    bool colour = false;
    for (u32 c = 0; c < 4; ++c)
      colour = colour || a.color[u64{p} * 4 + c] != b.color[u64{p} * 4 + c];
    d.color += colour ? 1u : 0u;
  }
  return d;
}

CaptureChannels channels() {
  CaptureChannels c;
  c.color = true;
  c.ids = true;
  c.depth = true;
  return c;
}

// The picture of a scene loaded with `instances` from the start.
bool reference(const gfx::Device& device, std::span<const SceneInstance> instances,
               const RenderSettings& settings, CapturedFrame& out, std::string& error) {
  Rig rig;
  if (!rig.build(device, instances, false, settings)) {
    error = rig.error;
    return false;
  }
  return rig.renderer.capture(frame_at(k_eye), channels(), out, &error);
}

// The fixture's instance lists: the prefix (a box and the ground), and three tails.
Vector<SceneInstance> prefix() {
  Vector<SceneInstance> out;
  out.push_back(placed(0, Vec3{0.0f, 0.0f, 0.0f}, 1.0f));
  out.push_back(placed(1, Vec3{0.0f, -1.0f, 0.0f}, 12.0f));
  return out;
}
Vector<SceneInstance> tile_a() {
  Vector<SceneInstance> out;
  const Vec3 at[6] = {{-4, 0, -3}, {4, 0, -3}, {-4, 0, 3}, {4, 0, 3}, {0, 0, -5}, {0, 0.5f, 4}};
  for (u32 i = 0; i < 6; ++i)
    out.push_back(placed(0, at[i], 1.0f, 0.3f * static_cast<f32>(i)));
  return out;
}
Vector<SceneInstance> tile_b() {
  Vector<SceneInstance> out;
  out.push_back(placed(0, Vec3{-8.0f, 0.5f, 0.0f}, 0.8f, 0.7f));
  out.push_back(placed(0, Vec3{8.0f, 0.5f, 0.0f}, 0.8f, 1.1f));
  out.push_back(placed(0, Vec3{0.0f, 0.5f, -9.0f}, 1.2f));
  out.push_back(placed(1, Vec3{6.0f, 0.2f, -8.0f}, 1.5f));
  return out;
}
// Enough small boxes to take the scene past the first stride the tail grows to (4,096 pairs).
Vector<SceneInstance> tile_c() {
  Vector<SceneInstance> out;
  for (u32 i = 0; i < 32; ++i) {
    for (u32 j = 0; j < 24; ++j) {
      out.push_back(placed(
          0, Vec3{-8.0f + 0.5f * static_cast<f32>(i), -0.8f, 6.0f + 0.25f * static_cast<f32>(j)},
          0.15f));
    }
  }
  return out;
}

Vector<SceneInstance> join(std::initializer_list<const Vector<SceneInstance>*> lists) {
  Vector<SceneInstance> out;
  for (const Vector<SceneInstance>* list : lists) {
    for (const SceneInstance& i : *list)
      out.push_back(i);
  }
  return out;
}

void run_sequence(const gfx::Device& device, const RenderSettings& settings, const char* name) {
  const Vector<SceneInstance> head = prefix();
  const Vector<SceneInstance> a = tile_a();
  const Vector<SceneInstance> b = tile_b();
  const Vector<SceneInstance> c = tile_c();
  Rig dynamic;
  REQUIRE_MESSAGE(dynamic.build(device, std::span<const SceneInstance>(head.data(), head.size()),
                                true, settings),
                  dynamic.error);
  REQUIRE(dynamic.scene.dynamic());
  const u32 first_stride = dynamic.scene.pair_stride();

  struct Step {
    const char* what;
    Vector<SceneInstance> tail;
  };
  const Step steps[] = {
      {"nothing yet", {}},
      {"tile a", a},
      {"tiles a and c, past two strides", join({&a, &c})},
      {"tile b alone", b},
      {"tiles b and a, the other order", join({&b, &a})},
      {"nothing again", {}},
  };
  u32 grew = 0;
  u32 stride = first_stride;
  for (const Step& step : steps) {
    std::string error;
    REQUIRE_MESSAGE(dynamic.renderer.set_dynamic_instances(
                        std::span<const SceneInstance>(step.tail.data(), step.tail.size()), &error),
                    error);
    grew += dynamic.scene.pair_stride() != stride ? 1u : 0u;
    stride = dynamic.scene.pair_stride();
    // A few frames from elsewhere first, so the capture's occlusion history is not a fresh one.
    for (u32 f = 0; f < 3; ++f) {
      REQUIRE_MESSAGE(dynamic.renderer.render_offscreen(
                          frame_at(k_eye + Vec3{static_cast<f32>(f) - 1.0f, 0.0f, 0.0f}), &error),
                      error);
    }
    CHECK(dynamic.renderer.stats().last.pairs == dynamic.scene.pair_count());
    CHECK(dynamic.renderer.stats().last.instances == dynamic.scene.instance_count());
    CapturedFrame shot;
    REQUIRE_MESSAGE(dynamic.renderer.capture(frame_at(k_eye), channels(), shot, &error), error);

    const Vector<SceneInstance> whole = join({&head, &step.tail});
    CapturedFrame expected;
    REQUIRE_MESSAGE(reference(device, std::span<const SceneInstance>(whole.data(), whole.size()),
                              settings, expected, error),
                    error);
    const Difference d = compare(shot, expected);
    // The tail is in the picture, so the comparison is about it: pixels an instance of the tail
    // holds, by the id the capture decoded.
    u32 tail_pixels = 0;
    for (u32 p = 0; p < shot.width * shot.height; ++p) {
      const u32 instance = shot.ids[u64{p} * k_id_words];
      tail_pixels += instance != k_no_id && instance >= head.size() ? 1u : 0u;
    }
    MESSAGE(std::string(name) << ", " << std::string(step.what) << ": "
                              << dynamic.scene.instance_count() << " instances, "
                              << dynamic.scene.pair_count() << " pairs (stride "
                              << dynamic.scene.pair_stride() << "), " << shot.covered
                              << " covered pixels, " << tail_pixels << " of them the tail's; "
                              << d.ids << " id, " << d.depth << " depth and " << d.color
                              << " colour differences");
    CHECK(shot.covered > 1000);
    CHECK(shot.covered == expected.covered);
    CHECK((tail_pixels > 200) == !step.tail.empty());
    CHECK(d.ids == 0);
    CHECK(d.depth == 0);
    CHECK(d.color == 0);
  }
  CHECK(grew == 2);
  CHECK(dynamic.scene.pair_count() == dynamic.scene.static_pair_count());
  CHECK(dynamic.scene.dynamic_instance_count() == 0);
}

// ---- tiles, each a block of its own ------------------------------------------------------------

// A tile of a world: its key and its instances.
struct Tile {
  u64 key = 0;
  Vector<SceneInstance> instances;
};

Tile make_tile(u64 key, const Vector<SceneInstance>& instances) {
  Tile t;
  t.key = key;
  t.instances = instances;
  return t;
}

// Three boxes away from every other tile, so no two tiles' surfaces ever meet at one depth.
Vector<SceneInstance> tile_d() {
  Vector<SceneInstance> out;
  out.push_back(placed(0, Vec3{-3.0f, 0.0f, -6.5f}, 1.0f, 0.2f));
  out.push_back(placed(0, Vec3{3.0f, 0.3f, -6.5f}, 1.0f, 0.9f));
  out.push_back(placed(0, Vec3{-6.0f, 0.2f, -6.0f}, 0.9f));
  return out;
}
// Tile a arriving again, drawn differently: five of its boxes, one of them moved.
Vector<SceneInstance> tile_a2(bool moved) {
  Vector<SceneInstance> out = tile_a();
  out.erase_at(4);
  if (moved) out[0].transform.position = Vec3{-4.5f, 0.2f, -2.5f};
  return out;
}

// The tail of `tiles` in the order given, and its blocks.
void tail_of(std::span<const Tile* const> tiles, Vector<SceneInstance>& tail,
             Vector<DynamicBlock>& blocks) {
  tail.clear();
  blocks.clear();
  for (const Tile* t : tiles) {
    if (t == nullptr) continue;
    blocks.push_back(DynamicBlock{t->key, tail.size(), t->instances.size()});
    for (const SceneInstance& i : t->instances)
      tail.push_back(i);
  }
}

// A capture of a scene streamed tile by tile against one of a scene **loaded** with the prefix and
// the tail in the tail's order: depth and colour word for word, and the ids once each instance slot
// the streamed scene drew is turned into the index the loaded scene gives the same instance — its
// place in the tail after the prefix. A tile's instances sit wherever its block is; the surfaces,
// clusters and triangles they name must not.
Difference compare_through_tail(const CapturedFrame& streamed, const GpuScene& scene,
                                const CapturedFrame& loaded) {
  Vector<u32> tail_index;
  scene.tail_indices(tail_index);
  CapturedFrame renamed = streamed;
  const u32 pixels = streamed.width * streamed.height;
  for (u32 p = 0; p < pixels; ++p) {
    u32& id = renamed.ids[p * k_id_words];
    if (id == k_no_id || id < scene.static_instance_count()) continue;
    // A slot that is not an instance of the tail is renamed to something the other side cannot be.
    id = id < tail_index.size() && tail_index[id] != ~0u
             ? scene.static_instance_count() + tail_index[id]
             : k_no_id - 1;
  }
  return compare(renamed, loaded);
}

// Up to four tiles, in the order the tail holds them; a null one is none.
struct TileStep {
  const char* what;
  const Tile* tiles[4];
  bool compact = false;
};

// A world streamed tile by tile — arrivals, departures that leave holes, a block reused, a tile
// rewritten in place, a compaction asked for and one the holes bring on — against the loaded scene
// at every step; then the same changes on consecutive frames with frames in flight and nothing
// waited for, captured at the end.
void run_tiles(const gfx::Device& device, const RenderSettings& settings, const char* name,
               u32 frames_in_flight) {
  const Vector<SceneInstance> head = prefix();
  const Tile a = make_tile(101, tile_a());
  const Tile b = make_tile(202, tile_b());
  const Tile c = make_tile(303, tile_c());
  const Tile d = make_tile(404, tile_d());
  const Tile a2 = make_tile(101, tile_a2(false));
  const Tile a3 = make_tile(101, tile_a2(true));
  Rig dynamic;
  REQUIRE_MESSAGE(dynamic.build(device, std::span<const SceneInstance>(head.data(), head.size()),
                                true, settings, frames_in_flight),
                  dynamic.error);
  REQUIRE(dynamic.scene.table_sets() == (frames_in_flight > 2 ? frames_in_flight : 2u));
  const TileStep steps[] = {
      {"a", {&a, nullptr, nullptr, nullptr}},
      {"a and c", {&a, &c, nullptr, nullptr}},
      {"c: a leaves a hole", {&c, nullptr, nullptr, nullptr}},
      {"c and d: d takes a's hole", {&c, &d, nullptr, nullptr}},
      {"b, c and d: b goes to the end", {&b, &c, &d, nullptr}},
      {"a again, differently", {&a2, &b, &c, &d}},
      {"a moved, rewritten in place", {&a3, &b, &c, &d}},
      {"the same, compacted", {&a3, &b, &c, &d}, true},
      {"b and d: c leaves, and the holes are numbered again", {&b, &d, nullptr, nullptr}},
      {"nothing", {nullptr, nullptr, nullptr, nullptr}},
  };
  const u64 compactions_before = dynamic.scene.compactions();
  u32 reused = 0;
  u32 rewritten = 0;
  u32 holes_seen = 0;
  Vector<SceneInstance> tail;
  Vector<DynamicBlock> blocks;
  for (const TileStep& step : steps) {
    std::string error;
    tail_of(std::span<const Tile* const>(step.tiles, 4), tail, blocks);
    const TileStats before = dynamic.renderer.stats().tiles;
    REQUIRE_MESSAGE(
        dynamic.renderer.set_dynamic_instances(
            std::span<const SceneInstance>(tail.data(), tail.size()),
            std::span<const DynamicBlock>(blocks.data(), blocks.size()), &error, step.compact),
        error);
    const TileStats& after = dynamic.renderer.stats().tiles;
    reused += static_cast<u32>(after.reused - before.reused);
    rewritten += static_cast<u32>(after.rewritten - before.rewritten);
    REQUIRE_MESSAGE(dynamic.scene.validate_tables(&error), error);
    const u32 holes = dynamic.scene.tile_layout().hole_pairs();
    holes_seen += holes > 0 ? 1u : 0u;
    for (u32 f = 0; f < 3; ++f) {
      REQUIRE_MESSAGE(dynamic.renderer.render_offscreen(
                          frame_at(k_eye + Vec3{static_cast<f32>(f) - 1.0f, 0.0f, 0.0f}), &error),
                      error);
    }
    CapturedFrame shot;
    REQUIRE_MESSAGE(dynamic.renderer.capture(frame_at(k_eye), channels(), shot, &error), error);
    const Vector<SceneInstance> whole = join({&head, &tail});
    CapturedFrame expected;
    REQUIRE_MESSAGE(reference(device, std::span<const SceneInstance>(whole.data(), whole.size()),
                              settings, expected, error),
                    error);
    const Difference diff = compare_through_tail(shot, dynamic.scene, expected);
    MESSAGE(std::string(name) << ", " << frames_in_flight << " in flight, "
                              << std::string(step.what) << ": "
                              << dynamic.scene.tile_layout().block_count() << " blocks, "
                              << dynamic.scene.tile_layout().free_count() << " free, "
                              << dynamic.scene.pair_count() << " pairs (" << holes << " holes), "
                              << shot.covered << " covered; " << diff.ids << " id, " << diff.depth
                              << " depth and " << diff.color << " colour differences");
    CHECK(shot.covered == expected.covered);
    CHECK(diff.ids == 0);
    CHECK(diff.depth == 0);
    CHECK(diff.color == 0);
  }
  CHECK(reused >= 1);
  CHECK(rewritten >= 1);
  CHECK(holes_seen >= 3);
  // The one asked for. The holes c leaves are numbered again where the slots stand (T154; until
  // then that laid everything out again, the second of two).
  CHECK(dynamic.scene.compactions() - compactions_before == 1);
  CHECK(dynamic.renderer.stats().tiles.tight >= 1);
  CHECK(dynamic.scene.pair_count() == dynamic.scene.static_pair_count());

  // The same changes again on consecutive frames, none waited for: every frame flips to a table
  // set no frame in flight reads and brings it up to date, and the last picture is the last tail's.
  std::string error;
  for (const TileStep& step : steps) {
    tail_of(std::span<const Tile* const>(step.tiles, 4), tail, blocks);
    REQUIRE_MESSAGE(dynamic.renderer.set_dynamic_instances(
                        std::span<const SceneInstance>(tail.data(), tail.size()),
                        std::span<const DynamicBlock>(blocks.data(), blocks.size()), &error),
                    error);
    dynamic.renderer.begin_frame();
    REQUIRE_MESSAGE(dynamic.renderer.submit_frame(frame_at(k_eye), &error) != 0, error);
  }
  const Tile* last[] = {&a3, &b, &c, &d};
  tail_of(std::span<const Tile* const>(last, 4), tail, blocks);
  REQUIRE_MESSAGE(dynamic.renderer.set_dynamic_instances(
                      std::span<const SceneInstance>(tail.data(), tail.size()),
                      std::span<const DynamicBlock>(blocks.data(), blocks.size()), &error),
                  error);
  dynamic.renderer.begin_frame();
  REQUIRE_MESSAGE(dynamic.renderer.submit_frame(frame_at(k_eye), &error) != 0, error);
  CapturedFrame shot;
  REQUIRE_MESSAGE(dynamic.renderer.capture(frame_at(k_eye), channels(), shot, &error), error);
  const Vector<SceneInstance> whole = join({&head, &tail});
  CapturedFrame expected;
  REQUIRE_MESSAGE(reference(device, std::span<const SceneInstance>(whole.data(), whole.size()),
                            settings, expected, error),
                  error);
  const Difference diff = compare_through_tail(shot, dynamic.scene, expected);
  MESSAGE(std::string(name) << ", " << frames_in_flight
                            << " in flight, a change every frame, none waited for: " << diff.ids
                            << " id, " << diff.depth << " depth and " << diff.color
                            << " colour differences over " << shot.covered << " covered");
  CHECK(diff.ids == 0);
  CHECK(diff.depth == 0);
  CHECK(diff.color == 0);
  // With the nodes on (R188), the guard found every live instance inside its node on every frame.
  u32 failures = 0;
  u32 checked = 0;
  if (cull_nodes_tunable() && dynamic.renderer.cull_node_guard(failures, checked)) {
    MESSAGE(std::string(name) << ": the nodes' guard checked " << checked << " instances, "
                              << failures << " outside their node");
    CHECK(checked > 0);
    CHECK(failures == 0);
  }
}

}  // namespace

TEST_CASE("dynamic instances: a tail added and removed between frames draws the loaded scene") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE(gpu.why);
    return;
  }
  RenderSettings settings;
  settings.raster = RasterMode::Hardware;  // the vertex path where there are no mesh shaders
  settings.shadows = ShadowMode::Off;
  settings.occlusion = true;
  run_sequence(gpu.device, settings, "hw, occlusion");
  // The cascaded maps run the cull again per cascade, in runs behind the views' over the same
  // per-pair layout.
  settings.shadows = ShadowMode::Cascaded;
  run_sequence(gpu.device, settings, "hw, occlusion, cascaded shadow maps");
  // The vertex path lays its indexed draw's records out per pair too, a region per run.
  settings.raster = RasterMode::Vertex;
  settings.shadows = ShadowMode::Off;
  run_sequence(gpu.device, settings, "vertex, occlusion");
}

// A tail instance's tint is found by its place in the whole read (R261, `SceneData::tail_tints`),
// so it draws what a scene loaded with it draws wherever in the tail it stands: handed last, taken
// away, and handed first. The same tail under other keys draws untinted. One with a hand-off, and
// one in a scene that declared none, are refused by name.
TEST_CASE("dynamic instances: a tail instance is drawn with the tint its key names") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE(gpu.why);
    return;
  }
  RenderSettings settings;
  settings.shadows = ShadowMode::Off;
  const Vector<SceneInstance> head = prefix();
  Vector<SceneInstance> plain = tile_a();
  Vector<SceneInstance> coloured = tile_a();
  for (u32 i = 0; i < 6; ++i) {
    plain[i].motion_key = 20 + i;  // six places the list does not name
    coloured[i].motion_key = 2 + i;
  }
  // The box nearest the eye is place 7 of the read, between two entries that name nothing here.
  const u32 code = gfx::pack_instance_tint(Vec3{0.9f, 0.1f, 0.1f});
  Vector<InstanceTint> tints;
  tints.push_back(InstanceTint{1, 0x00ff0000u});
  tints.push_back(InstanceTint{7, code});
  tints.push_back(InstanceTint{9, 0xff000000u});
  Vector<SceneInstance> turned;
  for (u32 i = 6; i > 0; --i)
    turned.push_back(coloured[i - 1]);
  const Vector<SceneInstance> nothing;
  const auto hand = [](Rig& rig, const Vector<SceneInstance>& tail, std::string& error) {
    return rig.renderer.set_dynamic_instances(
        std::span<const SceneInstance>(tail.data(), tail.size()), &error);
  };
  std::string error;
  Rig rig;
  rig.tinted = true;
  rig.tints = tints;
  REQUIRE_MESSAGE(rig.build(gpu.device, std::span<const SceneInstance>(head.data(), head.size()),
                            true, settings),
                  rig.error);
  // The empty hand-over between two tails has each written whole.
  CapturedFrame shot[3];
  const Vector<SceneInstance>* tails[3] = {&coloured, &turned, &plain};
  for (u32 s = 0; s < 3; ++s) {
    REQUIRE_MESSAGE(hand(rig, nothing, error), error);
    REQUIRE_MESSAGE(hand(rig, *tails[s], error), error);
    REQUIRE_MESSAGE(rig.renderer.capture(frame_at(k_eye), channels(), shot[s], &error), error);
  }
  const Vector<SceneInstance> whole = join({&head, &coloured});
  Rig loaded;
  loaded.tinted = true;
  loaded.tints = tints;
  REQUIRE_MESSAGE(
      loaded.build(gpu.device, std::span<const SceneInstance>(whole.data(), whole.size()), false,
                   settings),
      loaded.error);
  CapturedFrame expected;
  REQUIRE_MESSAGE(loaded.renderer.capture(frame_at(k_eye), channels(), expected, &error), error);
  CHECK(compare(shot[0], expected).color == 0);
  CHECK(compare(shot[1], expected).color == 0);
  CHECK(compare(shot[2], shot[0]).color > 0);
  CHECK(compare(shot[2], shot[0]).ids == 0);

  // Refused before anything is touched: the tail it held is still the one it draws.
  Vector<SceneInstance> role = coloured;
  role[5].handoff = scene_gen::k_handoff_near;
  error.clear();
  CHECK_FALSE(hand(rig, role, error));
  CHECK_MESSAGE(error.find("hand-off") != std::string::npos, error);
  CapturedFrame held;
  REQUIRE_MESSAGE(rig.renderer.capture(frame_at(k_eye), channels(), held, &error), error);
  CHECK(compare(held, shot[2]).color == 0);

  Rig undeclared;
  undeclared.tints = tints;
  REQUIRE_MESSAGE(
      undeclared.build(gpu.device, std::span<const SceneInstance>(head.data(), head.size()), true,
                       settings),
      undeclared.error);
  error.clear();
  CHECK_FALSE(hand(undeclared, coloured, error));
  CHECK_MESSAGE(error.find("SceneData::tinted") != std::string::npos, error);
}

TEST_CASE(
    "dynamic instances: tiles arriving and leaving in blocks of their own draw the loaded "
    "scene") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE(gpu.why);
    return;
  }
  RenderSettings settings;
  settings.raster = RasterMode::Hardware;  // the vertex path where there are no mesh shaders
  settings.shadows = ShadowMode::Off;
  settings.occlusion = true;
  run_tiles(gpu.device, settings, "hw, occlusion", 2);
  // Three frames in flight keep three table sets, and a change reaches the third a frame later.
  run_tiles(gpu.device, settings, "hw, occlusion", 3);
  settings.shadows = ShadowMode::Cascaded;
  run_tiles(gpu.device, settings, "hw, occlusion, cascaded shadow maps", 2);
  settings.raster = RasterMode::Vertex;
  settings.shadows = ShadowMode::Off;
  run_tiles(gpu.device, settings, "vertex, occlusion", 2);
}

namespace {

// Slot `index`'s record in the table set the last frame read, as the GPU holds it.
gfx::InstanceDesc gpu_record(gfx::Device& device, const GpuScene& scene, u32 index) {
  device.wait_idle();
  gfx::InstanceDesc out{};
  gfx::BufferResource host;
  std::string error;
  REQUIRE_MESSAGE(gfx::create_buffer(device, sizeof(gfx::InstanceDesc),
                                     gfx::BufferUsage::TransferDst, true, host, &error),
                  error);
  const gfx::BufferResource from = scene.instances;
  const bool ok = gfx::submit_immediate(
      device,
      [&](gfx::CommandList cb) {
        const gfx::BufferCopy copy{u64{index} * sizeof(gfx::InstanceDesc), 0,
                                   sizeof(gfx::InstanceDesc)};
        cb.copy_buffer(from.buffer, host.buffer, std::span<const gfx::BufferCopy>(&copy, 1));
      },
      &error);
  if (ok) std::memcpy(&out, host.mapped, sizeof(out));
  gfx::destroy_buffer(device, host);
  REQUIRE_MESSAGE(ok, error);
  return out;
}

}  // namespace

// **A slot marked written right after the tables grow reaches every table set** (review A1 of
// batch 67). A growth makes every set again, and the next frame carries its set over on the GPU
// from the one the last frame read, with that one's pending runs (T167). `mark_instance_written` —
// what a loaded instance's move (the far forest's hand-off), a ring chunk turned on at its corner,
// a morph's padding and the water wind's bound (W136; its own case is in systems/water's
// wind_scene_tests.cpp) all go through — skipped every new set and did not reach the carried
// runs either, so a slot it marked between the growth and that frame was in no set until something
// wrote it again. Here a loaded box is moved on that frame: the set each frame after it reads holds
// the CPU's record, and the picture is the scene loaded with the box where it was moved.
TEST_CASE(
    "dynamic instances: a loaded instance moved right after the tables grow is in every set") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE(gpu.why);
    return;
  }
  RenderSettings settings;
  settings.raster = RasterMode::Hardware;  // the vertex path where there are no mesh shaders
  settings.shadows = ShadowMode::Off;
  settings.occlusion = true;
  const Vector<SceneInstance> head = prefix();
  const Vector<SceneInstance> a = tile_a();
  const Vector<SceneInstance> c = tile_c();
  const Vector<SceneInstance> tail = join({&a, &c});
  Vector<SceneInstance> moved = head;
  moved[0] = placed(0, Vec3{1.5f, 0.4f, -0.5f}, 1.0f, 0.4f);
  for (const u32 in_flight : {2u, 3u}) {
    Rig dynamic;
    REQUIRE_MESSAGE(
        dynamic.build(gpu.device, std::span<const SceneInstance>(head.data(), head.size()), true,
                      settings, in_flight),
        dynamic.error);
    std::string error;
    for (u32 f = 0; f < 3; ++f)
      REQUIRE_MESSAGE(dynamic.renderer.render_offscreen(frame_at(k_eye), &error), error);
    const u32 stride = dynamic.scene.pair_stride();
    REQUIRE_MESSAGE(dynamic.renderer.set_dynamic_instances(
                        std::span<const SceneInstance>(tail.data(), tail.size()), &error),
                    error);
    REQUIRE(dynamic.scene.pair_stride() != stride);  // the tables grew
    const u32 index = 0;
    REQUIRE_MESSAGE(
        dynamic.scene.place_instances(std::span<const u32>(&index, 1),
                                      std::span<const SceneInstance>(moved.data(), 1), &error),
        error);
    const gfx::InstanceDesc want = *dynamic.scene.instance_record(0);
    u32 stale = 0;
    const u32 frames = 2 * dynamic.scene.table_sets();
    for (u32 f = 0; f < frames; ++f) {
      REQUIRE_MESSAGE(dynamic.renderer.render_offscreen(frame_at(k_eye), &error), error);
      const gfx::InstanceDesc held = gpu_record(gpu.device, dynamic.scene, 0);
      stale += std::memcmp(held.rows, want.rows, sizeof(want.rows)) != 0 ||
                       std::memcmp(&held.cell, &want.cell, sizeof(want.cell)) != 0
                   ? 1u
                   : 0u;
    }
    CapturedFrame shot;
    REQUIRE_MESSAGE(dynamic.renderer.capture(frame_at(k_eye), channels(), shot, &error), error);
    const Vector<SceneInstance> whole = join({&moved, &tail});
    CapturedFrame expected;
    REQUIRE_MESSAGE(
        reference(gpu.device, std::span<const SceneInstance>(whole.data(), whole.size()), settings,
                  expected, error),
        error);
    const Difference d = compare(shot, expected);
    MESSAGE(in_flight << " in flight: " << stale << " of " << frames
                      << " frames' sets held the box where it was; " << d.ids << " id, " << d.depth
                      << " depth and " << d.color << " colour differences");
    CHECK(stale == 0);
    CHECK(d.ids == 0);
    CHECK(d.depth == 0);
    CHECK(d.color == 0);
  }
}

// W6 behind `renderer.cull.pair_table` (renderer.md, "Where the table costs more than the search:
// a card at idle clocks"): on by default since R173, a run over every pair reads the pair table,
// whose holes' entries are stale; off, it searches. Both ways the tiled world with its holes draws
// the loaded scene's ids, depth and colour at every step, so both cull the same set. The instance
// pass is off here, since with it on no run looks a pair's instance up.
TEST_CASE("dynamic instances: the cull draws the same with the pair table read and searched") {
  CHECK(cull_pair_table_tunable());
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE(gpu.why);
    return;
  }
  struct Restore {
    ~Restore() {
      (void)tunables::apply_overrides("renderer.cull.pair_table=true");
      (void)tunables::apply_overrides("renderer.cull.instances=true");
    }
  } restore;
  REQUIRE(tunables::apply_overrides("renderer.cull.instances=false"));
  RenderSettings settings;
  settings.raster = RasterMode::Hardware;
  settings.shadows = ShadowMode::Cascaded;
  settings.occlusion = true;
  for (const bool table : {false, true}) {
    REQUIRE(tunables::apply_overrides(table ? "renderer.cull.pair_table=true"
                                            : "renderer.cull.pair_table=false"));
    REQUIRE(cull_pair_table_tunable() == table);
    run_tiles(gpu.device, settings,
              table ? "hw, occlusion, cascades, the pair table read"
                    : "hw, occlusion, cascades, searched",
              2);
  }
}

// R16 and R173 behind `renderer.cull.instances` (renderer.md, "The cull culls instances first"):
// on by default, every cull run tests each instance's sphere and culls only the survivors' pairs;
// off, it runs over every pair. The tiled world — holes whose null instances the instance pass
// drops by their mesh, tiles arriving and leaving between frames, the camera's two occlusion passes
// and the cascades' runs — draws the loaded scene's ids, depth and colour at every step both ways,
// with the pair table read and searched, so the instance pass changes nothing the frame draws.
TEST_CASE("dynamic instances: the cull draws the same with instances culled first and not") {
  CHECK(cull_instances_tunable());
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE(gpu.why);
    return;
  }
  struct Restore {
    ~Restore() {
      (void)tunables::apply_overrides("renderer.cull.instances=true");
      (void)tunables::apply_overrides("renderer.cull.pair_table=true");
    }
  } restore;
  RenderSettings settings;
  settings.raster = RasterMode::Hardware;
  settings.shadows = ShadowMode::Cascaded;
  settings.occlusion = true;
  for (const bool first : {false, true}) {
    for (const bool table : {false, true}) {
      REQUIRE(tunables::apply_overrides(first ? "renderer.cull.instances=true"
                                              : "renderer.cull.instances=false"));
      REQUIRE(tunables::apply_overrides(table ? "renderer.cull.pair_table=true"
                                              : "renderer.cull.pair_table=false"));
      REQUIRE(cull_instances_tunable() == first);
      run_tiles(gpu.device, settings,
                first ? (table ? "instances first, the pair table read" : "instances first")
                      : (table ? "every pair, the pair table read" : "every pair, searched"),
                2);
    }
  }
}
// R188 stage 1 behind `renderer.cull.nodes` (renderer.md, "Nodes before instances"): off by
// default; on, every cull run tests nodes of up to 64 slots of one block first and runs the
// instance pass over the survivors' slots alone. The tiled world — blocks placed, freed, reused,
// rewritten in place, moved by a compaction and numbered again, so the layout's nodes are given,
// kept and freed, and each table set measures the nodes its pending runs write — draws the loaded
// scene's ids, depth and colour at every step with the nodes on, through the camera's two occlusion
// passes and the cascades' runs, and through the vertex path's indexed draw, with two and three
// table sets; and the guard finds every live instance inside its node on every frame.
TEST_CASE("dynamic instances: the cull draws the same with nodes before instances") {
  CHECK_FALSE(cull_nodes_tunable());
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE(gpu.why);
    return;
  }
  struct Restore {
    bool guard = cull_node_guard_tunable();
    ~Restore() {
      (void)tunables::apply_overrides("renderer.cull.nodes=false");
      (void)tunables::apply_overrides(guard ? "renderer.cull.node_guard=true"
                                            : "renderer.cull.node_guard=false");
    }
  } restore;
  REQUIRE(tunables::apply_overrides("renderer.cull.nodes=true"));
  REQUIRE(tunables::apply_overrides("renderer.cull.node_guard=true"));
  REQUIRE(cull_nodes_tunable());
  RenderSettings settings;
  settings.raster = RasterMode::Hardware;
  settings.shadows = ShadowMode::Cascaded;
  settings.occlusion = true;
  run_tiles(gpu.device, settings, "nodes, hw, occlusion, cascades", 2);
  run_tiles(gpu.device, settings, "nodes, hw, occlusion, cascades", 3);
  settings.raster = RasterMode::Vertex;
  settings.shadows = ShadowMode::Off;
  run_tiles(gpu.device, settings, "nodes, the vertex path", 2);
}

// R188 stage 2 behind `renderer.cull.retest` (docs/experiments/instance-hierarchy.md, "Stages 0
// and 2 as written"): off by default; on, a view's second occlusion pass tests only the instances,
// or with the nodes the nodes, its first kept or rejected by the Hi-Z alone. The tiled world —
// blocks placed, freed, reused, rewritten and moved — draws the loaded scene's ids, depth and
// colour at every step with it on, the nodes off and on, through the camera's two occlusion passes
// beside the cascades' runs, and through the vertex path.
TEST_CASE("dynamic instances: the cull draws the same with the second pass retesting the first's") {
  CHECK_FALSE(cull_retest_tunable());
  CHECK_FALSE(cull_census_tunable());
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE(gpu.why);
    return;
  }
  struct Restore {
    ~Restore() {
      (void)tunables::apply_overrides("renderer.cull.retest=false");
      (void)tunables::apply_overrides("renderer.cull.nodes=false");
    }
  } restore;
  REQUIRE(tunables::apply_overrides("renderer.cull.retest=true"));
  REQUIRE(cull_retest_tunable());
  RenderSettings settings;
  settings.raster = RasterMode::Hardware;
  settings.shadows = ShadowMode::Cascaded;
  settings.occlusion = true;
  for (const bool nodes : {false, true}) {
    REQUIRE(tunables::apply_overrides(nodes ? "renderer.cull.nodes=true"
                                            : "renderer.cull.nodes=false"));
    run_tiles(gpu.device, settings,
              nodes ? "retest, nodes, hw, occlusion, cascades" : "retest, hw, occlusion, cascades",
              2);
  }
  REQUIRE(tunables::apply_overrides("renderer.cull.nodes=false"));
  settings.raster = RasterMode::Vertex;
  settings.shadows = ShadowMode::Off;
  run_tiles(gpu.device, settings, "retest, the vertex path", 2);
}

namespace {

FrameDesc frame_looking(Vec3 eye, Vec3 target) {
  FrameDesc frame;
  frame.camera.position = absolute(WorldPos::origin(), eye);
  frame.camera.target = absolute(WorldPos::origin(), target);
  return frame;
}

// A wall (a box of half-size 2.5 standing on the ground at the origin), a box behind it at
// (0, 0, -5), and `k_behind` boxes behind both eyes. From `k_eye_a` the wall hides the box; from
// `k_eye_b`, looking straight at it along z = -5, nothing does, while last frame's depth from A
// still holds the wall's front face (about 11.5 m away) where the box (18 m away) now projects:
// so B's first pass rejects the box by the Hi-Z alone, and only a second pass that retests it
// draws it.
// 62 behind, so the ground, the wall and they fill the first node's 64 slots and the box is slot
// 64, alone in the second node: its node's sphere is its own, hidden from A as the box is.
constexpr u32 k_behind = 62;
const Vec3 k_eye_a{0.0f, 3.0f, 14.0f};
const Vec3 k_eye_b{18.0f, 3.0f, -5.0f};
const Vec3 k_hidden_at{0.0f, 0.0f, -5.0f};

Vector<SceneInstance> wall_scene(bool with_box) {
  Vector<SceneInstance> out;
  out.push_back(placed(1, Vec3{0.0f, -1.0f, 0.0f}, 12.0f));  // the ground
  out.push_back(placed(0, Vec3{0.0f, 1.5f, 0.0f}, 2.5f));    // the wall
  // Behind A (whose eye looks down -z from z = 14) and behind B (down -x from x = 18): the
  // frustum rejects them in both passes, so the first pass never lists them.
  for (u32 i = 0; i < k_behind; ++i)
    out.push_back(placed(0, Vec3{30.0f + 2.0f * static_cast<f32>(i), 0.0f, 30.0f}, 0.5f));
  if (with_box) out.push_back(placed(0, k_hidden_at, 0.6f));
  return out;
}

// Three frames from A, then B's frame captured: the frame whose first pass reads A's depth.
bool wall_capture(const gfx::Device& device, const RenderSettings& settings, bool with_box,
                  CapturedFrame& out, SceneRenderer::CullCensus* census, u64& redrawn,
                  std::string& error) {
  const Vector<SceneInstance> instances = wall_scene(with_box);
  Rig rig;
  if (!rig.build(device, std::span<const SceneInstance>(instances.data(), instances.size()), false,
                 settings)) {
    error = rig.error;
    return false;
  }
  for (u32 f = 0; f < 3; ++f) {
    if (!rig.renderer.render_offscreen(frame_looking(k_eye_a, Vec3{0.0f, 0.0f, 0.0f}), &error))
      return false;
  }
  // The census counts the captured frame alone, so its sums are that frame's first and second
  // pass; a redraw (a frame whose runs dropped) would read B's own pyramid, and is counted.
  const u64 redraws = rig.renderer.stats().run_redraws;
  if (census != nullptr && !tunables::apply_overrides("renderer.cull.census=true")) {
    error = "renderer.cull.census did not take";
    return false;
  }
  const bool captured =
      rig.renderer.capture(frame_looking(k_eye_b, k_hidden_at), channels(), out, &error);
  (void)tunables::apply_overrides("renderer.cull.census=false");
  if (!captured) return false;
  redrawn = rig.renderer.stats().run_redraws - redraws;
  // Two more frames from B, so the captured frame's slot comes round and its census is summed.
  for (u32 f = 0; f < 2; ++f) {
    if (!rig.renderer.render_offscreen(frame_looking(k_eye_b, k_hidden_at), &error)) return false;
  }
  rig.renderer.wait_idle();
  if (census != nullptr) (void)rig.renderer.cull_census(*census);
  return true;
}

}  // namespace

// **The second pass retests what the first hid behind last frame's depth** (R188 stage 2), and
// the census counts it (stage 0). The scene read whole, drawn by the pass over every pair with the
// census off, is the expected picture: the box behind the wall from A, in view from B. The instance
// pass draws it the same with the retest off, on, and on with the nodes. The census is on for the
// captured frame alone, so its sums are B's two passes: the second keeps more than the first (the
// box, which A's depth hid from the first) in every mode, which is the fixture's own proof; with
// the retest on, the first lists more than it keeps (the box, or with the nodes the box's node,
// alone in the second node), which is the retest's. Were pass 1 to list its survivors alone
// (a hand revert of `cull_instances_main`, or with the nodes of `cull_nodes_main`), the list would
// equal what pass 1 kept and the second pass could keep no more: red before any pixel is compared,
// and then every pixel the box covers (`box_pixels`, a few dozen at 200 × 150) differs against 0.
TEST_CASE("renderer: the second occlusion pass retests what the first hid behind last frame") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE(gpu.why);
    return;
  }
  struct Restore {
    ~Restore() {
      (void)tunables::apply_overrides("renderer.cull.instances=true");
      (void)tunables::apply_overrides("renderer.cull.retest=false");
      (void)tunables::apply_overrides("renderer.cull.nodes=false");
      (void)tunables::apply_overrides("renderer.cull.census=false");
    }
  } restore;
  RenderSettings settings;
  settings.raster = RasterMode::Hardware;
  settings.shadows = ShadowMode::Off;
  settings.occlusion = true;
  std::string error;
  u64 redrawn = 0;
  REQUIRE(tunables::apply_overrides("renderer.cull.instances=false"));
  CapturedFrame expected;
  REQUIRE_MESSAGE(wall_capture(gpu.device, settings, true, expected, nullptr, redrawn, error),
                  error);
  CapturedFrame without_box;
  REQUIRE_MESSAGE(wall_capture(gpu.device, settings, false, without_box, nullptr, redrawn, error),
                  error);
  const u32 box_pixels = compare(expected, without_box).ids;
  MESSAGE("the box covers " << box_pixels << " pixels from B");
  REQUIRE(box_pixels > 0u);  // the case is about a box B sees
  REQUIRE(tunables::apply_overrides("renderer.cull.instances=true"));
  const u64 instances = wall_scene(true).size();
  for (u32 mode = 0; mode < 3; ++mode) {
    const bool retest = mode != 0;
    const bool nodes = mode == 2;
    REQUIRE(tunables::apply_overrides(retest ? "renderer.cull.retest=true"
                                             : "renderer.cull.retest=false"));
    REQUIRE(tunables::apply_overrides(nodes ? "renderer.cull.nodes=true"
                                            : "renderer.cull.nodes=false"));
    const std::string label =
        mode == 0 ? "census, no retest" : (mode == 1 ? "census, retest" : "census, retest, nodes");
    CapturedFrame shot;
    SceneRenderer::CullCensus census;
    REQUIRE_MESSAGE(wall_capture(gpu.device, settings, true, shot, &census, redrawn, error), error);
    const Difference d = compare(shot, expected);
    MESSAGE(label << ": " << d.ids << " id, " << d.depth << " depth and " << d.color
                  << " colour differences; " << redrawn << " redraws; census over " << census.frames
                  << " frames: first " << census.instances_tested[0] << " tested, "
                  << census.instances_kept[0] << " kept; second " << census.instances_kept[1]
                  << " kept; " << census.nodes_kept[0] << " and " << census.nodes_kept[1]
                  << " nodes kept; " << census.retest_listed << " listed");
    CHECK(d.ids == 0);
    CHECK(d.depth == 0);
    CHECK(d.color == 0);
    CHECK(redrawn == 0u);          // a redraw's first pass would read B's own pyramid
    REQUIRE(census.frames == 1u);  // the captured frame alone
    CHECK(census.runs[0] == 1u);   // one view: a first and a second pass
    CHECK(census.runs[1] == 1u);
    CHECK(census.items[0] >= census.instances_kept[0]);  // a kept instance appends an item or more
    // Counted on the GPU: B's first pass did not keep the box, its second did.
    const bool second_keeps_more = census.instances_kept[1] > census.instances_kept[0];
    CHECK(second_keeps_more);
    if (mode == 0) {
      CHECK(census.instances_tested[0] == instances);
      CHECK(census.instances_tested[1] == instances);
      CHECK(census.retest_listed == 0u);
    } else if (mode == 1) {
      // The first pass listed the box beside what it kept, and not the boxes behind both eyes.
      const bool listed_more = census.retest_listed > census.instances_kept[0];
      CHECK(listed_more);
      const bool behind_unlisted = census.retest_listed + k_behind <= census.instances_tested[0];
      CHECK(behind_unlisted);
    } else {
      // The box's node, hidden from the first pass, listed, and kept by the second.
      const bool listed_more = census.retest_listed > census.nodes_kept[0];
      CHECK(listed_more);
      const bool second_keeps_its_node = census.nodes_kept[1] > census.nodes_kept[0];
      CHECK(second_keeps_its_node);
    }
  }
}

// W51-5 (renderer.md, "The visible list's runs are sized by the frame"). A tiled world drawn with
// every run as long as its stride, then with runs exactly as long as the fullest run the frames
// filled, draws the loaded scene's ids, depth and colour both ways, and drops nothing; with runs
// half that long, **a frame somebody waits for is still the picture asked for** (W51-5b): the frame
// that filled a run counts the appends it turned away, grows the runs and is drawn again, so the
// capture is the loaded scene's — the policy off, so no frame in flight did the growing — and with
// the policy back on nothing drops. With the hardware and the software rasterizers, both occlusion
// passes and the cascades' runs.
TEST_CASE("dynamic instances: runs sized by the frame draw the same, and a full run counts drops") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE(gpu.why);
    return;
  }
  struct Restore {
    ~Restore() { (void)tunables::apply_overrides("renderer.runs.by_frame=true"); }
  } restore;
  RenderSettings settings;
  settings.raster = RasterMode::Auto;  // the hardware and the software rasterizers, split by size
  settings.shadows = ShadowMode::Cascaded;
  settings.occlusion = true;
  const Vector<SceneInstance> head = prefix();
  const Tile a = make_tile(101, tile_a());
  const Tile b = make_tile(202, tile_b());
  const Tile c = make_tile(303, tile_c());
  const Tile d = make_tile(404, tile_d());
  Rig dynamic;
  REQUIRE_MESSAGE(
      dynamic.build(gpu.device, std::span<const SceneInstance>(head.data(), head.size()), true,
                    settings, 2),
      dynamic.error);
  const Tile* all[] = {&a, &b, &c, &d};
  Vector<SceneInstance> tail;
  Vector<DynamicBlock> blocks;
  tail_of(std::span<const Tile* const>(all, 4), tail, blocks);
  std::string error;
  REQUIRE_MESSAGE(dynamic.renderer.set_dynamic_instances(
                      std::span<const SceneInstance>(tail.data(), tail.size()),
                      std::span<const DynamicBlock>(blocks.data(), blocks.size()), &error),
                  error);
  const Vector<SceneInstance> whole = join({&head, &tail});
  CapturedFrame expected;
  REQUIRE_MESSAGE(reference(gpu.device, std::span<const SceneInstance>(whole.data(), whole.size()),
                            settings, expected, error),
                  error);
  // Frames at one eye, the statistics folded, and the picture against the loaded scene's.
  const auto draw = [&](const char* what, u32 frames) {
    for (u32 f = 0; f < frames; ++f)
      REQUIRE_MESSAGE(dynamic.renderer.render_offscreen(frame_at(k_eye), &error), error);
    CapturedFrame shot;
    REQUIRE_MESSAGE(dynamic.renderer.capture(frame_at(k_eye), channels(), shot, &error), error);
    const Difference diff = compare_through_tail(shot, dynamic.scene, expected);
    const Stats& s = dynamic.renderer.stats();
    MESSAGE(std::string(what) << ": runs of " << dynamic.scene.run_capacity() << " (stride "
                              << dynamic.scene.pair_stride() << "), fullest " << s.run_high
                              << ", dropped " << s.run_drops << " + " << s.cascade_run_drops << "; "
                              << diff.ids << " id, " << diff.depth << " depth and " << diff.color
                              << " colour differences over " << shot.covered << " covered");
    return diff;
  };
  REQUIRE(tunables::apply_overrides("renderer.runs.by_frame=false"));
  Difference diff = draw("runs as long as the stride", 4);
  CHECK(dynamic.scene.run_capacity() == dynamic.scene.pair_stride());
  CHECK(diff.ids + diff.depth + diff.color == 0);
  const u32 fullest = dynamic.renderer.stats().run_high;
  REQUIRE(fullest > 1);
  REQUIRE(fullest < dynamic.scene.pair_stride());
  // Runs exactly as long as the fullest: the same picture, nothing turned away, a shorter list.
  const u64 long_list = dynamic.scene.visible.size;
  dynamic.renderer.wait_idle();
  REQUIRE_MESSAGE(dynamic.scene.fit_runs(fullest, nullptr, &error), error);
  REQUIRE_MESSAGE(dynamic.scene.relayout(&error, nullptr), error);
  CHECK(dynamic.scene.run_capacity() == fullest);
  CHECK(dynamic.scene.visible.size < long_list);
  diff = draw("runs as long as the fullest run", 4);
  CHECK(diff.ids + diff.depth + diff.color == 0);
  CHECK(dynamic.renderer.stats().run_drops == 0);
  CHECK(dynamic.renderer.stats().cascade_run_drops == 0);
  // Half that: a run fills, the frame says how many appends it turned away, and since every frame
  // here is one somebody waits for, it grows the runs and is drawn again — the capture complete.
  dynamic.renderer.wait_idle();
  REQUIRE_MESSAGE(dynamic.scene.fit_runs(fullest / 2, nullptr, &error), error);
  REQUIRE_MESSAGE(dynamic.scene.relayout(&error, nullptr), error);
  const u64 drops_before = dynamic.renderer.stats().run_drops_total;
  const u64 redraws_before = dynamic.renderer.stats().run_redraws;
  diff = draw("runs half the fullest, the policy off", 1);
  const Stats& short_runs = dynamic.renderer.stats();
  CHECK(short_runs.run_drops_total > drops_before);  // the first attempt turned appends away
  CHECK(short_runs.run_drop_frames > 0);
  CHECK(short_runs.run_redraws > redraws_before);
  CHECK(short_runs.run_drops + short_runs.cascade_run_drops == 0);  // the frame returned drew all
  CHECK(dynamic.scene.run_capacity() > fullest / 2);
  CHECK(diff.ids + diff.depth + diff.color == 0);
  // **The first frame after a reset counts its drops** (R444). Two settled frames, one a slot, are
  // numbered 0 and 1 from a reset, and the frame after the next reset is 0 again in the slot that
  // last summed 0: a reset that keeps that number leaves the frame's drops out of the sums while
  // its redraw is counted.
  dynamic.renderer.reset_stats();
  for (u32 f = 0; f < 2; ++f)
    REQUIRE_MESSAGE(dynamic.renderer.render_offscreen(frame_at(k_eye), &error), error);
  REQUIRE(dynamic.renderer.stats().run_redraws == 0);  // two frames were two submissions
  dynamic.renderer.reset_stats();
  dynamic.renderer.wait_idle();
  REQUIRE_MESSAGE(dynamic.scene.fit_runs(fullest / 2, nullptr, &error), error);
  REQUIRE_MESSAGE(dynamic.scene.relayout(&error, nullptr), error);
  REQUIRE_MESSAGE(dynamic.renderer.render_offscreen(frame_at(k_eye), &error), error);
  CHECK(dynamic.renderer.stats().run_redraws > 0);
  CHECK(dynamic.renderer.stats().run_drops_total > 0);
  CHECK(dynamic.renderer.stats().run_drop_frames == dynamic.renderer.stats().run_redraws);
  // The policy on: nothing drops, and the picture is the loaded scene's.
  REQUIRE(tunables::apply_overrides("renderer.runs.by_frame=true"));
  diff = draw("the policy on again", 6);
  CHECK(dynamic.scene.run_capacity() > fullest / 2);
  CHECK(diff.ids + diff.depth + diff.color == 0);
  CHECK(dynamic.renderer.stats().run_drops + dynamic.renderer.stats().cascade_run_drops == 0);
}

// A tunable as it was before the case, put back whatever the case set it to (W156-2).
struct KeptTunable {
  tunables::Tunable* tunable = nullptr;
  std::string previous;
  explicit KeptTunable(const char* name) : tunable(tunables::find(name)) {
    REQUIRE_MESSAGE(tunable != nullptr, name);
    tunable->append_value(previous);
  }
  ~KeptTunable() {
    if (tunable != nullptr) (void)tunable->set_from_text(previous);
  }
};

// W156 (renderer.md, "The visible list's runs are sized by the frame"): a tail's arrival, before
// any frame has sized the runs, lays them out at the first bound when the stride is longer — until
// W156 at the stride, every run as long as every pair the tail could name — and the frames that
// fill the bound grow the runs and draw the loaded scene. With the bound at 0 the stride is kept.
TEST_CASE("dynamic instances: a tail's arrival lays the runs out at the first bound") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE(gpu.why);
    return;
  }
  const KeptTunable restore("renderer.runs.first_entries");
  RenderSettings settings;
  settings.raster = RasterMode::Auto;
  settings.shadows = ShadowMode::Cascaded;
  settings.occlusion = true;
  const Vector<SceneInstance> head = prefix();
  const Tile a = make_tile(101, tile_a());
  const Tile b = make_tile(202, tile_b());
  const Tile c = make_tile(303, tile_c());
  const Tile d = make_tile(404, tile_d());
  const Tile* all[] = {&a, &b, &c, &d};
  Vector<SceneInstance> tail;
  Vector<DynamicBlock> blocks;
  tail_of(std::span<const Tile* const>(all, 4), tail, blocks);
  const Vector<SceneInstance> whole = join({&head, &tail});
  std::string error;
  CapturedFrame expected;
  REQUIRE_MESSAGE(reference(gpu.device, std::span<const SceneInstance>(whole.data(), whole.size()),
                            settings, expected, error),
                  error);
  struct Arrival {
    u32 stride = 0;
    u32 capacity = 0;  // the runs as the arrival laid them out, before any frame
    u64 list_bytes = 0;
    u32 grown = 0;  // the runs after the frames
    u64 redraws = 0;
    u32 dropped = 0;  // in the frame returned
    Difference diff;
  };
  const auto arrive = [&](u32 first) {
    REQUIRE(tunables::apply_overrides("renderer.runs.first_entries=" + std::to_string(first)));
    Rig dynamic;
    REQUIRE_MESSAGE(
        dynamic.build(gpu.device, std::span<const SceneInstance>(head.data(), head.size()), true,
                      settings, 2),
        dynamic.error);
    REQUIRE_MESSAGE(dynamic.renderer.set_dynamic_instances(
                        std::span<const SceneInstance>(tail.data(), tail.size()),
                        std::span<const DynamicBlock>(blocks.data(), blocks.size()), &error),
                    error);
    Arrival out;
    out.stride = dynamic.scene.pair_stride();
    out.capacity = dynamic.scene.run_capacity();
    out.list_bytes = dynamic.scene.visible.size;
    for (u32 f = 0; f < 4; ++f)
      REQUIRE_MESSAGE(dynamic.renderer.render_offscreen(frame_at(k_eye), &error), error);
    CapturedFrame shot;
    REQUIRE_MESSAGE(dynamic.renderer.capture(frame_at(k_eye), channels(), shot, &error), error);
    out.diff = compare_through_tail(shot, dynamic.scene, expected);
    const Stats& s = dynamic.renderer.stats();
    out.grown = dynamic.scene.run_capacity();
    out.redraws = s.run_redraws;
    out.dropped = s.run_drops + s.cascade_run_drops;
    MESSAGE("first bound " << first << ": stride " << out.stride << ", runs of " << out.capacity
                           << " at the arrival (" << out.list_bytes << " bytes of list), "
                           << out.grown << " after the frames, fullest " << s.run_high << ", "
                           << out.redraws << " redraws; " << out.diff.ids << " id, "
                           << out.diff.depth << " depth and " << out.diff.color
                           << " colour differences");
    return out;
  };
  // One entry a run: whatever these frames draw fills it.
  constexpr u32 k_first = 1;
  const Arrival stride = arrive(0);
  CHECK(stride.capacity == stride.stride);  // the bound off: the arrival's runs at the stride
  CHECK(stride.diff.ids + stride.diff.depth + stride.diff.color == 0);
  REQUIRE(stride.stride > k_first);
  const Arrival bounded = arrive(k_first);
  CHECK(bounded.capacity == k_first);  // W156: at the bound; before it, at the stride
  // The list is its runs' entries and four words behind them (16 bytes): the frame's two drop
  // counts, the resolve's capped pixels (R213) and its smooth surfaces' reflection rays (R71)
  // (`GpuScene::make_run_buffer`).
  constexpr u64 k_tail_bytes = 4 * sizeof(u32);
  CHECK(bounded.list_bytes - k_tail_bytes ==
        (stride.list_bytes - k_tail_bytes) / stride.stride * k_first);
  CHECK(bounded.grown > k_first);  // the frames that filled it grew it
  CHECK(bounded.redraws > 0);      // and each such frame somebody waited for was drawn again
  CHECK(bounded.dropped == 0);
  CHECK(bounded.diff.ids + bounded.diff.depth + bounded.diff.color == 0);
}

// W156-2 (renderer.md, "A tail's arrival lays the runs out at a first bound"): the path a window
// takes — `begin_frame` and `submit_frame`, nobody waiting — hands back no frame with a dropped
// entry while the runs are at the first bound. With a bound of one entry the first frame after the
// arrival fills every run; `submit_frame` waits for it, grows the runs and draws it again before it
// returns, once, and the frames after it are drawn in flight at the grown runs. Each returned
// frame's drops are read after it (waited here only to read them; the renderer did not know).
TEST_CASE("dynamic instances: a frame drawn in flight at the first bound hands back no drop") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE(gpu.why);
    return;
  }
  const KeptTunable restore("renderer.runs.first_entries");
  RenderSettings settings;
  settings.raster = RasterMode::Auto;
  settings.shadows = ShadowMode::Cascaded;
  settings.occlusion = true;
  const Vector<SceneInstance> head = prefix();
  const Tile a = make_tile(101, tile_a());
  const Tile b = make_tile(202, tile_b());
  const Tile c = make_tile(303, tile_c());
  const Tile d = make_tile(404, tile_d());
  const Tile* all[] = {&a, &b, &c, &d};
  Vector<SceneInstance> tail;
  Vector<DynamicBlock> blocks;
  tail_of(std::span<const Tile* const>(all, 4), tail, blocks);
  const Vector<SceneInstance> whole = join({&head, &tail});
  std::string error;
  CapturedFrame expected;
  REQUIRE_MESSAGE(reference(gpu.device, std::span<const SceneInstance>(whole.data(), whole.size()),
                            settings, expected, error),
                  error);
  REQUIRE(tunables::apply_overrides("renderer.runs.first_entries=1"));
  Rig dynamic;
  REQUIRE_MESSAGE(
      dynamic.build(gpu.device, std::span<const SceneInstance>(head.data(), head.size()), true,
                    settings, 2),
      dynamic.error);
  // The arrival before any frame, as the world's first commit lands before a window's first frames
  // have come back round: past them, at this scene's size, the policy's first step (65,536 entries)
  // is already the whole stride, which no frame can overfill.
  REQUIRE_MESSAGE(dynamic.renderer.set_dynamic_instances(
                      std::span<const SceneInstance>(tail.data(), tail.size()),
                      std::span<const DynamicBlock>(blocks.data(), blocks.size()), &error),
                  error);
  REQUIRE(dynamic.scene.run_capacity() == 1);  // the arrival laid the runs out at the bound
  CHECK(dynamic.scene.runs_unmeasured());
  const Stats& s = dynamic.renderer.stats();
  const u64 measured_before = s.run_measured;
  u32 returned_drops = 0;
  for (u32 f = 0; f < 6; ++f) {
    dynamic.renderer.begin_frame();
    const u64 value = dynamic.renderer.submit_frame(frame_at(k_eye), &error);
    REQUIRE_MESSAGE(value != 0, error);
    REQUIRE(dynamic.renderer.wait(value));
    dynamic.renderer.collect_visible();
    returned_drops += s.run_drops + s.cascade_run_drops;
  }
  MESSAGE("runs of " << dynamic.scene.run_capacity() << " after the frames (stride "
                     << dynamic.scene.pair_stride() << "), fullest " << s.run_high << "; "
                     << s.run_measured - measured_before << " measured, " << s.run_redraws
                     << " redraws, " << s.run_drop_frames << " drawn frames dropped "
                     << s.run_drops_total << " entries; " << returned_drops
                     << " dropped in frames handed back");
  CHECK(returned_drops == 0);                    // W156-2: no frame handed back dropped
  CHECK(s.run_measured - measured_before == 1);  // measured once, at the arrival
  CHECK(!dynamic.scene.runs_unmeasured());       // and the runs are the frames' from there
  CHECK(s.run_drop_frames > 0);                  // the first attempt did drop, and was counted
  CHECK(s.run_redraws > 0);                      // and was drawn again
  CHECK(s.run_drop_frames == s.run_redraws);     // each dropping attempt once, and each redrawn
  CHECK(dynamic.scene.run_capacity() > 1);
  CapturedFrame shot;
  REQUIRE_MESSAGE(dynamic.renderer.capture(frame_at(k_eye), channels(), shot, &error), error);
  const Difference diff = compare_through_tail(shot, dynamic.scene, expected);
  CHECK(diff.ids + diff.depth + diff.color == 0);
}

// W156-2's signal branch (renderer.md, "No frame drawn at the first bound reaches a window with an
// entry dropped"): a presented frame names its present's semaphore as `FrameDesc::signal`, and
// `submit_frame` raises it exactly once on both of its paths — on the measured one by an empty
// submission behind the frame it waited for and drew again, on the other with the frame itself. A
// frame that then names the same semaphore as `FrameDesc::wait` completes only if it was raised (a
// binary semaphore waited on with no signal pending never completes: the case's timeout is the
// failure), and the one semaphore serves both pairs only if each raise was consumed by its wait.
// The semaphore is a public one: the acquire semaphore of a frame context the case makes and never
// submits through, as a window's swapchain acquire would be.
TEST_CASE("dynamic instances: a frame measured at the first bound raises its signal once") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE(gpu.why);
    return;
  }
  const KeptTunable restore("renderer.runs.first_entries");
  RenderSettings settings;
  settings.raster = RasterMode::Auto;
  settings.shadows = ShadowMode::Cascaded;
  settings.occlusion = true;
  const Vector<SceneInstance> head = prefix();
  const Tile a = make_tile(101, tile_a());
  const Tile b = make_tile(202, tile_b());
  const Tile c = make_tile(303, tile_c());
  const Tile d = make_tile(404, tile_d());
  const Tile* all[] = {&a, &b, &c, &d};
  Vector<SceneInstance> tail;
  Vector<DynamicBlock> blocks;
  tail_of(std::span<const Tile* const>(all, 4), tail, blocks);
  std::string error;
  gfx::FrameContext present;  // outlives both rigs: its semaphore is theirs to signal and wait on
  REQUIRE_MESSAGE(present.create(gpu.device, 1, &error), error);
  const gfx::SemaphoreHandle semaphore = present.acquire_semaphore();
  REQUIRE(semaphore.valid());
  // One pair: the frame after the arrival signals, the next waits. Returns how many frames the pair
  // measured (the stats' `run_measured`).
  const auto signal_then_wait = [&](Rig& rig) -> u64 {
    REQUIRE_MESSAGE(rig.renderer.set_dynamic_instances(
                        std::span<const SceneInstance>(tail.data(), tail.size()),
                        std::span<const DynamicBlock>(blocks.data(), blocks.size()), &error),
                    error);
    const u64 measured_before = rig.renderer.stats().run_measured;
    FrameDesc signalled = frame_at(k_eye);
    signalled.signal = semaphore;
    rig.renderer.begin_frame();
    const u64 first = rig.renderer.submit_frame(signalled, &error);
    REQUIRE_MESSAGE(first != 0, error);
    FrameDesc waiting = frame_at(k_eye);
    waiting.wait = semaphore;
    rig.renderer.begin_frame();
    const u64 second = rig.renderer.submit_frame(waiting, &error);
    REQUIRE_MESSAGE(second != 0, error);
    CHECK(second > first);
    CHECK(rig.renderer.wait(second));  // the wait was met: the first frame raised the semaphore
    return rig.renderer.stats().run_measured - measured_before;
  };
  // The bound at its default: past this scene's stride, so the arrival's runs are the stride's and
  // the frame is not measured; the frame itself carries the signal.
  {
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, std::span<const SceneInstance>(head.data(), head.size()),
                              true, settings, 2),
                    rig.error);
    CHECK(signal_then_wait(rig) == 0);
    CHECK(!rig.scene.runs_unmeasured());
  }
  // One entry a run: the first frame fills every run, is waited for and drawn again, and the empty
  // submission behind it raises the semaphore.
  REQUIRE(tunables::apply_overrides("renderer.runs.first_entries=1"));
  {
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, std::span<const SceneInstance>(head.data(), head.size()),
                              true, settings, 2),
                    rig.error);
    CHECK(signal_then_wait(rig) == 1);
    CHECK(rig.renderer.stats().run_redraws > 0);  // the measured path, not a frame that fit
    CHECK(!rig.scene.runs_unmeasured());
  }
}

// T137 (renderer.md, "At the cap the pairs are numbered again"). A world held at its pair cap: the
// cap is the load's pairs and the largest tail of the steps, to the pair, so every arrival's class
// slack passes it. Until T137 each such change laid every tile out again and wrote every slot; now
// the pairs alone are numbered again, the table sets copy the slots whose number moved without
// their top-level records, and the picture at every step is still the loaded scene's — by id,
// depth and colour, with the frames in flight reading the other sets.
TEST_CASE("dynamic instances: at the pair cap the pairs are numbered again, and no slot moves") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE(gpu.why);
    return;
  }
  RenderSettings settings;
  settings.raster = RasterMode::Hardware;
  settings.shadows = ShadowMode::Off;
  settings.occlusion = true;
  const Vector<SceneInstance> head = prefix();
  const Tile a = make_tile(101, tile_a());
  const Tile b = make_tile(202, tile_b());
  const Tile c = make_tile(303, tile_c());
  const Tile d = make_tile(404, tile_d());
  const Tile a2 = make_tile(101, tile_a2(false));
  // T154: the same steps under the cap too, where the holes c leaves behind are numbered again
  // rather than laid out again, and a tile that fits no free run but by its slots takes it.
  for (const bool at_cap : {true, false})
    for (const u32 frames_in_flight : {2u, 3u}) {
      Rig dynamic;
      REQUIRE_MESSAGE(
          dynamic.build(gpu.device, std::span<const SceneInstance>(head.data(), head.size()), true,
                        settings, frames_in_flight),
          dynamic.error);
      std::string error;
      Vector<SceneInstance> tail;
      Vector<DynamicBlock> blocks;
      // The largest tail, handed over once to count its pairs, and let go again.
      const Tile* largest[] = {&a2, &b, &c, &d};
      tail_of(std::span<const Tile* const>(largest, 4), tail, blocks);
      REQUIRE_MESSAGE(dynamic.renderer.set_dynamic_instances(
                          std::span<const SceneInstance>(tail.data(), tail.size()),
                          std::span<const DynamicBlock>(blocks.data(), blocks.size()), &error),
                      error);
      const u32 most = dynamic.scene.tile_layout().live_pairs();
      const Tile* none[] = {nullptr, nullptr, nullptr, nullptr};
      tail_of(std::span<const Tile* const>(none, 4), tail, blocks);
      REQUIRE_MESSAGE(dynamic.renderer.set_dynamic_instances(
                          std::span<const SceneInstance>(tail.data(), tail.size()),
                          std::span<const DynamicBlock>(blocks.data(), blocks.size()), &error),
                      error);
      if (at_cap) dynamic.scene.set_pair_limit(dynamic.scene.static_pair_count() + most);
      const TileStep steps[] = {
          {"a and c", {&a, &c, nullptr, nullptr}},
          {"c: a leaves a free run", {&c, nullptr, nullptr, nullptr}},
          {"c and d", {&c, &d, nullptr, nullptr}},
          {"b, c and d", {&b, &c, &d, nullptr}},
          {"a again, differently: the cap, to the pair", {&a2, &b, &c, &d}},
          {"b and d: c leaves", {&b, &d, nullptr, nullptr}},
          {"a, b and d: a takes c's slots", {&a, &b, &d, nullptr}},
          {"the largest again", {&a2, &b, &c, &d}},
      };
      const u64 compactions_before = dynamic.scene.compactions();
      const u64 tight_before = dynamic.renderer.stats().tiles.tight;
      const u64 written_before = dynamic.renderer.stats().tiles.slots_written;
      const u64 staged_before = dynamic.renderer.stats().tiles.table_slots;
      for (const TileStep& step : steps) {
        tail_of(std::span<const Tile* const>(step.tiles, 4), tail, blocks);
        REQUIRE_MESSAGE(dynamic.renderer.set_dynamic_instances(
                            std::span<const SceneInstance>(tail.data(), tail.size()),
                            std::span<const DynamicBlock>(blocks.data(), blocks.size()), &error),
                        error);
        REQUIRE_MESSAGE(dynamic.scene.validate_tables(&error), error);
        REQUIRE(dynamic.scene.pair_count() <= dynamic.scene.pair_limit());
        for (u32 f = 0; f < 3; ++f) {
          REQUIRE_MESSAGE(
              dynamic.renderer.render_offscreen(
                  frame_at(k_eye + Vec3{static_cast<f32>(f) - 1.0f, 0.0f, 0.0f}), &error),
              error);
        }
        CapturedFrame shot;
        REQUIRE_MESSAGE(dynamic.renderer.capture(frame_at(k_eye), channels(), shot, &error), error);
        const Vector<SceneInstance> whole = join({&head, &tail});
        CapturedFrame expected;
        REQUIRE_MESSAGE(
            reference(gpu.device, std::span<const SceneInstance>(whole.data(), whole.size()),
                      settings, expected, error),
            error);
        const Difference diff = compare_through_tail(shot, dynamic.scene, expected);
        MESSAGE(frames_in_flight << " in flight, at a cap of " << dynamic.scene.pair_limit() << ", "
                                 << std::string(step.what) << ": "
                                 << dynamic.scene.tile_layout().block_count() << " blocks, "
                                 << dynamic.scene.tile_layout().free_count() << " free, "
                                 << dynamic.scene.pair_count() << " pairs, numbered again "
                                 << dynamic.renderer.stats().tiles.tight - tight_before
                                 << " times so far; " << diff.ids << " id, " << diff.depth
                                 << " depth and " << diff.color << " colour differences");
        CHECK(shot.covered == expected.covered);
        CHECK(diff.ids == 0);
        CHECK(diff.depth == 0);
        CHECK(diff.color == 0);
      }
      // Never answered by laying everything out again (T137 had one, the holes' when c left and
      // 6,900 of the 7,000 pairs were free; why T154 has none is below).
      const u64 numbered = dynamic.renderer.stats().tiles.tight - tight_before;
      MESSAGE(std::string(at_cap ? "at" : "under")
              << " the cap, " << frames_in_flight << " in flight: numbered " << numbered
              << " times");
      CHECK(dynamic.scene.compactions() - compactions_before == 0);
      // Under the cap b goes to the end (a's free run holds its slots but not its pairs, and a few
      // free slots are no reason to number every pair after it), so c, leaving, leaves 6,900 pairs
      // of holes in the middle: numbered again, where T137 laid everything out again. At the cap b
      // takes a's run by its slots, numbered behind it, so c is the last block and leaves no
      // holes; with the first arrival, a again at the cap to the pair and the largest again, four.
      CHECK(numbered == (at_cap ? 4u : 1u));
      // What the sets staged against what the changes wrote: a numbering stages no record (T154).
      const u64 written = dynamic.renderer.stats().tiles.slots_written - written_before;
      const u64 staged = dynamic.renderer.stats().tiles.table_slots - staged_before;
      MESSAGE(written << " slots written, " << staged << " staged");
      // And the same changes on consecutive frames, none waited for.
      for (const TileStep& step : steps) {
        tail_of(std::span<const Tile* const>(step.tiles, 4), tail, blocks);
        REQUIRE_MESSAGE(dynamic.renderer.set_dynamic_instances(
                            std::span<const SceneInstance>(tail.data(), tail.size()),
                            std::span<const DynamicBlock>(blocks.data(), blocks.size()), &error),
                        error);
        dynamic.renderer.begin_frame();
        REQUIRE_MESSAGE(dynamic.renderer.submit_frame(frame_at(k_eye), &error) != 0, error);
      }
      CapturedFrame shot;
      REQUIRE_MESSAGE(dynamic.renderer.capture(frame_at(k_eye), channels(), shot, &error), error);
      const Vector<SceneInstance> whole = join({&head, &tail});
      CapturedFrame expected;
      REQUIRE_MESSAGE(
          reference(gpu.device, std::span<const SceneInstance>(whole.data(), whole.size()),
                    settings, expected, error),
          error);
      const Difference diff = compare_through_tail(shot, dynamic.scene, expected);
      CHECK(diff.ids == 0);
      CHECK(diff.depth == 0);
      CHECK(diff.color == 0);
    }
}

TEST_CASE("dynamic instances: the pair expansion's push constants are the shader's") {
  gfx::ShaderLibrary library;
  std::string error;
  REQUIRE_MESSAGE(library.create(nullptr, &error), error);
  library.add_embedded("pair_expand", shaders::k_pair_expand_spirv,
                       shaders::k_pair_expand_spirv_size);
  const gfx::Shader* shader = library.get("pair_expand", &error);
  REQUIRE_MESSAGE(shader != nullptr, error);
  CHECK(shader->reflection.push_constant_bytes == sizeof(PairExpandParams));
  // The three entry points the one block drives (T154: the numbering by runs and its expansion).
  for (const char* name : {"pair_expand_main", "pair_shift_main", "pair_expand_runs_main"}) {
    const gfx::ShaderEntryPoint* entry = shader->reflection.entry(name);
    REQUIRE_MESSAGE(entry != nullptr, name);
    CHECK(entry->local_size[0] == k_pair_expand_workgroup);
  }
}

TEST_CASE("dynamic instances: a scene read whole refuses a tail, and a dynamic one is traced") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE(gpu.why);
    return;
  }
  const Vector<SceneInstance> head = prefix();
  const Vector<SceneInstance> a = tile_a();
  RenderSettings settings;
  settings.shadows = ShadowMode::Off;
  Rig whole;
  REQUIRE_MESSAGE(whole.build(gpu.device, std::span<const SceneInstance>(head.data(), head.size()),
                              false, settings),
                  whole.error);
  std::string error;
  CHECK_FALSE(whole.renderer.set_dynamic_instances(
      std::span<const SceneInstance>(a.data(), a.size()), &error));
  CHECK(error.find("not loaded to take instances") != std::string::npos);
  CHECK(whole.scene.instance_count() == head.size());

  // Since 2026-10-12 a dynamic scene is traced (its tail's blocks write their own top-level
  // records; streamed_tail_tests.cpp holds the pictures): the ray path and traced shadows stay.
  // What is resolved away, with a warning, is a deformed tail (`--deform`) and cluster templates.
  SceneData data;
  REQUIRE(make_scene(std::span<const SceneInstance>(head.data(), head.size()), true, data, error));
  gfx::DeviceFeatures traced = gpu.device.features();
  traced.cluster_acceleration_structure = true;
  traced.ray_query = true;
  RenderSettings rt;
  rt.raster = RasterMode::RayTrace;
  rt.shadows = ShadowMode::RayTraced;
  rt.deform = true;
  rt.rt_templates = true;
  ResolvedSettings resolved;
  resolve_settings(rt, traced, &data, resolved);
  CHECK(resolved.ray_path);
  CHECK(resolved.rt_chain);
  CHECK(resolved.shadows);
  CHECK_FALSE(resolved.settings.deform);
  CHECK_FALSE(resolved.settings.rt_templates);
}

TEST_CASE("dynamic instances: the pair cap and the placement need no device") {
  SceneData data;
  std::string error;
  const Vector<SceneInstance> head = prefix();
  REQUIRE(make_scene(std::span<const SceneInstance>(head.data(), head.size()), true, data, error));
  const u32 box = data.parts[0].cluster_count;
  const Vector<SceneInstance> a = tile_a();
  u32 end = 0;
  REQUIRE(pairs_after(data, data.pair_count, std::span<const SceneInstance>(a.data(), a.size()),
                      k_max_pairs, end, &error));
  CHECK(end == data.pair_count + 6 * box);
  // A budget of the caller's own is the same check.
  CHECK_FALSE(pairs_after(data, data.pair_count, std::span<const SceneInstance>(a.data(), a.size()),
                          data.pair_count + box, end, &error));
  CHECK(error.find("past") != std::string::npos);
  // Past the visibility id's 2^24: the prefix sum is checked before anything is allocated.
  CHECK_FALSE(pairs_after(data, k_max_pairs - box + 1, std::span<const SceneInstance>(a.data(), 1),
                          k_max_pairs, end, &error));
  // A mesh the scene has not, and a skinned instance, are refused by the placement.
  SceneInstance stray = placed(7, Vec3{}, 1.0f);
  CHECK_FALSE(pairs_after(data, 0, std::span<const SceneInstance>(&stray, 1), k_max_pairs, end));
  gfx::InstanceDesc desc;
  CHECK_FALSE(make_instance(data, stray, 0, desc, &error));
  SceneInstance skinned = placed(0, Vec3{}, 1.0f);
  skinned.joints = 4;
  CHECK_FALSE(make_instance(data, skinned, 0, desc, &error));
  // The placement is the load's: the fit, then the transform, at the pair given.
  data.mesh_fit[0] = scaling(Vec3{2.0f, 2.0f, 2.0f});
  REQUIRE(make_instance(data, placed(0, Vec3{1.0f, 0.0f, 0.0f}, 3.0f), 40, desc, &error));
  CHECK(desc.first_pair == 40);
  CHECK(desc.scale_max == doctest::Approx(6.0f));
  CHECK(desc.mesh == 0);
}

// ---- a skinned loaded instance beside the tail (renderer.md, "The pool and the chain over the
// tail"; roadmap R84) ---------------------------------------------------------------------------
//
// Until 2026-10-18 `GpuScene::create` refused a scene whose instances come and go if any of its
// instances was skinned or morphed — the test game's two actors and its prop tail could not be
// one scene, so its animation was off. The deform table is laid out once, for the load's instances,
// whose slots never move; the tail is placed rigid; the pool's per-frame blocks follow whatever the
// cull emits. So a scene with a bending two-bone bar among its loaded instances takes a tail of
// boxes, draws the bar through the pool and the boxes rigid, builds the chain over both, and is the
// picture of the same instances loaded whole — while a skinned instance handed over in the tail is
// refused alone, by name.
namespace {

struct Bar {
  anim::Skeleton skeleton;
  MeshSource mesh;
  Vector<geometry::SkinBinding> bindings;  // parallel to the mesh's positions
};

// The two-bone bar of renderer_tests.cpp: a square column 2 high in 32 slices, bound root to tip
// by height with a ramp between the quarter and three-quarter marks.
void build_bar(Bar& bar) {
  bar.skeleton.resize(2);
  bar.skeleton.names[0] = "root";
  bar.skeleton.names[1] = "tip";
  bar.skeleton.parents[0] = anim::k_no_joint;
  bar.skeleton.parents[1] = 0;
  bar.skeleton.local_bind[0] = Transform3::identity();
  bar.skeleton.local_bind[1] = Transform3::identity();
  bar.skeleton.local_bind[1].position = Vec3{0.0f, 1.0f, 0.0f};
  anim::compute_inverse_bind(bar.skeleton);
  constexpr u32 k_rings = 33;
  const f32 h = 0.25f;
  const Vec3 ring[4] = {Vec3{-h, 0, -h}, Vec3{h, 0, -h}, Vec3{h, 0, h}, Vec3{-h, 0, h}};
  for (u32 r = 0; r < k_rings; ++r) {
    const f32 t = static_cast<f32>(r) / static_cast<f32>(k_rings - 1);
    const f32 tip = t < 0.25f ? 0.0f : (t > 0.75f ? 1.0f : (t - 0.25f) * 2.0f);
    const u32 joints[4] = {0, 1, 0, 0};
    const f32 weights[4] = {1.0f - tip, tip, 0.0f, 0.0f};
    const geometry::SkinBinding binding = geometry::make_skin_binding(joints, weights);
    for (const Vec3& c : ring) {
      bar.mesh.positions.push_back(Vec3{c.x, 2.0f * t, c.z});
      bar.mesh.normals.push_back(normalize(Vec3{c.x, 0.0f, c.z}));
      bar.bindings.push_back(binding);
    }
  }
  for (u32 r = 0; r + 1 < k_rings; ++r) {
    for (u32 c = 0; c < 4; ++c) {
      const u32 a = r * 4 + c;
      const u32 b = r * 4 + (c + 1) % 4;
      const u32 tri[6] = {a, a + 4, b, b, a + 4, b + 4};  // counter-clockwise seen from outside
      for (const u32 i : tri)
        bar.mesh.indices.push_back(i);
    }
  }
  const u32 top = (k_rings - 1) * 4;
  const u32 caps[12] = {0, 2, 1, 0, 3, 2, top, top + 1, top + 2, top, top + 2, top + 3};
  for (const u32 i : caps)
    bar.mesh.indices.push_back(i);
}

// The bar's skinning matrices for a bend of the tip joint by `degrees` about +z.
void bend(const Bar& bar, f32 degrees, Vector<anim::JointMatrix>& out) {
  anim::Pose pose;
  anim::rest_pose(bar.skeleton, pose);
  pose.rotation[1] = quat_from_axis_angle(Vec3{0.0f, 0.0f, 1.0f}, radians(degrees));
  Vector<Mat4> model(bar.skeleton.joint_count(), Mat4::identity());
  anim::local_to_model(bar.skeleton, pose, std::span<Mat4>(model.data(), model.size()));
  out.resize(bar.skeleton.joint_count());
  anim::skinning_matrices(
      std::span<const Mat4>(model.data(), model.size()),
      std::span<const Mat4>(bar.skeleton.inverse_bind.data(), bar.skeleton.inverse_bind.size()),
      std::span<anim::JointMatrix>(out.data(), out.size()));
}

// Where the bar stands unless a case moves it: on the ground beside the box.
const Vec3 k_bar_at{-3.0f, -1.0f, 1.0f};

// The bar's placement standing at `at`: what the load places and what a move hands over.
SceneInstance bar_placement(Vec3 at) {
  SceneInstance standing = placed(0, at, 1.5f, 0.4f);
  standing.bounds_padding = 1.0f;  // a bend of the tip moves no vertex further than this
  return standing;
}

// Three meshes — the deforming one in `parts[0]`, the box and the ground, which are built here —
// and the instances: `first`, of the deforming mesh with `joints` joints (none for a morphed one),
// then `others` (meshes 1 and 2), placed as the tail is.
bool make_deformed_scene(geometry::ClusterLodMesh (&parts)[3], const SceneInstance& first,
                         u32 joints, std::span<const SceneInstance> others, bool dynamic,
                         SceneData& out, std::string& error) {
  if (!leaves_as_roots(box_mesh(), parts[1], error)) return false;
  if (!leaves_as_roots(sheet_mesh(), parts[2], error)) return false;
  if (!geometry::merge_cluster_meshes(std::span<const geometry::ClusterLodMesh>(parts, 3), out.lod,
                                      out.parts, &error)) {
    return false;
  }
  for (u32 m = 0; m < 3; ++m) {
    SourceMesh source;
    source.part_material.push_back(-1);
    source.part_of_cluster.resize(out.parts[m].cluster_count, 0u);
    out.sources.push_back(std::move(source));
    out.mesh_fit.push_back(Mat4::identity());
  }
  const auto add = [&](const SceneInstance& source, u32 bones) {
    gfx::InstanceDesc instance;
    std::string why;
    if (!make_instance(out, source, out.pair_count, instance, &why)) {
      error = why;
      return false;
    }
    out.pair_count += out.parts[source.mesh].cluster_count;
    out.instances.push_back(instance);
    out.instance_joints.push_back(bones);
    out.skinned_instances += bones > 0 ? 1u : 0u;
    return true;
  };
  if (!add(first, joints)) return false;
  for (const SceneInstance& source : others) {
    if (!add(source, 0)) return false;
  }
  out.max_joints = joints;
  out.dynamic = dynamic;
  update_scene_bounds(out);
  out.center = WorldPos{};
  out.radius = 14.0f;
  return true;
}

// The bar's scene: the bar skinned with two joints and first, so that the merged mesh carries a
// skin, standing at `bar_at`.
bool make_skinned_scene(const Bar& bar, std::span<const SceneInstance> others, bool dynamic,
                        Vec3 bar_at, SceneData& out, std::string& error) {
  geometry::ClusterLodMesh parts[3];
  geometry::AttributeSource attributes;
  attributes.normals = std::span<const Vec3>(bar.mesh.normals.data(), bar.mesh.normals.size());
  attributes.skin =
      std::span<const geometry::SkinBinding>(bar.bindings.data(), bar.bindings.size());
  attributes.joint_count = bar.skeleton.joint_count();
  if (!geometry::build_cluster_lod(
          std::span<const Vec3>(bar.mesh.positions.data(), bar.mesh.positions.size()),
          std::span<const u32>(bar.mesh.indices.data(), bar.mesh.indices.size()),
          geometry::ClusterLodOptions{}, parts[0], &error, attributes)) {
    return false;
  }
  return make_deformed_scene(parts, bar_placement(bar_at), 2, others, dynamic, out, error);
}

// The same scene, its tail able to come and go, with a sphere of four morph channels for the bar:
// motion_tests.cpp's ball, which is local to that file.
bool make_morphed_scene(std::span<const SceneInstance> others, SceneData& out, std::string& error) {
  geometry::MorphFixtureOptions options;
  options.segments = 48;
  options.rings = 24;
  options.channels = 4;
  options.falloff = 0.4f;
  options.amplitude = 0.25f;
  geometry::MorphFixtureMesh ball;
  geometry::build_morph_sphere(options, ball);
  geometry::ClusterLodMesh parts[3];
  geometry::AttributeSource attributes;
  attributes.normals = std::span<const Vec3>(ball.normals.data(), ball.normals.size());
  attributes.morph =
      std::span<const geometry::MorphChannelSource>(ball.morph.data(), ball.morph.size());
  if (!geometry::build_cluster_lod(
          std::span<const Vec3>(ball.positions.data(), ball.positions.size()),
          std::span<const u32>(ball.indices.data(), ball.indices.size()),
          geometry::ClusterLodOptions{}, parts[0], &error, attributes)) {
    return false;
  }
  return make_deformed_scene(parts, placed(0, Vec3{-3.0f, 0.5f, 0.5f}, 1.0f), 0, others, true, out,
                             error);
}

// A list of the box-and-ground scene's instances on this scene's mesh numbers.
Vector<SceneInstance> renumbered(const Vector<SceneInstance>& list) {
  Vector<SceneInstance> out = list;
  for (SceneInstance& i : out)
    i.mesh += 1;
  return out;
}

struct SkinnedRig {
  SceneData data;
  ResolvedSettings resolved;
  GpuScene scene;
  SceneRenderer renderer;
  std::string error;
  bool build(const gfx::Device& device, const Bar& bar, std::span<const SceneInstance> others,
             bool dynamic, const RenderSettings& settings, Vec3 bar_at = k_bar_at,
             u32 frames_in_flight = 2) {
    if (!make_skinned_scene(bar, others, dynamic, bar_at, data, error)) return false;
    return finish(device, settings, frames_in_flight);
  }
  // The same from a `SceneData` the caller filled in itself (the morphed sphere's).
  bool finish(const gfx::Device& device, const RenderSettings& settings, u32 frames_in_flight) {
    resolve_settings(settings, device.features(), &data, resolved);
    if (!scene.create(device, data, resolved, &error)) return false;
    SceneRenderer::Desc rd;
    rd.width = k_width;
    rd.height = k_height;
    rd.frames_in_flight = frames_in_flight;
    return renderer.create(device, scene, resolved, rd, &error);
  }
};

}  // namespace

TEST_CASE("dynamic instances: a skinned loaded instance beside the tail draws through the pool") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE(gpu.why);
    return;
  }
  Bar bar;
  build_bar(bar);
  Vector<anim::JointMatrix> matrices;
  bend(bar, 40.0f, matrices);
  const InstanceJoints runs[1] = {{0, 2}};  // the bar is instance 0
  const auto posed = [&]() {
    FrameDesc frame = frame_at(k_eye);
    frame.joints = std::span<const anim::JointMatrix>(matrices.data(), matrices.size());
    frame.instance_joints = std::span<const InstanceJoints>(runs, 1);
    return frame;
  };
  const Vector<SceneInstance> head = renumbered(prefix());
  const Vector<SceneInstance> a = renumbered(tile_a());
  const Vector<SceneInstance> whole = join({&head, &a});
  // No shadows, the cascaded maps, and where the device traces, traced shadows with the casters,
  // so the chain is built over the bar's pool blocks and the tail's rigid boxes.
  const bool traces =
      gpu.device.features().cluster_acceleration_structure && gpu.device.features().ray_query;
  const ShadowMode modes[3] = {ShadowMode::Off, ShadowMode::Cascaded, ShadowMode::RayTraced};
  for (const ShadowMode mode : modes) {
    if (mode == ShadowMode::RayTraced && !traces) continue;
    CAPTURE(static_cast<u32>(mode));
    RenderSettings settings;
    settings.shadows = mode;
    settings.occlusion = false;

    SkinnedRig dynamic;
    REQUIRE_MESSAGE(
        dynamic.build(gpu.device, bar, std::span<const SceneInstance>(head.data(), head.size()),
                      true, settings),
        dynamic.error);
    REQUIRE(dynamic.scene.dynamic());
    REQUIRE(dynamic.scene.skinned());
    REQUIRE(dynamic.resolved.deform_pass);
    CHECK(dynamic.resolved.rt_chain == (mode == ShadowMode::RayTraced));
    SkinnedRig loaded_head;
    REQUIRE_MESSAGE(
        loaded_head.build(gpu.device, bar, std::span<const SceneInstance>(head.data(), head.size()),
                          false, settings),
        loaded_head.error);
    SkinnedRig loaded_whole;
    REQUIRE_MESSAGE(loaded_whole.build(gpu.device, bar,
                                       std::span<const SceneInstance>(whole.data(), whole.size()),
                                       false, settings),
                    loaded_whole.error);

    std::string error;
    CapturedFrame bare;
    CapturedFrame bare_expected;
    REQUIRE_MESSAGE(dynamic.renderer.capture(posed(), channels(), bare, &error), error);
    REQUIRE_MESSAGE(loaded_head.renderer.capture(posed(), channels(), bare_expected, &error),
                    error);
    const u32 bar_entries = dynamic.renderer.stats().deform_entries;
    const Difference d0 = compare(bare, bare_expected);
    // The bar is in the picture, bent: its pixels.
    u32 bar_pixels = 0;
    for (u32 p = 0; p < bare.width * bare.height; ++p)
      bar_pixels += bare.ids[u64{p} * k_id_words] == 0 ? 1u : 0u;
    MESSAGE("no tail: the bar over " << bar_pixels << " pixels from " << bar_entries
                                     << " pool entries; " << d0.ids << " id, " << d0.depth
                                     << " depth and " << d0.color << " colour differences");
    CHECK(bar_pixels > 100);
    CHECK(bar_entries > 0);
    CHECK(d0.ids == 0);
    CHECK(d0.depth == 0);
    CHECK(d0.color == 0);

    // The tail: six boxes, which grow the stride, so the pool's slot table and the chain are laid
    // out again with a skinned instance among the loaded ones.
    REQUIRE_MESSAGE(dynamic.renderer.set_dynamic_instances(
                        std::span<const SceneInstance>(a.data(), a.size()), &error),
                    error);
    CapturedFrame shot;
    CapturedFrame expected;
    REQUIRE_MESSAGE(dynamic.renderer.capture(posed(), channels(), shot, &error), error);
    REQUIRE_MESSAGE(loaded_whole.renderer.capture(posed(), channels(), expected, &error), error);
    const Difference d = compare(shot, expected);
    u32 tail_pixels = 0;
    for (u32 p = 0; p < shot.width * shot.height; ++p) {
      const u32 instance = shot.ids[u64{p} * k_id_words];
      tail_pixels += instance != k_no_id && instance > head.size() ? 1u : 0u;
    }
    MESSAGE("with the tail: " << dynamic.scene.instance_count() << " instances, stride "
                              << dynamic.scene.pair_stride() << ", " << tail_pixels
                              << " tail pixels, " << dynamic.renderer.stats().deform_entries
                              << " pool entries; " << d.ids << " id, " << d.depth << " depth and "
                              << d.color << " colour differences against the scene loaded whole");
    CHECK(tail_pixels > 200);
    CHECK(d.ids == 0);
    CHECK(d.depth == 0);
    // Traced, this is also the case that found the chain's capacity ceiling frozen at the load's
    // prefix: the tail's frames wanted 70 structures of a chain held at 21, dropped ten instances a
    // frame, and shadowed 2,619 pixels otherwise than the scene loaded whole (scene_renderer.cpp,
    // `set_dynamic_instances`).
    CHECK(d.color == 0);
    if (mode == ShadowMode::RayTraced) {
      CHECK(dynamic.renderer.stats().rt.capacity >= dynamic.renderer.stats().rt.wanted);
    }
    // The tail's boxes are rigid: the pool holds the bar's entries and nothing more.
    CHECK(dynamic.renderer.stats().deform_entries == bar_entries);
    CHECK(loaded_whole.renderer.stats().deform_entries == bar_entries);

    // A skinned instance in the tail is refused alone, by name, and the scene is as it was.
    Vector<SceneInstance> skinned_tail = a;
    SceneInstance actor = placed(0, Vec3{5.0f, -1.0f, 4.0f}, 1.0f);
    actor.joints = 2;
    skinned_tail.push_back(actor);
    CHECK_FALSE(dynamic.renderer.set_dynamic_instances(
        std::span<const SceneInstance>(skinned_tail.data(), skinned_tail.size()), &error));
    MESSAGE("refused: " << error);
    CHECK(error.find("tail instance 6") != std::string::npos);
    CHECK(error.find("is skinned") != std::string::npos);
    CHECK(dynamic.scene.dynamic_instance_count() == a.size());
    CapturedFrame after;
    REQUIRE_MESSAGE(dynamic.renderer.capture(posed(), channels(), after, &error), error);
    const Difference kept = compare(shot, after);
    CHECK(kept.ids == 0);
    CHECK(kept.depth == 0);
    CHECK(kept.color == 0);
  }
}

// **A loaded instance moved in a dynamic scene** (roadmap S88's remainder; renderer.md, "Instances
// that come and go"): the test game's actors are skinned instances its scene file names, and its
// props make the scene dynamic. A move there rides the next frame's flip to a table set no frame in
// flight reads, as a tail block's change does, and waits for nothing. Here the bar walks along a
// line, a step a frame for ten frames, while tiles of boxes arrive, leave and come back in blocks
// of their own; each frame it is moved twice — half a step, a frame submitted and not waited for,
// then the rest — and the frame captured after the second is compared word for word with the
// scene loaded whole with the bar where it now stands and the tail of that frame.
TEST_CASE(
    "dynamic instances: a loaded skinned instance moved every frame among tiles that come and go "
    "draws the loaded scene") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE(gpu.why);
    return;
  }
  Bar bar;
  build_bar(bar);
  Vector<anim::JointMatrix> matrices;
  bend(bar, 40.0f, matrices);
  const InstanceJoints runs[1] = {{0, 2}};  // the bar is instance 0
  const auto posed = [&]() {
    FrameDesc frame = frame_at(k_eye);
    frame.joints = std::span<const anim::JointMatrix>(matrices.data(), matrices.size());
    frame.instance_joints = std::span<const InstanceJoints>(runs, 1);
    return frame;
  };
  const Vector<SceneInstance> head = renumbered(prefix());
  const Tile ta = make_tile(101, renumbered(tile_a()));
  const Tile tb = make_tile(202, renumbered(tile_b()));
  const Tile td = make_tile(404, renumbered(tile_d()));
  struct Step {
    const Tile* tiles[3];
  };
  const Step steps[10] = {
      {{&ta, nullptr, nullptr}}, {{&ta, &tb, nullptr}},         {{&tb, nullptr, nullptr}},
      {{&tb, &td, nullptr}},     {{&td, nullptr, nullptr}},     {{&td, &ta, nullptr}},
      {{&td, &ta, nullptr}},     {{nullptr, nullptr, nullptr}}, {{&tb, nullptr, nullptr}},
      {{&ta, &tb, &td}},
  };
  // Along +x in front of the box, 0.6 m a frame.
  const auto bar_at = [](f32 step) { return Vec3{-3.0f + 0.6f * step, -1.0f, 1.8f}; };
  const bool traces =
      gpu.device.features().cluster_acceleration_structure && gpu.device.features().ray_query;
  const ShadowMode modes[3] = {ShadowMode::Off, ShadowMode::Cascaded, ShadowMode::RayTraced};
  for (const ShadowMode mode : modes) {
    if (mode == ShadowMode::RayTraced && !traces) continue;
    CAPTURE(static_cast<u32>(mode));
    RenderSettings settings;
    settings.shadows = mode;
    settings.occlusion = false;
    SkinnedRig dynamic;
    REQUIRE_MESSAGE(
        dynamic.build(gpu.device, bar, std::span<const SceneInstance>(head.data(), head.size()),
                      true, settings, bar_at(0.0f)),
        dynamic.error);
    REQUIRE(dynamic.scene.dynamic());
    REQUIRE(dynamic.resolved.deform_pass);
    std::string error;
    Vector<SceneInstance> tail;
    Vector<DynamicBlock> blocks;
    f32 first_centre = 0.0f;
    f32 last_centre = 0.0f;
    for (u32 k = 0; k < 10; ++k) {
      CAPTURE(k);
      tail_of(std::span<const Tile* const>(steps[k].tiles, 3), tail, blocks);
      REQUIRE_MESSAGE(dynamic.renderer.set_dynamic_instances(
                          std::span<const SceneInstance>(tail.data(), tail.size()),
                          std::span<const DynamicBlock>(blocks.data(), blocks.size()), &error),
                      error);
      const u32 index = 0;
      const f32 at = static_cast<f32>(k) + 1.0f;
      const SceneInstance half = bar_placement(bar_at(at - 0.5f));
      REQUIRE_MESSAGE(
          dynamic.renderer.move_instances(std::span<const u32>(&index, 1),
                                          std::span<const SceneInstance>(&half, 1), &error),
          error);
      dynamic.renderer.begin_frame();
      REQUIRE_MESSAGE(dynamic.renderer.submit_frame(posed(), &error) != 0, error);
      // With that frame in flight: the rest of the step.
      const SceneInstance full = bar_placement(bar_at(at));
      REQUIRE_MESSAGE(
          dynamic.renderer.move_instances(std::span<const u32>(&index, 1),
                                          std::span<const SceneInstance>(&full, 1), &error),
          error);
      REQUIRE_MESSAGE(dynamic.scene.validate_tables(&error), error);
      CapturedFrame shot;
      REQUIRE_MESSAGE(dynamic.renderer.capture(posed(), channels(), shot, &error), error);

      const Vector<SceneInstance> whole = join({&head, &tail});
      SkinnedRig loaded;
      REQUIRE_MESSAGE(
          loaded.build(gpu.device, bar, std::span<const SceneInstance>(whole.data(), whole.size()),
                       false, settings, bar_at(at)),
          loaded.error);
      CapturedFrame expected;
      REQUIRE_MESSAGE(loaded.renderer.capture(posed(), channels(), expected, &error), error);
      const Difference d = compare_through_tail(shot, dynamic.scene, expected);
      u32 bar_pixels = 0;
      u32 tail_pixels = 0;
      f32 centre = 0.0f;
      for (u32 p = 0; p < shot.width * shot.height; ++p) {
        const u32 instance = shot.ids[u64{p} * k_id_words];
        if (instance == 0) {
          ++bar_pixels;
          centre += static_cast<f32>(p % shot.width);
        }
        tail_pixels +=
            instance != k_no_id && instance >= dynamic.scene.static_instance_count() ? 1u : 0u;
      }
      centre = bar_pixels > 0 ? centre / static_cast<f32>(bar_pixels) : -1.0f;
      MESSAGE("shadows " << static_cast<u32>(mode) << ", frame " << k << ": the bar at x "
                         << bar_at(at).x << " over " << bar_pixels << " pixels (centre column "
                         << centre << "), " << tail.size() << " tail instances in " << blocks.size()
                         << " blocks over " << tail_pixels << " pixels; " << d.ids << " id, "
                         << d.depth << " depth and " << d.color
                         << " colour differences against the scene loaded whole");
      CHECK(bar_pixels > 50);  // 70 at x = 0.6, behind tile a's box at (0, 0.5, 4)
      CHECK((tail_pixels > 100) == !tail.empty());
      CHECK(shot.covered == expected.covered);
      CHECK(d.ids == 0);
      CHECK(d.depth == 0);
      CHECK(d.color == 0);
      if (k == 0) first_centre = centre;
      last_centre = centre;
    }
    // The bar walked: 5.4 m to the right, which the boxes in front of it hide only in part.
    MESSAGE("the bar's pixels moved from column " << first_centre << " to " << last_centre);
    CHECK(last_centre - first_centre > 40.0f);
    // A tail slot is the tail's to place, and a placement of another mesh is refused; neither
    // moves anything.
    const u32 slot = dynamic.scene.static_instance_count();
    const SceneInstance box = placed(1, Vec3{}, 1.0f);
    CHECK_FALSE(dynamic.renderer.move_instances(std::span<const u32>(&slot, 1),
                                                std::span<const SceneInstance>(&box, 1), &error));
    MESSAGE("refused: " << error);
    CHECK(error.find("dynamic tail") != std::string::npos);
    const u32 index = 0;
    CHECK_FALSE(dynamic.renderer.move_instances(std::span<const u32>(&index, 1),
                                                std::span<const SceneInstance>(&box, 1), &error));
    CHECK(error.find("a mesh it is not") != std::string::npos);
  }
}

namespace {

// A frame step that refuses one recording when told to: the steps are recorded after the frame has
// flipped to its table set and emptied that set's runs (`record_frame`, `prepare_tables`).
struct RefuseOnce {
  bool refuse = false;
  u32 refused = 0;
};

bool refuse_once_step(const FrameStepContext&, void* user, std::string* error) {
  RefuseOnce& step = *static_cast<RefuseOnce*>(user);
  if (!step.refuse) return true;
  step.refuse = false;
  ++step.refused;
  if (error != nullptr) *error = "the test step refused";
  return false;
}

}  // namespace

// **A morphed instance's padding outlives a refused recording in a streamed scene** (roadmap R425;
// renderer.md, "A changed shape is told a place at a time"). A changed shape raises the padding its
// spheres are culled by, which is in the instance's record, and every table set is owed that
// record. The frame after the change writes one set. Here the frame after that, with a tail handed
// over, flips to a set still owed the padding, empties its runs and is refused, so its copy never
// runs. The next recording has to owe the record to every set again, and the set each frame then
// reads must hold the CPU's padding, to the bit. The ids are not compared with a loaded scene: the
// refused recording loses its tail's records on that set as well, which is R443's.
//
// What makes it red, by reading, since the case was written without a device to run it on: with
// `StaticShapes::refused` emptied, the refused arm's `morph_submitted(false)` taken out of
// `submit_recorded`, or the resend's loop taken out of `morph_padding_frame`, the first frame after
// the refusal changes no table, draws from the set the refused one flipped to, and that set holds
// the load's padding: the comparison fails at k = 0, and again each time that set comes round.
TEST_CASE(
    "dynamic instances: a morphed instance's padding is in every set after a refused recording") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE(gpu.why);
    return;
  }
  RenderSettings settings;
  settings.raster = RasterMode::Hardware;  // the vertex path where there are no mesh shaders
  settings.shadows = ShadowMode::Off;
  settings.occlusion = false;
  const Vector<SceneInstance> head = renumbered(prefix());
  const Vector<SceneInstance> a = renumbered(tile_a());
  const Vector<SceneInstance> c = renumbered(tile_c());
  // The two tails handed over by turns: each has another count, so a hand-over always writes slots
  // and the frame after it always flips.
  const Vector<SceneInstance> tails[2] = {join({&a, &c}), a};
  for (const u32 in_flight : {2u, 3u}) {
    CAPTURE(in_flight);
    SkinnedRig rig;
    REQUIRE_MESSAGE(make_morphed_scene(std::span<const SceneInstance>(head.data(), head.size()),
                                       rig.data, rig.error),
                    rig.error);
    REQUIRE_MESSAGE(rig.finish(gpu.device, settings, in_flight), rig.error);
    REQUIRE(rig.scene.dynamic());
    REQUIRE(rig.scene.morphed());
    REQUIRE(rig.resolved.deform_pass);
    const u32 sets = rig.scene.table_sets();
    REQUIRE(sets == in_flight);
    std::string error;
    RefuseOnce step;
    REQUIRE_MESSAGE(
        rig.renderer.add_frame_step(refuse_once_step, nullptr, &step, "test refuse", &error),
        error);
    u32 handed = 0;
    const auto hand_over = [&]() {
      const Vector<SceneInstance>& tail = tails[handed++ % 2];
      return rig.renderer.set_dynamic_instances(
          std::span<const SceneInstance>(tail.data(), tail.size()), &error);
    };

    // Every set written whole, and grown to the larger tail, before anything is measured.
    for (u32 k = 0; k < 2 * sets; ++k) {
      REQUIRE_MESSAGE(hand_over(), error);
      REQUIRE_MESSAGE(rig.renderer.render_offscreen(frame_at(k_eye), &error), error);
    }
    const u32 stride = rig.scene.pair_stride();

    // The shape grows, and one accepted frame writes its padding into one set.
    const f32 before = rig.scene.instance_record(0)->bounds_padding;
    const f32 shape[4] = {1.0f, 0.0f, 0.75f, -0.5f};
    REQUIRE_MESSAGE(
        rig.renderer.set_instance_morph_weights(0u, std::span<const f32>(shape, 4), &error), error);
    const f32 want = rig.scene.instance_record(0)->bounds_padding;
    REQUIRE(want > before);
    REQUIRE_MESSAGE(rig.renderer.render_offscreen(frame_at(k_eye), &error), error);

    // The next set's turn, refused after it was flipped to.
    REQUIRE_MESSAGE(hand_over(), error);
    step.refuse = true;
    CHECK_FALSE(rig.renderer.render_offscreen(frame_at(k_eye), &error));
    REQUIRE(step.refused == 1u);

    // The first frame with nothing changed since, then a hand-over before each, so that every set
    // is read again.
    Vector<u64> visited;  // the sets the frames read, by their tables' addresses
    u32 stale = 0;
    for (u32 k = 0; k < 2 * sets; ++k) {
      CAPTURE(k);
      if (k > 0) REQUIRE_MESSAGE(hand_over(), error);
      REQUIRE_MESSAGE(rig.renderer.render_offscreen(frame_at(k_eye), &error), error);
      const gfx::InstanceDesc held = gpu_record(gpu.device, rig.scene, 0);
      CHECK(held.bounds_padding == want);
      CHECK(rig.scene.instance_record(0)->bounds_padding == want);
      stale += held.bounds_padding != want ? 1u : 0u;
      bool seen = false;
      for (const u64 address : visited)
        seen = seen || address == rig.scene.instances.address;
      if (!seen) visited.push_back(rig.scene.instances.address);
    }
    MESSAGE(in_flight << " in flight: the padding " << before << " grown to " << want << "; "
                      << stale << " of " << 2 * sets << " frames read a set without it, over "
                      << visited.size() << " sets");
    CHECK(visited.size() == sets);
    // A growth would have carried the sets over and hidden the fault.
    REQUIRE(rig.scene.pair_stride() == stride);
    rig.renderer.remove_frame_step(refuse_once_step, &step);
  }
}

// **Instances moved in a scene read whole** (renderer.md, "Moving an instance"; roadmap R93). A
// scene read whole has one instance table, which every frame in flight reads; a move rides the next
// frame's record upload, a copy the render graph orders after the frames in flight and before that
// frame's readers, and nothing waits. Here three instances of a scene read whole — the skinned bar,
// the box beside it and a box of the tile (instances 0, 1 and 5: two copy regions) — walk a step a
// frame for six steps, and inside each step they are moved again before each of `frames_in_flight
// + 1` frames that are submitted and not waited for, so every frame's copy overwrites records the
// frames before it may still be reading. Then a last move, and the frame captured after it is
// compared word for word — ids, depth, colour — with the scene loaded with those placements. On the
// mesh path, the vertex path, the cascaded maps with three frames in flight, and the ray-traced
// raster with traced shadows where the device has them. And **nothing waited**: the moves and the
// frames in flight made no device wait on this thread (`gfx::device_waits_on_thread`) but the ray
// tracing chain's own resizes, which the renderer counts, and a move alone made none at all.
TEST_CASE(
    "moving instances: a scene read whole moved every frame with frames in flight draws the "
    "loaded scene and never waits") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE(gpu.why);
    return;
  }
  Bar bar;
  build_bar(bar);
  Vector<anim::JointMatrix> matrices;
  bend(bar, 40.0f, matrices);
  const InstanceJoints runs[1] = {{0, 2}};  // the bar is instance 0
  const auto posed = [&]() {
    FrameDesc frame = frame_at(k_eye);
    frame.joints = std::span<const anim::JointMatrix>(matrices.data(), matrices.size());
    frame.instance_joints = std::span<const InstanceJoints>(runs, 1);
    return frame;
  };
  const Vector<SceneInstance> head = renumbered(prefix());
  const Vector<SceneInstance> tile = renumbered(tile_a());
  const Vector<SceneInstance> start = join({&head, &tile});  // instances 1.. of the scene
  // Where each moved instance stands at step `s` (fractional between frames).
  const auto bar_at = [](f32 s) { return Vec3{-3.0f + 0.6f * s, -1.0f, 1.8f}; };
  const auto others_at = [&](f32 s) {
    Vector<SceneInstance> out = start;
    out[0] = placed(1, Vec3{1.5f * std::sin(0.8f * s), 0.0f, -0.4f * s}, 1.0f, 0.25f * s);
    out[4] = placed(1, Vec3{-4.0f - 0.3f * s, 0.25f * s, 3.0f - 0.5f * s}, 1.0f, 0.6f - 0.1f * s);
    return out;
  };
  const u32 moved[3] = {0, 1, 5};
  const auto placements_at = [&](f32 s, SceneInstance* out) {
    const Vector<SceneInstance> others = others_at(s);
    out[0] = bar_placement(bar_at(s));
    out[1] = others[0];
    out[2] = others[4];
  };
  const bool traces =
      gpu.device.features().cluster_acceleration_structure && gpu.device.features().ray_query;
  struct Mode {
    const char* name;
    RasterMode raster;
    ShadowMode shadows;
    bool occlusion;
    u32 in_flight;
  };
  const Mode modes[4] = {
      {"mesh path, occlusion", RasterMode::Hardware, ShadowMode::Off, true, 2},
      {"vertex path", RasterMode::Vertex, ShadowMode::Off, false, 2},
      {"mesh path, cascaded maps, 3 in flight", RasterMode::Hardware, ShadowMode::Cascaded, false,
       3},
      {"ray-traced raster and shadows", RasterMode::RayTrace, ShadowMode::RayTraced, false, 2},
  };
  for (const Mode& mode : modes) {
    const std::string name = mode.name;
    CAPTURE(name);
    if (mode.raster == RasterMode::RayTrace && !traces) {
      MESSAGE(name << ": skipped, the device traces no cluster acceleration structures");
      continue;
    }
    RenderSettings settings;
    settings.raster = mode.raster;
    settings.shadows = mode.shadows;
    settings.occlusion = mode.occlusion;
    SkinnedRig moving;
    REQUIRE_MESSAGE(
        moving.build(gpu.device, bar, std::span<const SceneInstance>(start.data(), start.size()),
                     false, settings, bar_at(0.0f), mode.in_flight),
        moving.error);
    REQUIRE_FALSE(moving.scene.dynamic());
    REQUIRE(moving.resolved.deform_pass);
    if (moving.resolved.settings.raster != mode.raster) {
      MESSAGE(name << ": skipped, the device resolves that raster mode to another");
      continue;
    }
    std::string error;
    // Two frames first, so whatever a first frame makes is made.
    for (u32 f = 0; f < 2; ++f) {
      moving.renderer.begin_frame();
      REQUIRE_MESSAGE(moving.renderer.submit_frame(posed(), &error) != 0, error);
    }
    u64 waits = 0;
    u64 move_waits = 0;
    u64 resizes = 0;
    const u64 uploads_before = moving.scene.record_uploads();
    u32 frames = 0;
    f32 first_centre = 0.0f;
    f32 last_centre = 0.0f;
    for (u32 k = 0; k < 6; ++k) {
      CAPTURE(k);
      const f32 at = static_cast<f32>(k) + 1.0f;
      const u32 between = mode.in_flight + 1;
      for (u32 j = 0; j < between; ++j) {
        const f32 s = at - 1.0f + static_cast<f32>(j + 1) / static_cast<f32>(between + 1);
        SceneInstance placements[3];
        placements_at(s, placements);
        const u32 grows = moving.renderer.stats().rt.grows;
        const u32 shrinks = moving.renderer.stats().rt.shrinks;
        const u64 before = gfx::device_waits_on_thread();
        REQUIRE_MESSAGE(
            moving.renderer.move_instances(std::span<const u32>(moved, 3),
                                           std::span<const SceneInstance>(placements, 3), &error),
            error);
        move_waits += gfx::device_waits_on_thread() - before;
        moving.renderer.begin_frame();
        REQUIRE_MESSAGE(moving.renderer.submit_frame(posed(), &error) != 0, error);
        ++frames;
        waits += gfx::device_waits_on_thread() - before;
        resizes += (moving.renderer.stats().rt.grows - grows) +
                   (moving.renderer.stats().rt.shrinks - shrinks);
      }
      // The step's last move, with the frames above still in flight, and the frame after it.
      SceneInstance placements[3];
      placements_at(at, placements);
      const u64 before = gfx::device_waits_on_thread();
      REQUIRE_MESSAGE(
          moving.renderer.move_instances(std::span<const u32>(moved, 3),
                                         std::span<const SceneInstance>(placements, 3), &error),
          error);
      move_waits += gfx::device_waits_on_thread() - before;
      CapturedFrame shot;
      REQUIRE_MESSAGE(moving.renderer.capture(posed(), channels(), shot, &error), error);

      const Vector<SceneInstance> others = others_at(at);
      SkinnedRig loaded;
      REQUIRE_MESSAGE(loaded.build(gpu.device, bar,
                                   std::span<const SceneInstance>(others.data(), others.size()),
                                   false, settings, bar_at(at), mode.in_flight),
                      loaded.error);
      CapturedFrame expected;
      REQUIRE_MESSAGE(loaded.renderer.capture(posed(), channels(), expected, &error), error);
      const Difference d = compare(shot, expected);
      u32 bar_pixels = 0;
      f32 centre = 0.0f;
      for (u32 p = 0; p < shot.width * shot.height; ++p) {
        if (shot.ids[u64{p} * k_id_words] != 0) continue;
        ++bar_pixels;
        centre += static_cast<f32>(p % shot.width);
      }
      centre = bar_pixels > 0 ? centre / static_cast<f32>(bar_pixels) : -1.0f;
      MESSAGE(name << ", step " << k << ": the bar at x " << bar_at(at).x << " over " << bar_pixels
                   << " pixels (centre column " << centre << "); " << d.ids << " id, " << d.depth
                   << " depth and " << d.color
                   << " colour differences against the scene loaded whole");
      CHECK(bar_pixels > 50);
      CHECK(shot.covered == expected.covered);
      CHECK(d.ids == 0);
      CHECK(d.depth == 0);
      CHECK(d.color == 0);
      if (k == 0) first_centre = centre;
      last_centre = centre;
    }
    MESSAGE(name << ": " << frames << " frames submitted after a move and not waited for, " << waits
                 << " device waits among them, " << resizes << " ray tracing chain resizes; "
                 << move_waits << " waits in the moves; "
                 << moving.scene.record_uploads() - uploads_before << " records uploaded");
    CHECK(last_centre - first_centre > 20.0f);  // the bar walked 3 m to the right
    CHECK(move_waits == 0);
    CHECK(waits == resizes);
    if (mode.raster != RasterMode::RayTrace && mode.shadows != ShadowMode::RayTraced)
      CHECK(waits == 0);
    // Three records a frame that follows a move, the step's last move included: a move between
    // frames is uploaded once, by the next frame, whatever the frames in flight are doing.
    CHECK(moving.scene.record_uploads() - uploads_before == u64{3} * (frames + 6));
  }
}

// T152 (renderer.md, "A relayout is swapped in"). The skinned bar's scene of the case above, its
// six boxes handed over with two frames in flight and never waited for: the change grows the stride
// and the instance capacity, so the pool's slot table, the mesh records that name it and, where the
// device traces, the chain's per-instance half and top-level structure are made again. Until T152
// that waited for the device; now they are made beside the ones the frames in flight read, the
// change makes no device wait on this thread, and the frames after it draw the scene loaded whole —
// ids, depth and colour — while the retired buffers are freed as their frames complete.
TEST_CASE("dynamic instances: a relayout with frames in flight waits for nothing, draws the same") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE(gpu.why);
    return;
  }
  Bar bar;
  build_bar(bar);
  Vector<anim::JointMatrix> matrices;
  bend(bar, 40.0f, matrices);
  const InstanceJoints runs[1] = {{0, 2}};  // the bar is instance 0
  const auto posed = [&]() {
    FrameDesc frame = frame_at(k_eye);
    frame.joints = std::span<const anim::JointMatrix>(matrices.data(), matrices.size());
    frame.instance_joints = std::span<const InstanceJoints>(runs, 1);
    return frame;
  };
  const Vector<SceneInstance> head = renumbered(prefix());
  const Vector<SceneInstance> a = renumbered(tile_a());
  const Vector<SceneInstance> whole = join({&head, &a});
  const bool traces =
      gpu.device.features().cluster_acceleration_structure && gpu.device.features().ray_query;
  for (const ShadowMode mode : {ShadowMode::Cascaded, ShadowMode::RayTraced}) {
    if (mode == ShadowMode::RayTraced && !traces) continue;
    CAPTURE(static_cast<u32>(mode));
    RenderSettings settings;
    settings.shadows = mode;
    settings.occlusion = false;
    SkinnedRig dynamic;
    REQUIRE_MESSAGE(
        dynamic.build(gpu.device, bar, std::span<const SceneInstance>(head.data(), head.size()),
                      true, settings),
        dynamic.error);
    REQUIRE(dynamic.resolved.deform_pass);
    SkinnedRig loaded_whole;
    REQUIRE_MESSAGE(loaded_whole.build(gpu.device, bar,
                                       std::span<const SceneInstance>(whole.data(), whole.size()),
                                       false, settings),
                    loaded_whole.error);
    std::string error;
    const auto in_flight = [&]() {
      for (u32 f = 0; f < 2; ++f) {
        dynamic.renderer.begin_frame();
        REQUIRE_MESSAGE(dynamic.renderer.submit_frame(posed(), &error) != 0, error);
      }
    };
    in_flight();
    const u64 waits = gfx::device_waits_on_thread();
    const u64 relayouts = dynamic.renderer.stats().tiles.relayouts;
    const u32 stride = dynamic.scene.pair_stride();
    REQUIRE_MESSAGE(dynamic.renderer.set_dynamic_instances(
                        std::span<const SceneInstance>(a.data(), a.size()), &error),
                    error);
    const u64 change_waits = gfx::device_waits_on_thread() - waits;
    const TileStats& tiles = dynamic.renderer.stats().tiles;
    MESSAGE("stride " << stride << " to " << dynamic.scene.pair_stride() << ": "
                      << tiles.relayouts - relayouts << " relayout of " << tiles.relayout_ns / 1.0e6
                      << " ms, " << tiles.relayout_waits << " waited, " << change_waits
                      << " device waits in the change");
    CHECK(dynamic.scene.pair_stride() > stride);
    CHECK(tiles.relayouts == relayouts + 1);
    CHECK(tiles.relayout_waits == 0);
    CHECK(change_waits == 0);
    // The frames after it, two of them in flight over the retired buffers' frames.
    in_flight();
    in_flight();
    CapturedFrame shot;
    CapturedFrame expected;
    REQUIRE_MESSAGE(dynamic.renderer.capture(posed(), channels(), shot, &error), error);
    REQUIRE_MESSAGE(loaded_whole.renderer.capture(posed(), channels(), expected, &error), error);
    const Difference d = compare(shot, expected);
    MESSAGE("after the relayout: " << d.ids << " id, " << d.depth << " depth and " << d.color
                                   << " colour differences against the scene loaded whole");
    CHECK(d.ids == 0);
    CHECK(d.depth == 0);
    CHECK(d.color == 0);
  }
}

// T163 (renderer.md, "A relayout is swapped in"): the case above with the chain's step made to fail
// in the swapped relayout (`GpuScene::fail_next`), after its per-instance half was already
// replaced. What it replaced is released as on success, the relayout stays pending with the chain
// marked to be laid out whole, and the renderer waits once, counted in `relayout_waits`, and lays
// it out whole: the frames after it draw the scene loaded whole. Until T163 nothing could make the
// step fail, so this path had no case.
TEST_CASE("dynamic instances: a relayout whose chain fails part way is retried whole, the same") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE(gpu.why);
    return;
  }
  if (!gpu.device.features().cluster_acceleration_structure || !gpu.device.features().ray_query) {
    MESSAGE("skipped: " << gpu.device.adapter().name << " builds no cluster structures");
    return;
  }
  Bar bar;
  build_bar(bar);
  Vector<anim::JointMatrix> matrices;
  bend(bar, 40.0f, matrices);
  const InstanceJoints runs[1] = {{0, 2}};
  const auto posed = [&]() {
    FrameDesc frame = frame_at(k_eye);
    frame.joints = std::span<const anim::JointMatrix>(matrices.data(), matrices.size());
    frame.instance_joints = std::span<const InstanceJoints>(runs, 1);
    return frame;
  };
  const Vector<SceneInstance> head = renumbered(prefix());
  const Vector<SceneInstance> a = renumbered(tile_a());
  const Vector<SceneInstance> whole = join({&head, &a});
  RenderSettings settings;
  settings.shadows = ShadowMode::RayTraced;
  settings.occlusion = false;
  SkinnedRig dynamic;
  REQUIRE_MESSAGE(
      dynamic.build(gpu.device, bar, std::span<const SceneInstance>(head.data(), head.size()), true,
                    settings),
      dynamic.error);
  SkinnedRig loaded_whole;
  REQUIRE_MESSAGE(loaded_whole.build(gpu.device, bar,
                                     std::span<const SceneInstance>(whole.data(), whole.size()),
                                     false, settings),
                  loaded_whole.error);
  std::string error;
  const auto in_flight = [&]() {
    for (u32 f = 0; f < 2; ++f) {
      dynamic.renderer.begin_frame();
      REQUIRE_MESSAGE(dynamic.renderer.submit_frame(posed(), &error) != 0, error);
    }
  };
  in_flight();
  const u64 relayouts = dynamic.renderer.stats().tiles.relayouts;
  const u32 stride = dynamic.scene.pair_stride();
  dynamic.scene.fail_next(GpuScene::Fault::rt_step);
  REQUIRE_MESSAGE(dynamic.renderer.set_dynamic_instances(
                      std::span<const SceneInstance>(a.data(), a.size()), &error),
                  error);
  const TileStats& tiles = dynamic.renderer.stats().tiles;
  MESSAGE("stride " << stride << " to " << dynamic.scene.pair_stride() << ": "
                    << tiles.relayouts - relayouts << " relayout, " << tiles.relayout_waits
                    << " waited after the step failed");
  CHECK(dynamic.scene.pair_stride() > stride);
  CHECK(tiles.relayouts == relayouts + 1);
  CHECK(tiles.relayout_waits == 1);
  CHECK_FALSE(dynamic.scene.relayout_pending());
  in_flight();
  in_flight();
  CapturedFrame shot;
  CapturedFrame expected;
  REQUIRE_MESSAGE(dynamic.renderer.capture(posed(), channels(), shot, &error), error);
  REQUIRE_MESSAGE(loaded_whole.renderer.capture(posed(), channels(), expected, &error), error);
  const Difference d = compare(shot, expected);
  MESSAGE("after the retried relayout: " << d.ids << " id, " << d.depth << " depth and " << d.color
                                         << " colour differences against the scene loaded whole");
  CHECK(d.ids == 0);
  CHECK(d.depth == 0);
  CHECK(d.color == 0);
}

// W51-5b, M2 (renderer.md, "The visible list's runs are sized by the frame"): a lay-out of the runs
// is all or nothing. A skinned bar beside a tail, so the runs size the deformed-vertex pool's
// per-entry slots and the allocator's scratch as well as the list. With the test's fault in the
// make (`GpuScene::Fault::runs`), swapped beside frames in flight and waited: nothing is handed to
// `retired`, the list, the records, the slots and the scratch are the buffers they were, and the
// next capture is the scene loaded whole's. Through the renderer, runs too short to draw with and
// every growth refused: the refusals are counted, the frames draw at the runs they had, and once
// the device takes the growth the capture is whole again. And a lay-out that succeeds beside
// frames in flight points every mesh record at the new slots, the same picture.
TEST_CASE("dynamic instances: a refused lay-out of the runs leaves the scene as it was") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE(gpu.why);
    return;
  }
  Bar bar;
  build_bar(bar);
  Vector<anim::JointMatrix> matrices;
  bend(bar, 40.0f, matrices);
  const InstanceJoints runs[1] = {{0, 2}};
  const auto posed = [&]() {
    FrameDesc frame = frame_at(k_eye);
    frame.joints = std::span<const anim::JointMatrix>(matrices.data(), matrices.size());
    frame.instance_joints = std::span<const InstanceJoints>(runs, 1);
    return frame;
  };
  const Vector<SceneInstance> head = renumbered(prefix());
  const Vector<SceneInstance> a = renumbered(tile_a());
  const Vector<SceneInstance> whole = join({&head, &a});
  RenderSettings settings;
  settings.shadows = ShadowMode::Cascaded;
  settings.occlusion = false;
  SkinnedRig dynamic;
  REQUIRE_MESSAGE(
      dynamic.build(gpu.device, bar, std::span<const SceneInstance>(head.data(), head.size()), true,
                    settings),
      dynamic.error);
  REQUIRE(dynamic.resolved.deform_pass);
  SkinnedRig loaded_whole;
  REQUIRE_MESSAGE(loaded_whole.build(gpu.device, bar,
                                     std::span<const SceneInstance>(whole.data(), whole.size()),
                                     false, settings),
                  loaded_whole.error);
  std::string error;
  REQUIRE_MESSAGE(dynamic.renderer.set_dynamic_instances(
                      std::span<const SceneInstance>(a.data(), a.size()), &error),
                  error);
  CapturedFrame expected;
  REQUIRE_MESSAGE(loaded_whole.renderer.capture(posed(), channels(), expected, &error), error);
  const auto same = [&](const char* what) {
    CapturedFrame shot;
    REQUIRE_MESSAGE(dynamic.renderer.capture(posed(), channels(), shot, &error), error);
    const Difference d = compare(shot, expected);
    MESSAGE(std::string(what) << ": runs of " << dynamic.scene.run_capacity() << ", " << d.ids
                              << " id, " << d.depth << " depth and " << d.color
                              << " colour differences");
    return d.ids + d.depth + d.color;
  };
  CHECK(same("the tail") == 0);
  GpuScene& scene = dynamic.scene;
  REQUIRE(scene.deform_slots.buffer.valid());
  struct Held {
    u32 capacity = 0;
    u64 visible = 0;
    u64 visible_size = 0;
    u64 records = 0;
    u64 slots = 0;
    u64 blocks = 0;
  };
  const auto held = [&]() {
    return Held{scene.run_capacity(),       scene.visible.address,
                scene.visible.size,         scene.vertex_records.address,
                scene.deform_slots.address, scene.deform_blocks.address};
  };
  const auto unchanged = [&](const Held& was) {
    const Held now = held();
    CHECK(now.capacity == was.capacity);
    CHECK(now.visible == was.visible);
    CHECK(now.visible_size == was.visible_size);
    CHECK(now.records == was.records);
    CHECK(now.slots == was.slots);
    CHECK(now.blocks == was.blocks);
    CHECK(now.visible != 0);
    CHECK(now.slots != 0);
  };
  const auto in_flight = [&]() {
    for (u32 f = 0; f < 2; ++f) {
      dynamic.renderer.begin_frame();
      REQUIRE_MESSAGE(dynamic.renderer.submit_frame(posed(), &error) != 0, error);
    }
  };
  const u32 capacity = scene.run_capacity();
  REQUIRE(capacity > 2);
  // Swapped, beside frames in flight: refused, nothing retired, the scene as it was.
  in_flight();
  {
    const Held was = held();
    Vector<gfx::BufferResource> retired;
    scene.fail_next(GpuScene::Fault::runs);
    CHECK_FALSE(scene.fit_runs(capacity / 2, &retired, &error));
    MESSAGE("refused: " << error);
    CHECK(retired.empty());
    unchanged(was);
    CHECK_FALSE(scene.relayout_pending());
  }
  // Waited: the same.
  dynamic.renderer.wait_idle();
  {
    const Held was = held();
    scene.fail_next(GpuScene::Fault::runs);
    CHECK_FALSE(scene.fit_runs(capacity / 2, nullptr, &error));
    unchanged(was);
  }
  CHECK(same("after two refused lay-outs") == 0);
  // Through the renderer: runs of one entry, and every growth refused. Each refusal is counted and
  // said, the frame draws with the runs it had (its drops counted), and nothing reads a buffer that
  // is gone.
  REQUIRE_MESSAGE(scene.fit_runs(1, nullptr, &error), error);
  const u64 refusals = dynamic.renderer.stats().run_refusals;
  scene.fail_next(GpuScene::Fault::runs, 1000);
  {
    CapturedFrame shot;
    REQUIRE_MESSAGE(dynamic.renderer.capture(posed(), channels(), shot, &error), error);
  }
  const Stats& s = dynamic.renderer.stats();
  MESSAGE("runs of one, every growth refused: " << s.run_refusals - refusals << " refusals, "
                                                << s.run_drops + s.cascade_run_drops
                                                << " appends turned away by the last frame");
  CHECK(s.run_refusals > refusals);
  CHECK(scene.run_capacity() == 1);
  CHECK(s.run_drops + s.cascade_run_drops > 0);
  // The device takes it again: the capture grows the runs and is whole.
  scene.fail_next(GpuScene::Fault::runs, 0);
  CHECK(same("the growth taken") == 0);
  CHECK(scene.run_capacity() > 1);
  // A lay-out that succeeds beside frames in flight: the old buffers to `retired`, every mesh
  // record pointed at the new slots by the next frame, the same picture.
  in_flight();
  {
    const Held was = held();
    Vector<gfx::BufferResource> retired;
    const u32 next = scene.run_capacity() == scene.pair_stride() ? scene.run_capacity() - 1
                                                                 : scene.run_capacity() + 1;
    REQUIRE_MESSAGE(scene.fit_runs(next, &retired, &error), error);
    CHECK(scene.run_capacity() == next);
    CHECK(retired.size() >= 3);  // the list, the slots, the scratch (and the records, indexed)
    CHECK(scene.deform_slots.address != was.slots);
    CHECK_FALSE(scene.relayout_pending());
    dynamic.renderer.wait_idle();
    for (gfx::BufferResource& buffer : retired)
      gfx::destroy_buffer(gpu.device, buffer);
  }
  CHECK(same("laid out again beside frames in flight") == 0);
}

// ---- dispatches folded into rows (T160; gfx.md, "A dispatch that grows with the scene") --------
//
// Vulkan guarantees 65,535 workgroups a dimension. The pair expansion's three passes and the cull
// are folded into rows of `gfx::k_dispatch_pitch` groups (`gfx::fold_dispatch`), so each is driven
// here past 65,535 groups and held to what the same work writes otherwise: the CPU's answer slot
// for slot and, where the device takes it (NVIDIA's x is 2^31 - 1), the same pass dispatched in
// one dimension. The pitch is fixed, so the rows run on whatever GPU runs this.
TEST_CASE("dynamic instances: the pair expansion's passes fold past 65,535 workgroups") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE(gpu.why);
    return;
  }
  const gfx::Device& device = gpu.device;
  std::string error;
  const auto module = gfx::create_shader_module(device, shaders::k_pair_expand_spirv,
                                                shaders::k_pair_expand_spirv_size, &error);
  REQUIRE_MESSAGE(module.valid(), error);
  gfx::ComputePipeline expand, shift, runs;
  REQUIRE_MESSAGE(gfx::create_compute_pipeline(device, module, "pair_expand_main", {},
                                               sizeof(PairExpandParams), expand, &error),
                  error);
  REQUIRE_MESSAGE(gfx::create_compute_pipeline(device, module, "pair_shift_main", {},
                                               sizeof(PairExpandParams), shift, &error),
                  error);
  REQUIRE_MESSAGE(gfx::create_compute_pipeline(device, module, "pair_expand_runs_main", {},
                                               sizeof(PairExpandParams), runs, &error),
                  error);

  // 100,000 instances, alternately of a one-cluster and a three-cluster mesh: 200,000 pairs.
  constexpr u32 k_instances = 100000;
  constexpr u32 k_run_count = 1000;  // the expansion's runs: 70 slots in every 100
  constexpr u32 k_run_slots = 70;
  constexpr u32 k_shift_runs = 70000;  // the numbering's runs: one slot each
  gfx::MeshDesc meshes[2];
  meshes[0].first_cluster = 10;
  meshes[0].cluster_count = 1;
  meshes[1].first_cluster = 20;
  meshes[1].cluster_count = 3;
  Vector<gfx::InstanceDesc> instances(k_instances);
  u32 pairs_total = 0;
  for (u32 i = 0; i < k_instances; ++i) {
    instances[i].mesh = i % 2;
    instances[i].first_pair = pairs_total;
    pairs_total += meshes[i % 2].cluster_count;
  }
  const gfx::BufferUsage k_usage =
      gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress;
  gfx::BufferResource mesh_buffer, instance_buffer, list_buffer, pair_buffer;
  REQUIRE_MESSAGE(gfx::create_buffer(device, sizeof(meshes), k_usage, true, mesh_buffer, &error),
                  error);
  REQUIRE_MESSAGE(gfx::create_buffer(device, u64{k_instances} * sizeof(gfx::InstanceDesc), k_usage,
                                     true, instance_buffer, &error),
                  error);
  REQUIRE_MESSAGE(
      gfx::create_buffer(device, u64{k_shift_runs} * 16, k_usage, true, list_buffer, &error),
      error);
  REQUIRE_MESSAGE(
      gfx::create_buffer(device, u64{pairs_total} * 8, k_usage, true, pair_buffer, &error), error);
  std::memcpy(mesh_buffer.mapped, meshes, sizeof(meshes));
  auto* table = static_cast<gfx::InstanceDesc*>(instance_buffer.mapped);
  auto* pairs = static_cast<u32*>(pair_buffer.mapped);
  auto reset = [&]() {
    std::memcpy(table, instances.data(), u64{k_instances} * sizeof(gfx::InstanceDesc));
    std::memset(pairs, 0xff, u64{pairs_total} * 8);
  };
  PairExpandParams base{};
  base.instances = instance_buffer.address;
  base.meshes = mesh_buffer.address;
  base.list = list_buffer.address;
  base.pairs = pair_buffer.address;
  const gfx::DeviceCaps& caps = device.caps();
  // One pass of `groups` workgroups, folded or in one dimension.
  auto run = [&](const gfx::ComputePipeline& pipeline, const PairExpandParams& params, u32 groups,
                 bool folded) {
    const gfx::DispatchGroups g =
        folded ? gfx::fold_dispatch(groups, caps) : gfx::DispatchGroups{groups, 1};
    if (folded) CHECK(g.y > 1);
    return gfx::submit_immediate(
        device,
        [&](gfx::CommandList cb) {
          cb.bind_pipeline(gfx::BindPoint::Compute, pipeline.pipeline);
          cb.push_constants(pipeline.layout, gfx::ShaderStage::Compute, 0, sizeof(params), &params);
          cb.dispatch(g.x, g.y, 1);
        },
        &error);
  };
  const bool flat_too = caps.max_compute_workgroup_count_x >= k_instances;
  // The pair table as `expected` says: 0xff..ff where nothing was written.
  auto pairs_differing = [&](const Vector<u32>& expected) {
    u32 differ = 0;
    for (u32 w = 0; w < pairs_total * 2; ++w)
      differ += pairs[w] != expected[w] ? 1u : 0u;
    return differ;
  };
  auto expand_into = [&](Vector<u32>& out, u32 i) {
    const gfx::MeshDesc& mesh = meshes[instances[i].mesh];
    for (u32 c = 0; c < mesh.cluster_count; ++c) {
      out[(instances[i].first_pair + c) * 2] = i;
      out[(instances[i].first_pair + c) * 2 + 1] = mesh.first_cluster + c;
    }
  };

  // The list: every instance, last first, one workgroup each.
  {
    auto* list = static_cast<u32*>(list_buffer.mapped);
    for (u32 k = 0; k < k_instances; ++k)
      list[k] = k_instances - 1 - k;
    Vector<u32> expected(pairs_total * 2, ~0u);
    for (u32 i = 0; i < k_instances; ++i)
      expand_into(expected, i);
    PairExpandParams params = base;
    params.count = k_instances;
    for (const bool folded : {true, false}) {
      if (!folded && !flat_too) continue;
      reset();
      REQUIRE_MESSAGE(run(expand, params, k_instances, folded), error);
      const u32 differ = pairs_differing(expected);
      MESSAGE("the list, " << std::string(folded ? "folded" : "in one dimension") << ": " << differ
                           << " words differ of " << pairs_total * 2);
      CHECK(differ == 0);
    }
  }
  // The runs: 70 slots of every 100, a workgroup a slot.
  {
    auto* list = static_cast<u32*>(list_buffer.mapped);
    Vector<u32> expected(pairs_total * 2, ~0u);
    for (u32 r = 0; r < k_run_count; ++r) {
      const u32 begin = r * 100;
      const u32 run4[4] = {begin, begin + k_run_slots, r * k_run_slots, 0};
      std::memcpy(list + r * 4, run4, sizeof(run4));
      for (u32 i = begin; i < begin + k_run_slots; ++i)
        expand_into(expected, i);
    }
    PairExpandParams params = base;
    params.count = k_run_count;
    params.slots = k_run_count * k_run_slots;
    for (const bool folded : {true, false}) {
      if (!folded && !flat_too) continue;
      reset();
      REQUIRE_MESSAGE(run(runs, params, params.slots, folded), error);
      const u32 differ = pairs_differing(expected);
      MESSAGE("the runs, " << std::string(folded ? "folded" : "in one dimension") << ": " << differ
                           << " words differ of " << pairs_total * 2);
      CHECK(differ == 0);
    }
  }
  // The numbering's runs: one slot each, a value set on the odd ones and added on the even ones.
  {
    auto* list = static_cast<u32*>(list_buffer.mapped);
    Vector<u32> expected(k_instances);
    for (u32 i = 0; i < k_instances; ++i)
      expected[i] = instances[i].first_pair;
    for (u32 r = 0; r < k_shift_runs; ++r) {
      const u32 set = r % 2;
      const u32 run4[4] = {r, r + 1, set != 0 ? 1000000 + r : 7u, set};
      std::memcpy(list + r * 4, run4, sizeof(run4));
      expected[r] = set != 0 ? 1000000 + r : expected[r] + 7u;
    }
    PairExpandParams params = base;
    params.count = k_shift_runs;
    for (const bool folded : {true, false}) {
      if (!folded && !flat_too) continue;
      reset();
      REQUIRE_MESSAGE(run(shift, params, k_shift_runs, folded), error);
      u32 differ = 0;
      for (u32 i = 0; i < k_instances; ++i)
        differ += table[i].first_pair != expected[i] ? 1u : 0u;
      MESSAGE("the numbering, " << std::string(folded ? "folded" : "in one dimension") << ": "
                                << differ << " slots differ of " << k_instances);
      CHECK(differ == 0);
    }
  }
  if (!flat_too) MESSAGE("this device takes no one-dimensional dispatch past " << k_instances);
  gfx::destroy_buffer(device, pair_buffer);
  gfx::destroy_buffer(device, list_buffer);
  gfx::destroy_buffer(device, instance_buffer);
  gfx::destroy_buffer(device, mesh_buffer);
  gfx::destroy_compute_pipeline(device, runs);
  gfx::destroy_compute_pipeline(device, shift);
  gfx::destroy_compute_pipeline(device, expand);
  gfx::destroy_shader_module(device, module);
}

// The cull and the cluster records over a tail past 2,097,152 pairs, a row of the folded cull:
// thousands of small boxes behind the camera, then tile a's six boxes last, so every pair the
// picture draws is numbered past the first row. The picture is the loaded scene's, by id, depth
// and colour; with the traced primaries the records' bucket and emit fold too.
TEST_CASE("dynamic instances: a tail past a row of the folded cull draws the loaded scene") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE(gpu.why);
    return;
  }
  const Vector<SceneInstance> head = prefix();
  const bool traces =
      gpu.device.features().cluster_acceleration_structure && gpu.device.features().ray_query;
  for (const RasterMode mode : {RasterMode::Hardware, RasterMode::RayTrace}) {
    // Before the build: a rig asked for traced primaries on a card that cannot trace does not
    // build at all (the TITAN Xp, the server leg of batch 66's gate).
    if (mode == RasterMode::RayTrace && !traces) {
      MESSAGE("ray-traced raster: skipped, the device traces no cluster acceleration structures");
      continue;
    }
    RenderSettings settings;
    settings.raster = mode;
    settings.shadows = ShadowMode::Off;
    settings.occlusion = true;
    Rig dynamic;
    REQUIRE_MESSAGE(
        dynamic.build(gpu.device, std::span<const SceneInstance>(head.data(), head.size()), true,
                      settings),
        dynamic.error);
    if (mode == RasterMode::RayTrace && !dynamic.resolved.ray_path) {
      MESSAGE("no traced primaries on this device");
      continue;
    }
    const u32 box_pairs = dynamic.data.parts[0].cluster_count;
    const u32 hidden = (gfx::k_dispatch_pitch * 64u) / box_pairs + 1000u;
    Vector<SceneInstance> tail;
    for (u32 i = 0; i < hidden; ++i) {
      // A grid well behind the eye (at z = 16, looking at the origin).
      const f32 x = -40.0f + 0.5f * static_cast<f32>(i % 160u);
      const f32 z = 60.0f + 0.5f * static_cast<f32>(i / 160u);
      tail.push_back(placed(0, Vec3{x, 0.0f, z}, 0.1f));
    }
    const Vector<SceneInstance> a = tile_a();
    for (const SceneInstance& i : a)
      tail.push_back(i);
    std::string error;
    REQUIRE_MESSAGE(dynamic.renderer.set_dynamic_instances(
                        std::span<const SceneInstance>(tail.data(), tail.size()), &error),
                    error);
    const u32 first_drawn_pair = dynamic.scene.static_pair_count() + hidden * box_pairs;
    CHECK(first_drawn_pair > gfx::k_dispatch_pitch * 64u);
    for (u32 f = 0; f < 3; ++f) {
      REQUIRE_MESSAGE(dynamic.renderer.render_offscreen(
                          frame_at(k_eye + Vec3{static_cast<f32>(f) - 1.0f, 0.0f, 0.0f}), &error),
                      error);
    }
    CHECK(dynamic.renderer.stats().last.pairs == dynamic.scene.pair_count());
    CapturedFrame shot;
    REQUIRE_MESSAGE(dynamic.renderer.capture(frame_at(k_eye), channels(), shot, &error), error);
    const Vector<SceneInstance> whole = join({&head, &tail});
    CapturedFrame expected;
    REQUIRE_MESSAGE(
        reference(gpu.device, std::span<const SceneInstance>(whole.data(), whole.size()), settings,
                  expected, error),
        error);
    const Difference d = compare(shot, expected);
    u32 last_row_pixels = 0;
    const u32 drawn_from = head.size() + hidden;
    for (u32 p = 0; p < shot.width * shot.height; ++p) {
      const u32 instance = shot.ids[u64{p} * k_id_words];
      last_row_pixels += instance != k_no_id && instance >= drawn_from ? 1u : 0u;
    }
    MESSAGE(std::string(raster_name(mode))
            << ": " << dynamic.scene.pair_count() << " pairs, the drawn boxes' "
            << "from pair " << first_drawn_pair << "; " << last_row_pixels << " of " << shot.covered
            << " covered pixels are theirs; " << d.ids << " id, " << d.depth << " depth and "
            << d.color << " colour differences");
    CHECK(last_row_pixels > 200);
    CHECK(shot.covered == expected.covered);
    CHECK(d.ids == 0);
    CHECK(d.depth == 0);
    CHECK(d.color == 0);
  }
}

// ---- indirect dispatches folded (T165; gfx.md, "A dispatch that grows with the scene") ---------
//
// The dispatches whose counts the GPU writes — the software rasterizer's and the deformed-vertex
// pool's (one workgroup a visible cluster of the run), the vertex path's expansion (one a hardware
// survivor) — on a device that reports Vulkan's guaranteed 65,535 workgroups on x, with more
// survivors than that: the arguments each was dispatched with are read back and must ask for no
// more than the device allows, in rows of `gfx::k_dispatch_pitch`, and the picture is the one the
// mesh path draws of the same scene: the vertex path's to the bit, the software rasterizer's to
// the contract the visibility test holds it to. Before T165 each asked for its whole count on x.

namespace {

Vector<u32> read_words(const gfx::Device& device, const gfx::BufferResource& from, u64 offset,
                       u32 words, std::string& error) {
  Vector<u32> out;
  gfx::BufferResource host;
  if (!gfx::create_buffer(device, u64{words} * sizeof(u32), gfx::BufferUsage::TransferDst, true,
                          host, &error)) {
    return out;
  }
  const bool ok = gfx::submit_immediate(
      device,
      [&](gfx::CommandList cb) {
        cb.copy_buffer(from.buffer, host.buffer,
                       gfx::BufferCopy{offset, 0, u64{words} * sizeof(u32)});
      },
      &error);
  if (ok) {
    out.resize(words);
    std::memcpy(out.data(), host.mapped, u64{words} * sizeof(u32));
  }
  gfx::destroy_buffer(device, host);
  return out;
}

// What the pool is filled with before the compared frame (R302): a block the frame does not write
// keeps it, and no position the pool pass writes is this float (about -6.3e18).
constexpr u32 k_pool_sentinel = 0xDEADBEEFu;

// The pool's placed blocks of the software run, view 0, that still hold the sentinel after the
// compared frame: every one the pass was dispatched for and did not write. `blocks` counts the
// entries the allocator gave a block.
u32 unwritten_blocks(const gfx::Device& device, const Rig& rig, u32 entries, u32& blocks,
                     std::string& error) {
  blocks = 0;
  const u32 base = rig.scene.visible_base(0, 2);
  const Vector<u32> visible =
      read_words(device, rig.scene.visible, u64{base} * 8, entries * 2, error);
  const Vector<u32> slots =
      read_words(device, rig.scene.deform_slots, u64{base} * 4, entries, error);
  const u32 pool_words = static_cast<u32>(rig.scene.deform_pool.size / 4);
  const Vector<u32> pool = read_words(device, rig.scene.deform_pool, 0, pool_words, error);
  REQUIRE_MESSAGE(visible.size() == u64{entries} * 2, error);
  REQUIRE_MESSAGE(slots.size() == entries, error);
  REQUIRE_MESSAGE(pool.size() == pool_words, error);
  u32 unwritten = 0;
  for (u32 e = 0; e < entries; ++e) {
    const u32 slot = slots[e];
    if (slot == gfx::k_no_pool_slot) continue;
    ++blocks;
    const u32 cluster = visible[u64{e} * 2 + 1];
    REQUIRE(cluster < rig.data.lod.mesh.clusters.size());
    const u32 words = rig.data.lod.mesh.clusters[cluster].vertex_count * 3;
    REQUIRE(u64{slot} * 3 + words <= pool_words);
    bool sentinel = false;
    for (u32 w = 0; w < words; ++w)
      sentinel = sentinel || pool[u64{slot} * 3 + w] == k_pool_sentinel;
    unwritten += sentinel ? 1u : 0u;
  }
  return unwritten;
}

// Arguments `{x, y, 1}` at `args[first]` of `count` workgroups, folded and inside `limit` on x.
void check_folded(const Vector<u32>& args, u32 first, u32 count, u32 limit, const char* what) {
  CAPTURE(what);
  REQUIRE(args.size() >= first + 3);
  const u32 rows = (count + gfx::k_dispatch_pitch - 1) / gfx::k_dispatch_pitch;
  MESSAGE(std::string(what) << ": " << count << " workgroups dispatched as {" << args[first] << ", "
                            << args[first + 1] << ", " << args[first + 2] << "}");
  CHECK(args[first] <= limit);
  CHECK(args[first] == std::min(count, gfx::k_dispatch_pitch));
  CHECK(args[first + 1] == rows);
  CHECK(args[first + 2] == 1);
}

}  // namespace

TEST_CASE("dynamic instances: indirect dispatches fold past 65,535 workgroups, the same picture") {
  // The RTX 5090 takes 2^31 - 1 on x, so the device here reports the guarantee instead.
  gfx::DeviceOptions options = renderer_test::device_options();
  options.overrides.limits.push_back(
      gfx::LimitOverride{"maxComputeWorkGroupCount[0]", gfx::k_workgroup_count});
  gfx::Device device;
  std::string error;
  if (!device.create(options, &error)) {
    if (!renderer_test::device_profile().empty()) {
      FAIL_CHECK("ENGINE_GFX_TEST_DEVICE=" << renderer_test::device_profile() << ": " << error);
    }
    MESSAGE("no Vulkan device: " << error);
    return;
  }
  if (!device.features().buffer_int64_atomics) {
    MESSAGE("skipped: " << device.adapter().name << " has no 64-bit buffer atomics");
    return;
  }
  const u32 limit = device.caps().max_compute_workgroup_count_x;
  REQUIRE(limit == gfx::k_workgroup_count);
  // 32,400 small boxes and nothing else (the software rasterizer leaves a triangle wider than 64
  // pixels to the hardware path, so the ground would not be the same picture), three or four
  // clusters of each facing the eye.
  constexpr u32 k_side = 180;
  Vector<SceneInstance> boxes;
  for (u32 i = 0; i < k_side * k_side; ++i) {
    const f32 x = -6.0f + 12.0f * (static_cast<f32>(i % k_side) + 0.5f) / k_side;
    const f32 z = -6.0f + 12.0f * (static_cast<f32>(i / k_side) + 0.5f) / k_side;
    boxes.push_back(placed(0, Vec3{x, 0.1f, z}, 0.02f));
  }
  const std::span<const SceneInstance> all(boxes.data(), boxes.size());
  // **The pool in both of its dispatches** (R302; docs/experiments/deform-dispatch.md): over the
  // run, folded from the run's count, and over the dense list of the entries the allocator placed,
  // folded from the list's own count behind the allocator. The list's side is given a pool that
  // places more than 65,535 of the run's entries, so that it folds too: at the default budget it
  // places about 11,000 and would hold nothing past the limit. Both sides fill the pool with a
  // sentinel before the compared frame and count the placed blocks it left, so a row of the fold
  // the pass never ran shows as blocks, not only as a picture.
  const KeptTunable restore("renderer.deform.dense");
  struct Leg {
    RasterMode raster;
    bool dense;
  };
  for (const Leg leg : {Leg{RasterMode::Software, false}, Leg{RasterMode::Software, true},
                        Leg{RasterMode::Vertex, false}}) {
    const bool software = leg.raster == RasterMode::Software;
    CAPTURE(software);
    CAPTURE(leg.dense);
    REQUIRE(tunables::apply_overrides(leg.dense ? "renderer.deform.dense=true"
                                                : "renderer.deform.dense=false"));
    RenderSettings settings;
    settings.raster = leg.raster;
    settings.shadows = ShadowMode::Off;
    settings.occlusion = false;
    settings.deform = software;                           // the pool's passes over the same run
    if (leg.dense) settings.deform_pool_kib = 96 * 1024;  // about 136,000 of the boxes' blocks
    Rig rig;
    REQUIRE_MESSAGE(rig.build(device, all, false, settings), rig.error);
    if (!software && !rig.resolved.vertex_indexed) {
      MESSAGE("vertex path: skipped, the device draws no indexed cut");
      continue;
    }
    // The counts are read back a frame or two behind: the same view three times first.
    for (u32 f = 0; f < 3; ++f)
      REQUIRE_MESSAGE(rig.renderer.render_offscreen(frame_at(k_eye), &error), error);
    if (software && rig.resolved.deform_pass) {
      device.wait_idle();
      const gfx::BufferHandle pool = rig.scene.deform_pool.buffer;
      const u64 bytes = rig.scene.deform_pool.size & ~u64{3};
      REQUIRE_MESSAGE(
          gfx::submit_immediate(
              device, [&](gfx::CommandList cb) { cb.fill_buffer(pool, 0, bytes, k_pool_sentinel); },
              &error),
          error);
    }
    CapturedFrame shot;
    REQUIRE_MESSAGE(rig.renderer.capture(frame_at(k_eye), channels(), shot, &error), error);
    device.wait_idle();
    const FrameStats& last = rig.renderer.stats().last;
    const std::string name = !software ? "vertex" : leg.dense ? "software, list" : "software, runs";
    MESSAGE(name << ": " << rig.scene.pair_count() << " pairs, " << last.visible_sw
                 << " drawn by software and " << last.visible_hw << " by hardware");
    if (software) {
      REQUIRE(last.visible_sw > limit);
      const Vector<u32> sw =
          read_words(device, rig.scene.sw_args, rig.scene.args_offset(0), 4, error);
      REQUIRE_MESSAGE(sw.size() == 4, error);
      CHECK(sw[0] == last.visible_sw);  // the count, where its readers read it
      check_folded(sw, 1, last.visible_sw, limit, "software rasterizer");
      if (leg.dense) REQUIRE(rig.resolved.deform_pass);
      if (rig.resolved.deform_pass) {
        const Vector<u32> pool =
            read_words(device, rig.scene.deform_args, rig.scene.deform_args_offset(0, 2), 3, error);
        u32 blocks = 0;
        const u32 unwritten = unwritten_blocks(device, rig, last.visible_sw, blocks, error);
        MESSAGE(name << ": " << blocks << " of " << last.visible_sw << " entries placed, "
                     << unwritten << " placed blocks unwritten");
        CHECK(unwritten == 0);
        if (!leg.dense) {
          check_folded(pool, 0, last.visible_sw, limit, "deformed-vertex pool over the run");
        } else {
          // The list's count, behind the slots, where the allocator's third pass wrote it.
          const Vector<u32> header =
              read_words(device, rig.scene.deform_slots,
                         rig.scene.deform_dense_offset(2, rig.scene.visible_base(0, 2)), 1, error);
          REQUIRE_MESSAGE(header.size() == 1, error);
          CHECK(header[0] == blocks);
          REQUIRE(header[0] > limit);
          check_folded(pool, 0, header[0], limit, "deformed-vertex pool over the dense list");
        }
      }
    } else {
      REQUIRE(last.visible_hw > limit);
      const Vector<u32> expand = read_words(
          device, rig.scene.vertex_headers,
          rig.scene.vertex_header_offset(0, 0) + gfx::k_vertex_draw_expand_offset, 3, error);
      check_folded(expand, 0, last.visible_hw, limit, "vertex expansion");
    }
    RenderSettings mesh = settings;
    mesh.raster = RasterMode::Hardware;
    CapturedFrame expected;
    REQUIRE_MESSAGE(reference(device, all, mesh, expected, error), error);
    const Difference d = compare(shot, expected);
    MESSAGE(name << ": " << shot.covered << " pixels covered; " << d.ids << " id, " << d.depth
                 << " depth and " << d.color << " colour differences against the hardware path");
    if (!software) {
      CHECK(shot.covered == expected.covered);
      CHECK(d.ids == 0);
      CHECK(d.depth == 0);
      CHECK(d.color == 0);
      continue;
    }
    // **The software rasterizer is not the hardware's to the bit**, and never was: it is held to
    // the contract `domain/gfx/tests/visibility_tests.cpp` sets the two (edge rules along shared
    // edges and silhouettes, its own depth interpolation) — coverage under 1 % apart, 90 % of the
    // pixels both cover naming the same triangle, depth within a thousandth on average. Here the
    // triangles are a pixel or less across, where those differences are largest; a row the fold
    // lost or doubled would be thousands of boxes, far past all three.
    u32 mismatch = 0;
    u32 both = 0;
    u32 same = 0;
    f64 delta = 0.0;
    for (u32 p = 0; p < shot.width * shot.height; ++p) {
      const bool a = shot.ids[u64{p} * k_id_words] != k_no_id;
      const bool b = expected.ids[u64{p} * k_id_words] != k_no_id;
      if (a != b) ++mismatch;
      if (!a || !b) continue;
      ++both;
      bool id = true;
      for (u32 w = 0; w < k_id_words; ++w)
        id = id && shot.ids[u64{p} * k_id_words + w] == expected.ids[u64{p} * k_id_words + w];
      same += id ? 1u : 0u;
      delta += std::fabs(static_cast<f64>(shot.depth[p]) - static_cast<f64>(expected.depth[p]));
    }
    MESSAGE("software against hardware: " << mismatch << " pixels differ in coverage, " << same
                                          << " of " << both << " name the same triangle, mean "
                                          << "depth difference " << delta / std::max(both, 1u));
    CHECK(mismatch * 100 < expected.covered);
    CHECK(u64{same} * 100 >= u64{both} * 90);
    CHECK(delta / static_cast<f64>(std::max(both, 1u)) < 1.0e-3);
  }
}

// **No grouping of hand-overs grows a list on a frame** (F37; renderer.md, "The frame loop
// allocates nothing"). engine_view's frame loop once found the streamed trees' second flight
// allocating where its first had not: the world handed over a grouping of tiles in one frame the
// first flight never had, and three lists kept by the slot — each table set's pending runs, the
// drop order's ranks and the CPU's instance table with its room — passed what the first flight had
// grown them to. Here the same twelve tiles, one box and nine in turn, go by as a ring of two
// handed over one a frame; then, as the worst grouping, in another order (the small ones first,
// so a large one finds only small holes and the table reaches further than the first pass did),
// every hand-over between the same two frames. Over that second pass the frame thread makes no
// engine allocation and no device buffer: each list was sized by the instance capacity when the
// scene was loaded, which no grouping inside the capacity can pass.
TEST_CASE("dynamic instances: no grouping of hand-overs grows a list on the frame's thread") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE(gpu.why);
    return;
  }
  RenderSettings settings;
  settings.raster = RasterMode::Hardware;
  settings.shadows = ShadowMode::Off;
  settings.occlusion = true;
  const Vector<SceneInstance> head = prefix();
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, std::span<const SceneInstance>(head.data(), head.size()),
                            true, settings),
                  rig.error);
  constexpr u32 k_tiles = 12;
  Vector<Tile> tiles;
  for (u32 k = 0; k < k_tiles; ++k) {
    Vector<SceneInstance> boxes;
    const u32 count = k % 2 == 0 ? 1u : 9u;
    for (u32 i = 0; i < count; ++i) {
      boxes.push_back(placed(0,
                             Vec3{-6.0f + static_cast<f32>(k), 0.2f * static_cast<f32>(i),
                                  -4.0f - 0.5f * static_cast<f32>(i)},
                             0.3f));
    }
    tiles.push_back(make_tile(1000 + k, boxes));
  }
  // The caller's own tail, sized for every tile as a world sizes its combined tail at load: what
  // is counted below is the renderer's.
  Vector<SceneInstance> tail;
  tail.reserve(2 * 9);
  Vector<DynamicBlock> blocks;
  blocks.reserve(2);
  std::string error;
  const auto hand_over = [&](const Tile* first, const Tile* second) {
    const Tile* held[2] = {first, second};
    tail_of(std::span<const Tile* const>(held, 2), tail, blocks);
    return rig.renderer.set_dynamic_instances(
        std::span<const SceneInstance>(tail.data(), tail.size()),
        std::span<const DynamicBlock>(blocks.data(), blocks.size()), &error);
  };
  const auto next_frame = [&]() {
    rig.renderer.begin_frame();
    return rig.renderer.submit_frame(frame_at(k_eye), &error) != 0;
  };
  // The first pass: the ring of two passes over the tiles in order, one hand-over a frame.
  u32 first_end = 0;
  for (u32 k = 0; k <= k_tiles; ++k) {
    REQUIRE_MESSAGE(hand_over(k > 0 ? &tiles[k - 1] : nullptr, k < k_tiles ? &tiles[k] : nullptr),
                    error);
    first_end = std::max(first_end, rig.scene.tile_layout().instance_end());
    REQUIRE_MESSAGE(next_frame(), error);
  }
  for (u32 f = 0; f < 4; ++f)
    REQUIRE_MESSAGE(next_frame(), error);

  // The second pass: the small tiles first, then the large, every hand-over between two frames.
  u32 order[k_tiles];
  for (u32 k = 0; k < k_tiles; ++k)
    order[k] = k < k_tiles / 2 ? 2 * k : 2 * (k - k_tiles / 2) + 1;
  u32 second_end = 0;
  const u64 allocations = mem::allocations_on_thread();
  const u64 buffers = gfx::buffers_created_on_thread();
  for (u32 k = 0; k <= k_tiles; ++k) {
    REQUIRE_MESSAGE(
        hand_over(k > 0 ? &tiles[order[k - 1]] : nullptr, k < k_tiles ? &tiles[order[k]] : nullptr),
        error);
    second_end = std::max(second_end, rig.scene.tile_layout().instance_end());
  }
  for (u32 f = 0; f < 4; ++f)
    REQUIRE_MESSAGE(next_frame(), error);
  const u64 made = mem::allocations_on_thread() - allocations;
  const u64 made_buffers = gfx::buffers_created_on_thread() - buffers;
  MESSAGE("the first pass reached slot " << first_end << ", the second " << second_end
                                         << "; the second pass made " << made << " allocations and "
                                         << made_buffers << " device buffers");
  CHECK(second_end > first_end);  // the grouping reached past what the first pass grew
  CHECK(made == 0);
  CHECK(made_buffers == 0);
}

// **A growth's parts are stages of the trace** (W285; renderer.md, "What a hand-over's parts
// cost"): a tail past the instance capacity grows it once, under the hand-over's table fitting,
// and makes every table set again beneath that one growth, each stage counting its slots.
TEST_CASE("dynamic instances: a growth of the capacity is one stage, its table sets beneath it") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE(gpu.why);
    return;
  }
  RenderSettings settings;
  settings.raster = RasterMode::Hardware;
  settings.shadows = ShadowMode::Off;
  settings.occlusion = true;
  const Vector<SceneInstance> head = prefix();
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, std::span<const SceneInstance>(head.data(), head.size()),
                            true, settings),
                  rig.error);
  std::string error;
  rig.renderer.begin_frame();
  REQUIRE_MESSAGE(rig.renderer.submit_frame(frame_at(k_eye), &error) != 0, error);
  // Past the load's capacity, which is the head's count and half again in pages of 1,024 slots.
  constexpr u32 k_boxes = 2500;
  Vector<SceneInstance> boxes;
  for (u32 i = 0; i < k_boxes; ++i) {
    boxes.push_back(placed(
        0,
        Vec3{-8.0f + 0.01f * static_cast<f32>(i % 1000), 0.1f * static_cast<f32>(i / 1000), -9.0f},
        0.01f));
  }
  const Tile tile = make_tile(4000, boxes);
  Vector<SceneInstance> tail;
  Vector<DynamicBlock> blocks;
  const Tile* held[1] = {&tile};
  tail_of(std::span<const Tile* const>(held, 1), tail, blocks);
  profiling::TraceOptions options;
  options.sample_ms = 0;  // no sampler thread: the stages alone
  options.capacity = 4096;
  REQUIRE(profiling::trace_start(options));
  const bool handed = rig.renderer.set_dynamic_instances(
      std::span<const SceneInstance>(tail.data(), tail.size()),
      std::span<const DynamicBlock>(blocks.data(), blocks.size()), &error);
  profiling::trace_stop();
  Vector<profiling::TraceEvent> events;
  profiling::trace_snapshot(events);
  const u32 dropped = profiling::trace_dropped();
  profiling::trace_reset();
  REQUIRE_MESSAGE(handed, error);
  CHECK(dropped == 0);
  const auto named = [](const profiling::TraceEvent& e, const char* name) {
    return e.kind == profiling::TraceKind::stage && std::strcmp(e.name, name) == 0;
  };
  const auto parent_of = [&events](const profiling::TraceEvent& e) {
    const profiling::TraceEvent* found = nullptr;
    for (const profiling::TraceEvent& other : events) {
      if (other.kind == profiling::TraceKind::stage && other.id == e.parent) found = &other;
    }
    return found;
  };
  u32 fits = 0;
  u32 grown = 0;
  u32 grown_under = 0;
  u64 grown_items = 0;
  u32 sets = 0;
  u32 sets_under = 0;
  for (const profiling::TraceEvent& e : events) {
    const profiling::TraceEvent* parent = parent_of(e);
    if (named(e, "tiles fit tables")) {
      ++fits;
    } else if (named(e, "tiles capacity grown")) {
      ++grown;
      grown_items = e.items;
      grown_under += parent != nullptr && named(*parent, "tiles fit tables") ? 1u : 0u;
    } else if (named(e, "tiles table set made")) {
      ++sets;
      sets_under += parent != nullptr && named(*parent, "tiles fit tables") ? 1u : 0u;
    }
  }
  MESSAGE("one hand-over of " << k_boxes << " boxes: " << grown << " growth to " << grown_items
                              << " slots, " << sets << " table sets made");
  CHECK(fits == 1);
  CHECK(grown == 1);
  CHECK(grown_under == 1);
  CHECK(grown_items >= k_boxes);  // the slots it grew to, counted by the stage
  CHECK(sets >= 2);               // every set, two at the least, made again by the one growth
  CHECK(sets_under == sets);
  rig.renderer.begin_frame();
  REQUIRE_MESSAGE(rig.renderer.submit_frame(frame_at(k_eye), &error) != 0, error);
}
