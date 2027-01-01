// The GPU timer's room (roadmap T448; docs/subsystems/renderer.md, "The timer says when it is
// full"). `gfx::GpuTimer` holds a fixed number of zones a frame, and one begun past it is timed by
// nobody: its pass is missing from the buckets and the total is short. What is held here: the
// frame's record and the summary carry how many zones a frame opened and lost (no device); the
// fullest frame there is, its features drawn by this module or stood in for, opens the stated
// number and loses none, which is what holds the sum the renderer sizes its timer by
// (../src/timer_room.h), held to the table exactly with no device; and a timer one zone too small
// says so.

#include "../src/timer_room.h"
#include "test_device.h"

#include <core/json/json.h>
#include <core/json/json_value.h>
#include <core/schema/json_reflect.h>
#include <domain/gfx/device.h>
#include <domain/gfx/gpu_timer.h>
#include <domain/gfx/render_graph.h>
#include <domain/gfx/resources.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/flythrough.h>
#include <systems/renderer/frame_pass.h>
#include <systems/renderer/frame_step.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_paths.h>

#include <cstring>
#include <span>
#include <string>
#include <tile_mesh_fixture.h>

using namespace engine;
using namespace engine::renderer;

namespace {

constexpr u32 k_width = 320;
constexpr u32 k_height = 180;

struct Gpu {
  gfx::Device device;
  std::string why;
  bool ok = false;
  Gpu() {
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
};

struct ScopedTunable {
  tunables::Tunable* tunable = nullptr;
  std::string previous;
  ScopedTunable(const char* name, const char* value) {
    tunable = tunables::find(name);
    REQUIRE_MESSAGE(tunable != nullptr, name);
    tunable->append_value(previous);
    REQUIRE_MESSAGE(tunable->set_from_text(value), name);
  }
  ~ScopedTunable() {
    if (tunable != nullptr) (void)tunable->set_from_text(previous);
  }
  ScopedTunable(const ScopedTunable&) = delete;
  ScopedTunable& operator=(const ScopedTunable&) = delete;
};

struct Rig {
  ResolvedSettings resolved;
  GpuScene scene;
  SceneRenderer renderer;
  std::string error;

  bool build(const gfx::Device& device, const SceneData& data, const RenderSettings& settings,
             u32 timer_zones = 0) {
    resolve_settings(settings, device.features(), &data, resolved);
    if (check_availability(resolved, device.features()) != RenderAvailability::Ok) {
      error = "unavailable";
      return false;
    }
    if (!scene.create(device, data, resolved, &error)) return false;
    SceneRenderer::Desc rd;
    rd.accumulation_budget = renderer_test::unstated_budget();
    rd.width = k_width;
    rd.height = k_height;
    rd.timer_zones = timer_zones;
    return renderer.create(device, scene, resolved, rd, &error);
  }

  bool fly(const FrameDesc& frame) {
    renderer.begin_frame();
    return renderer.submit_frame(frame, &error) != 0;
  }
};

// The renderer's own hills, for the cases that need any frame at all.
SceneDesc hills() {
  SceneDesc desc;
  desc.meshes.push_back("");
  desc.heightfield_grid = 65;
  desc.cache = false;
  return desc;
}

// At noon of the scene's first day, so a sky's sun is up and its passes trace.
FrameDesc looking(const SceneData& data, u32 f) {
  FrameDesc frame;
  const Vec3 back{0.6f * data.radius, 0.35f * data.radius, 0.6f * data.radius};
  frame.camera.position = absolute(data.center, back);
  frame.camera.target = data.center;
  frame.frame_index = f;
  frame.dt_s = 1.0 / 60.0;
  frame.world_time_s = static_cast<f64>(f) / 60.0;
  frame.sky_time_s = 12.0 * 3600.0 + frame.world_time_s;
  return frame;
}

// A host's passes stood in for: `zones` transfer passes writing a buffer of its own, a timer zone
// each. As a frame pass with six it is the medium's shape (systems/volumetrics, which this module
// does not link), as a frame step with one a host's step. `with` is recorded behind it: more zones
// than the tables of passes and steps have places.
struct StandIn {
  const gfx::Device* device = nullptr;
  gfx::BufferResource buffer;
  const char* zone = "";
  u32 zones = 1;
  StandIn* with = nullptr;

