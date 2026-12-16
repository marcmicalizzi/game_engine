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

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstring>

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