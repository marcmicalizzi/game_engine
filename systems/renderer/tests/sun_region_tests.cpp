// The sun's masks by region and by distance (docs/subsystems/renderer.md, "The sun's masks by
// region and by distance"; roadmap R139). A ground at y = 0 and a masked leaf card lying flat a
// metre above it (the checker of alpha_mask_tests.cpp, half of it kept), lit by the renderer's sun
// under traced shadows:
//
// - The thresholds: `gfx::sun_solid_distance` is the penumbra rule's arithmetic, and the
//   measurement switch steps none, sides, far, both eight frames at a time.
// - Past the distance a receiver under the card casts the solid card's shadow; nearer than it, the
//   mask's — so the ground splits by distance in one frame, and a distance past every receiver is
//   the frame as set, byte for byte. (With the micromaps off: the drawn card then has none.)
// - With the micromaps on, as they are by default, the rule turns nothing solid that has one: an
//   opaque ray flag does not undo a micromap's transparent micro-triangles, and the two-state
//   answer still decides the unknown ones, so the card's shadow is the frame as set's.
// - The sides: with the side columns solid outright, the full-rate band is the frame as set to the
//   byte, and every pixel that moved is a side pixel the solid card's shadow and the mask's
//   disagree on — on a square frame, which has no half-rate columns, in the sides' own outer
//   thirds, and on a 3:1 frame with R126's half pass in exactly its columns.
//
// The frames are lit by the sun alone (shoot): the rule is the sun's, and the stand-in's point
// lights cast their own shadows through the mask.

#include "masked_card_scene.h"
#include "test_device.h"

#include <core/math/math.h>
#include <domain/gfx/device.h>
#include <domain/gfx/visibility_resolve.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <cmath>
#include <cstring>
#include <filesystem>
#include <map>
#include <string>

using namespace engine;
using namespace engine::renderer;

namespace {

constexpr u32 k_height = 128;
constexpr f32 k_fov = 0.9599310886f;  // Camera's default, radians(55)

struct Fixture {
  test::TempDir tmp{"sun_region"};
  std::string masked;
  std::string opaque;
  Fixture() {
    const std::filesystem::path dir(tmp.path());
    REQUIRE(renderer_test::write_mask_image(dir));
    REQUIRE(renderer_test::write_card_scene(dir, "masked.gltf", "MASK"));
    REQUIRE(renderer_test::write_card_scene(dir, "opaque.gltf", "OPAQUE"));
    masked = (dir / "masked.gltf").string();
    opaque = (dir / "opaque.gltf").string();
  }
};

struct TunableScope {
  TunableScope(const char* set, const char* restore) : restore_(restore) {
    REQUIRE(tunables::apply_overrides(set));
  }
  ~TunableScope() { (void)tunables::apply_overrides(restore_); }
  TunableScope(const TunableScope&) = delete;
  TunableScope& operator=(const TunableScope&) = delete;
  const char* restore_;
};

struct Shot {
  CapturedFrame frame;
  std::string skip;
  bool baked = false;  // the scene baked opacity micromaps
};

// One shaded frame of `mesh` under traced shadows, `width` x 128, from the side the shadow falls
// on (the sun is up and towards +x +z), so the card hides the ground away from its shadow.
Shot shoot(const std::string& mesh, u32 width) {
  Shot out;
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    out.skip = "device unavailable: " + error;
    return out;
  }
  RenderSettings settings;
  settings.raster = RasterMode::Hardware;
  settings.shadows = ShadowMode::RayTraced;
  settings.view_mode = static_cast<u32>(gfx::ResolveMode::Shaded);
  // The sun alone, which is the one ray the rule is about. The stand-in's two point lights trace
  // their own shadows through the mask, which the rule leaves alone: on the first GPU run they
  // were the 335 ground pixels the far rule "differed" on from the solid card, sun-shadowed in
  // both frames but a green of 181-184 under the mask's point-light flecks against 176 under the
  // solid card, across the classes' midpoint.
  settings.lights = false;
  SceneData data;
  GpuScene scene;
  SceneRenderer renderer;
  SceneDesc desc;
  desc.meshes.push_back(mesh);
  desc.cache = false;
  REQUIRE_MESSAGE(load_scene(desc, data, error), "scene: " << error);
  ResolvedSettings resolved;
  resolve_settings(settings, device.features(), &data, resolved);
  if (check_availability(resolved, device.features()) != RenderAvailability::Ok ||
      !resolved.shadows || resolved.vertex_path) {
    out.skip = "no mesh shaders or ray-traced shadows on this device";
    device.destroy();
    return out;
  }
  REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), "gpu scene: " << error);
  SceneRenderer::Desc rd;
  rd.width = width;
  rd.height = k_height;
  REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), "renderer: " << error);
  out.baked = scene.micromap_tables_address() != 0;
  FrameDesc frame;
  frame.camera.position = absolute(WorldPos::origin(), Vec3{-2.5f, 4.0f, -2.5f});
  frame.camera.target = absolute(WorldPos::origin(), Vec3{-0.4f, 0.0f, -0.4f});
  frame.camera.fov_y = k_fov;
  frame.view_mode = settings.view_mode;
  CaptureChannels channels;
  channels.ids = true;
  channels.depth = true;
  REQUIRE_MESSAGE(renderer.capture(frame, channels, out.frame, &error), error);
  renderer.destroy();
  scene.destroy();
  device.destroy();
  return out;
}

