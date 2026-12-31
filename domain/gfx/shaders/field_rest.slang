// The frame's field block and the far field at rest (docs/subsystems/renderer.md, "The field
// kind" and "The far field at rest"; gfx/flora_motion.h; R95, R152). No bindings and no entry
// points: the three passes that read the block include this — the pool pass (deform.slang), which
// poses a blade from it, and the pool's allocator (deform_alloc.slang) and the ray tracing chain's
// records (clas_records.slang), which ask it whether an instance stands at rest. The cull pass
// (cluster_cull.slang) includes it for the hand-off's keep alone (G285, below), which it shares
// with the pool pass. The two pipelines may still round the keep apart, so the cull asks it with
// a slack towards keeping (`field_part_kept_within`): it drops a pair only when every part is
// clearly collapsed, and a near tie keeps its pair for the pool to decide.
//
// **Past the rest distance a field does not sway, and the frame builds nothing for it.** A blade's
// share of the wind falls to zero over a band that ends `k_field_rest_margin_m` short of the
// distance (`field_fade`), so the last posed frame of a blade is its rest pose, to the bit: the
// pool pass returns the grid's position for a blade with no angle. An instance whose every root is
// at least the distance from the eye (`field_rests`) then takes no pool block, so every position
// reader draws it from the grid (`k_no_pool_slot`), and the chain's records treat it as the rigid
// instance it is this frame: its clusters' structures are the resident cache's, built once and
// referenced. The margin is why the allocator and the records may disagree about one instance by a
// float's rounding and the picture not know: a blade posed inside it is where the grid has it.

#ifndef ENGINE_FIELD_REST_SLANG
#define ENGINE_FIELD_REST_SLANG

#include "scene.slang"

// Mirrors gfx::FloraFieldFrame (240 bytes).
struct FloraFieldFrame {
  FrameEye eye;
  float4 wind;     // to.x, to.z, strength, the flutter's phase
  float4 waves[2]; // the four waves' (x, z) vectors, rad/m
  float4 phases;   // their phases at the eye
  float4 weights;  // their shares of the gust
  float4 walker;   // the walker's feet from the eye, radius (<= 0: none)
  float4 push;     // height, the push's most radians, margin; w the hand-off's clock's bits (G136)
  // The far field at rest: the distance (0: no rule), one over the fade band's width, the largest
  // |root| of any field mesh (mesh space), the walker's reach for an instance's origin (0: none).
  float4 rest;
  uint field_first;  // the scene's field records: deform entries [first, first + count)
  uint field_count;
#ifdef FIELD_TRAIL
  // The walker's trail (W222; gfx::FloraFieldFrame, gfx::TrailCell; deform.slang, `trail_lean`):
  // only the `_trail` modules name these words, so a session with `renderer.trail.enabled` off at
  // load runs the modules the base builds, byte for byte (docs/experiments/trail-in-cover.md).
  uint2 trail_address;  // the ring's address, low and high words; 0: no trail
  float2 trail_corner;  // the window's low corner from the eye, x and z metres
  int2 trail_cell;      // that corner's cell on the world's trail lattice
  uint trail_side;      // cells a side, a power of two
  float trail_cell_m;
  uint trail_now;       // the world clock, gfx::k_trail_ticks_per_s ticks
  float trail_angle;    // radians, a blade laid the whole way
  float trail_rebound;  // the share that springs back
  float trail_rebound_inv;
  float trail_recovery_inv;
#else
  uint trail_words[13];  // the trail's, named in the `_trail` modules only
#endif
  // G366: view 0's pixels a metre covers a metre from the eye; 0: no blade's flutter is eased.
  float pixel_scale;
};

#ifdef FIELD_TRAIL
bool trail_present(FloraFieldFrame field) {
  return field.trail_address.x != 0u || field.trail_address.y != 0u;
}
#endif
static const uint k_field_frame_bytes = 240;      // gfx::k_flora_field_frame_bytes
static const float k_field_rest_margin_m = 0.25;  // gfx::k_field_rest_margin_m

// gfx::field_fade: the share of the wind a blade whose root is `d` metres from the eye takes.
float field_fade(FloraFieldFrame field, float d) {
  if (!(field.rest.x > 0.0)) return 1.0;
  return saturate((field.rest.x - k_field_rest_margin_m - d) * field.rest.y);
}

