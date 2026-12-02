// W192: a water body drawn from a live state, drawn by every rasterizer and the ray path
// (docs/subsystems/water.md, "A body drawn from the live state"). The pool's water stage stands the
// grid's vertices at the bed plus the depth a state buffer holds, and every position reader takes
// them from the pool (AGENTS.md, "A deformed instance's positions come out of the per-frame pool"):
// the mesh path, the vertex path's indexed and capacity draws, the software rasterizer and the
// traced structures. So the visibility buffers agree as they do for any deformed instance
// (terrain_motion_tests.cpp's bounds): the rasterizers word for word, the software rasterizer but
// for edge rules, the ray path but for what a silhouette costs a rigid mesh too.
//
// Two states over the same flat ground at the grid's datum. **Clear**: every cell wet, the surface
// 0.2 m to 0.4 m over the ground everywhere, so nothing but the water's own triangles decides a
// pixel. **Front**: a dam break's front, a film 2 mm deep over four columns ahead of it, the first
// dry column's vertices 2 mm under the bed (W242) and the rest parked, so the water's last
// triangles lie within millimetres of the ground and then go under it, where which surface a pixel
// shows is a matter of depth precision (reported, held to the same bounds).

#include <core/math/world.h>
#include <domain/gfx/device.h>
#include <domain/gfx/resources.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <cmath>
#include <fstream>
#include <string>
#include <vector>

using namespace engine;
using namespace engine::renderer;

#if ENGINE_WATER_TESTS_DUNES

namespace {

constexpr u32 k_nx = 64;
constexpr u32 k_nz = 48;
constexpr u32 k_width = 320;
constexpr u32 k_height = 200;

// Flat ground at y = 0 (no dunes), and a 16 m by 12 m grid body whose datum is that ground.
constexpr const char* k_scene = R"({
  "format": "engine.scene.v1",
  "name": "live-body-agree",
  "terrain": {"size": 65, "extent": 96, "seed": 1, "dune_height": 0, "dune_wavelength": 40},
  "water": [{"name": "basin", "level_m": 0.4,
             "shape": {"grid": {"corner": [-8, 0, -6], "nx": 64, "nz": 48, "cell_m": 0.25}},
             "wave_amplitude_m": 0, "wet_m": 0, "foam_m": 0}]
})";

enum class State { Clear, Front };

// The depths, cell (i, j) at j * nx + i. Clear: 0.3 m with a swell of 0.1 m. Front: 0.35 m
// falling to 0.23 m across the western 30 columns, dry beyond.
std::vector<f32> depths(State state) {
  std::vector<f32> h(u64{k_nx} * k_nz, 0.0f);
  for (u32 j = 0; j < k_nz; ++j) {
    for (u32 i = 0; i < k_nx; ++i) {
      const f32 x = static_cast<f32>(i);
      const f32 z = static_cast<f32>(j);
      h[u64{j} * k_nx + i] = state == State::Clear
                                 ? 0.3f + 0.1f * std::sin(0.4f * x) * std::cos(0.3f * z)
                                 : (i < 30 ? 0.35f - 0.004f * x : (i < 34 ? 0.002f : 0.0f));
    }
  }
  return h;
}

struct Shot {
  CapturedFrame frame;
  u32 water_instance = ~0u;
  bool indexed = false;
  bool ran = false;
  std::string why;
};

