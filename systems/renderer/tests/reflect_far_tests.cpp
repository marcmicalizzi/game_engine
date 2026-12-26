// The reflections' far field's top level is kept from frame to frame (roadmap R276; reflect_far.h;
// docs/experiments/reflection-reach.md, "The far field"). It is measured from the corner of the
// eye's cell, so it stands while the eye crosses the cell, and the rays are taken to that corner.
//
// With no device: when a frame builds it (`reflect_far_rebuild`), what makes it stale and when that
// counts (`ReflectFarTop`), the origin's arithmetic held to `engine::relative` and to f64, and that
// no shader traces the far field but the two functions that move their ray. With one that has
// cluster structures and ray queries: over a path that crosses cells and a tower that moves, the
// pictures are the ones the every-frame arm draws, the builds are the crossings and the move, and
// rays traced as a reflection traces them meet the instance, cluster and triangle that a top level
// built from the eye itself gives them.

#include "test_device.h"

#include <core/math/world.h>
#include <domain/gfx/acceleration.h>
#include <domain/gfx/bindless.h>
#include <domain/gfx/device.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/resources.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/reflect_far.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <shaders/far_field_probe.spv.h>
#include <span>
#include <string>

using namespace engine;
using namespace engine::renderer;

namespace {

// ---- the arithmetic -----------------------------------------------------------------------------

// One float step at the size of `v`.
f64 step_at(f64 v) {
  const f32 size = static_cast<f32>(std::fabs(v));
  return static_cast<f64>(std::nextafter(size, std::numeric_limits<f32>::infinity())) -
         static_cast<f64>(size);
}

// Eyes on both sides of a cell's edges, near the world's origin and far from it.
constexpr f64 k_bases[] = {0.0, -64.0, 419392.0, 1.0e7, -1.0e8};
constexpr f64 k_offsets[] = {0.0, 0.001, 1.7, 31.999, 33.333333333, 63.9, 63.9999999, 64.1};

// ---- the device's half --------------------------------------------------------------------------

constexpr u32 k_width = 480;
constexpr u32 k_height = 270;
constexpr f64 k_morning_s = 10.0 * 3600.0;  // the sky's epoch is midnight; the fixture's 10:00
constexpr u32 k_moved = 3;                  // "tower 40 m behind", in the scene file's order
constexpr f64 k_move_m = 8.0;               // more than the tower's 6 m, so the two do not overlap

// The path: along the front in the eye's first cell, over its edge at z = 64, over the one at
// x = 0, and back to where it began.
constexpr f64 k_path[][3] = {{0.0, 1.7, 0.0},  {0.0, 1.7, 1.5},  {0.0, 1.7, 63.9},
                             {0.0, 1.7, 64.1}, {0.0, 1.7, 66.0}, {-0.2, 1.7, 66.0},
                             {0.0, 1.7, 0.0}};
constexpr u32 k_stops = static_cast<u32>(sizeof(k_path) / sizeof(k_path[0]));

WorldPos stop_at(u32 i) { return {k_path[i][0], k_path[i][1], k_path[i][2]}; }
Vec3i cell_at(u32 i) { return to_eye(stop_at(i)).cell; }

// At the front, ten degrees up.
Camera camera_from(WorldPos eye) {
  Camera c;
  c.position = eye;
  c.target = eye + DVec3{9.84807753, 1.73648178, 0.0};
  c.fov_y = 1.04719755f;
  return c;
}

struct RestoreFar {
  ~RestoreFar() {
    for (const char* name : {"renderer.reflect.far", "renderer.reflect.far_keep"}) {
      if (tunables::Tunable* t = tunables::find(name)) t->reset();
    }
  }
};

std::string fixture_file(const std::string& name) {
  return test::data_path(ENGINE_SOURCE_DIR "/content/test-scenes/glass-reach/" + name,
                         "content/test-scenes/glass-reach/" + name);
}

struct Rig {
  SceneDesc desc;
  SceneData data;
  ResolvedSettings resolved;
  GpuScene scene;
  SceneRenderer renderer;
  std::string error;

