// A bounce's hit that asks the sky (`renderer.gi.hit_sky_ray`, off; roadmap R586;
// docs/subsystems/renderer.md, "A hit that asks the sky"), in pictures. Where the constant goes and
// what the shader asks before it casts are gi_diagnose_tests.cpp's, without a device; every case
// here needs one that traces, and none has been run on a card yet (2026-12-30): what is held is
// what the rule says must be so, and every figure is printed.
//
// Two scenes under the sky model's sun, at noon:
//   - **a wall and its hidden face**: a slab, and a wall 0.9 m high between the eye and the slab's
//     strip behind it. The eye sees over the wall onto that strip and never the wall's far face,
//     which lights the strip's rays from under a metre away: the fallback by the ray's length gives
//     such a hit nothing, and half the sky stands open before it.
//   - **a closed room** with the eye in it and nothing that shines: no ray leaves it, so a hit that
//     asks the sky is answered with nothing.
#include "gi_cache_rig.h"

#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/gfx/gi_cache.h>
#include <domain/gfx/visibility_resolve.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

using namespace engine;
using namespace engine::renderer;
using namespace engine::gi_cache_test;

namespace {

constexpr f64 k_noon_s = 12.0 * 3600.0;

scene::Sky clear_sky() {
  scene::Sky entry;
  entry.latitude_deg = 31.1f;
  entry.day_of_year = 100.0f;
  entry.turbidity = 1.6f;
  return entry;
}

Fixture wall_fixture(const std::filesystem::path& dir, bool sky) {
  const std::string cube = slashes(dir / "cube.glb");
  REQUIRE(write_cube(cube));
  Fixture out;
  out.name = "a wall and its hidden face";
  out.desc.meshes.push_back(cube);
  out.desc.ddc = slashes(dir / "ddc");
  if (sky) out.desc.sky = clear_sky();
  SceneInstance slab;
  slab.transform.position = Vec3{0.0f, -0.25f, 0.0f};
  slab.transform.scale = Vec3{12.0f, 0.5f, 12.0f};
  out.desc.instances.push_back(slab);
  SceneInstance wall;  // its far face at z = -0.1
  wall.transform.position = Vec3{0.0f, 0.45f, 0.0f};
  wall.transform.scale = Vec3{6.0f, 0.9f, 0.2f};
  out.desc.instances.push_back(wall);
  // Over the wall's top, onto the strip from about 0.4 m behind it.
  out.camera.position = WorldPos{0.0, 3.6, 1.0};
  out.camera.target = WorldPos{0.0, 0.0, -0.9};
  out.camera.znear = 0.05f;
  return out;
}

// A 4 m room, every wall facing in, with no opening.
Fixture closed_fixture(const std::filesystem::path& dir) {
  const std::string room = slashes(dir / "room.glb");
  MeshBuilder m;
  const f32 h = 2.0f;
  m.quad(Vec3{-h, -h, -h}, Vec3{h, -h, -h}, Vec3{h, -h, h}, Vec3{-h, -h, h}, Vec3{0, 1, 0});
  m.quad(Vec3{-h, h, -h}, Vec3{h, h, -h}, Vec3{h, h, h}, Vec3{-h, h, h}, Vec3{0, -1, 0});
  m.quad(Vec3{-h, -h, -h}, Vec3{-h, h, -h}, Vec3{-h, h, h}, Vec3{-h, -h, h}, Vec3{1, 0, 0});
  m.quad(Vec3{h, -h, -h}, Vec3{h, h, -h}, Vec3{h, h, h}, Vec3{h, -h, h}, Vec3{-1, 0, 0});
  m.quad(Vec3{-h, -h, -h}, Vec3{h, -h, -h}, Vec3{h, h, -h}, Vec3{-h, h, -h}, Vec3{0, 0, 1});
  m.quad(Vec3{-h, -h, h}, Vec3{h, -h, h}, Vec3{h, h, h}, Vec3{-h, h, h}, Vec3{0, 0, -1});
  REQUIRE(write_glb(room, m, Vec3{0.7f, 0.7f, 0.7f}, 0.9f));
  Fixture out;
  out.name = "a closed room";
  out.desc.meshes.push_back(room);
  out.desc.ddc = slashes(dir / "ddc");
  out.desc.instances.push_back(SceneInstance{0, Transform3{}});
  out.desc.sky = clear_sky();
  out.camera.position = WorldPos{-1.6, 0.6, 1.5};
  out.camera.target = WorldPos{1.0, -0.8, -0.6};
  out.camera.znear = 0.05f;
  return out;
}

struct Flight {
  std::vector<CapturedFrame> shots;
  std::vector<GiStats> counts;  // a frame late, as every count of the cache's
  u32 most_sky_rays() const {
    u32 out = 0;
    for (const GiStats& c : counts)
      out = std::max(out, c.sky_rays);
    return out;
  }
};

// `frames` frames from a renderer of their own; `step` metres along x a frame, so a flight that
// moves makes new cells in every one.
void fly(const gfx::Device& device, const Fixture& fixture, const char* setting, u32 frames,
         f64 step, Flight& out) {
  const ScopedTunable asks("renderer.gi.hit_sky_ray", setting);
  Rig rig;
  REQUIRE_MESSAGE(rig.build(device, fixture.desc, false), rig.error);
  REQUIRE(rig.resolved.gi_mode == GiMode::Bounce);
  REQUIRE(rig.resolved.gi_hit_sky_ray == (std::string(setting) == "true"));
  FrameDesc frame;
  frame.sky_time_s = k_noon_s;
  for (u32 i = 0; i < frames; ++i) {
    frame.frame_index = i;
    frame.camera = fixture.camera;
    const DVec3 moved{step * static_cast<f64>(i), 0.0, 0.0};
    frame.camera.position = frame.camera.position + moved;
    frame.camera.target = frame.camera.target + moved;
    CapturedFrame shot;
    REQUIRE_MESSAGE(rig.renderer.capture(frame, CaptureChannels{}, shot, &rig.error), rig.error);
    out.shots.push_back(std::move(shot));
    out.counts.push_back(rig.renderer.stats().gi);
  }
}

u64 apart(const CapturedFrame& a, const CapturedFrame& b) {
  REQUIRE(a.color.size() == b.color.size());
  u64 out = 0;
  for (u32 i = 0; i < a.color.size(); ++i)
    out += static_cast<u64>(std::abs(static_cast<i32>(a.color[i]) - static_cast<i32>(b.color[i])));
  return out;
}

f64 mean_code(const CapturedFrame& shot) {
  f64 sum = 0.0;
  for (u32 i = 0; i + 3 < shot.color.size(); i += 4)
    sum += static_cast<f64>(shot.color[i]) + shot.color[i + 1] + shot.color[i + 2];
  return sum / (3.0 * static_cast<f64>(shot.color.size() / 4));
}

}  // namespace