// gfx::field_rests, operation for operation: a field instance every one of whose roots is at least
// the rest distance from the eye. `precise`, as `relative_axis` is: the allocator and the records'
// passes each compile this, and must answer alike for the words they share.
bool field_rests(InstanceDesc instance, float3 from_eye, FloraFieldFrame field) {
  if (!(field.rest.x > 0.0)) return false;
  if (instance.deform - field.field_first >= field.field_count) return false;
  const uint role = instance.flags & k_instance_handoff_mask;
  if (role == k_instance_handoff_near) return false;
  if (handoff_thinned(instance)) return false;  // G272: its rest pose is every part
  float bound = field.rest.x;
  if (role == k_instance_handoff_far) bound = max(bound, handoff_to(instance));
  precise const float reach = field.rest.z * instance.scale_max;
  precise const float least = bound + reach;
  precise const float far2 = least * least;
  precise const float d2 =
      from_eye.x * from_eye.x + from_eye.y * from_eye.y + from_eye.z * from_eye.z;
  if (!(d2 >= far2)) return false;
  if (field.rest.w > 0.0) {
    precise const float dx = from_eye.x - field.walker.x;
    precise const float dz = from_eye.z - field.walker.z;
    precise const float near = field.rest.w + reach;
    precise const float w2 = dx * dx + dz * dz;
    precise const float near2 = near * near;
    if (w2 < near2) return false;
  }
#ifdef FIELD_TRAIL
  // Nor one whose roots the trail's window may reach (W222), widened by a cell and the reach.
  if (trail_present(field)) {
    precise const float widen = reach + field.trail_cell_m;
    precise const float span = float(field.trail_side) * field.trail_cell_m;
    precise const float x0 = field.trail_corner.x - widen;
    precise const float z0 = field.trail_corner.y - widen;
    precise const float x1 = field.trail_corner.x + span + widen;
    precise const float z1 = field.trail_corner.y + span + widen;
    if (from_eye.x > x0 && from_eye.x < x1 && from_eye.z > z0 && from_eye.z < z1) return false;
  }
#endif
  return true;
}

// The block a pass was handed (`field`: a FloraFieldFrame* or 0), asked about one instance.
// Two words of the block decide for every instance that is not a field's, before the eye is read.
bool field_rests_at(uint64_t field, InstanceDesc instance) {
  if (field == 0) return false;
  FloraFieldFrame* block = (FloraFieldFrame*)field;
  if (instance.deform - block->field_first >= block->field_count) return false;
  const FloraFieldFrame frame = block[0];
  return field_rests(instance, instance_from_eye(instance, frame.eye), frame);
}

// ---- the hand-off's keep (G136, G272, G278; renderer.md, "The hand-off by distance") ------------
//
// **One copy, two readers** (G285; docs/experiments/sward-pairs-dropped-whole.md): the pool pass
// (deform.slang, `field_vertex`) collapses every part the keep does not keep to its root, and the
// cull pass (cluster_cull.slang, `field_pair_dropped`) leaves out a pair whose every part it would
// collapse. Both call the functions below: the same blade hash, the same order stream,
// `handoff_keep` at the same root's distance from the frame's eye and at the same clock. The
// source is one, but it is compiled into two pipelines and its arithmetic is not `precise`, so the
// two may round a keep differently by a few ulps; the cull therefore asks `field_part_kept_within`,
// the keep with a slack towards keeping, and drops only parts that are clearly collapsed. The
// picture is the pool's either way: a pair the cull keeps is still posed part by part by the pool.

// lowbias32 (Chris Wellons, hash-prospector, The Unlicense): the credit is at `hex_hash` in
// domain/gfx/shaders/hex_lattice.slang.
// engine-credit: hash-prospector
uint field_hash(uint x) {  // lowbias32, as flora_motion.cpp's hash32
  x ^= x >> 16;
  x *= 0x7feb352du;
  x ^= x >> 15;
  x *= 0x846ca68bu;
  x ^= x >> 16;
  return x;
}

// The instance's seed from its placement alone — its cell and its offset into it — so a whole read
// and a streamed one, which place it at the same bits, give each blade the same phase.
uint field_seed(InstanceDesc instance) {
  uint h = field_hash(uint(instance.cell.x) * 0x9e3779b9u ^ asuint(instance.rows[0].w));
  h = field_hash(h ^ (uint(instance.cell.z) * 0x85ebca6bu) ^ asuint(instance.rows[2].w));
  return field_hash(h ^ asuint(instance.rows[1].w));
}

// The blade's own hash, from its root's bits (`blade.xyz`, mesh space, as the field part table
// holds it) and its instance's seed: its phase in the pool pass, and its place in the keep's order.
uint field_blade_hash(float4 blade, uint seed) {
  return field_hash(field_hash(asuint(blade.x) * 0x9e3779b9u ^ asuint(blade.z)) ^ asuint(blade.y) ^
                    seed);
}

// Whether the keep thins an instance at all: a hand-off role, or a band the density share or an
// edge thins (G272, G278). Every other field instance keeps every part.
bool field_keep_applies(InstanceDesc instance) {
  return (instance.flags & k_instance_handoff_mask) != 0 || handoff_thinned(instance);
}