  bool build(const gfx::Device& device, const std::string& ddc) {
    if (!read_scene_file(fixture_file("scene.json"), desc, error)) return false;
    desc.ddc = ddc;
    if (!load_scene(desc, data, error)) return false;
    RenderSettings settings;
    settings.raster = RasterMode::RayTrace;
    settings.shadows = ShadowMode::RayTraced;
    resolve_settings(settings, device.features(), &data, resolved);
    if (check_availability(resolved, device.features()) != RenderAvailability::Ok) {
      error = "unavailable";
      return false;
    }
    if (!scene.create(device, data, resolved, &error)) return false;
    SceneRenderer::Desc rd;
    rd.width = k_width;
    rd.height = k_height;
    return renderer.create(device, scene, resolved, rd, &error);
  }
  bool shoot(WorldPos eye, CapturedFrame& shot) {
    FrameDesc frame;
    frame.camera = camera_from(eye);
    frame.sky_time_s = k_morning_s;
    CaptureChannels channels;
    channels.ids = true;
    if (!renderer.render_offscreen(frame, &error)) return false;
    return renderer.capture(frame, channels, shot, &error);
  }
  // The tower moved along the front by `k_move_m`.
  bool move_tower() {
    SceneInstance placement = desc.instances[k_moved];
    placement.origin.z += k_move_m;
    const u32 index = k_moved;
    return renderer.move_instances(std::span<const u32>(&index, 1),
                                   std::span<const SceneInstance>(&placement, 1), &error);
  }
};

// Mirrors FarProbeParams in shaders/far_field_probe.slang.
struct FarProbeParams {
  u64 out = 0;
  u32 kept = 0;
  u32 from_eye = 0;
  u32 count = 0;
  f32 reach_m = 0.0f;
  u32 pad0 = 0;
  u32 pad1 = 0;
  gfx::FrameEye eye;
};
static_assert(sizeof(FarProbeParams) == 80);

constexpr u32 k_probe_rays = 1u << 16;
constexpr f32 k_probe_reach_m = 4000.0f;
// A hit this near its triangle's edge may be the neighbour's under the other structure's rounding.
constexpr f32 k_edge_inside = 1e-4f;
// Metres along the ray: a tenth of the pane's least margin (`reflect_far_self_m`, 0.5) and more.
constexpr f32 k_t_apart_m = 0.02f;

struct ProbeCount {
  u32 hits = 0;      // rays the eye's own structure answers
  u32 interior = 0;  // named differently, neither hit at an edge of its triangle
  u32 at_edges = 0;  // named differently, one of them at an edge
  u32 t_apart = 0;   // the same triangle, further apart along the ray than `k_t_apart_m`
  f32 worst_t = 0.0f;
};

// The probe's device objects, for as long as a test holds it.
struct FarProbe {
  const gfx::Device& device;
  gfx::BindlessSet& bindless;
  gfx::ShaderModuleHandle module;
  gfx::ComputePipeline pipeline;
  gfx::AccelerationStructure tlas;
  gfx::BufferResource scratch;
  gfx::BufferResource records;
  gfx::BufferResource out;
  u32 slot = gfx::BindlessSet::k_invalid_slot;
  std::string error;

  FarProbe(const gfx::Device& d, gfx::BindlessSet& set) : device(d), bindless(set) {}
  FarProbe(const FarProbe&) = delete;
  FarProbe& operator=(const FarProbe&) = delete;
  ~FarProbe() {
    if (slot != gfx::BindlessSet::k_invalid_slot) bindless.release_acceleration_structure(slot, 0);
    gfx::destroy_acceleration_structure(device, tlas);
    gfx::destroy_buffer(device, scratch);
    gfx::destroy_buffer(device, records);
    gfx::destroy_buffer(device, out);
    gfx::destroy_compute_pipeline(device, pipeline);
    gfx::destroy_shader_module(device, module);
  }