  StandIn() = default;
  StandIn(const StandIn&) = delete;
  StandIn& operator=(const StandIn&) = delete;
  ~StandIn() {
    if (device != nullptr) gfx::destroy_buffer(*device, buffer);
  }
  bool create(const gfx::Device& on, const char* name, u32 count, std::string& error) {
    zone = name;
    zones = count;
    if (!gfx::create_buffer(on, 256, gfx::BufferUsage::TransferDst, false, buffer, &error))
      return false;
    device = &on;
    return true;
  }
  void record(gfx::RenderGraph& graph, gfx::GpuTimer* timer) {
    const gfx::RgBuffer target = graph.import_buffer(zone, buffer);
    for (u32 z = 0; z < zones; ++z) {
      graph.add_pass(
          zone, gfx::PassKind::Transfer,
          [target](gfx::PassBuilder& b) { b.write(target, gfx::Access::TransferWrite); },
          [this, timer](gfx::CommandList cb, gfx::RenderGraph&) {
            timer->begin(cb, zone);
            cb.fill_buffer(buffer.buffer, 0, buffer.size, 0u);
            timer->end(cb);
          });
    }
    if (with != nullptr) with->record(graph, timer);
  }
};

bool stand_in_pass(const FramePassContext& context, void* user, std::string*) {
  static_cast<StandIn*>(user)->record(*context.graph, context.timer);
  return true;
}

bool stand_in_step(const FrameStepContext& context, void* user, std::string*) {
  static_cast<StandIn*>(user)->record(*context.graph, context.timer);
  return true;
}

// The scene the fullest frame is drawn from: the grove, whose trees sway (so the deformed-vertex
// pool's passes run) and are masked, where the flora capability is, the renderer's hills where it
// is not; under a sky where that capability is.
bool fullest_scene(SceneData& data, std::string& error) {
  SceneDesc desc = hills();
#if defined(ENGINE_RENDERER_TESTS_FLORA)
  desc = SceneDesc{};
  desc.cache = false;
  const std::string file =
      test::data_path(ENGINE_SOURCE_DIR "/content/test-scenes/grove/scene.json",
                      "content/test-scenes/grove/scene.json");
  if (!read_scene_file(file, desc, error)) return false;
#endif
#if defined(ENGINE_FRAME_PASS_TESTS_SKY)
  scene::Sky entry;
  entry.latitude_deg = 31.1f;
  entry.day_of_year = 100.0f;
  entry.turbidity = 1.6f;
  desc.sky = entry;
#endif
  if (!load_scene(desc, data, error)) return false;
  data.dynamic = true;      // it takes a tail, so a frame that changes it writes its tables
  data.tile_meshes = true;  // and meshes with it, so a frame may move some and take one in
  return true;
}

// **What a frame can open that this scene cannot make**, stood in for behind the first frame step:
// the live bodies' fit, the morph shapes' cache, the reflections' far field, the water's
// reflection, the textures' residency (whose feedback is a pass above), and the sky's glow, which
// is drawn with the sun down where the bounce and the sun's passes want it up. Last, the resolve's
// two water classes, a zone each only with the frame's zones published.
struct Elsewhere {
  const char* zone;
  u32 zones;
  bool published_only;
};
constexpr Elsewhere k_elsewhere[] = {
    {"live fit", 1, false},      {"deform cache", 1, false},      {"far tlas", 2, false},
    {"water reflect", 1, false}, {"texture residency", 1, false}, {"sky glow", 1, false},
    {"resolve water", 2, true},
};
constexpr u32 k_elsewhere_count = sizeof(k_elsewhere) / sizeof(k_elsewhere[0]);

// What this device and this build can do of the fullest frame's features.
struct Features {
  bool sky = true;
  bool deform = true;    // the scene's trees sway
  bool masked = true;    // and are alpha-tested, a second draw
  bool cascades = true;  // the maps, far
  bool traced = true;    // the rays, near, and the bounce
  bool cached = true;    // the cluster cache, in two slot classes
  bool indexed = true;   // the vertex path expands its indices
  bool published = true;
};

// A zone of the fullest frame: how many times it is opened, 0 where its feature is not there.
struct Due {
  const char* zone;
  u32 zones;
};

// **Every zone of the fullest frame of one view, by name** (roadmap R547): the frame behind a gap
// in which the tail lost a block, a mesh was moved to make a run and another admitted into it, in
// the scene's second frame, whose table set is carried over from the first's.
u32 fullest_frame(const Features& with, Vector<Due>& out) {
  out.clear();
  const auto add = [&](const char* zone, u32 zones, bool has = true) {
    out.push_back(Due{zone, has ? zones : 0u});
  };
  for (const char* step : {"test step 0", "test step 1", "test step 2", "test step 3"})
    add(step, 1);
  add("medium", 6);  // its four, and its shafts' two (R465), stood in for under the maps as well
  add("rain", 2);
  add("collision", 1);
  add("feedback", 1);
  for (const Elsewhere& e : k_elsewhere)
    add(e.zone, e.zones, !e.published_only || with.published);
  add("terrain upload", 3);  // the room's gather and scatter, and the admission's copies
  add("table carry", 1);
  add("pair shift", 1);
  add("table copy", 1);
  add("pair expand", 1);
  add("mesh bounds", 1);
  add("cull node measure", 1);
  add("cull nodes", 2);
  add("cull instances", 1);
  add("cull instances fold", 1);
  add("cull", 1);
  // The deformed pool, once for the picture's run and once for the traced casters'.
  const u32 runs = with.traced ? 2u : 1u;
  add("deform alloc", runs, with.deform);
  add("deform", runs, with.deform);
  add("motion pool", runs, with.deform);
  add("hw", (with.indexed ? 1u : 0u) + (with.masked ? 2u : 1u));
  add("hiz", 1);  // the occlusion term's
  add("shadow cull nodes", 2, with.cascades);
  add("shadow cull instances", 1, with.cascades);
  add("shadow cull instances fold", 1, with.cascades);
  add("shadow cull", 1, with.cascades);
  // The cascades' pool, two zones, their index expansion and their raster.
  add("shadow", (with.deform ? 2u : 0u) + (with.indexed ? 1u : 0u) + 1u, with.cascades);
  for (const char* chain : {"records", "ranges", "ranges drop", "emit", "clas", "blas", "tlas"})
    add(chain, 1, with.traced);
  add("cache", 2, with.cached);
  add("clas cache", 1, with.cached);
  add("clas cache small", 1, with.cached);
  add("motion", 1);
  add("half sun", 2, with.traced);  // the half-rate pass and the sun's own
  add("gi sample", 1, with.traced);
  add("gi hits", 1, with.traced);
  add("gi fold", 1, with.traced);
  add("resolve classify", 1);
  add("resolve", 1);
  for (const char* drawn :
       {"resolve sky", "resolve rigid", "resolve ground", "resolve masked", "resolve deformed"})
    add(drawn, 1, with.published);
  add("exposure", 1);
  add("white balance", 1, with.sky);
  add("accumulate head", 1);
  add("accumulate", 1);
  add("glare", 1);  // R473: every image of the run in one zone
  add("frame encode", 1);
  add("sky", 3, with.sky);
  u32 zones = 0;
  for (const Due& due : out)
    zones += due.zones;
  return zones;
}

// The stated numbers, `renderer.frame.zones` off and on: a pass added to a frame moves them, and
// the renderer's sum (`timer_room`) with them.
//
// **The room is three more, and none of it is to spare.** The table's frame is not a renderer's
// first, and the first one under a sky also makes the sky's load tables, a zone each. That makes 85
// and 92 a bound: a new scene's first frame has no table to carry, no pair to shift and no mesh to
// move, so only a new renderer over a scene another has drawn could reach it, and no case flies
// one. The room is held to that bound exactly, or a sum one to three short would lose nothing here.
constexpr u32 k_fullest = 82;
constexpr u32 k_fullest_published = 89;

// The two rocks of the gap: the room is filled with the small one, and the large one fits only
// where two of them were.
bool load_gap_rocks(const SceneData& data, PlacementMeshData& small, PlacementMeshData& large,
                    std::string& error) {
  const auto load = [&](i32 x, u32 grid, PlacementMeshData& into) {
    scene_gen::PlacementMesh mesh;
    mesh.path = test::tile_rock_path(x, 0);
    mesh.name = "rock";
    mesh.recipe = test::tile_rock_recipe(x, 0, grid);
    return load_placement_mesh(mesh, data.mesh_options, into, error);
  };
  return load(0, 28, small) && load(1, 34, large);
}

// The tail and the mesh room of the fullest frame. Before the first frame the room is full of small
// rocks, and the tail is a block of them whose pairs are enough for the layout to number the rest
// again once it goes, one that stays, and one that changes every frame. Before the second, the
// first block goes, and the rock between two retired ones is slid for the large one's admission.
struct Gap {
  PlacementMeshData small;
  PlacementMeshData large;
  Vector<SceneInstance> tail;
  Vector<DynamicBlock> blocks;

