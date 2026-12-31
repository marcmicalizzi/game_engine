// Indirect light: the world-space cache (R69 stage 1; docs/subsystems/renderer.md, "Indirect light:
// the world-space cache"; docs/experiments/gi-cache-2026-11-07.md).
//
//   1. **Off is the old picture, and on is lit from the first frame.** The mode off records no
//      pass of the cache's; with it on, the first frame has had the pre-roll's samples (stage 5).
//   2. **Toward the reference.** A closed box with one opening and a sphere inside, and a field of
//      cubes on a slab: the reference path tracer at one bounce (direct light plus the environment
//      through the scene's real visibility) is the judge, and the cache's picture is nearer to it
//      by FLIP than the harmonics' are.
//   3. **Converges.** At one pose, the change from one frame to the next falls as the cells'
//      averages fill, and never grows back.
//   4. **World-space keys.** The cube field and its camera moved by whole cells draw the same
//      bytes with the cache on: its keys come from the eye's integer cell and the point's offset
//      from the eye, never from a float of the world.
//   5. **Made at load.** The frames with the cache on make no device buffer and no more engine
//      allocations than the same frames with it off.
//   6. **Stage 4: the light round the eye.** The volume round the eye changes no shadow, id or
//      depth; and on the CPU the volume is the sphere the cull tests.
//
// Two files beside this one hold the rest, over the same rig (gi_cache_rig.h; T476): the grain of a
// plain wall (gi_cache_grain_tests.cpp), and what a viewer may see of the cache filling
// (gi_cache_fill_tests.cpp).
//
// Every case skips where the machine cannot trace (the cache traces the shadow rays' query).

#include "gi_cache_rig.h"

#include <core/math/math.h>
#include <core/math/world.h>
#include <core/memory/memory.h>
#include <domain/gfx/gi_cache.h>
#include <domain/gfx/resources.h>
#include <domain/gfx/visibility_resolve.h>
#include <foundation/image/metrics.h>
#include <foundation/io/vfs.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/eye_shell.h>
#include <systems/renderer/reference.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <shaders/visibility_resolve_rt_terrain_stochastic_parts.spv.h>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace engine;
using namespace engine::renderer;
using namespace engine::gi_cache_test;

namespace {

// A slab and 28 cubes of three sizes turned every way: the world translation test's field.
Fixture field_fixture(const std::filesystem::path& dir, WorldPos at) {
  const std::string cube = slashes(dir / "cube.glb");
  REQUIRE(write_cube(cube));
  Fixture out;
  out.name = "a field of cubes on a slab";
  out.desc.meshes.push_back(cube);
  out.desc.ddc = slashes(dir / "ddc");
  SceneInstance slab;
  slab.origin = at;
  slab.transform.position = Vec3{0.0f, -0.25f, 0.0f};
  slab.transform.scale = Vec3{24.0f, 0.5f, 24.0f};
  out.desc.instances.push_back(slab);
  for (i32 z = -2; z <= 1; ++z) {
    for (i32 x = -3; x <= 3; ++x) {
      SceneInstance c;
      c.origin = at;
      c.transform.position = Vec3{static_cast<f32>(x) * 2.25f + 0.125f, 0.5f + 0.25f * (x & 1),
                                  static_cast<f32>(z) * 2.75f - 0.0625f};
      c.transform.rotation =
          quat_from_axis_angle(Vec3{0.0f, 1.0f, 0.0f}, 0.3f * static_cast<f32>(x + 3 * z));
      const f32 s = 1.0f + 0.25f * static_cast<f32>((x + z) & 3);
      c.transform.scale = Vec3{s, s, s};
      out.desc.instances.push_back(c);
    }
  }
  out.camera.position = at + DVec3{3.25, 4.5, 9.75};
  out.camera.target = at + DVec3{-0.5, 0.25, -1.5};
  out.camera.znear = 0.05f;
  return out;
}

// **A rounded rock** (stage 2's blocks): a smooth sphere 1.5 m across, finely tessellated, resting
// on a slab, seen from 4 m. The slab hides its lower half from the sky, so what its cells hold
// turns with the normal, and the face key splits the normals among six faces.
Fixture rock_fixture(const std::filesystem::path& dir) {
  const std::string rock = slashes(dir / "rock.glb");
  const std::string cube = slashes(dir / "cube.glb");
  REQUIRE(write_sphere(rock, 64, 40));
  REQUIRE(write_cube(cube));
  Fixture out;
  out.name = "a rounded rock on a slab";
  out.desc.meshes.push_back(cube);
  out.desc.meshes.push_back(rock);
  out.desc.ddc = slashes(dir / "ddc");
  SceneInstance slab;
  slab.transform.position = Vec3{0.0f, -0.25f, 0.0f};
  slab.transform.scale = Vec3{16.0f, 0.5f, 16.0f};
  out.desc.instances.push_back(slab);
  SceneInstance ball;
  ball.mesh = 1;
  ball.transform.position = Vec3{0.0f, 0.6f, 0.0f};
  ball.transform.scale = Vec3{0.75f, 0.75f, 0.75f};
  out.desc.instances.push_back(ball);
  out.camera.position = WorldPos{2.4, 1.9, 2.6};
  out.camera.target = WorldPos{0.0, 0.5, 0.0};
  out.camera.znear = 0.05f;
  return out;
}

// The steps of the cache's own term between neighbouring pixels of one instance: the picture with
// the cache less the picture without it, in 8-bit luma, so the direct light, the terminator and the
// highlight cancel and what is left is the indirect term the cells hold. A neighbour pair whose
// difference steps by more than `threshold` is a cell-sized block's edge on a smooth sphere.
u64 cache_steps(const CapturedFrame& with, const CapturedFrame& without, u32 instance,
                i32 threshold) {
  auto luma = [](const CapturedFrame& shot, u32 i) {
    const u8* c = &shot.color[i * 4];
    return 54 * static_cast<i32>(c[0]) + 183 * static_cast<i32>(c[1]) + 19 * static_cast<i32>(c[2]);
  };
  auto term = [&](u32 i) { return luma(with, i) - luma(without, i); };
  auto on = [&](u32 i) {
    return with.ids[i * k_id_words] == instance && without.ids[i * k_id_words] == instance;
  };
  u64 out = 0;
  for (u32 y = 0; y + 1 < with.height; ++y) {
    for (u32 x = 0; x + 1 < with.width; ++x) {
      const u32 i = y * with.width + x;
      if (!on(i)) continue;
      for (const u32 j : {i + 1, i + with.width}) {
        if (on(j) && std::abs(term(i) - term(j)) > threshold * 256) ++out;
      }
    }
  }
  return out;
}

f64 mean_luma(const Vector<u8>& rgba) {
  f64 sum = 0.0;
  for (u32 i = 0; i + 3 < rgba.size(); i += 4)
    sum += 0.2126 * static_cast<f64>(rgba[i]) + 0.7152 * static_cast<f64>(rgba[i + 1]) +
           0.0722 * static_cast<f64>(rgba[i + 2]);
  return sum / static_cast<f64>(rgba.size() / 4);
}

image::Image image_of(u32 width, u32 height, const Vector<u8>& rgba) {
  image::Image out;
  out.width = width;
  out.height = height;
  out.channels = 4;
  out.pixels.resize(rgba.size());
  std::memcpy(out.pixels.data(), rgba.data(), rgba.size());
  return out;
}

u64 bytes_apart(const CapturedFrame& a, const CapturedFrame& b) {
  u64 out = 0;
  for (u32 i = 0; i < a.color.size(); ++i)
    out += static_cast<u64>(std::abs(static_cast<i32>(a.color[i]) - static_cast<i32>(b.color[i])));
  return out;
}

bool capture_after(Rig& rig, const Camera& camera, u32 frames, CapturedFrame& out) {
  FrameDesc frame;
  frame.camera = camera;
  for (u32 i = 1; i < frames; ++i) {
    frame.frame_index = i - 1;
    if (!rig.renderer.render_offscreen(frame, &rig.error)) return false;
  }
  frame.frame_index = frames - 1;
  return rig.renderer.capture(frame, CaptureChannels{}, out, &rig.error);
}

}  // namespace

