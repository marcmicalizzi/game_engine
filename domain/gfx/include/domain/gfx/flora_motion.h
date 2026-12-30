#pragma once

// **The flora stage of the deformed-vertex pool** (docs/subsystems/renderer.md, "The flora stage";
// docs/subsystems/flora.md, "Motion"; roadmap S66): what `deform.slang` reads to sway a generated
// tree, and the CPU mirror of what it does with it.
//
// A tree's mesh carries the motion contract (geometry::ClusterFileMotionPart per part,
// geometry::ClusterFileMotionVertex per vertex: its part and its bend weight, 0 at the part's root
// to 1 at its tip). A frame gives every part of every swaying instance **one pose**: a bend — a
// rotation of `angle` radians about `axis` through `pivot`, scaled per vertex by the vertex's bend
// weight, so the root stays and the tip travels — and the rigid `frame` its parent chain's bends
// carried the whole part to. The CPU computes the frames parent-first (renderer's flora_motion.h),
// so the shader never walks a chain: a vertex is one table read, one sine and cosine, and two small
// matrix products, whatever the depth of its part.
//
//     q  = pivot + rotate(p - pivot, axis, angle * weight)
//     p' = frame * q                       (frame: a 3x4, rotation and translation)
//     n' = frame.linear * rotate(n, axis, angle * weight)
//
// **A part at rest is passed through, not computed**: a pose whose `axis.w` is 0 writes the rest
// position off the grid and the rest normal's packed word, so a tree with no wind and no push
// draws its rest pose to the bit (the renderer's test pins it).
//
// Everything is in the instance's **mesh space** (ADR-0053): the pivots are the container's, and no
// field holds a world position.

#include <core/base/types.h>
#include <core/math/math.h>
#include <domain/gfx/cluster_cull.h>

#include <cmath>
#include <cstddef>