bool covered(const CapturedFrame& f, u32 p) { return f.depth[p] != 0.0f; }

// Per pixel: 0 not ground, 1 lit, 2 shadowed. The ground is the cluster covering the most pixels,
// and a pixel of it is shadowed where its green is below the midpoint of its darkest and brightest.
Vector<u8> shadow_classes(const CapturedFrame& f) {
  const u32 n = f.width * f.height;
  Vector<u8> classes;
  classes.assign(n, u8{0});
  std::map<u32, u32> counts;
  for (u32 p = 0; p < n; ++p)
    if (covered(f, p)) ++counts[f.ids[p * k_id_words + 1]];
  u32 ground = 0;
  u32 most = 0;
  for (const auto& [cluster, count] : counts) {
    if (count > most) {
      most = count;
      ground = cluster;
    }
  }
  u8 lo = 255;
  u8 hi = 0;
  for (u32 p = 0; p < n; ++p) {
    if (!covered(f, p) || f.ids[p * k_id_words + 1] != ground) continue;
    const u8 g = f.color[p * 4 + 1];
    lo = g < lo ? g : lo;
    hi = g > hi ? g : hi;
  }
  const u32 mid = (static_cast<u32>(lo) + hi) / 2;
  for (u32 p = 0; p < n; ++p) {
    if (!covered(f, p) || f.ids[p * k_id_words + 1] != ground) continue;
    classes[p] = f.color[p * 4 + 1] < mid ? 2 : 1;
  }
  return classes;
}

bool same_pixel(const CapturedFrame& a, const CapturedFrame& b, u32 p) {
  return std::memcmp(&a.color[p * 4], &b.color[p * 4], 4) == 0;
}

}  // namespace

TEST_CASE("sun region: the distance is the pixel's footprint over the sun's penumbrae") {
  // The sun's disc: twice the solar radius over an astronomical unit.
  CHECK(static_cast<f64>(gfx::k_sun_angular_diameter) ==
        doctest::Approx(2.0 * 6.957e8 / 1.495978707e11).epsilon(1e-3));
  // 2160 rows at 55 degrees: 2075 pixels a radian. Under a ten-metre canopy a pixel covers one
  // penumbra (9.3 cm) at 193 m.
  const f32 proj = 2160.0f * 0.5f / std::tan(0.5f * k_fov);
  const f64 one = static_cast<f64>(gfx::sun_solid_distance(1.0f, 10.0f, proj));
  CHECK(one == doctest::Approx(193.0).epsilon(0.005));
  CHECK(static_cast<f64>(gfx::sun_solid_distance(2.0f, 10.0f, proj)) == doctest::Approx(2.0 * one));
  // Off: a factor, a height or a projection of 0.
  CHECK(gfx::sun_solid_distance(0.0f, 10.0f, proj) == 0.0f);
  CHECK(gfx::sun_solid_distance(1.0f, 0.0f, proj) == 0.0f);
  CHECK(gfx::sun_solid_distance(1.0f, 10.0f, 0.0f) == 0.0f);
}

