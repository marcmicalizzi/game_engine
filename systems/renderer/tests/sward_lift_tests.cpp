// G301: a sward patch's base on ground steeper than its tilt cap
// (docs/experiments/sward-on-steep-slopes.md). The record is the cap's turn sheared vertically by
// the rest of the ground's gradient (`renderer::place_scene_instance`), so every root lies on the
// ground; where the pool poses a blade, it stands it back up whole on that root
// (`gfx::field_lift`, deform.slang's mirror). On the CPU, no device.
#include <domain/gfx/cluster_cull.h>
#include <domain/gfx/flora_motion.h>
#include <domain/scene_gen/seat.h>
#include <systems/renderer/flora_motion.h>
#include <systems/renderer/scene.h>
#if ENGINE_RENDERER_TESTS_FLORA
#include <core/schema/json_reflect.h>
#include <domain/flora/flora.h>
#include <domain/flora/sward.h>
#include <domain/scene_gen/scene_gen.h>
#endif

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <span>
#include <string>
#include <vector>

using namespace engine;
using namespace engine::renderer;

namespace {
constexpr f64 k_tan15 = 0.2679491924311227;
constexpr f64 k_tan35 = 0.7002075382097097;
constexpr f32 k_deg15 = 0.2617993877991494f;

// A patch on a 35 degree plane rising along +x, placed as the sward places it: turned 0.4 rad,
// tipped 15 degrees downhill (about +z, which leans up toward -x), and lifted by the rest.
SceneInstance steep_patch(f32 scale) {
  SceneInstance out{0, Transform3{}};
  const Quat yaw = quat_from_axis_angle(Vec3::unit_y(), 0.4f);
  out.transform.rotation = quat_from_axis_angle(Vec3{0.0f, 0.0f, 1.0f}, k_deg15) * yaw;
  out.transform.scale = Vec3{scale, scale, scale};
  out.lift = scene_gen::quantize_slope(k_tan35 - k_tan15, 0.0);
  return out;
}
Vec3 linear_of(const gfx::InstanceDesc& record, Vec3 v) {
  return {dot(record.rows[0].xyz(), v), dot(record.rows[1].xyz(), v),
          dot(record.rows[2].xyz(), v)};
}

// G307: a patch placed as `patch_rotation` places one (sward_placement.cpp): a yaw of `quarters`
// quarter-turns, tipped by the 15 degree cap about the contour axis (-gz, 0, gx) / |g|, and,
// past the cap, lifted by the rest of the gradient. The ground rises along `uphill_deg` from +x.
constexpr f64 k_rad = 0.017453292519943295;
Quat sward_yaw(u32 quarters) {
  return quat_from_axis_angle(Vec3::unit_y(), static_cast<f32>(quarters) * 1.5707963f);
}
SceneInstance sward_patch(f64 slope_deg, f64 uphill_deg, u32 quarters) {
  const f64 rise = std::tan(slope_deg * k_rad);
  const f64 ux = std::cos(uphill_deg * k_rad);
  const f64 uz = std::sin(uphill_deg * k_rad);
  SceneInstance out{0, Transform3{}};
  const f32 angle = slope_deg > 15.0 ? k_deg15 : static_cast<f32>(slope_deg * k_rad);
  const Vec3 axis{static_cast<f32>(-uz), 0.0f, static_cast<f32>(ux)};
  out.transform.rotation = quat_from_axis_angle(axis, angle) * sward_yaw(quarters);
  if (slope_deg > 15.0)
    out.lift = scene_gen::quantize_slope(ux * (rise - k_tan15), uz * (rise - k_tan15));
  return out;
}
// The ground's height over a plan point, the plane through the patch's centre.
f64 plane_height(f64 slope_deg, f64 uphill_deg, Vec3 at) {
  return std::tan(slope_deg * k_rad) * (std::cos(uphill_deg * k_rad) * static_cast<f64>(at.x) +
                                        std::sin(uphill_deg * k_rad) * static_cast<f64>(at.z));
}
// Root k of a 9 x 9 lattice over the patch's square, [-0.5, 0.5] a side: its edges are the cell's
// (a level patch's crowns are kept inside the cell, G257, so its roots reach its edges).
Vec3 lattice_root(u32 k) {
  return {static_cast<f32>(k % 9) * .125f - .5f, 0.0f, static_cast<f32>(k / 9) * .125f - .5f};
}
// Where the pool draws a root, mesh space to the patch's centre: the record's linear map of the
// root moved by the spread at a share of 1 (deform.slang's `field_lift_apply`; at the root the
// stand-up moves nothing).
Vec3 posed_root(const gfx::InstanceDesc& record, const gfx::FieldLift& lift, Vec3 root) {
  return linear_of(record, root + gfx::field_lift_spread(lift, root, 1.0f));
}
// The seam between patch A at the origin (no yaw) and its neighbour one cell along `step` (+x or
// +z) at `quarters_b` quarter-turns, both on one plane: each pair of facing roots at the same
// place along the shared edge, their distance at the ground as the record draws them (`bare`)
// and as the pool poses them (`posed`), the largest over the edge's nine pairs.
struct SeamGap {
  u32 pairs = 0;
  f64 bare = 0.0;
  f64 posed = 0.0;
};
SeamGap seam_gap(f64 slope_deg, f64 uphill_deg, Vec3 step, u32 quarters_b) {
  const SceneInstance a = sward_patch(slope_deg, uphill_deg, 0);
  const SceneInstance b = sward_patch(slope_deg, uphill_deg, quarters_b);
  gfx::InstanceDesc record_a{};
  gfx::InstanceDesc record_b{};
  place_scene_instance(record_a, a, Mat4::identity());
  place_scene_instance(record_b, b, Mat4::identity());
  const gfx::FieldLift lift_a = gfx::field_lift(record_a);
  const gfx::FieldLift lift_b = gfx::field_lift(record_b);
  const Vec3 b_at{step.x, static_cast<f32>(plane_height(slope_deg, uphill_deg, step)), step.z};
  SeamGap out;
  for (u32 i = 0; i < 81; ++i) {
    const Vec3 root_a = lattice_root(i);
    const Vec3 level_a = rotate(sward_yaw(0), root_a);
    if (std::fabs(dot(level_a, step) - .5f) > 1e-4f) continue;
    for (u32 j = 0; j < 81; ++j) {
      const Vec3 root_b = lattice_root(j);
      const Vec3 level_b = rotate(sward_yaw(quarters_b), root_b);
      const Vec3 along =
          (level_b - step * dot(level_b, step)) - (level_a - step * dot(level_a, step));
      if (std::fabs(dot(level_b, step) + .5f) > 1e-4f || length(along) > 1e-4f) continue;
      ++out.pairs;
      const Vec3 apart = b_at + linear_of(record_b, root_b) - linear_of(record_a, root_a);
      const Vec3 spread_apart =
          b_at + posed_root(record_b, lift_b, root_b) - posed_root(record_a, lift_a, root_a);
      out.bare = std::max(out.bare, static_cast<f64>(length(apart)));
      out.posed = std::max(out.posed, static_cast<f64>(length(spread_apart)));
    }
  }
  return out;
}
}  // namespace

