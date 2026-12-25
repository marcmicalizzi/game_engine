// Sampling over time's inputs (docs/subsystems/renderer.md, "Sampling over time: the inputs";
// ADR-0064; roadmap R154): the sub-pixel offset, and the motion pass's vectors against the CPU.
//
// **What a motion vector is held to.** A pixel's word is the pixels its surface point moved across
// the picture since the last frame, with neither frame's offset in it. The CPU's side of that is
// the pixel's own point — its NDC as drawn and the depth the visibility buffer holds, taken through
// the inverse of the frame's offset view-projection in double — moved to where it was (the eyes'
// difference for a still surface, the instance's two transforms for a moved one) and projected
// through last frame's un-offset view-projection. The two agree within 0.02 px: the half float's
// step is 1/128 px under 16 px of motion, so its rounding is 0.004, and the rest is the shader's
// float arithmetic against the double here.
//
// A swaying tree and a walking skinned actor are held against CPU mirrors of their deformers
// (`gfx::flora_bend` over the poses `flora_pose_instances` gives, `anim::skin_positions`), over
// three frames with two in flight, so "last frame's inputs" is read from the other frame slot's
// part poses and bone matrices both ways round.
#include "../src/motion_pass.h"
#include "test_device.h"

#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/anim/skeleton.h>
#include <domain/geometry/cluster.h>
#include <domain/geometry/cluster_lod.h>
#include <domain/geometry/stress_mesh.h>
#include <domain/gfx/device.h>
#include <domain/gfx/flora_motion.h>
#include <domain/gfx/motion.h>
#include <domain/gfx/render_graph.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/flora_motion.h>
#include <systems/renderer/flora_poser.h>
#include <systems/renderer/frame_places.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/live_fit.h>
#include <systems/renderer/morph_bound.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/shape_cache.h>
#include <systems/renderer/view_set.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <cmath>
#include <cstring>
#include <fstream>
#include <string>
#include <type_traits>

using namespace engine;
using namespace engine::renderer;

namespace {

struct Gpu {
  gfx::Device device;
  std::string why;
  bool ok = false;
  Gpu() {
    std::string error;
    if (!device.create(renderer_test::device_options(), &error)) {
      why = "no Vulkan device: " + error;
      if (!renderer_test::device_profile().empty()) {
        FAIL_CHECK("ENGINE_GFX_TEST_DEVICE=" << renderer_test::device_profile() << ": " << why);
      }
      return;
    }
    if (!device.features().buffer_int64_atomics) {
      why = std::string(device.adapter().name) + " has no 64-bit buffer atomics";
      return;
    }
    ok = true;
  }
  ~Gpu() { device.destroy(); }
};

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

constexpr u32 k_width = 256;
constexpr u32 k_height = 144;
// A frame's own statistics are folded when its slot comes round, two frames later, so after eight
// frames the last ones folded are a frame of the steady state (R227's cases).
constexpr u32 k_transfer_frames = 8;

struct Rig {
  SceneData data;
  ResolvedSettings resolved;
  GpuScene scene;
  SceneRenderer renderer;
  std::string error;

  bool build(const gfx::Device& device, const SceneDesc& desc, const RenderSettings& settings,
             u32 in_flight = 2) {
    if (!load_scene(desc, data, error)) return false;
    return finish(device, settings, in_flight);
  }

  // The same from a `SceneData` the caller filled in itself (the skinned bar), with two frames in
  // flight unless asked: the motion pass's "last frame" is the place before this frame's.
  bool finish(const gfx::Device& device, const RenderSettings& settings, u32 in_flight = 2) {
    resolve_settings(settings, device.features(), &data, resolved);
    const RenderAvailability availability = check_availability(resolved, device.features());
    if (availability != RenderAvailability::Ok) {
      error = unavailable_reason(availability, device);
      return false;
    }
    if (!scene.create(device, data, resolved, &error)) return false;
    SceneRenderer::Desc rd;
    rd.width = k_width;
    rd.height = k_height;
    rd.frames_in_flight = in_flight;
    rd.views.layout = resolved.settings.views;  // as both hosts fill it in
    return renderer.create(device, scene, resolved, rd, &error);
  }
};

// The picture's own rasterizer on whatever the device is (mesh shaders, or the vertex tier), no
// shadows: one frame a capture, so the views the renderer holds after it are the captured frame's.
RenderSettings plain_settings() {
  RenderSettings settings;
  settings.raster = RasterMode::Hardware;
  settings.shadows = ShadowMode::Off;
  return settings;
}

// 4x4 in double, row then column: the reference's own arithmetic, not the renderer's.
struct M4 {
  f64 m[4][4] = {};
};

M4 widen(const Mat4& a) {
  M4 out;
  for (u32 r = 0; r < 4; ++r)
    for (u32 c = 0; c < 4; ++c)
      out.m[r][c] = static_cast<f64>(a.at(r, c));
  return out;
}

void apply(const M4& a, const f64 v[4], f64 out[4]) {
  for (u32 r = 0; r < 4; ++r)
    out[r] = a.m[r][0] * v[0] + a.m[r][1] * v[1] + a.m[r][2] * v[2] + a.m[r][3] * v[3];
}

M4 inverse_of(const M4& a) {
  f64 w[4][8];
  for (u32 r = 0; r < 4; ++r) {
    for (u32 c = 0; c < 4; ++c) {
      w[r][c] = a.m[r][c];
      w[r][c + 4] = r == c ? 1.0 : 0.0;
    }
  }
  for (u32 col = 0; col < 4; ++col) {
    u32 pivot = col;
    for (u32 r = col + 1; r < 4; ++r) {
      if (std::fabs(w[r][col]) > std::fabs(w[pivot][col])) pivot = r;
    }
    REQUIRE(w[pivot][col] != 0.0);
    for (u32 c = 0; c < 8; ++c) {
      const f64 t = w[col][c];
      w[col][c] = w[pivot][c];
      w[pivot][c] = t;
    }
    const f64 inv = 1.0 / w[col][col];
    for (u32 c = 0; c < 8; ++c)
      w[col][c] *= inv;
    for (u32 r = 0; r < 4; ++r) {
      if (r == col) continue;
      const f64 f = w[r][col];
      for (u32 c = 0; c < 8; ++c)
        w[r][c] -= f * w[col][c];
    }
  }
  M4 out;
  for (u32 r = 0; r < 4; ++r)
    for (u32 c = 0; c < 4; ++c)
      out.m[r][c] = w[r][c + 4];
  return out;
}

// One captured frame and the view it was drawn with.
struct Shot {
  CapturedFrame frame;
  View view;
  WorldPos eye;
};

bool shoot(Rig& rig, const FrameDesc& frame, Shot& out, std::string& why) {
  CaptureChannels channels;
  channels.ids = true;
  channels.depth = true;
  channels.motion = true;
  if (!rig.renderer.capture(frame, channels, out.frame, &why)) return false;
  out.view = rig.renderer.views()[0];
  out.eye = frame.camera.position;
  return true;
}

// Where the point under pixel (x, y) of `now` is in `now`'s space (its eye at the origin), from the
// depth the frame captured: homogeneous, so an empty pixel (depth 0) is a direction.
void point_of(const Shot& now, const M4& inverse, u32 x, u32 y, f64 out[4]) {
  const f64 ndc_x = (static_cast<f64>(x) + 0.5) / k_width * 2.0 - 1.0;
  const f64 ndc_y = 1.0 - (static_cast<f64>(y) + 0.5) / k_height * 2.0;
  const f64 clip[4] = {ndc_x, ndc_y, static_cast<f64>(now.frame.depth[y * k_width + x]), 1.0};
  apply(inverse, clip, out);
}

// The motion the pass should have written for pixel (x, y) of `now`, whose point was at `was`
// (homogeneous, in `before`'s space) in the frame before. False when it was behind that camera.
bool expected_motion(const Shot& now, const Shot& before, const f64 was[4], u32 x, u32 y, f64& mx,
                     f64& my) {
  f64 clip[4];
  apply(widen(before.view.view_proj_center), was, clip);
  if (!(clip[3] > 0.0)) return false;
  const f64 ndc_x = (static_cast<f64>(x) + 0.5) / k_width * 2.0 - 1.0;
  const f64 ndc_y = 1.0 - (static_cast<f64>(y) + 0.5) / k_height * 2.0;
  // The pixel's point without this frame's offset: the sample sits `offset` pixels from the centre.
  const f64 here_x = ndc_x + 2.0 * static_cast<f64>(now.view.offset_x) / k_width;
  const f64 here_y = ndc_y - 2.0 * static_cast<f64>(now.view.offset_y) / k_height;
  mx = (here_x - clip[0] / clip[3]) * 0.5 * k_width;
  my = (here_y - clip[1] / clip[3]) * -0.5 * k_height;
  return true;
}

// The worst difference, in pixels, between the pass's vectors and the reference's over every pixel
// `take` accepts, with `was` giving where each pixel's point was.
template <typename Take, typename Was>
f64 worst_error(const Shot& now, const Shot& before, Take take, Was was, u32& counted,
                f64& longest) {
  const M4 inverse = inverse_of(widen(now.view.view_proj));
  f64 worst = 0.0;
  counted = 0;
  longest = 0.0;
  for (u32 y = 0; y < k_height; ++y) {
    for (u32 x = 0; x < k_width; ++x) {
      const u32 p = y * k_width + x;
      if (!take(p)) continue;
      f64 here[4];
      point_of(now, inverse, x, y, here);
      f64 then[4];
      was(here, then);
      f64 mx = 0.0;
      f64 my = 0.0;
      if (!expected_motion(now, before, then, x, y, mx, my)) continue;
      const f64 ex = static_cast<f64>(now.frame.motion[p * 2]) - mx;
      const f64 ey = static_cast<f64>(now.frame.motion[p * 2 + 1]) - my;
      worst = std::max(worst, std::sqrt(ex * ex + ey * ey));
      longest = std::max(longest, std::sqrt(mx * mx + my * my));
      ++counted;
    }
  }
  return worst;
}

// A still surface's point, moved from this frame's eye to last frame's.
auto still(const Shot& now, const Shot& before) {
  const DVec3 d = now.eye - before.eye;
  return [d](const f64 here[4], f64 then[4]) {
    then[0] = here[0] + d.x * here[3];
    then[1] = here[1] + d.y * here[3];
    then[2] = here[2] + d.z * here[3];
    then[3] = here[3];
  };
}

constexpr f64 k_tolerance_px = 0.02;

}  // namespace

// The offset is a shear: every point lands the offset's pixels the other way, the LOD's scale does
// not move, and no offset is the matrices' own bits. No device.
TEST_CASE("motion: the sub-pixel offset moves a view's picture by exactly its pixels") {
  ViewSet set;
  std::string error;
  REQUIRE_MESSAGE(set.build(ViewSetDesc{}, 1920, 1080, &error), error);
  Camera camera;
  camera.position = WorldPos::origin() + DVec3{3.0, 2.0, 9.0};
  camera.target = WorldPos::origin() + DVec3{0.0, 1.0, 0.0};
  set.update(camera);
  const View plain = set[0];
  CHECK(std::memcmp(&plain.view_proj, &plain.view_proj_center, sizeof(Mat4)) == 0);
  CHECK(plain.offset_x == 0.0f);
  CHECK(plain.offset_y == 0.0f);

  const f32 jx = 0.25f;
  const f32 jy = -0.375f;
  set.update(camera, jx, jy);
  const View moved = set[0];
  CHECK(std::memcmp(&moved.view_proj_center, &plain.view_proj, sizeof(Mat4)) == 0);
  CHECK(moved.proj_scale == plain.proj_scale);
  CHECK(moved.offset_x == jx);
  CHECK(moved.offset_y == jy);
  // Points in the frame's space (the eye at the origin), in front of the camera.
  const Vec3 forward = camera_forward(camera);
  for (const Vec3 side :
       {Vec3{0.0f, 0.0f, 0.0f}, Vec3{1.5f, 0.4f, 0.0f}, Vec3{-2.0f, -1.0f, 0.5f}}) {
    const Vec3 point = forward * 7.0f + side;
    const Vec4 a = plain.view_proj * Vec4{point.x, point.y, point.z, 1.0f};
    const Vec4 b = moved.view_proj * Vec4{point.x, point.y, point.z, 1.0f};
    const f32 dx = (b.x / b.w - a.x / a.w) * 0.5f * 1920.0f;
    const f32 dy = (b.y / b.w - a.y / a.w) * -0.5f * 1080.0f;
    CHECK(dx == doctest::Approx(-jx).epsilon(1e-3));
    CHECK(dy == doctest::Approx(-jy).epsilon(1e-3));
    CHECK(b.z == a.z);  // the depth a pixel holds does not move
    CHECK(b.w == a.w);
  }
  // The sequence: eight offsets inside the pixel, all different.
  f32 xs[k_sample_phases];
  f32 ys[k_sample_phases];
  for (u32 k = 0; k < k_sample_phases; ++k) {
    sample_offset(k, xs[k], ys[k]);
    CHECK(xs[k] > -0.5f);
    CHECK(xs[k] < 0.5f);
    CHECK(ys[k] > -0.5f);
    CHECK(ys[k] < 0.5f);
    for (u32 j = 0; j < k; ++j)
      CHECK((xs[j] != xs[k] || ys[j] != ys[k]));
  }
  CHECK(xs[0] == 0.0f);  // Halton(2) at 1 is a half
  CHECK(xs[1] == -0.25f);
}