  bool create(u32 slots) {
    module = gfx::create_shader_module(device, shaders::k_far_field_probe_spirv,
                                       shaders::k_far_field_probe_spirv_size, &error);
    if (!module.valid()) return false;
    const gfx::DescriptorSetLayoutHandle set_layout = bindless.layout();
    if (!gfx::create_compute_pipeline(
            device, module, "far_field_probe_main",
            std::span<const gfx::DescriptorSetLayoutHandle>(&set_layout, 1),
            bindless.capacity().push_constant_bytes, pipeline, &error)) {
      return false;
    }
    if (!gfx::create_tlas(device, slots, gfx::k_build_fast_trace, tlas, &error) ||
        !gfx::create_scratch(device, tlas.build_scratch_bytes, scratch, &error) ||
        !gfx::create_buffer(device, slots * gfx::k_instance_record_bytes, gfx::k_build_input_usage,
                            true, records, &error) ||
        !gfx::create_buffer(device, u64{k_probe_rays} * 48,
                            gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress, true,
                            out, &error)) {
      return false;
    }
    slot = bindless.add_acceleration_structure(tlas.handle);
    if (slot == gfx::BindlessSet::k_invalid_slot) error = "no bindless slot for the probe";
    return slot != gfx::BindlessSet::k_invalid_slot;
  }

  // The far field's instances as they stand now, in a top level measured from `at` itself (what
  // every frame built until R276), and both structures traced along the same rays.
  bool run(const GpuScene& scene, WorldPos at, ProbeCount& count) {
    const ReflectFar& far = scene.reflect_far();
    const WorldEye eye = to_eye(at);
    const auto* structures = static_cast<const u64*>(far.addresses.mapped);
    Vector<gfx::TlasInstance> built(far.record_count);
    for (u32 i = 0; i < far.record_count; ++i) {
      const gfx::InstanceDesc* const in = scene.instance_record(i);
      if (in == nullptr) {
        error = "the far field has a slot past the instance table";
        return false;
      }
      built[i].transform = gfx::instance_matrix(*in, eye);
      built[i].custom_index = i;
      built[i].mask = far.holds(i) ? 0xffu : 0u;
      built[i].blas = structures[i];
    }
    gfx::write_instances(std::span<const gfx::TlasInstance>(built.data(), built.size()),
                         records.mapped);
    FarProbeParams params;
    params.out = out.address;
    params.kept = far.tlas_slot;
    params.from_eye = slot;
    params.count = k_probe_rays;
    params.reach_m = k_probe_reach_m;
    params.eye = gfx::frame_eye(eye);
    if (!gfx::submit_immediate(
            device,
            [&](gfx::CommandList cb) {
              gfx::build_tlas(cb, tlas, records.address, far.record_count, gfx::k_build_fast_trace,
                              scratch);
              gfx::acceleration_build_barrier(cb, gfx::PipelineStage::ComputeShader,
                                              gfx::MemoryAccess::AccelerationStructureRead);
              bindless.bind(cb, gfx::BindPoint::Compute);
              cb.bind_pipeline(gfx::BindPoint::Compute, pipeline.pipeline);
              cb.push_constants(pipeline.layout, gfx::ShaderStage::Compute, 0, sizeof(params),
                                &params);
              cb.dispatch((k_probe_rays + 63) / 64, 1, 1);
            },
            &error)) {
      return false;
    }
    const auto* words = static_cast<const u32*>(out.mapped);
    for (u32 i = 0; i < k_probe_rays; ++i) {
      u32 ray[12];
      std::memcpy(ray, words + u64{i} * 12, sizeof(ray));
      f32 kept_t = 0.0f;
      f32 eye_t = 0.0f;
      f32 kept_inside = 0.0f;
      f32 eye_inside = 0.0f;
      std::memcpy(&kept_t, &ray[3], 4);
      std::memcpy(&eye_t, &ray[7], 4);
      std::memcpy(&kept_inside, &ray[8], 4);
      std::memcpy(&eye_inside, &ray[9], 4);
      const bool hit = ray[4] != 0xffffffffu;
      if (hit) ++count.hits;
      if (ray[0] != ray[4] || ray[1] != ray[5] || ray[2] != ray[6]) {
        const f32 inside = kept_inside < eye_inside ? kept_inside : eye_inside;
        if (inside < k_edge_inside) {
          ++count.at_edges;
        } else {
          ++count.interior;
        }
      } else if (hit) {
        const f32 apart = std::fabs(kept_t - eye_t);
        if (apart > count.worst_t) count.worst_t = apart;
        if (apart > k_t_apart_m) ++count.t_apart;
      }
    }
    return true;
  }
};

u32 pixels_apart(const Vector<u8>& a, const Vector<u8>& b) {
  if (a.size() != b.size()) return ~0u;
  u32 n = 0;
  for (u32 i = 0; i + 3 < a.size(); i += 4) {
    if (std::memcmp(&a[i], &b[i], 4) != 0) ++n;
  }
  return n;
}

// One arm: the path's pictures, the picture after the tower moved, and the builds each took.
struct Arm {
  Vector<Vector<u8>> stops;
  Vector<u8> moved;
  Vector<u32> builds;  // after each stop
  u32 builds_moved = 0;
};

}  // namespace

