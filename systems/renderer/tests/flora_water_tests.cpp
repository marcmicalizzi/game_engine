// Plants under water move with it (roadmap W182; flora.md, "Motion under water";
// docs/experiments/plants-under-water.md). The CPU half of the flora stage with a part in water:
// the water's load read from its dynamic pressure, the wet share of a part's length, the stream's
// lean downstream, the waves' to-and-fro held to their excursion, the near-bed orbit of linear wave
// theory held at the breaking height, the drawn train read where a tree stands, the angle going as
// the flow across a part, the mesh frame the host's answer is put in, the poser holding each tree
// to its own answer, and no water at all posing today's bytes.
#include "flora_grove.h"

#include <domain/geometry/cluster_file.h>
#include <domain/gfx/flora_motion.h>
#include <domain/gfx/water_swash.h>
#include <systems/renderer/flora_motion.h>
#include <systems/renderer/flora_poser.h>
#include <systems/renderer/flora_water.h>

#include <doctest/doctest.h>

#include <cmath>
#include <cstring>
#include <span>

using namespace engine;
using namespace engine::renderer;

namespace {

using geometry::ClusterFileMotionPart;

ClusterFileMotionPart make_part(Vec3 pivot, Vec3 direction, f32 length, u32 parent) {
  ClusterFileMotionPart p;
  p.pivot = pivot;
  p.direction = normalize(direction);
  p.length = length;
  p.parent = parent;
  return p;
}

// A 10 m trunk, a stem from its foot standing 1 m into a stream, a limb high in the crown, and a
// curtain hanging 4 m from 4 m up, half of it under a 2 m surface.
Vector<ClusterFileMotionPart> bank_parts() {
  Vector<ClusterFileMotionPart> parts;
  parts.push_back(make_part(Vec3{}, Vec3{0.0f, 1.0f, 0.0f}, 10.0f, geometry::k_motion_no_parent));
  parts.push_back(make_part(Vec3{0.0f, 0.2f, 0.0f}, Vec3{0.3f, 1.0f, 0.0f}, 1.0f, 0));
  parts.push_back(make_part(Vec3{0.0f, 7.0f, 0.0f}, Vec3{0.2f, 1.0f, 0.4f}, 3.0f, 0));
  parts.push_back(make_part(Vec3{1.0f, 4.0f, 0.0f}, Vec3{0.0f, -1.0f, 0.0f}, 4.0f, 0));
  return parts;
}

FloraMesh mesh_of(const Vector<ClusterFileMotionPart>& parts) {
  FloraMesh mesh;
  REQUIRE(flora_mesh(std::span<const ClusterFileMotionPart>(parts.data(), parts.size()), {},
                     "willow", mesh));
  return mesh;
}

void pose(const FloraMesh& mesh, const FloraWind& wind, f64 t, const FloraWaterAt* water,
          Vector<gfx::FloraPartPose>& out) {
  Vector<FloraPartState> state(mesh.part_count(), FloraPartState{});
  flora_part_poses(mesh, wind, t, 11u, FloraPush{}, 1,
                   std::span<FloraPartState>(state.data(), state.size()),
                   std::span<gfx::FloraPartPose>(out.data(), out.size()), water);
}

// Still water 2 m deep over the instance's origin, upright and unscaled.
FloraWaterAt stream(Vec3 current) {
  FloraWaterAt w;
  w.wet = true;
  w.level = 2.0f;
  w.current = current;
  return w;
}

}  // namespace