// Off: no buffer, no offset, no channel. What every other test of the renderer runs as.
TEST_CASE("motion: without the inputs the renderer keeps and draws nothing of them") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  SceneDesc desc;
  desc.meshes.push_back("");
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, desc, plain_settings()), rig.error);
  CHECK_FALSE(rig.resolved.reconstruction_inputs);
  CHECK(rig.renderer.motion_bytes() == 0);
  CHECK_FALSE(rig.renderer.reconstruction().inputs);
  CHECK(rig.renderer.reconstruction().native());
  FrameDesc frame;
  frame.camera = orbit_camera_at(rig.data.center, rig.data.radius, 22.0f, 0.4f, k_orbit_pitch);
  CaptureChannels channels;
  CapturedFrame plain;
  std::string why;
  REQUIRE_MESSAGE(rig.renderer.capture(frame, channels, plain, &why), why);
  const View view = rig.renderer.views()[0];
  CHECK(view.offset_x == 0.0f);
  CHECK(view.offset_y == 0.0f);
  CHECK(std::memcmp(&view.view_proj, &view.view_proj_center, sizeof(Mat4)) == 0);
  CHECK(rig.renderer.stats().last.gpu_motion == 0.0);
  channels.motion = true;
  CapturedFrame refused;
  CHECK_FALSE(rig.renderer.capture(frame, channels, refused, &why));
  CHECK(why.find("renderer.reconstruction.inputs") != std::string::npos);
}

// A camera turned and moved between two frames, over a still scene and its sky: every pixel's
// vector is where its point was, and a frame with no frame before it measures from itself. Fails
// without the pass's reprojection (the vectors would be zero) and with the offset left in a vector
// (the first frame's would be the offset's quarter pixel and more).
TEST_CASE("motion: a camera's turn and step reproject every pixel of a still scene") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  ScopedTunable inputs("renderer.reconstruction.inputs", "true");
  SceneDesc desc;
  desc.meshes.push_back("");
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, desc, plain_settings()), rig.error);
  REQUIRE(rig.resolved.reconstruction_inputs);
  CHECK(rig.renderer.motion_bytes() >= u64{k_width} * k_height * 12);
  CHECK(rig.renderer.reconstruction().inputs);
  CHECK(rig.renderer.reconstruction().native());  // the inputs alone are still a native frame

  std::string why;
  FrameDesc frame;
  frame.camera = orbit_camera_at(rig.data.center, rig.data.radius, 22.0f, 0.4f, k_orbit_pitch);
  frame.history_reset = true;
  Shot first;
  REQUIRE_MESSAGE(shoot(rig, frame, first, why), why);
  u32 counted = 0;
  f64 longest = 0.0;
  const auto every = [](u32) { return true; };
  f64 worst = worst_error(first, first, every, still(first, first), counted, longest);
  MESSAGE("no frame before: worst " << worst << " px over " << counted << " pixels");
  CHECK(counted == k_width * k_height);
  CHECK(worst <= k_tolerance_px);
  // The reference itself: a point is where it is, to the two float matrices' rounding. The frame's
  // offset view-projection and its un-offset one are each a float product (entries rounded at
  // 2^-24 of their size, four products and three sums a row), so a point taken out through one
  // and back through the other is off by under 8 * 2^-24 in NDC, 6e-5 px at half this width.
  CHECK(longest <= 1e-4);

  // The next frame: the camera turned and stepped, drawn at the next phase's offset.
  frame.history_reset = false;
  const f64 step = static_cast<f64>(rig.data.radius) * 0.02;
  frame.camera.position += DVec3{step, step * 0.5, -step};
  frame.camera.target += DVec3{-step * 2.0, step, step};
  Shot second;
  REQUIRE_MESSAGE(shoot(rig, frame, second, why), why);
  CHECK((second.view.offset_x != 0.0f || second.view.offset_y != 0.0f));
  CHECK(
      (second.view.offset_x != first.view.offset_x || second.view.offset_y != first.view.offset_y));
  worst = worst_error(second, first, every, still(second, first), counted, longest);
  u32 covered = 0;
  for (u32 p = 0; p < k_width * k_height; ++p)
    covered += second.frame.depth[p] != 0.0f ? 1u : 0u;
  MESSAGE("turned and stepped: worst " << worst << " px over " << counted << " pixels, " << covered
                                       << " of them covered, the longest vector " << longest
                                       << " px");
  CHECK(counted == k_width * k_height);
  // The fixture's own premise, not a bound on the pass: both a surface and a sky in the picture
  // (the heightfield from this orbit covers about a fifth of it).
  CHECK(covered > k_width * k_height / 8);
  CHECK(covered < k_width * k_height);
  CHECK(longest > 1.0);
  CHECK(longest < 16.0);  // under 16 px a half float's step is 1/128 px (the tolerance's premise)
  CHECK(worst <= k_tolerance_px);
}

// A rigid instance moved and scaled between two frames under a still camera: its pixels' vectors
// are its two transforms', and everything else stands still. Fails without the moved table (the
// mover's vectors would be zero, a pixel and more short).
TEST_CASE("motion: a moved rigid instance's pixels follow its two transforms") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  ScopedTunable inputs("renderer.reconstruction.inputs", "true");
  SceneDesc desc;
  desc.meshes.push_back("");
  SceneInstance ground;
  desc.instances.push_back(ground);
  SceneInstance mover;
  mover.transform.position = Vec3{0.0f, 2.0f, 0.0f};
  mover.transform.scale = Vec3{0.25f, 0.25f, 0.25f};
  desc.instances.push_back(mover);
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, desc, plain_settings()), rig.error);

  std::string why;
  FrameDesc frame;
  frame.camera = orbit_camera_at(rig.data.center, rig.data.radius, 22.0f, 0.4f, k_orbit_pitch);
  frame.history_reset = true;
  Shot first;
  REQUIRE_MESSAGE(shoot(rig, frame, first, why), why);

  SceneInstance placed = mover;
  const f32 nudge = rig.data.radius * 0.02f;
  placed.transform.position = mover.transform.position + Vec3{nudge, nudge * 0.5f, -nudge};
  placed.transform.scale = Vec3{0.3f, 0.3f, 0.3f};
  const u32 index = 1;
  REQUIRE_MESSAGE(rig.renderer.move_instances(std::span<const u32>(&index, 1),
                                              std::span<const SceneInstance>(&placed, 1), &why),
                  why);
  frame.history_reset = false;
  Shot second;
  REQUIRE_MESSAGE(shoot(rig, frame, second, why), why);

  // The mover's point taken back through its two placements: both are a uniform scale about the
  // instance's own origin and a translation, so the point from the origin scales by their ratio.
  const DVec3 eye = frame.camera.position - WorldPos::origin();
  const DVec3 now_at = DVec3{placed.transform.position} - eye;
  const DVec3 was_at = DVec3{mover.transform.position} - eye;
  const f64 ratio =
      static_cast<f64>(mover.transform.scale.x) / static_cast<f64>(placed.transform.scale.x);
  const auto through = [=](const f64 here[4], f64 then[4]) {
    const f64 w = here[3];
    then[0] = (here[0] - now_at.x * w) * ratio + was_at.x * w;
    then[1] = (here[1] - now_at.y * w) * ratio + was_at.y * w;
    then[2] = (here[2] - now_at.z * w) * ratio + was_at.z * w;
    then[3] = w;
  };
  const auto of_instance = [&](u32 instance) {
    return [&second, instance](u32 p) { return second.frame.ids[p * k_id_words] == instance; };
  };
  u32 counted = 0;
  f64 longest = 0.0;
  f64 worst = worst_error(second, first, of_instance(1), through, counted, longest);
  MESSAGE("the mover: worst " << worst << " px over " << counted << " pixels, the longest vector "
                              << longest << " px");
  CHECK(counted > 100);
  CHECK(longest > 1.0);
  CHECK(longest < 16.0);
  CHECK(worst <= k_tolerance_px);
  worst = worst_error(second, first, of_instance(0), still(second, first), counted, longest);
  MESSAGE("the ground under it: worst " << worst << " px over " << counted << " pixels");
  CHECK(counted > 100);
  CHECK(worst <= k_tolerance_px);

  // A frame later it has not moved again: its entry is now where it stands, and its vectors are
  // the still scene's.
  Shot third;
  REQUIRE_MESSAGE(shoot(rig, frame, third, why), why);
  worst =
      worst_error(third, second, [](u32) { return true; }, still(third, second), counted, longest);
  MESSAGE("a frame after the move: worst " << worst << " px");
  CHECK(worst <= k_tolerance_px);
}

// A deformed surface (the procedural deformer's wave, which every instance of the scene takes): its
// pixels go through the two pools' corners. With the deformer's clock held and the camera moved the
// vectors are the still scene's, which holds the corners, the barycentrics and the transform to the
// reference; with the camera held and the clock moved the surface's own motion appears, and with
// both held it is gone again, which is the second pool holding last frame's shape and not this
// frame's. Fails without the second write (the clock's step would leave every vector zero).
TEST_CASE("motion: a deformed surface's pixels are measured from last frame's shape") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  ScopedTunable inputs("renderer.reconstruction.inputs", "true");
  SceneDesc desc;
  desc.meshes.push_back("");
  RenderSettings settings = plain_settings();
  settings.deform = true;
  settings.deform_kind = gfx::k_deform_wave;
  settings.deform_amplitude = 0.04f;
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, desc, settings), rig.error);
  REQUIRE(rig.resolved.deform_pass);
  CHECK(rig.renderer.motion_bytes() > rig.scene.deform_pool_bytes());  // the second pool is in it

  std::string why;
  FrameDesc frame;
  frame.camera = orbit_camera_at(rig.data.center, rig.data.radius, 22.0f, 0.4f, k_orbit_pitch);
  frame.frame_index = 7;
  frame.history_reset = true;
  Shot first;
  REQUIRE_MESSAGE(shoot(rig, frame, first, why), why);

  // The clock held, the camera moved: the still scene's vectors, through the deformed path.
  frame.history_reset = false;
  const f64 step = static_cast<f64>(rig.data.radius) * 0.02;
  frame.camera.position += DVec3{step, step * 0.5, -step};
  Shot second;
  REQUIRE_MESSAGE(shoot(rig, frame, second, why), why);
  const auto covered = [](const Shot& shot) {
    return [&shot](u32 p) { return shot.frame.depth[p] != 0.0f; };
  };
  u32 counted = 0;
  f64 longest = 0.0;
  f64 worst = worst_error(second, first, covered(second), still(second, first), counted, longest);
  MESSAGE("the clock held, the camera moved: worst "
          << worst << " px over " << counted << " pixels, the longest vector " << longest << " px");
  CHECK(counted > k_width * k_height / 8);  // the fixture's premise: a fifth of the picture
  CHECK(longest > 1.0);
  CHECK(worst <= k_tolerance_px);

  // The camera held, the clock moved a third of a second: the surface's own motion.
  frame.frame_index = 27;
  Shot third;
  REQUIRE_MESSAGE(shoot(rig, frame, third, why), why);
  u32 moving = 0;
  f64 sum = 0.0;
  for (u32 p = 0; p < k_width * k_height; ++p) {
    if (third.frame.depth[p] == 0.0f) continue;
    const f64 length = std::hypot(static_cast<f64>(third.frame.motion[p * 2]),
                                  static_cast<f64>(third.frame.motion[p * 2 + 1]));
    sum += length;
    moving += length > 0.05 ? 1u : 0u;
  }
  MESSAGE("the camera held, the clock moved: " << moving << " of " << counted
                                               << " covered pixels moved more than 0.05 px, mean "
                                               << sum / counted << " px");
  CHECK(moving * 4 > counted);

  // Both held: last frame's shape is this frame's, and nothing moves.
  Shot fourth;
  REQUIRE_MESSAGE(shoot(rig, frame, fourth, why), why);
  worst = worst_error(fourth, third, covered(fourth), still(fourth, third), counted, longest);
  MESSAGE("both held: worst " << worst << " px");
  CHECK(worst <= k_tolerance_px);
}

