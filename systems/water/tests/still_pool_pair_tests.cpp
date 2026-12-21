// W373: still shallow water drawn by a baked body and by a live area at rest, over one hollow, one
// bed, one sky and one camera, compared term by term. The page:
// docs/experiments/live-water-surface-grounding.md,
// "Still water baked and live: the fixture that parts the causes".
// The fixture asserts its own premise and only what must already be true; every difference between
// the two arms is printed, not bounded: the row's bound is written from the first run.
//
// The hollow is a basin of the renderer's ground (a bowl 1 m deep, 6 m in radius, in level ground),
// filled to 0.25 m and to 0.7 m at its deepest. The baked arm is a body that fills the bowl at that
// level; the live arm is a grid body over the bowl whose state is written, not stepped: each cell's
// bed is the ground the grid body's own depth map holds at its centre and its depth the level less
// that bed where positive, its momenta zero. So the live water is at rest by construction, at the
// same level as the baked water, with no settle and no solver in the case.
//
// The terms are parted by the scene, the same way in both arms, with no line of the resolve added:
// the model is linear in the water's transmission (the bed's light) and in its scattering with the
// extinction held (the in-scatter), so three draws an arm give the surface's reflection alone
// (transmission 0, the scattering folded into the absorption), that plus the in-scatter
// (transmission 0) and the whole. The waterline is read from the ids and from two baked draws more:
// its shore band (`wet_m`) and its shore fade (`shore_m`).

#include <core/math/world.h>
#include <domain/gfx/device.h>
#include <domain/gfx/display.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/resolve_classes.h>
#include <domain/gfx/visibility_resolve.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_pipeline_list.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/water_reflect.h>

#include <doctest/doctest.h>
#include <test_device.h>
#include <test_temp_dir.h>
#include <water_reference.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

using namespace engine;
using namespace engine::renderer;

#if ENGINE_WATER_TESTS_DUNES

namespace {

// The hollow: `basins` in the terrain block, as the shore's cases make theirs
// (domain/scene_gen/src/terrain_features.cpp: the ground is -depth (1 - r^2)^2 inside the radius,
// with the dunes at no height the plain is at 0).
constexpr f64 k_basin_radius = 6.0;
constexpr f64 k_basin_depth = 1.0;
// The live arm's grid: 48 cells of 0.25 m a side over the bowl, its datum under the bowl's floor.
constexpr u32 k_cells = 48;
constexpr f64 k_cell_m = 0.25;
constexpr f64 k_corner = -6.0;
constexpr f64 k_datum = -1.5;
// The premise's bound on depth, metres: the drawn ground is the bowl sampled on a 0.5 m lattice
// (129 points over 64 m) and drawn as triangles, which lie off the bowl by at most its curvature
// times a lattice step squared over eight, 4 D / R^2 * 0.5^2 / 8 = 3.5 mm at the floor, where the
// curvature is largest; the state's bilinear depth between centres 0.25 m apart adds a sixteenth of
// that again, and the 16-bit maps 0.02 mm at this range. 5 mm holds the three.
constexpr f64 k_depth_bound_m = 0.005;
// Off-water pixels compared for equality: ground standing this far over the level, where no arm
// has water or film (the live arm's ground reading takes the water's surface over the pixel's own
// height, none above the level).
constexpr f64 k_off_band_m = 0.05;
// Pixels water in one arm only are a fault only well inside the waterline: half a metre in.
constexpr f64 k_inside_m = 0.5;
// The picture: 480 x 320 from the bowl's south-west, 2.5 m over the plain, looking at its centre.
constexpr u32 k_width = 480;
constexpr u32 k_height = 320;
constexpr f64 k_eye[3] = {-5.0, 2.5, 5.0};

// The water both arms carry: the forest hollow's (its turbidity of 0.3 folded into the
// coefficients, so a variant can move the scattering into the absorption with the extinction held).
constexpr f64 k_absorption[3] = {0.609, 0.138, 0.102};
constexpr f64 k_scattering[3] = {0.31, 0.316, 0.289};

f64 bowl(f64 x, f64 z) {
  const f64 r = std::sqrt(x * x + z * z) / k_basin_radius;
  if (r >= 1.0) return 0.0;
  const f64 b = 1.0 - r * r;
  return -k_basin_depth * b * b;
}
// The bowl's slope's length at (x, z): |d bowl / d r|.
f64 bowl_slope(f64 x, f64 z) {
  const f64 r_m = std::sqrt(x * x + z * z);
  const f64 r = r_m / k_basin_radius;
  if (r >= 1.0) return 0.0;
  return 4.0 * k_basin_depth * r * (1.0 - r * r) / k_basin_radius;
}
// Where a level meets the bowl, metres from its axis.
f64 waterline_radius(f64 level) {
  return k_basin_radius * std::sqrt(1.0 - std::sqrt(-level / k_basin_depth));
}

enum class Arm { Baked, Live };
// The three draws that part the terms, and the baked arm's two waterline draws.
enum class Variant { Whole, NoBed, SurfaceOnly, ShoreBand, NoShoreFade };

std::string scene_text(Arm arm, Variant variant, f64 level) {
  f64 absorption[3] = {k_absorption[0], k_absorption[1], k_absorption[2]};
  f64 scattering[3] = {k_scattering[0], k_scattering[1], k_scattering[2]};
  if (variant == Variant::SurfaceOnly) {
    for (u32 c = 0; c < 3; ++c) {
      absorption[c] += scattering[c];
      scattering[c] = 0.0;
    }
  }
  const f64 transmission = variant == Variant::NoBed || variant == Variant::SurfaceOnly ? 0.0 : 1.0;
  const f64 wet_m = variant == Variant::ShoreBand ? 0.3 : 0.0;
  const f64 shore_m = variant == Variant::NoShoreFade ? 0.01 : 2.0;
  char shape[256];
  if (arm == Arm::Baked) {
    std::snprintf(shape, sizeof(shape), R"("fill": {"seed": [0, 0, 0], "max_extent_m": 8})");
  } else {
    std::snprintf(shape, sizeof(shape),
                  R"("grid": {"corner": [%.9g, %.9g, %.9g], "nx": %u, "nz": %u, "cell_m": %.9g})",
                  k_corner, k_datum, k_corner, k_cells, k_cells, k_cell_m);
  }
  char text[2048];
  std::snprintf(text, sizeof(text), R"({
  "format": "engine.scene.v1",
  "name": "still-pool-pair",
  "terrain": {"size": 129, "extent": 32, "seed": 2, "dune_height": 0,
              "basins": [{"center": [0, 0], "radius": %.9g, "depth": %.9g}]},
  "water": [{"name": "hollow", "level_m": %.9g, "shape": {%s},
             "wind_follow": false, "wave_amplitude_m": 0, "foam_m": 0,
             "wet_m": %.9g, "shore_m": %.9g,
             "absorption": [%.9g, %.9g, %.9g], "scattering": [%.9g, %.9g, %.9g],
             "transmission": %.9g, "turbidity": 0}]
})",
                k_basin_radius, k_basin_depth, level, shape, wet_m, shore_m, absorption[0],
                absorption[1], absorption[2], scattering[0], scattering[1], scattering[2],
                transmission);
  return text;
}

bool load(const test::TempDir& tmp, Arm arm, Variant variant, f64 level, SceneData& data) {
  const std::string stem = std::string(arm == Arm::Baked ? "baked-" : "live-") +
                           std::to_string(static_cast<u32>(variant));
  const std::string path = tmp.file(stem + ".json");
  {
    std::ofstream file(path, std::ios::binary);
    file << scene_text(arm, variant, level);
  }
  SceneDesc desc;
  std::string error;
  REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
  desc.ddc = tmp.file("ddc");
  REQUIRE_MESSAGE(load_scene(desc, data, error), error);
  return true;
}