TEST_CASE("flora water: no water, dry water and water below every part pose the wind's bytes") {
  const Vector<ClusterFileMotionPart> parts = bank_parts();
  const FloraMesh mesh = mesh_of(parts);
  const FloraWind wind{Vec3{1.0f, 0.0f, 0.0f}, 1.3f};
  FloraWaterAt dry = stream(Vec3{0.0f, 0.0f, 0.8f});
  dry.wet = false;
  FloraWaterAt low = stream(Vec3{0.0f, 0.0f, 0.8f});
  low.level = -0.5f;  // the trunk's foot is the lowest point of every part
  for (u32 k = 0; k < 120; ++k) {
    const f64 t = 0.37 * static_cast<f64>(k);
    Vector<gfx::FloraPartPose> none(mesh.part_count(), gfx::FloraPartPose{});
    Vector<gfx::FloraPartPose> a(mesh.part_count(), gfx::FloraPartPose{});
    Vector<gfx::FloraPartPose> b(mesh.part_count(), gfx::FloraPartPose{});
    pose(mesh, wind, t, nullptr, none);
    pose(mesh, wind, t, &dry, a);
    pose(mesh, wind, t, &low, b);
    const usize bytes = sizeof(gfx::FloraPartPose) * mesh.part_count();
    const bool dry_same = std::memcmp(none.data(), a.data(), bytes) == 0;
    const bool low_same = std::memcmp(none.data(), b.data(), bytes) == 0;
    CHECK(dry_same);
    CHECK(low_same);
  }
}

TEST_CASE("flora water: the water's strength is its dynamic pressure over a mean day's wind") {
  // An upright part in a current along +x: 0.1732 m/s of water is a mean day's wind (load 1), so
  // it leans by its compliance; 0.5 m/s is the species' law past it; the padding's load holds it.
  const Vec3 up{0.0f, 1.0f, 0.0f};
  const f32 c = 0.1f;
  const FloraWaterAt mean = stream(Vec3{k_flora_water_ref_m_s, 0.0f, 0.0f});
  const Vec3 turn = flora_water_turn(mean, up, 1.0f, c, 1.1f, k_flora_max_wind, 3.0e38f, 0.0);
  CHECK(length(turn) == doctest::Approx(c).epsilon(1.0e-5));
  CHECK(turn.z < 0.0f);  // about -z: the top goes to +x, downstream
  const FloraWaterAt gale = stream(Vec3{0.5f, 0.0f, 0.0f});
  const f64 law = std::pow(0.5 / static_cast<f64>(k_flora_water_ref_m_s), 1.1);
  const Vec3 fast = flora_water_turn(gale, up, 1.0f, c, 1.1f, k_flora_max_wind, 3.0e38f, 0.0);
  CHECK(static_cast<f64>(length(fast)) == doctest::Approx(0.1 * law).epsilon(1.0e-4));
  const Vec3 held = flora_water_turn(gale, up, 1.0f, c, 1.1f, k_flora_max_wind, 2.0f, 0.0);
  CHECK(length(held) == doctest::Approx(c * 2.0f).epsilon(1.0e-5));
}

TEST_CASE("flora water: a part's wet share is the moment of its stretch under the surface") {
  FloraWaterAt w = stream(Vec3{});
  const Vec3 up{0.0f, 1.0f, 0.0f};
  const Vec3 down{0.0f, -1.0f, 0.0f};
  w.level = 1.0f;
  CHECK(flora_wet_share(w, Vec3{}, up, 4.0f) == doctest::Approx(0.0625f));  // a quarter, squared
  w.level = 2.0f;
  CHECK(flora_wet_share(w, Vec3{}, up, 4.0f) == doctest::Approx(0.25f));
  CHECK(flora_wet_share(w, Vec3{0.0f, 4.0f, 0.0f}, down, 4.0f) == doctest::Approx(0.75f));
  w.level = 5.0f;
  CHECK(flora_wet_share(w, Vec3{}, up, 4.0f) == doctest::Approx(1.0f));
  CHECK(flora_wet_share(w, Vec3{0.0f, 4.0f, 0.0f}, down, 4.0f) == doctest::Approx(1.0f));
  w.level = -1.0f;
  CHECK(flora_wet_share(w, Vec3{}, up, 4.0f) == 0.0f);
  w.level = 0.5f;  // a part lying level under the surface is wet whole, over it dry
  CHECK(flora_wet_share(w, Vec3{}, Vec3{1.0f, 0.0f, 0.0f}, 2.0f) == 1.0f);
  CHECK(flora_wet_share(w, Vec3{0.0f, 1.0f, 0.0f}, Vec3{1.0f, 0.0f, 0.0f}, 2.0f) == 0.0f);
  // A tilted instance: its up row carries the world's height of a mesh point.
  w.level = 1.0f;
  w.up_row = Vec3{0.0f, 2.0f, 0.0f};  // scaled by 2: the axis meets the surface half as far up
  CHECK(flora_wet_share(w, Vec3{}, up, 2.0f) == doctest::Approx(0.0625f));
}