// ---- deformed instances against their deformers' CPU mirrors ----------------------------------
//
// The reference for a deformed pixel is built without the pools: the triangle the ids name, its
// corners deformed on the CPU by the deformer's own mirror for this frame's inputs and for last
// frame's, the pixel's ray met with the first triangle in double, and the point carried to the
// second by its barycentrics. The pass reads the same corners out of its two pools, so the two
// agree to the pools' float rounding and the half float's step, and a "last frame" that is really
// this frame's (the other place's region rewritten, or never read) leaves the deformer's whole
// motion as the error.
namespace {

struct D3 {
  f64 x = 0.0;
  f64 y = 0.0;
  f64 z = 0.0;
};
D3 operator+(D3 a, D3 b) { return D3{a.x + b.x, a.y + b.y, a.z + b.z}; }
D3 operator-(D3 a, D3 b) { return D3{a.x - b.x, a.y - b.y, a.z - b.z}; }
D3 operator*(D3 a, f64 s) { return D3{a.x * s, a.y * s, a.z * s}; }
f64 dot3(D3 a, D3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
D3 cross3(D3 a, D3 b) {
  return D3{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

// The mesh's rest pose as the pool reads it: off its 16-bit grid.
Vector<Vec3> grid_positions(const geometry::ClusterMesh& mesh) {
  Vector<Vec3> out(mesh.vertices.size());
  for (u32 v = 0; v < out.size(); ++v)
    out[v] = geometry::dequantize_position(mesh, v);
  return out;
}

// Mesh-space positions placed by `instance` in the space of a frame whose eye is `eye` (the eye at
// the origin), through the matrix the renderer itself builds for that eye.
Vector<D3> placed(std::span<const Vec3> positions, const gfx::InstanceDesc& instance,
                  const WorldPos& eye) {
  Camera camera;
  camera.position = eye;
  const M4 to_frame = widen(gfx::instance_matrix(instance, frame_eye(camera)));
  const u32 count = static_cast<u32>(positions.size());
  Vector<D3> out(count);
  for (u32 v = 0; v < count; ++v) {
    const f64 p[4] = {static_cast<f64>(positions[v].x), static_cast<f64>(positions[v].y),
                      static_cast<f64>(positions[v].z), 1.0};
    f64 q[4];
    apply(to_frame, p, q);
    out[v] = D3{q[0], q[1], q[2]};
  }
  return out;
}

// The worst difference, in pixels, between the pass's vectors and the mirror's over the pixels of
// `instance`. `now_corners` are the mesh's vertices as this frame deformed and placed them, in its
// space; `then_corners` as last frame's inputs did, in last frame's.
f64 worst_deformed(const Shot& now, const Shot& before, u32 instance,
                   const geometry::ClusterMesh& mesh, const Vector<D3>& now_corners,
                   const Vector<D3>& then_corners, u32& counted, f64& longest, f64& worst_sine) {
  worst_sine = 1.0;
  const M4 inverse = inverse_of(widen(now.view.view_proj));
  f64 worst = 0.0;
  counted = 0;
  longest = 0.0;
  for (u32 y = 0; y < k_height; ++y) {
    for (u32 x = 0; x < k_width; ++x) {
      const u32 p = y * k_width + x;
      const u32* id = &now.frame.ids[u64{p} * k_id_words];
      if (id[0] != instance || id[1] >= mesh.clusters.size()) continue;
      const geometry::ClusterDesc& cluster = mesh.clusters[id[1]];
      const u32 packed = mesh.triangles[cluster.triangle_offset + id[2]];
      D3 a[3];
      D3 b[3];
      for (u32 k = 0; k < 3; ++k) {
        const u32 v = cluster.vertex_offset + geometry::ClusterMesh::unpack(packed, k);
        a[k] = now_corners[v];
        b[k] = then_corners[v];
      }
      // The pixel's ray (the eye is the origin) met with the triangle's plane.
      f64 ray[4];
      point_of(now, inverse, x, y, ray);
      if (ray[3] == 0.0) continue;
      const D3 dir{ray[0] / ray[3], ray[1] / ray[3], ray[2] / ray[3]};
      const D3 e1 = a[1] - a[0];
      const D3 e2 = a[2] - a[0];
      const D3 normal = cross3(e1, e2);
      const f64 facing = dot3(normal, dir);
      if (facing == 0.0) continue;
      const D3 d = dir * (dot3(normal, a[0]) / facing) - a[0];
      const f64 d11 = dot3(e1, e1);
      const f64 d12 = dot3(e1, e2);
      const f64 d22 = dot3(e2, e2);
      const f64 denom = d11 * d22 - d12 * d12;
      if (!(denom > 0.0)) continue;
      const f64 v = (d22 * dot3(d, e1) - d12 * dot3(d, e2)) / denom;
      const f64 w = (d11 * dot3(d, e2) - d12 * dot3(d, e1)) / denom;
      const D3 then = b[0] * (1.0 - v - w) + b[1] * v + b[2] * w;
      const f64 was[4] = {then.x, then.y, then.z, 1.0};
      f64 mx = 0.0;
      f64 my = 0.0;
      if (!expected_motion(now, before, was, x, y, mx, my)) continue;
      const f64 ex = static_cast<f64>(now.frame.motion[p * 2]) - mx;
      const f64 ey = static_cast<f64>(now.frame.motion[p * 2 + 1]) - my;
      const f64 error = std::sqrt(ex * ex + ey * ey);
      if (error > worst) {
        worst = error;
        // Where it was: the sine of the triangle's angle at its first corner says how much of a
        // sliver it is, which is what float barycentrics lose bits to.
        worst_sine = std::sqrt(dot3(normal, normal) / (d11 * d22));
      }
      longest = std::max(longest, std::sqrt(mx * mx + my * my));
      ++counted;
    }
  }
  return worst;
}

// A two-bone bar (the skinning fixture of renderer_tests.cpp, smaller): a square column from y = 0
// to y = 2, its rings bound root to tip by height, so a turn of the tip joint bends the top half.
struct SkinnedBar {
  anim::Skeleton skeleton;
  Vector<Vec3> positions;
  Vector<geometry::SkinBinding> bindings;
  Vector<u32> indices;
  static constexpr u32 k_rings = 17;
  static constexpr f32 k_height = 2.0f;
  static constexpr f32 k_half = 0.25f;
};

void build_skinned_bar(SkinnedBar& bar) {
  bar.skeleton.resize(2);
  bar.skeleton.names[0] = "root";
  bar.skeleton.names[1] = "tip";
  bar.skeleton.parents[0] = anim::k_no_joint;
  bar.skeleton.parents[1] = 0;
  bar.skeleton.local_bind[0] = Transform3::identity();
  bar.skeleton.local_bind[1] = Transform3::identity();
  bar.skeleton.local_bind[1].position = Vec3{0.0f, 0.5f * SkinnedBar::k_height, 0.0f};
  anim::compute_inverse_bind(bar.skeleton);
  const f32 h = SkinnedBar::k_half;
  const Vec3 ring[4] = {Vec3{-h, 0, -h}, Vec3{h, 0, -h}, Vec3{h, 0, h}, Vec3{-h, 0, h}};
  for (u32 r = 0; r < SkinnedBar::k_rings; ++r) {
    const f32 t = static_cast<f32>(r) / static_cast<f32>(SkinnedBar::k_rings - 1);
    const f32 tip = t < 0.25f ? 0.0f : (t > 0.75f ? 1.0f : (t - 0.25f) * 2.0f);
    const u32 joints[4] = {0, 1, 0, 0};
    const f32 weights[4] = {1.0f - tip, tip, 0.0f, 0.0f};
    const geometry::SkinBinding binding = geometry::make_skin_binding(joints, weights);
    for (const Vec3& c : ring) {
      bar.positions.push_back(Vec3{c.x, t * SkinnedBar::k_height, c.z});
      bar.bindings.push_back(binding);
    }
  }
  for (u32 r = 0; r + 1 < SkinnedBar::k_rings; ++r) {
    for (u32 c = 0; c < 4; ++c) {
      const u32 a = r * 4 + c;
      const u32 b = r * 4 + (c + 1) % 4;
      const u32 tri[6] = {a, a + 4, b, b, a + 4, b + 4};  // counter-clockwise seen from outside
      for (const u32 i : tri)
        bar.indices.push_back(i);
    }
  }
  const u32 top = (SkinnedBar::k_rings - 1) * 4;
  const u32 caps[12] = {0, 2, 1, 0, 3, 2, top, top + 1, top + 2, top, top + 2, top + 3};
  for (const u32 i : caps)
    bar.indices.push_back(i);
}

// The bar as a one-instance `SceneData`, skinned by its two joints, its spheres padded by
// `padding` metres for the bend.
bool make_bar_scene(const SkinnedBar& bar, f32 padding, SceneData& out, std::string& error) {
  geometry::AttributeSource attributes;
  attributes.skin =
      std::span<const geometry::SkinBinding>(bar.bindings.data(), bar.bindings.size());
  attributes.joint_count = bar.skeleton.joint_count();
  if (!geometry::build_cluster_lod(
          std::span<const Vec3>(bar.positions.data(), bar.positions.size()),
          std::span<const u32>(bar.indices.data(), bar.indices.size()),
          geometry::ClusterLodOptions{}, out.lod, &error, attributes)) {
    return false;
  }
  geometry::ClusterMeshPart part;
  part.cluster_count = out.lod.mesh.clusters.size();
  part.leaf_cluster_count = out.lod.level_cluster_counts[0];
  part.quant_origin = out.lod.mesh.quant_origin;
  part.quant_scale = out.lod.mesh.quant_scale;
  out.parts.push_back(part);
  SourceMesh source;
  source.part_material.push_back(-1);
  source.part_of_cluster.resize(part.cluster_count, 0u);
  out.sources.push_back(std::move(source));
  out.mesh_fit.push_back(Mat4::identity());  // what `move_instances` places the mesh by
  gfx::InstanceDesc instance{};
  gfx::set_instance_transform(instance, Mat4::identity());
  instance.first_pair = 0;
  instance.bounds_padding = padding;
  out.pair_count = part.cluster_count;
  out.instances.push_back(instance);
  out.instance_joints.push_back(static_cast<u32>(bar.skeleton.joint_count()));
  out.skinned_instances = 1;
  out.max_joints = static_cast<u32>(bar.skeleton.joint_count());
  update_scene_bounds(out);
  return true;
}

// The bar's skinning matrices for a bend of the tip joint by `degrees` about +z.
void bar_matrices(const SkinnedBar& bar, f32 degrees, Vector<anim::JointMatrix>& out) {
  anim::Pose pose;
  anim::rest_pose(bar.skeleton, pose);
  pose.rotation[1] = quat_from_axis_angle(Vec3{0.0f, 0.0f, 1.0f}, radians(degrees));
  Vector<Mat4> model(bar.skeleton.joint_count(), Mat4::identity());
  anim::local_to_model(bar.skeleton, pose, std::span<Mat4>(model.data(), model.size()));
  out.resize(bar.skeleton.joint_count());
  anim::skinning_matrices(
      std::span<const Mat4>(model.data(), model.size()),
      std::span<const Mat4>(bar.skeleton.inverse_bind.data(), bar.skeleton.inverse_bind.size()),
      std::span<anim::JointMatrix>(out.data(), out.size()));
}

}  // namespace

// ---- the frame's place (frame_places.h; renderer.md, "The frame's place"; R419, T383) ----------
//
// No device and no clock: the rule the race follows from, over every order of accepted and failed
// recordings. A table a later frame reads takes its region from the place, so what is held here is
// held for every such table at once; the device cases below hold that each table is in fact
// addressed by it.

// A frame slot is not a place: nothing makes one from an integer but `place_at`, by name.
static_assert(!std::is_constructible_v<FramePlace, u32>);
static_assert(!std::is_convertible_v<u32, FramePlace>);
static_assert(!std::is_assignable_v<FramePlace&, u32>);
static_assert(std::is_trivially_copyable_v<FramePlace> && sizeof(FramePlace) == sizeof(u32));

namespace {

// What a frame on the card was told to read: its own region, and last frame's where it reads one.
struct OnCard {
  u32 own = 0;
  u32 last = 0;
  bool reads_last = false;
};

// One run of `steps` recordings at `in_flight` frames in flight, recording r failing (recorded
// and never submitted) where bit r of `fails` is set. Returns how many recordings wrote, on the
// host, a region that a frame which could still be on the card was told to read, as its own or as
// last frame's. `begin_frame` waits only for the frame that last had the slot, so the in_flight - 1
// accepted recordings before this one may all be there; with failures between them that is more
// frames than the card can hold, which only makes the rule stricter. `by_slot` takes the regions
// the way they were taken before the place: the frame slot's, which moves on at every recording,
// last frame's read whenever its slot was another.
u32 rewritten_under_reader(u32 in_flight, u32 steps, u32 fails, bool by_slot) {
  FramePlaces places;
  places.reset(in_flight);
  OnCard card[FramePlaces::k_places] = {};  // the accepted recordings, newest first
  u32 flown = 0;
  u32 faults = 0;
  bool slot_any = false;
  u32 slot_last = 0;
  for (u32 r = 0; r < steps; ++r) {
    const u32 slot = r % in_flight;
    OnCard now;
    if (by_slot) {
      now.own = slot;
      now.reads_last = slot_any && slot_last != slot;
      now.last = slot_last;
    } else {
      FramePlace last;
      now.own = places.write().index();
      now.reads_last = places.previous(last);
      now.last = last.index();
    }
    const u32 behind = flown < in_flight - 1 ? flown : in_flight - 1;
    for (u32 b = 0; b < behind; ++b) {
      if (now.own == card[b].own) ++faults;
      if (card[b].reads_last && now.own == card[b].last) ++faults;
    }
    if (((fails >> r) & 1u) != 0) continue;  // never on the card: nothing was told to read it
    for (u32 b = FramePlaces::k_places - 1; b > 0; --b)
      card[b] = card[b - 1];
    card[0] = now;
    ++flown;
    if (by_slot) {
      slot_any = true;
      slot_last = slot;
    } else {
      places.commit();
    }
  }
  return faults;
}

}  // namespace

TEST_CASE("frame places: no recording writes a region a frame on the card was told to read") {
  constexpr u32 k_steps = 12;
  for (u32 in_flight = 1; in_flight <= FramePlaces::k_places; ++in_flight) {
    u32 faults = 0;
    for (u32 fails = 0; fails < (1u << k_steps); ++fails)
      faults += rewritten_under_reader(in_flight, k_steps, fails, false);
    CAPTURE(in_flight);
    CHECK(faults == 0u);
  }
  // The count has teeth: by frame slot the rule breaks at two frames in flight (T383, R419) and
  // at three (the deform table's guard had no count), and cannot at one.
  CHECK(rewritten_under_reader(1, k_steps, 0u, true) == 0u);
  CHECK(rewritten_under_reader(2, k_steps, 0u, true) > 0u);
  CHECK(rewritten_under_reader(3, k_steps, 0u, true) > 0u);
}

// Four frames in flight is a count the three places do not hold, whatever the tables: the fourth
// recording writes the first's place, and the first is not waited for. `SceneRenderer::create`
// refuses it for a scene with a place-keyed table by this answer; no device is needed to hold it.
TEST_CASE("frame places: more frames in flight than places is a count no table holds") {
  static_assert(FramePlaces::fits(1) && FramePlaces::fits(FramePlaces::k_places));
  static_assert(!FramePlaces::fits(FramePlaces::k_places + 1));
  FramePlaces places;
  places.reset(FramePlaces::k_places + 1);
  const FramePlace first = places.write();
  for (u32 k = 0; k < FramePlaces::k_places; ++k)
    places.commit();
  CHECK(places.write() == first);  // the place of a recording that may still be on the card
  FramePlace last;
  CHECK_FALSE(places.previous(last));  // and last frame's is not handed over either
  CHECK_FALSE(FramePlaces::fits(FramePlaces::k_places + 1));
}

TEST_CASE("frame places: a failed recording is written again where it was and last frame's stays") {
  FramePlaces places;
  places.reset(2);
  FramePlace last;
  CHECK_FALSE(places.previous(last));  // no frame yet
  const FramePlace a = places.write();
  CHECK(a == place_at(0));
  CHECK(places.write() == a);  // the same answer until the commit
  places.commit();
  REQUIRE(places.previous(last));
  CHECK(last == a);
  const FramePlace b = places.write();
  CHECK_FALSE(b == a);
  CHECK(FramePlaces::before(b) == a);
  // B's recording fails, or the queue refuses it: no commit. The frame drawn after it writes B's
  // place again, and last frame's is still A's, which nothing has written since A.
  CHECK(places.write() == b);
  REQUIRE(places.previous(last));
  CHECK(last == a);
  places.commit();
  const FramePlace c = places.write();
  CHECK_FALSE(c == a);
  CHECK_FALSE(c == b);
  CHECK(places.commits() == 2u);
  REQUIRE(places.previous(last));
  CHECK(last == b);

  // As many frames in flight as places: last frame's place is never handed over.
  places.reset(FramePlaces::k_places);
  for (u32 k = 0; k < 2 * FramePlaces::k_places; ++k) {
    CHECK_FALSE(places.previous(last));
    places.commit();
  }
  // One frame in flight: no frame is on the card while another is recorded, so it always is.
  places.reset(1);
  CHECK_FALSE(places.previous(last));
  places.commit();
  CHECK(places.previous(last));
  // A renderer made again starts again: nothing committed, the first place.
  places.reset(2);
  CHECK(places.commits() == 0u);
  CHECK(places.frames_in_flight() == 2u);
  CHECK_FALSE(places.previous(last));
  CHECK(places.write() == place_at(0));
}

// ---- R421: a buffer the frame before read is imported naming that read -------------------------
//
// No device: a graph of imports compiles without one (gfx's "a declared write names the read in
// its barriers" is the form). `import_kept` (motion_pass.h) is the import `record_frame` makes of
// the visibility buffer, the motion buffer and its depths with the inputs on: the frame before
// read them as last frame's at the compute stage, and the frame before that one's resolve read the
// visibility buffer at the fragment stage. The graph puts no barrier before a first write behind
// an import that names no last use, so the first write of each (the "reset" pass's fill in a
// rasterized frame, the "trace" pass in a traced one, the "motion" pass) must be given one by the
// import. Import them naming nothing again and the first three counts below fall to 0, 0 and 1.
TEST_CASE("motion: the first write of a buffer the frame before read waits for that read") {
  using gfx::MemoryAccess;
  using gfx::PipelineStage;
  gfx::Device device;  // never opened: compile() touches no device for imported resources
  gfx::BufferResource fake{};
  fake.size = 256;
  gfx::RenderGraph graph(device);
  const gfx::RgBuffer filled = import_kept(graph, "visibility of a rasterized frame", fake, true);
  const gfx::RgBuffer traced = import_kept(graph, "visibility of a traced frame", fake, true);
  const gfx::RgBuffer motion = import_kept(graph, "motion", fake, true);
  const gfx::RgBuffer plain = import_kept(graph, "visibility without the inputs", fake, false);
  auto add = [&](const char* name, gfx::PassKind kind, auto&& setup) {
    graph.add_pass(name, kind, setup, [](gfx::CommandList, gfx::RenderGraph&) {});
  };
  add("reset", gfx::PassKind::Transfer, [&](gfx::PassBuilder& b) {
    b.write(filled, gfx::Access::TransferWrite);
    b.write(plain, gfx::Access::TransferWrite);
  });
  add("trace", gfx::PassKind::Compute,
      [&](gfx::PassBuilder& b) { b.write(traced, gfx::Access::ComputeWrite); });
  add("motion", gfx::PassKind::Compute, [&](gfx::PassBuilder& b) {
    b.read(traced, gfx::Access::ComputeRead);
    b.write(motion, gfx::Access::ComputeWrite);
  });
  std::string error;
  REQUIRE_MESSAGE(graph.compile(&error), error);
  const PipelineStage readers = PipelineStage::ComputeShader | PipelineStage::FragmentShader;
  auto has = [](MemoryAccess mask, MemoryAccess bits) { return (mask & bits) == bits; };
  // reset: the fill of the kept buffer stands behind every compute and fragment read before it;
  // the import that names nothing gives the same pass's other fill no barrier, as it always did.
  REQUIRE(graph.pass_barrier_count(0) == 1);
  CHECK(graph.pass_barrier(0, 0).src_stage == readers);
  CHECK(has(graph.pass_barrier(0, 0).src_access, MemoryAccess::MemoryRead));
  CHECK(has(graph.pass_barrier(0, 0).dst_access, MemoryAccess::TransferWrite));
  // trace: a traced frame fills nothing, and its first write is the trace's own.
  REQUIRE(graph.pass_barrier_count(1) == 1);
  CHECK(graph.pass_barrier(1, 0).src_stage == readers);
  CHECK(graph.pass_barrier(1, 0).dst_stage == PipelineStage::ComputeShader);
  // motion: behind this frame's write of the visibility buffer, in the order declared, and then
  // the motion buffer's own first write behind the frame before's reads of it.
  REQUIRE(graph.pass_barrier_count(2) == 2);
  CHECK(graph.pass_barrier(2, 0).src_stage == PipelineStage::ComputeShader);
  CHECK(graph.pass_barrier(2, 1).src_stage == readers);
  CHECK(has(graph.pass_barrier(2, 1).src_access, MemoryAccess::MemoryRead));
  CHECK(graph.pass_barrier(2, 1).dst_stage == PipelineStage::ComputeShader);
  CHECK(graph.stats().buffer_barriers == 4);
  graph.reset();
}

// W241, no device: the LOD table where the live bodies' fit writes it. The write is the frame's
// first use and stands behind the frame before's culls, which read it, and that frame's own fit;
// the first cull stands behind the write. Import the table naming nothing and the fit has no
// barrier; leave it out of the cull's reads and the cull has none.
TEST_CASE("renderer: the live bodies' fit waits for the last frame's culls, and this one's for it") {
  using gfx::MemoryAccess;
  using gfx::PipelineStage;
  gfx::Device device;  // never opened: compile() touches no device for imported resources
  gfx::BufferResource fake{};
  fake.size = 256;
  auto has = [](MemoryAccess mask, MemoryAccess bits) { return (mask & bits) == bits; };
  gfx::RenderGraph graph(device);
  const gfx::RgBuffer lods = import_lod_table(graph, "scene lods", fake);
  graph.add_pass(
      "live fit write", gfx::PassKind::Compute,
      [&](gfx::PassBuilder& b) { b.write(lods, gfx::Access::ComputeWrite); },
      [](gfx::CommandList, gfx::RenderGraph&) {});
  graph.add_pass(
      "cull", gfx::PassKind::Compute,
      [&](gfx::PassBuilder& b) { b.read(lods, gfx::Access::ComputeRead); },
      [](gfx::CommandList, gfx::RenderGraph&) {});
  std::string error;
  REQUIRE_MESSAGE(graph.compile(&error), error);
  for (u32 pass = 0; pass < 2; ++pass) {
    CAPTURE(pass);
    REQUIRE(graph.pass_barrier_count(pass) == 1);
    CHECK(graph.pass_barrier(pass, 0).src_stage == PipelineStage::ComputeShader);
    CHECK(has(graph.pass_barrier(pass, 0).src_access, MemoryAccess::ShaderStorageWrite));
    CHECK(graph.pass_barrier(pass, 0).dst_stage == PipelineStage::ComputeShader);
  }
  CHECK(has(graph.pass_barrier(0, 0).src_access, MemoryAccess::ShaderStorageRead));
  CHECK(has(graph.pass_barrier(1, 0).dst_access, MemoryAccess::ShaderStorageRead));
  graph.reset();
}

// A skinned actor walking: each frame its tip joint bends further and the instance takes a step,
// under a still camera, so a pixel's motion is its bones' and its step's together. Three frames
// with two in flight: the second reads the first's bone matrices out of place 0's region while it
// draws from place 1's, and the third from place 2's. Fails if the pool's second write reads
// this frame's matrices (the bend's motion, up to pixels, is left as the error), and without the
// moved table (the step's). Drawn by the mesh path and again by the vertex tier's indexed draw
// (`RasterMode::Vertex`, which every card takes when asked), whose visibility buffers are the same.
// A card with no mesh shaders resolves the mesh leg to the vertex tier, which the second leg flies
// anyway, so that leg says it skipped and the vertex leg proves the rest there.
static void walking_actor(const gfx::Device& device, RasterMode raster) {
  ScopedTunable inputs("renderer.reconstruction.inputs", "true");
  SkinnedBar bar;
  build_skinned_bar(bar);
  Rig rig;
  // A bend of the top metre by 40 degrees moves no vertex 0.7 m; a metre of padding holds it.
  REQUIRE_MESSAGE(make_bar_scene(bar, 1.0f, rig.data, rig.error), rig.error);
  RenderSettings settings = plain_settings();
  settings.raster = raster;
  REQUIRE_MESSAGE(rig.finish(device, settings), rig.error);
  if (raster == RasterMode::Hardware && !device.features().mesh_shader) {
    REQUIRE(rig.resolved.vertex_path);
    MESSAGE("mesh skipped: no mesh shaders on this device");
    return;
  }
  REQUIRE(rig.resolved.vertex_path == (raster == RasterMode::Vertex));
  REQUIRE(rig.resolved.deform_pass);
  REQUIRE(rig.renderer.frames_in_flight() == 2);
  const geometry::ClusterMesh& mesh = rig.data.lod.mesh;
  REQUIRE(mesh.skin.size() == mesh.vertices.size());
  const Vector<Vec3> rest = grid_positions(mesh);
  const InstanceJoints runs[1] = {{0u, 2u}};  // the bar's two joints
  // From +z, where a bend about +z is a sideways swing on the picture.
  const Camera camera =
      orbit_camera_at(rig.data.center, rig.data.radius, 30.0f, radians(90.0f), k_orbit_pitch);

  std::string why;
  Shot shots[3];
  Vector<D3> corners[3];
  for (u32 k = 0; k < 3; ++k) {
    if (k > 0) {
      SceneInstance step;
      step.transform.position = Vec3{0.06f * static_cast<f32>(k), 0.0f, 0.02f};
      step.joints = 2;
      step.bounds_padding = 1.0f;
      const u32 index = 0;
      REQUIRE_MESSAGE(rig.renderer.move_instances(std::span<const u32>(&index, 1),
                                                  std::span<const SceneInstance>(&step, 1), &why),
                      why);
    }
    Vector<anim::JointMatrix> matrices;
    bar_matrices(bar, 10.0f + 15.0f * static_cast<f32>(k), matrices);
    FrameDesc frame;
    frame.camera = camera;
    frame.joints = std::span<const anim::JointMatrix>(matrices.data(), matrices.size());
    frame.instance_joints = std::span<const InstanceJoints>(runs, 1);
    frame.history_reset = k == 0;
    REQUIRE_MESSAGE(shoot(rig, frame, shots[k], why), why);
    const gfx::InstanceDesc* placed_now = rig.scene.instance_record(0);
    REQUIRE(placed_now != nullptr);
    Vector<Vec3> skinned(rest.size());
    anim::skin_positions(std::span<const Vec3>(rest.data(), rest.size()),
                         std::span<const geometry::SkinBinding>(mesh.skin.data(), mesh.skin.size()),
                         std::span<const anim::JointMatrix>(matrices.data(), matrices.size()),
                         std::span<Vec3>(skinned.data(), skinned.size()));
    corners[k] =
        placed(std::span<const Vec3>(skinned.data(), skinned.size()), *placed_now, shots[k].eye);
  }
  for (u32 k = 1; k < 3; ++k) {
    u32 counted = 0;
    f64 longest = 0.0;
    f64 sine = 1.0;
    const f64 worst = worst_deformed(shots[k], shots[k - 1], 0, mesh, corners[k], corners[k - 1],
                                     counted, longest, sine);
    MESSAGE(std::string(raster_name(raster))
            << ", step " << k << ": worst " << worst << " px (a triangle of "
            << "corner sine " << sine << ") over " << counted << " pixels, the longest vector "
            << longest << " px");
    CHECK(counted > 200);
    CHECK(longest > 1.0);
    CHECK(longest < 16.0);  // the tolerance's premise: a half float's step is 1/128 px under 16
    CHECK(worst <= k_tolerance_px);
  }
}

TEST_CASE("motion: a walking skinned actor's pixels follow its bones and its steps") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  walking_actor(gpu.device, RasterMode::Hardware);
  walking_actor(gpu.device, RasterMode::Vertex);
}

// ---- R419: the tables a later frame reads are addressed by the frame's place ------------------
//
// The motion captures above wait for the card each frame, so they can never see a region written
// under a frame still on it, and a case that tried to catch the race by timing would be the flake
// it is meant to prevent. These hold the bookkeeping the race follows from, which no clock
// decides: which bytes a recording writes on the host, against which the frames that could still
// be on the card were told to read. `GpuScene::joints`, `deform_frames` and `morph_weights` are
// host-visible, so a recording's write is seen as the regions whose bytes changed.

// A place-keyed table hands a region over for a place and for nothing an integer converts to: the
// call with a frame slot does not compile. (Written as concepts: an ill-formed call outside a
// template is an error, not false.)
template <class S, class P>
concept names_table_region = requires(S& s, P p) {
  s.deform_frame(p);
  s.deform_frame_address(p);
  s.joint_slot(p);
  s.joint_slot_address(p);
  s.morph_weight_slot(p);
  s.morph_weight_slot_address(p);
  s.water_live_grid_address(p, 0u);
  s.water_live_cache(p, 0u);
};
template <class S, class P>
concept sets_live_source = requires(const S& s, P p) {
  s.set_water_live_source(0u, u64{0}, u64{0}, p);
};
static_assert(names_table_region<GpuScene, FramePlace>);
static_assert(!names_table_region<GpuScene, u32>);
static_assert(sets_live_source<GpuScene, FramePlace>);
static_assert(!sets_live_source<GpuScene, u32>);

namespace {

// The regions of a place-keyed buffer (`FramePlaces::k_places` of `region` bytes each) in which
// any byte differs from the copy in `before`, a bit a region.
u32 regions_written(const gfx::BufferResource& buffer, u64 region, const Vector<u8>& before) {
  const u8* now = static_cast<const u8*>(buffer.mapped);
  u32 bits = 0;
  for (u32 p = 0; p < FramePlaces::k_places; ++p) {
    if (std::memcmp(now + p * region, before.data() + p * region, region) != 0) bits |= 1u << p;
  }
  return bits;
}

// The places `recordings` recordings write, the first of them `first`, a bit a place.
u32 places_told(FramePlace first, u64 recordings) {
  u32 bits = 0;
  for (u64 r = 0; r < recordings && r < FramePlaces::k_places; ++r)
    bits |= 1u << ((first.index() + static_cast<u32>(r)) % FramePlaces::k_places);
  return bits;
}

// The skinned bar bending further each frame for `k_frames` frames at `in_flight` frames in
// flight. Each frame's write of the bone matrices lands in the region of the place the renderer
// said it would write, and with one recording a frame that is neither of the two regions before
// it. At two in flight the second write is given last frame's table; at three it is not.
void bones_by_place(const gfx::Device& device, u32 in_flight) {
  CAPTURE(in_flight);
  ScopedTunable inputs("renderer.reconstruction.inputs", "true");
  SkinnedBar bar;
  build_skinned_bar(bar);
  Rig rig;
  REQUIRE_MESSAGE(make_bar_scene(bar, 1.0f, rig.data, rig.error), rig.error);
  REQUIRE_MESSAGE(rig.finish(device, plain_settings(), in_flight), rig.error);
  REQUIRE(rig.resolved.deform_pass);
  REQUIRE(rig.renderer.frames_in_flight() == in_flight);
  REQUIRE(rig.scene.skinned());
  REQUIRE(rig.scene.joints.mapped != nullptr);
  const u64 region = rig.scene.joint_bytes();
  MESSAGE("bone matrices: " << region << " bytes a region, " << rig.scene.joints.size
                            << " in the buffer; deform table " << rig.scene.deform_frames.size);
  const InstanceJoints runs[1] = {{0u, 2u}};
  const Camera camera =
      orbit_camera_at(rig.data.center, rig.data.radius, 30.0f, radians(90.0f), k_orbit_pitch);
  constexpr u32 k_frames = 8;
  u32 written[k_frames] = {};
  u64 recordings[k_frames] = {};
  Vector<u8> before(static_cast<u32>(region * FramePlaces::k_places));
  u32 held = 0;
  for (u32 k = 0; k < k_frames; ++k) {
    CAPTURE(k);
    Vector<anim::JointMatrix> matrices;
    bar_matrices(bar, 5.0f + 4.0f * static_cast<f32>(k), matrices);
    FrameDesc frame;
    frame.camera = camera;
    frame.joints = std::span<const anim::JointMatrix>(matrices.data(), matrices.size());
    frame.instance_joints = std::span<const InstanceJoints>(runs, 1);
    frame.frame_index = k;
    frame.history_reset = k == 0;
    std::memcpy(before.data(), rig.scene.joints.mapped, before.size());
    const FramePlace told = rig.renderer.frame_places().write();
    const u64 commits = rig.renderer.frame_places().commits();
    std::string why;
    REQUIRE_MESSAGE(rig.renderer.render_offscreen(frame, &why), why);
    recordings[k] = rig.renderer.frame_places().commits() - commits;
    REQUIRE(recordings[k] >= 1);
    written[k] = regions_written(rig.scene.joints, region, before);
    // Where the renderer said the recordings would write, and nowhere else: by the place.
    CHECK(written[k] == places_told(told, recordings[k]));
    if (k >= 1) CHECK(rig.renderer.motion_reads_last_inputs() == (in_flight < 3));
    if (k < 2 || recordings[k] != 1 || recordings[k - 1] != 1 || recordings[k - 2] != 1) continue;
    CHECK((written[k] & written[k - 1]) == 0u);  // what the frame in flight reads as its own
    CHECK((written[k] & written[k - 2]) == 0u);  // and what its second write reads as last frame's
    ++held;
  }
  CHECK(held >= 4u);  // a frame is one recording once the first frames' growth is over
}

}  // namespace

TEST_CASE("motion: no frame in flight rewrites the bones last frame's are read from") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  bones_by_place(gpu.device, 2);
  bones_by_place(gpu.device, 3);
}

// The pose weights (R419's third table): a morphed instance's pose half is written each frame
// into the region of the frame's place, and its record's `weights` word names that region, so the
// next frame's second pool write reads it as last frame's. The static half is written only by a
// recording whose place is owed a change of it (R425), so with none a recording shows as the one
// region whose pose half changed.
namespace {

// The morph sphere of `geometry::stress_mesh.h` as a one-instance `SceneData`, with its channels:
// `renderer_tests.cpp`'s `make_morph_scene` and `morph_rig`, which are local to that file.
bool make_morph_ball(const geometry::MorphFixtureMesh& source, SceneData& out,
                     std::string& error) {
  geometry::AttributeSource attributes;
  attributes.normals = std::span<const Vec3>(source.normals.data(), source.normals.size());
  attributes.uvs = std::span<const Vec2>(source.uvs.data(), source.uvs.size());
  attributes.morph =
      std::span<const geometry::MorphChannelSource>(source.morph.data(), source.morph.size());
  if (!geometry::build_cluster_lod(
          std::span<const Vec3>(source.positions.data(), source.positions.size()),
          std::span<const u32>(source.indices.data(), source.indices.size()),
          geometry::ClusterLodOptions{}, out.lod, &error, attributes)) {
    return false;
  }
  geometry::ClusterMeshPart part;
  part.cluster_count = out.lod.mesh.clusters.size();
  part.leaf_cluster_count = out.lod.level_cluster_counts[0];
  part.quant_origin = out.lod.mesh.quant_origin;
  part.quant_scale = out.lod.mesh.quant_scale;
  part.morph_channel_count = out.lod.mesh.morph_channels.size();
  out.parts.push_back(part);
  SourceMesh mesh_source;
  mesh_source.part_material.push_back(-1);
  mesh_source.part_of_cluster.resize(part.cluster_count, 0u);
  out.sources.push_back(std::move(mesh_source));
  gfx::InstanceDesc instance{};
  gfx::set_instance_transform(instance, Mat4::identity());
  instance.first_pair = 0;
  out.pair_count = part.cluster_count;
  out.instances.push_back(instance);
  out.instance_joints.push_back(0u);
  update_scene_bounds(out);
  return true;
}

// The morph sphere with its pose weights a step further each frame for `k_frames` frames at
// `in_flight` frames in flight: each recording's write of the pose half lands in the region of the
// place the renderer said it would write, and with one recording a frame that is neither of the
// two regions before it. With `statics` the pose stays at zero and the instance's static weights
// step instead, through `set_instance_morph_weights` between two frames, as a slider does (R425):
// the change itself moves no byte of any region, and each region is told by its own recording.
void weights_by_place(const gfx::Device& device, u32 in_flight, bool statics = false) {
  CAPTURE(in_flight);
  CAPTURE(statics);
  ScopedTunable inputs("renderer.reconstruction.inputs", "true");
  geometry::MorphFixtureOptions options;
  options.segments = 48;
  options.rings = 24;
  options.channels = 4;
  options.falloff = 0.4f;
  options.amplitude = 0.25f;
  geometry::MorphFixtureMesh source;
  geometry::build_morph_sphere(options, source);
  Rig rig;
  REQUIRE_MESSAGE(make_morph_ball(source, rig.data, rig.error), rig.error);
  REQUIRE_MESSAGE(rig.finish(device, plain_settings(), in_flight), rig.error);
  REQUIRE(rig.resolved.deform_pass);
  REQUIRE(rig.renderer.frames_in_flight() == in_flight);
  REQUIRE(rig.scene.morphed());
  REQUIRE_FALSE(rig.scene.skinned());
  REQUIRE(rig.scene.morph_weights.mapped != nullptr);
  const u32 channels = rig.scene.morph_channel_count();
  REQUIRE(channels == 4u);
  const u64 region = rig.scene.morph_weight_floats() * sizeof(f32);
  REQUIRE(region >= u64{2} * channels * sizeof(f32));  // two halves a record
  REQUIRE(rig.scene.morph_weights.size >= region * FramePlaces::k_places);
  MESSAGE("pose weights: " << region << " bytes a region, " << rig.scene.morph_weights.size
                           << " in the buffer, " << channels << " channels");
  const Camera camera =
      orbit_camera_at(rig.data.center, rig.data.radius, 6.0f, radians(90.0f), k_orbit_pitch);
  constexpr u32 k_frames = 8;
  u32 written[k_frames] = {};
  u64 recordings[k_frames] = {};
  Vector<u8> before(static_cast<u32>(region * FramePlaces::k_places));
  Vector<f32> pose(channels, 0.0f);
  u32 held = 0;
  for (u32 k = 0; k < k_frames; ++k) {
    CAPTURE(k);
    // No two frames' spans alike, so a region's bytes change whenever a recording writes it.
    for (u32 c = 0; c < channels; ++c)
      pose[c] = 0.05f * static_cast<f32>(k + 1) + 0.01f * static_cast<f32>(c);
    FrameDesc frame;
    frame.camera = camera;
    if (!statics) frame.morph_weights = std::span<const f32>(pose.data(), pose.size());
    frame.frame_index = k;
    frame.history_reset = k == 0;
    std::memcpy(before.data(), rig.scene.morph_weights.mapped, before.size());
    std::string why;
    if (statics) {
      REQUIRE_MESSAGE(rig.renderer.set_instance_morph_weights(
                          0u, std::span<const f32>(pose.data(), pose.size()), &why),
                      why);
      // Every region may be a frame's still on the card: none is written here. (Before R425 all
      // three were.)
      CHECK(regions_written(rig.scene.morph_weights, region, before) == 0u);
    }
    const FramePlace told = rig.renderer.frame_places().write();
    const u64 commits = rig.renderer.frame_places().commits();
    REQUIRE_MESSAGE(rig.renderer.render_offscreen(frame, &why), why);
    recordings[k] = rig.renderer.frame_places().commits() - commits;
    REQUIRE(recordings[k] >= 1);
    written[k] = regions_written(rig.scene.morph_weights, region, before);
    // Where the renderer said the recordings would write, and nowhere else: by the place.
    CHECK(written[k] == places_told(told, recordings[k]));
    if (k >= 1) CHECK(rig.renderer.motion_reads_last_inputs() == (in_flight < 3));
    if (k < 2 || recordings[k] != 1 || recordings[k - 1] != 1 || recordings[k - 2] != 1) continue;
    CHECK((written[k] & written[k - 1]) == 0u);  // what the frame in flight reads as its own
    CHECK((written[k] & written[k - 2]) == 0u);  // and what its second write reads as last frame's
    ++held;
  }
  CHECK(held >= 4u);  // a frame is one recording once the first frames' growth is over
}

}  // namespace

TEST_CASE("motion: no frame in flight rewrites the pose weights last frame's are read from") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  weights_by_place(gpu.device, 2);
}