TEST_CASE("renderer: a lifted placement is its turn sheared, and no lift is main's record") {
  const SceneInstance lifted = steep_patch(1.0f);
  REQUIRE(lifted.lift.gx > 0);
  SceneInstance flat = lifted;
  flat.lift = scene_gen::GroundSlope{};
  const Mat4 fit = Mat4::identity();

  // No lift: the bytes `set_instance_placement` wrote before G301, word for word.
  gfx::InstanceDesc expected{};
  gfx::set_instance_placement(expected, mat4_from_transform(flat.transform) * fit,
                              instance_translation(flat, fit));
  gfx::InstanceDesc placed{};
  place_scene_instance(placed, flat, fit);
  CHECK(std::memcmp(&placed, &expected, sizeof(placed)) == 0);

  gfx::InstanceDesc record{};
  place_scene_instance(record, lifted, fit);
  CHECK((record.flags & gfx::k_instance_uniform_scale) == 0u);
  // Every corner of the patch's square (its roots' extent) keeps its turned x and z and lands on
  // the 35 degree plane through the origin. Bound: the lift's word rounds by half of 1/8192 over a
  // corner's 0.71 m (4.3e-5 m), and float32 at a metre (1e-7). The turn alone leaves the corner
  // (tan 35 - tan 15) * 0.71 = 0.31 m off at most, so the bound fails by thousands with the shear
  // gone.
  for (const f32 cx : {-.5f, .5f})
    for (const f32 cz : {-.5f, .5f}) {
      const Vec3 turned = rotate(lifted.transform.rotation, Vec3{cx, 0.0f, cz});
      const Vec3 drawn = linear_of(record, Vec3{cx, 0.0f, cz});
      CHECK(drawn.x == doctest::Approx(turned.x).epsilon(1e-6));
      CHECK(drawn.z == doctest::Approx(turned.z).epsilon(1e-6));
      const f64 off = static_cast<f64>(drawn.y) - k_tan35 * static_cast<f64>(drawn.x);
      CHECK(std::fabs(off) < 1e-4);
    }
  // The scale bound holds the sheared form: no direction is stretched past `scale_max`. The
  // column-length rule `set_instance_placement` takes is not enough under a shear: its bound is the
  // longest column, 1.154 here (|W c|^2 = 1 + 2 c.y l c.x + (l c.x)^2 for the turned x column
  // (0.890, 0.238, -0.389)), where the shear's norm (l + sqrt(l^2 + 4)) / 2 is 1.239, so a sphere
  // sized by it would cut the patch's uphill edge. The sweep covers the sphere at a quarter
  // degree, which finds the widest stretch to 1e-5 of it.
  gfx::InstanceDesc by_columns{};
  Mat4 sheared = mat4_from_transform(lifted.transform);
  const f32 lx = static_cast<f32>(lifted.lift.x());
  for (u32 c = 0; c < 3; ++c) sheared.c[c].y += lx * sheared.c[c].x;
  gfx::set_instance_placement(by_columns, sheared, WorldPos{});
  f32 widest = 0.0f;
  for (u32 j = 0; j < 720; ++j) {
    const f32 theta = static_cast<f32>(j) * (3.14159265f / 720.0f);
    for (u32 i = 0; i < 1440; ++i) {
      const f32 phi = static_cast<f32>(i) * (6.28318531f / 1440.0f);
      const Vec3 d{std::sin(theta) * std::cos(phi), std::cos(theta),
                   std::sin(theta) * std::sin(phi)};
      widest = std::max(widest, length(linear_of(record, d)));
    }
  }
  MESSAGE("widest stretch ", widest, ", scale_max ", record.scale_max, ", by columns ",
          by_columns.scale_max);
  CHECK(widest <= record.scale_max * 1.00001f);
  CHECK(widest > by_columns.scale_max + 0.03f);
}