TEST_CASE("flora water: a stem in a stream leans downstream and the dry crown keeps the wind") {
  const Vector<ClusterFileMotionPart> parts = bank_parts();
  const FloraMesh mesh = mesh_of(parts);
  const FloraWind wind{Vec3{1.0f, 0.0f, 0.0f}, 1.0f};
  const FloraWaterAt water = stream(Vec3{0.0f, 0.0f, 0.6f});  // the current runs to +z
  Vector<gfx::FloraPartPose> dry(mesh.part_count(), gfx::FloraPartPose{});
  Vector<gfx::FloraPartPose> wet(mesh.part_count(), gfx::FloraPartPose{});
  pose(mesh, wind, 3.0, nullptr, dry);
  pose(mesh, wind, 3.0, &water, wet);
  // The crown's limb (from 7 m) is dry: its own turn is the wind's, to the bit.
  const bool limb_angle = wet[2].pivot_angle.w == dry[2].pivot_angle.w;
  const bool limb_axis = std::memcmp(&wet[2].axis, &dry[2].axis, sizeof(Vec4)) == 0;
  CHECK(limb_angle);
  CHECK(limb_axis);
  // The stem (wholly under the 2 m surface) turns its tip downstream, +z, and not downwind, +x.
  const Vec3 d = parts[1].direction;
  const Vec3 tip_way = cross(wet[1].axis.xyz(), d);
  CHECK(tip_way.z > 0.9f * length(tip_way));
  // 0.6 m/s is a strength of 3.46, a load of 3.92 by the broadleaf law: 0.118 rad at the willow's
  // limb compliance of 0.03, where a mean day's wind turns it at most 0.03 x 2.0 = 0.06 (the gust
  // and the flutter at their peaks), so 1.4 times the wind's is under the water's whatever t is.
  CHECK(wet[1].pivot_angle.w > 1.4f * dry[1].pivot_angle.w);
}

