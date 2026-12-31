// The frame's word of the sun's disc (roadmap R455; systems/renderer/sun_disc.h;
// docs/experiments/sun-disc-shadows.md, "A frame with no history"), with no device: a frame with no
// frame before it keeps the disc's middle, the disc opens over one cycle after it and closes by
// degrees as the view turns, only a renderer that settles the sample may have it, and the switch
// moves a pipeline's word only when on. That an opening disc leaves an edge where it is, is
// domain/gfx/tests/sun_disc_tests.cpp's.
#include <domain/gfx/sun_disc.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/sun_disc.h>
#include <systems/renderer/view_set.h>

#include <doctest/doctest.h>

#include <cmath>

using namespace engine;
using namespace engine::renderer;

namespace {

SunDiscFrame frame_at(u64 since_reset, f32 turn_px = 0.0f) {
  SunDiscFrame out;
  out.frames_since_reset = since_reset;
  out.phases = 16;
  sample_offset(static_cast<u32>(since_reset % 16u), out.offset_x, out.offset_y);
  out.turn_px = turn_px;
  return out;
}

u32 share_of(u32 word) { return word >> 24; }

Camera facing(f32 yaw) {
  Camera camera;
  camera.position = absolute(WorldPos::origin(), Vec3{0.0f, 2.0f, 0.0f});
  camera.target = absolute(WorldPos::origin(),
                           Vec3{100.0f * std::sin(yaw), 2.0f, -100.0f * std::cos(yaw)});
  camera.fov_y = 0.96f;
  return camera;
}

}  // namespace

TEST_CASE("sun disc: a frame with no history keeps the middle and the disc opens after it") {
  SunDiscState state;
  CHECK(sun_disc_word(frame_at(0), state) == 0u);
  for (u64 i = 1; i < 16; ++i) {
    CAPTURE(i);
    const SunDiscFrame at = frame_at(i);
    const u32 word = sun_disc_word(at, state);
    CHECK(word == gfx::pack_sun_disc(at.offset_x + 0.5f, at.offset_y + 0.5f, share_of(word)));
    // A sixteenth of 255 a frame, to the nearest.
    CHECK(share_of(word) == (static_cast<u32>(i) * 255u + 8u) / 16u);
  }
  CHECK(share_of(sun_disc_word(frame_at(16), state)) == gfx::k_sun_disc_whole_share);
  CHECK(share_of(sun_disc_word(frame_at(400), state)) == gfx::k_sun_disc_whole_share);
  // A frame that follows none, late in the run (a debug view's): the middle, and the opening anew,
  // whatever the count of the frames since the reset.
  CHECK(sun_disc_word(frame_at(0), state) == 0u);
  CHECK(share_of(sun_disc_word(frame_at(402), state)) == 16u);
}

// No threshold: half a pixel more of a turn takes at most a thirty-second of the disc away.
TEST_CASE("sun disc: a turn closes the disc by degrees and does not start it again") {
  SunDiscState state;
  for (u64 i = 0; i < 40; ++i)
    (void)sun_disc_word(frame_at(i), state);
  const auto share_at = [&state](f32 turn_px) {
    return share_of(sun_disc_word(frame_at(40, turn_px), state));
  };
  CHECK(share_at(k_sun_disc_open_turn_px) == 255u);
  CHECK(share_at(15.0f) == 143u);
  CHECK(share_at(16.0f) == 128u);
  CHECK(share_at(17.0f) == 112u);
  CHECK(sun_disc_word(frame_at(40, k_sun_disc_closed_turn_px), state) == 0u);
  CHECK(sun_disc_word(frame_at(40, 500.0f), state) == 0u);
  u32 before = 255u;
  for (u32 half = 0; half <= 60; ++half) {
    CAPTURE(half);
    const u32 share = share_at(0.5f * static_cast<f32>(half));
    CHECK(share <= before);
    CHECK(before - share <= 8u);
    before = share;
  }
  CHECK(share_at(0.0f) == 255u);
}

TEST_CASE("sun disc: a turn is measured in the picture's pixels") {
  CHECK(sun_disc_turn_px(facing(0.3f), facing(0.3f), 2160) == 0.0f);
  // A hundredth of a radian at 0.96 radians over 2160 rows is 22.5 pixels.
  CHECK(sun_disc_turn_px(facing(0.30f), facing(0.31f), 2160) ==
        doctest::Approx(22.5).epsilon(0.01));
  Camera moved = facing(0.3f);
  moved.position = absolute(moved.position, Vec3{5.0f, 0.0f, 0.0f});
  moved.target = absolute(moved.target, Vec3{5.0f, 0.0f, 0.0f});
  CHECK(sun_disc_turn_px(facing(0.3f), moved, 2160) < 0.1f);
}

TEST_CASE("sun disc: only the engine's own accumulation settles the sample") {
  ResolvedSettings r;
  r.reconstruction_phases = 16;
  r.accumulation = Accumulation::Off;
  CHECK_FALSE(sun_disc_settles(r, false));
  r.accumulation = Accumulation::On;
  r.accumulation_weight = 0.1f;
  r.accumulation_light_follow = 0;
  r.accumulation_light_moments = 0.0f;
  CHECK(sun_disc_settles(r, false));
  r.accumulation = Accumulation::Mean;
  CHECK(sun_disc_settles(r, false));
  r.reconstruction_phases = 2;
  CHECK_FALSE(sun_disc_settles(r, false));
  r.reconstruction_phases = 4;
  CHECK(sun_disc_settles(r, false));
  r.accumulation_light_follow = 1;
  CHECK_FALSE(sun_disc_settles(r, false));
  r.accumulation_light_follow = 0;
  r.accumulation_light_moments = 1.0f;
  CHECK_FALSE(sun_disc_settles(r, false));
}

// The blend settles nothing where a new frame is most of the picture, nor in a view resampled from
// a wider source, which the accumulation gives no history; the mean of a cycle settles both.
TEST_CASE("sun disc: a heavy new frame and a resampled view settle nothing") {
  ResolvedSettings r;
  r.reconstruction_phases = 16;
  r.accumulation_light_follow = 0;
  r.accumulation_light_moments = 0.0f;
  for (const Accumulation accumulation : {Accumulation::On, Accumulation::Mean}) {
    const bool mean = accumulation == Accumulation::Mean;
    CAPTURE(mean);
    r.accumulation = accumulation;
    r.accumulation_weight = 0.1f;
    CHECK(sun_disc_settles(r, true) == mean);
    r.accumulation_weight = k_sun_disc_most_weight;
    CHECK(sun_disc_settles(r, false));
    r.accumulation_weight = 1.0f;
    CHECK(sun_disc_settles(r, false) == mean);
  }
}

TEST_CASE("sun disc: the switch is off and the constant is set by the word it is handed alone") {
  CHECK(sun_disc_tunable() == SunDisc::Off);
  const auto count = [](bool on) {
    gfx::Specialization spec;
    sun_disc_specialize(spec, on);
    return spec.count;
  };
  struct Restore {
    ~Restore() { (void)tunables::apply_overrides("renderer.shadow.sun_disc=off"); }
  } restore;
  // Whatever the switch says by now: a pipeline carries what its renderer read at the load. That
  // only a pipeline that traces is handed it is scene_pipeline_list_tests.cpp's.
  for (const char* now : {"renderer.shadow.sun_disc=off", "renderer.shadow.sun_disc=on",
                          "renderer.shadow.sun_disc=forced"}) {
    CAPTURE(now);
    REQUIRE(tunables::apply_overrides(now));
    CHECK(count(true) == 1u);
    CHECK(count(false) == 0u);
  }
}