// Whether the pool pass poses a record's vertices as a field: its stages in `deform_main`'s order
// (the terrain and the water stages come before the flora stage and return), the field bit, and a
// part table, without which `field_vertex` returns every vertex at rest.
bool field_posed(DeformDesc deform) {
  if ((deform.stages & (k_deform_stage_terrain | k_deform_stage_water)) != 0) return false;
  return (deform.stages & k_deform_stage_flora) != 0 &&
         (deform.stages & k_deform_flora_field) != 0 && deform.joints != 0;
}

// Whether the part rooted at `blade.xyz` with hash `h` is kept: its order, an independent stream of
// the hash, under `handoff_keep` at its root's distance from the frame's eye (`from_eye`, the
// instance's translation from it) and its instance's age at the hand-off's clock `tick`. G308: the
// density share at the root is the scene's paint pool's for the instance (`paint`, the field
// record's `weights`; `index`, the instance's place in the scene) where the pool lays it a block,
// and the band's otherwise (scene.slang, `paint_pool_share`).
float field_part_density(InstanceDesc instance, uint64_t paint, uint index, float4 blade) {
  return paint_pool_share(paint, index, blade.xz, handoff_density_at(instance, blade.xz));
}
bool field_part_kept(InstanceDesc instance, float3 from_eye, uint tick, float4 blade, uint h,
                     uint64_t paint, uint index) {
  const float3 root_at = instance_point(instance, from_eye, blade.xyz);
  const float keep = handoff_keep_share(instance, length(root_at), handoff_age(instance, tick),
                                        field_part_density(instance, paint, index, blade));
  const float order = float(field_hash(h ^ 0x68e31da4u) >> 8) * (1.0 / 16777216.0);
  return order < keep;
}

// **The keep with a slack towards keeping**, the cull pass's (G285): true when the part is kept,
// or within what the two pipelines' rounding could make of it. The pool pass keeps
// `field_part_kept` above, which this leaves untouched, so its bits are the base's.
//
// The bound, with e = 2^-24 (the unit roundoff) and nothing assumed of either compile but that each
// float operation is correctly rounded or fused (`instance_from_eye` is `precise`, so `from_eye` is
// the same bits on both sides; `order`, `h` and the age are exact integer work):
//  - `root_at`: a component is a dot of three products plus `from_eye`'s, four operations, so any
//    two orders or fusions of it differ by at most 2 * 4e * S_i, S_i the sum of the terms' sizes;
//    over the three components, |d root| <= 8e * S, S = sum_i (|row_i| . |blade| + |from_eye_i|).
//  - `length`: a dot of three squares (2 * 3e * d^2 between two evaluations, half of it relative in
//    d after the root) and a square root of a few ulps each side: within 10e * d. With S >= d, the
//    distance's two values differ by at most 18e * S.
//  - the rest of `handoff_keep` given d: the band's division, `grown`'s division, the edge's
//    `0.5 + (along - line) * 2` (its doubling is exact) and two products, each within 2-4e of a
//    value at most 1: within 16e for one evaluation, 32e between two. A paint block's share (G308)
//    is a bilinear of four whole texels, about a dozen roundings of a value at most 1: within 12e
//    more for one, 24e between two, so 56e in all, still under the keep's slack below.
// `handoff_keep` is monotone in d for each role (a near form's falls, a far form's rises, the rest
// do not read d), so the pool's keep, at a distance within 18e * S of the cull's, is at most the
// larger of the cull's keeps at d -/+ that, plus 32e. The slack is sixteen times both: the distance
// is moved by 288e * S (about 1 mm at 50 m of S) and the keep raised by 512e (about 3e-5). Both
// scale as the error does, so the margin holds at any distance and for any band a scene declares,
// a zero-width band's step included, which no slack on the keep alone would cover.
static const float k_field_cut_distance_slack = 288.0 / 16777216.0;
static const float k_field_cut_keep_slack = 512.0 / 16777216.0;
bool field_part_kept_within(InstanceDesc instance, float3 from_eye, uint tick, float4 blade,
                            uint h, uint64_t paint, uint index) {
  const float3 root_at = instance_point(instance, from_eye, blade.xyz);
  const float3 p = abs(blade.xyz);
  const float s = dot(abs(instance.rows[0].xyz), p) + dot(abs(instance.rows[1].xyz), p) +
                  dot(abs(instance.rows[2].xyz), p) + abs(from_eye.x) + abs(from_eye.y) +
                  abs(from_eye.z);
  const float d = length(root_at);
  const float slack = k_field_cut_distance_slack * s;
  const uint age = handoff_age(instance, tick);
  const float density = field_part_density(instance, paint, index, blade);
  const float keep = max(handoff_keep_share(instance, max(d - slack, 0.0), age, density),
                         handoff_keep_share(instance, d + slack, age, density));
  const float order = float(field_hash(h ^ 0x68e31da4u) >> 8) * (1.0 / 16777216.0);
  return order < keep + k_field_cut_keep_slack;
}

#endif  // ENGINE_FIELD_REST_SLANG