// One rig on `device` drawing `state` under `raster`; false with `why` where the device cannot.
bool shoot(const gfx::Device& device, const test::TempDir& tmp, RasterMode raster, State state,
           Shot& out) {
  const std::string path = tmp.file("scene.json");
  {
    std::ofstream file(path, std::ios::binary);
    file << k_scene;
  }
  SceneDesc desc;
  std::string error;
  REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
  desc.ddc = tmp.file("ddc");
  SceneData data;
  REQUIRE_MESSAGE(load_scene(desc, data, error), error);
  RenderSettings settings;
  settings.raster = raster;
  settings.shadows = ShadowMode::Off;  // a shadow is not what the paths have to agree about
  ResolvedSettings resolved;
  resolve_settings(settings, device.features(), &data, resolved);
  const RenderAvailability availability = check_availability(resolved, device.features());
  if (availability != RenderAvailability::Ok) {
    out.why = unavailable_reason(availability, device);
    return false;
  }
  for (u32 i = 0; i < data.instances.size(); ++i) {
    const u32 mesh = data.instances[i].mesh;
    if (mesh < data.mesh_info.size() && data.mesh_info[mesh].water.has_value())
      out.water_instance = i;
  }
  const std::vector<f32> h = depths(state);
  const std::vector<f32> bed(h.size(), 0.0f);
  constexpr gfx::BufferUsage k_usage =
      gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress;
  gfx::BufferResource state_buffer;
  gfx::BufferResource bed_buffer;
  REQUIRE_MESSAGE(gfx::upload_buffer(device, h.data(), h.size() * sizeof(f32), k_usage,
                                     state_buffer, &error),
                  error);
  REQUIRE_MESSAGE(gfx::upload_buffer(device, bed.data(), bed.size() * sizeof(f32), k_usage,
                                     bed_buffer, &error),
                  error);
  bool ok = false;
  {
    GpuScene scene;
    REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
    REQUIRE(scene.water_live_count() == 1);
    REQUIRE(scene.set_water_live_source(0, state_buffer.address, bed_buffer.address));
    SceneRenderer renderer;
    SceneRenderer::Desc rd;
    rd.width = k_width;
    rd.height = k_height;
    REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), error);
    FrameDesc frame;
    // From the south-east, above the dry floor, looking across the body to its western end.
    frame.camera.position = WorldPos{9.0, 5.0, 10.0};
    frame.camera.target = WorldPos{-2.0, 0.2, 0.0};
    frame.lod_px = 0.0f;  // the finest clusters: the grid's own triangles
    CaptureChannels channels;
    channels.ids = true;
    channels.depth = true;
    ok = renderer.render_offscreen(frame, &error);
    frame.frame_index = 1;
    ok = ok && renderer.capture(frame, channels, out.frame, &error);
    out.indexed = resolved.vertex_indexed;
    out.why = error;
  }
  gfx::destroy_buffer(device, bed_buffer);
  gfx::destroy_buffer(device, state_buffer);
  REQUIRE_MESSAGE(ok, out.why);
  out.ran = true;
  return true;
}

struct Difference {
  u64 coverage = 0;  // pixels one covers and the other does not
  u64 ids = 0;       // pixels both cover whose (instance, cluster, triangle) differ
  u64 depths = 0;    // pixels both cover whose depth differs at all
  f64 depth_delta = 0.0;
  u64 both = 0;
};

// Over every pixel, or with `only` an instance, over the pixels either frame gives it (`x`'s
// alone with `reference`).
Difference differ(const CapturedFrame& x, const CapturedFrame& y, u32 only = ~0u,
                  bool reference = false) {
  Difference d;
  for (u32 p = 0; p < k_width * k_height; ++p) {
    if (only != ~0u && x.ids[p * k_id_words] != only &&
        (reference || y.ids[p * k_id_words] != only))
      continue;
    const bool cx = x.depth[p] > 0.0f;
    const bool cy = y.depth[p] > 0.0f;
    d.coverage += cx != cy ? 1u : 0u;
    if (!cx || !cy) continue;
    ++d.both;
    bool same = true;
    for (u32 w = 0; w < k_id_words; ++w)
      same = same && x.ids[p * k_id_words + w] == y.ids[p * k_id_words + w];
    d.ids += same ? 0u : 1u;
    d.depths += x.depth[p] != y.depth[p] ? 1u : 0u;
    d.depth_delta += std::abs(static_cast<f64>(x.depth[p]) - static_cast<f64>(y.depth[p]));
  }
  if (d.both > 0) d.depth_delta /= static_cast<f64>(d.both);
  return d;
}

u32 water_pixels(const Shot& shot) {
  u32 n = 0;
  for (u32 p = 0; p < k_width * k_height; ++p)
    n += shot.frame.ids[p * k_id_words] == shot.water_instance ? 1u : 0u;
  return n;
}

