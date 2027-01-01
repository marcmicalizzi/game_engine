// The sun's and the moon's shadows by a point of their disc, on a device (roadmap R455;
// docs/experiments/sun-disc-shadows.md, "How it is judged"): a wall's top edge under a sky whose
// discs are drawn twenty times their size, so that the penumbra is tens of pixels wide in a small
// picture. The settled penumbra is the closed form's and the reference path tracer's; the first
// frame after a reset is the hard edge the switch's off side draws, byte for byte, and so is every
// frame nothing settles; a replay is the same bytes; and the cascaded maps draw what they drew.
//
// Compiled where the sky capability is: the disc's size is the sky's, and a scene that names none
// keeps its hard edge. Each case skips with a message where the device has no ray queries.
#include "shadow_fixture.h"
#include "sun_disc_reference.h"

#include <core/math/world.h>
#include <domain/gfx/display.h>
#include <domain/gfx/sun_disc.h>
#include <domain/gfx/visibility_resolve.h>
#include <domain/scene_gen/scene_gen.h>
#include <domain/scene_gen/sky.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/reference.h>
#include <systems/renderer/sun_disc.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <span>
#include <string>
#include <utility>

using namespace engine;
using namespace engine::renderer;
namespace dref = engine::sun_disc_ref;
namespace fixture = engine::renderer::shadow_fixture;

namespace {

constexpr u32 k_width = 256;
constexpr u32 k_height = 144;
constexpr f32 k_disc_scale = 20.0f;   // the schema's largest
constexpr f32 k_wall_top = 1.5f;      // metres
constexpr f32 k_wall_half = 0.03f;    // its half thickness
constexpr f32 k_fov = 0.7f;           // radians, 40 degrees
constexpr f32 k_strip = 0.6f;         // half the width of ground compared, metres

struct Restore {
  ~Restore() {
    (void)tunables::apply_overrides(
        "renderer.shadow.sun_disc=off,renderer.reconstruction.accumulation=off,"
        "renderer.reconstruction.phases=16");
  }
};

// Which light, at what time, and the fixture's frame turned onto it: +x towards it along the
// ground, +y up.
struct Light {
  scene::Sky entry;
  f64 time_s = -1.0;
  Vec3 towards{};
  f32 radius = 0.0f;  // as drawn, radians
  Vec3 x{}, z{};      // the frame's ground axes in the world
};

// The first quarter hour with the light 33 to 50 degrees up; by night the sun well down.
Light find_light(bool night) {
  Light out;
  out.entry.latitude_deg = 31.1f;
  out.entry.day_of_year = 100.0f;
  out.entry.moon_age_days = 14.0f;
  out.entry.turbidity = 1.6f;
  out.entry.stars = false;
  out.entry.moon = night;
  out.entry.disc_scale = k_disc_scale;
  const scene_gen::SkyProviderDesc* desc = scene_gen::GeneratorRegistry::global().find_sky("earth");
  REQUIRE(desc != nullptr);
  scene_gen::SkyProvider provider;
  std::string error;
  REQUIRE_MESSAGE(desc->make(out.entry, provider, &error), error);
  const f64 from = night ? 19.0 : 12.0;
  for (f64 hour = from; hour < from + 11.0; hour += 0.25) {
    scene_gen::SkyState state;
    provider.state(hour * 3600.0, state);
    const Vec3 at = night ? state.moon : state.sun;
    if (at.y < 0.545f || at.y > 0.766f || (night && state.sun.y > -0.35f)) continue;
    out.time_s = hour * 3600.0;
    out.towards = normalize(at);
    out.radius = (night ? state.moon_radius : state.sun_radius) * k_disc_scale;
    break;
  }
  REQUIRE_MESSAGE(out.time_s >= 0.0, "the light never stands between 33 and 50 degrees");
  out.x = normalize(Vec3{out.towards.x, 0.0f, out.towards.z});
  out.z = Vec3{-out.x.z, 0.0f, out.x.x};
  return out;
}

// The ground and the wall, by hand as the shadow casters' fixture is.
bool wall_scene(const Light& light, SceneData& out, std::string& error) {
  fixture::MeshSource ground;
  fixture::add_face(ground, Vec3{-5.0f, 0.0f, -4.0f}, Vec3{0.0f, 0.0f, 8.0f},
                    Vec3{8.0f, 0.0f, 0.0f});
  fixture::MeshSource wall;
  fixture::add_box(wall, -k_wall_half, 0.0f, -1.5f, k_wall_half, k_wall_top, 1.5f);
  geometry::ClusterLodMesh parts[2];
  if (!fixture::leaves_as_roots(ground, parts[0], error) ||
      !fixture::leaves_as_roots(wall, parts[1], error) ||
      !geometry::merge_cluster_meshes(std::span<const geometry::ClusterLodMesh>(parts, 2), out.lod,
                                      out.parts, &error)) {
    return false;
  }
  Mat4 placed = Mat4::identity();
  placed.c[0] = Vec4{light.x, 0.0f};
  placed.c[2] = Vec4{light.z, 0.0f};
  for (u32 i = 0; i < 2; ++i) {
    SourceMesh source;
    source.part_material.push_back(-1);
    source.part_of_cluster.resize(out.parts[i].cluster_count, 0u);
    out.sources.push_back(std::move(source));
    gfx::InstanceDesc instance{};
    gfx::set_instance_transform(instance, placed);
    instance.mesh = i;
    instance.first_pair = out.pair_count;
    out.pair_count += out.parts[i].cluster_count;
    out.instances.push_back(instance);
    out.instance_joints.push_back(0);
  }
  update_scene_bounds(out);
  out.sky = light.entry;
  return true;
}

// The camera, from the side, over the ground the wall's top throws its shadow's edge on: the view
// crosses the light's plane, so no pixel looks along a glossy reflection of it.
struct View {
  Vec3 eye{}, forward{}, right{}, up{};
  Camera camera;
};

View side_view(const Light& light) {
  const f32 tip = -k_wall_top * std::sqrt(1.0f - light.towards.y * light.towards.y) /
                  light.towards.y;
  const Vec3 target = light.x * tip;
  View out;
  out.eye = target + Vec3{0.0f, 3.0f, 0.0f} + light.z * 4.0f;
  out.forward = normalize(target - out.eye);
  out.right = normalize(cross(out.forward, Vec3{0.0f, 1.0f, 0.0f}));
  out.up = cross(out.right, out.forward);
  out.camera.position = absolute(WorldPos::origin(), out.eye);
  out.camera.target = absolute(WorldPos::origin(), target);
  out.camera.fov_y = k_fov;
  out.camera.znear = 0.05f;
  return out;
}

struct Rig {
  SceneData data;
  ResolvedSettings resolved;
  GpuScene scene;
  SceneRenderer renderer;
  ReferenceRenderer reference;
  std::string error;

