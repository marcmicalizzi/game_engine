// **The sun's ray on alternating pixels, under accumulation** (docs/subsystems/renderer.md, "The
// sun's ray on alternating pixels"; docs/experiments/temporal-sampling.md, "What the rays could
// give back"; roadmap R162): the sun pass (resolve_half_sun.slang, `sun_pass_main`) with half its
// rays.
//
// In frame n since the history began a pixel (x, y) traces where x + y + n is even, and every other
// pixel takes the answer its surface's own ray gave the frame before, found through the motion
// vector. The resolve reads the same mask at the same place and is not changed: what is different
// is which bits a ray wrote this frame.
//
// **Only a ray's own answer is carried, never a carried one.** The history holds two bits a pixel,
// "a ray was asked here" and "it was blocked", and a carried pixel writes the first as 0, so an
// answer is at most one frame old whatever the surface does. A pixel whose turn it is not traces
// all the same where it has nothing to carry (`sun_carried`): no frame before this one, a surface
// that was hidden, off the picture or another's, or a place whose own ray was not asked last frame.
// A pixel whose history the accumulation has just rejected is one of these by the same tests, a
// pair and a depth, so what stands alone in the picture was traced in this frame.
//
// **Which pixels trace is a function of the frame's inputs and never of thread order.** The turn is
// the pixel's and the frame's count's; the carry reads only last frame's buffers. The list the
// group makes of its pixels to trace has the order the threads reached it in, and no result depends
// on that order: each ray is its pixel's own and lands in its pixel's own bits.
//
// **Why a list.** The pixels that trace are half of every row, so without one every warp would hold
// some, and a warp runs until its slowest lane is done. A group of 256 pixels decides first, lists
// those that trace, and only its first `count` threads go on, packed; the rest end at the last
// barrier, and nothing waits behind the rays: a traced bit reaches the buffers by an atomic. This
// is meant to let the idle lanes' warps go while the rays run; what it returns has not been
// measured.

#define RESOLVE_SUN_ALTERNATE 1
#include "resolve_half_sun.slang"

// Mirrors renderer::SunAlternateParams (systems/renderer/src/sun_alternate.h, 56 bytes): a view's
// block. The push constant is its address, where the sun pass's is the view's ResolveParams.
struct SunAlternateParams {
  uint64_t resolve;          // ResolveParams*: the view's block, as the resolve reads it
  uint64_t was;              // uint*: last frame's two planes of this view (read where `carry`)
  uint64_t now;              // uint*: this frame's
  uint64_t motion;           // uint*: the motion pass's vectors (motion.slang)
  uint64_t prev_depth;       // float*: each pixel's point's depth a frame ago (motion.slang)
  uint64_t prev_visibility;  // uint64_t*: last frame's visibility words
  uint turn;                 // the frames drawn since the history began: the pattern's phase
  uint carry;                // 0: nothing can be carried this frame, and every pixel traces
};

static const uint k_alternate_columns = 32u;           // a word of the mask
static const uint k_alternate_rows = 8u;               // renderer::k_sun_alternate_rows
static const uint k_carry_none = 2u;                   // nothing to carry; else 0 lit, 1 blocked
static const uint k_alternate_no_vector = 0x7c007c00u;  // gfx::k_motion_invalid

// The turn: renderer::sun_alternate_turn, the same expression.
bool sun_alternate_turn(uint2 p, uint n) { return ((p.x + p.y + n) & 1u) == 0u; }

// The pixel's depth slope, reversed-Z a pixel, each axis's smaller one-sided difference: the
// accumulation's (accumulate.slang, `depth_slope`), over the same words.
float alternate_slope(ResolveParams* params, int2 p, float depth) {
  uint64_t* visibility = (uint64_t*)params->visibility;
  const int2 size = int2(params->width, params->height);
  float slope = 0.0;
  for (int axis = 0; axis < 2; ++axis) {
    float least = 3.4e38;
    for (int side = -1; side <= 1; side += 2) {
      const int2 n = p + (axis == 0 ? int2(side, 0) : int2(0, side));
      if (n.x < 0 || n.y < 0 || n.x >= size.x || n.y >= size.y) continue;
      const float d = asfloat(uint(visibility[n.y * size.x + n.x] >> 32));
      if (d > 0.0) least = min(least, abs(d - depth));
    }
    if (least < 3.4e38) slope += least;
  }
  return slope;
}