// ---- with no device -----------------------------------------------------------------------------

TEST_CASE("reflect far: the top level is built when none stands, when stale, and in another cell") {
  const Vec3i here{3, 0, -2};
  // Kept only where asked: off until a card has shown the two arms draw the same picture.
  CHECK_FALSE(reflect_far_settings().keep);
  ReflectFarTop top;
  CHECK(reflect_far_rebuild(top, here, true));  // nothing built yet
  top.built(here);
  CHECK(top.builds == 1);
  CHECK_FALSE(reflect_far_rebuild(top, here, true));
  CHECK(reflect_far_rebuild(top, here, false));  // the every-frame arm
  CHECK(reflect_far_rebuild(top, Vec3i{4, 0, -2}, true));
  CHECK(reflect_far_rebuild(top, Vec3i{3, 1, -2}, true));
  CHECK(reflect_far_rebuild(top, Vec3i{3, 0, -3}, true));

  SUBCASE("a write counts once its record is staged, and one build answers it") {
    top.written = true;
    CHECK_FALSE(reflect_far_rebuild(top, here, true));  // its record is not on its way yet
    top.latch();
    CHECK(reflect_far_rebuild(top, here, true));
    top.built(here);
    CHECK_FALSE(reflect_far_rebuild(top, here, true));
    top.latch();  // a frame that staged nothing of the far field's
    CHECK_FALSE(reflect_far_rebuild(top, here, true));
  }
  SUBCASE("a write after the frame staged its records waits for the next frame's") {
    top.written = true;
    top.latch();
    top.written = true;  // between this frame's staging and its build
    top.built(here);
    CHECK_FALSE(reflect_far_rebuild(top, here, true));
    top.latch();
    CHECK(reflect_far_rebuild(top, here, true));
  }
  SUBCASE("a frame that stages the write and builds nothing leaves it due") {
    top.written = true;
    top.latch();
    top.latch();
    CHECK(reflect_far_rebuild(top, here, true));
  }
  SUBCASE("a refused frame's build does not stand") {
    top.built(Vec3i{4, 0, -2});
    top.forget();
    CHECK(reflect_far_rebuild(top, Vec3i{4, 0, -2}, true));
    CHECK(reflect_far_rebuild(top, here, true));
    // The writes the refused frame staged may reach the table after the build that follows it: the
    // next frame that stages anything builds again, once.
    top.built(here);
    CHECK_FALSE(reflect_far_rebuild(top, here, true));
    top.latch();
    CHECK(reflect_far_rebuild(top, here, true));
    top.built(here);
    top.latch();
    CHECK_FALSE(reflect_far_rebuild(top, here, true));
  }
}