u32 water_instance_of(const SceneData& data) {
  u32 found = ~0u;
  for (u32 i = 0; i < data.instances.size(); ++i) {
    const u32 mesh = data.instances[i].mesh;
    if (mesh < data.mesh_info.size() && data.mesh_info[mesh].water.has_value()) found = i;
  }
  return found;
}

// The body's place in the world along x and z (its instance's cell and translation column, as
// gpu_scene.cpp reads them for the optics' UV frame).
void body_centre(const SceneData& data, u32 instance, f64& x, f64& z) {
  const gfx::InstanceDesc& desc = data.instances[instance];
  x = static_cast<f64>(desc.cell.x) * k_world_cell_m + static_cast<f64>(desc.rows[0].w);
  z = static_cast<f64>(desc.cell.z) * k_world_cell_m + static_cast<f64>(desc.rows[2].w);
}

// The body's depth map, signed, at world (x, z), bilinear as water_ref::depth_sample reads it.
f64 map_depth(const SceneData& data, u32 instance, f64 x, f64 z) {
  const SceneWaterDepth& d = data.mesh_info[data.instances[instance].mesh].water->depth;
  REQUIRE(d.size >= 2u);
  f64 cx = 0.0;
  f64 cz = 0.0;
  body_centre(data, instance, cx, cz);
  const f64 n = static_cast<f64>(d.size);
  const f64 tx = std::clamp((x - cx - static_cast<f64>(d.origin.x)) / static_cast<f64>(d.texel_m),
                            0.0, n - 1.0);
  const f64 tz = std::clamp((z - cz - static_cast<f64>(d.origin.y)) / static_cast<f64>(d.texel_m),
                            0.0, n - 1.0);
  const u32 i0 = std::min(static_cast<u32>(tx), d.size - 2u);
  const u32 j0 = std::min(static_cast<u32>(tz), d.size - 2u);
  const f64 ax = tx - static_cast<f64>(i0);
  const f64 az = tz - static_cast<f64>(j0);
  const f64 range = static_cast<f64>(d.depth_max) + static_cast<f64>(d.bank_max);
  const auto at = [&](u32 i, u32 j) {
    return static_cast<f64>(d.texels[u64{j} * d.size + i]) / 65535.0 * range -
           static_cast<f64>(d.bank_max);
  };
  const f64 top = at(i0, j0) * (1.0 - ax) + at(i0 + 1u, j0) * ax;
  const f64 bottom = at(i0, j0 + 1u) * (1.0 - ax) + at(i0 + 1u, j0 + 1u) * ax;
  return top * (1.0 - az) + bottom * az;
}

// The live arm's state, at rest by construction: the bed the grid body's own map's ground at each
// cell's centre, over the datum; the depth the level less it where positive; the momenta and the
// source's remainder zero (the four planes the copy holds, water_live.md "When the state is whole
// in a frame, for a reader").
struct State {
  std::vector<f32> planes;  // 4 * cells: depth, hu, hv, the remainder
  std::vector<f32> bed;
};
State still_state(const SceneData& live, f64 level) {
  const u32 instance = water_instance_of(live);
  REQUIRE(instance != ~0u);
  const u64 cells = u64{k_cells} * k_cells;
  State s;
  s.planes.assign(4u * cells, 0.0f);
  s.bed.assign(cells, 0.0f);
  for (u32 j = 0; j < k_cells; ++j) {
    for (u32 i = 0; i < k_cells; ++i) {
      const f64 x = k_corner + (static_cast<f64>(i) + 0.5) * k_cell_m;
      const f64 z = k_corner + (static_cast<f64>(j) + 0.5) * k_cell_m;
      const f64 depth = map_depth(live, instance, x, z);
      const f64 ground = level - depth;
      s.bed[u64{j} * k_cells + i] = static_cast<f32>(ground - k_datum);
      s.planes[u64{j} * k_cells + i] = static_cast<f32>(std::max(depth, 0.0));
    }
  }
  return s;
}

// The state's depth at world (x, z), bilinear over the cells' centres.
f64 state_depth(const State& s, f64 x, f64 z) {
  const f64 tx = std::clamp((x - k_corner) / k_cell_m - 0.5, 0.0, k_cells - 1.0);
  const f64 tz = std::clamp((z - k_corner) / k_cell_m - 0.5, 0.0, k_cells - 1.0);
  const u32 i0 = std::min(static_cast<u32>(tx), k_cells - 2u);
  const u32 j0 = std::min(static_cast<u32>(tz), k_cells - 2u);
  const f64 ax = tx - static_cast<f64>(i0);
  const f64 az = tz - static_cast<f64>(j0);
  const auto at = [&](u32 i, u32 j) { return static_cast<f64>(s.planes[u64{j} * k_cells + i]); };
  const f64 top = at(i0, j0) * (1.0 - ax) + at(i0 + 1u, j0) * ax;
  const f64 bottom = at(i0, j0 + 1u) * (1.0 - ax) + at(i0 + 1u, j0 + 1u) * ax;
  return top * (1.0 - az) + bottom * az;
}

// **The premise, asserted before any picture**: both arms' depth at three stations within the
// bound of each other and of the design, and the bed the same material by its place in the table.
void hold_premise(const SceneData& baked, const SceneData& live, const State& state, f64 level,
                  const char* label) {
  const u32 b = water_instance_of(baked);
  const u32 l = water_instance_of(live);
  REQUIRE(b != ~0u);
  REQUIRE(l != ~0u);
  const f64 r_w = waterline_radius(level);
  const f64 stations[3][2] = {{0.0, 0.0}, {0.35 * r_w, 0.0}, {0.0, -0.7 * r_w}};
  for (u32 k = 0; k < 3; ++k) {
    const f64 x = stations[k][0];
    const f64 z = stations[k][1];
    const f64 design = level - bowl(x, z);
    const f64 drawn_baked = map_depth(baked, b, x, z);
    const f64 drawn_live = state_depth(state, x, z);
    MESSAGE(std::string(label) << " station " << k << " (" << x << ", " << z << "): design "
                               << design << " m, baked " << drawn_baked << " m, live "
                               << drawn_live << " m");
    CHECK_MESSAGE(std::fabs(drawn_baked - design) <= k_depth_bound_m,
                  "the fixture's premise: the baked arm's depth is not the design's");
    CHECK_MESSAGE(std::fabs(drawn_live - design) <= k_depth_bound_m,
                  "the fixture's premise: the live arm's depth is not the design's");
    CHECK_MESSAGE(std::fabs(drawn_live - drawn_baked) <= k_depth_bound_m,
                  "the fixture's premise: the two arms' depths differ");
  }
  // The bed under the water is the terrain's material in both: the optics' ground is the terrain
  // mesh's first table entry (gpu_scene.cpp: `optics.sampler = mesh_material_base[terrain_mesh]`).
  // What is held here is the same terrain mesh, by its place: one terrain block (one string), the
  // same index, and the meshes before it water or not alike. The entry's number is the table's size
  // when the terrain is laid, and a water mesh lays a number of entries the GPU scene decides as it
  // packs (its source's materials, the optics entry after a volume or a depth map, the waves, the
  // plunges, the default), with no accessor; so the earlier meshes' source material counts are
  // printed beside it, not held.
  MESSAGE(std::string(label) << ": the terrain mesh, the bed's material, baked "
                             << baked.terrain_mesh << " of " << baked.mesh_info.size()
                             << ", live " << live.terrain_mesh << " of "
                             << live.mesh_info.size());
  const bool baked_has_ground = baked.terrain_mesh < baked.mesh_info.size();
  const bool live_has_ground = live.terrain_mesh < live.mesh_info.size();
  REQUIRE(baked_has_ground);
  REQUIRE(live_has_ground);
  CHECK_MESSAGE(baked.terrain_mesh == live.terrain_mesh,
                "the fixture's premise: the bed's material is not the same table entry");
  CHECK(baked.mesh_info.size() == live.mesh_info.size());
  const u32 before = std::min(baked.terrain_mesh, live.terrain_mesh);
  for (u32 m = 0; m < before; ++m) {
    const bool baked_water = baked.mesh_info[m].water.has_value();
    const bool live_water = live.mesh_info[m].water.has_value();
    const u64 baked_materials = baked.sources[m].data.materials.size();
    const u64 live_materials = live.sources[m].data.materials.size();
    MESSAGE(std::string(label) << ": mesh " << m << " before the terrain, water " << baked_water
                               << " and " << live_water << ", source materials " << baked_materials
                               << " and " << live_materials);
    CHECK_MESSAGE(baked_water == live_water,
                  "the fixture's premise: the meshes before the terrain differ");
  }
}