  bool build(const gfx::Device& device, const Light& light, ShadowMode shadows,
             bool with_reference = false) {
    if (!wall_scene(light, data, error)) return false;
    RenderSettings settings;
    settings.shadows = shadows;
    settings.dither = false;  // a picture's own differences, not the output encode's noise
    resolve_settings(settings, device.features(), &data, resolved);
    const RenderAvailability availability = check_availability(resolved, device.features());
    if (availability != RenderAvailability::Ok) {
      error = unavailable_reason(availability, device);
      return false;
    }
    if (with_reference && !reference_available(resolved, device, &error)) return false;
    if (!scene.create(device, data, resolved, &error)) return false;
    SceneRenderer::Desc rd;
    rd.width = k_width;
    rd.height = k_height;
    rd.accumulation_budget = renderer_test::unstated_budget();
    if (!renderer.create(device, scene, resolved, rd, &error)) return false;
    return !with_reference || reference.create(device, scene, renderer, {}, &error);
  }

  void shoot(const FrameDesc& frame, CapturedFrame& out) {
    REQUIRE_MESSAGE(renderer.capture(frame, CaptureChannels{}, out, &error), error);
  }
};

// The strip of ground across the shadow's edge, in bins of a fifth of the disc's radius: the light
// each holds as a share of the whole, by the bins outside the penumbra.
constexpr u32 k_bins = 15;  // -1.5 to 1.5 radii
struct Profile {
  f64 share[k_bins] = {};
  f64 expected[k_bins] = {};  // the closed form's mean over the same pixels
  u32 pixels[k_bins] = {};
  f64 dark = 0.0;
  f64 lit = 0.0;
};

template <typename Value>
Profile profile_of(const Light& light, const View& view, const Value& value) {
  Profile out;
  const f64 tangent = std::tan(0.5 * static_cast<f64>(k_fov));
  const f64 elevation = std::asin(static_cast<f64>(light.towards.y));
  for (u32 y = 0; y < k_height; ++y) {
    for (u32 x = 0; x < k_width; ++x) {
      const f64 across = ((x + 0.5) / k_width * 2.0 - 1.0) * tangent * k_width / k_height;
      const f64 above = (1.0 - (y + 0.5) / k_height * 2.0) * tangent;
      const Vec3 ray = view.forward + view.right * static_cast<f32>(across) +
                       view.up * static_cast<f32>(above);
      if (!(ray.y < -0.05f)) continue;
      const Vec3 ground = view.eye + ray * (-view.eye.y / ray.y);
      const f64 along = static_cast<f64>(dot(ground, light.x));
      if (std::fabs(static_cast<f64>(dot(ground, light.z))) > static_cast<f64>(k_strip)) continue;
      if (along > -0.5) continue;  // the wall and the ground at its foot
      // How far the wall's top stands below the light's middle from here, in the disc's radii.
      const f64 edge = std::atan2(static_cast<f64>(k_wall_top),
                                  -static_cast<f64>(k_wall_half) - along);
      const f64 at = (elevation - edge) / static_cast<f64>(light.radius);
      const f64 place = (at + 1.5) * 5.0;
      if (!(place >= 0.0) || place >= static_cast<f64>(k_bins)) continue;
      const u32 bin = static_cast<u32>(place);
      out.share[bin] += value(y * k_width + x);
      out.expected[bin] += dref::lit_past_edge(at);
      ++out.pixels[bin];
    }
  }
  for (u32 b = 0; b < k_bins; ++b) {
    // The narrowest bin is 0.2 radii: about 1.5 to 3 pixels by the strip's 25 rows and more.
    REQUIRE_MESSAGE(out.pixels[b] >= 24u, "bin " << b << " holds " << out.pixels[b]);
    out.share[b] /= out.pixels[b];
    out.expected[b] /= out.pixels[b];
  }
  // The two bins at each end are wholly in the shadow and wholly in the light.
  out.dark = 0.5 * (out.share[0] + out.share[1]);
  out.lit = 0.5 * (out.share[k_bins - 1] + out.share[k_bins - 2]);
  REQUIRE_MESSAGE(out.lit > out.dark * 1.2, "lit " << out.lit << ", dark " << out.dark);
  for (f64& s : out.share)
    s = (s - out.dark) / (out.lit - out.dark);
  return out;
}

// The picture's linear green, before which the display's shoulder is straight for any value below
// its knee: `lit` under one says so.
Profile profile_of(const Light& light, const View& view, const CapturedFrame& shot) {
  return profile_of(light, view, [&](u32 pixel) {
    return static_cast<f64>(gfx::sdr_decode(static_cast<f32>(shot.color[4 * pixel + 1]) / 255.0f));
  });
}
Profile profile_of(const Light& light, const View& view, const ReferenceFrame& shot) {
  return profile_of(light, view,
                    [&](u32 pixel) { return static_cast<f64>(shot.hdr[4 * pixel + 1]); });
}

f64 worst_apart(const f64 (&a)[k_bins], const f64 (&b)[k_bins]) {
  f64 worst = 0.0;
  for (u32 i = 0; i < k_bins; ++i)
    worst = std::max(worst, std::fabs(a[i] - b[i]));
  return worst;
}

u32 bytes_apart(const CapturedFrame& a, const CapturedFrame& b) {
  REQUIRE(a.color.size() == b.color.size());
  u32 out = 0;
  for (u32 i = 0; i < a.color.size(); ++i)
    out += a.color[i] != b.color[i] ? 1u : 0u;
  return out;
}

// The settled penumbra under one light against the reference with the disc, and both against the
// hard edge. The sun's are held to the closed form too, which is its darkened disc's.
void judge_penumbra(const gfx::Device& device, bool night) {
  const Light light = find_light(night);
  const View view = side_view(light);
  FrameDesc frame;
  frame.camera = view.camera;
  frame.sky_time_s = light.time_s;

  ReferenceFrame soft, hard;
  {
    Rig rig;
    REQUIRE_MESSAGE(rig.build(device, light, ShadowMode::RayTraced, true), rig.error);
    ReferenceSettings rs;
    rs.spp = 64;
    rs.max_bounces = 0;  // the light alone: the resolve's ambient is a constant here, taken off
    rs.sky_time_s = light.time_s;
    rs.sun_disc = true;
    REQUIRE_MESSAGE(rig.reference.render(view.camera, rs, soft, &rig.error), rig.error);
    rs.sun_disc = false;
    REQUIRE_MESSAGE(rig.reference.render(view.camera, rs, hard, &rig.error), rig.error);
  }
  const Restore restore{};
  REQUIRE(tunables::apply_overrides("renderer.reconstruction.accumulation=mean"));
  REQUIRE(tunables::apply_overrides("renderer.shadow.sun_disc=on"));
  Rig rig;
  REQUIRE_MESSAGE(rig.build(device, light, ShadowMode::RayTraced), rig.error);
  CapturedFrame settled;
  rig.shoot(frame, settled);

  const Profile ours = profile_of(light, view, settled);
  const Profile judge = profile_of(light, view, soft);
  const Profile edge = profile_of(light, view, hard);
  CHECK(ours.lit < 0.95);  // nothing clipped: the shares above are of light
  const f64 apart = worst_apart(ours.share, judge.share);
  const f64 sharp = worst_apart(edge.share, judge.share);
  MESSAGE(std::string(night ? "the moon" : "the sun")
          << " at " << light.time_s / 3600.0 << " h: the settled penumbra is at most " << apart
          << " of the light from the reference's, whose hard edge is " << sharp
          << "; the closed form is " << worst_apart(judge.share, judge.expected)
          << " from the reference and " << worst_apart(ours.share, ours.expected) << " from ours");
  CHECK(sharp > 0.2);  // the fixture's premise: a step is not this penumbra
  CHECK(apart < 0.05);
  if (!night) {
    CHECK(worst_apart(judge.share, judge.expected) < 0.05);
    CHECK(worst_apart(ours.share, ours.expected) < 0.05);
  }
}

}  // namespace