TEST_CASE("reflect far: only a write of an instance the far field holds makes it stale") {
  ReflectFar far;
  far.note_written(0);  // a scene with no far field
  CHECK_FALSE(far.top.written);
  far.record_count = 70;
  far.held_slots.resize(3, 0u);
  far.held_slots[0] = 1u << 5;
  far.held_slots[2] = 1u << 4;  // slot 68
  CHECK(far.holds(5));
  CHECK(far.holds(68));
  CHECK_FALSE(far.holds(4));
  CHECK_FALSE(far.holds(37));
  CHECK_FALSE(far.holds(70));  // a dynamic scene's tail begins past the records
  for (const u32 other : {4u, 37u, 69u, 70u, 5000u}) {
    far.note_written(other);
    CAPTURE(other);
    CHECK_FALSE(far.top.written);
  }
  far.note_written(68);
  CHECK(far.top.written);
}

TEST_CASE("reflect far: an instance stands where the cell's corner says, in one rounding, wherever "
          "in the cell the eye is") {
  for (const f64 base : k_bases) {
    for (const f64 offset : k_offsets) {
      const gfx::FrameEye eye = gfx::frame_eye(to_eye(WorldPos{base + offset, 1.7, base - offset}));
      const gfx::FrameEye corner = reflect_far_origin(eye);
      CAPTURE(base);
      CAPTURE(offset);
      CHECK(corner == gfx::frame_eye(WorldEye{eye.cell, Vec3{}, Vec3{}}));
      const ReflectFar far{};
      CHECK(reflect_far_references(far, 0, eye).eye == corner);
      for (const f64 away : {-4000.0, -250.0, -64.0, -0.25, 0.0, 12.86, 64.0, 97.3, 4000.0}) {
        const WorldCell at = to_cell(WorldPos{base + offset + away, 6.0 + away, base - away});
        const Vec3 got = relative(at, gfx::world_eye(corner));
        const auto once = [](i32 cell, i32 eye_cell, f32 local) {
          return static_cast<f32>(static_cast<f64>(cell - eye_cell) * k_world_cell_m +
                                  static_cast<f64>(local));
        };
        CAPTURE(away);
        CHECK(got.x == once(at.cell.x, eye.cell.x, at.local.x));
        CHECK(got.y == once(at.cell.y, eye.cell.y, at.local.y));
        CHECK(got.z == once(at.cell.z, eye.cell.z, at.local.z));
      }
    }
  }
}

// What a ray sees of an instance is the difference of the two: the instance from the corner less
// the ray's origin from the corner. Held to the f64 answer within the three float steps that
// `engine::relative` states for the base's own, at the range or two cells, whichever is larger.
TEST_CASE("reflect far: a ray from the cell's corner finds an instance within the eye's error") {
  f64 worst_steps = 0.0;
  u32 cases = 0;
  for (const f64 base : k_bases) {
    for (const f64 offset : k_offsets) {
      const WorldPos eye_at{base + offset, 1.7, base - offset};
      const WorldEye eye = to_eye(eye_at);
      const gfx::FrameEye frame = gfx::frame_eye(eye);
      const gfx::FrameEye corner = reflect_far_origin(frame);
      const WorldPos eye_held = to_world(eye);
      for (const f32 from : {-90.0f, -33.25f, -0.125f, 0.0f, 9.7f, 100.0f}) {
        const Vec3 origin{from, 0.5f * from, -from};
        const Vec3 moved = reflect_far_ray_origin(origin, frame);
        for (const f64 range : {32.0, 129.0, 500.0, 1000.0, 4000.0}) {
          for (const f64 side : {-1.0, 1.0}) {
            const WorldCell at = to_cell(eye_at + DVec3{side * range, 0.1 * range, -side * range});
            const WorldPos stands = to_world(at);
            const Vec3 placed = relative(at, gfx::world_eye(corner));
            const f64 got[3] = {static_cast<f64>(placed.x) - static_cast<f64>(moved.x),
                                static_cast<f64>(placed.y) - static_cast<f64>(moved.y),
                                static_cast<f64>(placed.z) - static_cast<f64>(moved.z)};
            const f64 want[3] = {(stands.x - eye_held.x) - static_cast<f64>(origin.x),
                                 (stands.y - eye_held.y) - static_cast<f64>(origin.y),
                                 (stands.z - eye_held.z) - static_cast<f64>(origin.z)};
            const f64 step = step_at(range < 128.0 ? 128.0 : range);
            // f64's own rounding of the reference, at the size of the world position.
            const f64 reference = 4.0 * std::fabs(base) * std::numeric_limits<f64>::epsilon();
            for (u32 a = 0; a < 3; ++a) {
              const f64 error = std::fabs(got[a] - want[a]);
              CAPTURE(base);
              CAPTURE(offset);
              CAPTURE(from);
              CAPTURE(range);
              CAPTURE(a);
              CHECK(error <= 3.0 * step + reference);
              if (error / step > worst_steps) worst_steps = error / step;
              ++cases;
            }
          }
        }
      }
    }
  }
  MESSAGE("the worst of " << cases << " axes: " << worst_steps << " float steps at the range");
}