// The mode off records no pass of the cache's, and with the cache on the first frame is already
// lit (stage 5's pre-roll): it stands nearer the picture sixty-four frames on than the mode off
// does, by far. Until stage 5 the first frame read an empty cache and drew the mode off's bytes.
TEST_CASE("gi cache: the mode off runs no pass, and the cache's first frame is already lit") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("gi cache unavailable here: " << gpu.why);
    return;
  }
  const test::TempDir tmp("engine_gi_off");
  const Fixture fixture = box_fixture(tmp.native());
  CapturedFrame off;
  {
    const ScopedTunable mode("renderer.gi.mode", "off");
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, fixture.desc, false), rig.error);
    CHECK(rig.resolved.gi_mode == GiMode::Off);
    REQUIRE_MESSAGE(capture_after(rig, fixture.camera, 1, off), rig.error);
    CHECK(rig.renderer.stats().gpu_gi_trace == 0.0);
    CHECK(rig.renderer.stats().gi_preroll_steps == 0);
  }
  CapturedFrame first;
  CapturedFrame later;
  {
    const ScopedTunable mode("renderer.gi.mode", "sky");
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, fixture.desc, false), rig.error);
    REQUIRE(rig.resolved.gi_mode == GiMode::Sky);
    REQUIRE_MESSAGE(capture_after(rig, fixture.camera, 1, first), rig.error);
    CHECK(rig.renderer.stats().gi_preroll_steps == rig.resolved.gi_preroll);
    REQUIRE_MESSAGE(capture_after(rig, fixture.camera, 64, later), rig.error);
    CHECK(rig.renderer.stats().gi_preroll_steps == 0);
  }
  REQUIRE(off.color.size() == first.color.size());
  const u64 moved = bytes_apart(off, later);
  const u64 left = bytes_apart(first, later);
  MESSAGE("the box: the mode off stands " << moved << " colour steps from the cache's picture "
                                          << "after sixty-four frames, the cache's first frame "
                                          << left);
  CHECK(moved > 0);
  CHECK(left * 8 < moved);
}
TEST_CASE("gi cache: the cache moves the picture towards the reference path tracer") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("gi cache unavailable here: " << gpu.why);
    return;
  }
  const test::TempDir tmp("engine_gi_reference");
  const Fixture fixtures[] = {box_fixture(tmp.native()), field_fixture(tmp.native(), WorldPos{})};
  for (const Fixture& fixture : fixtures) {
    // The judge: the reference at one bounce — the sun and the environment through the scene's
    // own visibility — with the jitter off, as the resolve-agreement case runs it.
    ReferenceFrame reference;
    image::ImageMetrics metric[2];
    for (u32 m = 0; m < 2; ++m) {
      const ScopedTunable mode("renderer.gi.mode", m == 0 ? "off" : "sky");
      Rig rig;
      REQUIRE_MESSAGE(rig.build(gpu.device, fixture.desc, m == 0), rig.error);
      CapturedFrame shot;
      REQUIRE_MESSAGE(capture_after(rig, fixture.camera, m == 0 ? 1 : 64, shot), rig.error);
      if (m == 0) {
        ReferenceSettings settings;
        settings.spp = 512;
        settings.batch = 64;
        settings.max_bounces = 1;
        settings.pixel_center = true;
        REQUIRE_MESSAGE(rig.reference.render(fixture.camera, settings, reference, &rig.error),
                        rig.error);
      }
      const image::Image a = image_of(shot.width, shot.height, shot.color);
      const image::Image b = image_of(reference.width, reference.height, reference.color);
      std::string error;
      REQUIRE_MESSAGE(
          image::compare_images(b, a, image::MetricsOptions{}, metric[m], nullptr, &error), error);
      MESSAGE(fixture.name << ", mode " << (m == 0 ? "off" : "sky") << ": FLIP mean "
                           << metric[m].flip_mean << ", p95 " << metric[m].flip_percentile
                           << ", PSNR " << metric[m].psnr);
    }
    CHECK(metric[1].flip_mean < metric[0].flip_mean);
  }
}

TEST_CASE("gi cache: the bounce moves the picture towards the reference at three bounces") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("gi cache unavailable here: " << gpu.why);
    return;
  }
  const test::TempDir tmp("engine_gi_bounce");
  const Fixture fixtures[] = {box_fixture(tmp.native()), field_fixture(tmp.native(), WorldPos{})};
  for (const Fixture& fixture : fixtures) {
    // The judge at three bounces: the sun's light off the floor onto the walls and back, which is
    // what the bounce's cache, reading its own cells at every hit, converges towards.
    ReferenceFrame reference;
    const char* modes[3] = {"off", "sky", "bounce"};
    image::ImageMetrics metric[3];
    for (u32 m = 0; m < 3; ++m) {
      const ScopedTunable mode("renderer.gi.mode", modes[m]);
      Rig rig;
      REQUIRE_MESSAGE(rig.build(gpu.device, fixture.desc, m == 0), rig.error);
      CapturedFrame shot;
      REQUIRE_MESSAGE(capture_after(rig, fixture.camera, m == 0 ? 1 : 64, shot), rig.error);
      if (m == 0) {
        ReferenceSettings settings;
        settings.spp = 512;
        settings.batch = 64;
        settings.max_bounces = 3;
        settings.pixel_center = true;
        REQUIRE_MESSAGE(rig.reference.render(fixture.camera, settings, reference, &rig.error),
                        rig.error);
      }
      const image::Image a = image_of(shot.width, shot.height, shot.color);
      const image::Image b = image_of(reference.width, reference.height, reference.color);
      std::string error;
      REQUIRE_MESSAGE(
          image::compare_images(b, a, image::MetricsOptions{}, metric[m], nullptr, &error), error);
      MESSAGE(fixture.name << ", mode " << std::string(modes[m]) << ", three bounces: FLIP mean "
                           << metric[m].flip_mean << ", p95 " << metric[m].flip_percentile
                           << ", PSNR " << metric[m].psnr << ", mean luma " << mean_luma(shot.color)
                           << " against the reference's " << mean_luma(reference.color));
    }
    CHECK(metric[2].flip_mean < metric[0].flip_mean);
    CHECK(metric[2].flip_mean < metric[1].flip_mean);
    // Stage 2 pinned (2026-11-08, RTX 5090): the young cell's parent, the young cells' rays, the
    // hit's coarser levels and bounded fallback and the faces' blend took the box from 0.125 to
    // 0.105 and the field from 0.048 to 0.042; a tenth of slack over what was measured.
    CHECK(metric[2].flip_mean < (&fixture == &fixtures[0] ? 0.116 : 0.047));
  }
}

TEST_CASE("gi cache: at one pose the change from frame to frame falls and does not grow back") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("gi cache unavailable here: " << gpu.why);
    return;
  }
  const test::TempDir tmp("engine_gi_converge");
  const Fixture fixture = box_fixture(tmp.native());
  const ScopedTunable mode("renderer.gi.mode", "sky");
  // Without the pre-roll (stage 5), which is this test's whole fill done before the first frame.
  const ScopedTunable preroll("renderer.gi.preroll", "0");
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, fixture.desc, false), rig.error);
  // Frame 1 clears the cache and takes its first samples; from frame 3 on, each frame's change
  // from the one before is the noise the averages still carry.
  constexpr u32 k_frames = 40;
  std::vector<u64> change;
  CapturedFrame previous;
  FrameDesc frame;
  frame.camera = fixture.camera;
  for (u32 i = 0; i < k_frames; ++i) {
    frame.frame_index = i;
    CapturedFrame shot;
    REQUIRE_MESSAGE(rig.renderer.capture(frame, CaptureChannels{}, shot, &rig.error), rig.error);
    if (i >= 2) change.push_back(bytes_apart(previous, shot));
    previous = std::move(shot);
  }
  auto mean = [&](u32 from, u32 to) {
    u64 sum = 0;
    for (u32 i = from; i < to; ++i)
      sum += change[i];
    return static_cast<f64>(sum) / static_cast<f64>(to - from);
  };
  const f64 early = mean(0, 4);
  const f64 middle = mean(16, 20);
  const f64 late = mean(static_cast<u32>(change.size()) - 4, static_cast<u32>(change.size()));
  MESSAGE("colour steps between frames: " << early << " early, " << middle << " in the middle, "
                                          << late << " late");
  CHECK(early > 0.0);
  CHECK(middle < early);
  CHECK(late <= middle * 1.25);
}

