// R422: a live water body's own motion, measured (docs/subsystems/water_live.md, "When the state
// is whole in a frame, for a reader"; renderer.md, "The frame's place").
//
// A live body's vertices stand at the bed plus the depth the state holds, and nothing else moves
// them, so its motion between two frames is the change of its depths. The motion pass takes last
// frame's positions from the pool's second write, which reads last frame's water through last
// frame's grid copy, and that copy names the state copy that was current after last frame's step.
// The state has two copies and every sub-step writes the other, so by the time this frame's pool
// pass runs, that copy holds this frame's state or a sub-step of it. Read, the vectors over a
// moving body are zero or a sub-step's; this case measures them.
//
// One live domain of 64 by 48 cells under one grid body: still water with a mound on it, which
// falls. Four ticks a frame through a frame step, as engine-view records them; the depths are read
// back after the frame before and after the captured one, and each cell whose surface moved far
// enough to measure is projected at both depths through the frame's own matrix. The case prints
// what it measured and fails where the pass's vector is not that one.
//
// **Not a suite's case until R422 is decided**: it is marked `doctest::skip()`, so the module's
// CTest run leaves it out, and it runs by name with `--no-skip`.

#include "water_live_test_device.h"

#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/gfx/device.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/frame_places.h>
#include <systems/renderer/frame_step.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/view_set.h>
#include <systems/water_live/live_water.h>
#include <systems/water_live/water_live.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <span>
#include <string>
#include <vector>

using namespace engine;
using namespace engine::renderer;

namespace {

constexpr u32 k_nx = 64;
constexpr u32 k_nz = 48;
constexpr f64 k_cell_m = 0.25;
constexpr f64 k_corner_x = -8.0;
constexpr f64 k_corner_z = -6.0;
constexpr u32 k_width = 640;
constexpr u32 k_height = 400;
constexpr u32 k_ticks_a_frame = 4;  // the most a frame carries (`LiveOptions`: 16 slots, 4 a tick)
constexpr u32 k_warm_frames = 3;
// A cell is compared when its surface's two places are this far apart in the picture, pixels.
constexpr f64 k_measurable_px = 0.3;
constexpr u32 k_fewest_cells = 32;
// The step's one timer zone: the name it registers is the name it records under (frame_step.h).
constexpr const char* k_zone = "water_live";

// Flat ground at y = 0 and a 16 m by 12 m grid body whose datum is that ground
// (systems/water's live_body_scene_tests.cpp has the same body over the same ground).
constexpr const char* k_scene = R"({
  "format": "engine.scene.v1",
  "name": "live-body-motion",
  "terrain": {"size": 65, "extent": 96, "seed": 1, "dune_height": 0},
  "water": [{"name": "basin", "level_m": 0.4,
             "shape": {"grid": {"corner": [-8, 0, -6], "nx": 64, "nz": 48, "cell_m": 0.25}},
             "wind_follow": false, "wave_amplitude_m": 0, "wet_m": 0, "foam_m": 0}]
})";

// Still water 0.3 m deep in a closed basin with a mound 0.4 m high and 1.25 m wide at its middle.
water_live::DomainDesc mound_domain() {
  water_live::DomainDesc d;
  d.name = "mound";
  d.live = true;
  d.grid.nx = k_nx;
  d.grid.ny = k_nz;
  d.grid.cell_m = static_cast<f32>(k_cell_m);
  const u32 cells = k_nx * k_nz;
  d.bed_m.resize(cells, 0.0);
  d.depth_m.resize(cells, 0.0);
  for (u32 j = 0; j < k_nz; ++j) {
    for (u32 i = 0; i < k_nx; ++i) {
      const f64 x = (static_cast<f64>(i) + 0.5) * k_cell_m - 0.5 * k_nx * k_cell_m;
      const f64 z = (static_cast<f64>(j) + 0.5) * k_cell_m - 0.5 * k_nz * k_cell_m;
      d.depth_m[j * k_nx + i] = 0.3 + 0.4 * std::exp(-(x * x + z * z) / (2.0 * 1.25 * 1.25));
    }
  }
  return d;
}

struct ScopedTunable {
  tunables::Tunable* tunable = nullptr;
  std::string previous;
  ScopedTunable(const char* name, const char* value) {
    tunable = tunables::find(name);
    REQUIRE_MESSAGE(tunable != nullptr, name);
    tunable->append_value(previous);
    REQUIRE(tunable->set_from_text(value));
  }
  ~ScopedTunable() {
    if (tunable != nullptr) (void)tunable->set_from_text(previous);
  }
};