struct Shot {
  CapturedFrame codes;  // SDR, dither off: color, ids and depth
  CapturedFrame light;  // the exposed radiance (DisplayEncoding::Linear)
  u32 water = ~0u;      // the body's instance
  f32 fov_y = 0.0f;
  f32 znear = 0.0f;
  bool drawn = false;
};

FrameDesc frame_desc(f64 level) {
  FrameDesc frame;
  frame.camera.position = WorldPos{k_eye[0], k_eye[1], k_eye[2]};
  frame.camera.target = WorldPos{0.0, level, 0.0};
  frame.lod_px = 0.0f;  // the finest clusters, as the live body's cases draw
  frame.sky_time_s = 0.0;
  frame.world_time_s = 0.0;
  return frame;
}

// Draws one scene twice from one GpuScene: SDR codes with ids and depth, and the exposed radiance.
// Shadows off: the reflection is the sky along the reflected view and the bed takes no shadow, in
// both arms alike (water.md, "Shading"; the traced tier's terms are not this fixture's).
void shoot(gfx::Device& device, const SceneData& data, const State* state, f64 level, Shot& out) {
  std::string error;
  RenderSettings settings;
  settings.raster = device.features().mesh_shader ? RasterMode::Hardware : RasterMode::Vertex;
  settings.shadows = ShadowMode::Off;
  settings.dither = false;  // a code's step is the curve's, not the dither's
  ResolvedSettings resolved;
  resolve_settings(settings, device.features(), &data, resolved);
  const RenderAvailability availability = check_availability(resolved, device.features());
  if (availability != RenderAvailability::Ok) {
    MESSAGE("not drawn here: " << unavailable_reason(availability, device));
    return;
  }
  out.water = water_instance_of(data);
  REQUIRE(out.water != ~0u);
  constexpr gfx::BufferUsage k_usage =
      gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress;
  gfx::BufferResource planes;
  gfx::BufferResource bed;
  if (state != nullptr) {
    REQUIRE_MESSAGE(gfx::upload_buffer(device, state->planes.data(),
                                       state->planes.size() * sizeof(f32), k_usage, planes,
                                       &error),
                    error);
    REQUIRE_MESSAGE(gfx::upload_buffer(device, state->bed.data(), state->bed.size() * sizeof(f32),
                                       k_usage, bed, &error),
                    error);
  }
  bool ok = true;
  {
    GpuScene scene;
    REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
    if (state != nullptr) {
      REQUIRE(scene.water_live_count() == 1u);
      REQUIRE(scene.set_water_live_source(0, planes.address, bed.address));
    }
    const FrameDesc frame = frame_desc(level);
    for (u32 pass = 0; pass < 2 && ok; ++pass) {
      SceneRenderer renderer;
      SceneRenderer::Desc rd;
      rd.width = k_width;
      rd.height = k_height;
      if (pass == 1) {
        rd.color_format = gfx::Format::R16G16B16A16Sfloat;
        rd.display = gfx::DisplayEncoding::Linear;
      }
      REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), error);
      CaptureChannels channels;
      channels.color = pass == 0;
      channels.ids = pass == 0;
      channels.depth = pass == 0;
      channels.light = pass == 1;
      FrameDesc first = frame;
      first.frame_index = 0;
      ok = renderer.render_offscreen(first, &error);
      FrameDesc second = frame;
      second.frame_index = 1;
      ok = ok && renderer.capture(second, channels, pass == 0 ? out.codes : out.light, &error);
      out.fov_y = frame.camera.fov_y;
      out.znear = frame.camera.znear;
    }
  }
  if (state != nullptr) {
    gfx::destroy_buffer(device, bed);
    gfx::destroy_buffer(device, planes);
  }
  REQUIRE_MESSAGE(ok, error);
  REQUIRE(out.light.light.size() == u64{k_width} * k_height * 3u);
  out.drawn = true;
}

// The point a pixel's depth names (dry_bank_scene_tests.cpp's reconstruction).
bool point_of(const Shot& shot, u32 p, f64 level, f64 out[3]) {
  const CapturedFrame& f = shot.codes;
  const f32 depth = f.depth[p];
  if (!(depth > 0.0f)) return false;
  const f64 target[3] = {0.0, level, 0.0};
  f64 fwd[3] = {target[0] - k_eye[0], target[1] - k_eye[1], target[2] - k_eye[2]};
  const f64 fl = std::sqrt(fwd[0] * fwd[0] + fwd[1] * fwd[1] + fwd[2] * fwd[2]);
  for (f64& v : fwd)
    v /= fl;
  f64 right[3] = {-fwd[2], 0.0, fwd[0]};
  const f64 rl = std::sqrt(right[0] * right[0] + right[2] * right[2]);
  right[0] /= rl;
  right[2] /= rl;
  const f64 up[3] = {right[1] * fwd[2] - right[2] * fwd[1], right[2] * fwd[0] - right[0] * fwd[2],
                     right[0] * fwd[1] - right[1] * fwd[0]};
  const f64 t = std::tan(0.5 * static_cast<f64>(shot.fov_y));
  const f64 x = static_cast<f64>(p % f.width) + 0.5;
  const f64 y = static_cast<f64>(p / f.width) + 0.5;
  const f64 sx = (x / f.width * 2.0 - 1.0) * t * static_cast<f64>(f.width) / f.height;
  const f64 sy = (1.0 - y / f.height * 2.0) * t;
  const f64 along = static_cast<f64>(shot.znear) / static_cast<f64>(depth);
  for (u32 i = 0; i < 3; ++i)
    out[i] = k_eye[i] + along * (fwd[i] + right[i] * sx + up[i] * sy);
  return true;
}

bool is_water(const Shot& shot, u32 p) { return shot.codes.ids[u64{p} * k_id_words] == shot.water; }

// A pixel and its four neighbours all water in both arms.
bool interior(const Shot& a, const Shot& b, u32 p) {
  const u32 x = p % k_width;
  const u32 y = p / k_width;
  if (x == 0 || y == 0 || x + 1 >= k_width || y + 1 >= k_height) return false;
  const u32 around[5] = {p, p - 1u, p + 1u, p - k_width, p + k_width};
  for (const u32 q : around)
    if (!is_water(a, q) || !is_water(b, q)) return false;
  return true;
}