// What last frame's ray said at the place pixel `p`'s surface stood, or `k_carry_none`.
//
// The place is the pixel nearest where the vector says the point was. On a held view that is the
// pixel itself, whose turn it was. On a moving one the nearest pixel may be one whose turn it was
// not; then its neighbour towards the point's exact place along the axis it lies further off, which
// is of the other colour and at most a pixel away. Without that a pan of an odd number of pixels
// would find no answer anywhere and trace the whole frame.
//
// The place must have asked a ray, must have shown **this pixel's pair** — the instance and the
// cluster — and must have held the depth the motion pass says the point had, within the
// accumulation's own tolerance (accumulate.slang, `depth_holds`). The pair is a finer test than the
// accumulation's instance: a carried bit is the light at one point, not a colour among sixteen.
uint sun_carried(SunAlternateParams* a, ResolveParams* params, int2 p, uint64_t value) {
  const int2 size = int2(params->width, params->height);
  const int row = p.y * size.x + p.x;
  const uint word = ((uint*)a->motion)[row];
  if (word == k_alternate_no_vector) return k_carry_none;
  const float expected = ((float*)a->prev_depth)[row];
  if (expected <= 0.0) return k_carry_none;  // behind last frame's eye, or the sky
  const float2 from = float2(p) - float2(f16tof32(word & 0xffffu), f16tof32(word >> 16));
  int2 place = int2(floor(from + 0.5));
  const float2 off = from - float2(place);
  uint* was = (uint*)a->was;
  const int pitch = (size.x + 31) >> 5;
  uint bit = 0u;
  int at = 0;
  bool asked = false;
  for (int tried = 0; tried < 2 && !asked; ++tried) {
    if (tried == 1) {
      place += abs(off.x) >= abs(off.y) ? int2(off.x < 0.0 ? -1 : 1, 0)
                                        : int2(0, off.y < 0.0 ? -1 : 1);
    }
    if (place.x < 0 || place.y < 0 || place.x >= size.x || place.y >= size.y) continue;
    at = place.y * pitch + (place.x >> 5);
    bit = 1u << (uint(place.x) & 31u);
    asked = (was[at] & bit) != 0u;
  }
  if (!asked) return k_carry_none;
  const uint64_t before = ((uint64_t*)a->prev_visibility)[place.y * size.x + place.x];
  if ((uint(before & 0xffffffffu) >> 8) != (uint(value & 0xffffffffu) >> 8)) return k_carry_none;
  const float slope = alternate_slope(params, p, asfloat(uint(value >> 32)));
  if (abs(asfloat(uint(before >> 32)) - expected) > 0.005 * expected + slope) return k_carry_none;
  return (was[size.y * pitch + at] & bit) != 0u ? 1u : 0u;  // the second plane: blocked
}

groupshared uint g_alternate_asked[8];    // k_alternate_rows: the row's pixels that will trace
groupshared uint g_alternate_blocked[8];  // and those whose carried answer is blocked
groupshared uint g_alternate_list[256];   // the pixels that trace, y << 5 | x in the group
groupshared uint g_alternate_count;

[shader("compute")]
[numthreads(32, 8, 1)]  // k_alternate_columns, k_alternate_rows
void sun_alternate_main(uint3 id : SV_DispatchThreadID, uint3 local : SV_GroupThreadID,
                        uint index : SV_GroupIndex) {
  SunAlternateParams* a = (SunAlternateParams*)g_push.params;
  ResolveParams* params = (ResolveParams*)a->resolve;
  if (index == 0u) g_alternate_count = 0u;
  if (local.x == 0u) {
    g_alternate_asked[local.y] = 0u;
    g_alternate_blocked[local.y] = 0u;
  }
  GroupMemoryBarrierWithGroupSync();
  if (id.x < params->width && id.y < params->height) {
    const uint64_t value = ((uint64_t*)params->visibility)[id.y * params->width + id.x];
    if (value != 0) {  // an empty pixel asks nothing and carries nothing
      uint carried = k_carry_none;
      if (a->carry != 0u && !sun_alternate_turn(id.xy, a->turn)) {
        carried = sun_carried(a, params, int2(id.xy), value);
      }
      if (carried == k_carry_none) {
        uint slot;
        InterlockedAdd(g_alternate_count, 1u, slot);
        g_alternate_list[slot] = (local.y << 5) | local.x;
        InterlockedOr(g_alternate_asked[local.y], 1u << local.x);
      } else if (carried == 1u) {
        InterlockedOr(g_alternate_blocked[local.y], 1u << local.x);
      }
    }
  }
  GroupMemoryBarrierWithGroupSync();
  const uint pitch = (params->width + 31u) >> 5;
  uint* mask = sun_pass_mask(params);
  uint* now = (uint*)a->now;
  // The rows as decided: the carried answers, and every listed pixel's ray taken as asked. By
  // exchange and not by store, since other threads of the group change the same words below.
  if (local.x == 0u && id.y < params->height) {
    const uint at = id.y * pitch + (id.x >> 5);
    uint old;
    InterlockedExchange(mask[at], g_alternate_blocked[local.y], old);
    InterlockedExchange(now[at], g_alternate_asked[local.y], old);
    InterlockedExchange(now[params->height * pitch + at], g_alternate_blocked[local.y], old);
  }
  AllMemoryBarrierWithGroupSync();
  if (index >= g_alternate_count) return;
  // The rays, packed: thread i takes the list's i-th pixel. Nothing of the group waits for them.
  const uint cell = g_alternate_list[index];
  const uint2 p = (id.xy - local.xy) + uint2(cell & 31u, cell >> 5);
  const uint at = p.y * pitch + (p.x >> 5);
  const uint bit = 1u << (p.x & 31u);
  const bool blocked = sun_pass_pixel(params, p);
  uint before;
  if (!g_sun_asked) {
    // It faces away, is the half pass's or is water: no ray, so nothing for the next frame to take.
    InterlockedAnd(now[at], ~bit, before);
    return;
  }
  if (!blocked) return;
  InterlockedOr(mask[at], bit, before);
  InterlockedOr(now[params->height * pitch + at], bit, before);
}
