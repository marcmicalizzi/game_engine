// W373's third arm: still shallow water drawn by a baked body and by a live area made at its level
// and stepped to show it stays at rest, by the rest measure below, over one hollow, one bed, one
// sky and one camera. It fills nothing and settles nothing: the area's first water is already the
// pool at the design level, so the step starts at rest and the arm shows that it stays there. The
// page: docs/experiments/live-water-surface-grounding.md,
// "Still water baked and live: the fixture that parts the causes". The first arm's cases are
// systems/water/tests/still_pool_pair_tests.cpp, whose live arm is a state written at rest; this
// file is the same hollow with the state made by the live area itself and then run through the
// step, so the difference between the two live arms is what the step adds to a still pool (the
// domain's dry depth and its film at the waterline; the bed is the map's in both, by design), and
// the difference against the baked arm is the row's question again with that included. It stays a
// fixture and a comparison: it asserts its premise and only what must already be true, and prints
// every difference. "Settled" in the names below is this arm's name, the state the step left.
//
// The area: a live domain the grid body's own grid (48 cells of 0.25 m over the bowl, its datum
// under the floor), its bed the scene's ground (`bed_from_ground`) read where the first arm reads
// it, from the grid body's own depth map, and its first water a region flooded from a seed at the
// bowl's centre at the design level (W371, `LiveWaterRegion` version 2's `seed`): the flood stops
// where the bowl's bed rises over the level, so tick 0 is the first arm's written state to float
// rounding, which the premise checks cell by cell before any step. Walls, no source, Manning's n
// 0.03. It names no start body, so nothing is claimed and the grid body draws with its own
// block's optics, which are the baked body's; it names no mask region, so the bed is the one
// terrain material in both arms (the row's first cause held out). The step runs on the card
// through `DeviceStep::advance`, submitted and waited for, round by round until the rest measure
// holds, and the renderer then reads the state the step left.
//
// Of the three things a live area adds to the drawing, this arm exercises one: the domain's dry
// depth and film, through the step. Its optics come from its own block, not from a claimed body
// (no start body), and no mask region names the area, so its material is not the live area's: the
// second and the third are not present here, and both are made by the host's read alone.
//
// This file is compiled only where the renderer, the water capability and the terrain capability
// are linked into this module's tests (CMakeLists.txt), and is one of its DEVICE_FILES.

#include "water_live_test_device.h"

#include <core/math/world.h>
#include <domain/gfx/device.h>
#include <domain/gfx/resources.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>
#include <systems/water_live/live_water.h>
#include <systems/water_live/water_live.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <span>
#include <string>
#include <vector>

using namespace engine;
using namespace engine::renderer;