TEST_CASE("gfx: the pool stands a lifted blade back up whole on its root, and nothing else") {
  for (const f32 scale : {1.0f, 2.0f}) {
    CAPTURE(scale);
    const SceneInstance lifted = steep_patch(scale);
    gfx::InstanceDesc record{};
    place_scene_instance(record, lifted, Mat4::identity());
    const gfx::FieldLift lift = gfx::field_lift(record);
    REQUIRE(lift.on);
    // A leaf 0.36 m long leaning toward +x in the mesh, as tall as the tall sod's.
    const Vec3 root{.2f, 0.0f, -.1f};
    const Vec3 tip = root + Vec3{.2f, .3f, 0.0f};
    const Vec3 stood = gfx::field_lift_position(lift, tip, root, 1.0f);
    // Drawn through the record, the blade is the turn and the scale alone from its root: the
    // shear's stretch gone. Bound: float32 over a 0.72 m world leaf at scale 2 (1e-6) and the
    // rows' rounding through u and h (1e-6 each). Left sheared (a share of 0), its tip is
    // s (tan 35 - tan 15) times its turned x reach off: the yaw takes the 0.2 m to x 0.184, the tip
    // takes 0.3 sin 15 back, 0.100 m, so 0.043 m at scale 1, past the bound four hundred times.
    const Vec3 drawn = linear_of(record, stood) - linear_of(record, root);
    const Vec3 rigid = rotate(lifted.transform.rotation, tip - root) * scale;
    CHECK(length(drawn - rigid) < 1e-4f);
    const Vec3 sheared = linear_of(record, tip) - linear_of(record, root);
    CHECK(length(sheared - rigid) > 0.03f);
    // The root itself on the 35 degree plane: what the record already does.
    const Vec3 base = linear_of(record, root);
    CHECK(std::fabs(static_cast<f64>(base.y) - k_tan35 * static_cast<f64>(base.x)) < 1e-4);
    // A share of 0 is the record's vertex unchanged (the shader does not call it there at all).
    const Vec3 rest = gfx::field_lift_position(lift, tip, root, 0.0f);
    CHECK(std::memcmp(&rest, &tip, sizeof(tip)) == 0);
    // Normals: the stood-up normal through the record's cofactors is the turn of the rest normal.
    const Vec3 n = normalize(Vec3{.3f, .2f, .93f});
    const Vec3 lifted_n = gfx::field_lift_normal(lift, n, 1.0f);
    const Vec3 c0 = record.rows[0].xyz();
    const Vec3 c1 = record.rows[1].xyz();
    const Vec3 c2 = record.rows[2].xyz();
    // For a 3x3 of rows r0, r1, r2 the inverse's columns are r1 x r2, r2 x r0, r0 x r1 over the
    // determinant, so the inverse transpose takes n to their dot products with n (det > 0 here).
    const Vec3 world_n = normalize(Vec3{dot(cross(c1, c2), lifted_n), dot(cross(c2, c0), lifted_n),
                                        dot(cross(c0, c1), lifted_n)});
    const Vec3 rigid_n = rotate(lifted.transform.rotation, n);
    CHECK(length(world_n - rigid_n) < 1e-4f);
  }
  // Not lifted: a record that is not a sheared turn is left alone, by the rows' shape alone.
  SceneInstance flat = steep_patch(1.0f);
  flat.lift = scene_gen::GroundSlope{};
  gfx::InstanceDesc record{};
  place_scene_instance(record, flat, Mat4::identity());
  CHECK_FALSE(gfx::field_lift(record).on);  // the uniform-scale bit
  record.flags &= ~gfx::k_instance_uniform_scale;
  CHECK_FALSE(gfx::field_lift(record).on);  // a turn with the bit clear: no rise
  CHECK(gfx::field_lift_reach(record) == 0.0f);
  SceneInstance stretched = steep_patch(1.0f);
  stretched.transform.scale = Vec3{1.0f, 2.0f, 1.0f};
  place_scene_instance(record, stretched, Mat4::identity());
  CHECK_FALSE(gfx::field_lift(record).on);  // a non-uniform scale: rows 0 and 2 differ
  SceneInstance mirrored = steep_patch(1.0f);
  mirrored.transform.scale = Vec3{-1.0f, 1.0f, 1.0f};
  place_scene_instance(record, mirrored, Mat4::identity());
  CHECK_FALSE(gfx::field_lift(record).on);  // a mirror: the rise is not across up
  // A turn stretched along its up by 5e-4: its rise lies along u (h = 5e-4 u, past the least rise),
  // which a test of |h . u| against a fixed 1e-3 would take for a lift; the relative one refuses.
  SceneInstance tall{0, Transform3{}};
  tall.transform.scale = Vec3{1.0f, 1.0005f, 1.0f};
  place_scene_instance(record, tall, Mat4::identity());
  REQUIRE((record.flags & gfx::k_instance_uniform_scale) == 0u);
  CHECK_FALSE(gfx::field_lift(record).on);
  // And a lifted one pads by its rise, which is the lift's length at scale 1.
  place_scene_instance(record, steep_patch(1.0f), Mat4::identity());
  CHECK(gfx::field_lift_reach(record) ==
        doctest::Approx(k_tan35 - k_tan15).epsilon(1e-3));
}

