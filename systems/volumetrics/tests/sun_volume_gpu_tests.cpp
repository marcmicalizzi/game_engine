// Shafts under traced shadows on a GPU (R465; docs/subsystems/volumetrics.md, "Testing"), offscreen:
// a roof over the test's ground darkens the haze under it, the switch without a traced sun is the
// medium's own bytes, a frame is a function of the frame, and the steady state allocates nothing.
// Every case but one needs a device with ray queries and says so where it has none.

#include <core/memory/memory.h>
#include <domain/gfx/device.h>
#include <domain/gfx/resources.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>
#include <systems/volumetrics/volumetrics.h>

#include <doctest/doctest.h>

#include <cmath>
#include <string>
#include <test_gpu_device.h>

using namespace engine;
using namespace engine::renderer;
using namespace engine::volumetrics;

namespace {

constexpr u32 k_width = 320;
constexpr u32 k_height = 180;

struct Gpu {
  gfx::Device device;
  std::string why;
  bool ok = false;
  bool rays = false;
  Gpu() {
    std::string error;
    if (!test::open_device(device, error)) {
      why = "no Vulkan device: " + error;
      return;
    }
    if (!device.features().buffer_int64_atomics) {
      why = std::string(device.adapter().name) + " has no 64-bit buffer atomics";
      return;
    }
    ok = true;
    rays = device.features().ray_query && device.features().acceleration_structure;
    if (!rays) why = std::string(device.adapter().name) + " has no ray queries";
  }
};

// The procedural ground, twenty metres a side, and over it, with `roof`, the same surface again five
// metres up: the ground is within 1.4 m of zero everywhere (`make_terrain`'s three waves), so the
// eye at two metres is between the two.
struct Rig {
  SceneData data;
  ResolvedSettings resolved;
  GpuScene scene;
  SceneRenderer renderer;
  std::string error;

  bool build(const gfx::Device& device, ShadowMode shadows, bool roof) {
    SceneDesc desc;
    desc.meshes.push_back("");
    desc.heightfield_grid = 65;
    desc.cache = false;
    if (!load_scene(desc, data, error)) return false;
    if (roof) {
      gfx::InstanceDesc over = data.instances[0];
      Mat4 up;
      up.c[3] = Vec4{0.0f, 5.0f, 0.0f, 1.0f};
      gfx::set_instance_transform(over, up);
      over.first_pair = data.pair_count;
      data.pair_count += data.parts[over.mesh].cluster_count;
      data.instances.push_back(over);
      if (!data.instance_joints.empty()) data.instance_joints.push_back(0);
      update_scene_bounds(data);
    }
    RenderSettings settings;
    settings.shadows = shadows;
    settings.lights = false;
    resolve_settings(settings, device.features(), &data, resolved);
    if (check_availability(resolved, device.features()) != RenderAvailability::Ok) {
      error = "unavailable";
      return false;
    }
    if (!scene.create(device, data, resolved, &error)) return false;
    SceneRenderer::Desc rd;
    rd.width = k_width;
    rd.height = k_height;
    rd.display = gfx::DisplayEncoding::Linear;
    rd.color_format = gfx::Format::R16G16B16A16Sfloat;
    return renderer.create(device, scene, resolved, rd, &error);
  }

  bool shoot(const FrameDesc& frame, CapturedFrame& out) {
    CaptureChannels channels;
    channels.color = false;
    channels.light = true;
    return renderer.capture(frame, channels, out, &error);
  }
};

// Level, two metres up, towards the stand-in sun's side of the sky, where the haze's forward lobe
// is; `turn` in radians about the vertical.
FrameDesc looking(f32 turn = 0.0f) {
  FrameDesc frame;
  const f32 at = std::atan2(0.4f, 0.45f) + turn;
  const Vec3 eye{0.0f, 2.0f, 0.0f};
  frame.camera.position = absolute(WorldPos::origin(), eye);
  frame.camera.target = absolute(
      WorldPos::origin(), eye + Vec3{std::sin(at), 0.0f, std::cos(at)} * 100.0f);
  frame.camera.fov_y = 60.0f * 3.14159265f / 180.0f;
  frame.camera.znear = 0.05f;
  return frame;
}

// 0.09 a metre at the ground: over the roof's ten metres half the haze's light is made.
MediumDesc thick() {
  MediumDesc desc;
  desc.dust_scale = 200.0f;
  return desc;
}

MediumOptions shafts(u32 refresh = 1) {
  MediumOptions options;
  options.shafts = true;
  options.shaft_refresh = refresh;
  return options;
}

struct Moved {
  u32 darker = 0;    // pixels whose light fell by over 2 %
  u32 brighter = 0;  // and rose by over 0.2 %
};
Moved moved(const CapturedFrame& without, const CapturedFrame& with) {
  Moved out;
  for (u32 i = 0; i + 2 < without.light.size(); i += 3) {
    const f32 a = without.light[i] + without.light[i + 1] + without.light[i + 2];
    const f32 b = with.light[i] + with.light[i + 1] + with.light[i + 2];
    out.darker += b < a * 0.98f ? 1u : 0u;
    out.brighter += b > a * 1.002f ? 1u : 0u;
  }
  return out;
}

// One frame of the rig with a pass of its own.
void with_medium(Gpu& gpu, Rig& rig, const MediumOptions& options, const FrameDesc& frame,
                 CapturedFrame& out, bool& ran) {
  MediumPass pass;
  REQUIRE_MESSAGE(pass.create(gpu.device, rig.renderer, rig.data, thick(), options, &rig.error),
                  rig.error);
  REQUIRE_MESSAGE(rig.shoot(frame, out), rig.error);
  ran = pass.stats().shafts;
  pass.destroy();
}

}  // namespace