namespace {

// The hollow, as the first arm's (still_pool_pair_tests.cpp): a basin of the renderer's ground,
// 1 m deep and 6 m in radius in level ground at 0 (domain/scene_gen/src/terrain_features.cpp).
constexpr f64 k_basin_radius = 6.0;
constexpr f64 k_basin_depth = 1.0;
// The grid body's grid and the domain's: 48 cells of 0.25 m from (-6, -6), the datum at -1.5.
constexpr u32 k_cells = 48;
constexpr f64 k_cell_m = 0.25;
constexpr f64 k_corner = -6.0;
constexpr f64 k_datum = -1.5;
// The premise's bound on depth and level, metres: the first arm's, for the same reasons (the drawn
// ground off the bowl by at most 3.5 mm at the floor, the bilinear read between centres).
constexpr f64 k_depth_bound_m = 0.005;
// A cell counts towards the pool's level only this deep: the film at the waterline is the step's
// own (water_live.md, "Where a step runs in a frame") and is printed, not held to the level.
constexpr f64 k_level_cell_m = 0.02;
// **At rest**, by the state: every cell's |hu| and |hv| at most this, m^2/s (0.4 mm/s at 0.25 m),
// and no cell's depth moved by more than `k_rest_depth_m` over the last `k_settle_s` of the
// state's time (a fiftieth of the premise's bound). The step is advanced `k_settle_s` at a time,
// at most `k_settle_rounds` times; a pool that is not at rest by then fails the premise by name.
// The pool starts at rest (tick 0 is held to the written state by the same depth), so the rounds
// show it stays there; they are not a settling time.
constexpr f64 k_rest_flux_m2s = 1e-4;
constexpr f64 k_rest_depth_m = 1e-4;
constexpr f64 k_settle_s = 5.0;
constexpr u32 k_settle_rounds = 12;
constexpr f64 k_off_band_m = 0.05;
constexpr f64 k_inside_m = 0.5;
constexpr u32 k_width = 480;
constexpr u32 k_height = 320;
constexpr f64 k_eye[3] = {-5.0, 2.5, 5.0};
constexpr f64 k_absorption[3] = {0.609, 0.138, 0.102};
constexpr f64 k_scattering[3] = {0.31, 0.316, 0.289};

f64 bowl(f64 x, f64 z) {
  const f64 r = std::sqrt(x * x + z * z) / k_basin_radius;
  if (r >= 1.0) return 0.0;
  const f64 b = 1.0 - r * r;
  return -k_basin_depth * b * b;
}
f64 waterline_radius(f64 level) {
  return k_basin_radius * std::sqrt(1.0 - std::sqrt(-level / k_basin_depth));
}

enum class Arm { Baked, Live };

// The scene of one arm at `level`. The live arm's grid body is the first arm's; `area` adds the
// live domain over it, which the renderer carries for the host and reads nothing of
// (`SceneDesc::live_water`).
std::string scene_text(Arm arm, bool area, f64 level) {
  char shape[256];
  if (arm == Arm::Baked) {
    std::snprintf(shape, sizeof(shape), R"("fill": {"seed": [0, 0, 0], "max_extent_m": 8})");
  } else {
    std::snprintf(shape, sizeof(shape),
                  R"("grid": {"corner": [%.9g, %.9g, %.9g], "nx": %u, "nz": %u, "cell_m": %.9g})",
                  k_corner, k_datum, k_corner, k_cells, k_cells, k_cell_m);
  }
  const f64 side = static_cast<f64>(k_cells) * k_cell_m;
  char live[768] = "";
  if (area) {
    // The region's level and its seed are the domain's: above the datum, and metres from its low
    // corner (scene.schema, `LiveWaterRegion`).
    std::snprintf(live, sizeof(live),
                  R"(,
  "live_water": [{"name": "hollow", "tier": "Live", "origin": [%.9g, %.9g, %.9g],
                  "size": [%.9g, %.9g], "cell_m": %.9g, "manning": 0.03, "bed_from_ground": true,
                  "water": [{"min": [0, 0], "max": [%.9g, %.9g], "level_m": %.9g,
                             "seed": [%.9g, %.9g]}]}])",
                  k_corner, k_datum, k_corner, side, side, k_cell_m, side, side, level - k_datum,
                  0.5 * side, 0.5 * side);
  }
  char text[3072];
  std::snprintf(text, sizeof(text), R"({
  "format": "engine.scene.v1",
  "name": "still-pool-settled",
  "terrain": {"size": 129, "extent": 32, "seed": 2, "dune_height": 0,
              "basins": [{"center": [0, 0], "radius": %.9g, "depth": %.9g}]},
  "water": [{"name": "hollow", "level_m": %.9g, "shape": {%s},
             "wind_follow": false, "wave_amplitude_m": 0, "foam_m": 0,
             "wet_m": 0, "shore_m": 2,
             "absorption": [%.9g, %.9g, %.9g], "scattering": [%.9g, %.9g, %.9g],
             "transmission": 1, "turbidity": 0}]%s
})",
                k_basin_radius, k_basin_depth, level, shape, k_absorption[0], k_absorption[1],
                k_absorption[2], k_scattering[0], k_scattering[1], k_scattering[2], live);
  return text;
}

void load(const test::TempDir& tmp, const std::string& stem, const std::string& text,
          SceneData& data) {
  const std::string path = tmp.file(stem + ".json");
  {
    std::ofstream file(path, std::ios::binary);
    file << text;
  }
  SceneDesc desc;
  std::string error;
  REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
  desc.ddc = tmp.file("ddc");
  REQUIRE_MESSAGE(load_scene(desc, data, error), error);
}

u32 water_instance_of(const SceneData& data) {
  u32 found = ~0u;
  for (u32 i = 0; i < data.instances.size(); ++i) {
    const u32 mesh = data.instances[i].mesh;
    if (mesh < data.mesh_info.size() && data.mesh_info[mesh].water.has_value()) found = i;
  }
  return found;
}