// ---- R425: an instance's static weights, changed between two frames ----------------------------

TEST_CASE("motion: a changed static shape is written by the recording whose place it is") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  weights_by_place(gpu.device, 2, true);
  weights_by_place(gpu.device, 3, true);
}

namespace {

// A frame step that refuses one recording, after the frame took its cache rebuilds (the steps are
// recorded behind the morph weights in `record_frame`).
struct RefuseOnce {
  bool refuse = false;
  u32 refused = 0;
};

bool refuse_once_step(const FrameStepContext&, void* user, std::string* error) {
  RefuseOnce& step = *static_cast<RefuseOnce*>(user);
  if (!step.refuse) return true;
  step.refuse = false;
  ++step.refused;
  if (error != nullptr) *error = "the test step refused";
  return false;
}

// The morph ball changed to `shape` after its first frames, against a ball loaded with it: the
// pictures are the same words at every place, with the shape cached and with a budget no cache
// fits. A place that was not told the shape draws the old one on its turn. With `refused`, the
// recording after the change is refused behind its rebuild: the next frames still draw the shape.
void changed_equals_loaded(const gfx::Device& device, u32 static_shape_kib, bool refused) {
  CAPTURE(static_shape_kib);
  CAPTURE(refused);
  geometry::MorphFixtureOptions options;
  options.segments = 48;
  options.rings = 24;
  options.channels = 4;
  options.falloff = 0.4f;
  options.amplitude = 0.25f;
  geometry::MorphFixtureMesh source;
  geometry::build_morph_sphere(options, source);
  RenderSettings settings = plain_settings();
  settings.static_shape_kib = static_shape_kib;
  Rig changed;
  REQUIRE_MESSAGE(make_morph_ball(source, changed.data, changed.error), changed.error);
  REQUIRE_MESSAGE(changed.finish(device, settings), changed.error);
  const f32 shape[4] = {1.0f, 0.0f, 0.75f, -0.5f};
  settings.morph_static_weights = {1.0f, 0.0f, 0.75f, -0.5f};
  Rig loaded;
  REQUIRE_MESSAGE(make_morph_ball(source, loaded.data, loaded.error), loaded.error);
  REQUIRE_MESSAGE(loaded.finish(device, settings), loaded.error);
  REQUIRE(changed.scene.static_cached_instances() == (static_shape_kib == 1u ? 0u : 1u));

  FrameDesc frame;
  frame.camera = orbit_camera_at(changed.data.center, changed.data.radius, 6.0f, radians(90.0f),
                                 k_orbit_pitch);
  CaptureChannels channels;
  channels.ids = true;
  channels.depth = true;
  std::string why;
  RefuseOnce step;
  REQUIRE_MESSAGE(
      changed.renderer.add_frame_step(refuse_once_step, nullptr, &step, "test refuse", &why), why);
  CapturedFrame want;
  CapturedFrame old_shape;
  REQUIRE_MESSAGE(loaded.renderer.capture(frame, channels, want, &why), why);
  REQUIRE_MESSAGE(changed.renderer.capture(frame, channels, old_shape, &why), why);
  REQUIRE(want.covered > 1000u);
  u32 moved = 0;
  for (u32 p = 0; p < want.ids.size(); ++p)
    if (want.ids[p] != old_shape.ids[p]) ++moved;
  REQUIRE(moved > 200u);  // the shape is unmistakable, or the check below says nothing

  REQUIRE_MESSAGE(
      changed.renderer.set_instance_morph_weights(0u, std::span<const f32>(shape, 4), &why), why);
  if (refused) {
    step.refuse = true;
    CHECK_FALSE(changed.renderer.render_offscreen(frame, &why));
    REQUIRE(step.refused == 1u);
  }
  // The padding the shape is culled by is an instance record: a refused recording took it off the
  // list and copied nothing, so the recording after it stages it again, and no other does.
  const u64 staged = changed.scene.record_uploads();
  for (u32 k = 0; k < 2 * FramePlaces::k_places; ++k) {
    CAPTURE(k);
    CapturedFrame got;
    REQUIRE_MESSAGE(changed.renderer.capture(frame, channels, got, &why), why);
    CHECK(changed.scene.record_uploads() == staged + 1u);
    REQUIRE(got.ids.size() == want.ids.size());
    REQUIRE(got.depth.size() == want.depth.size());
    u32 ids = 0;
    for (u32 p = 0; p < got.ids.size(); ++p)
      if (got.ids[p] != want.ids[p]) ++ids;
    CHECK(ids == 0u);
    CHECK(std::memcmp(got.depth.data(), want.depth.data(), got.depth.size() * sizeof(f32)) == 0);
  }
  changed.renderer.remove_frame_step(refuse_once_step, &step);
}

}  // namespace

