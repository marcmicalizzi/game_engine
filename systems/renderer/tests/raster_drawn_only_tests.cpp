// A traced frame's drawn-only instances by the rasterizer (roadmap R226, first stage;
// `renderer.trace.raster_drawn_only`; docs/subsystems/renderer.md, "Drawn-only instances by the
// rasterizer in a traced frame").
//
// The fixture is the caster policy's (untraced_tests.cpp): a ground and a cube whose species the
// policy leaves untraced, so under `--raster rt` the cube is in the frame's structures for the
// camera's rays alone. With the switch the cube's entries leave the structures and the mesh
// rasterizer draws them over the trace's words. Three pictures of one pose are held against each
// other — the fully traced frame (the switch off), the mixed frame (on) and the hardware
// rasterizer's with traced shadows — and what must hold is stated by which writer wrote a pixel:
//
//   * where the mixed frame and the rasterized frame both show the cube, the words are equal: the
//     two were written by the same arithmetic over the same entries;
//   * where the mixed frame and the traced frame both show the ground, the words are equal: the
//     same ray met the same triangle;
//   * the pixels where the frames disagree about which instance is in front are the cube's
//     silhouette and its contact with the ground, where the rasterizer's depth meets the ray's.
//     They are counted, printed, and held to the bound the ray path's own comparison with the
//     rasterizer has always had (domain/gfx's "ray query: primary visibility matches the
//     rasterized LOD cut": one pixel in 200), never to zero: the two depths come from two
//     arithmetics, and the page says so.
//
// And the structures: the mixed frame asks for exactly what the rasterized frame with traced
// shadows asks for, the cube's drawn clusters fewer than the traced frame.
//
// **Made to fail**: with the pass left out the cube's pixels hold the ground behind it (the cube's
// pixel count fails); with `untraced_drawn` left set the cube is built as well as rasterized (the
// structure counts fail); with the rule in cluster_mesh_drawn_only.slang dropped every entry is
// rasterized over its traced word and the ground's words stop being the trace's (the second
// equality fails wherever the two depths differ by a bit).

#include "shadow_fixture.h"

#include <domain/gfx/device.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>

#include <string>

using namespace engine;
using namespace engine::renderer;
using namespace engine::renderer::shadow_fixture;