// The hidden face has no cell some eye fills, so its hits ask at every frame, and half the sky is
// open to them where the fallback gave a near hit nothing: the picture gains light and never the
// count alone. Red with the ray's answer made nothing, or with the constant given to no pipeline.
TEST_CASE("gi hit sky ray: a face no eye sees brings the sky it stands under") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("gi cache unavailable here: " << gpu.why);
    return;
  }
  const test::TempDir tmp("engine_gi_hit_sky_wall");
  const Fixture fixture = wall_fixture(tmp.native(), true);
  const ScopedTunable mode("renderer.gi.mode", "bounce");
  constexpr u32 k_frames = 24;
  Flight off;
  Flight on;
  fly(gpu.device, fixture, "false", k_frames, 0.0, off);
  fly(gpu.device, fixture, "true", k_frames, 0.0, on);
  const f64 without = mean_code(off.shots.back());
  const f64 with = mean_code(on.shots.back());
  MESSAGE("the strip behind the wall: a mean code of "
          << without << " without the ray and " << with << " with it; at most "
          << on.most_sky_rays() << " rays to the sky in a frame's last step");
  CHECK(off.most_sky_rays() == 0u);
  CHECK(on.most_sky_rays() > 0u);
  CHECK(with > without);
}

// No ray leaves the room, so what a hit asks is answered with nothing, where the fallback gave a
// share by its distance: the room is never lighter for the switch. Red with a blocked ray answered
// by the environment.
TEST_CASE("gi hit sky ray: a closed room is no lighter for it") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("gi cache unavailable here: " << gpu.why);
    return;
  }
  const test::TempDir tmp("engine_gi_hit_sky_room");
  const Fixture fixture = closed_fixture(tmp.native());
  const ScopedTunable mode("renderer.gi.mode", "bounce");
  constexpr u32 k_frames = 24;
  Flight off;
  Flight on;
  fly(gpu.device, fixture, "false", k_frames, 0.0, off);
  fly(gpu.device, fixture, "true", k_frames, 0.0, on);
  CHECK(on.most_sky_rays() > 0u);
  for (u32 i = 0; i < k_frames; ++i) {
    INFO("frame " << i);
    const f64 without = mean_code(off.shots[i]);
    const f64 with = mean_code(on.shots[i]);
    if (i == 0 || i + 1 == k_frames) {
      MESSAGE("the closed room, frame " << i << ": a mean code of " << without
                                        << " without the ray and " << with << " with it");
    }
    CHECK(with <= without);
  }
}