TEST_CASE("motion: a shape changed after the load draws what a scene loaded with it draws") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  changed_equals_loaded(gpu.device, 0u, false);  // cached: one rebuild
  changed_equals_loaded(gpu.device, 1u, false);  // no cache fits a KiB: the weights every frame
  changed_equals_loaded(gpu.device, 0u, true);   // the rebuild's recording refused
}

// The same under the policy that hands the caches to the nearest (shape_cache.h; R25): the entry's
// own block is written again where it stands, and a refused recording's rebuild is made good.
TEST_CASE("motion: a changed shape draws the same under the near cache policy") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const ScopedTunable near_policy("renderer.deform.shape_cache_policy", "near");
  changed_equals_loaded(gpu.device, 0u, false);
  changed_equals_loaded(gpu.device, 1u, false);
  changed_equals_loaded(gpu.device, 0u, true);
}

// Six balls of six shapes three metres apart, with room in the budget for two, against the same six
// with room for all: the camera at one end and then at the other. The two nearest come to hold the
// caches, the rest are counted, and the pictures agree at every frame of the change but for the
// pixels a rounding of the position could move.
TEST_CASE("motion: the near cache policy follows the camera and moves no picture") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  geometry::MorphFixtureOptions options;
  options.segments = 48;
  options.rings = 24;
  options.channels = 4;
  options.falloff = 0.4f;
  options.amplitude = 0.25f;
  geometry::MorphFixtureMesh source;
  geometry::build_morph_sphere(options, source);
  constexpr u32 k_balls = 6;
  const auto build = [&](Rig& rig, u32 static_shape_kib) {
    REQUIRE_MESSAGE(make_morph_ball(source, rig.data, rig.error), rig.error);
    const u32 clusters = rig.data.parts[0].cluster_count;
    for (u32 i = 1; i < k_balls; ++i) {
      gfx::InstanceDesc instance{};
      const Vec3 at{3.0f * static_cast<f32>(i), 0.0f, 0.0f};
      gfx::set_instance_transform(instance, translation(at));
      instance.first_pair = i * clusters;
      rig.data.instances.push_back(instance);
      rig.data.instance_joints.push_back(0u);
    }
    rig.data.pair_count = k_balls * clusters;
    update_scene_bounds(rig.data);
    RenderSettings settings = plain_settings();
    settings.static_shape_kib = static_shape_kib;
    REQUIRE_MESSAGE(rig.finish(gpu.device, settings), rig.error);
    std::string why;
    for (u32 i = 0; i < k_balls; ++i) {
      const f32 k = static_cast<f32>(i);
      const f32 shape[4] = {1.0f - 0.1f * k, 0.2f * k, 0.5f, -0.1f * k};
      REQUIRE_MESSAGE(
          rig.renderer.set_instance_morph_weights(i, std::span<const f32>(shape, 4), &why), why);
    }
  };
  Rig roomy;
  build(roomy, 0u);
  REQUIRE(roomy.scene.static_cached_instances() == k_balls);
  REQUIRE(roomy.scene.static_uncached_instances() == 0u);
  const u64 one = roomy.scene.static_cache_bytes() / k_balls;
  REQUIRE(one > 1024u);  // so that a budget rounded up to a KiB holds two and not three
  const ScopedTunable near_policy("renderer.deform.shape_cache_policy", "near");
  Rig tight;
  build(tight, static_cast<u32>((2 * one + 1023) / 1024));

  CaptureChannels channels;
  channels.ids = true;
  for (const bool far_end : {false, true}) {
    CAPTURE(far_end);
    FrameDesc frame;
    frame.camera.position = WorldPos{far_end ? 21.0 : -6.0, 2.0, 5.0};
    frame.camera.target = WorldPos{7.5, 0.0, 0.0};
    std::string why;
    for (u32 k = 0; k < 8; ++k) {
      CAPTURE(k);
      CapturedFrame want;
      CapturedFrame got;
      REQUIRE_MESSAGE(roomy.renderer.capture(frame, channels, want, &why), why);
      REQUIRE_MESSAGE(tight.renderer.capture(frame, channels, got, &why), why);
      REQUIRE(want.covered > 500u);
      REQUIRE(got.ids.size() == want.ids.size());
      u32 differing = 0;
      for (u32 p = 0; p < got.ids.size(); ++p)
        if (got.ids[p] != want.ids[p]) ++differing;
      CHECK(differing <= want.covered / 100u);
      CHECK(tight.scene.static_cached_instances() + tight.scene.static_uncached_instances() ==
            k_balls);
    }
    CHECK(tight.scene.static_cached_instances() == 2u);
    CHECK(tight.scene.static_uncached_instances() == 4u);
    const u32 nearest = far_end ? k_balls - 1 : 0u;
    CHECK(tight.scene.shape_cache().offset(tight.scene.instance_record(nearest)->deform) !=
          ShapeCache::k_none);
  }
}