TEST_CASE(
    "renderer: a lifted field slot pads by the sway plus the stand-up, and every record lifts") {
  // The padding a field slot's spheres take (gpu_scene.cpp's load and tail, scene_wind.cpp's
  // repad): the pool turns a vertex by the wind (the sway's bound) and then stands it up (the
  // rise times the blade), so the two add. On a 35 degree bank the rise is tan 35 - tan 15 =
  // 0.432; with a 0.36 m blade the stand-up reaches 0.156 m. With a sway bound of 0.30 m the slot
  // pads by 0.456 m; a max of the two (or of the sway and base + lift) gives 0.30, short by 0.156,
  // past the 1e-6 tolerance a hundred thousand times.
  FloraMesh grass;
  for (const f32 length_m : {.2f, .36f, .1f}) {
    geometry::ClusterFileMotionPart part{};
    part.length = length_m;
    grass.parts.push_back(part);
  }
  CHECK(flora_blade_max(grass) == .36f);
  const SceneInstance lifted = steep_patch(1.0f);
  gfx::InstanceDesc record{};
  place_scene_instance(record, lifted, Mat4::identity());
  const f32 lift = gfx::field_lift_reach(record) * flora_blade_max(grass);
  CHECK(lift == doctest::Approx(0.156).epsilon(0.01));
  CHECK(field_slot_padding(.30f, .05f, lift) == doctest::Approx(.30 + 0.156).epsilon(0.01));
  CHECK(field_slot_padding(.30f, .05f, lift) - .30f == doctest::Approx(lift).epsilon(1e-5));
  // No lift: the sway's max as `sway_padding_of` took it, to the bit.
  CHECK(field_slot_padding(.30f, .05f, 0.0f) == .30f);
  CHECK(field_slot_padding(.02f, .05f, 0.0f) == .05f);

  // `place_instance` (the GPU scene's record for a mesh that came after the load) carries the lift
  // too: its rows are `place_scene_instance`'s, and its uniform bit is clear.
  gfx::InstanceDesc placed{};
  place_instance(lifted, Mat4::identity(), 0, placed);
  CHECK(std::memcmp(placed.rows, record.rows, sizeof(record.rows)) == 0);
  CHECK(placed.scale_max == record.scale_max);
  CHECK((placed.flags & gfx::k_instance_uniform_scale) == 0u);
}
// G307 (docs/experiments/sward-on-steep-slopes.md, the plan covered): past the cap the tip draws
// a patch's roots at cos 15 of their plan place along the gradient, and neither the shear nor the
// stand-up moves a root, so a patch stops
// (1 - cos 15) / 2 = 17.0 mm short at each edge across the fall line. The pool's spread moves
// each blade whole along the base plane, so its root stands at the level patch's plan place.
// Bounds: the plan is the record's float32 rows and the spread's few products, each about 1e-7
// of a metre, so 1e-6 or so; 1e-4 holds a hundred times that, and the least shortfall the revert
// leaves over these slopes, directions and turns (17.0 mm, the fall line along an axis) is 170
// times it. The height: the lift's two words round by half of 1/8192 each, over a corner's 0.71 m
// that is 6.1e-5 m, and the tip's float angle 1e-8; under the 1e-4 the G301 case above holds.
TEST_CASE("renderer: a lifted patch's posed roots cover its plan cell, as on the level (G307)") {
  for (const f64 slope_deg : {27.6, 40.0, 50.0}) {
    for (const f64 uphill_deg : {0.0, 45.0, 81.0}) {
      for (const u32 quarters : {0u, 1u}) {
        CAPTURE(slope_deg);
        CAPTURE(uphill_deg);
        CAPTURE(quarters);
        const SceneInstance patch = sward_patch(slope_deg, uphill_deg, quarters);
        gfx::InstanceDesc record{};
        place_scene_instance(record, patch, Mat4::identity());
        const gfx::FieldLift lift = gfx::field_lift(record);
        REQUIRE(lift.on);
        f64 worst_plan = 0.0;
        f64 worst_height = 0.0;
        f64 worst_short = 0.0;  // the revert's: the edge roots' shortfall with no spread
        for (u32 k = 0; k < 81; ++k) {
          const Vec3 root = lattice_root(k);
          const Vec3 level = rotate(sward_yaw(quarters), root);  // the level patch's plan place
          const Vec3 drawn = posed_root(record, lift, root);
          worst_plan = std::max({worst_plan, std::fabs(static_cast<f64>(drawn.x - level.x)),
                                 std::fabs(static_cast<f64>(drawn.z - level.z))});
          worst_height = std::max(
              worst_height,
              std::fabs(static_cast<f64>(drawn.y) - plane_height(slope_deg, uphill_deg, drawn)));
          const Vec3 bare = linear_of(record, root);
          const f64 short_m =
              static_cast<f64>(length(Vec3{bare.x - level.x, 0.0f, bare.z - level.z}));
          worst_short = std::max(worst_short, short_m);
        }
        CHECK(worst_plan < 1e-4);    // without the spread: 17.0 to 24.1 mm at the edges
        CHECK(worst_height < 1e-4);  // still on the ground's plane
        CHECK(worst_short > 0.0165);  // the fixture has the strip to close: (1 - cos 15) / 2
        // The spread is a translation: a blade above its root is still `s R (v - root)` from
        // its moved root, and a share of 0 moves nothing (the record at the rest distance).
        const Vec3 root{.5f, 0.0f, .25f};
        const Vec3 tip = root + Vec3{.05f, .3f, 0.0f};
        const Vec3 move = gfx::field_lift_spread(lift, root, 1.0f);
        const Vec3 blade =
            linear_of(record, gfx::field_lift_position(lift, tip, root, 1.0f) + move) -
            linear_of(record, root + move);
        CHECK(length(blade - rotate(patch.transform.rotation, tip - root)) < 1e-4f);
        const Vec3 none = gfx::field_lift_spread(lift, root, 0.0f);
        CHECK(length(none) == 0.0f);
      }
    }
  }
}