// The body's depth map, signed, at world (x, z): the first arm's `map_depth`.
f64 map_depth(const SceneData& data, u32 instance, f64 x, f64 z) {
  const SceneWaterDepth& d = data.mesh_info[data.instances[instance].mesh].water->depth;
  REQUIRE(d.size >= 2u);
  const gfx::InstanceDesc& desc = data.instances[instance];
  const f64 cx = static_cast<f64>(desc.cell.x) * k_world_cell_m + static_cast<f64>(desc.rows[0].w);
  const f64 cz = static_cast<f64>(desc.cell.z) * k_world_cell_m + static_cast<f64>(desc.rows[2].w);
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

// The domain's ground (`water_live::DomainGround`): the grid body's own map's ground, the level
// less its depth, so the settled arm's bed is the first live arm's to the bit.
struct MapGround {
  const SceneData* data = nullptr;
  u32 instance = 0;
  f64 level = 0.0;
};
bool map_ground(const void* context, f64 x, f64 z, f64& out_m) {
  const MapGround& g = *static_cast<const MapGround*>(context);
  // No REQUIRE across the module's call: a grid body with no map has no ground here.
  if (g.data->mesh_info[g.data->instances[g.instance].mesh].water->depth.size < 2u) return false;
  out_m = g.level - map_depth(*g.data, g.instance, x, z);
  return true;
}

// The state's depth at world (x, z), bilinear over the cells' centres, from one plane of
// k_cells * k_cells values.
f64 plane_at(const std::vector<f64>& plane, f64 x, f64 z) {
  const f64 last = static_cast<f64>(k_cells) - 1.0;
  const f64 tx = std::clamp((x - k_corner) / k_cell_m - 0.5, 0.0, last);
  const f64 tz = std::clamp((z - k_corner) / k_cell_m - 0.5, 0.0, last);
  const u32 i0 = std::min(static_cast<u32>(tx), k_cells - 2u);
  const u32 j0 = std::min(static_cast<u32>(tz), k_cells - 2u);
  const f64 ax = tx - static_cast<f64>(i0);
  const f64 az = tz - static_cast<f64>(j0);
  const auto at = [&](u32 i, u32 j) { return plane[u64{j} * k_cells + i]; };
  const f64 top = at(i0, j0) * (1.0 - ax) + at(i0 + 1u, j0) * ax;
  const f64 bottom = at(i0, j0 + 1u) * (1.0 - ax) + at(i0 + 1u, j0 + 1u) * ax;
  return top * (1.0 - az) + bottom * az;
}

// The first arm's state written at rest (still_pool_pair_tests.cpp's `still_state`): four planes,
// the depth the level less the map's ground where positive, and the bed over the datum.
void written_state(const SceneData& live, f64 level, std::vector<f32>& planes,
                   std::vector<f32>& bed) {
  const u32 instance = water_instance_of(live);
  REQUIRE(instance != ~0u);
  const u64 cells = u64{k_cells} * k_cells;
  planes.assign(water_live::k_state_planes * cells, 0.0f);
  bed.assign(cells, 0.0f);
  for (u32 j = 0; j < k_cells; ++j) {
    for (u32 i = 0; i < k_cells; ++i) {
      const f64 x = k_corner + (static_cast<f64>(i) + 0.5) * k_cell_m;
      const f64 z = k_corner + (static_cast<f64>(j) + 0.5) * k_cell_m;
      const f64 depth = map_depth(live, instance, x, z);
      bed[u64{j} * k_cells + i] = static_cast<f32>(level - depth - k_datum);
      planes[u64{j} * k_cells + i] = static_cast<f32>(std::max(depth, 0.0));
    }
  }
}

struct Shot {
  CapturedFrame codes;
  u32 water = ~0u;
  f32 fov_y = 0.0f;
  f32 znear = 0.0f;
  bool drawn = false;
};

FrameDesc frame_desc(f64 level) {
  FrameDesc frame;
  frame.camera.position = WorldPos{k_eye[0], k_eye[1], k_eye[2]};
  frame.camera.target = WorldPos{0.0, level, 0.0};
  frame.lod_px = 0.0f;
  frame.sky_time_s = 0.0;
  frame.world_time_s = 0.0;
  return frame;
}

// One SDR picture with ids and depth, shadows off, as the first arm draws its codes. A live arm
// names the state and bed it reads by their addresses (0: the baked arm).
void shoot(gfx::Device& device, const SceneData& data, u64 state_address, u64 bed_address,
           f64 level, Shot& out) {
  std::string error;
  RenderSettings settings;
  settings.raster = device.features().mesh_shader ? RasterMode::Hardware : RasterMode::Vertex;
  settings.shadows = ShadowMode::Off;
  settings.dither = false;
  ResolvedSettings resolved;
  resolve_settings(settings, device.features(), &data, resolved);
  const RenderAvailability availability = check_availability(resolved, device.features());
  if (availability != RenderAvailability::Ok) {
    MESSAGE("not drawn here: " << unavailable_reason(availability, device));
    return;
  }
  out.water = water_instance_of(data);
  REQUIRE(out.water != ~0u);
  bool ok = true;
  {
    GpuScene scene;
    REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
    if (state_address != 0) {
      REQUIRE(scene.water_live_count() == 1u);
      REQUIRE(scene.set_water_live_source(0, state_address, bed_address));
    }
    SceneRenderer renderer;
    SceneRenderer::Desc rd;
    rd.width = k_width;
    rd.height = k_height;
    REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), error);
    CaptureChannels channels;
    channels.color = true;
    channels.ids = true;
    channels.depth = true;
    const FrameDesc frame = frame_desc(level);
    FrameDesc first = frame;
    first.frame_index = 0;
    ok = renderer.render_offscreen(first, &error);
    FrameDesc second = frame;
    second.frame_index = 1;
    ok = ok && renderer.capture(second, channels, out.codes, &error);
    out.fov_y = frame.camera.fov_y;
    out.znear = frame.camera.znear;
  }
  REQUIRE_MESSAGE(ok, error);
  REQUIRE(out.codes.color.size() == u64{k_width} * k_height * 4u);
  out.drawn = true;
}