// The cull's padding on the frame that plays a weight (morph_bound.h; R25): the record the frame
// uploads holds the bound at its own weights, not the frame before's. By default it is the load's
// until a weight passes 1; under `renderer.deform.pose_bound` it is what the weights need. The
// CPU's table would read the same priced after the frame's records were taken, a frame late on the
// card, so the records the frame itself staged are counted.
TEST_CASE("motion: the frame that plays a morph weight pads its spheres for it") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  geometry::MorphFixtureOptions options;
  options.channels = 2;
  options.falloff = 0.4f;
  options.amplitude = 0.25f;
  geometry::MorphFixtureMesh source;
  geometry::build_morph_sphere(options, source);
  Rig rig;
  REQUIRE_MESSAGE(make_morph_ball(source, rig.data, rig.error), rig.error);
  REQUIRE_MESSAGE(rig.finish(gpu.device, plain_settings()), rig.error);
  const Vector<geometry::MorphChannel>& channels = rig.data.lod.mesh.morph_channels;
  REQUIRE(channels.size() == 2u);
  const f32 a = channels[0].max_displacement;
  const f32 b = channels[1].max_displacement;
  FrameDesc frame;
  frame.camera =
      orbit_camera_at(rig.data.center, rig.data.radius, 6.0f, radians(90.0f), k_orbit_pitch);
  std::string why;
  const auto padding_of = [&](f32 first, f32 second, u64 records) {
    const f32 pose[2] = {first, second};
    frame.morph_weights = std::span<const f32>(pose, 2);
    const u64 staged = rig.scene.record_uploads();
    REQUIRE_MESSAGE(rig.renderer.render_offscreen(frame, &why), why);
    CHECK(rig.scene.record_uploads() - staged == records);
    frame.morph_weights = {};
    const gfx::InstanceDesc* record = rig.scene.instance_record(0);
    REQUIRE(record != nullptr);
    return record->bounds_padding;
  };
  const f32 load = a + b;
  CHECK(padding_of(0.0f, 0.0f, 0u) == load);
  CHECK(padding_of(1.0f, -1.0f, 0u) == load);
  CHECK(padding_of(3.0f, 0.5f, 1u) == (3.0f * a + b) * k_pose_bound_slack);
  CHECK(padding_of(0.0f, 0.0f, 1u) == load);
  const ScopedTunable follow("renderer.deform.pose_bound", "true");
  CHECK(padding_of(0.0f, 0.0f, 1u) == 0.0f);
  CHECK(padding_of(0.5f, 0.0f, 1u) == 0.5f * a * k_pose_bound_slack);
}