// The frame step, as engine-view's `record_step` and `commit_step` (live_water_view.cpp): the
// armed ticks at the top of the recording, and the body's grid copy of the frame's place pointed
// at the state the recording leaves current.
struct LiveStep {
  water_live::LiveWater* water = nullptr;
  const GpuScene* scene = nullptr;
};

bool live_step(const FrameStepContext& context, void* user, std::string* error) {
  LiveStep& step = *static_cast<LiveStep*>(user);
  if (!step.water->record(*context.graph, context.timer, k_zone, context.slot, error))
    return false;
  const water_live::StateView view = step.water->reader(*context.graph);
  if (!step.scene->set_water_live_source(0, view.state_address, view.bed_address, context.place,
                                         water_live::StepParams{}.dry_depth_m)) {
    if (error != nullptr) *error = "the test's step found no live body";
    return false;
  }
  step.scene->set_water_live_reads(context.graph, view.state, view.bed);
  return true;
}

void live_commit(const FrameStepCommit& commit, void* user) {
  static_cast<LiveStep*>(user)->water->commit(commit.slot);
}

// Where the surface over cell (i, j)'s centre at depth `depth_m` falls in the picture, pixels,
// through `view_proj` (the frame's, its eye at the origin). False behind the camera.
bool surface_pixel(const Mat4& view_proj, const WorldPos& eye, u32 i, u32 j, f64 depth_m, f64& px,
                   f64& py) {
  const f64 x = k_corner_x + (static_cast<f64>(i) + 0.5) * k_cell_m;
  const f64 z = k_corner_z + (static_cast<f64>(j) + 0.5) * k_cell_m;
  const Vec4 point{static_cast<f32>(x - eye.x), static_cast<f32>(depth_m - eye.y),
                   static_cast<f32>(z - eye.z), 1.0f};
  const Vec4 clip = view_proj * point;
  if (!(clip.w > 0.0f)) return false;
  const f64 w = static_cast<f64>(clip.w);
  px = (static_cast<f64>(clip.x) / w * 0.5 + 0.5) * k_width;
  py = (0.5 - static_cast<f64>(clip.y) / w * 0.5) * k_height;
  return true;
}

}  // namespace