TEST_CASE("gi cache: a scene moved by whole cells draws the same bytes with the cache on") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("gi cache unavailable here: " << gpu.why);
    return;
  }
  const test::TempDir tmp("engine_gi_translation");
  // Everything on, in both modes (stage 5): the ladder, the volume round the eye and its samples
  // (their defaults, stated), the pre-roll and, under `bounce`, the hits' reads. The samples'
  // directions and the steps' offsets turn with the cache's frame count, never with a position,
  // and every cell is keyed as a pixel's, so all of it moves with the scene by whole cells.
  const ScopedTunable shell("renderer.gi.shell_m", "24");
  const ScopedTunable shell_rays("renderer.gi.shell_rays", "65536");
  for (const char* mode_name : {"sky", "bounce"}) {
    const ScopedTunable mode("renderer.gi.mode", mode_name);
    CapturedFrame home;
    const f64 shifts[] = {0.0, 6548.0, 156250.0};
    for (const f64 shift : shifts) {
      const Fixture fixture =
          field_fixture(tmp.native(), WorldPos{shift * 64.0, 0.0, -shift * 64.0});
      Rig rig;
      REQUIRE_MESSAGE(rig.build(gpu.device, fixture.desc, false), rig.error);
      CapturedFrame shot;
      REQUIRE_MESSAGE(capture_after(rig, fixture.camera, 12, shot), rig.error);
      if (shift == 0.0) {
        home = std::move(shot);
        continue;
      }
      const u64 apart = bytes_apart(home, shot);
      MESSAGE(std::string(mode_name)
              << ", moved by " << shift << " cells: " << apart << " colour steps apart");
      CHECK(apart == 0);
    }
  }
}

// R331's diagnostic (frame-waits-on-the-card.md §14): `renderer.gi.cache_pad_mib` makes one buffer
// more at the load, just before the cache, and moves nothing in the picture; at 0 it makes none.
// The pad's load is put between two loads without it, and compared with the second, so a buffer
// made once by whichever load came first is not counted as the pad's.
TEST_CASE("gi cache: a pad before the cache is one buffer more at the load and the same bytes") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("gi cache unavailable here: " << gpu.why);
    return;
  }
  const test::TempDir tmp("engine_gi_pad");
  const Fixture fixture = field_fixture(tmp.native(), WorldPos{});
  const ScopedTunable mode("renderer.gi.mode", "bounce");
  const char* pads[] = {"0", "3", "0"};
  u64 made[3] = {0, 0, 0};
  CapturedFrame shots[3];
  for (u32 i = 0; i < 3; ++i) {
    const ScopedTunable pad("renderer.gi.cache_pad_mib", pads[i]);
    const u64 before = gfx::buffers_created_on_thread();
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, fixture.desc, false), rig.error);
    made[i] = gfx::buffers_created_on_thread() - before;
    REQUIRE_MESSAGE(capture_after(rig, fixture.camera, 12, shots[i]), rig.error);
  }
  MESSAGE("buffers at the load: " << made[0] << " without a pad, " << made[1] << " with 3 MiB, "
                                  << made[2] << " without again");
  CHECK(made[1] == made[2] + 1);
  CHECK(bytes_apart(shots[0], shots[1]) == 0);
  CHECK(bytes_apart(shots[2], shots[1]) == 0);
}

// The motion pass's place (R343, R359; frame-waits-on-the-card.md §16): `renderer.motion.place`
// records it after the cache's passes or after the resolve instead of before both. No pass between
// reads what it writes or writes what it reads, so with the bounce and the accumulation on every
// frame of a moving camera is the same bytes at every place; an undeclared read between them would
// show here as a frame apart. Today's order by default.
TEST_CASE("gi cache: every place of the motion pass draws the same bytes, frame by frame") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("gi cache unavailable here: " << gpu.why);
    return;
  }
  const test::TempDir tmp("engine_gi_motion_place");
  const Fixture fixture = field_fixture(tmp.native(), WorldPos{});
  const ScopedTunable mode("renderer.gi.mode", "bounce");
  const ScopedTunable accumulation("renderer.reconstruction.accumulation", "on");
  constexpr u32 k_frames = 10;
  constexpr const char* k_places[] = {"before_light", "after_light", "after_resolve"};
  constexpr u32 k_place_count = 3;
  std::vector<CapturedFrame> shots[k_place_count];
  for (u32 m = 0; m < k_place_count; ++m) {
    const ScopedTunable order("renderer.motion.place", k_places[m]);
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, fixture.desc, false), rig.error);
    REQUIRE(rig.resolved.gi_mode == GiMode::Bounce);
    REQUIRE(rig.resolved.accumulation == Accumulation::On);
    CHECK(rig.resolved.motion_place == static_cast<MotionPlace>(m));
    FrameDesc frame;
    for (u32 i = 0; i < k_frames; ++i) {
      frame.frame_index = i;
      frame.camera = fixture.camera;
      const DVec3 step{0.03 * static_cast<f64>(i), 0.0, 0.0};  // the motion pass has work
      frame.camera.position = frame.camera.position + step;
      frame.camera.target = frame.camera.target + step;
      CapturedFrame shot;
      REQUIRE_MESSAGE(rig.renderer.capture(frame, CaptureChannels{}, shot, &rig.error), rig.error);
      shots[m].push_back(std::move(shot));
    }
    CHECK(rig.renderer.motion_bytes() > 0);
  }
  u64 changed = 0;  // the fixture's premise: the frames are not one picture
  for (u32 i = 0; i < k_frames; ++i) {
    if (i > 0) changed += bytes_apart(shots[0][i - 1], shots[0][i]);
    for (u32 m = 1; m < k_place_count; ++m) {
      const u64 apart = bytes_apart(shots[0][i], shots[m][i]);
      if (apart != 0)
        MESSAGE(std::string(k_places[m]) << ", frame " << i << ": " << apart << " steps apart");
      CHECK(apart == 0);
    }
  }
  MESSAGE("colour steps between frames, summed over the run: " << changed);
  CHECK(changed > 0);
}