TEST_CASE("flora water: the waves swing a submerged part to and fro, no farther than they go") {
  const Vector<ClusterFileMotionPart> parts = bank_parts();
  const FloraMesh mesh = mesh_of(parts);
  FloraWaterAt water = stream(Vec3{});
  water.wave_to = Vec3{1.0f, 0.0f, 0.0f};
  water.wave_omega = 6.283185307179586 / 4.0;  // a 4 s wave
  water.wave_velocity = 0.3f;
  water.wave_excursion = static_cast<f32>(0.3 / water.wave_omega);  // 0.19 m
  const FloraWind calm{Vec3{1.0f, 0.0f, 0.0f}, 0.0f};
  f64 sum = 0.0;
  f32 most = 0.0f;
  f32 lo = 0.0f;
  f32 hi = 0.0f;
  constexpr u32 k_samples = 240;  // one period at 60 Hz
  for (u32 k = 0; k < k_samples; ++k) {
    Vector<gfx::FloraPartPose> out(mesh.part_count(), gfx::FloraPartPose{});
    pose(mesh, calm, static_cast<f64>(k) / 60.0, &water, out);
    // The stem's swing along +x: its turn about -z, signed.
    const f32 swing = -out[1].axis.z * out[1].pivot_angle.w;
    sum += static_cast<f64>(swing);
    most = std::fmax(most, out[1].pivot_angle.w);
    lo = std::fmin(lo, swing);
    hi = std::fmax(hi, swing);
  }
  CHECK(hi > 0.0f);
  CHECK(lo < 0.0f);
  // No current: the swing about rest averages out over a period (to a tenth of its reach).
  CHECK(std::fabs(sum / k_samples) < 0.1 * static_cast<f64>(hi));
  // The 1 m stem is long against the 0.19 m excursion: it goes no farther than the water does.
  CHECK(most <= std::atan(water.wave_excursion / 1.0f) * (1.0f + 1.0e-5f));
  // A part compliant enough that the drag alone would take it past the excursion (compliance 1:
  // 1.83 rad at the wave's peak) is held to it, atan(0.19 / 1) = 0.188 rad at the peak. Without
  // the hold the peak is the bend cap's at a quarter turn, 1.45 rad: nearly eight times the bound.
  f32 peak = 0.0f;
  for (u32 k = 0; k < k_samples; ++k) {
    const Vec3 turn = flora_water_turn(water, Vec3{0.0f, 1.0f, 0.0f}, 1.0f, 1.0f, 1.1f,
                                       k_flora_max_wind, 3.0e38f, static_cast<f64>(k) / 60.0);
    peak = std::fmax(peak, length(turn));
  }
  const f32 reach = std::atan(water.wave_excursion);
  CHECK(peak <= reach * (1.0f + 1.0e-5f));
  CHECK(peak >= 0.95f * reach);
}

TEST_CASE("flora water: the near-bed orbit is linear wave theory's") {
  constexpr f64 g = k_flora_gravity_m_s2;
  // Deep water: k is omega^2 / g, and the bed barely moves.
  const FloraWaveOrbit deep = flora_wave_orbit(1.0f, 4.0f, 100.0f);
  CHECK(deep.k == doctest::Approx(deep.omega * deep.omega / g).epsilon(1.0e-9));
  CHECK(deep.velocity < 1.0e-6f);
  // Shallow water (k h = 0.07): k is omega / sqrt(g h) to (k h)^2 / 6, and the bed's velocity
  // (H / 2) sqrt(g / h) to about 2 (k h)^2 / 6, 1.7 thousandths.
  const FloraWaveOrbit shallow = flora_wave_orbit(0.2f, 20.0f, 0.5f);
  CHECK(shallow.k == doctest::Approx(shallow.omega / std::sqrt(g * 0.5)).epsilon(1.0e-3));
  CHECK(static_cast<f64>(shallow.velocity) ==
        doctest::Approx(0.1 * std::sqrt(g / 0.5)).epsilon(2.5e-3).scale(0.0));
  // A wave higher than 0.78 of the depth has broken: a 0.9 m, 10 s swell over 0.3 m moves the
  // bed as a 0.234 m one, (0.117) sqrt(g / 0.3) = 0.67 m/s, not 2.6.
  const FloraWaveOrbit broken = flora_wave_orbit(0.9f, 10.0f, 0.3f);
  CHECK(static_cast<f64>(broken.velocity) ==
        doctest::Approx(0.5 * gfx::k_water_breaking_gamma * 0.3 * std::sqrt(g / 0.3))
            .epsilon(5.0e-3)
            .scale(0.0));
  CHECK(broken.velocity < 0.7f);
  CHECK(static_cast<f64>(shallow.excursion) ==
        doctest::Approx(static_cast<f64>(shallow.velocity) / shallow.omega).epsilon(1.0e-6));
  // Between: the dispersion relation itself holds.
  const FloraWaveOrbit mid = flora_wave_orbit(0.8f, 6.0f, 3.0f);
  const f64 residual = mid.omega * mid.omega - g * mid.k * std::tanh(mid.k * 3.0);
  CHECK(std::fabs(residual) < 1.0e-9 * mid.omega * mid.omega);
  const FloraWaveOrbit none = flora_wave_orbit(0.0f, 6.0f, 3.0f);
  CHECK(none.velocity == 0.0f);
  CHECK(flora_wave_orbit(0.8f, 6.0f, 0.0f).velocity == 0.0f);
}