  static constexpr u32 k_left = 0;  // the room's slots, in the arena's order
  static constexpr u32 k_slid = 1;
  static constexpr u32 k_right = 2;

  bool hand_over(Rig& rig, u32 leaving, u32 changing) {
    tail.clear();
    blocks.clear();
    const auto block = [&](u64 key, u32 count, u32 mesh, f32 scale, f32 z) {
      DynamicBlock placed;
      placed.key = key;
      placed.first = tail.size();
      placed.count = count;
      for (u32 k = 0; k < count; ++k) {
        SceneInstance instance;
        instance.mesh = mesh;
        instance.transform.position = Vec3{4.0f + 3.0f * static_cast<f32>(k % 16), 0.0f, z};
        instance.transform.scale = Vec3{scale, scale, scale};
        tail.push_back(instance);
      }
      if (count != 0) blocks.push_back(placed);
    };
    const u32 rock = rig.scene.mesh_room().first_mesh + k_slid;
    block(1, leaving, rock, 0.05f, 8.0f);
    block(2, 2, rock, 0.25f, 6.0f);
    block(3, changing, 0, 0.25f, 4.0f);
    return rig.renderer.set_dynamic_instances(
        std::span<const SceneInstance>(tail.data(), tail.size()),
        std::span<const DynamicBlock>(blocks.data(), blocks.size()), &rig.error);
  }