TEST_CASE(
    "sun region: the measurement switch steps none, sides, far, both eight frames at a time") {
  TunableScope far("renderer.shadow.solid_far=2", "renderer.shadow.solid_far=0");
  TunableScope sides("renderer.shadow.solid_sides=40", "renderer.shadow.solid_sides=-1");
  {
    // As set: both, as the tunables say.
    const SunRegionRule set = sun_region_rule(0);
    CHECK(set.far_factor == 2.0f);
    CHECK(set.side_m == 40.0f);
    CHECK(set.canopy_m == 10.0f);
  }
  TunableScope cycle("renderer.shadow.region_rule=cycle", "renderer.shadow.region_rule=as_set");
  const struct {
    u64 frame;
    bool far;
    bool sides;
  } expect[] = {{0, false, false}, {7, false, false}, {8, false, true},  {16, true, false},
                {24, true, true},  {31, true, true},  {32, false, false}};
  for (const auto& e : expect) {
    const SunRegionRule r = sun_region_rule(e.frame);
    CHECK_MESSAGE((r.far_factor > 0.0f) == e.far, "frame " << e.frame);
    CHECK_MESSAGE((r.side_m >= 0.0f) == e.sides, "frame " << e.frame);
  }
}

// Past the distance a receiver under the card casts the solid card's shadow, nearer it the
// mask's. The micromaps are off here, so the drawn card's triangles have none and the rule is
// what decides them; the canopy is the card's own metre.
TEST_CASE(
    "sun region: a receiver past the distance casts the solid shadow, a near one the mask's") {
  Fixture fx;
  TunableScope micromaps("renderer.shadow.micromaps=false", "renderer.shadow.micromaps=true");
  TunableScope canopy("renderer.shadow.canopy_m=1", "renderer.shadow.canopy_m=10");
  const Shot solid = shoot(fx.opaque, k_height);
  if (!solid.skip.empty()) {
    MESSAGE("skipped: " << solid.skip);
    return;
  }
  const Shot as_set = shoot(fx.masked, k_height);
  REQUIRE(as_set.skip.empty());
  // 128 rows at 55 degrees are 122.9 pixels a radian, so a factor f under the 1 m canopy is a
  // distance of 1.143 f metres: 1,000 is past every receiver, 0.01 short of them all, and 4.3 is
  // the ground's middle (the camera is 3.2 to 8 m from it).
  Shot never;
  Shot always;
  Shot split;
  {
    TunableScope f("renderer.shadow.solid_far=1000", "renderer.shadow.solid_far=0");
    never = shoot(fx.masked, k_height);
  }
  {
    TunableScope f("renderer.shadow.solid_far=0.01", "renderer.shadow.solid_far=0");
    always = shoot(fx.masked, k_height);
  }
  {
    TunableScope f("renderer.shadow.solid_far=4.3", "renderer.shadow.solid_far=0");
    split = shoot(fx.masked, k_height);
  }
  // Past every receiver: the frame as set, byte for byte.
  CHECK(never.frame.color == as_set.frame.color);
  const Vector<u8> full = shadow_classes(solid.frame);
  const Vector<u8> mask = shadow_classes(as_set.frame);
  const Vector<u8> forced = shadow_classes(always.frame);
  const Vector<u8> halves = shadow_classes(split.frame);
  u32 shared = 0;
  u32 differ = 0;
  u32 closed = 0;
  for (u32 p = 0; p < k_height * k_height; ++p) {
    if (full[p] == 0 || forced[p] == 0) continue;
    ++shared;
    if (full[p] != forced[p]) ++differ;
    if (mask[p] == 1 && forced[p] == 2) ++closed;
  }
  MESSAGE(shared << " ground pixels: " << differ << " differ from the solid card's shadow, "
                 << closed << " of the mask's sunflecks closed");
  CHECK(shared > 4000);
  CHECK(differ == 0);
  CHECK(closed > 200);
  // In the middle: where the mask and the solid card disagree, the near pixels keep the mask's
  // answer and the far ones take the solid card's, and the far ones lie deeper (reversed depth: a
  // smaller value is farther).
  u32 took_mask = 0;
  u32 took_solid = 0;
  u32 other = 0;
  f64 depth_mask = 0.0;
  f64 depth_solid = 0.0;
  for (u32 p = 0; p < k_height * k_height; ++p) {
    if (mask[p] == 0 || forced[p] == 0 || halves[p] == 0 || mask[p] == forced[p]) continue;
    if (halves[p] == mask[p]) {
      ++took_mask;
      depth_mask += static_cast<f64>(split.frame.depth[p]);
    } else if (halves[p] == forced[p]) {
      ++took_solid;
      depth_solid += static_cast<f64>(split.frame.depth[p]);
    } else {
      ++other;
    }
  }
  MESSAGE("split: " << took_mask << " near pixels keep the mask's answer, " << took_solid
                    << " far ones take the solid card's");
  CHECK(other == 0);
  REQUIRE(took_mask > 20);
  REQUIRE(took_solid > 20);
  CHECK(depth_solid / took_solid < depth_mask / took_mask);
}