u32 code_step(const CapturedFrame& a, const CapturedFrame& b, u32 p) {
  u32 worst = 0;
  for (u32 c = 0; c < 3; ++c) {
    const u32 x = a.color[u64{p} * 4u + c];
    const u32 y = b.color[u64{p} * 4u + c];
    worst = std::max(worst, x > y ? x - y : y - x);
  }
  return worst;
}

// The row's three numbers over interior pixels, in display codes: the mean of the largest channel's
// step, the largest, and the share past 8 codes.
void print_codes(const char* what, const Shot& baked, const Shot& live, const char* label) {
  u32 count = 0;
  u32 past = 0;
  u32 worst = 0;
  f64 sum = 0.0;
  for (u32 p = 0; p < k_width * k_height; ++p) {
    if (!interior(baked, live, p)) continue;
    const u32 step = code_step(baked.codes, live.codes, p);
    ++count;
    sum += static_cast<f64>(step);
    worst = std::max(worst, step);
    past += step > 8u ? 1u : 0u;
  }
  const f64 mean = count > 0 ? sum / static_cast<f64>(count) : 0.0;
  const f64 share = count > 0 ? static_cast<f64>(past) / static_cast<f64>(count) : 0.0;
  MESSAGE(std::string(label) << " " << std::string(what) << ": " << count
                             << " interior pixels, mean " << mean << " codes, largest " << worst
                             << ", share past 8 codes " << share);
}

// One term's light at a pixel, green channel (the eye's), from the draws that part it.
f64 green(const Shot& shot, u32 p) { return static_cast<f64>(shot.light.light[u64{p} * 3u + 1u]); }

struct Arms {
  Shot whole, no_bed, surface;
};

// W369's switch, `renderer.water.refract_objects`, held false for every arm of a case and put back
// after it, so the pair compares the same programs whichever way the default stands. At
// `ShadowMode::Off` it reaches no pipeline (resolve_classes.cpp and scene_pipeline_list.cpp set
// its constant only with traced shadows, and the refraction ray is compiled only into the traced
// water modules, visibility_resolve.slang's RESOLVE_RAY_SHADOWS); held here so a traced variant
// added later states its own value instead of inheriting the default's. It is read when the
// resolve's pipelines are made, at `SceneRenderer::create`, so it is set before any arm is drawn.
struct ObjectsHeld {
  tunables::Tunable* tunable = nullptr;
  std::string previous;
  ObjectsHeld() : tunable(tunables::find("renderer.water.refract_objects")) {
    REQUIRE(tunable != nullptr);
    tunable->append_value(previous);
    REQUIRE(tunable->set_from_text("false"));
  }
  ~ObjectsHeld() {
    if (tunable != nullptr) (void)tunable->set_from_text(previous);
  }
  ObjectsHeld(const ObjectsHeld&) = delete;
  ObjectsHeld& operator=(const ObjectsHeld&) = delete;
};