  void before(Rig& rig, u32 frame) {
    const GpuScene::MeshRoom room = rig.scene.mesh_room();
    const u32 clusters = small.lod.mesh.clusters.size();
    if (frame == 0) {
      for (u32 slot = 0; rig.scene.mesh_fits(clusters, GpuScene::mesh_materials(small)); ++slot) {
        REQUIRE(slot < room.slots);
        REQUIRE_MESSAGE(rig.renderer.admit_mesh(room.first_mesh + slot, small, &rig.error),
                        rig.error);
      }
    }
    // Holes past the least the layout counts, and past its share of the pairs (1 % of them, below).
    const u32 leaving =
        (2u * k_compact_min_holes + rig.scene.static_pair_count() / 50u) / clusters + 1u;
    REQUIRE_MESSAGE(hand_over(rig, frame == 0 ? leaving : 0u, 1 + frame % 2), rig.error);
    if (frame != 1) return;
    REQUIRE_MESSAGE(rig.renderer.retire_mesh(room.first_mesh + k_left, &rig.error), rig.error);
    REQUIRE_MESSAGE(rig.renderer.retire_mesh(room.first_mesh + k_right, &rig.error), rig.error);
    const u32 wanted = large.lod.mesh.clusters.size();
    REQUIRE(rig.renderer.make_mesh_run(wanted, GpuScene::mesh_materials(large), 0, 0) ==
            MeshRun::made);
    REQUIRE_MESSAGE(rig.renderer.admit_mesh(room.first_mesh + k_left, large, &rig.error),
                    rig.error);
  }
};

}  // namespace

// ---- the record and the summary, no device -----------------------------------------------------

TEST_CASE("timer capacity: the frame's record carries the zones opened and lost") {
  FrameStats stats;
  stats.gpu.valid = true;
  stats.gpu.span_ms = 1.0;
  stats.gpu.timer_zones = 81;
  stats.gpu.timer_zones_lost = 3;
  const std::string text = write_json(schema::to_json(frame_record(stats, 0, 0, 0.0)),
                                      JsonWriteOptions{.pretty = false});
  JsonValue json;
  REQUIRE(parse_json(text, json).ok);
  scene::FrameRecord record;
  schema::ReadContext ctx;
  REQUIRE(schema::from_json(record, json, ctx));
  REQUIRE(ctx.ok());
  REQUIRE(record.gpu_frame.has_value());
  CHECK(record.gpu_frame->timer_zones == 81u);
  CHECK(record.gpu_frame->timer_zones_lost == 3u);
  CHECK_FALSE(record.gpu_frame->zones_ns.has_value());  // the record's own drops are another count

  // A record written before them reads, and says neither.
  JsonValue before;
  REQUIRE(
      parse_json(R"({"repeat":0,"frame":3,"gpu_frame":{"span_ms":20.4,"untimed_ms":0.1}})", before)
          .ok);
  scene::FrameRecord old;
  schema::ReadContext old_ctx;
  REQUIRE(schema::from_json(old, before, old_ctx));
  REQUIRE(old_ctx.ok());
  REQUIRE(old.gpu_frame.has_value());
  CHECK(old.gpu_frame->timer_zones == 0u);
  CHECK(old.gpu_frame->timer_zones_lost == 0u);
}

TEST_CASE("timer capacity: the summary carries the most a frame opened and lost beside the room") {
  Stats stats;
  stats.timer.capacity = 78;
  stats.timer.most_zones = 81;
  stats.timer.most_lost = 3;
  scene::FlythroughSummary summary;
  CHECK_FALSE(summary.timer.has_value());  // a run with no renderer
  summarize_stats(stats, summary);
  REQUIRE(summary.timer.has_value());
  CHECK(summary.timer->capacity == 78u);
  CHECK(summary.timer->most_zones == 81u);
  CHECK(summary.timer->most_lost == 3u);
}

TEST_CASE("timer capacity: the fullest frame's zones add up to the stated numbers") {
  Vector<Due> due;
  Features with;
  const u32 published = fullest_frame(with, due);
  CHECK(published == k_fullest_published);
  with.published = false;
  const u32 plain = fullest_frame(with, due);
  CHECK(plain == k_fullest);
  // The sum the renderer sizes its timer by, for one view: the table's zones and the three of a
  // first frame, no more and no fewer. A pass added to the table alone is red here, with no card.
  CHECK(k_sky_load_table_zones == 3u);
  CHECK(timer_room(1, true) == published + k_sky_load_table_zones);
  CHECK(timer_room(1, false) == plain + k_sky_load_table_zones);

  // The gap's premise, which a device would find out at the end of a flight: the large rock fits
  // neither a small one's run nor what a room full of them leaves, and does fit two of them.
  test::register_tile_rocks();
  std::string error;
  SceneData data;
  REQUIRE_MESSAGE(load_scene(hills(), data, error), error);
  PlacementMeshData small;
  PlacementMeshData large;
  REQUIRE_MESSAGE(load_gap_rocks(data, small, large, error), error);
  const u32 one = small.lod.mesh.clusters.size();
  const u32 wanted = large.lod.mesh.clusters.size();
  MESSAGE("clusters: a small rock " << one << ", the large " << wanted);
  CHECK(wanted > one);
  CHECK(wanted <= 2 * one);
}

// ---- on a device -------------------------------------------------------------------------------

// **What holds the renderer's sum** (`timer_room`): the features that add a frame its
// zones, together, for one view — traced shadows near and the cascades far, the bounce, the sun's
// own pass beside the half-rate one, a sky, the exposure, the white balance, the accumulation, its
// head and its inputs, the glare (R473), the resolve by class, the cull by nodes, the occlusion
// term's Hi-Z, a medium's four zones and its shafts' two (R465, which a frame with maps never
// opens: stood in for all the same, since the room is one sum), the rain's two, the collision's
// drawing and the textures' feedback, stood in for, four frame steps, a swaying scene, a tail that
// changes every frame, the cluster cache in two slot classes, and a frame behind a gap that moved a
// mesh, admitted one and numbered the tail's pairs again (R547) — and no zone lost. On the vertex
// path, whose index expansion is a zone more for the picture and one for the cascades than the mesh
// path has. Flown with the frame's zones published, which gives the timer a class's draw each and
// names what ran, and without, which is the room a player's frame has. What wants a scene of its
// own is stood in for (`k_elsewhere`).
//
// Where the device has every feature the most a frame opened is a stated number, held to equality:
// a frame that opened fewer is not the fullest, and one that opened more has a zone the table
// (`fullest_frame`) does not know. A red here after a pass is added is answered by the pass's row
// in that table, the stated number, and the pass's zones in the sum.
TEST_CASE("timer capacity: the fullest frame of one view loses no zone") {
  Gpu gpu;  // first: the scene's load is the case's longest part in a debug build
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const ScopedTunable gi("renderer.gi.mode", "bounce");
  const ScopedTunable split("renderer.gi.split", "true");
  const ScopedTunable sun("renderer.shadow.sun_pass", "true");
  const ScopedTunable half("renderer.resolve.half_rate_centre", "true");
  const ScopedTunable occluded("renderer.lod.occluded_scale", "4");
  const ScopedTunable nodes("renderer.cull.nodes", "true");
  const ScopedTunable classes("renderer.resolve.classes", "draws");
  const ScopedTunable exposure("renderer.exposure.adapt", "true");
  // The sky's white, the one a dispatch writes: a named illuminant's is copied by the CPU, no zone.
  const ScopedTunable white("renderer.display.white", "sky");
  const ScopedTunable accumulation("renderer.reconstruction.accumulation", "on");
  const ScopedTunable head("renderer.reconstruction.accumulate_head_rows", "4");
  const ScopedTunable glare("renderer.display.glare", "lens");
  // The cache's small class: a cluster of the scene's in each (`rt_cache_small_slots`, below).
  const ScopedTunable cache("renderer.rt.cache", "true");
  const ScopedTunable small_class("renderer.rt.cache_small_triangles", "64");
  // A room a few dozen rocks fill, whose meshes may move, and holes numbered away at 1 %.
  const ScopedTunable budget("renderer.meshes.budget_mib", "2");
  const ScopedTunable compact("renderer.meshes.compact_clusters", "4096");
  const ScopedTunable holes("renderer.tiles.compact_pct", "1");

  test::register_tile_rocks();
  std::string error;
  SceneData data;
  REQUIRE_MESSAGE(fullest_scene(data, error), error);
  Gap gap;
  REQUIRE_MESSAGE(load_gap_rocks(data, gap.small, gap.large, error), error);
  RenderSettings settings;
  settings.raster = RasterMode::Vertex;
  settings.shadows = ShadowMode::Hybrid;  // the maps alone on a device that traces nothing

  for (const char* published : {"true", "false"}) {
    CAPTURE(std::string(published));
    const bool publishes = std::strcmp(published, "true") == 0;
    const ScopedTunable zones("renderer.frame.zones", published);
    // The stand-ins before the renderer, so that they outlive its frames.
    constexpr const char* k_steps[] = {"test step 0", "test step 1", "test step 2", "test step 3"};
    static_assert(sizeof(k_steps) / sizeof(k_steps[0]) == k_max_frame_steps);
    // The medium's four zones and its shafts' two, the rain's two (its map's copy and its
    // dispatches), and one each for the collision's drawing and the textures' feedback.
    constexpr const char* k_passes[] = {"medium", "rain", "collision", "feedback"};
    constexpr u32 k_pass_zones[] = {6, 2, 1, 1};
    constexpr u32 k_pass_count = sizeof(k_passes) / sizeof(k_passes[0]);
    StandIn passes[k_pass_count];
    StandIn steps[k_max_frame_steps];
    StandIn elsewhere[k_elsewhere_count];
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, data, settings), rig.error);
    REQUIRE(rig.scene.dynamic());
    REQUIRE(rig.scene.mesh_mover() != nullptr);
    REQUIRE(rig.resolved.accumulation == Accumulation::On);
    for (u32 p = 0; p < k_pass_count; ++p) {
      REQUIRE_MESSAGE(passes[p].create(gpu.device, k_passes[p], k_pass_zones[p], rig.error),
                      rig.error);
      REQUIRE_MESSAGE(rig.renderer.add_frame_pass(FramePassStage::AfterResolve, stand_in_pass,
                                                  &passes[p], passes[p].zone, &rig.error),
                      rig.error);
    }
    // The renderer's own four beside them, every pass there is today: the exposure, the white
    // balance, the accumulation and the glare. The table is full (frame_pass.h).
    CHECK(rig.renderer.frame_pass_count() == 4 + k_pass_count);
    CHECK(rig.renderer.frame_pass_count() == k_max_frame_passes);
    for (u32 s = 0; s < k_max_frame_steps; ++s) {
      REQUIRE_MESSAGE(steps[s].create(gpu.device, k_steps[s], 1, rig.error), rig.error);
      REQUIRE_MESSAGE(
          rig.renderer.add_frame_step(stand_in_step, nullptr, &steps[s], steps[s].zone, &rig.error),
          rig.error);
    }
    StandIn* behind = &steps[0];
    for (u32 e = 0; e < k_elsewhere_count; ++e) {
      if (k_elsewhere[e].published_only && !publishes) continue;
      REQUIRE_MESSAGE(
          elsewhere[e].create(gpu.device, k_elsewhere[e].zone, k_elsewhere[e].zones, rig.error),
          rig.error);
      behind->with = &elsewhere[e];
      behind = &elsewhere[e];
    }