// The point a pixel's depth names (the first arm's, from dry_bank_scene_tests.cpp).
bool point_of(const Shot& shot, u32 p, f64 level, f64 out[3]) {
  const CapturedFrame& f = shot.codes;
  const f32 depth = f.depth[p];
  if (!(depth > 0.0f)) return false;
  f64 fwd[3] = {0.0 - k_eye[0], level - k_eye[1], 0.0 - k_eye[2]};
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
  const f64 w = static_cast<f64>(f.width);
  const f64 h = static_cast<f64>(f.height);
  const f64 x = static_cast<f64>(p % f.width) + 0.5;
  const f64 y = static_cast<f64>(p / f.width) + 0.5;
  const f64 sx = (x / w * 2.0 - 1.0) * t * w / h;
  const f64 sy = (1.0 - y / h * 2.0) * t;
  const f64 along = static_cast<f64>(shot.znear) / static_cast<f64>(depth);
  for (u32 i = 0; i < 3; ++i)
    out[i] = k_eye[i] + along * (fwd[i] + right[i] * sx + up[i] * sy);
  return true;
}

bool is_water(const Shot& shot, u32 p) { return shot.codes.ids[u64{p} * k_id_words] == shot.water; }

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

// The row's three numbers over interior pixels: mean, largest and the share past 8 codes.
void print_codes(const char* what, const Shot& a, const Shot& b, const std::string& label) {
  u32 count = 0;
  u32 past = 0;
  u32 worst = 0;
  f64 sum = 0.0;
  for (u32 p = 0; p < k_width * k_height; ++p) {
    if (!interior(a, b, p)) continue;
    const u32 step = code_step(a.codes, b.codes, p);
    ++count;
    sum += static_cast<f64>(step);
    worst = std::max(worst, step);
    past += step > 8u ? 1u : 0u;
  }
  const f64 n = count > 0 ? static_cast<f64>(count) : 1.0;
  MESSAGE(label << " " << what << ": " << count << " interior pixels, mean " << sum / n
                << " codes, largest " << worst << ", share past 8 codes "
                << static_cast<f64>(past) / n);
}

// W369's switch held false for every arm and put back (still_pool_pair_tests.cpp, `ObjectsHeld`):
// at shadows off it reaches no pipeline; held so a traced variant states its own value.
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