// The order of the two sums: a pane's point whose offset cancels the eye's own leaves a small
// number, and what the eye's offset lost to rounding is then most of the error.
TEST_CASE("reflect far: the eye's residual survives where a ray's origin cancels its offset") {
  const gfx::FrameEye eye = gfx::frame_eye(to_eye(WorldPos{33.333333333, 0.0, 0.0}));
  const Vec3 origin{-33.25f, 0.0f, 0.0f};
  const f64 want = 33.333333333 - 33.25;
  CHECK(std::fabs(static_cast<f64>(reflect_far_ray_origin(origin, eye).x) - want) < 1e-8);
  // Added to the offset first, it rounds away: over a micrometre of the answer is gone.
  const f32 lost = origin.x + (eye.local.x + eye.residual.x);
  CHECK(std::fabs(static_cast<f64>(lost) - want) > 1e-6);
}

// A ray given to the far field as the frame measures it, from the eye, meets every instance up to a
// cell from where it stands, and no picture says so with the eye at a cell's corner. So the slot is
// read out of `far_word` in the two functions that move their ray and nowhere else; a new reader
// calls one of them. Reads the source tree: a packaged run without one says so and passes nothing.
TEST_CASE("reflect far: only the two functions that move their ray read the far field's slot") {
  const std::string dir =
      test::data_path(ENGINE_SOURCE_DIR "/domain/gfx/shaders", "domain/gfx/shaders");
  if (!test::path_exists(dir + "/hit_shade.slang")) {
    MESSAGE("no shader sources here (" << dir << "): nothing to read");
    return;
  }
  u32 traces = 0;
  u32 moves = 0;
  u32 elsewhere = 0;
  for (const auto& entry : std::filesystem::directory_iterator(dir)) {
    if (entry.path().extension() != ".slang") continue;
    const std::string name = entry.path().filename().string();
    std::ifstream in(entry.path());
    std::string line;
    while (std::getline(in, line)) {
      if (name == "hit_shade.slang" && line.find("= far_field_origin(") != std::string::npos)
        ++moves;
      // The sun's bit is the word's other half, and any function may ask it.
      if (line.find("far_word &") == std::string::npos ||
          line.find("far_word & 0x80000000u") != std::string::npos)
        continue;
      if (name == "hit_shade.slang") {
        ++traces;
      } else {
        ++elsewhere;
        MESSAGE("the far field's slot read in " << name << ": " << line);
      }
    }
  }
  CHECK(traces == 2u);  // trace_far_hit and far_sun_blocked
  CHECK(moves == 2u);   // each with its ray moved
  CHECK(elsewhere == 0u);
}

// ---- with a device ------------------------------------------------------------------------------