    Features with;
#if !defined(ENGINE_FRAME_PASS_TESTS_SKY)
    with.sky = false;
#endif
    with.deform = rig.resolved.deform_pass;
    with.masked = rig.scene.has_masked();
    with.cascades = rig.resolved.csm;
    with.traced = rig.resolved.hybrid;
    with.cached = rig.scene.rt_cache() && rig.scene.rt_cache_small_slots() != 0;
    with.indexed = rig.resolved.vertex_indexed;
    with.published = publishes;
    const bool whole = with.sky && with.deform && with.masked && with.cascades && with.traced &&
                       with.cached && with.indexed;
    if (with.traced && gpu.device.features().cluster_acceleration_structure)
      CHECK(rig.scene.rt_cache_small_slots() != 0u);  // both slot classes, or the frame is short

    // Each frame's counts come back `frames_in_flight` frames later, at the fold in `begin_frame`.
    constexpr u32 k_frames = 12;
    std::string fullest;         // the zones of the frame that opened the most, by name, in order
    Vector<std::string> opened;  // the same, one each
    u32 most = 0;
    for (u32 f = 0; f < k_frames; ++f) {
      gap.before(rig, f);
      REQUIRE_MESSAGE(rig.fly(looking(data, f)), rig.error);
      const FrameGpu& last = rig.renderer.stats().last.gpu;
      if (last.timer_zones <= most) continue;
      most = last.timer_zones;
      fullest.clear();
      opened.clear();
      for (const gfx::GpuTimer::Zone& zone : last.zones) {
        fullest += fullest.empty() ? "" : ", ";
        fullest += zone.name;
        opened.push_back(std::string(zone.name));
      }
    }
    rig.renderer.wait_idle();
    const TimerStats timer = rig.renderer.stats().timer;
    MESSAGE("zones opened " << timer.most_zones << " of capacity " << timer.capacity << ", lost "
                            << timer.most_lost
                            << std::string(with.traced ? " (traced" : " (maps alone")
                            << ", renderer.frame.zones " << std::string(published) << ")");
    REQUIRE(timer.most_zones > 0u);
    CHECK(timer.most_lost == 0u);
    // The room this frame leaves is a first frame's under a sky: the renderer took the sum, whole.
    CHECK(timer.capacity == (publishes ? k_fullest_published : k_fullest) + k_sky_load_table_zones);
    // By name first, so that a count that is off says which zone it is off by.
    if (!opened.empty()) {  // published nothing: the names are the other flight's
      MESSAGE("the fullest frame's zones: " << fullest);
      Vector<Due> due;
      (void)fullest_frame(with, due);
      for (const Due& d : due) {
        u32 times = 0;
        for (const std::string& name : opened)
          times += name == d.zone ? 1u : 0u;
        if (whole)
          CHECK_MESSAGE(times == d.zones, "the zone '" << std::string(d.zone) << "' opened "
                                                       << times << " times, not " << d.zones);
        else
          CHECK_MESSAGE((times != 0 || d.zones == 0),
                        "the zone '" << std::string(d.zone) << "' was not opened");
      }
      for (const std::string& name : opened) {
        bool known = false;
        for (const Due& d : due)
          known = known || name == d.zone;
        CHECK_MESSAGE(known, "the table has no zone '" << name << "'");
      }
    }
    if (whole)
      CHECK(timer.most_zones == (publishes ? k_fullest_published : k_fullest));
    else
      MESSAGE("a feature of the fullest frame is not here: its count is not held");
  }
}

