// A traced frame's drawn-only instances by the rasterizer (roadmap R226, first stage;
// `renderer.trace.raster_drawn_only`; docs/subsystems/renderer.md, "Drawn-only instances by the
// rasterizer in a traced frame").
//
// The fixture is the caster policy's (untraced_tests.cpp): a ground and a cube whose species the
// policy leaves untraced, so under `--raster rt` the cube is in the frame's structures for the
// camera's rays alone. With the switch the cube's entries leave the structures and the mesh
// rasterizer draws them over the trace's words.
//
// **The mixed frame's definition is what is held** (drawn_only_composition.h): a pixel, the
// maximum of the trace without the drawn-only entries and the rasterizer's words for them, depth
// and ids both. The two sides are pictures of the same scene with one of its two instances stood
// behind the camera: the ground alone, traced with the switch off, and the cube alone, rasterized.
// Then, against the two pure frames of the whole scene:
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
//     arithmetics, so the mixed frame is an approximation of the traced one, and the page says so.
//
// And the structures: the mixed frame asks for exactly what the rasterized frame with traced
// shadows asks for, the cube's drawn clusters fewer than the traced frame.
//
// The alpha-tested variant is held the same way over a masked quad in alpha_mask_tests.cpp, whose
// fixture writes one.
//
// **Made to fail**: with the pass left out the cube's pixels hold the ground behind it (the cube's
// pixel count and the composition fail); with `untraced_drawn` left set the cube is built as well
// as rasterized (the structure counts fail); with the rule in cluster_mesh_drawn_only.slang dropped
// every entry is rasterized over its traced word and the ground's words stop being the trace's (the
// composition fails wherever the rasterizer's depth is the nearer by a bit).

#include "drawn_only_composition.h"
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
  // unless G269's coarser cut casts instead: renderer.sward.caster_error_m, with the casters in
  // records of their own (renderer.rt.caster_instances), and the cube's authored level it takes.
  f32 caster_error_m = 0.0f;
  bool own_records = false;
  Vec3 level_shift{};
  u32 away = k_no_id;     // this instance stands behind the camera, its pair numbers unchanged
  bool surround = false;  // three views side by side, each of the fixture's size
};

struct Run {
  CapturedFrame frame;
  u32 wanted = 0;           // every structure the frame's top level names
  bool resolved = false;    // ResolvedSettings::trace_raster_drawn_only
  bool rasterized = false;  // Stats::drawn_only: the frame drew them by the rasterizer
  u64 refused = 0;          // Stats::drawn_only_refused
  bool available = true;
  std::string why;
};

Run draw(const gfx::Device& device, const Ask& ask) {
  Run out;
  const ScopedTunable policy("renderer.flora.caster_policy", "true");
  const ScopedTunable drawn("renderer.trace.raster_drawn_only", ask.drawn_only ? "true" : "false");
  const ScopedTunable caster("renderer.sward.caster_m", std::to_string(ask.caster_m));
  const ScopedTunable coarse("renderer.sward.caster_error_m", std::to_string(ask.caster_error_m));
  const ScopedTunable own("renderer.rt.caster_instances", ask.own_records ? "true" : "false");
  SceneData data;
  std::string error;
  REQUIRE_MESSAGE(make_scene(Caster::cube, data, error, 0.0f, Vec3{}, ask.level_shift), error);
  data.sources[k_cube].species = "sward";  // the field species' policy: untraced, at rest
  const Mat4 rotation = fixture_frame();
  if (ask.away < data.instances.size()) {
    Mat4 behind = rotation;  // the camera stands at -6 and looks along +x
    behind.c[3] = Vec4{to_world(rotation, Vec3{-40.0f, 0.0f, 0.0f}), 1.0f};
    gfx::set_instance_transform(data.instances[ask.away], behind);
    update_scene_bounds(data);
  }
  RenderSettings settings;
  settings.raster = ask.raster;
  settings.shadows = ShadowMode::RayTraced;
  settings.lights = false;  // the sun alone
  if (ask.surround) settings.views = ViewLayout::Surround3;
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
  desc.width = ask.surround ? 3 * k_width : k_width;
  desc.height = k_height;
  desc.views.layout = resolved.settings.views;
  REQUIRE_MESSAGE(renderer.create(device, scene, resolved, desc, &error), error);
  FrameDesc frame;
  frame.camera.position = absolute(WorldPos::origin(), to_world(rotation, k_eye_local));
  frame.camera.target = absolute(WorldPos::origin(), to_world(rotation, k_target_local));
  frame.camera.fov_y = 0.9599310886f;
  frame.view_mode = static_cast<u32>(gfx::ResolveMode::Shadow);
  frame.frame_index = 7;  // the wave's phase, when deformed
  CaptureChannels channels;
  channels.color = true;
  channels.ids = true;
  channels.depth = true;
  // Twice: the chain's counts are read back a frame late.
  REQUIRE_MESSAGE(renderer.capture(frame, channels, out.frame, &error), error);
  REQUIRE_MESSAGE(renderer.capture(frame, channels, out.frame, &error), error);
  out.wanted = renderer.stats().rt.wanted + renderer.stats().rt.references_wanted;
  out.rasterized = renderer.stats().drawn_only;
  out.refused = renderer.stats().drawn_only_refused;
  renderer.destroy();
  scene.destroy();
  return out;
}