// With the micromaps on, as by default, the drawn card's triangles carry one: the opaque flag does
// not undo its transparent micro-triangles and the two-state answer still decides its unknown
// ones, so the rule leaves the card's shadow exactly as set (renderer.md, "Opacity micromaps":
// the specification culls a transparent micro-triangle before the ray's flags apply).
TEST_CASE("sun region: a card with a micromap keeps the frame as set's shadow under the rule") {
  Fixture fx;
  TunableScope micromaps("renderer.shadow.micromaps=true", "renderer.shadow.micromaps=true");
  const Shot as_set = shoot(fx.masked, k_height);
  if (!as_set.skip.empty()) {
    MESSAGE("skipped: " << as_set.skip);
    return;
  }
  Shot always;
  {
    TunableScope f("renderer.shadow.solid_far=0.01", "renderer.shadow.solid_far=0");
    always = shoot(fx.masked, k_height);
  }
  REQUIRE(always.skip.empty());
  if (!as_set.baked) {
    MESSAGE("skipped: no opacity micromaps on this device");
    return;
  }
  u32 moved = 0;
  for (u32 p = 0; p < k_height * k_height; ++p)
    moved += same_pixel(as_set.frame, always.frame, p) ? 0u : 1u;
  MESSAGE(moved << " pixels moved with every ray past the distance and the micromaps on");
  CHECK(moved == 0);
  // The witness: the same rule with the micromaps off closes the mask's holes.
  TunableScope off("renderer.shadow.micromaps=false", "renderer.shadow.micromaps=true");
  const Shot plain = shoot(fx.masked, k_height);
  Shot plain_always;
  {
    TunableScope f("renderer.shadow.solid_far=0.01", "renderer.shadow.solid_far=0");
    plain_always = shoot(fx.masked, k_height);
  }
  u32 plain_moved = 0;
  for (u32 p = 0; p < k_height * k_height; ++p)
    plain_moved += same_pixel(plain.frame, plain_always.frame, p) ? 0u : 1u;
  MESSAGE(plain_moved << " moved by the same rule with the micromaps off");
  CHECK(plain_moved > 200);
}

