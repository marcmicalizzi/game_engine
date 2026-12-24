// A ray marched through a frame's own depth (depth_march.h; roadmap R462; docs/experiments/
// depth-march-grounding.md): what it meets, that it never answers with a thing it passed behind,
// how the answer runs out at the picture's border, and which side of a surface it may show. Over
// made-up depths, no device; the shader is held to this mirror by depth_march_probe_tests.cpp.
#include "depth_march_picture.h"

#include <core/math/math.h>
#include <domain/gfx/depth_march.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <random>
#include <vector>

using namespace engine;
using namespace engine::gfx;
using namespace engine::gfx::test_march;

namespace {

constexpr f32 k_water_y = -2.0f;
constexpr f32 k_reach = 4000.0f;
constexpr u32 k_steps = 32;
constexpr f32 k_thickness = 0.1f;
constexpr u32 k_wall_colour = 7;
constexpr u32 k_bar_colour = 9;

// Forty metres out, from the water up to 10 m over the eye.
constexpr Upright k_wall{40.0f, -30.0f, 30.0f, -2.0f, 10.0f, k_wall_colour};
// A bar across the view 5 m from the eye and 10 cm thick, over the water and nearer than it is
// where the ray below leaves it: the ray passes behind it about 18 m out.
constexpr Upright k_bar{5.0f, -30.0f, 30.0f, -0.15f, -0.05f, k_bar_colour};

bool march(const Picture& picture, f32 x, f32 away, u32 steps, f32 thickness, DepthMarchHit& hit) {
  const auto depth_at = [&](u32 px, u32 py) { return picture.at(px, py); };
  return depth_march(picture.view, Vec3{x, k_water_y, -away}, mirrored(x, k_water_y, away),
                     k_reach, steps, thickness, depth_at, hit);
}

}  // namespace

TEST_CASE("depth march: a wall across the water is met where the mirror shows it") {
  // From the water 10 m out the mirrored view climbs 2 in 10 and meets the wall 30 m on, 4 m over
  // the eye: 30.594 m along the ray, and on the picture (1 - 0.1 / tan 30 deg) of the half height
  // down, row 148.8.
  const Picture picture = draw_picture({k_wall}, k_water_y, 0.0f);
  DepthMarchHit hit;
  REQUIRE(march(picture, 0.0f, 10.0f, k_steps, k_thickness, hit));
  CHECK(picture.colour_at(hit.x, hit.y) == k_wall_colour);
  CHECK(std::fabs(static_cast<f32>(hit.y) + 0.5f - 148.82f) <= 1.5f);
  // Never nearer than the wall, and past it by no more than one pixel's walk.
  const f32 along = std::sqrt(104.0f) / 10.0f;  // ray metres a metre of view depth
  CHECK(hit.t >= 30.0f * along - 0.01f);
  CHECK(hit.t <= (30.0f + hit.walk_m) * along + 0.01f);
  CHECK(hit.belief > 0.999f);
  // The steps move where it looks, not what it finds.
  for (const u32 steps : {8u, 16u, 64u, 255u}) {
    CAPTURE(steps);
    DepthMarchHit other;
    REQUIRE(march(picture, 0.0f, 10.0f, steps, k_thickness, other));
    CHECK(picture.colour_at(other.x, other.y) == k_wall_colour);
    CHECK(std::abs(static_cast<i32>(other.y) - static_cast<i32>(hit.y)) <= 1);
  }
}

TEST_CASE("depth march: nothing is met over open water or off the wall's top or with no steps") {
  DepthMarchHit hit;
  const Picture open = draw_picture({}, k_water_y, 0.0f);
  for (f32 away = 4.0f; away < 400.0f; away *= 1.3f) {
    CAPTURE(away);
    CHECK(!march(open, 0.0f, away, k_steps, k_thickness, hit));
    CHECK(hit.belief == 0.0f);
  }
  // From 4 m out the ray is 16 m over the eye at the wall, 6 m over its top: the sky.
  const Picture picture = draw_picture({k_wall}, k_water_y, 0.0f);
  CHECK(!march(picture, 0.0f, 4.0f, k_steps, k_thickness, hit));
  CHECK(!march(picture, 0.0f, 10.0f, 0u, k_thickness, hit));
}