// Draws the pair at `level`, holds what must be true and prints every term's difference.
void compare(f64 level, const char* label) {
  const ObjectsHeld objects_held;
  const test::TempDir tmp("water_still_pool_pair");
  gfx::Device device;
  std::string why;
  if (!device.create(renderer_test::device_options(), &why)) {
    MESSAGE("renderer unavailable here: " << why);
    return;
  }
  if (!device.features().buffer_int64_atomics) {
    MESSAGE("no 64-bit buffer atomics here");
    device.destroy();
    return;
  }
  Arms baked;
  Arms live;
  Shot band;
  Shot unfaded;
  {
    SceneData b_whole, l_whole;
    load(tmp, Arm::Baked, Variant::Whole, level, b_whole);
    load(tmp, Arm::Live, Variant::Whole, level, l_whole);
    const State state = still_state(l_whole, level);
    hold_premise(b_whole, l_whole, state, level, label);
    shoot(device, b_whole, nullptr, level, baked.whole);
    shoot(device, l_whole, &state, level, live.whole);
    const Variant parts[2] = {Variant::NoBed, Variant::SurfaceOnly};
    for (const Variant v : parts) {
      SceneData b_data, l_data;
      load(tmp, Arm::Baked, v, level, b_data);
      load(tmp, Arm::Live, v, level, l_data);
      shoot(device, b_data, nullptr, level, v == Variant::NoBed ? baked.no_bed : baked.surface);
      shoot(device, l_data, &state, level, v == Variant::NoBed ? live.no_bed : live.surface);
    }
    SceneData b_band, b_unfaded;
    load(tmp, Arm::Baked, Variant::ShoreBand, level, b_band);
    load(tmp, Arm::Baked, Variant::NoShoreFade, level, b_unfaded);
    shoot(device, b_band, nullptr, level, band);
    shoot(device, b_unfaded, nullptr, level, unfaded);
  }
  device.destroy();
  if (!baked.whole.drawn || !live.whole.drawn) return;
  const f64 r_w = waterline_radius(level);
  const u32 pixels = k_width * k_height;

  // **What must already be true.** Both arms draw water where the hollow is; ground well over the
  // level is the same bytes in both.
  u32 water_baked = 0, water_live = 0, one_only_inside = 0, one_only = 0;
  u32 off = 0, off_changed = 0, off_worst = 0;
  f64 one_only_radius = 0.0;
  for (u32 p = 0; p < pixels; ++p) {
    const bool wb = is_water(baked.whole, p);
    const bool wl = is_water(live.whole, p);
    water_baked += wb ? 1u : 0u;
    water_live += wl ? 1u : 0u;
    if (wb != wl) {
      f64 q[3];
      if (point_of(wb ? baked.whole : live.whole, p, level, q)) {
        const f64 r = std::sqrt(q[0] * q[0] + q[2] * q[2]);
        ++one_only;
        one_only_radius += r;
        one_only_inside += r < r_w - k_inside_m ? 1u : 0u;
      }
      continue;
    }
    if (wb) continue;
    f64 q[3];
    if (!point_of(baked.whole, p, level, q) || !(q[1] > level + k_off_band_m)) continue;
    const u32 step = code_step(baked.whole.codes, live.whole.codes, p);
    ++off;
    off_changed += step != 0 ? 1u : 0u;
    off_worst = std::max(off_worst, step);
  }
  MESSAGE(std::string(label) << ": water pixels baked " << water_baked << ", live " << water_live
                             << "; " << one_only << " water in one arm only, at "
                             << (one_only > 0 ? one_only_radius / one_only : 0.0)
                             << " m from the axis on average (the waterline at " << r_w << " m), "
                             << one_only_inside << " of them over half a metre inside it; " << off
                             << " ground pixels over the level, " << off_changed
                             << " changed, by " << off_worst << " codes at worst");
  CHECK(water_baked > 2000u);
  CHECK(water_live > 2000u);
  CHECK(one_only_inside == 0u);
  CHECK(off > 2000u);
  CHECK(off_changed == 0u);

  // **Printed: the whole picture and each cumulative draw**, interior pixels only.
  print_codes("the whole picture", baked.whole, live.whole, label);
  if (baked.surface.drawn && live.surface.drawn)
    print_codes("the surface's reflection alone", baked.surface, live.surface, label);
  if (baked.no_bed.drawn && live.no_bed.drawn)
    print_codes("the reflection and the in-scatter", baked.no_bed, live.no_bed, label);
  if (unfaded.drawn) print_codes("the whole, the baked shore fade off", unfaded, live.whole, label);

  // **Printed: each term's light, baked over live, against the model's own ratio** (water.slang's
  // `water_radiance_volume` and `water_volume`, mirrored by water_ref): at one depth over one bed
  // the gathers, the transmittances and the bed's albedo are the same in both arms and cancel, so
  // what is left is each arm's shore weight k (baked: the distance from the map's waterline, depth
  // over the map's slope, over `shore_m`; live: the film's weight, whole past 2 mm) and the top's
  // count by it (W164: the beam at 1 / 0.934 and the sky at 1 where no top is drawn).
  if (baked.surface.drawn && live.surface.drawn && baked.no_bed.drawn && live.no_bed.drawn) {
    u32 count = 0, bed_inside = 0;
    f64 s_err = 0.0, s_worst = 0.0, in_err = 0.0, in_worst = 0.0;
    f64 s_sum_b = 0.0, s_sum_l = 0.0, in_sum_b = 0.0, in_sum_l = 0.0, bed_sum_b = 0.0,
        bed_sum_l = 0.0;
    for (u32 p = 0; p < pixels; ++p) {
      if (!interior(baked.whole, live.whole, p)) continue;
      f64 q[3];
      if (!point_of(live.whole, p, level, q)) continue;
      const f64 depth = std::max(level - bowl(q[0], q[2]), 0.0);
      const f64 slope = std::max(bowl_slope(q[0], q[2]), 1e-6);
      const f64 k_b = std::clamp(depth / slope / 2.0, 0.0, 1.0);
      const f64 k_l = water_ref::live_film(depth);
      f64 v[3] = {k_eye[0] - q[0], k_eye[1] - q[1], k_eye[2] - q[2]};
      const f64 vl = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
      const f64 fresnel = water_ref::schlick(std::max(v[1] / vl, 1e-3));
      const f64 s_b = green(baked.surface, p);
      const f64 s_l = green(live.surface, p);
      const f64 in_b = green(baked.no_bed, p) - s_b;
      const f64 in_l = green(live.no_bed, p) - s_l;
      const f64 bed_b = green(baked.whole, p) - green(baked.no_bed, p);
      const f64 bed_l = green(live.whole, p) - green(live.no_bed, p);
      s_sum_b += s_b;
      s_sum_l += s_l;
      in_sum_b += in_b;
      in_sum_l += in_l;
      bed_sum_b += bed_b;
      bed_sum_l += bed_l;
      ++count;
      if (s_l > 1e-6 && k_l > 0.0) {
        const f64 e = std::fabs(s_b / s_l - k_b / k_l);
        s_err += e;
        s_worst = std::max(s_worst, e);
      }
      const f64 through = (1.0 - fresnel * k_b) / (1.0 - fresnel * k_l);
      if (in_l > 1e-6) {
        const f64 e = std::fabs(in_b / in_l - through);
        in_err += e;
        in_worst = std::max(in_worst, e);
      }
      if (bed_l > 1e-6) {
        const auto beam = [](f64 t) { return (1.0 / water_ref::k_diffuse_in) * (1.0 - t) + t; };
        const auto sky = [](f64 t) { return (1.0 - t) + water_ref::k_diffuse_in * t; };
        const f64 a = beam(k_b) / beam(k_l) * through;
        const f64 c = sky(k_b) / sky(k_l) * through;
        const f64 ratio = bed_b / bed_l;
        bed_inside += ratio >= std::min(a, c) - 0.01 && ratio <= std::max(a, c) + 0.01 ? 1u : 0u;
      }
    }
    const f64 n = count > 0 ? static_cast<f64>(count) : 1.0;
    MESSAGE(std::string(label) << ", green light over " << count << " interior pixels, baked and "
                               << "live: the reflection " << s_sum_b / n << " and " << s_sum_l / n
                               << ", the in-scatter " << in_sum_b / n << " and " << in_sum_l / n
                               << ", the bed's light " << bed_sum_b / n << " and "
                               << bed_sum_l / n);
    MESSAGE(std::string(label) << ", each ratio against the model's: the reflection off by "
                               << s_err / n << " on average, " << s_worst
                               << " at worst; the in-scatter by " << in_err / n << ", "
                               << in_worst << " at worst; the bed's light inside the model's "
                               << "interval at " << bed_inside << " of " << count << " pixels");
  }

  // **Printed: the waterline.** The baked shore band (`wet_m` 0.3 m), which has no live
  // counterpart yet (W360), by the pixels it changes; and the pixels that are water but not
  // interior in both arms, by their step.
  if (band.drawn) {
    u32 changed = 0, worst = 0;
    for (u32 p = 0; p < pixels; ++p) {
      if (is_water(baked.whole, p)) continue;
      const u32 step = code_step(band.codes, baked.whole.codes, p);
      changed += step != 0 ? 1u : 0u;
      worst = std::max(worst, step);
    }
    MESSAGE(std::string(label) << ": the baked shore band changes " << changed
                               << " ground pixels, by " << worst << " codes at worst");
  }
  u32 edge = 0, edge_past = 0;
  f64 edge_sum = 0.0;
  for (u32 p = 0; p < pixels; ++p) {
    if (!is_water(baked.whole, p) || !is_water(live.whole, p) ||
        interior(baked.whole, live.whole, p))
      continue;
    const u32 step = code_step(baked.whole.codes, live.whole.codes, p);
    ++edge;
    edge_sum += static_cast<f64>(step);
    edge_past += step > 8u ? 1u : 0u;
  }
  MESSAGE(std::string(label) << ": " << edge << " water pixels at the edge in both arms, mean "
                             << (edge > 0 ? edge_sum / edge : 0.0) << " codes, " << edge_past
                             << " past 8");
}

}  // namespace

TEST_CASE("water still pair: the fixture's premise holds at 0.25 m and at 0.7 m") {
  const test::TempDir tmp("water_still_pool_premise");
  const f64 levels[2] = {-k_basin_depth + 0.25, -k_basin_depth + 0.7};
  for (const f64 level : levels) {
    SceneData baked, live;
    load(tmp, Arm::Baked, Variant::Whole, level, baked);
    load(tmp, Arm::Live, Variant::Whole, level, live);
    const State state = still_state(live, level);
    const std::string label = level < -0.5 ? "0.25 m" : "0.7 m";
    hold_premise(baked, live, state, level, label.c_str());
  }
}

TEST_CASE("water still pair: baked and live at rest, term by term, at 0.25 m") {
  compare(-k_basin_depth + 0.25, "0.25 m");
}

TEST_CASE("water still pair: baked and live at rest, term by term, at 0.7 m") {
  compare(-k_basin_depth + 0.7, "0.7 m");
}

// ---- W373: the shore fade behind `renderer.water.shore_fade` ----------------------------------
// A baked body's top fades in over its `shore_m` from the map's waterline and a live body's does
// not (water.md, "The shore"). The setting builds both answers beside today's: `both` fades the
// live body's too, `neither` fades no still body's. Its default is today's picture, held here three
// ways: the pipelines' words carry nothing at the default; the setting never touched and set to
// `baked` by name draw the same bytes; each other value leaves the arm it does not touch at its
// default bytes and moves the one it does. How near the two arms come under each value is printed,
// never pinned: the owner judges the looks on pictures.