// R561 (renderer.md, "Indirect light", "The windows in blocks"): `renderer.gi.tile_windows` changes
// which thread takes which window and nothing a sample is drawn from, so with the races the
// threads' order decides kept out — the young half off, and a cache large enough that no bucket
// and no guide's probe fills — every frame of a moving camera is the same bytes in either order. A
// shader's order that skipped a window or took one twice would show here as a frame apart. The
// size and the budget make a row that is no whole number of windows, and a picture that is no
// whole number of blocks across or down, so the leaned row and both remainders are flown.
// Three flights, the order off, on and off again: the two with it off tell whether the fixture
// itself is one picture. Equal pictures would also come of a flag that never arrived, so the
// word each flight pushed is checked beside them; to see that red, take the setting out of
// `gi_sample_step_flags`.
TEST_CASE("gi cache: the windows in blocks draw the same bytes, frame by frame") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("gi cache unavailable here: " << gpu.why);
    return;
  }
  constexpr u32 k_wide = 149;
  constexpr u32 k_high = 128;
  constexpr u32 k_rays = 3000;
  constexpr u32 k_shell_rays = 256;
  constexpr u32 k_stride =
      gfx::gi_stride(u64{k_wide} * k_high, k_rays - gfx::gi_shell_ray_cost(k_shell_rays));
  constexpr u32 k_pitch = (k_wide + k_stride / 2) / k_stride;
  constexpr u32 k_windows = (k_wide * k_high + k_stride - 1) / k_stride;
  static_assert(k_stride > 1 && k_wide % k_stride != 0);  // the row leans
  static_assert(k_pitch > 4 && k_pitch % 4 != 0);         // blocks and columns left over
  static_assert(k_windows / k_pitch > 8 && k_windows / k_pitch % 8 != 0);  // and rows
  const test::TempDir tmp("engine_gi_tile_windows");
  const Fixture fixture = field_fixture(tmp.native(), WorldPos{});
  const std::string rays_text = std::to_string(k_rays);
  const std::string shell_text = std::to_string(k_shell_rays);
  const ScopedTunable mode("renderer.gi.mode", "bounce");
  const ScopedTunable young("renderer.gi.young_rays", "false");
  const ScopedTunable cache("renderer.gi.cache_mib", "1024");
  const ScopedTunable guide("renderer.gi.guide", "true");
  const ScopedTunable memory("renderer.gi.memory", "true");
  const ScopedTunable rays("renderer.gi.rays_per_frame", rays_text.c_str());
  const ScopedTunable shell_rays("renderer.gi.shell_rays", shell_text.c_str());
  constexpr u32 k_frames = 12;
  constexpr u32 k_flights = 3;
  std::vector<CapturedFrame> shots[k_flights];
  std::vector<GiStats> counts[k_flights];
  u32 preroll = 0;
  for (u32 m = 0; m < k_flights; ++m) {
    const ScopedTunable tiles("renderer.gi.tile_windows", m == 1 ? "true" : "false");
    Rig rig;
    rig.width = k_wide;
    rig.height = k_high;
    REQUIRE_MESSAGE(rig.build(gpu.device, fixture.desc, false), rig.error);
    REQUIRE(rig.resolved.gi_mode == GiMode::Bounce);
    REQUIRE_FALSE(rig.resolved.gi_young_rays);
    CHECK(rig.resolved.gi_tile_windows == (m == 1));
    preroll = rig.resolved.gi_preroll;
    FrameDesc frame;
    for (u32 i = 0; i < k_frames; ++i) {
      frame.frame_index = i;
      frame.camera = fixture.camera;
      const DVec3 step{0.03 * static_cast<f64>(i), 0.0, 0.0};  // new cells every frame
      frame.camera.position = frame.camera.position + step;
      frame.camera.target = frame.camera.target + step;
      CapturedFrame shot;
      REQUIRE_MESSAGE(rig.renderer.capture(frame, CaptureChannels{}, shot, &rig.error), rig.error);
      shots[m].push_back(std::move(shot));
      counts[m].push_back(rig.renderer.stats().gi);
      CHECK((rig.renderer.stats().gi_sample_flags & gfx::k_gi_step_tiles) ==
            (m == 1 ? gfx::k_gi_step_tiles : 0u));
    }
  }
  const char* names[k_flights] = {"off", "on", "off again"};
  u64 changed = 0;  // the fixture's premise: the frames are not one picture
  u32 sampled = 0;  // and the pass took samples, whose counts are a frame late
  for (u32 i = 0; i < k_frames; ++i) {
    if (i > 0) changed += bytes_apart(shots[0][i - 1], shots[0][i]);
    sampled = std::max(sampled, counts[0][i].samples);
    CHECK(counts[0][i].dropped == 0u);
    for (u32 m = 1; m < k_flights; ++m) {
      INFO("frame " << i << ", the order " << std::string(names[m]) << " against off");
      const u64 apart = bytes_apart(shots[0][i], shots[m][i]);
      CHECK(apart == 0);
      CHECK(counts[m][i].dropped == 0u);
      CHECK(counts[m][i].samples == counts[0][i].samples);
      CHECK(counts[m][i].rays == counts[0][i].rays);
      CHECK(counts[m][i].cells == counts[0][i].cells);
    }
  }
  // A step takes at most one sample a window; the first frame's count holds its pre-roll's too.
  MESSAGE("a stride of " << k_stride << " over " << k_wide << " by " << k_high << ": " << k_windows
                         << " windows a step; at most " << sampled
                         << " samples in a frame's count, where the first frame's holds " << preroll
                         << " pre-roll steps besides its own; " << changed
                         << " colour steps between frames, summed over the run");
  CHECK(changed > 0);
  CHECK(sampled > 0u);
}

// R564 (renderer.md, "Indirect light", "The bounce in two passes"): `renderer.gi.split` lights the
// hits in a pass of their own, from a record that rounds nothing, so with the races the threads'
// order decides kept out every frame of a moving camera is the same bytes in one pass or two, as
// far as the driver compiles the two programs to the same arithmetic, which is what this settles.
// Kept out how: a cache large enough that no bucket fills (`dropped` is checked at 0), and the
// young half either off or given a budget every window fits. A full probe of the guide's is counted
// nowhere; the setting with the guide on has at this cache a table far wider than the field's
// coarse cells, as the windows' case above has. The last setting is three views, each a list of its
// own behind the one before (no layout has two). Three flights a setting, one pass, two and one
// again: the two with it off tell whether the fixture itself is one picture, and the hits counted
// in the second alone that the setting arrived.
// To see it red, make `r.base` 1.0 in gi_split.slang's `gi_hit_load`: every hit's sum is another.
// Not every field reddens it: the origin only turns the hit's plane towards the ray, the pixel
// seeds rays the field's hits may not ask for, and a slot the bucket refused is read by nobody.
// And not every field may be left out: without `guide` a hit would add its light to whatever the
// unwritten word names.
TEST_CASE("gi cache: the bounce in two passes draws the same bytes, frame by frame") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("gi cache unavailable here: " << gpu.why);
    return;
  }
  constexpr u32 k_wide = 149;
  constexpr u32 k_high = 128;
  constexpr u32 k_pixels = k_wide * k_high;
  constexpr u32 k_young_rays = 3170;
  constexpr u32 k_young_shell = 48;
  // The young half has a place for every window, so none waits on which wave asked first.
  constexpr u32 k_young_stride = gfx::gi_trickle_stride(u64{k_pixels}, k_young_rays);
  static_assert(k_young_stride >= 2);  // a window has its second pixel
  static_assert((k_pixels + k_young_stride - 1) / k_young_stride <=
                k_young_rays - k_young_rays / 2 - gfx::gi_shell_ray_cost(k_young_shell));
  constexpr u32 k_three_wide = 192;  // three views of 64 by 96
  constexpr u32 k_three_high = 96;
  const struct {
    const char* name;
    const char* young;
    const char* one_probe;
    bool guide;  // and its memory, as the windows' case flies it
    u32 rays;
    u32 shell;
    u32 wide;
    u32 high;
    ViewLayout layout;
  } settings[] = {
      {"no young rays", "false", "false", false, 3000, 256, k_wide, k_high, ViewLayout::Single},
      {"no young rays, one probe a hit", "false", "true", false, 3000, 256, k_wide, k_high,
       ViewLayout::Single},
      {"a young place for every window", "true", "false", false, k_young_rays, k_young_shell,
       k_wide, k_high, ViewLayout::Single},
      {"no young rays, the guide on", "false", "false", true, 3000, 256, k_wide, k_high,
       ViewLayout::Single},
      {"no young rays, three views", "false", "false", false, 3000, 48, k_three_wide, k_three_high,
       ViewLayout::Surround3}};
  const test::TempDir tmp("engine_gi_split");
  const Fixture fixture = field_fixture(tmp.native(), WorldPos{});
  const ScopedTunable mode("renderer.gi.mode", "bounce");
  const ScopedTunable cache("renderer.gi.cache_mib", "1024");
  constexpr u32 k_frames = 12;
  constexpr u32 k_flights = 3;
  for (const auto& setting : settings) {
    INFO(std::string(setting.name));
    const u32 view_count = setting.layout == ViewLayout::Surround3 ? 3u : 1u;
    const std::string rays_text = std::to_string(setting.rays);
    const std::string shell_text = std::to_string(setting.shell);
    const ScopedTunable guide("renderer.gi.guide", setting.guide ? "true" : "false");
    const ScopedTunable memory("renderer.gi.memory", setting.guide ? "true" : "false");
    const ScopedTunable young("renderer.gi.young_rays", setting.young);
    const ScopedTunable one_probe("renderer.gi.hit_read_one", setting.one_probe);
    const ScopedTunable rays("renderer.gi.rays_per_frame", rays_text.c_str());
    const ScopedTunable shell_rays("renderer.gi.shell_rays", shell_text.c_str());
    std::vector<CapturedFrame> shots[k_flights];
    std::vector<GiStats> counts[k_flights];
    for (u32 m = 0; m < k_flights; ++m) {
      const ScopedTunable split("renderer.gi.split", m == 1 ? "true" : "false");
      Rig rig;
      rig.width = setting.wide;
      rig.height = setting.high;
      rig.layout = setting.layout;
      REQUIRE_MESSAGE(rig.build(gpu.device, fixture.desc, false), rig.error);
      REQUIRE(rig.resolved.gi_mode == GiMode::Bounce);
      CHECK(rig.resolved.gi_split == (m == 1));
      CHECK(rig.resolved.gi_guide == setting.guide);
      FrameDesc frame;
      for (u32 i = 0; i < k_frames; ++i) {
        frame.frame_index = i;
        frame.camera = fixture.camera;
        const DVec3 step{0.03 * static_cast<f64>(i), 0.0, 0.0};  // new cells every frame
        frame.camera.position = frame.camera.position + step;
        frame.camera.target = frame.camera.target + step;
        CapturedFrame shot;
        REQUIRE_MESSAGE(rig.renderer.capture(frame, CaptureChannels{}, shot, &rig.error),
                        rig.error);
        shots[m].push_back(std::move(shot));
        counts[m].push_back(rig.renderer.stats().gi);
        REQUIRE(rig.renderer.stats().view_count == view_count);
        // The last view's number, in the word its dispatch pushed.
        CHECK((rig.renderer.stats().gi_sample_flags >> gfx::k_gi_step_view_shift) ==
              view_count - 1u);
      }
    }
    const char* names[k_flights] = {"one pass", "two passes", "one pass again"};
    u64 changed = 0;  // the fixture's premise: the frames are not one picture
    u32 lit = 0;      // and the second pass had hits to light, whose counts are a frame late
    u32 guided = 0;   // and samples were drawn from a trained guide, where there is one
    for (u32 i = 0; i < k_frames; ++i) {
      if (i > 0) changed += bytes_apart(shots[0][i - 1], shots[0][i]);
      lit = std::max(lit, counts[1][i].hits);
      guided = std::max(guided, counts[1][i].guided);
      CHECK(counts[1][i].hits <= counts[1][i].rays);
      for (u32 m = 0; m < k_flights; ++m) {
        INFO("frame " << i << ", " << std::string(names[m]));
        CHECK(counts[m][i].dropped == 0u);
        if (m != 1) CHECK(counts[m][i].hits == 0u);
        const u64 apart = bytes_apart(shots[0][i], shots[m][i]);
        CHECK(apart == 0);
        CHECK(counts[m][i].samples == counts[0][i].samples);
        CHECK(counts[m][i].rays == counts[0][i].rays);
        CHECK(counts[m][i].cells == counts[0][i].cells);
        CHECK(counts[m][i].guided == counts[0][i].guided);
      }
    }
    // A step's list begins empty, so the hits are the last step's of a frame, over its views.
    MESSAGE(std::string(setting.name)
            << ": at most " << lit << " hits lit by a frame's last step, at most " << guided
            << " samples guided a frame, " << changed
            << " colour steps between frames, summed over the run");
    CHECK(changed > 0);
    CHECK(lit > 0u);
    CHECK((guided > 0u) == setting.guide);
  }
}

