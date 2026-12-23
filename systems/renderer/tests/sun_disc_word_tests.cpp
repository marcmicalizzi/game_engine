// The frame's word of the sun's disc (roadmap R455; systems/renderer/sun_disc.h;
// docs/experiments/sun-disc-shadows.md, "A frame with no history"), with no device: a frame with no
// frame before it keeps the disc's middle, the pixels' own turns grow over one cycle after it, a
// fast turn is the middle again, only a renderer that settles the sample may have it, and the
// switch moves a pipeline's word only when on.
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

u32 turn_share(u32 word) { return word >> 24; }

Camera facing(f32 yaw) {
  Camera camera;
  camera.position = absolute(WorldPos::origin(), Vec3{0.0f, 2.0f, 0.0f});
  camera.target = absolute(WorldPos::origin(),
                           Vec3{100.0f * std::sin(yaw), 2.0f, -100.0f * std::cos(yaw)});
  camera.fov_y = 0.96f;
  return camera;
}

}  // namespace

TEST_CASE("sun disc: a frame with no history keeps the middle and the sample grows after it") {
  SunDiscState state;
  CHECK(sun_disc_word(frame_at(0), state) == 0u);
  u32 before = 0;
  for (u64 i = 1; i < 16; ++i) {
    CAPTURE(i);
    const SunDiscFrame at = frame_at(i);
    const u32 word = sun_disc_word(at, state);
    CHECK(word == gfx::pack_sun_disc(at.offset_x + 0.5f, at.offset_y + 0.5f, turn_share(word)));
    CHECK(turn_share(word) == static_cast<u32>(i) * 255u / 16u);
    CHECK(turn_share(word) > before);
    before = turn_share(word);
  }
  CHECK(turn_share(sun_disc_word(frame_at(16), state)) == gfx::k_sun_disc_whole_turn);
  CHECK(turn_share(sun_disc_word(frame_at(400), state)) == gfx::k_sun_disc_whole_turn);
  // A cut: the middle again, and the growth from nothing.
  CHECK(sun_disc_word(frame_at(0), state) == 0u);
  CHECK(turn_share(sun_disc_word(frame_at(1), state)) == 15u);
}

TEST_CASE("sun disc: a fast turn draws the hard edge and the growth starts again") {
  SunDiscState state;
  for (u64 i = 0; i < 40; ++i)
    (void)sun_disc_word(frame_at(i), state);
  // At the line and below it nothing changes; past it the word is the middle.
  CHECK(turn_share(sun_disc_word(frame_at(40, k_sun_disc_fast_turn_px), state)) == 255u);
  for (u64 i = 41; i < 45; ++i)
    CHECK(sun_disc_word(frame_at(i, k_sun_disc_fast_turn_px + 1.0f), state) == 0u);
  CHECK(turn_share(sun_disc_word(frame_at(45), state)) == 15u);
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

TEST_CASE("sun disc: the switch is off and sets the constant only where rays are traced") {
  CHECK(sun_disc_tunable() == SunDisc::Off);
  const auto count = [](bool traced) {
    gfx::Specialization spec;
    sun_disc_specialize(spec, traced);
    return spec.count;
  };
  CHECK(count(true) == 0u);
  struct Restore {
    ~Restore() { (void)tunables::apply_overrides("renderer.shadow.sun_disc=off"); }
  } restore;
  for (const char* on : {"renderer.shadow.sun_disc=on", "renderer.shadow.sun_disc=forced"}) {
    CAPTURE(on);
    REQUIRE(tunables::apply_overrides(on));
    CHECK(count(true) == 1u);
    CHECK(count(false) == 0u);
  }
}