namespace {

// The setting held at `value` while this lives, and what it found put back after; a null `value`
// holds nothing, so the draws take whatever the process holds (the case requires the default).
struct FadeHeld {
  tunables::Tunable* tunable = nullptr;
  std::string previous;
  explicit FadeHeld(const char* value) {
    if (value == nullptr) return;
    tunable = tunables::find("renderer.water.shore_fade");
    REQUIRE(tunable != nullptr);
    tunable->append_value(previous);
    REQUIRE(tunable->set_from_text(value));
  }
  ~FadeHeld() {
    if (tunable != nullptr) (void)tunable->set_from_text(previous);
  }
  FadeHeld(const FadeHeld&) = delete;
  FadeHeld& operator=(const FadeHeld&) = delete;
};

// The value `gfx::k_spec_water_shore_fade` has in `spec`, or ~0 where it is not set.
u32 shore_fade_in(const gfx::Specialization& spec) {
  for (u32 i = 0; i < spec.count; ++i)
    if (spec.ids[i] == gfx::k_spec_water_shore_fade) return spec.values[i];
  return ~0u;
}

// One value's draws: each arm whole, and each arm's reflection alone (the pair's SurfaceOnly).
struct FadeShots {
  Shot baked, live, baked_surface, live_surface;
};
constexpr u32 k_draw_baked = 1u;
constexpr u32 k_draw_live = 2u;
constexpr u32 k_draw_baked_surface = 4u;
constexpr u32 k_draw_live_surface = 8u;

// Draws the arms `which` names with the setting at `value` (null: untouched), from scenes loaded
// while it is held, since the resolve's pipelines are chosen at the load's early compile and made
// at `SceneRenderer::create`.
void shoot_fade(gfx::Device& device, const test::TempDir& tmp, const char* value, f64 level,
                const State& state, u32 which, FadeShots& out) {
  const FadeHeld held(value);
  const Arm arms[4] = {Arm::Baked, Arm::Live, Arm::Baked, Arm::Live};
  Shot* shots[4] = {&out.baked, &out.live, &out.baked_surface, &out.live_surface};
  for (u32 i = 0; i < 4; ++i) {
    if ((which & (1u << i)) == 0) continue;
    SceneData data;
    load(tmp, arms[i], i < 2 ? Variant::Whole : Variant::SurfaceOnly, level, data);
    shoot(device, data, arms[i] == Arm::Live ? &state : nullptr, level, *shots[i]);
  }
}

// The pixels whose display codes or exposed light differ, byte for byte, between two draws.
u32 changed_pixels(const Shot& a, const Shot& b) {
  u32 changed = 0;
  for (u32 p = 0; p < k_width * k_height; ++p) {
    const f32* x = a.light.light.data() + u64{p} * 3u;
    const f32* y = b.light.light.data() + u64{p} * 3u;
    const bool differs = code_step(a.codes, b.codes, p) != 0 || std::memcmp(x, y, 12) != 0;
    changed += differs ? 1u : 0u;
  }
  return changed;
}

// The same, parted by what `a` drew there: the body's pixels (the water's id) and the rest.
void changed_parted(const Shot& a, const Shot& b, u32& water, u32& rest) {
  water = rest = 0;
  for (u32 p = 0; p < k_width * k_height; ++p) {
    const f32* x = a.light.light.data() + u64{p} * 3u;
    const f32* y = b.light.light.data() + u64{p} * 3u;
    if (code_step(a.codes, b.codes, p) == 0 && std::memcmp(x, y, 12) == 0) continue;
    ++(is_water(a, p) ? water : rest);
  }
}

// Ground standing over the level by `k_off_band_m`, compared between the two arms: how many such
// pixels there are and how many of them differ (the pair's own off-water check).
u32 off_water_changed(const Shot& baked, const Shot& live, f64 level, u32& off) {
  u32 changed = 0;
  off = 0;
  for (u32 p = 0; p < k_width * k_height; ++p) {
    if (is_water(baked, p) || is_water(live, p)) continue;
    f64 q[3];
    if (!point_of(baked, p, level, q) || !(q[1] > level + k_off_band_m)) continue;
    ++off;
    changed += code_step(baked.codes, live.codes, p) != 0 ? 1u : 0u;
  }
  return changed;
}

void compare_fade(f64 level, const char* label) {
  const ObjectsHeld objects_held;
  REQUIRE_MESSAGE(water_shore_fade_tunable() == gfx::k_water_shore_fade_baked,
                  "renderer.water.shore_fade is not at its default when the case starts");
  const test::TempDir tmp("water_still_pool_fade");
  gfx::Device device;
  std::string why;
  if (!device.create(renderer_test::device_options(), &why)) {
    MESSAGE("renderer unavailable here: " << why);
    return;
  }
  if (!device.features().buffer_int64_atomics) {
    MESSAGE("no 64-bit buffer atomics here");
    device.destroy();
    return;
  }
  FadeShots untouched, by_name, both, neither;
  Shot unfaded;
  {
    SceneData l_whole;
    load(tmp, Arm::Live, Variant::Whole, level, l_whole);
    const State state = still_state(l_whole, level);
    const u32 wholes = k_draw_baked | k_draw_live;
    shoot_fade(device, tmp, nullptr, level, state,
               wholes | k_draw_baked_surface | k_draw_live_surface, untouched);
    shoot_fade(device, tmp, "baked", level, state, wholes, by_name);
    shoot_fade(device, tmp, "both", level, state, wholes | k_draw_live_surface, both);
    shoot_fade(device, tmp, "neither", level, state, wholes | k_draw_baked_surface, neither);
    SceneData b_unfaded;
    load(tmp, Arm::Baked, Variant::NoShoreFade, level, b_unfaded);
    shoot(device, b_unfaded, nullptr, level, unfaded);
  }
  device.destroy();
  if (!untouched.baked.drawn || !untouched.live.drawn) return;
  // Where the default drew, every value draws: a shot that did not is a fault, not a count.
  REQUIRE(by_name.baked.drawn);
  REQUIRE(by_name.live.drawn);
  REQUIRE(both.baked.drawn);
  REQUIRE(both.live.drawn);
  REQUIRE(neither.baked.drawn);
  REQUIRE(neither.live.drawn);

  // **Asserted: what the construction makes true.** The default by name is the untouched setting;
  // each value leaves the arm it does not touch at its default bytes and moves the other; ground
  // over the level stays the same bytes in both arms.
  const u32 name_baked = changed_pixels(untouched.baked, by_name.baked);
  const u32 name_live = changed_pixels(untouched.live, by_name.live);
  const u32 both_baked = changed_pixels(untouched.baked, both.baked);
  const u32 both_live = changed_pixels(untouched.live, both.live);
  const u32 neither_baked = changed_pixels(untouched.baked, neither.baked);
  const u32 neither_live = changed_pixels(untouched.live, neither.live);
  // `both` moves the live body's pixels (its top faded from the state's waterline) and the ground's
  // inside the live film (`water_live_wetness`: the ground keeps its own film's mirror there in
  // place of the body's whole sheet). Both are the value; the body's are what is asserted, since
  // the ground's move without the body's fade too.
  u32 both_live_water = 0, both_live_ground = 0;
  changed_parted(untouched.live, both.live, both_live_water, both_live_ground);
  u32 off_both = 0, off_neither = 0;
  const u32 off_both_changed = off_water_changed(both.baked, both.live, level, off_both);
  const u32 off_neither_changed =
      off_water_changed(neither.baked, neither.live, level, off_neither);
  MESSAGE(std::string(label) << ": pixels moved from the untouched setting, baked and live: by "
                             << "name " << name_baked << " and " << name_live << ", both "
                             << both_baked << " and " << both_live << " (the body's "
                             << both_live_water << ", the rest " << both_live_ground
                             << "), neither "
                             << neither_baked << " and " << neither_live << "; ground over the "
                             << "level changed between the arms " << off_both_changed << " of "
                             << off_both << " (both), " << off_neither_changed << " of "
                             << off_neither << " (neither)");
  CHECK(name_baked == 0u);
  CHECK(name_live == 0u);
  CHECK(both_baked == 0u);
  CHECK(both_live > 0u);
  CHECK(both_live_water > 0u);
  CHECK(neither_live == 0u);
  CHECK(neither_baked > 0u);
  CHECK(off_both > 2000u);
  CHECK(off_both_changed == 0u);
  CHECK(off_neither > 2000u);
  CHECK(off_neither_changed == 0u);

  // **Printed, not pinned: how near the arms come under each value**, interior pixels, the pair's
  // three numbers. The arm a value does not touch is drawn once, at the default (its bytes are the
  // same under the value, above and by construction for the reflection alone).
  print_codes("the whole picture, at the default", untouched.baked, untouched.live, label);
  print_codes("the whole picture, at both", untouched.baked, both.live, label);
  print_codes("the whole picture, at neither", neither.baked, untouched.live, label);
  if (untouched.baked_surface.drawn && untouched.live_surface.drawn) {
    print_codes("the reflection alone, at the default", untouched.baked_surface,
                untouched.live_surface, label);
    if (both.live_surface.drawn)
      print_codes("the reflection alone, at both", untouched.baked_surface, both.live_surface,
                  label);
    if (neither.baked_surface.drawn)
      print_codes("the reflection alone, at neither", neither.baked_surface,
                  untouched.live_surface, label);
  }
  if (unfaded.drawn)
    print_codes("the whole, the baked shore_m 0.01, at the default", unfaded, untouched.live,
                label);
}

// ---- W375: `mirror`, the level mirror whole to the film's 2 mm ---------------------------------
// The third look (water.md, "The shore"; docs/experiments/still-water-margin-grounding.md): the
// top's weight is the film's (`water_ref::live_film`) for a baked body and a live one alike, so the
// reflection of still water does not thin with its depth or with the distance to its edge, and what
// is under it thins in by the water's own extinction, which no value of the setting touches.

// How far one arm's reflection alone (the pair's SurfaceOnly) stands from another's, the green
// light's ratio less one, over the interior pixels whose depth on the bowl is inside (from, to) and
// whose fade over the 2 m `shore_m` stands under `most_faded`.
struct Margin {
  u32 count = 0;
  f64 mean = 0.0, worst = 0.0;
};
Margin margin_ratio(const Shot& arm, const Shot& against, f64 level, f64 from, f64 to,
                    f64 most_faded) {
  Margin m;
  for (u32 p = 0; p < k_width * k_height; ++p) {
    if (!interior(arm, against, p)) continue;
    f64 q[3];
    if (!point_of(against, p, level, q)) continue;
    const f64 depth = level - bowl(q[0], q[2]);
    if (!(depth > from) || !(depth < to)) continue;
    const f64 faded = depth / std::max(bowl_slope(q[0], q[2]), 1e-6) / 2.0;
    const f64 light = green(against, p);
    if (!(faded < most_faded) || !(light > 1e-6)) continue;
    const f64 off = std::fabs(green(arm, p) / light - 1.0);
    ++m.count;
    m.mean += off;
    m.worst = std::max(m.worst, off);
  }
  if (m.count > 0) m.mean /= static_cast<f64>(m.count);
  return m;
}

void compare_mirror(f64 level, const char* label) {
  const ObjectsHeld objects_held;
  REQUIRE_MESSAGE(water_shore_fade_tunable() == gfx::k_water_shore_fade_baked,
                  "renderer.water.shore_fade is not at its default when the case starts");
  const test::TempDir tmp("water_still_pool_mirror");
  gfx::Device device;
  std::string why;
  if (!device.create(renderer_test::device_options(), &why)) {
    MESSAGE("renderer unavailable here: " << why);
    return;
  }
  if (!device.features().buffer_int64_atomics) {
    MESSAGE("no 64-bit buffer atomics here");
    device.destroy();
    return;
  }
  FadeShots untouched, mirror, neither;
  {
    SceneData l_whole;
    load(tmp, Arm::Live, Variant::Whole, level, l_whole);
    const State state = still_state(l_whole, level);
    const u32 wholes = k_draw_baked | k_draw_live;
    const u32 surfaces = k_draw_baked_surface | k_draw_live_surface;
    shoot_fade(device, tmp, nullptr, level, state, wholes | surfaces, untouched);
    shoot_fade(device, tmp, "mirror", level, state, wholes | surfaces, mirror);
    shoot_fade(device, tmp, "neither", level, state, k_draw_baked | k_draw_baked_surface, neither);
  }
  device.destroy();
  if (!untouched.baked.drawn || !untouched.live.drawn) return;
  REQUIRE(untouched.baked_surface.drawn);
  REQUIRE(untouched.live_surface.drawn);
  REQUIRE(mirror.baked.drawn);
  REQUIRE(mirror.live.drawn);
  REQUIRE(mirror.baked_surface.drawn);
  REQUIRE(mirror.live_surface.drawn);
  REQUIRE(neither.baked.drawn);
  REQUIRE(neither.baked_surface.drawn);

  // **Asserted: what the construction makes true.** This fixture's live body reads its film, whose
  // weight is the value's rule already, so the live arm keeps its default bytes; the baked one
  // moves; ground over the level stays the same bytes in both arms.
  const u32 live_moved = changed_pixels(untouched.live, mirror.live);
  const u32 live_surface_moved = changed_pixels(untouched.live_surface, mirror.live_surface);
  const u32 baked_moved = changed_pixels(untouched.baked, mirror.baked);
  u32 off = 0;
  const u32 off_changed = off_water_changed(mirror.baked, mirror.live, level, off);
  // Past `neither`'s 3 cm (and the premise's bound on depth) the two values are one rule.
  u32 deep = 0, deep_differ = 0, deep_worst = 0;
  for (u32 p = 0; p < k_width * k_height; ++p) {
    f64 q[3];
    if (!interior(mirror.baked, neither.baked, p) || !point_of(mirror.baked, p, level, q)) continue;
    if (!(level - bowl(q[0], q[2]) > water_ref::k_channel_shore_depth + k_depth_bound_m)) continue;
    const u32 step = code_step(mirror.baked.codes, neither.baked.codes, p);
    ++deep;
    deep_differ += step != 0 ? 1u : 0u;
    deep_worst = std::max(deep_worst, step);
  }
  MESSAGE(std::string(label) << ", mirror: pixels moved from the untouched setting, live "
                             << live_moved << " (its reflection alone " << live_surface_moved
                             << "), baked "
                             << baked_moved << "; ground over the level changed between the arms "
                             << off_changed << " of " << off << "; against neither past 3 cm "
                             << deep_differ << " of " << deep << " pixels, by " << deep_worst
                             << " codes at worst");
  CHECK(live_moved == 0u);
  CHECK(live_surface_moved == 0u);
  CHECK(baked_moved > 0u);
  CHECK(off > 2000u);
  CHECK(off_changed == 0u);
  CHECK(deep > 2000u);
  CHECK(deep_worst <= 1u);

  // **Asserted: the mirror is whole in the margin.** The live arm's reflection at the default is a
  // whole level mirror past 2 mm of depth, so it is the measure: the baked arm's at `mirror` is it
  // within a hundredth on average, wherever the default's fade stands under a half, and the
  // default's is not. In `neither`'s last centimetres (under 2 cm, so its top is under 0.84 with
  // the premise's 5 mm; over 7 mm, so at least the film's 2 mm here) `mirror` is the nearer one.
  const f64 past = 0.01;
  const Margin whole =
      margin_ratio(mirror.baked_surface, untouched.live_surface, level, past, 1.0, 0.5);
  const Margin faded =
      margin_ratio(untouched.baked_surface, untouched.live_surface, level, past, 1.0, 0.5);
  const f64 lip = water_ref::k_live_film_m + k_depth_bound_m;
  const Margin lip_whole =
      margin_ratio(mirror.baked_surface, untouched.live_surface, level, lip, 0.02, 0.5);
  const Margin lip_neither =
      margin_ratio(neither.baked_surface, untouched.live_surface, level, lip, 0.02, 0.5);
  MESSAGE(std::string(label) << ", the reflection's light in the margin against a whole level "
                             << "mirror's: at mirror off by " << whole.mean << " on average, "
                             << whole.worst << " at worst over " << whole.count
                             << " pixels; at the default " << faded.mean << ", " << faded.worst
                             << "; under 2 cm of depth, mirror " << lip_whole.mean << ", neither "
                             << lip_neither.mean << " over " << lip_whole.count << " pixels");
  CHECK(whole.count > 1000u);
  CHECK(whole.mean < 0.01);
  CHECK(faded.mean > 0.1);
  CHECK(lip_whole.count > 50u);
  CHECK(lip_whole.mean < lip_neither.mean);

  // **Printed, not pinned**: the arms against each other, the pair's three numbers.
  print_codes("the whole picture, at mirror", mirror.baked, untouched.live, label);
  print_codes("the reflection alone, at mirror", mirror.baked_surface, untouched.live_surface,
              label);
  print_codes("the whole picture baked, mirror against the default", mirror.baked, untouched.baked,
              label);
}

}  // namespace