u32 pixel_count(const Run& r) { return r.frame.width * r.frame.height; }

u32 instance_at(const Run& r, u32 pixel) { return r.frame.ids[pixel * k_id_words]; }

u32 pixels_of(const Run& r, u32 instance) {
  u32 n = 0;
  for (u32 px = 0; px < pixel_count(r); ++px)
    n += instance_at(r, px) == instance ? 1u : 0u;
  return n;
}

u32 shadowed_ground(const Run& r) {
  u32 n = 0;
  for (u32 px = 0; px < pixel_count(r); ++px)
    n += instance_at(r, px) == k_ground && r.frame.color[px * 4] == 0 ? 1u : 0u;
  return n;
}

// The pixels whose word differs between two pictures of one size.
u32 word_differences(const Run& a, const Run& b) {
  REQUIRE(pixel_count(a) == pixel_count(b));
  u32 out = 0;
  for (u32 px = 0; px < pixel_count(a); ++px)
    out += drawn_only::same_word(a.frame, b.frame, px) ? 0u : 1u;
  return out;
}

// Two pictures of one pose, pixel by pixel: where both show `instance`, how many words differ
// (the cluster, the triangle or the depth); and how many pixels show different instances at all.
struct Held {
  u32 both = 0;       // pixels both show `instance`
  u32 unequal = 0;    // of them, the words differ
  u32 elsewhere = 0;  // pixels whose instance differs between the two
};