TEST_CASE("depth march: a thing the ray passes behind is not reflected and what is past it is") {
  const Picture clear = draw_picture({k_wall}, k_water_y, 0.0f);
  const Picture barred = draw_picture({k_wall, k_bar}, k_water_y, 0.0f);
  const Picture bar_alone = draw_picture({k_bar}, k_water_y, 0.0f);
  DepthMarchHit wall, hit;
  REQUIRE(march(clear, 0.0f, 10.0f, k_steps, k_thickness, wall));
  // The bar is on the path: rows 183 to 189 of it, and the path's steps are under four rows.
  REQUIRE(barred.colour_at(320, 186) == k_bar_colour);
  REQUIRE(march(barred, 0.0f, 10.0f, k_steps, k_thickness, hit));
  CHECK(barred.colour_at(hit.x, hit.y) == k_wall_colour);
  CHECK(hit.x == wall.x);
  CHECK(hit.y == wall.y);
  CHECK(hit.t == wall.t);
  CHECK(!march(bar_alone, 0.0f, 10.0f, k_steps, k_thickness, hit));
  // It is the thickness that refuses it: taken to be 20 m deep, the bar is what the ray meets,
  // which is the wrong picture the default keeps out.
  REQUIRE(march(barred, 0.0f, 10.0f, k_steps, 20.0f, hit));
  CHECK(barred.colour_at(hit.x, hit.y) == k_bar_colour);
}

TEST_CASE("depth march: the level water is never met by a ray that leaves it") {
  // A wave tilts the mirrored view, down to a hundredth of its climb and up to three times it, and
  // the surface in the depth stays level: over open water and any tilt nothing is met. A ray that
  // climbs less than its pixel can show has no answer rather than the water's own.
  for (const f32 down : {0.0f, 0.15f, 0.4f}) {
    const Picture open = draw_picture({}, k_water_y, down);
    const auto depth_at = [&](u32 px, u32 py) { return open.at(px, py); };
    for (f32 away = 5.0f; away < 300.0f; away *= 1.21f) {
      for (const f32 lift : {0.01f, 0.1f, 0.3f, 0.6f, 1.0f, 1.7f, 3.0f}) {
        for (const f32 aside : {-0.2f, 0.0f, 0.13f}) {
          CAPTURE(down);
          CAPTURE(away);
          CAPTURE(lift);
          CAPTURE(aside);
          Vec3 ray = mirrored(0.0f, k_water_y, away);
          ray = normalize(Vec3{aside, ray.y * lift, ray.z});
          DepthMarchHit hit;
          CHECK(!depth_march(open.view, Vec3{0.0f, k_water_y, -away}, ray, k_reach, 255u,
                             k_thickness, depth_at, hit));
        }
      }
    }
  }
}

TEST_CASE("depth march: the ray stood wherever it answers") {
  // Made-up frames of uprights at any depth and any size, and rays from all over the water: an
  // answer's pixel is where the ray projects at the answer's distance, and the surface there is in
  // front of the ray by less than what the march says it believes over.
  // The engine's own bits and not a standard distribution, whose draws each library chooses: the
  // same frames on every toolchain, but for the last bit of their logarithms.
  std::mt19937 random(462);
  const auto uniform = [&](f32 lo, f32 hi) {
    return lo + (hi - lo) * (static_cast<f32>(random() >> 8u) / 16777216.0f);
  };
  u32 met = 0;
  for (u32 frame = 0; frame < 24; ++frame) {
    CAPTURE(frame);
    std::vector<Upright> things;
    for (u32 i = 0; i < 12; ++i) {
      Upright thing;
      thing.far_m = std::exp(uniform(std::log(3.0f), std::log(300.0f)));
      thing.x0 = uniform(-0.8f, 0.6f) * thing.far_m;
      thing.x1 = thing.x0 + uniform(0.01f, 0.4f) * thing.far_m;
      thing.y0 = uniform(0.0f, 1.0f) < 0.5f ? k_water_y : uniform(k_water_y, 4.0f);
      thing.y1 = thing.y0 + uniform(0.01f, 0.3f) * thing.far_m;
      thing.colour = 10u + i;
      things.push_back(thing);
    }
    const f32 down = uniform(0.0f, 0.4f);
    const Picture picture = draw_picture(things, k_water_y, down);
    for (u32 ray = 0; ray < 64; ++ray) {
      const f32 away = uniform(5.0f, 60.0f);
      const f32 x = uniform(-0.3f, 0.3f) * away;
      DepthMarchHit hit;
      if (!march(picture, x, away, k_steps, k_thickness, hit)) continue;
      ++met;
      CHECK(hit.belief > 0.0f);
      CHECK(hit.belief <= 1.0f);
      CHECK(picture.colour_at(hit.x, hit.y) >= 10u);  // neither the sky nor the water itself
      const Vec3 at = Vec3{x, k_water_y, -away} + mirrored(x, k_water_y, away) * hit.t;
      const Vec4 clip = picture.view.view_proj * Vec4{at.x, at.y, at.z, 1.0f};
      const f32 px = (1.0f + clip.x / clip.w) * 0.5f * static_cast<f32>(k_picture_width);
      const f32 py = (1.0f - clip.y / clip.w) * 0.5f * static_cast<f32>(k_picture_height);
      CHECK(std::fabs(px - (static_cast<f32>(hit.x) + 0.5f)) <= 0.6f);
      CHECK(std::fabs(py - (static_cast<f32>(hit.y) + 0.5f)) <= 0.6f);
      const f32 surface = k_near_m / picture.at(hit.x, hit.y);
      CHECK(clip.w - surface > -0.01f * clip.w);
      CHECK(clip.w - surface < hit.reach_m + 0.01f * clip.w);
    }
  }
  MESSAGE("made-up frames: " << met << " of 1536 rays met something");
  CHECK(met > 100u);  // or the case held nothing
}