void step_and_compare(f64 level, const std::string& label) {
  const ObjectsHeld objects_held;
  const test::TempDir tmp("water_live_still_pool_settled");
  SceneData baked;
  SceneData live;
  load(tmp, "baked", scene_text(Arm::Baked, false, level), baked);
  load(tmp, "live", scene_text(Arm::Live, true, level), live);
  const u32 b = water_instance_of(baked);
  const u32 l = water_instance_of(live);
  REQUIRE(b != ~0u);
  REQUIRE(l != ~0u);
  REQUIRE(live.live_water.size() == 1u);

  // **The bed, by its place** (the first arm's premise): one terrain block, the same terrain
  // mesh, the meshes before it water or not alike.
  MESSAGE(label << ": the terrain mesh, the bed's material, baked " << baked.terrain_mesh << " of "
                << baked.mesh_info.size() << ", settled " << live.terrain_mesh << " of "
                << live.mesh_info.size());
  REQUIRE(baked.terrain_mesh < baked.mesh_info.size());
  REQUIRE(live.terrain_mesh < live.mesh_info.size());
  CHECK_MESSAGE(baked.terrain_mesh == live.terrain_mesh,
                "the fixture's premise: the bed is not the same terrain mesh");
  CHECK(baked.mesh_info.size() == live.mesh_info.size());
  for (u32 m = 0; m < std::min(baked.terrain_mesh, live.terrain_mesh); ++m) {
    CHECK_MESSAGE(baked.mesh_info[m].water.has_value() == live.mesh_info[m].water.has_value(),
                  "the fixture's premise: the meshes before the terrain differ");
  }

  // The domain from the block, its bed from the grid body's map, its first water the seed's flood.
  const MapGround ground_context{&live, l, level};
  const water_live::DomainGround ground{&map_ground, &ground_context};
  water_live::DomainDesc domain;
  std::string error;
  REQUIRE_MESSAGE(water_live::domain_from_block(live.live_water[0], domain, &error, &ground),
                  error);
  REQUIRE(domain.grid.nx == k_cells);
  REQUIRE(domain.grid.ny == k_cells);
  // The first arm's state written at rest: tick 0's premise reads it, and so does the second
  // picture.
  std::vector<f32> written_planes;
  std::vector<f32> written_bed;
  written_state(live, level, written_planes, written_bed);

  gfx::Device device;
  if (!water_live_test::open_device(device)) return;
  if (!device.features().buffer_int64_atomics) {
    MESSAGE("no 64-bit buffer atomics here: the renderer's visibility buffer needs them");
    device.destroy();
    return;
  }
  Shot baked_shot;
  Shot written_shot;
  Shot settled_shot;
  {
    water_live::LiveWater water;
    REQUIRE_MESSAGE(water.create(device, domain, water_live::LiveOptions{}, &error), error);
    water_live::DeviceStep& step = water.step();
    const u64 cells = u64{k_cells} * k_cells;
    std::vector<f64> depth(cells, 0.0);
    std::vector<f64> hu(cells, 0.0);
    std::vector<f64> hv(cells, 0.0);
    std::vector<f64> before(cells, 0.0);
    REQUIRE_MESSAGE(step.read_state(std::span<f64>(depth), std::span<f64>(hu),
                                    std::span<f64>(hv), &error),
                    error);
    // **Tick 0 is the written state**: the seed's flood at the design level against the first
    // arm's state, cell by cell. A dry area, a seed that missed the hollow, a region that cut the
    // bowl or a flood to another level each leaves cells whose depth differs by more than the
    // rest measure's depth, and the premise fails by name before any step.
    u64 wet0 = 0;
    u64 wet_written = 0;
    u64 differ0 = 0;
    f64 largest0 = 0.0;
    for (u64 i = 0; i < cells; ++i) {
      const f64 written = static_cast<f64>(written_planes[i]);
      wet0 += depth[i] > 0.0 ? 1u : 0u;
      wet_written += written > 0.0 ? 1u : 0u;
      const f64 d = std::fabs(depth[i] - written);
      largest0 = std::max(largest0, d);
      differ0 += d > k_rest_depth_m ? 1u : 0u;
    }
    MESSAGE(label << ": at tick 0 the flood wets " << wet0 << " of " << cells
                  << " cells, the written state " << wet_written << "; " << differ0
                  << " cells differ by more than " << k_rest_depth_m << " m, the largest by "
                  << largest0 << " m");
    CHECK(wet_written > 0u);
    CHECK_MESSAGE(differ0 == 0u,
                  "the fixture's premise: the area's first water is not the written state");

    // **Stays at rest, by the state**: advanced k_settle_s at a time, round by round, until no
    // flux and no depth moves; a state that is not at rest by the last round stops the case
    // before any picture is read.
    bool rest = false;
    f64 settled_s = 0.0;
    for (u32 round = 0; round < k_settle_rounds && !rest; ++round) {
      before = depth;
      REQUIRE_MESSAGE(step.advance(k_settle_s, &error) > 0u, error);
      settled_s += k_settle_s;
      REQUIRE_MESSAGE(step.read_state(std::span<f64>(depth), std::span<f64>(hu),
                                      std::span<f64>(hv), &error),
                      error);
      f64 flux = 0.0;
      f64 moved = 0.0;
      for (u64 i = 0; i < cells; ++i) {
        flux = std::max(flux, std::max(std::fabs(hu[i]), std::fabs(hv[i])));
        moved = std::max(moved, std::fabs(depth[i] - before[i]));
      }
      rest = flux <= k_rest_flux_m2s && moved <= k_rest_depth_m;
      MESSAGE(label << ": after " << settled_s << " s, the largest |hu| or |hv| " << flux
                    << " m^2/s, the largest depth moved over the last " << k_settle_s << " s "
                    << moved << " m");
    }
    REQUIRE_MESSAGE(rest, "the fixture's premise: the settled arm is not at rest");
    // The copy the last step wrote, taken before `read_account`, which sets the step's current
    // copy back to the committed one (the same parity today only because `advance` records whole
    // batches of an even count).
    const u32 last_copy = step.current_copy();

    // The account: walls and no source, so the volume is tick 0's to single precision's round-off.
    water_live::Account account;
    REQUIRE_MESSAGE(water.read_account(account, &error), error);
    water_live::Ledger ledger;
    REQUIRE_MESSAGE(step.read_ledger(ledger, &error), error);
    const f64 initial = water.initial_volume_m3();
    const f64 drift = initial > 0.0 ? (account.volume_m3 - initial) / initial : 0.0;
    MESSAGE(label << ": volume " << account.volume_m3 << " m^3 against " << initial
                  << " at tick 0 (relative " << drift << ") over " << ledger.steps
                  << " steps, round-off added " << ledger.roundoff_m3 << " m^3, deepest "
                  << account.max_depth_m << " m, " << account.wet_cells << " wet cells");
    CHECK(std::fabs(drift) <= static_cast<f64>(ledger.steps) / 16777216.0);

    // **The premise, before any picture**: the pool's level and the three stations' depths.
    f64 level_lo = 1e9;
    f64 level_hi = -1e9;
    u64 level_cells = 0;
    for (u64 i = 0; i < cells; ++i) {
      if (!(depth[i] > k_level_cell_m)) continue;
      const f64 surface = k_datum + domain.bed_m[static_cast<u32>(i)] + depth[i];
      level_lo = std::min(level_lo, surface);
      level_hi = std::max(level_hi, surface);
      ++level_cells;
    }
    MESSAGE(label << ": the settled level over " << level_cells << " cells deeper than "
                  << k_level_cell_m << " m, " << level_lo << " to " << level_hi
                  << " m, the design's " << level << " m");
    REQUIRE(level_cells > 0u);
    CHECK_MESSAGE(std::fabs(level_lo - level) <= k_depth_bound_m,
                  "the fixture's premise: the settled level is not the design's");
    CHECK_MESSAGE(std::fabs(level_hi - level) <= k_depth_bound_m,
                  "the fixture's premise: the settled level is not the design's");
    const f64 r_w = waterline_radius(level);
    const f64 stations[3][2] = {{0.0, 0.0}, {0.35 * r_w, 0.0}, {0.0, -0.7 * r_w}};
    for (u32 k = 0; k < 3; ++k) {
      const f64 x = stations[k][0];
      const f64 z = stations[k][1];
      const f64 design = level - bowl(x, z);
      const f64 drawn_baked = map_depth(baked, b, x, z);
      const f64 drawn_settled = plane_at(depth, x, z);
      MESSAGE(label << " station " << k << " (" << x << ", " << z << "): design " << design
                    << " m, baked " << drawn_baked << " m, settled " << drawn_settled << " m");
      CHECK_MESSAGE(std::fabs(drawn_baked - design) <= k_depth_bound_m,
                    "the fixture's premise: the baked arm's depth is not the design's");
      CHECK_MESSAGE(std::fabs(drawn_settled - design) <= k_depth_bound_m,
                    "the fixture's premise: the settled arm's depth is not the design's");
      CHECK_MESSAGE(std::fabs(drawn_settled - drawn_baked) <= k_depth_bound_m,
                    "the fixture's premise: the two arms' depths differ");
    }

    // The pictures: the baked body, the first arm's state written at rest, and the state as the
    // step left it (the copy the last step wrote, and the bed the step reads).
    shoot(device, baked, 0, 0, level, baked_shot);
    {
      constexpr gfx::BufferUsage k_usage =
          gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress;
      gfx::BufferResource planes_buffer;
      gfx::BufferResource bed_buffer;
      REQUIRE_MESSAGE(gfx::upload_buffer(device, written_planes.data(),
                                         written_planes.size() * sizeof(f32), k_usage,
                                         planes_buffer, &error),
                      error);
      REQUIRE_MESSAGE(gfx::upload_buffer(device, written_bed.data(),
                                         written_bed.size() * sizeof(f32), k_usage, bed_buffer,
                                         &error),
                      error);
      shoot(device, live, planes_buffer.address, bed_buffer.address, level, written_shot);
      gfx::destroy_buffer(device, bed_buffer);
      gfx::destroy_buffer(device, planes_buffer);
    }
    const u64 state_address = step.state_buffer(last_copy).address;
    const u64 bed_address = step.bed_buffer().address;
    shoot(device, live, state_address, bed_address, level, settled_shot);
    water.destroy();
  }
  device.destroy();
  if (!baked_shot.drawn || !settled_shot.drawn) return;

  // **What must already be true**: both draw water where the hollow is, and ground well over the
  // level is the same bytes.
  const f64 r_w = waterline_radius(level);
  u32 water_baked = 0, water_settled = 0, one_only = 0, one_only_inside = 0;
  u32 off = 0, off_changed = 0, off_worst = 0;
  for (u32 p = 0; p < k_width * k_height; ++p) {
    const bool wb = is_water(baked_shot, p);
    const bool ws = is_water(settled_shot, p);
    water_baked += wb ? 1u : 0u;
    water_settled += ws ? 1u : 0u;
    f64 q[3] = {0.0, 0.0, 0.0};
    if (wb != ws) {
      if (point_of(wb ? baked_shot : settled_shot, p, level, q)) {
        ++one_only;
        one_only_inside += std::sqrt(q[0] * q[0] + q[2] * q[2]) < r_w - k_inside_m ? 1u : 0u;
      }
      continue;
    }
    if (wb) continue;
    if (!point_of(baked_shot, p, level, q) || !(q[1] > level + k_off_band_m)) continue;
    const u32 step = code_step(baked_shot.codes, settled_shot.codes, p);
    ++off;
    off_changed += step != 0 ? 1u : 0u;
    off_worst = std::max(off_worst, step);
  }
  MESSAGE(label << ": water pixels baked " << water_baked << ", settled " << water_settled << "; "
                << one_only << " water in one arm only, " << one_only_inside
                << " of them over half a metre inside the waterline; " << off
                << " ground pixels over the level, " << off_changed << " changed, by "
                << off_worst << " codes at worst");
  CHECK(water_baked > 2000u);
  CHECK(water_settled > 2000u);
  CHECK(one_only_inside == 0u);
  CHECK(off > 2000u);
  CHECK(off_changed == 0u);

  // **Printed**: the settled arm against the baked one (the row's question with the step's own
  // still pool), and against the first arm's written state (what the step adds alone).
  print_codes("the whole, baked against settled", baked_shot, settled_shot, label);
  if (written_shot.drawn)
    print_codes("the whole, written against settled", written_shot, settled_shot, label);
}

}  // namespace

TEST_CASE("water_live still pool: an area made at its level stays at rest, against the baked "
          "body at 0.25 m (W373)") {
  step_and_compare(-k_basin_depth + 0.25, "settled 0.25 m");
}

TEST_CASE("water_live still pool: an area made at its level stays at rest, against the baked "
          "body at 0.7 m (W373)") {
  step_and_compare(-k_basin_depth + 0.7, "settled 0.7 m");
}