Held hold(const Run& a, const Run& b, u32 instance) {
  REQUIRE(pixel_count(a) == pixel_count(b));
  Held out;
  for (u32 px = 0; px < pixel_count(a); ++px) {
    if (instance_at(a, px) != instance_at(b, px)) {
      ++out.elsewhere;
      continue;
    }
    if (instance_at(a, px) != instance) continue;
    ++out.both;
    out.unequal += drawn_only::same_word(a.frame, b.frame, px) ? 0u : 1u;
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

// Off any device: which frames are traced whole under the switch.
TEST_CASE("renderer: the drawn-only switch is refused past one view and beside near casters") {
  CHECK(drawn_only_refusal(1, 0.0f, false) == nullptr);
  CHECK(drawn_only_refusal(2, 0.0f, false) != nullptr);
  CHECK(drawn_only_refusal(3, 0.0f, false) != nullptr);
  CHECK(drawn_only_refusal(1, 0.5f, false) != nullptr);
  CHECK(drawn_only_refusal(3, 0.5f, false) != nullptr);
  CHECK(drawn_only_refusal(1, 0.5f, true) == nullptr);  // the coarser cut casts, not the blades
  CHECK(drawn_only_refusal(2, 0.5f, true) != nullptr);
}

TEST_CASE("renderer: a traced frame's drawn-only instance is rasterized and leaves the chain") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  Ask whole;  // the ray path, the switch off
  Ask mix;
  mix.drawn_only = true;
  Ask hardware;
  hardware.raster = RasterMode::Hardware;
  const Run traced = draw(gpu.device, whole);
  if (!traced.available) {
    MESSAGE("rt path unavailable here: " << traced.why);
    return;
  }
  const Run mixed = draw(gpu.device, mix);
  if (!mixed.resolved) {
    MESSAGE("no mesh shaders here: the switch resolves off and the frame is the traced one");
    CHECK(word_differences(mixed, traced) == 0);
    return;
  }
  const Run raster = draw(gpu.device, hardware);
  REQUIRE(raster.available);
  CHECK(!traced.resolved);
  CHECK(!raster.resolved);
  CHECK(!traced.rasterized);
  CHECK(mixed.rasterized);
  CHECK(mixed.refused == 0);

  u32 culled_clusters = 0;
  u32 cube_clusters = 0;
  {
    SceneData data;
    std::string error;
    REQUIRE_MESSAGE(make_scene(Caster::cube, data, error), error);
    culled_clusters = cone_culled(data, cube_clusters);
  }

  // Rigid, then deformed, where the rasterizer reads the cube's positions out of the frame's pool
  // by the entry's index in the run the trace's structures were built from.
  for (const bool deform : {false, true}) {
    CAPTURE(deform);
    whole.deform = mix.deform = hardware.deform = deform;
    const Run t = deform ? draw(gpu.device, whole) : traced;
    const Run m = deform ? draw(gpu.device, mix) : mixed;
    const Run r = deform ? draw(gpu.device, hardware) : raster;
    Ask ground_alone = whole;
    ground_alone.away = k_cube;
    Ask cube_alone = hardware;
    cube_alone.away = k_ground;
    const Run without = draw(gpu.device, ground_alone);
    const Run alone = draw(gpu.device, cube_alone);
    CHECK(pixels_of(without, k_cube) == 0);
    CHECK(pixels_of(alone, k_ground) == 0);

    const u32 pixels = pixel_count(m);
    const drawn_only::Composition composed =
        drawn_only::compose(m.frame, without.frame, alone.frame);
    const Held cube = hold(m, r, k_cube);      // the rasterizer's words, both
    const Held ground = hold(m, t, k_ground);  // the trace's words, both
    MESSAGE(std::string(deform ? "deformed" : "rigid")
            << ": " << composed.rasterized << " px the rasterizer's word, " << composed.traced
            << " the trace's (" << composed.behind << " over a rasterized surface behind), "
            << composed.wrong << " neither rule's; cube " << pixels_of(t, k_cube) << " px traced, "
            << pixels_of(m, k_cube) << " mixed, " << pixels_of(r, k_cube)
            << " rasterized; mixed against the rasterized frame: " << cube.both
            << " cube pixels in both, " << cube.unequal << " unequal, " << cube.elsewhere
            << " pixels of another instance; mixed against the traced frame: " << ground.both
            << " ground pixels in both, " << ground.unequal << " unequal, " << ground.elsewhere
            << " pixels of another instance; structures wanted traced " << t.wanted << ", mixed "
            << m.wanted << ", rasterized " << r.wanted << "; the cube's clusters " << cube_clusters
            << ", " << culled_clusters << " facing away");
    // The definition, every pixel of the picture, depth and ids.
    CHECK(composed.rasterized > 1000);
    CHECK(composed.traced > 1000);
    CHECK(composed.wrong == 0);
    // The cube is drawn: with the pass left out its pixels hold the ground behind it.
    CHECK(pixels_of(m, k_cube) > 1000);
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
    CHECK(shadowed_ground(m) == 0);
    // The chain is the rasterized picture's: the cube's drawn clusters fewer than the traced frame.
    CHECK(m.wanted == r.wanted);
    if (!deform) CHECK(t.wanted - m.wanted == cube_clusters - culled_clusters);
  }
  // The mixed picture is a function of the scene: a second renderer draws the same words.
  mix.deform = false;
  const Run again = draw(gpu.device, mix);
  CHECK(word_differences(mixed, again) == 0);
}

TEST_CASE("renderer: a rasterized field casts its coarser cut as the traced one does") {
  // The switch beside G269's coarser casters (`renderer.sward.caster_m`, `caster_error_m` and
  // `renderer.rt.caster_instances`): the frame is not refused, the cube is the rasterizer's, and
  // its coarser cut stays in the structures for the lights' rays. The cube carries one authored
  // level above it, the same cube moved 1.5 m, so the shadow on the ground is that level's and
  // nothing the picture draws casts it. Held to the frame with the switch off: the same ground
  // pixels in shadow, from fewer structures, the cube's drawn clusters gone. The third draw is the
  // switch with no caster radius: no shadow, and fewer structures still. Rigid, then deformed,
  // where the casters read their own blocks of the frame's pool. Fails with the records' rule as it
  // was, which asked a caster for the bit the switch clears: the ground is lit all over.
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  for (const bool deform : {false, true}) {
    CAPTURE(deform);
    Ask ask;
    ask.deform = deform;
    ask.caster_m = 100.0f;
    ask.caster_error_m = 1.0f;
    ask.own_records = true;
    ask.level_shift = Vec3{0.0f, 0.0f, -1.5f};
    const Run off = draw(gpu.device, ask);
    if (!off.available) {
      MESSAGE("rt path unavailable here: " << off.why);
      return;
    }
    ask.drawn_only = true;
    const Run on = draw(gpu.device, ask);
    if (!on.resolved) {
      MESSAGE("no mesh shaders here: the switch resolves off");
      return;
    }
    ask.caster_m = 0.0f;
    ask.caster_error_m = 0.0f;
    const Run bare = draw(gpu.device, ask);
    u32 ground = 0;    // pixels both show the ground in
    u32 parted = 0;    // of them, in shadow in one and lit in the other
    u32 shadowed = 0;  // of them, in shadow in both
    REQUIRE(pixel_count(on) == pixel_count(off));
    for (u32 px = 0; px < pixel_count(on); ++px) {
      if (instance_at(on, px) != k_ground || instance_at(off, px) != k_ground) continue;
      const bool a = on.frame.color[px * 4] == 0;
      const bool b = off.frame.color[px * 4] == 0;
      ++ground;
      parted += a != b ? 1u : 0u;
      shadowed += a && b ? 1u : 0u;
    }
    MESSAGE(std::string(deform ? "deformed" : "rigid")
            << ": " << ground << " ground pixels in both, " << shadowed << " in shadow in both, "
            << parted << " in one alone; structures wanted " << off.wanted << " traced, "
            << on.wanted << " mixed, " << bare.wanted << " mixed with no casters; cube "
            << pixels_of(on, k_cube) << " px; frames refused " << on.refused);
    CHECK(!off.rasterized);
    CHECK(on.rasterized);
    CHECK(on.refused == 0);
    CHECK(bare.rasterized);
    CHECK(pixels_of(on, k_cube) > 1000);
    CHECK(shadowed > 200);
    CHECK(parted == 0);
    CHECK(shadowed_ground(bare) == 0);
    CHECK(on.wanted < off.wanted);
    CHECK(on.wanted > bare.wanted);
  }
}

TEST_CASE("renderer: a frame refused the drawn-only switch is the traced frame, and counted") {
  // Two refusals. `renderer.sward.caster_m` makes a blade near the eye a caster through its drawn
  // structure (tlas_references.slang), so the frame keeps every untraced instance in its
  // structures; and a frame of three views is traced whole until a case holds the pass over them.
  // Either draws nothing with the rasterizer: word for word the frame with the switch off. The
  // radius is refused as well with G269's error set and the casters sharing their instances'
  // records (`coarse_alone`), where the coarser cut never stands and the drawn blades cast.
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  for (u32 arm = 0; arm < 3; ++arm) {
    const bool surround = arm == 1;
    const bool coarse_alone = arm == 2;
    CAPTURE(surround);
    CAPTURE(coarse_alone);
    Ask ask;
    ask.surround = surround;
    ask.caster_m = surround ? 0.0f : 50.0f;
    ask.caster_error_m = coarse_alone ? 1.0f : 0.0f;
    const Run off = draw(gpu.device, ask);
    if (!off.available) {
      MESSAGE("rt path unavailable here: " << off.why);
      return;
    }
    ask.drawn_only = true;
    const Run on = draw(gpu.device, ask);
    MESSAGE(std::string(surround       ? "three views: "
                        : coarse_alone ? "the error without its records: "
                                       : "under the caster radius: ")
            << word_differences(on, off) << " words differ, wanted " << on.wanted << " / "
            << off.wanted << ", shadowed ground " << shadowed_ground(on) << " / "
            << shadowed_ground(off) << ", frames refused " << on.refused);
    CHECK(pixels_of(on, k_cube) > 1000);
    CHECK(word_differences(on, off) == 0);
    CHECK(on.wanted == off.wanted);
    CHECK(shadowed_ground(on) == shadowed_ground(off));
    CHECK(!on.rasterized);
    CHECK(off.refused == 0);
    if (on.resolved) CHECK(on.refused >= 2);  // both captures' frames
  }
}