TEST_CASE("sun disc scene: the settled penumbra is the reference's and the closed form's") {
  fixture::Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  if (!gpu.device.features().ray_query ||
      !gpu.device.features().cluster_acceleration_structure) {
    MESSAGE("skipped: the reference cannot trace on " << gpu.device.adapter().name);
    return;
  }
  judge_penumbra(gpu.device, false);
}

TEST_CASE("sun disc scene: the moon's penumbra is the reference's") {
  fixture::Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  if (!gpu.device.features().ray_query ||
      !gpu.device.features().cluster_acceleration_structure) {
    MESSAGE("skipped: the reference cannot trace on " << gpu.device.adapter().name);
    return;
  }
  judge_penumbra(gpu.device, true);
}

// A frame with no history is the hard edge, and a replay is the same bytes: two runs of a cycle and
// a half in one renderer, and the first frame of a renderer made with the switch off.
TEST_CASE("sun disc scene: a reset draws the hard edge and a replay the same bytes") {
  fixture::Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  if (!gpu.device.features().ray_query) {
    MESSAGE("skipped: no ray queries on " << gpu.device.adapter().name);
    return;
  }
  const Light light = find_light(false);
  FrameDesc frame;
  frame.camera = side_view(light).camera;
  frame.sky_time_s = light.time_s;
  constexpr u32 k_frames = 24;
  const Restore restore{};
  REQUIRE(tunables::apply_overrides("renderer.reconstruction.accumulation=on"));
  CapturedFrame off_first, off_second, off_last;
  {
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, light, ShadowMode::RayTraced), rig.error);
    for (u32 i = 0; i < k_frames; ++i) {
      frame.history_reset = i == 0;
      rig.shoot(frame, i == 0 ? off_first : (i == 1 ? off_second : off_last));
    }
  }
  REQUIRE(tunables::apply_overrides("renderer.shadow.sun_disc=on"));
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, light, ShadowMode::RayTraced), rig.error);
  CapturedFrame first[2], second, last[2];
  for (u32 run = 0; run < 2; ++run) {
    for (u32 i = 0; i < k_frames; ++i) {
      frame.history_reset = i == 0;
      rig.shoot(frame, i == 0 ? first[run] : (i == 1 ? second : last[run]));
    }
  }
  CHECK(bytes_apart(first[0], off_first) == 0u);
  CHECK(bytes_apart(first[1], first[0]) == 0u);
  CHECK(bytes_apart(last[1], last[0]) == 0u);
  // The premise: a cycle and a half in, the edge is no longer the hard one. The penumbra is some
  // 20 columns by most of 144 rows; a tenth of that is asked.
  CHECK(bytes_apart(last[0], off_last) > 300u);
  // One frame on, a sixteenth of the radius is open: far fewer bytes than at the end. This is what
  // holds the shader's own share, since the settled pictures are the whole disc's. In a band of two
  // radii a point is 0.40 of a radius from the middle in the mean, so that frame differs from the
  // hard edge in about 0.013 of the band's pixels, and would in 0.2 with the disc whole; the last
  // differs nearly everywhere in it. A sixteenth stands between the two.
  CHECK(bytes_apart(second, off_second) * 16u < bytes_apart(last[0], off_last));
}