namespace engine::gfx {

// One part's pose for one frame, GPU-mirrored (deform.slang's `FloraPartPose`). 80 bytes: the
// frame's three rows, then the bend.
//
// `rows` is the rigid transform the part's ancestors' bends moved it by — rows[r] = (R[r][0],
// R[r][1], R[r][2], t[r]), the 3x4 a point goes through as three dot products with float4(p, 1),
// like `InstanceDesc::rows` — the identity for the trunk. `pivot_angle` is the part's pivot (xyz)
// and its own bend at the tip (w, radians); `axis` the bend's unit axis (xyz), and in w 1 when the
// part moves at all and 0 when it is at rest.
struct FloraPartPose {
  Vec4 rows[3] = {{1.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f, 0.0f}};
  Vec4 pivot_angle{};
  Vec4 axis{0.0f, 0.0f, 1.0f, 0.0f};
};
static_assert(sizeof(FloraPartPose) == 80);

// ---- the field kind (renderer.md, "The field kind"; R95)
// -----------------------------------------
//
// **Grass is posed on the GPU, from the wind at the blade's root, with nothing of the CPU's but
// this one block a frame.** A field mesh's record is its mesh's (`k_deform_flora_field`), its part
// table is the scene's, static (`FloraFieldPart`: the blade's root and length, mesh space), and the
// frame's wind, gust field, flutter clock and walker are this block, written at the head of the
// frame's part-pose region, `k_flora_field_frame_bytes` before the address `DeformParams::flora`
// carries (the trees' poses follow it, so nothing about a tree moved). A blade bends about its
// root by the angle
//
//     a = compliance * s * ((0.6 + 0.8 g) + (0.25 + 0.35 g) sin(phi_f + phi_b)) + push
//
// about the horizontal axis across the wind, the trees' lean and flutter with the gust `g` taken
// from a field over the world instead of a clock per tree: four plane waves at the root,
// `g = clamp(0.5 + 0.5 sum_j w_j sin(phases_j + k_j . root), 0, 1)`, whose phases at the eye the
// CPU reduces in double so the GPU adds only the root's offset from the eye (ADR-0053). `phi_f` is
// the frame's flutter clock, `phi_b` the blade's own phase, hash(part, the instance's placement).
// The vertex's arc fraction scales the angle, so a straight blade's displacement rises as the
// square of the fraction and the root stays: the cantilever's shape. A blade at rest — no wind, no
// walker — writes its rest pose, bit for bit.

// One blade of a field mesh: its root (the part's pivot) and its length, mesh space. 16 bytes.
struct FloraFieldPart {
  Vec3 root{};
  f32 length = 0.0f;
};
static_assert(sizeof(FloraFieldPart) == 16);

// **The far field at rest** (renderer.md, "The far field at rest"; R152). Past `rest.x` metres from
// the eye a blade's root takes no wind — the angle fades to zero over the band `1 / rest.y` wide
// that ends `k_field_rest_margin_m` short of it, so the last posed frame of a blade is its rest
// pose — and an instance whose every root is that far (`field_rests`, below) is given no pool
// block (deform_alloc.slang), which every position reader draws from the grid, and references its
// mesh's resident structures in the ray tracing chain instead of having the frame build its own
// (clas_records.slang, `instance_cached`). The margin is what lets the two passes disagree by a
// float's rounding and the picture not know: inside it a posed blade is at rest to the bit.
inline constexpr f32 k_field_rest_margin_m = 0.25f;

// The frame's field, GPU-mirrored (field_rest.slang's `FloraFieldFrame`). 240 bytes, three poses'
// worth, at the head of every frame slot's part-pose region. 240, not 160 (R152): the rule above
// needs five words no field of the block could give up, and the block is where the frame's eye and
// walker already are, which the rule reads too.
struct FloraFieldFrame {
  FrameEye eye{};  // the frame's origin: the root's offset from it is what the waves read
  // Where the wind blows to in the ground plane (x, z; unit), its strength over a record's mean
  // held to k_flora_max_wind, and the flutter's phase this frame, radians in [0, 2 pi).
  Vec4 wind{1.0f, 0.0f, 0.0f, 0.0f};
  Vec4 waves[2] = {};  // the four waves' (x, z) wave vectors, radians a metre: two per Vec4
  Vec4 phases{};       // each wave's phase at the eye, radians in [0, 2 pi)
  Vec4 weights{};      // each wave's share of the gust; they sum to 1
  // The walker: its feet from the eye (xyz) and its radius (w; 0 or less: no walker).
  Vec4 walker{};
  // The walker's height, the push's most radians, its margin metres, and in w the bits of the
  // hand-off's clock (a u32, `GpuScene::handoff_tick`; G136), which a load-in age is counted from.
  Vec4 push{};
  // The far field at rest (above). x: the distance, metres (0: no rule, a blade sways at every
  // distance); y: one over the fade band's width; z: the largest |root| of any field mesh of the
  // scene, mesh space, so an instance's roots lie within z times its `scale_max` of its origin;
  // w: how near the walker an instance's origin must be for a blade of it to be pushed, less that
  // reach — the capsule's radius, the push's margin and the scene's longest blade (0: no walker).
  Vec4 rest{};
  // The scene's field records: the deform entries [field_first, field_first + field_count), one a
  // field mesh, made together at load. How a pass that reads no DeformDesc knows a field instance.
  u32 field_first = 0;
  u32 field_count = 0;
  // **The walker's trail** (W222; `TrailCell` below; docs/experiments/trail-in-cover.md): the
  // address of the window's ring of cells as two words (low, high; both 0: no trail this frame,
  // and the pool pass reads none of the rest), the window's low corner from the eye (x, z metres),
  // that corner's cell on the world's trail lattice (whole cells from the world's origin, which
  // the ring is addressed by, so the window moves without a cell moving), the cells a side (a
  // power of two), a cell's width, the world clock in `k_trail_ticks_per_s` ticks, the angle a
  // wholly laid blade lies at, and the recovery: the share that springs back and one over its
  // ticks, and one over the ticks the rest takes.
  u32 trail_address[2] = {};
  Vec2 trail_corner{};
  i32 trail_cell[2] = {};
  u32 trail_side = 0;
  f32 trail_cell_m = 0.0f;
  u32 trail_now = 0;
  f32 trail_angle = 0.0f;
  f32 trail_rebound = 0.0f;
  f32 trail_rebound_inv = 0.0f;
  f32 trail_recovery_inv = 0.0f;
  // **The picture's scale** (G366, `field_flutter_share` below): the pixels a metre covers a metre
  // from the eye in the frame's view 0 (`renderer::View::proj_scale`); 0, no blade is eased.
  f32 pixel_scale = 0.0f;
};
static_assert(sizeof(FloraFieldFrame) == 240);
static_assert(offsetof(FloraFieldFrame, pixel_scale) == 236, "field_rest.slang's last word");
inline constexpr u64 k_flora_field_frame_bytes = sizeof(FloraFieldFrame);
static_assert(k_flora_field_frame_bytes == 3 * sizeof(FloraPartPose),
              "the block is three poses' room at the head of a region");

// The share of the wind a blade whose root is `d` metres from the eye takes: 1 short of the band,
// 0 from `k_field_rest_margin_m` short of the rest distance on. field_rest.slang's `field_fade`,
// operation for operation.
inline f32 field_fade(const FloraFieldFrame& field, f32 d) noexcept {
  if (!(field.rest.x > 0.0f)) return 1.0f;
  const f32 t = (field.rest.x - k_field_rest_margin_m - d) * field.rest.y;
  return t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
}

// **The flutter eased where a blade is under a pixel** (G366; renderer.md, "The flutter eased with
// a blade's size"). `k_spec_flora_flutter_ease` on the pool pass's pipeline is the most of the
// flutter that is taken away, `renderer.flora.flutter_ease` as a float's bits: 0, the constant's
// default, compiles none of it. `field_flutter_share` is what is left of the flutter of a blade
// `width_m` wide in the world whose root is `d` metres from the eye: 1 from a width of
// `k_field_ease_whole_px` pixels, falling by one over `k_field_ease_span_px` pixels below it, and
// never below `1 - ease`. A field that says no scale or a record that says no width is exactly 1.
// deform.slang's `field_flutter_share`, operation for operation.
inline constexpr u32 k_spec_flora_flutter_ease = 366u;
// The two widths came with the easing, chosen by eye on 8 mm blades and not measured: at a setting
// of 0.3 a blade is eased from 1.66 pixels of width and the whole 0.3 is off at 1.3.
inline constexpr f32 k_field_ease_whole_px = 1.66f;
inline constexpr f32 k_field_ease_span_px = 1.2f;
inline constexpr f32 k_field_ease_near_m = 0.1f;  // a root at the eye divides by no less than this
inline f32 field_flutter_share(const FloraFieldFrame& field, f32 width_m, f32 d,
                               f32 ease) noexcept {
  if (!(ease > 0.0f) || !(field.pixel_scale > 0.0f) || !(width_m > 0.0f)) return 1.0f;
  const f32 px = width_m * field.pixel_scale / (d > k_field_ease_near_m ? d : k_field_ease_near_m);
  const f32 t = (k_field_ease_whole_px - px) / k_field_ease_span_px;
  const f32 under = t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
  return 1.0f - (under < ease ? under : ease);
}

// **Whether an instance stands at rest this frame**: a field instance every one of whose roots is
// at least the rest distance from the eye, so every vertex the pool pass would write for it is its
// rest position. `from_eye` is the instance's translation from the frame's eye
// (`engine::relative`). Never a near form of a hand-off (past its band it draws nothing, which is
// not its rest pose), a far form only past its band's end (inside it the pass thins it by part),
// and never an instance the walker can reach. field_rest.slang's `field_rests`, operation for
// operation; the two passes that ask (the pool's allocator and the chain's records) run the same
// SPIR-V over the same words.
inline bool field_rests(const InstanceDesc& instance, Vec3 from_eye,
                        const FloraFieldFrame& field) noexcept {
  if (!(field.rest.x > 0.0f)) return false;
  if (instance.deform - field.field_first >= field.field_count) return false;
  const u32 role = instance.flags & k_instance_handoff_mask;
  if (role == k_instance_handoff_near) return false;
  // Nor one the density share thins (G272) or an edge lays (G278): its rest pose is every part,
  // which it does not draw.
  if ((instance.band & (k_band_thin_mask | k_band_edge)) != 0) return false;
  f32 bound = field.rest.x;
  if (role == k_instance_handoff_far) {
    const f32 to = static_cast<f32>(instance.band >> 16) * 0.01f;
    if (to > bound) bound = to;
  }
  const f32 reach = field.rest.z * instance.scale_max;
  const f32 least = bound + reach;
  if (!(dot(from_eye, from_eye) >= least * least)) return false;
  if (field.rest.w > 0.0f) {
    const f32 dx = from_eye.x - field.walker.x;
    const f32 dz = from_eye.z - field.walker.z;
    const f32 near = field.rest.w + reach;
    if (dx * dx + dz * dz < near * near) return false;
  }
  // Nor one whose roots the trail's window may reach (W222): a cell past the window's edge is
  // read by a root up to a cell outside it, so the window is widened by a cell and the reach.
  if (field.trail_address[0] != 0 || field.trail_address[1] != 0) {
    const f32 widen = reach + field.trail_cell_m;
    const f32 span = static_cast<f32>(field.trail_side) * field.trail_cell_m;
    const f32 x0 = field.trail_corner.x - widen;
    const f32 z0 = field.trail_corner.y - widen;
    const f32 x1 = field.trail_corner.x + span + widen;
    const f32 z1 = field.trail_corner.y + span + widen;
    if (from_eye.x > x0 && from_eye.x < x1 && from_eye.z > z0 && from_eye.z < z1) return false;
  }
  return true;
}

// ---- a patch lifted onto ground past its tilt cap (G301; experiments/sward-on-steep-slopes.md)
//
// **The record shears the patch; the pool stands each blade back up.** A sward patch on ground
// steeper than its tilt cap is placed turned by the cap and then sheared vertically by the rest of
// the ground's gradient `l` (`renderer::place_scene_instance`): its 3x3 is `s W R`, with
// `W = I + e_y l^T` and `R` a rotation, so every root lies on the ground's plane, and every reader
// that draws the record as it is (a cascade's rest pose, an instance at rest past the field's
// distance, an entry the pool's budget refused, the chain's resident structures) draws a patch
// with no step. A sheared blade is not the plant: a leaf's horizontal reach rises with the ground,
// lengthened by up to 1 / cos of the slope. So where the pool poses a blade it writes, in mesh
// space, the position the record turns into the blade as `s R` alone would draw it standing on its
// sheared root:
//
//     p = v - u (h . (v - root)) f,    n' = n + h (u . n) f
//
// `u = R^T e_y` (world up in mesh space), `h = R^T l` (the lift in mesh space), `f` the share,
// which falls with the wind's (`field_fade`) so that a blade at the rest distance is the record's,
// to the bit, and nothing changes at the boundary. Then `M p = M root + s R (v - root)`: the blade
// whole, its root on the ground. Both come from the rows alone, since rows 0 and 2 of `s W R` are
// `s R`'s: `u = (row2 x row0) / s^2` and `h = row1 / s - u`. The bit that says so is the 3x3's
// shape, not a flag (every bit of `InstanceDesc::flags` is taken): an instance whose uniform-scale
// bit is clear, whose rows 0 and 2 are orthogonal and of one length to a part in 10^4, and whose
// rise `h` is across `u` to a part in 10^3 of its own length; a mirror fails the last, and so does
// a turn stretched along its up, whose `h` lies along `u`. deform.slang's `field_lift`,
// `field_lift_position` and `field_lift_normal`, operation for
// operation.
//
// The least rise it acts on, squared: 1e-7, a lift of 3.2e-4 (under three of the lift's words,
// 0.3 mm over a 1 m patch). Below it the record's own rounding (a turn's rows give a rise of 1e-7
// or so) would read as a lift, and a shear that small draws no step a blade could show.
inline constexpr f32 k_field_lift_min2 = 1.0e-7f;
struct FieldLift {
  bool on = false;
  Vec3 up{};    // u: world up in the mesh's frame
  Vec3 rise{};  // h: the lift in the mesh's frame
  Vec3 row0{};  // R's rows 0 and 2 (the record's over s): what the wind's axis is taken through
  Vec3 row2{};
  // G307: 1 / (u_y (1 + u_y)), the spread's factor: a root at r moves by u_xz (u_xz . r) times it
  // times the share, which puts it at the level patch's plan place (`field_lift_spread`).
  f32 spread = 0.0f;
};
inline FieldLift field_lift(const InstanceDesc& instance) noexcept {
  FieldLift result;
  if ((instance.flags & k_instance_uniform_scale) != 0) return result;
  const Vec3 r0 = instance.rows[0].xyz();
  const Vec3 r1 = instance.rows[1].xyz();
  const Vec3 r2 = instance.rows[2].xyz();
  const f32 s2 = dot(r0, r0);
  if (!(s2 > 0.0f)) return result;
  const f32 d2 = dot(r2, r2) - s2;
  const f32 d02 = dot(r0, r2);
  if (!(std::fabs(d2) <= 1.0e-4f * s2) || !(std::fabs(d02) <= 1.0e-4f * s2)) return result;
  const f32 s = std::sqrt(s2);
  const Vec3 u = cross(r2, r0) * (1.0f / s2);
  const Vec3 h = r1 * (1.0f / s) - u;
  const f32 across = dot(h, u);
  if (!(across * across <= 1.0e-6f * dot(h, h)) || !(dot(h, h) > k_field_lift_min2)) return result;
  result.on = true;
  result.up = u;
  result.rise = h;
  result.row0 = r0 * (1.0f / s);
  result.row2 = r2 * (1.0f / s);
  // u_y is the cos of the cap's tip, at least cos 45 degrees (`max_tilt_deg` is 0..45), so the
  // factor is at most 0.83. A record tipped past a quarter turn is no sward's: it takes no spread.
  result.spread = u.y > 0.0f ? 1.0f / (u.y * (1.0f + u.y)) : 0.0f;
  return result;
}
inline Vec3 field_lift_position(const FieldLift& lift, Vec3 position, Vec3 root,
                                f32 share) noexcept {
  return position - lift.up * (dot(lift.rise, position - root) * share);
}
inline Vec3 field_lift_normal(const FieldLift& lift, Vec3 normal, f32 share) noexcept {
  return normal + lift.rise * (dot(lift.up, normal) * share);
}
// How far the pool moves a vertex of a lifted instance from where its record puts it, per metre of
// the vertex's distance from its blade's root, mesh space: |h|, 0 for an instance not lifted. The
// renderer pads a lifted field instance's spheres by it times the scene's longest blade.
inline f32 field_lift_reach(const FieldLift& lift) noexcept {
  return lift.on ? length(lift.rise) : 0.0f;
}
inline f32 field_lift_reach(const InstanceDesc& instance) noexcept {
  return field_lift_reach(field_lift(instance));
}
// **G307: each root stood out to its cell** (experiments/sward-on-steep-slopes.md, the mend under
// the plan covered). The cap's tip draws a patch's roots at cos(cap) of their plan place along the
// gradient, and neither the shear nor the stand-up moves a root, so past the
// cap neighbours part by (1 - cos cap) a metre in plan (34 mm at 15 degrees). The pool adds this
// to every posed vertex of a blade, the same for each (its root's), which moves the blade whole
// along the base plane: in mesh space `u_xz (u_xz . r) / (u_y (1 + u_y))` is
// `(1 / cos t - 1)(g_m . r) g_m`, `g_m` the uphill direction in the mesh and `t` the tip, and
// through the record it takes the root's plan place to the level patch's, still on the ground's
// plane. No square root, and no division by a small |u_xz|. A share of 0 moves nothing, so the
// record at the rest distance is unchanged; the record itself is G301's.
inline Vec3 field_lift_spread(const FieldLift& lift, Vec3 root, f32 share) noexcept {
  const Vec3 across{lift.up.x, 0.0f, lift.up.z};
  return across * ((lift.up.x * root.x + lift.up.z * root.z) * lift.spread * share);
}
// How far the spread moves a root, per metre of the root's plan distance from the patch's centre,
// mesh space: 1 / cos(tip) - 1 (0.0353 at 15 degrees), 0 for an instance not lifted. The renderer
// pads a lifted field instance's spheres by it times the mesh's widest root
// (`renderer::field_lift_padding`).
inline f32 field_lift_spread_reach(const FieldLift& lift) noexcept {
  return lift.on && lift.up.y > 0.0f ? 1.0f / lift.up.y - 1.0f : 0.0f;
}
inline f32 field_lift_spread_reach(const InstanceDesc& instance) noexcept {
  return field_lift_spread_reach(field_lift(instance));
}

// ---- the walker's trail (W222; docs/experiments/trail-in-cover.md) ------------------------------
//
// **A blade lies where it was walked, and stands up again over its cover's time.** A field of
// cells on a lattice of `trail_cell_m` from the world's origin, a window of `trail_side` cells a
// side kept round a centre, addressed as a ring by the cell's lattice index modulo the side, so
// the window moves by changing its corner and nothing in it is copied. A cell holds the blade's
// lean as a vector (x, z; its direction where the blades lie, its length the share of the way
// down, 0..1) as it was when last stamped, and the tick it was stamped at; the shader takes the
// recovery since from the frame's clock, so a cell changes only when it is stamped and the card's
// copy follows the CPU's by the rows a stamp touched.
//
//     lean(t) = v * (rebound * max(0, 1 - age / T_rebound) + (1 - rebound) * max(0, 1 - age / T))
//
// Both ramps reach zero, so after T a patch is its unstamped bytes again.
struct TrailCell {
  u32 lean = 0;  // two snorm16: x in the low half, z in the high
  u32 tick = 0;  // the world clock's tick it was stamped at
};
static_assert(sizeof(TrailCell) == 8);
inline constexpr f64 k_trail_ticks_per_s = 16.0;
inline constexpr f32 k_trail_snorm = 32767.0f;

inline bool trail_present(const FloraFieldFrame& field) noexcept {
  return field.trail_address[0] != 0 || field.trail_address[1] != 0;
}

// The recovered share of a cell stamped `age` ticks ago. deform.slang's `trail_recovered`,
// operation for operation.
inline f32 trail_recovered(const FloraFieldFrame& field, u32 age) noexcept {
  const f32 a = static_cast<f32>(age);
  const f32 fast = 1.0f - a * field.trail_rebound_inv;
  const f32 slow = 1.0f - a * field.trail_recovery_inv;
  return field.trail_rebound * (fast > 0.0f ? fast : 0.0f) +
         (1.0f - field.trail_rebound) * (slow > 0.0f ? slow : 0.0f);
}

// The lean of a cell's word, as the shader unpacks it.
inline Vec2 trail_unpack(u32 lean) noexcept {
  const i32 x = static_cast<i32>(lean << 16) >> 16;
  const i32 z = static_cast<i32>(lean) >> 16;
  return Vec2{static_cast<f32>(x) * (1.0f / k_trail_snorm),
              static_cast<f32>(z) * (1.0f / k_trail_snorm)};
}

// **The lean at a root** `root` in the frame's space (from the eye), over `cells` (the ring the
// block's address names): the cells' recovered leans, bilinear between the four cell centres
// round the root, a cell outside the window taken as none. deform.slang's `trail_lean`, operation
// for operation; its length is at most 1.
inline Vec2 trail_lean(const FloraFieldFrame& field, const TrailCell* cells, Vec3 root) noexcept {
  if (!trail_present(field) || cells == nullptr || field.trail_side == 0) return Vec2{};
  const f32 inv = 1.0f / field.trail_cell_m;
  const f32 u = (root.x - field.trail_corner.x) * inv - 0.5f;
  const f32 v = (root.z - field.trail_corner.y) * inv - 0.5f;
  const i32 n = static_cast<i32>(field.trail_side);
  if (!(u > -1.0f && v > -1.0f && u < static_cast<f32>(n) && v < static_cast<f32>(n)))
    return Vec2{};
  const f32 fu = std::floor(u);
  const f32 fv = std::floor(v);
  const i32 i0 = static_cast<i32>(fu);
  const i32 j0 = static_cast<i32>(fv);
  const f32 tu = u - fu;
  const f32 tv = v - fv;
  const u32 mask = field.trail_side - 1;
  Vec2 sum{};
  for (i32 dj = 0; dj < 2; ++dj) {
    for (i32 di = 0; di < 2; ++di) {
      const i32 i = i0 + di;
      const i32 j = j0 + dj;
      if (i < 0 || j < 0 || i >= n || j >= n) continue;
      const f32 w = (di != 0 ? tu : 1.0f - tu) * (dj != 0 ? tv : 1.0f - tv);
      if (!(w > 0.0f)) continue;
      const u32 gi = static_cast<u32>(field.trail_cell[0] + i) & mask;
      const u32 gj = static_cast<u32>(field.trail_cell[1] + j) & mask;
      const TrailCell cell = cells[gj * field.trail_side + gi];
      if (cell.lean == 0) continue;
      const f32 r = trail_recovered(field, field.trail_now - cell.tick) * w;
      const Vec2 lean = trail_unpack(cell.lean);
      sum.x += lean.x * r;
      sum.y += lean.y * r;
    }
  }
  return sum;
}

// Rodrigues' rotation of `v` about the unit `k` by the angle whose cosine and sine are `c`, `s`:
// v c + (k x v) s + k (k . v)(1 - c). The shader's `flora_rotate` is the same expression in the
// same order, which is what lets the reference hold the two to a few ulps.
inline Vec3 flora_rotate(Vec3 v, Vec3 k, f32 c, f32 s) noexcept {
  const Vec3 kxv = cross(k, v);
  const f32 kv = dot(k, v) * (1.0f - c);
  return Vec3{v.x * c + kxv.x * s + k.x * kv, v.y * c + kxv.y * s + k.y * kv,
              v.z * c + kxv.z * s + k.z * kv};
}

inline Vec3 flora_frame_point(const FloraPartPose& pose, Vec3 q) noexcept {
  return Vec3{dot(pose.rows[0].xyz(), q) + pose.rows[0].w,
              dot(pose.rows[1].xyz(), q) + pose.rows[1].w,
              dot(pose.rows[2].xyz(), q) + pose.rows[2].w};
}
inline Vec3 flora_frame_direction(const FloraPartPose& pose, Vec3 d) noexcept {
  return Vec3{dot(pose.rows[0].xyz(), d), dot(pose.rows[1].xyz(), d), dot(pose.rows[2].xyz(), d)};
}

// **The CPU mirror of the stage**: the position and normal a vertex of bend weight `weight` (0..1)
// at rest position `p` with rest normal `n` takes under `pose`. A pose at rest returns them as they
// are.
inline void flora_bend(const FloraPartPose& pose, f32 weight, Vec3 p, Vec3 n, Vec3& out_p,
                       Vec3& out_n) noexcept {
  if (pose.axis.w == 0.0f) {
    out_p = p;
    out_n = n;
    return;
  }
  const f32 a = pose.pivot_angle.w * weight;
  const f32 c = std::cos(a);
  const f32 s = std::sin(a);
  const Vec3 k = pose.axis.xyz();
  const Vec3 pivot = pose.pivot_angle.xyz();
  const Vec3 q = flora_rotate(p - pivot, k, c, s) + pivot;
  out_p = flora_frame_point(pose, q);
  const Vec3 m = flora_frame_direction(pose, flora_rotate(n, k, c, s));
  const f32 len = length(m);
  out_n = len > 0.0f ? m * (1.0f / len) : n;
}

}  // namespace engine::gfx