namespace {

constexpr u32 k_cube = 1;  // the fixture's caster: the drawn-only instance

// A tunable set from text for a scope, put back after it.
struct ScopedTunable {
  tunables::Tunable* tunable = nullptr;
  std::string previous;
  ScopedTunable(const char* name, const std::string& value) {
    tunable = tunables::find(name);
    REQUIRE(tunable != nullptr);
    tunable->append_value(previous);
    REQUIRE(tunable->set_from_text(value));
  }
  ~ScopedTunable() {
    if (tunable != nullptr) (void)tunable->set_from_text(previous);
  }
};

struct Ask {
  RasterMode raster = RasterMode::RayTrace;
  bool drawn_only = false;  // renderer.trace.raster_drawn_only
  bool deform = false;      // every instance read out of the deformed-vertex pool
  f32 caster_m = 0.0f;      // renderer.sward.caster_m: above 0 the switch is refused for the frame
};

struct Run {
  CapturedFrame frame;
  u32 wanted = 0;         // every structure the frame's top level names
  bool resolved = false;  // ResolvedSettings::trace_raster_drawn_only
  bool available = true;
  std::string why;
};

Run draw(const gfx::Device& device, const Ask& ask) {
  Run out;
  const ScopedTunable policy("renderer.flora.caster_policy", "true");
  const ScopedTunable drawn("renderer.trace.raster_drawn_only", ask.drawn_only ? "true" : "false");
  const ScopedTunable caster("renderer.sward.caster_m", std::to_string(ask.caster_m));
  SceneData data;
  std::string error;
  REQUIRE_MESSAGE(make_scene(Caster::cube, data, error), error);
  data.sources[k_cube].species = "sward";  // the field species' policy: untraced, at rest
  RenderSettings settings;
  settings.raster = ask.raster;
  settings.shadows = ShadowMode::RayTraced;
  settings.lights = false;  // the sun alone
  if (ask.deform) {
    settings.deform = true;
    settings.deform_kind = gfx::k_deform_wave;
    settings.deform_amplitude = 0.02f;
  }
  ResolvedSettings resolved;
  resolve_settings(settings, device.features(), &data, resolved);
  out.resolved = resolved.trace_raster_drawn_only;
  const RenderAvailability availability = check_availability(resolved, device.features());
  if (availability != RenderAvailability::Ok) {
    out.available = false;
    out.why = unavailable_reason(availability, device);
    return out;
  }
  GpuScene scene;
  REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
  REQUIRE(scene.flora_stats().untraced == 1);
  SceneRenderer renderer;
  SceneRenderer::Desc desc;
  desc.width = k_width;
  desc.height = k_height;
  REQUIRE_MESSAGE(renderer.create(device, scene, resolved, desc, &error), error);
  const Mat4 rotation = fixture_frame();
  FrameDesc frame;
  frame.camera.position = absolute(WorldPos::origin(), to_world(rotation, k_eye_local));
  frame.camera.target = absolute(WorldPos::origin(), to_world(rotation, k_target_local));
  frame.camera.fov_y = 0.9599310886f;
  frame.view_mode = static_cast<u32>(gfx::ResolveMode::Shadow);
  frame.frame_index = 7;  // the wave's phase, when deformed
  CaptureChannels channels;
  channels.color = true;
  channels.ids = true;
  // Twice: the chain's counts are read back a frame late.
  REQUIRE_MESSAGE(renderer.capture(frame, channels, out.frame, &error), error);
  REQUIRE_MESSAGE(renderer.capture(frame, channels, out.frame, &error), error);
  out.wanted = renderer.stats().rt.wanted + renderer.stats().rt.references_wanted;
  renderer.destroy();
  scene.destroy();
  return out;
}

u32 instance_at(const Run& r, u32 pixel) { return r.frame.ids[u64{pixel} * k_id_words]; }

u32 pixels_of(const Run& r, u32 instance) {
  u32 n = 0;
  for (u32 px = 0; px < k_width * k_height; ++px)
    n += instance_at(r, px) == instance ? 1u : 0u;
  return n;
}

u32 shadowed_ground(const Run& r) {
  u32 n = 0;
  for (u32 px = 0; px < k_width * k_height; ++px)
    n += instance_at(r, px) == k_ground && r.frame.color[u64{px} * 4] == 0 ? 1u : 0u;
  return n;
}

u32 id_differences(const Run& a, const Run& b) {
  u32 out = 0;
  for (u32 w = 0; w < a.frame.ids.size() && w < b.frame.ids.size(); ++w)
    out += a.frame.ids[w] != b.frame.ids[w] ? 1u : 0u;
  return out + (a.frame.ids.size() != b.frame.ids.size() ? 1u : 0u);
}

// Two pictures of one pose, pixel by pixel: where both show `instance`, how many differ in the
// cluster or the triangle; and how many pixels show different instances at all.
struct Held {
  u32 both = 0;       // pixels both show `instance`
  u32 unequal = 0;    // of them, the id words differ
  u32 elsewhere = 0;  // pixels whose instance differs between the two
};

Held hold(const Run& a, const Run& b, u32 instance) {
  Held out;
  for (u32 px = 0; px < k_width * k_height; ++px) {
    const u32* x = &a.frame.ids[u64{px} * k_id_words];
    const u32* y = &b.frame.ids[u64{px} * k_id_words];
    if (x[0] != y[0]) {
      ++out.elsewhere;
      continue;
    }
    if (x[0] != instance) continue;
    ++out.both;
    out.unequal += x[1] != y[1] || x[2] != y[2] ? 1u : 0u;
  }
  return out;
}

}  // namespace

// Off any device: the switch is the ray path's and the mesh rasterizer's.
TEST_CASE("renderer: the drawn-only switch resolves on the ray path of a mesh-shader device") {
  gfx::DeviceFeatures mesh;
  mesh.mesh_shader = true;
  const gfx::DeviceFeatures none{};
  RenderSettings traced;
  traced.raster = RasterMode::RayTrace;
  RenderSettings rasterized;
  rasterized.raster = RasterMode::Hardware;
  ResolvedSettings resolved;
  {
    resolve_settings(traced, mesh, nullptr, resolved);  // the default: off
    CHECK(!resolved.trace_raster_drawn_only);
  }
  const ScopedTunable on("renderer.trace.raster_drawn_only", "true");
  resolve_settings(traced, mesh, nullptr, resolved);
  CHECK(resolved.ray_path);
  CHECK(resolved.trace_raster_drawn_only);
  resolve_settings(traced, none, nullptr, resolved);  // no mesh shaders: nothing to draw them with
  CHECK(!resolved.trace_raster_drawn_only);
  resolve_settings(rasterized, mesh, nullptr, resolved);  // a rasterized picture has no trace
  CHECK(!resolved.trace_raster_drawn_only);
}