TEST_CASE("flora water: a wet part never turns past the load its padding holds") {
  const Vec3 d = normalize(Vec3{0.3f, 1.0f, 0.1f});
  const f32 c = 0.16f;
  for (u32 k = 0; k <= 60; ++k) {
    const f32 speed = 0.05f * static_cast<f32>(k);  // to 3 m/s, a strength of 17
    FloraWaterAt w = stream(Vec3{speed, 0.0f, 0.0f});
    w.wave_to = Vec3{0.0f, 0.0f, 1.0f};
    w.wave_omega = 1.0;
    w.wave_velocity = speed;
    w.wave_excursion = speed;
    for (u32 j = 0; j < 8; ++j) {
      const Vec3 turn =
          flora_water_turn(w, d, 2.0f, c, 1.1f, k_flora_max_wind, 2.0f, 0.7 * static_cast<f64>(j));
      CHECK(length(turn) <= c * 2.0f * (1.0f + 1.0e-6f));
    }
  }
}

TEST_CASE("flora water: the host's answer is put in the instance's mesh frame") {
  // An instance scaled by 2, its foot 1 m up at x = 10: the surface 5 m up, a current of 0.5 m/s.
  const Vec4 rows[3] = {Vec4{2.0f, 0.0f, 0.0f, 10.0f}, Vec4{0.0f, 2.0f, 0.0f, 1.0f},
                        Vec4{0.0f, 0.0f, 2.0f, 0.0f}};
  const Vec3 inverse[3] = {Vec3{0.5f, 0.0f, 0.0f}, Vec3{0.0f, 0.5f, 0.0f},
                           Vec3{0.0f, 0.0f, 0.5f}};
  FloraWaterPoint point;
  point.wet = true;
  point.level = 5.0;
  point.depth = 4.0f;
  point.current = Vec2{0.3f, 0.4f};
  point.wave_height_m = 0.5f;
  point.wave_period_s = 5.0f;
  FloraWaterAt out;
  // A wave that names no way is none: nothing stands in for its direction.
  flora_water_at(point, rows, inverse, WorldPos{10.0, 1.0, 0.0}, out);
  CHECK(out.wet);
  CHECK(out.wave_velocity == 0.0f);
  point.wave_to = Vec2{1.0f, 0.0f};
  flora_water_at(point, rows, inverse, WorldPos{10.0, 1.0, 0.0}, out);
  CHECK(out.wet);
  CHECK(out.level == doctest::Approx(4.0f));
  CHECK(out.metres == doctest::Approx(2.0f));
  CHECK(length(out.current) == doctest::Approx(0.5f));
  CHECK(out.current.z == doctest::Approx(0.4f));
  CHECK(out.wave_to.x == doctest::Approx(1.0f));
  CHECK(out.wave_velocity > 0.0f);
  // Dry is an answer: nothing is wet.
  point.wet = false;
  flora_water_at(point, rows, inverse, WorldPos{10.0, 1.0, 0.0}, out);
  CHECK_FALSE(out.wet);
  CHECK(out.wave_velocity == 0.0f);
}