// R431 (`renderer.gi.diagnose`; frame-waits-on-the-card.md §20). A term taken out of the sample
// pass must leave the ray, or the rung times nothing: a program whose result does not depend on
// its ray need not trace it. The record's count of rays cannot see that, since it counts threads
// and not queries. A roof can: over the field, out of the frame, twelve hours on, when the sun is
// down and the harmonics know no geometry, so the cache's rays are the only thing in the frame
// that can tell the field under it from the field without it. With the mode off the two pictures
// are the floor. To see it red, give gi_update.slang's `k_gi_out_escaped`, `k_gi_out_hit` and
// `k_gi_out_near` one value: word 1's two pictures should then be one. (Not that the ray goes to
// the nearest surface: a hit against a miss alone moves the picture.)
TEST_CASE("gi cache: with a term out the bounce's rays still find what is over them") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("gi cache unavailable here: " << gpu.why);
    return;
  }
  const test::TempDir tmp("engine_gi_terms_out");
  const Fixture field = field_fixture(tmp.native(), WorldPos{});
  SceneDesc roofed = field.desc;
  SceneInstance roof;  // the slab's own size, 13.75 m over it and inside the volume round the eye
  roof.transform.position = Vec3{0.0f, 14.0f, 0.0f};
  roof.transform.scale = Vec3{24.0f, 0.5f, 24.0f};
  roofed.instances.push_back(roof);
  constexpr f64 k_night_s = 43200.0;
  constexpr u32 k_frames = 16;
  const auto drawn = [&](const SceneDesc& desc, const char* mode, u32 word, f64 sky_time_s,
                         CapturedFrame& out) {
    const ScopedTunable gi("renderer.gi.mode", mode);
    const std::string text = std::to_string(word);
    const ScopedTunable terms("renderer.gi.diagnose", text.c_str());
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, desc, false), rig.error);
    CHECK(rig.resolved.gi_diagnose == (rig.resolved.gi_mode == GiMode::Off ? 0u : word));
    FrameDesc frame;
    frame.camera = field.camera;
    frame.sky_time_s = sky_time_s;
    for (u32 i = 0; i + 1 < k_frames; ++i) {
      frame.frame_index = i;
      REQUIRE_MESSAGE(rig.renderer.render_offscreen(frame, &rig.error), rig.error);
    }
    frame.frame_index = k_frames - 1;
    REQUIRE_MESSAGE(rig.renderer.capture(frame, CaptureChannels{}, out, &rig.error), rig.error);
    return rig.renderer.stats().gi;
  };

  CapturedFrame open;
  CapturedFrame covered;
  (void)drawn(field.desc, "off", 0u, k_night_s, open);
  (void)drawn(roofed, "off", 0u, k_night_s, covered);
  const u64 floor = bytes_apart(open, covered);
  const u64 pixels = static_cast<u64>(k_width) * k_height;
  MESSAGE("the mode off, by night: the roof moves " << floor << " colour steps");
  for (const u32 word : {0u, gfx::k_gi_diagnose_shading, gfx::k_gi_diagnose_material,
                         gfx::k_gi_diagnose_sun, gfx::k_gi_diagnose_read,
                         gfx::k_gi_diagnose_shell, gfx::k_gi_diagnose_all}) {
    INFO("word " << word);
    const GiStats without = drawn(field.desc, "bounce", word, k_night_s, open);
    const GiStats with = drawn(roofed, "bounce", word, k_night_s, covered);
    const u64 apart = bytes_apart(open, covered);
    MESSAGE("word " << word << ", by night: the roof moves " << apart << " colour steps; rays "
                    << without.rays << " open and " << with.rays << " covered, " << without.dropped
                    << " and " << with.dropped << " inserts turned away");
    CHECK(apart > floor + pixels);  // more than a step a pixel past the floor
    CHECK(without.rays > 0u);
    CHECK(with.rays > 0u);
    // The samples round the eye are what the last bit takes out, and nothing else does.
    CHECK((without.shell == 0u) == ((word & gfx::k_gi_diagnose_shell) != 0u));
  }

  // And each term of the hit's was in the picture: by day, with it out, another is drawn.
  CapturedFrame whole;
  (void)drawn(field.desc, "bounce", 0u, 0.0, whole);
  for (const u32 word : {gfx::k_gi_diagnose_shading, gfx::k_gi_diagnose_material,
                         gfx::k_gi_diagnose_sun, gfx::k_gi_diagnose_read}) {
    CapturedFrame out;
    (void)drawn(field.desc, "bounce", word, 0.0, out);
    const u64 apart = bytes_apart(whole, out);
    MESSAGE("word " << word << ", by day: " << apart << " colour steps from word 0");
    CHECK(apart > 0u);
  }
}