TEST_CASE("renderer: a traced frame's drawn-only instance is rasterized and leaves the chain") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const Run traced = draw(gpu.device, Ask{RasterMode::RayTrace, false});
  if (!traced.available) {
    MESSAGE("rt path unavailable here: " << traced.why);
    return;
  }
  const Run mixed = draw(gpu.device, Ask{RasterMode::RayTrace, true});
  if (!mixed.resolved) {
    MESSAGE("no mesh shaders here: the switch resolves off and the frame is the traced one");
    CHECK(id_differences(mixed, traced) == 0);
    return;
  }
  const Run raster = draw(gpu.device, Ask{RasterMode::Hardware, false});
  REQUIRE(raster.available);
  CHECK(!traced.resolved);
  CHECK(!raster.resolved);

  u32 culled_clusters = 0;
  u32 cube_clusters = 0;
  {
    SceneData data;
    std::string error;
    REQUIRE_MESSAGE(make_scene(Caster::cube, data, error), error);
    culled_clusters = cone_culled(data, cube_clusters);
  }
  const u32 pixels = k_width * k_height;
  const Held cube = hold(mixed, raster, k_cube);     // the rasterizer's words, both
  const Held ground = hold(mixed, traced, k_ground);  // the trace's words, both
  MESSAGE("cube " << pixels_of(traced, k_cube) << " px traced, " << pixels_of(mixed, k_cube)
                  << " mixed, " << pixels_of(raster, k_cube) << " rasterized; mixed against the "
                  << "rasterized frame: " << cube.both << " cube pixels in both, " << cube.unequal
                  << " unequal, " << cube.elsewhere << " pixels of another instance; mixed "
                  << "against the traced frame: " << ground.both << " ground pixels in both, "
                  << ground.unequal << " unequal, " << ground.elsewhere
                  << " pixels of another instance; structures wanted traced " << traced.wanted
                  << ", mixed " << mixed.wanted << ", rasterized " << raster.wanted
                  << "; the cube's clusters " << cube_clusters << ", " << culled_clusters
                  << " facing away");
  // The cube is drawn: with the pass left out its pixels hold the ground behind it.
  CHECK(pixels_of(mixed, k_cube) > 1000);
  // The same writer, the same words.
  CHECK(cube.both > 1000);
  CHECK(cube.unequal == 0);
  CHECK(ground.both > 1000);
  CHECK(ground.unequal == 0);
  // Which instance is in front differs only where the rasterizer's depth meets the ray's: the
  // cube's silhouette and its contact with the ground. One pixel in 200, the bound the ray path's
  // comparison with the rasterizer holds (rt_tests.cpp); a count past it is a finding to report,
  // never a bound to widen.
  CHECK(cube.elsewhere * 200 <= pixels);
  CHECK(ground.elsewhere * 200 <= pixels);
  // No light's ray meets the cube: it is in no structure of the frame.
  CHECK(shadowed_ground(mixed) == 0);
  // The chain is the rasterized picture's: the cube's drawn clusters fewer than the traced frame.
  CHECK(mixed.wanted == raster.wanted);
  CHECK(traced.wanted - mixed.wanted == cube_clusters - culled_clusters);
  // The mixed picture is a function of the scene: a second renderer draws the same words.
  const Run again = draw(gpu.device, Ask{RasterMode::RayTrace, true});
  CHECK(id_differences(mixed, again) == 0);

  // Deformed: the rasterizer reads the cube's positions out of the frame's pool, by the entry's
  // index in the run the trace's structures were built from.
  const Run traced_wave = draw(gpu.device, Ask{RasterMode::RayTrace, false, true});
  const Run mixed_wave = draw(gpu.device, Ask{RasterMode::RayTrace, true, true});
  const Run raster_wave = draw(gpu.device, Ask{RasterMode::Hardware, false, true});
  const Held cube_wave = hold(mixed_wave, raster_wave, k_cube);
  const Held ground_wave = hold(mixed_wave, traced_wave, k_ground);
  MESSAGE("deformed: cube " << pixels_of(mixed_wave, k_cube) << " px mixed, " << cube_wave.both
                            << " in both, " << cube_wave.unequal << " unequal, "
                            << cube_wave.elsewhere << " elsewhere; ground " << ground_wave.both
                            << " in both, " << ground_wave.unequal << " unequal, "
                            << ground_wave.elsewhere << " elsewhere; wanted "
                            << traced_wave.wanted << " / " << mixed_wave.wanted << " / "
                            << raster_wave.wanted);
  CHECK(pixels_of(mixed_wave, k_cube) > 1000);
  CHECK(cube_wave.unequal == 0);
  CHECK(ground_wave.unequal == 0);
  CHECK(cube_wave.elsewhere * 200 <= pixels);
  CHECK(ground_wave.elsewhere * 200 <= pixels);
  CHECK(shadowed_ground(mixed_wave) == 0);
  CHECK(mixed_wave.wanted == raster_wave.wanted);
}

TEST_CASE("renderer: a frame under the sward's caster radius is traced whole under the switch") {
  // `renderer.sward.caster_m` makes a blade near the eye a caster through its drawn structure
  // (tlas_references.slang), so the frame keeps every untraced instance in its structures and
  // draws nothing with the rasterizer: word for word the frame with the switch off.
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const Run off = draw(gpu.device, Ask{RasterMode::RayTrace, false, false, 50.0f});
  if (!off.available) {
    MESSAGE("rt path unavailable here: " << off.why);
    return;
  }
  const Run on = draw(gpu.device, Ask{RasterMode::RayTrace, true, false, 50.0f});
  MESSAGE("under the caster radius: " << id_differences(on, off) << " id words differ, wanted "
                                      << on.wanted << " / " << off.wanted << ", shadowed ground "
                                      << shadowed_ground(on) << " / " << shadowed_ground(off));
  CHECK(pixels_of(on, k_cube) > 1000);
  CHECK(id_differences(on, off) == 0);
  CHECK(on.wanted == off.wanted);
  CHECK(shadowed_ground(on) == shadowed_ground(off));
}