// The count itself, through the renderer: a timer with one zone fewer than a plain frame opens
// (`SceneRenderer::Desc::timer_zones`) loses at least one, in the frame's stats and in the run's,
// which a reset of the stats keeps.
TEST_CASE("timer capacity: a timer one zone too small says what it lost") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  std::string error;
  SceneData data;
  REQUIRE_MESSAGE(load_scene(hills(), data, error), error);
  RenderSettings settings;
  settings.shadows = ShadowMode::Off;
  constexpr u32 k_frames = 6;
  u32 opened = 0;
  {
    Rig whole;
    REQUIRE_MESSAGE(whole.build(gpu.device, data, settings), whole.error);
    for (u32 f = 0; f < k_frames; ++f)
      REQUIRE_MESSAGE(whole.fly(looking(data, f)), whole.error);
    whole.renderer.wait_idle();
    const FrameGpu& last = whole.renderer.stats().last.gpu;
    opened = last.timer_zones;
    CHECK(last.timer_zones_lost == 0u);
    CHECK(whole.renderer.stats().timer.capacity > opened);
  }
  REQUIRE(opened > 1u);

  Rig tight;
  REQUIRE_MESSAGE(tight.build(gpu.device, data, settings, opened - 1), tight.error);
  for (u32 f = 0; f < k_frames; ++f)
    REQUIRE_MESSAGE(tight.fly(looking(data, f)), tight.error);
  tight.renderer.wait_idle();
  const FrameGpu& last = tight.renderer.stats().last.gpu;
  MESSAGE("a frame of " << last.timer_zones << " zones through a timer of " << opened - 1
                        << " lost " << last.timer_zones_lost);
  CHECK(tight.renderer.stats().timer.capacity == opened - 1);
  CHECK(last.timer_zones == opened);
  CHECK(last.timer_zones_lost >= 1u);
  CHECK(tight.renderer.stats().timer.most_lost >= 1u);
  tight.renderer.reset_stats();
  CHECK(tight.renderer.stats().timer.most_lost >= 1u);
  CHECK(tight.renderer.stats().timer.capacity == opened - 1);
}