// No device. Holds the choice (`resolve_pipeline_choice`) and the two helpers the choice and the
// class fold call; the fold's own call of `water_shore_fade_specialize_class` is read, not run. No
// device arm holds the fold either: at the tunables' defaults `renderer.resolve.classes` is off and
// every draw is the one fullscreen draw of the choice's pipeline.
TEST_CASE("water still pair: the shore fade keys the water pipelines only off its default (W373)") {
  const ObjectsHeld objects_held;
  REQUIRE(gfx::k_resolve_class_water_mask != 0u);
  ScenePipelineFacts wet;
  wet.water = true;
  const ScenePipelineFacts dry;
  u32 counts[2] = {0u, 0u};  // the default's word, untraced and traced
  {
    const FadeHeld held("baked");
    CHECK(water_shore_fade_tunable() == gfx::k_water_shore_fade_baked);
    for (u32 traced = 0; traced < 2; ++traced) {
      const ResolvePipelineChoice choice = resolve_pipeline_choice(wet, traced != 0, 0);
      CHECK(shore_fade_in(choice.specialization) == ~0u);
      counts[traced] = choice.specialization.count;
    }
    for (u32 c = 0; c < gfx::k_resolve_classes; ++c) {
      gfx::Specialization folded;
      water_shore_fade_specialize_class(folded, c);
      CHECK(folded.count == 0u);
    }
  }
  const char* values[3] = {"both", "neither", "mirror"};
  const u32 words[3] = {gfx::k_water_shore_fade_both, gfx::k_water_shore_fade_neither,
                        gfx::k_water_shore_fade_mirror};
  for (u32 v = 0; v < 3; ++v) {
    const FadeHeld held(values[v]);
    CHECK(water_shore_fade_tunable() == words[v]);
    for (u32 traced = 0; traced < 2; ++traced) {
      // Every water module declares it, traced or not (W369's constant is the traced ones' alone).
      const ResolvePipelineChoice choice = resolve_pipeline_choice(wet, traced != 0, 0);
      CHECK(shore_fade_in(choice.specialization) == words[v]);
      CHECK(choice.specialization.count == counts[traced] + 1u);
      const ResolvePipelineChoice no_water = resolve_pipeline_choice(dry, traced != 0, 0);
      CHECK(shore_fade_in(no_water.specialization) == ~0u);
    }
    for (u32 c = 0; c < gfx::k_resolve_classes; ++c) {
      const bool water_class = (gfx::k_resolve_class_water_mask & (1u << c)) != 0;
      gfx::Specialization folded;
      water_shore_fade_specialize_class(folded, c);
      CHECK(shore_fade_in(folded) == (water_class ? words[v] : ~0u));
    }
  }
}