// A scene that names no sky casts none of these rays and draws the bytes it drew, the switch and
// the count's 64 bytes behind the guides notwithstanding. The young half is off, whose rays go to
// whichever wave asks first (as the two passes' case in gi_cache_tests.cpp keeps it out).
TEST_CASE("gi hit sky ray: a scene that names no sky draws the same bytes with it") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("gi cache unavailable here: " << gpu.why);
    return;
  }
  const test::TempDir tmp("engine_gi_hit_sky_none");
  const Fixture fixture = wall_fixture(tmp.native(), false);
  const ScopedTunable mode("renderer.gi.mode", "bounce");
  const ScopedTunable cache("renderer.gi.cache_mib", "1024");
  const ScopedTunable young("renderer.gi.young_rays", "false");
  constexpr u32 k_frames = 8;
  for (const char* split : {"false", "true"}) {
    INFO("split " << std::string(split));
    const ScopedTunable two("renderer.gi.split", split);
    Flight off;
    Flight on;
    fly(gpu.device, fixture, "false", k_frames, 0.03, off);
    fly(gpu.device, fixture, "true", k_frames, 0.03, on);
    CHECK(on.most_sky_rays() == 0u);
    u64 changed = 0;  // the fixture's premise: the frames are not one picture
    for (u32 i = 0; i < k_frames; ++i) {
      INFO("frame " << i);
      if (i > 0) changed += apart(off.shots[i - 1], off.shots[i]);
      CHECK(apart(off.shots[i], on.shots[i]) == 0u);
      CHECK(on.counts[i].rays == off.counts[i].rays);
      CHECK(on.counts[i].samples == off.counts[i].samples);
      CHECK(on.counts[i].cells == off.counts[i].cells);
      CHECK(on.counts[i].dropped == 0u);
    }
    CHECK(changed > 0u);
  }
}

// The ray's seed is what the split's list keeps whole, so both forms of the pass cast one ray, and
// both count it in the first block: the same bytes and the same counts, frame by frame, with the
// races the waves' order decides kept out as in the two passes' own case. Red with the seed taken
// from anything the record rounds or leaves out.
TEST_CASE("gi hit sky ray: the bounce in one pass and in two draws the same bytes with it") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("gi cache unavailable here: " << gpu.why);
    return;
  }
  const test::TempDir tmp("engine_gi_hit_sky_split");
  const Fixture fixture = wall_fixture(tmp.native(), true);
  const ScopedTunable mode("renderer.gi.mode", "bounce");
  const ScopedTunable cache("renderer.gi.cache_mib", "1024");
  const ScopedTunable young("renderer.gi.young_rays", "false");
  constexpr u32 k_frames = 12;
  for (const char* guided : {"false", "true"}) {  // the count's block stands behind the guides
    INFO("guide " << std::string(guided));
    const ScopedTunable guide("renderer.gi.guide", guided);
    Flight flights[3];  // one pass, two, and one again, which tells whether the fixture repeats
    for (u32 m = 0; m < 3; ++m) {
      const ScopedTunable split("renderer.gi.split", m == 1 ? "true" : "false");
      fly(gpu.device, fixture, "true", k_frames, 0.03, flights[m]);
    }
    for (u32 i = 0; i < k_frames; ++i) {
      for (u32 m = 1; m < 3; ++m) {
        INFO("frame " << i << ", " << std::string(m == 1 ? "two passes" : "one pass again"));
        CHECK(apart(flights[0].shots[i], flights[m].shots[i]) == 0u);
        CHECK(flights[m].counts[i].rays == flights[0].counts[i].rays);
        CHECK(flights[m].counts[i].cells == flights[0].counts[i].cells);
        CHECK(flights[m].counts[i].sky_rays == flights[0].counts[i].sky_rays);
        CHECK(flights[m].counts[i].dropped == 0u);
      }
      // One at most a hit, and the split counts the hits.
      CHECK(flights[1].counts[i].sky_rays <= flights[1].counts[i].hits);
    }
    CHECK(flights[1].most_sky_rays() > 0u);
  }
}