TEST_CASE("flora water: a tree feels the train as drawn where it stands, its way and its phase") {
  // A 4 x 4 grid of 1 m texels: the train arrives 2 s a metre along +x, so it travels to +x; the
  // depth grows along z from 0.5 m to 2 m; no flux shares (they read as 1).
  FloraDrawnTrain train;
  train.size = 4;
  train.texel_m = 1.0f;
  train.height_m = 0.5f;
  train.period_s = 8.0f;
  train.direction = Vec2{0.0f, 1.0f};  // the deep water's, which the arrival overrides here
  train.texels.resize(4 * 4 * 4, 0.0f);
  for (u32 j = 0; j < 4; ++j) {
    for (u32 i = 0; i < 4; ++i) {
      f32* t = train.texels.data() + (j * 4 + i) * 4;
      t[0] = 0.5f + 0.5f * static_cast<f32>(j);
      t[1] = 2.0f * static_cast<f32>(i);
    }
  }
  FloraWaterPoint here;
  REQUIRE(flora_drawn_wave(train, Vec2{1.5f, 0.5f}, here));
  CHECK(here.wave_drawn);
  CHECK(here.wave_to.x == doctest::Approx(1.0f));
  CHECK(here.wave_arrival_s == doctest::Approx(3.0f));
  CHECK(here.wave_period_s == 8.0f);
  const f64 k0 = std::pow(6.283185307179586 / 8.0, 2.0) / k_flora_gravity_m_s2;
  CHECK(static_cast<f64>(here.wave_height_m) ==
        doctest::Approx(gfx::water_wave_height(0.5, k0, 0.75)).epsilon(1.0e-5));
  CHECK(here.wave_height_m <= 0.78f * 0.75f + 1.0e-6f);  // broken at 0.78 of the depth
  FloraWaterPoint there;
  REQUIRE(flora_drawn_wave(train, Vec2{1.5f, 2.5f}, there));
  // Two trees the crest reaches together, at different depths, swing together: the phase is the
  // arrival's, not the place's times a wavenumber that differs with the depth.
  here.wet = there.wet = true;
  here.depth = 0.75f;
  there.depth = 1.75f;
  const Vec4 rows[3] = {Vec4{1.0f, 0.0f, 0.0f, 101.5f}, Vec4{0.0f, 1.0f, 0.0f, 0.0f},
                        Vec4{0.0f, 0.0f, 1.0f, 0.5f}};
  const Vec3 inverse[3] = {Vec3{1.0f, 0.0f, 0.0f}, Vec3{0.0f, 1.0f, 0.0f},
                           Vec3{0.0f, 0.0f, 1.0f}};
  FloraWaterAt a;
  FloraWaterAt b;
  flora_water_at(here, rows, inverse, WorldPos{101.5, 0.0, 0.5}, a);
  flora_water_at(there, rows, inverse, WorldPos{101.5, 0.0, 2.5}, b);
  CHECK(a.wave_phase == doctest::Approx(b.wave_phase));
  CHECK(a.wave_phase == doctest::Approx(-std::fmod(6.283185307179586 / 8.0 * 3.0,
                                                   6.283185307179586)));
  // Off the grid, and on the bank, there is no train.
  FloraWaterPoint none;
  CHECK_FALSE(flora_drawn_wave(train, Vec2{-0.5f, 1.0f}, none));
  train.texels[(1 * 4 + 1) * 4] = -0.2f;
  train.texels[(1 * 4 + 2) * 4] = -0.2f;
  train.texels[(2 * 4 + 1) * 4] = -0.2f;
  train.texels[(2 * 4 + 2) * 4] = -0.2f;
  CHECK_FALSE(flora_drawn_wave(train, Vec2{1.5f, 1.5f}, none));
  CHECK_FALSE(none.wave_drawn);
}