TEST_CASE("reflect far: the kept top level gives a path, a cell's edge and a moved tower what one "
          "built every frame gives") {
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("skipped: no Vulkan device: " << error);
    return;
  }
  if (!device.features().buffer_int64_atomics) {
    MESSAGE("skipped: " << device.adapter().name << " has no 64-bit buffer atomics");
    return;
  }
  const RestoreFar restore;
  const test::TempDir tmp("renderer_reflect_far");
  REQUIRE(tmp.ok());
  Arm arms[2];
  for (u32 keep = 0; keep < 2; ++keep) {
    REQUIRE(tunables::apply_overrides(
        keep == 1 ? "renderer.reflect.far=1,renderer.reflect.far_keep=1"
                  : "renderer.reflect.far=1,renderer.reflect.far_keep=0"));
    Arm& arm = arms[keep];
    Rig rig;
    if (!rig.build(device, tmp.file("ddc"))) {
      const bool unavailable = rig.error == "unavailable";
      REQUIRE_MESSAGE(unavailable, rig.error);
      MESSAGE("skipped: this device has no ray-traced picture");
      return;
    }
    if (!rig.scene.reflect_far().built()) {
      MESSAGE("skipped: this device builds no far field (cluster structures)");
      return;
    }
    // The probe is the kept arm's: the other's structure is built from the same inputs.
    FarProbe probe(device, rig.scene.bindless());
    if (keep == 1) {
      REQUIRE_MESSAGE(probe.create(rig.scene.reflect_far().record_count), probe.error);
    }
    const auto agrees = [&](WorldPos at) {
      if (keep == 0) return;
      ProbeCount count;
      REQUIRE_MESSAGE(probe.run(rig.scene, at, count), probe.error);
      MESSAGE("probe at z " << at.z << ": " << count.hits << " hits of " << k_probe_rays
                            << ", named apart " << count.interior << " inside and "
                            << count.at_edges << " at an edge, " << count.t_apart << " over "
                            << k_t_apart_m << " m, the worst " << count.worst_t << " m");
      CHECK(count.hits > k_probe_rays / 4);
      CHECK(count.interior == 0);
      CHECK(count.at_edges <= k_probe_rays / 1000);
      CHECK(count.t_apart <= k_probe_rays / 1000);
    };
    CapturedFrame shot;
    for (u32 i = 0; i < k_stops; ++i) {
      CAPTURE(i);
      REQUIRE_MESSAGE(rig.shoot(stop_at(i), shot), rig.error);
      arm.stops.push_back(shot.color);
      arm.builds.push_back(rig.scene.reflect_far().top.builds);
      agrees(stop_at(i));
    }
    REQUIRE(rig.scene.reflect_far().holds(k_moved));
    REQUIRE_MESSAGE(rig.move_tower(), rig.error);
    REQUIRE_MESSAGE(rig.shoot(stop_at(k_stops - 1), shot), rig.error);
    arm.moved = shot.color;
    arm.builds_moved = rig.scene.reflect_far().top.builds;
    agrees(stop_at(k_stops - 1));
  }

  const Arm& every = arms[0];
  const Arm& kept = arms[1];
  u32 expected = 1;  // the first frame's
  u32 crossings = 0;
  for (u32 i = 0; i < k_stops; ++i) {
    CAPTURE(i);
    if (i > 0 && !(cell_at(i) == cell_at(i - 1))) {
      ++expected;
      ++crossings;
    }
    CHECK(kept.builds[i] == expected);
    CHECK(every.builds[i] >= 2 * (i + 1));  // two frames a stop, a build each
    CHECK(pixels_apart(kept.stops[i], every.stops[i]) == 0);
  }
  CHECK(crossings == 3);
  CHECK(kept.builds_moved == expected + 1);
  CHECK(pixels_apart(kept.moved, every.moved) == 0);
  // And the move is in the pane: the tower is past the shell, so only the far field shows it there.
  const u32 shown = pixels_apart(kept.moved, kept.stops[k_stops - 1]);
  MESSAGE("the moved tower changed " << shown << " pixels");
  CHECK(shown != ~0u);
  CHECK(shown > 200);
}