void agree(State state, const std::string& name, u32 min_share) {
  const test::TempDir tmp("water_live_body_agree");
  std::string error;
  // The vertex path is the reference (the one every device that renders has); the others are
  // compared where the device has them. One live device at a time.
  Shot vertex, mesh, software, ray, capacity;
  {
    gfx::Device device;
    if (!device.create(gfx::DeviceOptions{}, &error)) {
      MESSAGE("renderer unavailable here: " << error);
      return;
    }
    if (!device.features().buffer_int64_atomics) {
      MESSAGE("no 64-bit buffer atomics here");
      device.destroy();
      return;
    }
    const bool drew = shoot(device, tmp, RasterMode::Vertex, state, vertex);
    if (drew) {
      if (!shoot(device, tmp, RasterMode::Hardware, state, mesh) || !device.features().mesh_shader)
        mesh.ran = false;
      shoot(device, tmp, RasterMode::Software, state, software);
      shoot(device, tmp, RasterMode::RayTrace, state, ray);
    }
    device.destroy();
    REQUIRE_MESSAGE(drew, vertex.why);
  }
  {
    // The vertex path's capacity draw: a device without geometryShader (renderer_tests.cpp, "without
    // geometryShader the vertex path capacity-draws the same picture").
    gfx::DeviceOptions options;
    options.overrides.absent.push_back("VK_EXT_mesh_shader");
    options.overrides.absent.push_back("geometryShader");
    gfx::Device device;
    if (device.create(options, &error)) {
      shoot(device, tmp, RasterMode::Vertex, state, capacity);
      device.destroy();
    }
  }
  REQUIRE(vertex.water_instance != ~0u);
  // The body is drawn where its state stands it, not at the rest pose (parked under the ground).
  const u32 water = water_pixels(vertex);
  MESSAGE(name << ": the body covers " << water << " of " << vertex.frame.covered
               << " covered pixels; vertex path indexed: "
               << std::string(vertex.indexed ? "yes" : "no"));
  CHECK(water > k_width * k_height / min_share);
  if (mesh.ran) {
    const Difference d = differ(vertex.frame, mesh.frame);
    MESSAGE(name << ": mesh path against vertex: " << d.coverage << " coverage, " << d.ids
                 << " ids, " << d.depths << " depths of " << d.both);
    CHECK(d.coverage == 0u);
    CHECK(d.ids == 0u);
    CHECK(d.depths == 0u);
  } else {
    MESSAGE(name << ": mesh path unavailable here: " << mesh.why);
  }
  if (capacity.ran) {
    CHECK_FALSE(capacity.indexed);
    const Difference d = differ(vertex.frame, capacity.frame);
    MESSAGE(name << ": capacity draw against indexed: " << d.coverage << " coverage, " << d.ids
                 << " ids, " << d.depths << " depths of " << d.both);
    CHECK(d.coverage == 0u);
    CHECK(d.ids == 0u);
    CHECK(d.depths == 0u);
  } else {
    MESSAGE(name << ": capacity draw unavailable here: " << capacity.why);
  }
  if (software.ran) {
    // As on a rigid mesh (domain/gfx's visibility test): coverage but for edge rules, the same
    // triangle but for shared edges, depth to a fraction of its precision. Over the water's
    // pixels as the vertex path draws them: `--raster sw` is a debugging mode that skips a
    // triangle whose pixel box is over 64 x 64 (`k_max_bbox_pixels`; renderer.md), which the
    // ground's 1.5 m cells near the camera are and the grid's quarter-metre cells are not, so the
    // whole frame's coverage is the ground's holes, and through them the front's parked dry
    // vertices, 5 cm under the missing ground, are drawn where the vertex path draws ground.
    const Difference whole = differ(vertex.frame, software.frame);
    const Difference d = differ(vertex.frame, software.frame, vertex.water_instance, true);
    MESSAGE(name << ": software against vertex: " << whole.coverage << " coverage and "
                 << whole.ids << " ids of " << whole.both << " over the frame; over the water's "
                 << d.coverage << " coverage, " << d.ids << " ids of " << d.both
                 << ", mean depth difference " << d.depth_delta);
    CHECK(d.coverage * 100u < water);
    CHECK(d.ids * 100u <= d.both * 10u);
    CHECK(d.depth_delta < 1.0e-3);
    CHECK(water_pixels(software) * 10u >= water * 9u);
  } else {
    MESSAGE(name << ": software rasterizer unavailable here: " << software.why);
  }
  if (ray.ran) {
    // The traced structures are built from the pool: the same coverage, and the same surfaces up
    // to what a silhouette costs a rigid mesh too.
    const Difference d = differ(vertex.frame, ray.frame);
    const Difference w = differ(vertex.frame, ray.frame, vertex.water_instance);
    MESSAGE(name << ": ray path against vertex: " << d.coverage << " coverage, " << d.ids
                 << " ids of " << d.both << "; over the water's " << w.coverage << " coverage, "
                 << w.ids << " ids of " << w.both << ", mean depth difference " << w.depth_delta);
    CHECK(d.coverage <= vertex.frame.covered / 1000u + 2u);
    CHECK(d.ids <= d.both / 200u + 4u);
    CHECK(water_pixels(ray) * 10u >= water * 9u);
  } else {
    MESSAGE(name << ": ray path unavailable here: " << ray.why);
  }
}

}  // namespace

TEST_CASE("water live body: the rasterizers and the ray path agree on a wet grid") {
  agree(State::Clear, "clear", 10);
}

TEST_CASE("water live body: the rasterizers and the ray path agree across a front") {
  agree(State::Front, "front", 20);
}

#endif  // ENGINE_WATER_TESTS_DUNES