namespace {

// The sides solid outright in a `width` x 128 frame whose sides are `sides_share` of its width at
// each edge: the full-rate band is the frame as set to the byte, and every pixel that moved is a
// side pixel where the solid card's shadow and the mask's disagree.
void check_sides(const Fixture& fx, u32 width, f32 sides_share, const char* what) {
  const Shot solid = shoot(fx.opaque, width);
  if (!solid.skip.empty()) {
    MESSAGE("skipped: " << solid.skip);
    return;
  }
  const Shot as_set = shoot(fx.masked, width);
  Shot sides;
  {
    TunableScope s("renderer.shadow.solid_sides=0", "renderer.shadow.solid_sides=-1");
    sides = shoot(fx.masked, width);
  }
  REQUIRE(as_set.skip.empty());
  REQUIRE(sides.skip.empty());
  // The renderer's window for a single view, cut as the half pass cuts it.
  const gfx::HalfRateWindow window =
      gfx::half_rate_window(sides_share, false, width, 0, width, width);
  REQUIRE(window.x0 > 0);
  REQUIRE(window.x1 < width);
  const Vector<u8> full = shadow_classes(solid.frame);
  const Vector<u8> mask = shadow_classes(as_set.frame);
  u32 centre_moved = 0;
  u32 side_moved = 0;
  u32 side_moved_unexplained = 0;
  u32 side_could = 0;
  for (u32 y = 0; y < k_height; ++y) {
    for (u32 x = 0; x < width; ++x) {
      const u32 p = y * width + x;
      const bool moved = !same_pixel(as_set.frame, sides.frame, p);
      if (x >= window.x0 && x < window.x1) {
        centre_moved += moved ? 1u : 0u;
        continue;
      }
      const bool could = full[p] != 0 && mask[p] != 0 && full[p] != mask[p];
      side_could += could ? 1u : 0u;
      if (!moved) continue;
      ++side_moved;
      // A pixel the class count cannot see (the card itself, its self-shadow, a ground pixel the
      // solid card hides) still moved only if its own sun ray met the card.
      if (!could && full[p] != 0 && mask[p] != 0) ++side_moved_unexplained;
    }
  }
  MESSAGE(std::string(what) << ": columns [" << window.x0 << ", " << window.x1 << ") full rate; "
                            << side_moved << " side pixels moved of " << side_could
                            << " the solid shadow differs on; the centre " << centre_moved);
  CHECK(side_could > 0);  // the fixture puts the card's shadow in the sides
  CHECK(centre_moved == 0);
  CHECK(side_moved > 0);
  CHECK(side_moved_unexplained == 0);
}

}  // namespace

// The sides on their own: a square frame has no half-rate columns (R126's default leaves a frame
// no wider than 2.5:1 at full rate), so `renderer.shadow.solid_sides` takes its own share, the
// outer thirds (`gfx::k_sun_solid_sides_share`) — the rule does not wait for another tunable.
TEST_CASE("sun region: the sides solid outright take their own thirds without the half pass") {
  Fixture fx;
  TunableScope micromaps("renderer.shadow.micromaps=false", "renderer.shadow.micromaps=true");
  check_sides(fx, k_height, gfx::k_sun_solid_sides_share, "own thirds");
}

// The sides with the half pass: where R126's half-rate columns exist, the rule's sides are exactly
// those columns. A 3:1 frame with the half-rate sides at 0.45 leaves a narrow full-rate band, so
// the card's shadow, near the frame's middle, reaches both.
TEST_CASE("sun region: the sides solid outright are the half pass's columns where it has any") {
  Fixture fx;
  TunableScope micromaps("renderer.shadow.micromaps=false", "renderer.shadow.micromaps=true");
  TunableScope half("renderer.resolve.half_rate_sides=0.45", "renderer.resolve.half_rate_sides=-1");
  check_sides(fx, 3 * k_height, 0.45f, "half-rate columns");
}