// G307, the forest's view of 2026-12-18 (the owner's mark 4): a hillside of 27.6 degrees, by a
// plane fitted to the walk's positions, falling within about 9 degrees of the grid's z axis,
// shows a bare seam a few centimetres wide along the contour at every row of patches, about a
// metre apart. Read here as the gap at the ground between the facing roots of two neighbours on
// that plane (uphill 81 degrees from +x), at other quarter-turns as neighbours may be. With no
// spread the gap is the tip's plan shortfall along the gradient, `(1 - cos 15) |g . n|`, carried
// up the plane by 1 / cos 27.6: 37.98 mm between paired roots across the z edge (sin 81) and
// 6.01 mm across the x edge (cos 81). Those pairs slide along the fall line; measured straight
// across the seam the bare widths are 37.4 and 0.84 mm. Each bare distance is held to 0.3 mm of
// its arithmetic: a root's height is within 1e-4 m of the plane (the case above), so a pair's
// within 2e-4. The fixture's strip is what those two hold; the mend is what the two posed checks
// hold: with the spread each root is at its level place, two within 2e-4 m, under 5e-4, and with
// it reverted the posed distances are the bare ones, 76 and 12 times the bound.
TEST_CASE("renderer: on the forest's 27.6 degree bank neighbouring patches meet (G307)") {
  constexpr f64 k_slope = 27.6;
  constexpr f64 k_uphill = 81.0;
  const SeamGap up = seam_gap(k_slope, k_uphill, Vec3{0.0f, 0.0f, 1.0f}, 1);
  const SeamGap across = seam_gap(k_slope, k_uphill, Vec3{1.0f, 0.0f, 0.0f}, 3);
  MESSAGE("27.6 degree bank, uphill 81 degrees from x: across the z edge ", up.bare * 1000.0,
          " mm bare, ", up.posed * 1000.0, " mm posed; across the x edge ", across.bare * 1000.0,
          " mm bare, ", across.posed * 1000.0, " mm posed");
  CHECK(up.pairs == 9u);
  CHECK(across.pairs == 9u);
  CHECK(std::fabs(up.bare - 0.037976) < 3e-4);       // (1 - cos 15) sin 81 / cos 27.6
  CHECK(std::fabs(across.bare - 0.0060149) < 3e-4);  // (1 - cos 15) cos 81 / cos 27.6
  CHECK(up.posed < 5e-4);
  CHECK(across.posed < 5e-4);
}