TEST_CASE("water_live motion: a live body's motion is the change of its depths (R422)" *
          doctest::skip()) {
  const test::TempDir tmp("water_live_body_motion");
  REQUIRE(tmp.ok());
  gfx::Device device;
  if (!water_live_test::open_device(device)) return;
  if (!device.features().buffer_int64_atomics) {
    MESSAGE("no 64-bit buffer atomics here: the renderer's visibility buffer needs them");
    return;
  }
  ScopedTunable inputs("renderer.reconstruction.inputs", "true");
  std::string error;
  const std::string path = tmp.file("scene.json");
  {
    std::ofstream file(path, std::ios::binary);
    file << k_scene;
  }
  SceneDesc desc;
  REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
  desc.ddc = tmp.file("ddc");
  SceneData data;
  REQUIRE_MESSAGE(load_scene(desc, data, error), error);
  RenderSettings settings;
  settings.raster = device.features().mesh_shader ? RasterMode::Hardware : RasterMode::Vertex;
  settings.shadows = ShadowMode::Off;
  ResolvedSettings resolved;
  resolve_settings(settings, device.features(), &data, resolved);
  const RenderAvailability availability = check_availability(resolved, device.features());
  if (availability != RenderAvailability::Ok) {
    MESSAGE("not drawn here: " << unavailable_reason(availability, device));
    return;
  }

  const u32 cells = k_nx * k_nz;
  std::vector<f64> before(cells), now(cells), hu(cells), hv(cells);
  CapturedFrame shot;
  Mat4 view_proj;
  FrameDesc frame;
  frame.camera.position = WorldPos{5.0, 4.0, 9.0};
  frame.camera.target = WorldPos{0.0, 0.4, 0.0};
  frame.lod_px = 0.0f;  // the finest clusters: the grid's own triangles
  water_live::LiveWater water;  // made before the renderer, so it outlives the frames that read it
  REQUIRE_MESSAGE(water.create(device, mound_domain(), water_live::LiveOptions{}, &error), error);
  u64 tick = 0;
  u64 captured_recordings = 0;
  {
    GpuScene scene;
    REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
    REQUIRE(scene.water_live_count() == 1u);
    LiveStep step;
    step.water = &water;
    step.scene = &scene;
    SceneRenderer renderer;
    SceneRenderer::Desc rd;
    rd.width = k_width;
    rd.height = k_height;
    rd.frames_in_flight = 2;
    REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), error);
    REQUIRE_MESSAGE(renderer.add_frame_step(live_step, live_commit, &step, k_zone, &error), error);
    for (u32 k = 0; k <= k_warm_frames; ++k) {
      CAPTURE(k);
      for (u32 t = 0; t < k_ticks_a_frame; ++t)
        water.owe_tick(++tick);
      water.prepare();
      frame.frame_index = k;
      frame.history_reset = k == 0;
      if (k < k_warm_frames) {
        REQUIRE_MESSAGE(renderer.render_offscreen(frame, &error), error);
      } else {
        // The state the frame before left, read back before this frame's ticks are recorded.
        REQUIRE_MESSAGE(water.step().read_state(before, hu, hv, &error), error);
        CaptureChannels channels;
        channels.motion = true;
        const u64 commits = renderer.frame_places().commits();
        REQUIRE_MESSAGE(renderer.capture(frame, channels, shot, &error), error);
        // A frame drawn again records no tick the second time, and its last frame is its own
        // first recording, over the same state: a true zero, which is not what is asked here.
        captured_recordings = renderer.frame_places().commits() - commits;
        REQUIRE_MESSAGE(captured_recordings == 1u,
                        "the fixture's premise: the captured frame was drawn more than once");
        view_proj = renderer.views()[0].view_proj_center;
      }
      // The premise of both reads: every tick owed so far is on the card.
      REQUIRE(water.committed_tick() == tick);
    }
    REQUIRE_MESSAGE(water.step().read_state(now, hu, hv, &error), error);
  }
  water.finish();
  REQUIRE(shot.motion.size() == u64{k_width} * k_height * 2u);
  MESSAGE("ticks " << tick << ", the captured frame's recordings " << captured_recordings
                   << ", sub-steps read back " << water.stats().substeps << ", overruns "
                   << water.stats().overruns << ", recordings " << water.stats().recordings);

  // The premise, asserted first: the body moved between the two frames, by the solver's own states.
  f64 largest_m = 0.0;
  u32 moved = 0;
  for (u32 c = 0; c < cells; ++c) {
    const f64 change = std::fabs(now[c] - before[c]);
    largest_m = std::max(largest_m, change);
    moved += change >= 0.002 ? 1u : 0u;
  }
  MESSAGE("the solver: " << moved << " of " << cells
                         << " cells' depths moved 2 mm or more over the frame, the most "
                         << largest_m << " m");
  REQUIRE_MESSAGE(moved >= k_fewest_cells,
                  "the fixture's premise: the body did not move between the two frames");

  u32 compared = 0;
  u32 still = 0;  // the pass's vector under a quarter of the solver's: R422's reading
  u32 off = 0;    // further from the solver's than a quarter of it and a twentieth of a pixel
  f64 sum_expected = 0.0;
  f64 sum_measured = 0.0;
  f64 worst = 0.0;
  for (u32 j = 1; j + 1 < k_nz; ++j) {
    for (u32 i = 1; i + 1 < k_nx; ++i) {
      const u32 c = j * k_nx + i;
      f64 px = 0.0, py = 0.0, qx = 0.0, qy = 0.0;
      if (!surface_pixel(view_proj, frame.camera.position, i, j, now[c], px, py)) continue;
      if (!surface_pixel(view_proj, frame.camera.position, i, j, before[c], qx, qy)) continue;
      const f64 ex = px - qx;  // from where the point was to where it is, x right and y down
      const f64 ey = py - qy;
      const f64 expected = std::hypot(ex, ey);
      if (expected < k_measurable_px) continue;
      if (px < 0.0 || py < 0.0 || px >= k_width || py >= k_height) continue;
      const u32 p = static_cast<u32>(py) * k_width + static_cast<u32>(px);
      const f64 mx = static_cast<f64>(shot.motion[p * 2]);
      const f64 my = static_cast<f64>(shot.motion[p * 2 + 1]);
      const f64 measured = std::hypot(mx, my);
      const f64 apart = std::hypot(mx - ex, my - ey);
      ++compared;
      sum_expected += expected;
      sum_measured += measured;
      worst = std::max(worst, apart);
      still += measured < 0.25 * expected ? 1u : 0u;
      off += apart > 0.25 * expected + 0.05 ? 1u : 0u;
    }
  }
  const f64 n = compared == 0 ? 1.0 : static_cast<f64>(compared);
  MESSAGE("the picture: " << compared << " cells whose surface moved " << k_measurable_px
                          << " px or more; the solver's motion a mean " << sum_expected / n
                          << " px, the pass's a mean " << sum_measured / n << " px; " << still
                          << " measured still, " << off << " off, the worst " << worst
                          << " px apart");
  REQUIRE_MESSAGE(compared >= k_fewest_cells,
                  "the fixture's premise: too few cells moved far enough in the picture");
  CHECK_MESSAGE(still == 0u, "R422: a moving live body's own motion measured still");
  CHECK_MESSAGE(off == 0u, "a live body's motion is not the change of its depths");
}