TEST_CASE("gi cache: the frames with the cache on make no buffer and allocate as the mode off") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("gi cache unavailable here: " << gpu.why);
    return;
  }
  const test::TempDir tmp("engine_gi_frame_loop");
  const Fixture fixture = box_fixture(tmp.native());
  u64 allocations[2] = {0, 0};
  // Stage 4's volume round the eye and its samples on (their defaults, stated): the volume is a
  // row of the cull block and the samples ride in the sample pass's dispatch, no buffer of either.
  const ScopedTunable shell("renderer.gi.shell_m", "24");
  const ScopedTunable shell_rays("renderer.gi.shell_rays", "65536");
  for (u32 m = 0; m < 2; ++m) {
    const ScopedTunable mode("renderer.gi.mode", m == 0 ? "off" : "sky");
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, fixture.desc, false), rig.error);
    FrameDesc frame;
    frame.camera = fixture.camera;
    for (u32 i = 0; i < 8; ++i) {
      frame.frame_index = i;
      REQUIRE_MESSAGE(rig.renderer.render_offscreen(frame, &rig.error), rig.error);
    }
    const u64 buffers = gfx::buffers_created_on_thread();
    const u64 before = mem::allocations_on_thread();
    for (u32 i = 8; i < 24; ++i) {
      frame.frame_index = i;
      REQUIRE_MESSAGE(rig.renderer.render_offscreen(frame, &rig.error), rig.error);
    }
    allocations[m] = mem::allocations_on_thread() - before;
    CHECK(gfx::buffers_created_on_thread() == buffers);
  }
  MESSAGE("engine allocations over sixteen frames: " << allocations[0] << " off, " << allocations[1]
                                                     << " with the cache");
  CHECK(allocations[1] <= allocations[0]);
}

// ---- stage 2 (renderer.md, "Indirect light: the world-space cache", "Stage 2") ----------------

TEST_CASE("gi cache: the young cells' rays never pass the frame's budget") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("gi cache unavailable here: " << gpu.why);
    return;
  }
  const test::TempDir tmp("engine_gi_budget");
  const Fixture fixture = box_fixture(tmp.native());
  // 3,000 rays over the box's 16,384 pixels: a trickle window of eleven pixels, 1,490 of them, and
  // the young candidates the rest of the budget.
  constexpr u32 k_budget = 3000;
  const ScopedTunable mode("renderer.gi.mode", "bounce");
  const ScopedTunable rays("renderer.gi.rays_per_frame", "3000");
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, fixture.desc, false), rig.error);
  const u32 windows =
      (k_width * k_height + gfx::gi_trickle_stride(u64{k_width} * k_height, k_budget) - 1) /
      gfx::gi_trickle_stride(u64{k_width} * k_height, k_budget);
  FrameDesc frame;
  frame.camera = fixture.camera;
  u32 most = 0;
  u32 least = ~0u;
  for (u32 i = 0; i < 48; ++i) {
    frame.frame_index = i;
    REQUIRE_MESSAGE(rig.renderer.render_offscreen(frame, &rig.error), rig.error);
    const GiStats& gi = rig.renderer.stats().gi;
    // A frame's steps each keep the budget (stage 5: the first frame records the pre-roll's too).
    const u32 steps = 1 + rig.renderer.stats().gi_preroll_steps;
    CHECK(gi.rays <= k_budget * steps);
    if (i == 0) CHECK(steps == 1 + rig.resolved.gi_preroll);
    if (i > 0) CHECK(steps == 1);
    if (gi.samples == 0) continue;  // the stats of a frame before the first sample
    // The view's own rays: the samples round the eye take two a direction that met a surface
    // (one where its cells are whole and it is kept, stage 8) and one otherwise, out of the young
    // half.
    CHECK(gi.shell_kept <= gi.shell_hits);
    const u32 view_rays = (gi.rays - gi.shell - (gi.shell_hits - gi.shell_kept)) / steps;
    most = std::max(most, view_rays);
    least = std::min(least, view_rays);
  }
  MESSAGE("rays a frame: " << most << " at most, " << least << " at least, " << windows
                           << " trickle windows, a budget of " << k_budget);
  // The young cells took rays past the trickle while the box filled, and none once it had.
  CHECK(most > windows);
  CHECK(least <= windows);
}

TEST_CASE("gi cache: a rounded rock draws no cell-sized blocks where its faces meet") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("gi cache unavailable here: " << gpu.why);
    return;
  }
  const test::TempDir tmp("engine_gi_rock");
  const Fixture fixture = rock_fixture(tmp.native());
  // Cells 3 to 4 pixels wide at this distance and size, so a block is a few pixels and its edge a
  // step the count sees; the forest's cells are ten pixels at 3840x2160.
  const ScopedTunable scale("renderer.gi.cell_scale", "0.03");
  CaptureChannels channels;
  channels.ids = true;
  CapturedFrame shots[3];
  u64 extra[3] = {0, 0, 0};
  const char* names[3] = {"off", "bounce without the faces' blend", "bounce"};
  for (u32 m = 0; m < 3; ++m) {
    const ScopedTunable mode("renderer.gi.mode", m == 0 ? "off" : "bounce");
    const ScopedTunable faces("renderer.gi.face_blend", m == 2 ? "true" : "false");
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, fixture.desc, false), rig.error);
    FrameDesc frame;
    frame.camera = fixture.camera;
    for (u32 i = 0; i + 1 < 64; ++i) {
      frame.frame_index = i;
      REQUIRE_MESSAGE(rig.renderer.render_offscreen(frame, &rig.error), rig.error);
    }
    frame.frame_index = 63;
    REQUIRE_MESSAGE(rig.renderer.capture(frame, channels, shots[m], &rig.error), rig.error);
    // Seven more frames' counts for the two cache runs (stage 5): one frame's count moves by a
    // few steps with the cache's noise, which is as much as the two runs differ by.
    for (u32 i = 0; m > 0 && i < 7; ++i) {
      frame.frame_index = 64 + i;
      CapturedFrame more;
      REQUIRE_MESSAGE(rig.renderer.capture(frame, channels, more, &rig.error), rig.error);
      extra[m] += cache_steps(more, shots[0], 1, 2);
    }
  }
  const u64 hard = cache_steps(shots[1], shots[0], 1, 2) + extra[1];
  const u64 blended = cache_steps(shots[2], shots[0], 1, 2) + extra[2];
  MESSAGE("the rock's cache term, steps of more than 2 in 255 between neighbours: "
          << hard << " " << std::string(names[1]) << ", " << blended << " with it");
  CHECK(blended < hard);
}