TEST_CASE("volumetrics: a roof darkens the haze under it where the frame's sun is traced") {
  Gpu gpu;
  if (!gpu.ok || !gpu.rays) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  for (const bool roof : {true, false}) {
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, ShadowMode::RayTraced, roof), rig.error);
    CapturedFrame off;
    CapturedFrame on;
    bool ran = false;
    with_medium(gpu, rig, MediumOptions{}, looking(), off, ran);
    CHECK_FALSE(ran);
    with_medium(gpu, rig, shafts(), looking(), on, ran);
    REQUIRE(ran);
    REQUIRE(off.light.size() == usize{k_width} * k_height * 3u);
    const Moved m = moved(off, on);
    MESSAGE((roof ? "roof: " : "open: ")
            << m.darker << " pixels darker by 2 %, " << m.brighter << " brighter, of "
            << k_width * k_height);
    // The volume only ever takes the sun's light away.
    CHECK(m.brighter == 0u);
    if (roof) {
      CHECK(m.darker * 4u > k_width * k_height);
    } else {
      // Open ground: what darkens is the air within a wave's own shadow, 53 degrees under the sun.
      CHECK(m.darker * 10u < k_width * k_height);
    }
  }
}

// With shadows off the shadow query answers lit, so the bytes would agree had the passes run too:
// `ran` is what holds that they did not. Both frames are this build's, not another's.
TEST_CASE("volumetrics: shafts asked for without a traced sun are the medium's own bytes") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, ShadowMode::Off, true), rig.error);
  CapturedFrame off;
  CapturedFrame on;
  bool ran = true;
  with_medium(gpu, rig, MediumOptions{}, looking(), off, ran);
  with_medium(gpu, rig, shafts(), looking(), on, ran);
  CHECK_FALSE(ran);
  REQUIRE(off.light.size() == usize{k_width} * k_height * 3u);
  CHECK(off.light == on.light);
}

TEST_CASE("volumetrics: the shafts are a function of the frame, and of what stands still") {
  Gpu gpu;
  if (!gpu.ok || !gpu.rays) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, ShadowMode::RayTraced, true), rig.error);
  CapturedFrame alone;
  bool ran = false;
  with_medium(gpu, rig, shafts(), looking(), alone, ran);
  REQUIRE(ran);
  REQUIRE(alone.light.size() == usize{k_width} * k_height * 3u);

  // With no history: the frame after a turn away and back is the frame. With one, over a scene that
  // stands still, it is once every cell has been asked again: eight frames on, since a cell just
  // outside the turned view may have been asked against structures that lacked its caster.
  for (const u32 refresh : {1u, 8u}) {
    MediumPass pass;
    REQUIRE_MESSAGE(pass.create(gpu.device, rig.renderer, rig.data, thick(), shafts(refresh),
                                &rig.error),
                    rig.error);
    CapturedFrame turned;
    REQUIRE_MESSAGE(rig.shoot(looking(1.2f), turned), rig.error);
    CHECK_FALSE(turned.light == alone.light);
    CapturedFrame back;
    for (u32 f = 0; f < 9; ++f) {
      REQUIRE_MESSAGE(rig.shoot(looking(), back), rig.error);
      if (refresh == 1u || f >= refresh) CHECK(back.light == alone.light);
    }
    // After the first frames, a frame allocates nothing (renderer.md, "The frame loop allocates
    // nothing").
    for (u32 f = 0; f < 3; ++f)
      REQUIRE_MESSAGE(rig.renderer.render_offscreen(looking(), &rig.error), rig.error);
    const u64 allocations = mem::allocations_on_thread();
    const u64 buffers = gfx::buffers_created_on_thread();
    for (u32 f = 0; f < 4; ++f) {
      rig.renderer.begin_frame();
      REQUIRE_MESSAGE(rig.renderer.submit_frame(looking(), &rig.error) != 0, rig.error);
    }
    CHECK(gfx::buffers_created_on_thread() == buffers);
    CHECK(mem::allocations_on_thread() == allocations);
    rig.renderer.wait_idle();
    pass.destroy();
  }
}