// G307: a lifted field slot's spheres take the spread too. The pool moves a root by at most
// (1 / cos 15 - 1) times its plan distance from the centre, 0.0353 * 0.707 = 24.9 mm for a 1 m
// patch's corner at scale 1, a translation G301's stand-up reach (the rise times the longest
// blade) does not hold; `field_lift_padding` adds the two. With the spread's term gone the slot
// is short by those 24.9 mm: the bound on that term below is 1e-5 m (float32 over a 0.23 m sum,
// 1.5e-8, and the reach's word 6e-8 relative), 2,494 times under it.
TEST_CASE("renderer: a lifted field slot pads by the spread of its widest root (G307)") {
  FloraMesh grass;
  for (const Vec3 pivot : {Vec3{.5f, 0.0f, .5f}, Vec3{-.2f, 0.0f, .1f}, Vec3{}}) {
    geometry::ClusterFileMotionPart part{};
    part.pivot = pivot;
    part.length = .36f;
    grass.parts.push_back(part);
  }
  CHECK(flora_root_reach(grass) == doctest::Approx(0.70711).epsilon(1e-5));
  // Uphill along the diagonal, no turn: the corner (0.5, 0, 0.5) lies along the gradient, so the
  // spread moves it by the whole reach.
  const SceneInstance patch = sward_patch(40.0, 45.0, 0);
  gfx::InstanceDesc record{};
  place_scene_instance(record, patch, Mat4::identity());
  const gfx::FieldLift lift = gfx::field_lift(record);
  REQUIRE(lift.on);
  const f32 reach = gfx::field_lift_spread_reach(record);
  CHECK(std::fabs(static_cast<f64>(reach) - 0.0352762) < 1e-5);  // 1 / cos 15 - 1
  for (const geometry::ClusterFileMotionPart& part : grass.parts) {
    const f32 moved = length(gfx::field_lift_spread(lift, part.pivot, 1.0f));
    CHECK(moved <= reach * flora_root_reach(grass) * 1.0001f);
  }
  const f32 corner = length(gfx::field_lift_spread(lift, Vec3{.5f, 0.0f, .5f}, 1.0f));
  CHECK(std::fabs(corner - reach * flora_root_reach(grass)) < 1e-6f);  // arm A: 0, 0.0249 off
  const f32 stand_up = gfx::field_lift_reach(record) * flora_blade_max(grass);
  const f32 padding = field_lift_padding(record, grass);
  CHECK(std::fabs(static_cast<f64>(padding - stand_up) - 0.0249441) < 1e-5);  // arm C: 0
  // The lifted value is the two products' sum to the bit, as before the unlifted early return.
  CHECK(padding == stand_up + reach * flora_root_reach(grass));
  // At the cap a patch is not lifted: no spread, no padding, the record main always wrote.
  place_scene_instance(record, sward_patch(15.0, 0.0, 0), Mat4::identity());
  CHECK_FALSE(gfx::field_lift(record).on);
  CHECK(gfx::field_lift_spread_reach(record) == 0.0f);
  CHECK(field_lift_padding(record, grass) == 0.0f);
  // And an unlifted slot's padding does not read the mesh: a part no walk could survive (0 times
  // an infinite length or root is NaN) still pads by exactly +0, which only the return before the
  // walks gives. It holds that no product is taken; that the loop is skipped follows from the
  // code's shape and is not counted.
  FloraMesh unread = grass;
  unread.parts[0].length = std::numeric_limits<f32>::infinity();
  unread.parts[0].pivot.x = std::numeric_limits<f32>::infinity();
  const f32 unlifted = field_lift_padding(record, unread);
  CHECK(unlifted == 0.0f);
  CHECK_FALSE(std::signbit(unlifted));
}
#if ENGINE_RENDERER_TESTS_FLORA
// G307, the acceptance's case over the placement: the sward placed through the registry on a bank
// of 27.6 degrees at x = 0 (the forest's hillside of 2026-12-18) steepening by 0.01 a metre along
// x (about 49 degrees 64 m on), so every +x neighbour stands on a gradient of its own; each
// placement handed to the record as a host hands it (`place_scene_instance`) and each lattice root
// posed as the pool poses it (`posed_root`: the record's map and `gfx::field_lift_spread`). For
// every pair of settled, lifted +x neighbours, the plan strip between A's farthest +x root and B's
// farthest -x root, carried up the bank by the ground's own slope at each.
namespace {
f64 bank_g307(const void*, i64 x_mm, i64) noexcept {
  const f64 x = static_cast<f64>(x_mm) * .001;
  return 0.52279 * x + 0.005 * x * x;
}
f64 bank_g307_stretch(f64 x) {
  const f64 rise = 0.52279 + 0.01 * x;
  return std::sqrt(1.0 + rise * rise);
}
struct BankMasks {
  scene_gen::GroundMaskInfo info;
  std::vector<u32> words;
};
const scene_gen::GroundMaskOps k_bank_masks{
    .present = [](const void*, i32, i32) noexcept { return true; },
    .info =
        [](const void* state, scene_gen::GroundMaskInfo& out) noexcept {
          out = static_cast<const BankMasks*>(state)->info;
          return true;
        },
    .tile =
        [](const void* state, i32, i32, std::span<u32> out) noexcept {
          const auto& g = *static_cast<const BankMasks*>(state);
          for (usize i = 0; i < g.words.size(); ++i)
            out[i] = g.words[i];
          return true;
        }};
// A settled near form is turned by whole quarter turns: on this bank (fall line along x, tipped
// about z) its turned x axis then has no z, or all of it.
bool quarter_turned(const scene_gen::Placement& placed) {
  const f32 z = std::fabs(rotate(placed.rotation, Vec3::unit_x()).z);
  return z < 1e-4f || z > 1.0f - 1e-4f;
}
}  // namespace