TEST_CASE("gi cache: the levers against the reference at three bounces") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("gi cache unavailable here: " << gpu.why);
    return;
  }
  const test::TempDir tmp("engine_gi_levers");
  const Fixture fixtures[] = {box_fixture(tmp.native()), field_fixture(tmp.native(), WorldPos{})};
  // The plain read (any cell with a sample read whole, no young rays, no fallback, one face, no
  // volume and no samples round the eye), stage 2's and stage 4's numbers on the ladder, and the
  // defaults. Stage 5 (2026-11-10) cut this table from sixteen rows: the ladder replaced the read
  // the one-at-a-time rows were steps of, so those rows no longer named anything that exists.
  struct Levers {
    const char* name;
    const char* confident;
    const char* evict;
    const char* young;
    const char* fallback;
    const char* faces;
    const char* shell;       // the volume round the eye, metres (0: none)
    const char* shell_rays;  // the samples round the eye a frame (0: none)
  };
  const Levers steps[] = {
      {"the plain read", "1", "0", "false", "false", "false", "0", "0"},
      {"stage 2's numbers", "32", "16", "true", "true", "true", "0", "0"},
      {"stage 4's numbers", "32", "16", "true", "true", "true", "48", "65536"},
      {"the defaults (stage 5)", "255", "16", "true", "true", "true", "24", "65536"},
  };
  constexpr u32 k_steps = sizeof(steps) / sizeof(steps[0]);
  constexpr u32 k_defaults = 3;
  const ScopedTunable mode("renderer.gi.mode", "bounce");
  for (const Fixture& fixture : fixtures) {
    ReferenceFrame reference;
    f64 flip[k_steps];
    for (u32 s = 0; s < k_steps; ++s) {
      const ScopedTunable confident("renderer.gi.confident", steps[s].confident);
      const ScopedTunable evict("renderer.gi.evict_age", steps[s].evict);
      const ScopedTunable young("renderer.gi.young_rays", steps[s].young);
      const ScopedTunable fallback("renderer.gi.hit_fallback", steps[s].fallback);
      // R591: the plain read's hit is stage 1's, two levels and nothing under them; the others'
      // walks the ladder.
      const ScopedTunable two_levels("renderer.gi.hit_two_levels", s == 0 ? "true" : "false");
      const ScopedTunable faces("renderer.gi.face_blend", steps[s].faces);
      const ScopedTunable shell("renderer.gi.shell_m", steps[s].shell);
      const ScopedTunable shell_rays("renderer.gi.shell_rays", steps[s].shell_rays);
      Rig rig;
      REQUIRE_MESSAGE(rig.build(gpu.device, fixture.desc, s == 0), rig.error);
      if (s == k_defaults) {
        // The row is the defaults, not a copy of them that could fall behind.
        CHECK(rig.resolved.gi_confident == gfx::k_gi_confident);
        CHECK(rig.resolved.gi_shell_m == 24.0f);
        CHECK(rig.resolved.gi_shell_rays == 65536u);
      }
      CapturedFrame shot;
      REQUIRE_MESSAGE(capture_after(rig, fixture.camera, 64, shot), rig.error);
      // With both knobs at 0 no view carries the volume and no direction is traced.
      if (std::string(steps[s].shell) == "0") CHECK(rig.renderer.stats().gi_shell_views == 0);
      if (std::string(steps[s].shell_rays) == "0") CHECK(rig.renderer.stats().gi.shell == 0);
      if (s == 0) {
        ReferenceSettings settings;
        settings.spp = 512;
        settings.batch = 64;
        settings.max_bounces = 3;
        settings.pixel_center = true;
        REQUIRE_MESSAGE(rig.reference.render(fixture.camera, settings, reference, &rig.error),
                        rig.error);
      }
      image::ImageMetrics metric;
      std::string error;
      REQUIRE_MESSAGE(
          image::compare_images(image_of(reference.width, reference.height, reference.color),
                                image_of(shot.width, shot.height, shot.color),
                                image::MetricsOptions{}, metric, nullptr, &error),
          error);
      flip[s] = static_cast<f64>(metric.flip_mean);
      MESSAGE(fixture.name << ", " << std::string(steps[s].name) << ": FLIP mean "
                           << metric.flip_mean << ", p95 " << metric.flip_percentile << ", PSNR "
                           << metric.psnr << ", mean luma " << mean_luma(shot.color)
                           << " against the reference's " << mean_luma(reference.color));
    }
    // The defaults are at least as near the reference as the plain read on both fixtures: what
    // stage 5 changed is when the light arrives, and it may not cost where it arrives at.
    CHECK(flip[k_defaults] <= flip[0]);
  }
}

// **The direct picture does not change** (stage 4): a caster round the eye outside the sun's swept
// volume can shadow no receiver in view (the sweep is every point a sun ray from the view reaches),
// so the sun's shadow, the ids and the depth are the same bytes with the volume as without it.
// `ResolveMode::Shadow` draws the sun's term alone; the volume is fitted wherever the cache is
// made, so the resolve's debug mode keeps it (`Stats::gi_shell_views`), and it does add casters.
TEST_CASE("gi cache: the volume round the eye changes no shadow, id or depth") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("gi cache unavailable here: " << gpu.why);
    return;
  }
  const test::TempDir tmp("engine_gi_shell_direct");
  const Fixture fixtures[] = {box_fixture(tmp.native()), field_fixture(tmp.native(), WorldPos{})};
  CaptureChannels channels;
  channels.ids = true;
  channels.depth = true;
  const ScopedTunable mode("renderer.gi.mode", "bounce");
  for (const Fixture& fixture : fixtures) {
    // Each fixture seen the other way, so its geometry stands behind the eye, where only the
    // volume round the eye (or the sun's sweep) keeps it in the structures.
    Camera camera = fixture.camera;
    camera.target = camera.position + (camera.position - fixture.camera.target);
    CapturedFrame shots[2];
    u32 casters[2] = {0, 0};
    u32 views[2] = {0, 0};
    for (u32 m = 0; m < 2; ++m) {
      const ScopedTunable shell("renderer.gi.shell_m", m == 0 ? "0" : "48");
      Rig rig;
      REQUIRE_MESSAGE(rig.build(gpu.device, fixture.desc, false, gfx::ResolveMode::Shadow),
                      rig.error);
      REQUIRE_MESSAGE(capture_after(rig, camera, 4, shots[m]), rig.error);
      FrameDesc frame;
      frame.camera = camera;
      frame.frame_index = 4;
      CapturedFrame again;
      REQUIRE_MESSAGE(rig.renderer.capture(frame, channels, again, &rig.error), rig.error);
      shots[m] = std::move(again);
      casters[m] = rig.renderer.stats().shadow_casters;
      views[m] = rig.renderer.stats().gi_shell_views;
    }
    MESSAGE(fixture.name << ": casters " << casters[0] << " without the volume, " << casters[1]
                         << " with it; colour steps apart " << bytes_apart(shots[0], shots[1]));
    CHECK(views[0] == 0);
    CHECK(views[1] == 1);
    // The field's cubes behind the eye are outside the sun's sweep, so the volume adds casters
    // there and the comparison sees something; the box's walls are inside the sweep already.
    if (&fixture == &fixtures[1]) CHECK(casters[1] > casters[0]);
    REQUIRE(shots[0].color.size() == shots[1].color.size());
    CHECK(std::memcmp(shots[0].color.data(), shots[1].color.data(), shots[0].color.size()) == 0);
    REQUIRE(shots[0].ids.size() == shots[1].ids.size());
    CHECK(std::memcmp(shots[0].ids.data(), shots[1].ids.data(),
                      shots[0].ids.size() * sizeof(u32)) == 0);
    REQUIRE(shots[0].depth.size() == shots[1].depth.size());
    CHECK(std::memcmp(shots[0].depth.data(), shots[1].depth.data(),
                      shots[0].depth.size() * sizeof(f32)) == 0);
  }
}

// The volume round the eye on the CPU (eye_shell.h): the cull pass's test, which is
// `caster_volume_contains_sphere`, keeps a cluster sphere exactly when it comes within the radius
// of the eye, over a lattice of spheres in and round the cube that bounds it.
TEST_CASE("gi cache: the volume round the eye keeps the spheres that come within its radius") {
  const Vec3 eye{3.5f, -2.0f, 7.25f};
  constexpr f32 k_radius = 24.0f;
  CasterVolume volume;
  REQUIRE(fit_eye_shell_volume(eye, k_radius, volume));
  CHECK(volume.plane_count == 6);
  CasterVolume none;
  CHECK_FALSE(fit_eye_shell_volume(eye, 0.0f, none));
  CHECK(none.plane_count == 0);
  u32 kept = 0;
  u32 wrong = 0;
  for (i32 z = -8; z <= 8; ++z) {
    for (i32 y = -8; y <= 8; ++y) {
      for (i32 x = -8; x <= 8; ++x) {
        const Vec3 c = eye + Vec3{static_cast<f32>(x) * 4.1f, static_cast<f32>(y) * 3.7f,
                                  static_cast<f32>(z) * 4.3f};
        const f32 r = 0.5f + 0.75f * static_cast<f32>((x + 2 * y + 3 * z + 60) % 5);
        const Vec3 d = c - eye;
        const f32 distance = std::sqrt(dot(d, d));
        // A margin of a millimetre either side of the boundary, where float rounding decides.
        if (std::fabs(distance - (k_radius + r)) < 1e-3f) continue;
        const bool expected = distance <= k_radius + r;
        const bool got = caster_volume_contains_sphere(volume, c, r);
        kept += got ? 1u : 0u;
        wrong += got != expected ? 1u : 0u;
      }
    }
  }
  MESSAGE("spheres kept: " << kept << " of " << 17 * 17 * 17);
  CHECK(kept > 0);
  CHECK(wrong == 0);
}