// Where nothing settles the sample the switch draws its off side, byte for byte: frames with the
// accumulation off; and with it on, a debug view, which it does not draw, and the shaded frame
// after that view, whose history starts again.
TEST_CASE("sun disc scene: a frame nothing settles is the hard edge") {
  fixture::Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  if (!gpu.device.features().ray_query) {
    MESSAGE("skipped: no ray queries on " << gpu.device.adapter().name);
    return;
  }
  const Light light = find_light(false);
  FrameDesc frame;
  frame.camera = side_view(light).camera;
  frame.sky_time_s = light.time_s;
  const Restore restore{};
  for (const bool accumulates : {false, true}) {
    CAPTURE(accumulates);
    REQUIRE(tunables::apply_overrides(accumulates ? "renderer.reconstruction.accumulation=on"
                                                  : "renderer.reconstruction.accumulation=off"));
    CapturedFrame before[2], view[2], after[2];
    for (u32 on = 0; on < 2; ++on) {
      REQUIRE(tunables::apply_overrides(on == 1 ? "renderer.shadow.sun_disc=on"
                                                : "renderer.shadow.sun_disc=off"));
      Rig rig;
      REQUIRE_MESSAGE(rig.build(gpu.device, light, ShadowMode::RayTraced), rig.error);
      for (u32 i = 0; i < 4; ++i) {
        frame.history_reset = i == 0;
        rig.shoot(frame, before[on]);
      }
      frame.view_mode = static_cast<u32>(gfx::ResolveMode::Shadow);
      rig.shoot(frame, view[on]);
      frame.view_mode = ~u32{0};
      rig.shoot(frame, after[on]);
    }
    // The premise of the second half: before the view the sample was drawn.
    CHECK((bytes_apart(before[0], before[1]) == 0u) == !accumulates);
    CHECK(bytes_apart(view[0], view[1]) == 0u);
    CHECK(bytes_apart(after[0], after[1]) == 0u);
  }
}

// The cascaded maps have no ray to aim: the switch on or off, the same bytes over the same frames.
TEST_CASE("sun disc scene: the cascaded maps draw what they drew") {
  fixture::Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const Light light = find_light(false);
  FrameDesc frame;
  frame.camera = side_view(light).camera;
  frame.sky_time_s = light.time_s;
  const Restore restore{};
  REQUIRE(tunables::apply_overrides("renderer.reconstruction.accumulation=on"));
  CapturedFrame shots[2];
  for (u32 on = 0; on < 2; ++on) {
    if (on == 1) REQUIRE(tunables::apply_overrides("renderer.shadow.sun_disc=on"));
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, light, ShadowMode::Cascaded), rig.error);
    for (u32 i = 0; i < 6; ++i) {
      frame.history_reset = i == 0;
      rig.shoot(frame, shots[on]);
    }
  }
  CHECK(bytes_apart(shots[0], shots[1]) == 0u);
}