TEST_CASE("renderer: the sward placed past its cap meets its neighbours as the pool poses it") {
  BankMasks masks;
  masks.info.cells = 64;
  masks.info.spacing_mm = 1000;
  masks.info.palette = 2;
  masks.info.tile_max_x = 0;
  masks.info.tile_max_z = 0;
  masks.words.assign(scene_gen::mask_tile_words(64), 0u);
  masks.words[0] = 0xffff0001u;
  for (u32 i = 0; i < scene_gen::mask_points(64); ++i)
    masks.words[i + 1] = 255;
  scene_gen::Context ctx;
  ctx.tile_size = 64;
  ctx.ring = scene_gen::k_no_ring;
  ctx.ground.context = &masks;
  ctx.ground.surface_fn = &bank_g307;
  ctx.ground.masks_fn = [](const void* s, scene_gen::GroundMasks& out, std::string*) {
    out = {&k_bank_masks, s};
    return true;
  };
  flora::SwardPlacements p;
  p.layer = 1;
  p.max_tilt_deg = 15.0f;
  flora::SwardFamily family;
  family.near.push_back("near.clusters");
  family.cards.push_back("cards.clusters");
  p.families.push_back(family);
  const scene_gen::PlacementGeneratorDesc* gen =
      scene_gen::GeneratorRegistry::global().find_placement("sward");
  REQUIRE(gen != nullptr);
  void* state = nullptr;
  std::string error;
  REQUIRE_MESSAGE(gen->open(schema::to_json(p), ctx, &state, &error), error);
  scene_gen::Placements out;
  const bool tiled = gen->tile(state, {0, 0}, ctx, out, &error);
  gen->close(state);
  REQUIRE_MESSAGE(tiled, error);
  REQUIRE(out.instances.size() == 64 * 64);

  // Each placement's plan reach along x, posed and as the record draws it, from its position.
  struct Reach {
    f64 posed_plus = -1.0, posed_minus = 1.0, bare_plus = -1.0, bare_minus = 1.0;
  };
  const auto reach_of = [](const scene_gen::Placement& placed) {
    SceneInstance instance{placed.mesh, Transform3{}};
    instance.transform.rotation = placed.rotation;
    instance.transform.scale = placed.scale;
    instance.lift = placed.lift;
    gfx::InstanceDesc record{};
    place_scene_instance(record, instance, Mat4::identity());
    const gfx::FieldLift lift = gfx::field_lift(record);
    Reach r;
    for (u32 k = 0; k < 81; ++k) {
      const Vec3 root = lattice_root(k);
      const f64 posed = static_cast<f64>(posed_root(record, lift, root).x);
      const f64 bare = static_cast<f64>(linear_of(record, root).x);
      r.posed_plus = std::max(r.posed_plus, posed);
      r.posed_minus = std::min(r.posed_minus, posed);
      r.bare_plus = std::max(r.bare_plus, bare);
      r.bare_minus = std::min(r.bare_minus, bare);
    }
    return r;
  };
  const scene_gen::Placement* at[64][64] = {};
  for (const scene_gen::Placement& placed : out.instances)
    at[(placed.id - 1) / 64][(placed.id - 1) % 64] = &placed;
  u32 pairs = 0;
  f64 worst_posed = 0.0;
  f64 least_bare = 1.0;
  for (u32 z = 0; z < 64; ++z)
    for (u32 x = 0; x + 1 < 64; ++x) {
      const scene_gen::Placement* a = at[z][x];
      const scene_gen::Placement* b = at[z][x + 1];
      if (a == nullptr || b == nullptr || a->lift.gx == 0 || b->lift.gx == 0) continue;
      if (!quarter_turned(*a) || !quarter_turned(*b)) continue;
      ++pairs;
      CHECK(b->lift.gx > a->lift.gx);  // the two gradients differ: the bank steepens along x
      const Reach ra = reach_of(*a);
      const Reach rb = reach_of(*b);
      const f64 ax = a->position.x;
      const f64 bx = b->position.x;
      const f64 mid = .5 * (ax + bx);
      // The strip in plan (B's farthest -x root less A's farthest +x root), at the ground.
      const f64 posed = (bx + rb.posed_minus - (ax + ra.posed_plus)) * bank_g307_stretch(mid);
      const f64 bare = (bx + rb.bare_minus - (ax + ra.bare_plus)) * bank_g307_stretch(mid);
      worst_posed = std::max(worst_posed, std::fabs(posed));
      least_bare = std::min(least_bare, bare);
    }
  MESSAGE("G307 bank from 27.6 degrees: " << pairs << " settled lifted +x pairs, posed "
                                          << worst_posed * 1000.0 << " mm at most, bare "
                                          << least_bare * 1000.0 << " mm at least, at the ground");
  // Most of the tile is past the cap and settled (G272: a read outside a world is settled).
  CHECK(pairs > 1000u);
  // Posed: a float32 record over a half-metre root (about 1e-7 m), cell centres apart by a whole
  // metre and the stretch at most 1.53: 1e-4 holds it a thousand times. Bare (the record alone,
  // and the pool with the spread reverted): `(1 - cos 15)` of a metre of plan, 34.07 mm, carried
  // up the bank, 38.6 mm at the first pair and wider on: 386 times the posed bound. The bare
  // check holds the fixture (it passes either way); the posed one holds the mend.
  CHECK(worst_posed < 1e-4);
  CHECK(least_bare > 0.038);
}
#endif