TEST_CASE("depth march: the answer runs out before the picture does") {
  // The view tilted down 0.3 in 1, its top edge at a slope of 0.236. A wall 40 m out and 40 m high,
  // and water nearer and nearer: the mirror's hit climbs to the top edge and past it. The belief
  // goes to nothing with it, by no step a tenth of the whole.
  const Upright high{40.0f, -60.0f, 60.0f, -2.0f, 40.0f, k_wall_colour};
  const Picture picture = draw_picture({high}, k_water_y, 0.3f);
  f32 previous = 0.0f;
  f32 worst = 0.0f;
  u32 answers = 0, misses = 0;
  for (u32 i = 0; i <= 320; ++i) {
    const f32 away = 4.0f + 0.025f * static_cast<f32>(i);
    DepthMarchHit hit;
    const f32 belief = march(picture, 0.0f, away, k_steps, k_thickness, hit) ? hit.belief : 0.0f;
    (belief > 0.0f ? answers : misses) += 1u;
    worst = std::max(worst, std::fabs(belief - previous));
    previous = belief;
  }
  MESSAGE("the border: " << answers << " answers, " << misses << " misses, the largest step "
                         << worst);
  CHECK(misses > 40u);
  CHECK(answers > 150u);
  // Whole in the middle, but for the wall's own change of view depth over half a row, 2 cm of the
  // 1.4 m the belief falls over.
  CHECK(previous > 0.97f);
  CHECK(worst < 0.1f);
  CHECK(depth_march_border_belief(320, 180, 640, 360) == 1.0f);
  CHECK(depth_march_border_belief(0, 180, 640, 360) < 0.01f);
  CHECK(depth_march_border_belief(639, 180, 640, 360) < 0.01f);
  CHECK(depth_march_border_belief(320, 0, 640, 360) < 0.02f);
  CHECK(depth_march_border_belief(320, 359, 640, 360) < 0.02f);
}

TEST_CASE("depth march: a surface is shown from the side the picture holds") {
  const Vec3 ray = mirrored(0.0f, k_water_y, 10.0f);
  const Vec3 wall{0.0f, 0.0f, 1.0f};
  CHECK(depth_march_facing(wall, ray, 1.0f, 0.1f) == 1.0f);
  // The ray comes at it from behind: what it would show is the back.
  CHECK(depth_march_facing(Vec3{0.0f, 0.0f, -1.0f}, ray, 1.0f, 0.1f) == 0.0f);
  // The water's own level surface, which every reflected ray leaves.
  CHECK(depth_march_facing(Vec3{0.0f, 1.0f, 0.0f}, ray, 1.0f, 0.1f) == 0.0f);
  // Turning from the ray it goes to nothing in no step, and never back up.
  f32 previous = 1.0f;
  for (u32 i = 0; i <= 200; ++i) {
    const f32 turn = 1.8f * static_cast<f32>(i) / 200.0f;
    const Vec3 normal = Vec3{std::sin(turn), 0.0f, std::cos(turn)};
    const f32 belief = depth_march_facing(normal, ray, 0.2f, 0.1f);
    CHECK(belief <= previous + 1e-6f);
    CHECK(previous - belief < 0.03f);
    previous = belief;
  }
  CHECK(previous == 0.0f);
}

TEST_CASE("depth march: the constant's word holds the steps and the thickness and 0 is off") {
  CHECK(pack_water_march(0u, 0.1f) == 0u);
  CHECK(pack_water_march(0u, 100.0f) == 0u);
  CHECK(pack_water_march(32u, 0.0f) == 32u);
  CHECK(pack_water_march(32u, 0.1f) == (32u | (10u << 8u)));
  CHECK(pack_water_march(255u, 100.0f) == (255u | (10000u << 8u)));
  CHECK(pack_water_march(300u, 0.1f) == (255u | (10u << 8u)));
  CHECK(pack_water_march(1u, 1.0e9f) == (1u | (65535u << 8u)));
  CHECK(pack_water_march(1u, -1.0f) == 1u);
}