TEST_CASE("water still pair: the shore fade's three values against each arm's default at 0.25 m") {
  compare_fade(-k_basin_depth + 0.25, "0.25 m");
}

TEST_CASE("water still pair: the shore fade's three values against each arm's default at 0.7 m") {
  compare_fade(-k_basin_depth + 0.7, "0.7 m");
}

// No device. The weights themselves, by the reference the shader is held to
// (water_shading_tests.cpp): down a bank of 1:8 the level mirror's share of the pixel at `mirror`
// is nothing at the waterline, never falls with depth, and is whole from 2 mm on, where the
// default's is 0.12 at 3 cm of depth and `neither`'s is still rising to there. With the film's
// mirror on the bed taking the rest, no value draws more than one mirror.
TEST_CASE("water still pair: the mirror's weight is whole from the film's depth on a bank (W375)") {
  water_ref::Params w;
  w.shore = 2.0;
  constexpr f64 k_bank = 8.0;  // metres of run a metre of depth
  const auto top = [&](u32 fade, f64 depth) {
    return water_ref::still_top(fade, w, 0u, depth * k_bank, depth);
  };
  const u32 values[4] = {gfx::k_water_shore_fade_baked, gfx::k_water_shore_fade_both,
                         gfx::k_water_shore_fade_neither, gfx::k_water_shore_fade_mirror};
  for (const u32 value : values) {
    CHECK(top(value, 0.0) == 0.0);
    f64 before = 0.0;
    for (u32 i = 1; i <= 5000; ++i) {
      const f64 at = top(value, static_cast<f64>(i) * 1.0e-4);  // to half a metre of depth
      CHECK(at >= before);
      CHECK(at <= 1.0);
      before = at;
    }
    CHECK(before == doctest::Approx(1.0));
  }
  CHECK(top(gfx::k_water_shore_fade_mirror, 1.0e-4) == 0.0);
  CHECK(top(gfx::k_water_shore_fade_mirror, 2.0e-3) == doctest::Approx(1.0));
  CHECK(top(gfx::k_water_shore_fade_neither, 2.0e-3) == doctest::Approx(2.0 / 30.0));
  CHECK(top(gfx::k_water_shore_fade_baked, 2.0e-3) == doctest::Approx(0.008));
  CHECK(top(gfx::k_water_shore_fade_baked, 0.03) == doctest::Approx(0.12));
  // An open body's fade is its own depth's at every value.
  for (const f64 depth : {0.05, 0.4, 3.0})
    CHECK(water_ref::still_top(gfx::k_water_shore_fade_mirror, w, gfx::k_material_water_open, 0.0,
                               depth) ==
          water_ref::still_top(gfx::k_water_shore_fade_baked, w, gfx::k_material_water_open, 0.0,
                               depth));
}

TEST_CASE("water still pair: the mirror is whole in a baked margin at 0.25 m (W375)") {
  compare_mirror(-k_basin_depth + 0.25, "0.25 m");
}

TEST_CASE("water still pair: the mirror is whole in a baked margin at 0.7 m (W375)") {
  compare_mirror(-k_basin_depth + 0.7, "0.7 m");
}

#endif  // ENGINE_WATER_TESTS_DUNES