#if ENGINE_RENDERER_TESTS_FLORA
// A young palm in a wind of 1.5 from +x, its sway's clock a quarter second on each frame under a
// still camera: every pixel of it follows its part's two poses. The poses are the poser's own
// function run beside the renderer (`flora_pose_instances`, over a tree laid out as `GpuScene`
// lays it out), and a vertex's bend is `gfx::flora_bend`, the stage's mirror. Three frames with
// two in flight, as for the actor: last frame's poses come out of the frame's place's region before
// this frame's (T383). Fails if the second write reads this frame's poses.
TEST_CASE("motion: a swaying tree's pixels follow its parts' poses") {
  const test::TempDir tmp("renderer_motion_palm");
  REQUIRE(tmp.ok());
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  ScopedTunable inputs("renderer.reconstruction.inputs", "true");
  const std::string path = tmp.file("young.flora.json");
  {
    std::ofstream f(path, std::ios::binary);
    f << R"({"species":"date_palm","palm":{"seed":4,"height_m":3.5,"frond_count":10,)"
         R"("leaflet_count":12,"dead_skirt_fronds":3,"triangle_budget":9000}})";
  }
  SceneDesc desc;
  desc.meshes.push_back(path);
  desc.ddc = tmp.file("ddc");
  desc.cache = true;
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, desc, plain_settings()), rig.error);
  REQUIRE(rig.renderer.frames_in_flight() == 2);
  REQUIRE(rig.data.sources.size() == 1);
  const SourceMesh& source = rig.data.sources[0];
  REQUIRE(source.has_motion());
  REQUIRE(rig.scene.flora_stats().instances == 1);
  const geometry::ClusterMesh& mesh = rig.data.lod.mesh;
  REQUIRE(rig.data.parts.size() == 1);
  REQUIRE(rig.data.parts[0].first_vertex == 0);
  REQUIRE(source.motion_vertices.size() == mesh.vertices.size());
  const Vector<Vec3> rest = grid_positions(mesh);

  // The mirror's tree, laid out as `GpuScene::flora_instance` lays the scene's out: the mesh's
  // part table, its rest bounds, the instance's seed from its motion key and its 3x3 inverted.
  FloraMesh tree;
  REQUIRE(flora_mesh(std::span<const geometry::ClusterFileMotionPart>(source.motion_parts.data(),
                                                                      source.motion_parts.size()),
                     std::span<const geometry::ClusterFileStructuralPart>(
                         source.structural_parts.data(), source.structural_parts.size()),
                     source.species, tree));
  Vec3 lo = mesh.vertices[0];
  Vec3 hi = mesh.vertices[0];
  for (const Vec3& v : mesh.vertices) {
    lo = min(lo, v);
    hi = max(hi, v);
  }
  const Vec4 bound{(lo + hi) * 0.5f, length(hi - lo) * 0.5f};
  const gfx::InstanceDesc* placed_tree = rig.scene.instance_record(0);
  REQUIRE(placed_tree != nullptr);
  const gfx::InstanceDesc tree_desc = *placed_tree;
  FloraInstance fi;
  fi.instance = 0;
  fi.mesh = 0;
  fi.first_part = 0;
  const u32 key = rig.data.motion_keys.empty() ? 0u : rig.data.motion_keys[0];
  fi.seed = key * 0x9e3779b9u + 0x632be5abu;
  {
    const Vec3 r0 = tree_desc.rows[0].xyz();
    const Vec3 r1 = tree_desc.rows[1].xyz();
    const Vec3 r2 = tree_desc.rows[2].xyz();
    const Vec3 c0{r0.x, r1.x, r2.x};
    const Vec3 c1{r0.y, r1.y, r2.y};
    const Vec3 c2{r0.z, r1.z, r2.z};
    const f32 det = dot(c0, cross(c1, c2));
    REQUIRE(det != 0.0f);
    const f32 inv = 1.0f / det;
    fi.inverse[0] = cross(c1, c2) * inv;
    fi.inverse[1] = cross(c2, c0) * inv;
    fi.inverse[2] = cross(c0, c1) * inv;
    fi.inverse_scale = tree_desc.scale_max > 0.0f ? 1.0f / tree_desc.scale_max : 1.0f;
  }
  Vector<FloraPartState> state(tree.part_count(), FloraPartState{});
  Vector<gfx::FloraPartPose> poses(tree.part_count(), gfx::FloraPartPose{});
  FloraPoseInputs in;
  in.instances = std::span<FloraInstance>(&fi, 1);
  in.meshes = std::span<const FloraMesh>(&tree, 1);
  in.bounds = std::span<const Vec4>(&bound, 1);
  in.placed = std::span<const gfx::InstanceDesc>(&tree_desc, 1);
  in.state = std::span<FloraPartState>(state.data(), state.size());
  in.region = poses.data();

  Camera camera;
  camera.position = WorldPos{0.0, 2.0, 7.0};
  camera.target = WorldPos{0.0, 2.0, 0.0};
  FrameFlora wind;
  wind.wind_set = true;
  wind.wind_to = Vec2{-1.0f, 0.0f};
  wind.wind_strength = 1.5f;

  std::string why;
  Shot shots[3];
  Vector<D3> corners[3];
  for (u32 k = 0; k < 3; ++k) {
    FrameDesc frame;
    frame.camera = camera;
    frame.frame_index = 60 + k;
    frame.world_time_s = 2.0 + 0.25 * static_cast<f64>(k);
    frame.flora = wind;
    frame.history_reset = k == 0;
    REQUIRE_MESSAGE(shoot(rig, frame, shots[k], why), why);
    FloraPoseFrame pose_frame;
    pose_frame.wind_to = wind.wind_to;
    pose_frame.wind_strength = wind.wind_strength;
    pose_frame.time_s = frame.world_time_s;
    pose_frame.frame_index = frame.frame_index;
    pose_frame.flora = &frame.flora;
    (void)flora_pose_instances(in, pose_frame, 0, 1);
    Vector<Vec3> bent(rest.size());
    for (u32 v = 0; v < rest.size(); ++v) {
      const geometry::ClusterFileMotionVertex record = source.motion_vertices[v];
      bent[v] = rest[v];
      if (record.part >= tree.part_count()) continue;  // the stage leaves it at rest
      Vec3 normal;
      gfx::flora_bend(poses[record.part],
                      static_cast<f32>(record.weight) * static_cast<f32>(1.0 / 65535.0), rest[v],
                      Vec3{0.0f, 1.0f, 0.0f}, bent[v], normal);
    }
    corners[k] = placed(std::span<const Vec3>(bent.data(), bent.size()), tree_desc, shots[k].eye);
  }
  for (u32 k = 1; k < 3; ++k) {
    u32 counted = 0;
    f64 longest = 0.0;
    f64 sine = 1.0;
    const f64 worst = worst_deformed(shots[k], shots[k - 1], 0, mesh, corners[k], corners[k - 1],
                                     counted, longest, sine);
    MESSAGE("a quarter second " << k << ": worst " << worst << " px (a triangle of corner sine "
                                << sine << ") over " << counted << " pixels, the longest vector "
                                << longest << " px");
    CHECK(counted > 500);
    CHECK(longest > 1.0);
    CHECK(longest < 16.0);
    CHECK(worst <= k_tolerance_px);
  }
}

// T383: the pool pass's second write reads last frame's region of the part-pose table (its poses
// and the field block before them) while that frame may still be on the card. With the regions
// taken by frame slot, the next frame's CPU wrote the same region under that read whenever the
// CPU ran ahead, and an accumulated replay of a walk in grass drew other bytes on every run. No
// clock decides this case: whatever the timing, the region a frame writes is neither of the two
// the frame before it (two in flight) reads. The region is the frame's place's now (R419), so the
// case reads the renderer's owner and the bytes: a frame is counted by its recordings (each a
// frame of its own on the card, each a commit), never by the calls to `flora_frame`.
namespace {

std::string write_young_palm(const test::TempDir& tmp) {
  const std::string path = tmp.file("young.flora.json");
  std::ofstream f(path, std::ios::binary);
  f << R"({"species":"date_palm","palm":{"seed":4,"height_m":3.5,"frond_count":10,)"
       R"("leaflet_count":12,"dead_skirt_fronds":3,"triangle_budget":9000}})";
  return path;
}

// Frame `k` of the palm in a wind, its sway's clock a quarter second on each frame.
FrameDesc palm_frame(u32 k) {
  FrameDesc frame;
  frame.camera.position = WorldPos{0.0, 2.0, 7.0};
  frame.camera.target = WorldPos{0.0, 2.0, 0.0};
  frame.frame_index = 60 + k;
  frame.world_time_s = 2.0 + 0.25 * static_cast<f64>(k);
  frame.flora.wind_set = true;
  frame.flora.wind_to = Vec2{-1.0f, 0.0f};
  frame.flora.wind_strength = 1.5f;
  frame.history_reset = k == 0;
  return frame;
}

// Eight frames of the palm at `in_flight` frames in flight: every recording is one commit and
// writes the place the owner named, a frame of one recording writes neither of the two places
// before it, and the second write is given last frame's inputs below three in flight and never at
// three.
void pose_places(const gfx::Device& device, const SceneDesc& desc, u32 in_flight) {
  CAPTURE(in_flight);
  Rig rig;
  REQUIRE_MESSAGE(rig.build(device, desc, plain_settings(), in_flight), rig.error);
  REQUIRE(rig.renderer.frames_in_flight() == in_flight);
  REQUIRE(rig.scene.flora_stats().instances == 1);
  const FramePlaces& places = rig.renderer.frame_places();
  constexpr u32 k_frames = 8;
  u32 region[k_frames] = {};
  u64 recordings[k_frames] = {};
  u32 held = 0;
  for (u32 k = 0; k < k_frames; ++k) {
    CAPTURE(k);
    const u64 commits = places.commits();
    const u64 posed = rig.scene.flora_stats().posed_frames;
    const FramePlace told = places.write();
    std::string why;
    REQUIRE_MESSAGE(rig.renderer.render_offscreen(palm_frame(k), &why), why);
    recordings[k] = places.commits() - commits;
    REQUIRE(recordings[k] >= 1);
    // One pose a recording and one step a recording: the place counts frames, not records.
    CHECK(rig.scene.flora_stats().posed_frames - posed == recordings[k]);
    // The region the poses went into is the place's, read from the write itself and not from the
    // renderer's owner: with the write taken by frame slot again this is red at the third frame
    // of two in flight (slot 0, place 2). At three in flight the two count alike and it holds
    // nothing.
    if (recordings[k] == 1) CHECK(rig.scene.flora_stats().posed_place == told.index());
    FramePlace last;
    if (in_flight < FramePlaces::k_places) {
      REQUIRE(places.previous(last));
      region[k] = last.index();  // the place the frame's last recording wrote
      CHECK(place_at(told.index() + static_cast<u32>(recordings[k]) - 1u) == last);
      if (k >= 1) CHECK(rig.renderer.motion_reads_last_inputs());
    } else {
      CHECK_FALSE(places.previous(last));  // the count's guard
      CHECK_FALSE(rig.renderer.motion_reads_last_inputs());
      region[k] = FramePlaces::before(places.write()).index();
    }
    if (k < 2 || recordings[k] != 1 || recordings[k - 1] != 1 || recordings[k - 2] != 1) continue;
    CHECK(region[k] != region[k - 1]);  // what the frame in flight poses from
    CHECK(region[k] != region[k - 2]);  // and what its second write reads as last frame's
    ++held;
  }
  CHECK(held >= 4u);  // a frame is one recording once the first frames' growth is over
}

}  // namespace

TEST_CASE("motion: no frame in flight rewrites the part-pose region last frame's are read from") {
  const test::TempDir tmp("renderer_motion_pose_ring");
  REQUIRE(tmp.ok());
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  ScopedTunable inputs("renderer.reconstruction.inputs", "true");
  SceneDesc desc;
  desc.meshes.push_back(write_young_palm(tmp));
  desc.ddc = tmp.file("ddc");
  desc.cache = true;
  pose_places(gpu.device, desc, 2);
}

// The count's guard (T383's second read, R419): at three frames in flight the three regions are
// all a frame on the card may be reading as its own, so last frame's place is never handed over
// and the second write reads this frame's table and poses. Drop `frames_in_flight_ >= k_places`
// from `FramePlaces::previous` and this case goes red at its first `CHECK_FALSE`, and the
// no-device case of three frames in flight with it.
TEST_CASE("motion: three frames in flight never read last frame's part poses") {
  const test::TempDir tmp("renderer_motion_pose_three");
  REQUIRE(tmp.ok());
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  ScopedTunable inputs("renderer.reconstruction.inputs", "true");
  SceneDesc desc;
  desc.meshes.push_back(write_young_palm(tmp));
  desc.ddc = tmp.file("ddc");
  desc.cache = true;
  pose_places(gpu.device, desc, 3);
}

// A recording that fails after the poses were written (a frame step's refusal; engine-host answers
// with an error and draws again at its next call): the place does not step, so the frame drawn
// after it poses into the failed recording's region again, the last submitted frame's region is
// not written, and the failed recording is nobody's last frame. Stepped at the write, as the pose
// ring was, the frame after the failure wrote the region the frame on the card read as last
// frame's: `CHECK(after == failed)` below is the line that fails.
namespace {

struct FailOnce {
  bool fail = false;
  u32 failures = 0;
};

bool fail_once_step(const FrameStepContext&, void* user, std::string* error) {
  FailOnce& step = *static_cast<FailOnce*>(user);
  if (!step.fail) return true;
  step.fail = false;
  ++step.failures;
  if (error != nullptr) *error = "the test step failed";
  return false;
}

}  // namespace