TEST_CASE("flora water: the angle goes as the flow across a part, with no step near its axis") {
  // A part lying along +z in a 0.5 m/s current turned from +z towards +x: nothing along the axis,
  // and the angle rises smoothly as the flow swings across it.
  const Vec3 d{0.0f, 0.0f, 1.0f};
  f32 last = 0.0f;
  f32 widest = 0.0f;
  for (u32 k = 0; k <= 180; ++k) {
    const f32 a = 0.5f * static_cast<f32>(k) * 0.017453292f;  // 0 to 90 degrees
    const FloraWaterAt w = stream(Vec3{0.5f * std::sin(a), 0.0f, 0.5f * std::cos(a)});
    const f32 angle = length(flora_water_turn(w, d, 1.0f, 0.1f, 1.1f, k_flora_max_wind, 3.0e38f,
                                              0.0));
    if (k == 0) CHECK(angle == 0.0f);
    widest = std::fmax(widest, std::fabs(angle - last));
    last = angle;
  }
  // 0.33 rad across 180 steps: no step past a hundredth of a radian.
  CHECK(widest < 0.01f);
  CHECK(last > 0.2f);
}

TEST_CASE("flora water: the poser holds each tree to its own answer") {
  // Two trees posed once with the same wind: the first's answer wet in a current, the second's
  // dry. The second's parts are the bytes no answer gives; the first's are not.
  test_grove::Grove plain;
  test_grove::Grove watered;
  REQUIRE(test_grove::make_grove(2, 4.0f, plain));
  REQUIRE(test_grove::make_grove(2, 4.0f, watered));
  FloraWaterAt answers[2];
  answers[0] = stream(Vec3{0.8f, 0.0f, 0.0f});
  answers[0].level = 20.0f;  // over every part
  answers[1] = answers[0];
  answers[1].wet = false;
  FloraPoseFrame frame;
  frame.wind_to = Vec2{0.0f, 1.0f};
  frame.wind_strength = 0.6f;
  frame.time_s = 2.0;
  frame.frame_index = 1;
  flora_pose_instances(plain.inputs(), frame, 0, 2);
  frame.water = answers;
  flora_pose_instances(watered.inputs(), frame, 0, 2);
  for (u32 i = 0; i < 2; ++i) {
    const FloraInstance& fi = plain.instances[i];
    const usize bytes = sizeof(gfx::FloraPartPose) * plain.meshes[fi.mesh].part_count();
    const bool same = std::memcmp(plain.poses.data() + fi.first_part,
                                  watered.poses.data() + fi.first_part, bytes) == 0;
    CHECK(same == (i == 1));
  }
}

TEST_CASE("flora water: a tree that leaves takes its answer with it, and the one moved keeps its") {
  // Three trees asked once, the third wet. The first one's tile leaves (the last tree takes its
  // place) and a new tile's tree lands in the same tick, before the next frame asks: each tree's
  // answer is checked by the tree (its instance), not by its index. Before the answers moved with
  // the trees, the wet tree read the first one's dry answer and the new tree the wet one's.
  Vector<FloraInstance> trees;
  for (u32 i = 0; i < 3; ++i) {
    FloraInstance fi;
    fi.instance = 10 + i;
    trees.push_back(fi);
  }
  Vector<FloraWaterAt> water;
  for (u32 i = 0; i < 3; ++i) {
    FloraWaterAt w = stream(Vec3{});
    w.wet = trees[i].instance == 12;
    water.push_back(w);
  }
  flora_remove_instance(trees, water, 0);
  FloraInstance landed;
  landed.instance = 13;
  trees.push_back(landed);
  // The next frame asks the trees past the answers kept, as the GPU scene does: the new one only.
  const u32 first = water.size();
  CHECK(first == 2);
  water.resize(trees.size());
  for (u32 i = first; i < trees.size(); ++i)
    water[i] = FloraWaterAt{};  // dry where it landed
  for (u32 i = 0; i < trees.size(); ++i) {
    CAPTURE(trees[i].instance);
    CHECK(water[i].wet == (trees[i].instance == 12));
  }
  // A moved tree that had not been asked yet: the answers stop at the hole, and it is asked.
  Vector<FloraWaterAt> part;
  part.push_back(stream(Vec3{}));  // only the first of the three was asked
  flora_remove_instance(trees, part, 0);  // the last (13, never asked here) moves to 0
  CHECK(part.size() == 0);
}