namespace {

// What the pixels of a counted picture say (R224's case, below).
struct ReadTally {
  u64 covered = 0, floor = 0, first_one = 0, first_four = 0, floor_eight = 0, floor_empty = 0;
  u64 floor_second = 0, near_edge = 0, near_edge_two = 0, off_edge = 0, off_edge_two = 0;
  u64 broken = 0, capped = 0, black_covered = 0, lit_uncovered = 0;
};

// `surface` is the plain picture's ids and normals: the counting frame's own normals channel would
// be drawn by the counting module.
ReadTally tally_reads(const CapturedFrame& counted, const CapturedFrame& surface) {
  ReadTally out;
  for (u32 i = 0; i < counted.width * counted.height; ++i) {
    const gfx::GiReadCount c = gfx::gi_read_count_of(
        counted.color[i * 4 + 0], counted.color[i * 4 + 1], counted.color[i * 4 + 2]);
    const u32 instance = surface.ids[i * k_id_words];
    if (instance == k_no_id) {
      if (c.levels() != 0 || c.probes != 0) ++out.lit_uncovered;
      continue;
    }
    ++out.covered;
    if (c.levels() == 0) ++out.black_covered;
    if (c.capped()) ++out.capped;
    if (c.probes > 8 * c.levels() || c.hits > c.probes || c.empty > c.levels() ||
        (c.hits == 0) != (c.empty == c.levels())) {
      ++out.broken;
    }
    if (c.first == 1) ++out.first_one;
    if (c.first == gfx::k_gi_ladder) ++out.first_four;
    if (instance == 0) {
      ++out.floor;
      if (c.probes == 8 * c.levels()) ++out.floor_eight;
      if (c.second != 0) ++out.floor_second;
      out.floor_empty += c.empty;
      continue;
    }
    // The rock's normal, its components by size: a second face from 0.6 of the largest up
    // (`gi_face_blend`). A band of 0.03 either side is left out, more than eight bits blur.
    f32 a[3];
    for (u32 k = 0; k < 3; ++k)
      a[k] = std::fabs(static_cast<f32>(surface.normals[i * 3 + k]) / 255.0f * 2.0f - 1.0f);
    std::sort(a, a + 3);
    const f32 share = a[1] / a[2];
    if (share > 0.63f) {
      ++out.near_edge;
      if (c.second != 0) ++out.near_edge_two;
    } else if (share < 0.57f) {
      ++out.off_edge;
      if (c.second != 0) ++out.off_edge_two;
    }
  }
  return out;
}

}  // namespace

// R224 (docs/experiments/gi-cache-read.md, "R224: a pixel's read counted"): the count of what a
// pixel's read of the cache does, taken with the measurement module in the place of the module the
// renderer names, and held to what the walk must do on the rock and its slab. **Warm**, every cell
// whole at one sample: the floor, whose normal is one axis, is one face and one level of eight
// buckets, and the rock reads a second face exactly where its normal is near a face's edge.
// **Cold**, about one sample in the whole cache: every pixel walks the ladder's four levels, most
// of them empty. Both: no more than eight buckets a level, no hit without a probe, a read with no
// hit has every level empty, no field at its cap, and a pixel with no surface is black.
//
// A floor pixel's level is eight buckets but where its millimetre lies on a cell's centre plane,
// where a corner's weight is zero and is not looked up: a pixel in fifty or so at these cells.
TEST_CASE("gi cache: what a pixel's read does is counted into its codes") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("gi cache unavailable here: " << gpu.why);
    return;
  }
  const test::TempDir tmp("engine_gi_read_count");
  const Fixture fixture = rock_fixture(tmp.native());
  // The measurement module under the name of the one this scene draws with (shadows traced, no
  // water, no layered ground, no stochastic material). No source, so nothing recompiles it.
  const std::string spirv = tmp.file("parts.spv");
  const std::string_view module_bytes(
      reinterpret_cast<const char*>(
          shaders::k_visibility_resolve_rt_terrain_stochastic_parts_spirv),
      shaders::k_visibility_resolve_rt_terrain_stochastic_parts_spirv_size);
  REQUIRE(io::write_file(spirv, module_bytes) == io::Status::Ok);
  const std::string manifest = tmp.file("parts.json");
  REQUIRE(io::write_file(manifest,
                         "{\"slangc\": \"none\", \"shaders\": [{\"name\": "
                         "\"visibility_resolve_rt\", \"source\": \"\", \"spirv\": \"" +
                             slashes(spirv) + "\"}]}") == io::Status::Ok);

  const ScopedTunable scale("renderer.gi.cell_scale", "0.03");
  const ScopedTunable spread("renderer.gi.spread", "false");
  const ScopedTunable classes("renderer.resolve.classes", "off");
  CapturedFrame surface;
  {
    const ScopedTunable mode("renderer.gi.mode", "off");
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, fixture.desc, false), rig.error);
    FrameDesc frame;
    frame.camera = fixture.camera;
    CaptureChannels channels;
    channels.ids = true;
    channels.normals = true;
    REQUIRE_MESSAGE(rig.renderer.capture(frame, channels, surface, &rig.error), rig.error);
  }

  const ScopedTunable mode("renderer.gi.mode", "bounce");
  const std::string word = std::to_string(gfx::k_resolve_diagnose_read_count);
  const ScopedTunable diagnose("renderer.resolve.diagnose", word.c_str());
  ReadTally warm;
  ReadTally cold;
  {
    const ScopedTunable confident("renderer.gi.confident", "1");
    Rig rig;
    rig.shader_manifest = manifest;
    REQUIRE_MESSAGE(rig.build(gpu.device, fixture.desc, false), rig.error);
    REQUIRE((rig.renderer.resolve_diagnose() & gfx::k_resolve_diagnose_read_count) ==
            gfx::k_resolve_diagnose_read_count);  // the word reached the pipeline
    CapturedFrame shot;
    REQUIRE_MESSAGE(capture_after(rig, fixture.camera, 8, shot), rig.error);
    warm = tally_reads(shot, surface);
  }
  {
    const ScopedTunable rays("renderer.gi.rays_per_frame", "1");
    const ScopedTunable preroll("renderer.gi.preroll", "0");
    const ScopedTunable shell("renderer.gi.shell_rays", "0");
    Rig rig;
    rig.shader_manifest = manifest;
    REQUIRE_MESSAGE(rig.build(gpu.device, fixture.desc, false), rig.error);
    REQUIRE((rig.renderer.resolve_diagnose() & gfx::k_resolve_diagnose_read_count) ==
            gfx::k_resolve_diagnose_read_count);  // the word reached the pipeline
    CapturedFrame shot;
    REQUIRE_MESSAGE(capture_after(rig, fixture.camera, 1, shot), rig.error);
    cold = tally_reads(shot, surface);
  }
  for (const ReadTally* t : {&warm, &cold}) {
    const std::string name = t == &warm ? "warm" : "cold";
    MESSAGE(name << ": " << t->covered << " covered, first face one level " << t->first_one
                 << ", four levels " << t->first_four << "; floor " << t->floor
                 << ", eight buckets a level " << t->floor_eight << ", empty levels "
                 << t->floor_empty << "; rock near a face's edge " << t->near_edge
                 << ", with two faces " << t->near_edge_two << ", off it " << t->off_edge
                 << ", with two faces " << t->off_edge_two);
    INFO(name);
    REQUIRE(t->floor > 1000u);
    REQUIRE(t->near_edge > 100u);
    REQUIRE(t->off_edge > 100u);
    CHECK(t->broken == 0u);
    CHECK(t->capped == 0u);
    CHECK(t->black_covered == 0u);
    CHECK(t->lit_uncovered == 0u);
    CHECK(t->floor_second == 0u);
    CHECK(t->floor_eight * 10 > t->floor * 8);
    CHECK(t->near_edge_two == t->near_edge);
    CHECK(t->off_edge_two == 0u);
  }
  CHECK(warm.first_one * 100 >= warm.covered * 95);
  CHECK(warm.floor_empty * 100 <= warm.floor * 5);
  CHECK(cold.first_four == cold.covered);
  CHECK(cold.floor_empty > cold.floor * 2);
}