TEST_CASE("motion: a recording that fails leaves the frame's place and last frame's poses") {
  const test::TempDir tmp("renderer_motion_pose_fail");
  REQUIRE(tmp.ok());
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  ScopedTunable inputs("renderer.reconstruction.inputs", "true");
  SceneDesc desc;
  desc.meshes.push_back(write_young_palm(tmp));
  desc.ddc = tmp.file("ddc");
  desc.cache = true;
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, desc, plain_settings()), rig.error);
  FailOnce step;
  std::string why;
  REQUIRE_MESSAGE(rig.renderer.add_frame_step(fail_once_step, nullptr, &step, "test fail", &why),
                  why);
  for (u32 k = 0; k < 4; ++k) {
    REQUIRE_MESSAGE(rig.renderer.render_offscreen(palm_frame(k), &why), why);
  }
  CHECK(rig.renderer.motion_reads_last_inputs());
  const FramePlaces& places = rig.renderer.frame_places();
  const FramePlace failed = places.write();
  const u64 commits = places.commits();
  FramePlace last;
  REQUIRE(places.previous(last));
  step.fail = true;
  CHECK_FALSE(rig.renderer.render_offscreen(palm_frame(4), &why));
  CHECK(step.failures == 1u);
  CHECK(places.commits() == commits);  // nothing was submitted
  const FramePlace after = places.write();
  CHECK(after == failed);  // written again where it was
  FramePlace still;
  REQUIRE(places.previous(still));
  CHECK(still == last);  // the last submitted frame's region is the one read, and is not written
  REQUIRE_MESSAGE(rig.renderer.render_offscreen(palm_frame(5), &why), why);
  CHECK(places.commits() > commits);
  // The failed recording was prepared and never submitted: the frame after it reads no last frame.
  // (One recording: a redraw of frame 5 would read its own first recording, rightly.)
  if (places.commits() == commits + 1) CHECK_FALSE(rig.renderer.motion_reads_last_inputs());
  REQUIRE_MESSAGE(rig.renderer.render_offscreen(palm_frame(6), &why), why);
  CHECK(rig.renderer.motion_reads_last_inputs());  // and the one after that does again
  rig.renderer.remove_frame_step(fail_once_step, &step);
}

// Roadmap R227: a swaying tree's frame poses every part of it into one region, and that is the
// count, whatever the region's own room is.
TEST_CASE("frame transfer: a swaying tree's frame counts its parts' poses") {
  const test::TempDir tmp("renderer_transfer_palm");
  REQUIRE(tmp.ok());
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  ScopedTunable transfer("renderer.frame.transfer", "true");
  SceneDesc desc;
  desc.meshes.push_back(write_young_palm(tmp));
  desc.ddc = tmp.file("ddc");
  desc.cache = true;
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, desc, plain_settings()), rig.error);
  REQUIRE(rig.scene.flora_stats().instances == 1);
  REQUIRE(rig.scene.flora_stats().parts > 0);
  std::string why;
  for (u32 k = 0; k < k_transfer_frames; ++k)
    REQUIRE_MESSAGE(rig.renderer.render_offscreen(palm_frame(k), &why), why);
  const FrameTransferCounts& moved = rig.renderer.stats().last.gpu.transfer;
  REQUIRE(moved.counted);
  CHECK(moved.at(TransferPath::Poses) ==
        u64{rig.scene.flora_stats().parts} * sizeof(gfx::FloraPartPose));
  CHECK(moved.at(TransferPath::Deform) == 0u);  // the tree's record is the scene's, never rewritten
}
#endif  // ENGINE_RENDERER_TESTS_FLORA

// Roadmap R227 (renderer.md, "What a frame writes for the card and copies back"): the bar's frame
// writes its two bones and rewrites the deform table's copy, and the count is those bytes and no
// more.
TEST_CASE("frame transfer: a skinned frame counts its bones and its deform table") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  ScopedTunable transfer("renderer.frame.transfer", "true");
  SkinnedBar bar;
  build_skinned_bar(bar);
  Rig rig;
  REQUIRE_MESSAGE(make_bar_scene(bar, 1.0f, rig.data, rig.error), rig.error);
  REQUIRE_MESSAGE(rig.finish(gpu.device, plain_settings()), rig.error);
  REQUIRE(rig.scene.skinned());
  const InstanceJoints runs[1] = {{0u, 2u}};
  const Camera camera =
      orbit_camera_at(rig.data.center, rig.data.radius, 30.0f, radians(90.0f), k_orbit_pitch);
  std::string why;
  for (u32 k = 0; k < k_transfer_frames; ++k) {
    Vector<anim::JointMatrix> matrices;
    bar_matrices(bar, 5.0f + 4.0f * static_cast<f32>(k), matrices);
    FrameDesc frame;
    frame.camera = camera;
    frame.joints = std::span<const anim::JointMatrix>(matrices.data(), matrices.size());
    frame.instance_joints = std::span<const InstanceJoints>(runs, 1);
    frame.frame_index = k;
    frame.history_reset = k == 0;
    REQUIRE_MESSAGE(rig.renderer.render_offscreen(frame, &why), why);
  }
  const FrameTransferCounts& moved = rig.renderer.stats().last.gpu.transfer;
  REQUIRE(moved.counted);
  CHECK(moved.at(TransferPath::Deform) ==
        2u * sizeof(anim::JointMatrix) +
            u64{rig.scene.deform_descs().size()} * sizeof(gfx::DeformDesc));
  CHECK(moved.at(TransferPath::Poses) == 0u);
  CHECK(moved.at(TransferPath::Motion) == 0u);  // nothing asked for the motion pass
}

namespace {

// What the renderer's statistics copy brings back a frame with no shadows, no traced chain, no sky
// and no bounce: three blocks of three words a view and four totals, two cursors and their fallback
// counts more a view where the culled draw is the indexed one, and the deform pool's allocator.
u64 statistics_bytes(const ResolvedSettings& resolved, u64 views) {
  const u64 words = views * (9u + (resolved.vertex_indexed ? 4u : 0u)) + 4u;
  return words * sizeof(u32) + (resolved.deform_pass ? sizeof(gfx::DeformAlloc) : 0u);
}

}  // namespace

// A still scene under a still camera deforms nothing, moves nothing and streams nothing. Its
// parameter blocks, its lights and the statistics read back are a frame's own and never zero: a
// count of nothing at all would be a counter nothing reaches. The statistics are held to the byte.
// Tier: any device with 64-bit buffer atomics; the indexed draw's four words a view are only there
// without mesh shaders, so the case is run under ENGINE_GFX_TEST_DEVICE=baseline as well.
TEST_CASE("frame transfer: a still scene counts its frame's own blocks and nothing else") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  SceneDesc desc;
  desc.meshes.push_back("");
  for (const char* on : {"false", "true"}) {
    CAPTURE(on);
    ScopedTunable transfer("renderer.frame.transfer", on);
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, desc, plain_settings()), rig.error);
    std::string why;
    for (u32 k = 0; k < k_transfer_frames; ++k) {
      FrameDesc frame;
      frame.camera =
          orbit_camera_at(rig.data.center, rig.data.radius, 22.0f, 0.4f, k_orbit_pitch);
      frame.frame_index = k;
      frame.history_reset = k == 0;
      REQUIRE_MESSAGE(rig.renderer.render_offscreen(frame, &why), why);
    }
    const FrameTransferCounts& counts = rig.renderer.stats().last.gpu.transfer;
    if (std::strcmp(on, "false") == 0) {
      CHECK_FALSE(counts.counted);
      CHECK(counts.written() + counts.staged() + counts.copied_back() == 0u);
      continue;
    }
    REQUIRE(counts.counted);
    for (const TransferPath still :
         {TransferPath::Poses, TransferPath::Deform, TransferPath::Motion, TransferPath::Records,
          TransferPath::Streamed, TransferPath::Fields, TransferPath::Captures}) {
      CAPTURE(static_cast<u32>(still));
      CHECK(counts.at(still) == 0u);
    }
    CHECK(counts.at(TransferPath::Params) >= sizeof(gfx::ResolveParams));
    CHECK(counts.at(TransferPath::Lights) > 0u);
    CHECK(counts.at(TransferPath::Statistics) == statistics_bytes(rig.resolved, 1));
  }
}

// The parameter blocks are summed in one place for the frame, a view's times the views, so the same
// still scene under one view and under three differs by two views' blocks exactly, and the blocks a
// frame has one of drop out. Three because no layout has two views. Tier: any device with 64-bit
// buffer atomics; the draw headers' resets are the indexed vertex tier's, so the case is run under
// ENGINE_GFX_TEST_DEVICE=baseline as well.
TEST_CASE("frame transfer: a view more is its parameter blocks and its statistics more") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  ScopedTunable transfer("renderer.frame.transfer", "true");
  SceneDesc desc;
  desc.meshes.push_back("");
  constexpr ViewLayout k_layouts[2] = {ViewLayout::Single, ViewLayout::Surround3};
  constexpr u64 k_views[2] = {1, 3};
  u64 params[2] = {};
  u64 a_view = 0;
  for (u32 i = 0; i < 2; ++i) {
    CAPTURE(i);
    RenderSettings settings = plain_settings();
    settings.views = k_layouts[i];
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, desc, settings), rig.error);
    std::string why;
    for (u32 k = 0; k < k_transfer_frames; ++k) {
      FrameDesc frame;
      frame.camera =
          orbit_camera_at(rig.data.center, rig.data.radius, 22.0f, 0.4f, k_orbit_pitch);
      frame.frame_index = k;
      frame.history_reset = k == 0;
      REQUIRE_MESSAGE(rig.renderer.render_offscreen(frame, &why), why);
    }
    const FrameTransferCounts& counts = rig.renderer.stats().last.gpu.transfer;
    REQUIRE(counts.counted);
    params[i] = counts.at(TransferPath::Params);
    CHECK(counts.at(TransferPath::Statistics) == statistics_bytes(rig.resolved, k_views[i]));
    a_view = sizeof(gfx::ResolveParams) + 2u * sizeof(gfx::CullParams) +
             (rig.resolved.vertex_indexed ? 2u * sizeof(gfx::VertexDrawHeader) : 0u);
  }
  REQUIRE(params[1] > params[0]);
  CHECK(params[1] - params[0] == (k_views[1] - k_views[0]) * a_view);
}

// The motion pass's words: a block a view, and an entry an instance that has moved, from the frame
// after the move on (the table keeps it). The move itself is one instance record, staged for the
// frame that draws it and no other. Tier: any device with 64-bit buffer atomics; nothing here
// differs between the mesh and the vertex tiers.
TEST_CASE("frame transfer: a moved instance is one motion entry and one record") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  ScopedTunable transfer("renderer.frame.transfer", "true");
  ScopedTunable inputs("renderer.reconstruction.inputs", "true");
  SceneDesc desc;
  desc.meshes.push_back("");
  desc.instances.push_back(SceneInstance{});
  SceneInstance mover;
  mover.transform.position = Vec3{0.0f, 2.0f, 0.0f};
  mover.transform.scale = Vec3{0.25f, 0.25f, 0.25f};
  desc.instances.push_back(mover);
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, desc, plain_settings()), rig.error);
  std::string why;
  constexpr u32 k_move_before = 4;  // moved between frame 3 and frame 4
  bool still_seen = false;
  bool moved_seen = false;
  for (u32 k = 0; k < k_transfer_frames; ++k) {
    if (k == k_move_before) {
      mover.transform.position.x += rig.data.radius * 0.02f;
      const u32 index = 1;
      REQUIRE_MESSAGE(rig.renderer.move_instances(std::span<const u32>(&index, 1),
                                                  std::span<const SceneInstance>(&mover, 1), &why),
                      why);
    }
    FrameDesc frame;
    frame.camera = orbit_camera_at(rig.data.center, rig.data.radius, 22.0f, 0.4f, k_orbit_pitch);
    frame.frame_index = k;
    frame.history_reset = k == 0;
    REQUIRE_MESSAGE(rig.renderer.render_offscreen(frame, &why), why);
    // The statistics are an earlier frame's, and name it: read the two either side of the move.
    const FrameStats& last = rig.renderer.stats().last;
    if (!last.gpu.transfer.counted) continue;
    const u64 motion = last.gpu.transfer.at(TransferPath::Motion);
    const u64 records = last.gpu.transfer.at(TransferPath::Records);
    if (last.frame == k_move_before - 1) {
      still_seen = true;
      CHECK(motion == sizeof(gfx::MotionParams));
      CHECK(records == 0u);
    } else if (last.frame == k_move_before) {
      moved_seen = true;
      CHECK(motion == sizeof(gfx::MotionParams) + sizeof(gfx::MovedInstance));
      CHECK(records == sizeof(gfx::InstanceDesc));
    }
  }
  CHECK(still_seen);
  CHECK(moved_seen);
}
