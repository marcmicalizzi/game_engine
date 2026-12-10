// The engine's own accumulation at native resolution (systems/renderer/src/accumulation_pass.h;
// docs/subsystems/renderer.md, "Sampling over time: the accumulation"; ADR-0064; roadmap R158).
// One thread a pixel between the frame passes and the encode: the frame's linear colour, drawn at
// this frame's sub-pixel offset, is blended into the picture the frames before it accumulated,
// looked up where the motion pass says the pixel's surface was, and written to an image the encode
// reads in the linear image's place.
//
// **What a history is held to** (the page's three guards, in this order):
//   1. *The motion of the nearest surface in the 3x3*: a thin feature's edge pixel takes the
//      feature's motion and not the background's, so the pixel a leaf has just left looks up where
//      the sky behind it was, and not where the leaf was.
//   2. *Whether anything can have been uncovered there*: a tap whose surface was moving last frame
//      as this pixel's is moving now (last frame's motion buffer, within `motion_match` pixels) is
//      this pixel's own, whatever it names: under a held camera, a pan or a sway under the match
//      nothing is uncovered, and the offset alone changes what an edge pixel names every frame.
//      Otherwise *the names*: last frame's visibility buffer says which instance the tap showed,
//      and it counts only if that instance (or the empty sky) is among the instances this frame's
//      3x3 holds. Not "the same instance at the same pixel", which would restart every edge pixel
//      every frame, and those are the pixels that hold nine tenths of the aliasing; and not the
//      names alone, which left a still view of four trees' crowns against a sky 12.6 codes from
//      the reference where the plain mean of the same sixteen frames is 6.0.
//   3. *The colours*: what is left is clipped towards the 3x3's mean, to its mean +/- gamma sigma in
//      YCoCg (Salvi 2016), with gamma wider where the pixel hardly moved, unless the light's
//      witness (R272, `light_follow`) says the light changed over its still surface.
//
// `mean` mode is none of that: the plain running mean of the frames since the last reset at the
// pixel's own place, so that the picture after one cycle of offsets is the mean of the cycle's
// frames, a function of the scene, which a test can hold to a reference.
//
// **The frames are averaged as the display shows them**, not as radiance: each sample goes through
// the display's curve (`display_tone1` and its ceiling: what `display_output` applies before the
// transfer) before it is blended, and the result goes back through the curve's inverse, so the
// encode after this pass shows exactly the blend. A mean of radiance would let one sample past the
// display's white own its pixel (a glint on a leaf among dark ones drew 11 codes brighter than
// the mean of the frames as drawn), and it would not be the supersampled picture, which is a mean
// of what is seen.

#include "../../../domain/gfx/shaders/display.slang"

[[vk::binding(1, 0)]] RWTexture2D<float4> g_storage_images[];

// Mirrors renderer::AccumulateParams (224 bytes).
struct AccumulateParams {
  uint64_t visibility;       // u64[width * height]: this view's region of this frame's buffer
  uint64_t prev_visibility;  // the same region of last frame's
  uint64_t motion;           // u32[width * height]: the motion pass's words for this view
  uint64_t pairs;            // u32[2 * pair_count]: the scene's {instance, cluster} per pair; 0: none
  uint64_t prev_motion;      // u32[width * height]: last frame's motion words for this view
  uint64_t moved;            // gfx::MovedInstance[moved_count] (64 bytes each), sorted by instance
  uint width;
  uint height;
  uint rect_x;  // the view's rectangle of the three images
  uint rect_y;
  uint color;    // storage slot: the frame's linear colour
  uint history;  // storage slot: what the frames before accumulated
  uint output;   // storage slot: what this frame leaves, which the encode reads
  uint flags;
  uint pair_count;
  float weight;       // this frame's share of a pixel whose history holds
  float clip_still;   // gamma of the colour clip for a pixel that did not move
  float clip_moving;  // and for one that moved a pixel or more; 0 or less: no clip
  float knee;         // the display curve's knee (the sky's shoulder; the ceiling with none)
  float ceiling;      // and its ceiling, in the linear image's units: 1 for an SDR picture
  float motion_match; // pixels: a tap whose surface moved within this of the pixel's is its own
  uint moved_count;
  // **Reactive surfaces** (R158 leg 3): a pixel whose colour is not its surface's alone — a water
  // surface's (`k_material_water`): its reflection and what it refracts move as the eye and the
  // waves do, not as the surface — trusts its history less: it is always clipped (`clip_moving`)
  // and takes at least `reactive_weight` of the new frame. The material of the pixel's pair is
  // `materials[cluster_materials[cluster] + instances[instance].material_base]`, as everywhere;
  // `materials` 0 (a scene with no such material) reads nothing.
  uint64_t materials;          // gfx::ResolveMaterial[] (128 bytes, flags at 44)
  uint64_t cluster_materials;  // u32 per cluster
  uint64_t instances;          // gfx::InstanceDesc[] (96 bytes, material_base at 64)
  float reactive_weight;
  uint filter;  // k_filter_*: how a history is read between its texels
  // f32[width * height]: each pixel's point's depth a frame ago (the motion pass's; R194): 0 the
  // sky, -1 behind last frame's camera. 0 address: not kept, no tap is held to a depth.
  uint64_t prev_depth;
  // uint2[fresh_count] {begin, end}, sorted (R194 leg 2): the instance slots this frame's tables wrote
  // since the last frame. A pixel of one is held to its depth alone; a tap whose name this frame's
  // table puts in one names nothing. Read only where the names are (`k_accumulate_names`).
  uint64_t fresh;
  uint64_t census;  // u32[8 + 4 * 64]: a header, then 64 buckets of four counts; 0: none
  uint fresh_count;
  uint pad;
  // **Light that moves over a still surface** (R272; renderer.md, "Light that moves over a still
  // surface"): f32 a pixel of the whole image (`light_stride` wide), this frame's sample as shown,
  // its Y, written by every pixel; and last frame's, read. 0: the witness is off this frame.
  uint64_t light_now;
  uint64_t light_before;
  uint light_stride;
  uint light_follow;   // k_light_*: what a witnessed pixel does to its history
  float light_margin;  // the witness's slack, a share of the brighter of the two
  uint light_pad;
  // **The light's second witness** (R317, `moments_step`): uint2 a pixel of the whole image
  // (`light_stride` wide), read and written by the pixel's own thread. 0: off this frame.
  uint64_t moments;
  float moments_sigma;  // standard deviations a sample must stray
  uint moments_flags;   // k_moments_*
};

static const uint k_moments_read = 1u;      // last frame wrote every pixel's state
static const uint k_moments_settled = 2u;  // the frame's blend is past its running mean

// A pixel's state started again from one sample: its mean and mean square, a count of one.
uint2 moments_reset(float y) {
  return uint2(f32tof16(y) | (f32tof16(y * y) << 16), 1u);
}

// **The second witness: a pixel's own samples over time** (R317; docs/experiments/
// light-in-the-sward.md). R272's witness holds last frame's sample to the least and greatest of this
// frame's 3x3, and a sward's blades' shadows on the soil are stripes a few pixels wide: every 3x3
// holds lit and shaded samples, so a stripe moving over the ground is bracketed and never taken (a
// tenth of the soil whose light halved or doubled in a frame, on G237's meadow). Here each still
// pixel keeps the mean and the mean square of its own samples over time (the offsets' and the
// texture's spread lands in the variance, as in SVGF's temporal moments), and a sample that strays
// from that mean by more than `moments_sigma` deviations and by more than `light_margin` of the
// brighter, **in two frames running and the same way**, is light that changed: the pixel's history
// starts again from this frame's sample and is a running mean until its count reaches the blend's
// length. A thin leaf the offsets hit once a cycle strays once, not twice running, and a pending
// sample is kept out of the moments so the second frame is judged against the light before it.
// State: x the mean and mean square as two halves; y the count (bits 0-7), the pending way (8-9:
// 1 brighter, 2 darker) and the restart's run (bit 10). `share`: this frame's least share of the
// colour while the run lasts; `cut`: the history is not taken.
uint2 moments_step(AccumulateParams* p, uint2 state, float y, out bool cut, out bool run,
                   out float share) {
  cut = false;
  run = false;
  share = 0.0;
  const uint n = state.y & 0xffu;
  if (n == 0u) return moments_reset(y);
  const uint pending = (state.y >> 8) & 3u;
  const bool restarted = ((state.y >> 10) & 1u) != 0u;
  float mean = f16tof32(state.x & 0xffffu);
  float square = f16tof32(state.x >> 16);
  const float spread = sqrt(max(square - mean * mean, 0.0));
  const float apart = y - mean;
  const bool strays = n >= 2u && (p->moments_flags & k_moments_settled) != 0u && abs(apart) > max(p->moments_sigma * spread,
                                                  p->light_margin * max(max(y, mean), 1e-4));
  const uint way = apart > 0.0 ? 1u : 2u;
  if (strays && pending == way) {
    cut = true;
    const uint2 fresh = moments_reset(y);
    return uint2(fresh.x, fresh.y | (1u << 10));
  }
  if (restarted) {
    run = true;
    share = 1.0 / float(n + 1u);
  }
  const uint keep = restarted ? 1u << 10 : 0u;
  if (strays) return uint2(state.x, n | (way << 8) | keep);
  const float a = max(1.0 / float(n + 1u), p->weight);
  mean += (y - mean) * a;
  square += (y * y - square) * a;
  const uint next = min(n + 1u, 255u);
  const bool running = restarted && float(next) * p->weight < 1.0;
  return uint2(f32tof16(mean) | (f32tof16(square) << 16), next | (running ? 1u << 10 : 0u));
}

static const uint k_light_off = 0u;
static const uint k_light_clip = 1u;  // clipped as a moving pixel is (`clip_moving`)
static const uint k_light_cut = 2u;   // the history is not taken: this frame's sample stands

// Whether instance is in one of the sorted runs p->fresh holds (motion.slang's `in_fresh_runs`).
bool fresh_slot(AccumulateParams* p, uint instance) {
  if (p->fresh_count == 0 || instance >= 0xfffffffdu) return false;
  uint2* table = (uint2*)p->fresh;
  uint lo = 0;
  uint hi = p->fresh_count;
  while (lo < hi) {
    const uint mid = (lo + hi) >> 1;
    const uint2 run = table[mid];
    if (instance < run.x) {
      hi = mid;
    } else if (instance >= run.y) {
      lo = mid + 1;
    } else {
      return true;
    }
  }
  return false;
}

static const uint k_filter_bilinear = 0u;
static const uint k_filter_catmull_rom = 1u;

// Whether `instance` is one the host has ever moved (`SceneRenderer::move_instances`): the motion
// pass's table, whose entries are 64 bytes with the instance first. Such an instance can jump
// between two frames, so what it was doing last frame says nothing of where it is now.
bool ever_moved(AccumulateParams* p, uint instance) {
  uint* table = (uint*)p->moved;
  uint lo = 0;
  uint hi = p->moved_count;
  while (lo < hi) {
    const uint mid = (lo + hi) >> 1;
    const uint at = table[mid * 16];
    if (at == instance) return true;
    if (at < instance) {
      lo = mid + 1;
    } else {
      hi = mid;
    }
  }
  return false;
}

static const uint k_accumulate_history = 1u;  // there is a frame before this one to read
static const uint k_accumulate_mean = 2u;     // the running mean at the pixel's own place
static const uint k_accumulate_names = 4u;    // last frame's names can be read through `pairs`
static const uint k_accumulate_trusted = 8u;  // every vector names where its surface was (R194)
// Every terrain level draws what it drew last frame (R317 leg 2; `GpuScene::terrain_still`).
static const uint k_accumulate_terrain_still = 16u;
static const uint k_accumulate_witness_view = 32u;  // `renderer.reconstruction.witness_view`

// **Whether a pixel's surface is still, and if not why** (R272's and R317's witnesses ask only a
// still one; `renderer.reconstruction.witness_view` draws the answer). Still: the same instance as
// last frame at the pixel, on the screen within the match, never moved by the host, and **rigid,
// or a terrain level's tile while every level draws what it drew last frame**. A terrain level is
// drawn through the deformed-vertex pool's terrain stage (`InstanceDesc::terrain`, 1 + its level,
// at byte 88; the stage never runs beside another), so its `deform` word is never the rigid one;
// but its vertices are a function of its level's description alone, and where that is last
// frame's to the byte (the CPU's test, the frame's flag) the pool writes the same positions as
// last frame and the tile is as still as a rigid one. Until R317's second leg every soil pixel of a
// ground drawn as levels (G237's meadow, the forest) was refused here and neither witness asked
// it (docs/experiments/light-in-the-sward.md, "On the meadow").
static const uint k_why_rigid = 0u;    // asked: rigid
static const uint k_why_terrain = 1u;  // asked: a still terrain level's (refused as deformed before)
static const uint k_why_unnamed = 2u;  // no names, the sky, a fresh slot, a pair past the table, no vector
static const uint k_why_deformed = 3u; // deformed, a terrain level's on a frame its levels moved included
static const uint k_why_other = 4u;    // another instance (or none) at the pixel last frame
static const uint k_why_moving = 5u;   // moved past the match, or an instance the host has moved

uint terrain_word(AccumulateParams* p, uint instance) {
  return *(uint*)(p->instances + uint64_t(instance) * 96u + 88u);
}

// The pixel's depth slope (reversed-Z a pixel, x and y): in each axis the smaller of the two
// one-sided differences to a covered neighbour, so a silhouette on one side does not count as the
// surface's own slope (a step is a step on one side only). 0 where no neighbour is covered.
float depth_slope(uint64_t* now, int2 at, int2 size, float depth) {
  float slope = 0.0;
  for (int axis = 0; axis < 2; ++axis) {
    float least = 3.4e38;
    for (int side = -1; side <= 1; side += 2) {
      const int2 n = at + (axis == 0 ? int2(side, 0) : int2(0, side));
      if (n.x < 0 || n.y < 0 || n.x >= size.x || n.y >= size.y) continue;
      const float d = asfloat(uint(now[n.y * size.x + n.x] >> 32));
      if (d > 0.0) least = min(least, abs(d - depth));
    }
    if (least < 3.4e38) slope += least;
  }
  return slope;
}

// **Whether what last frame drew at a tap was the pixel's point** (R194): its depth there against
// the depth the motion pass says the point had (`expected`), within half a percent (the cut and
// the grid between two frames; at 2 % the ground under a box standing 20 cm off it at 16 m passed
// for the box's underside, a streak along its foot) and the surface's own slope over the tap's
// distance from the point's exact place, which is under a pixel in each axis, so the slopes' sum
// bounds it on a plane (`depth_slope`; twice that let the same streak through at 256 x 144, where a
// pixel's slope is fifteen times a 4K one's). The sky is only ever the sky; a point that was behind the camera
// matches nothing. Reversed-Z is a reciprocal distance, so a relative difference of depths is one
// of distances. The form is SVGF's (Schied et al. 2017; its reference implementation in Falcor's
// `SVGFReproject`, read for R194, rejects a history whose depth differs by more than ten times the
// depth's screen derivative, beside a test of normals); the derivative here is one-sided.
bool depth_holds(float was, float expected, float slope) {
  if (expected < 0.0) return false;
  if (expected == 0.0 || was == 0.0) return expected == was;
  return abs(was - expected) <= 0.005 * expected + slope;
}

static const uint k_motion_invalid = 0x7c007c00u;  // gfx::k_motion_invalid
static const uint k_sky = 0xffffffffu;             // the instance of a pixel that holds nothing

struct AccumulatePush {
  uint64_t params;  // AccumulateParams*: this view's block
  // R342's measurement (`renderer.reconstruction.accumulate_head_rows`): the dispatch's first row
  // of pixels, so a view can be drawn as its head of workgroup rows and the rest, each timed as a
  // zone of its own; 0 for the one dispatch a view of every other frame (accumulation_pass.cpp).
  uint first_row;
  uint pad;
};
[[vk::push_constant]] ConstantBuffer<AccumulatePush> g_push;

float3 to_ycocg(float3 c) {
  return float3(0.25 * c.r + 0.5 * c.g + 0.25 * c.b, 0.5 * c.r - 0.5 * c.b,
                -0.25 * c.r + 0.5 * c.g - 0.25 * c.b);
}

float3 from_ycocg(float3 c) {
  return float3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z);
}

// A sample as the display shows it, before the transfer: the curve and its ceiling. Alpha (the
// stand-in sky's mark) is not light and passes through.
float4 shown(AccumulateParams* p, float4 c) {
  const float3 e = max(c.rgb, 0.0);
  return float4(min(float3(display_tone1(e.x, p->knee, p->ceiling),
                           display_tone1(e.y, p->knee, p->ceiling),
                           display_tone1(e.z, p->knee, p->ceiling)),
                    p->ceiling),
                c.a);
}

// The radiance the curve shows as `y`: `display_tone1`'s inverse, the least such value at the
// ceiling, and bounded where the roll-off's inverse runs off (a half holds 65504).
float exposed1(float y, float knee, float ceiling) {
  if (y <= knee || knee >= ceiling) return y;
  const float span = ceiling - knee;
  return min(knee - span * log(max(1.0 - (y - knee) / span, 1e-9)), 65504.0);
}

float4 exposed(AccumulateParams* p, float4 c) {
  return float4(exposed1(c.x, p->knee, p->ceiling), exposed1(c.y, p->knee, p->ceiling),
                exposed1(c.z, p->knee, p->ceiling), c.a);
}

// The instance a visibility word names; the sky for an empty one. A pair past the table (a tail
// that shrank) names nothing this frame holds.
uint instance_of(AccumulateParams* p, uint64_t word) {
  if (word == 0) return k_sky;
  const uint pair = uint(word & 0xffffffffu) >> 8;
  if (p->pairs == 0) return 0;
  if (pair >= p->pair_count) return 0xfffffffeu;
  return ((uint2*)p->pairs)[pair].x;
}

// Whether the surface a visibility word names is a reactive one (above): its material's flags.
bool reactive(AccumulateParams* p, uint64_t word) {
  if (word == 0 || p->materials == 0 || p->pairs == 0) return false;
  const uint pair = uint(word & 0xffffffffu) >> 8;
  if (pair >= p->pair_count) return false;
  const uint2 at = ((uint2*)p->pairs)[pair];
  const uint base = *(uint*)(p->instances + uint64_t(at.x) * 96u + 64u);
  const uint material = ((uint*)p->cluster_materials)[at.y] + base;
  const uint flags = *(uint*)(p->materials + uint64_t(material) * 128u + 44u);
  return (flags & 16u) != 0;  // k_material_water
}

// The witnesses' one test of a still surface (above, `k_why_*`): `own` and `own_packed` are the
// pixel's instance and motion word, `fresh` whether its slot was written since last frame.
uint why_not_still(AccumulateParams* p, int2 local, int2 size, bool names, bool fresh, uint own,
                   uint own_packed) {
  if (!names || fresh || own == k_sky || own >= 0xfffffffdu || own_packed == k_motion_invalid)
    return k_why_unnamed;
  const bool rigid = *(uint*)(p->instances + uint64_t(own) * 96u + 80u) == 0xffffffffu;
  const bool still_level = !rigid && (p->flags & k_accumulate_terrain_still) != 0 &&
                           terrain_word(p, own) != 0u;
  if (!rigid && !still_level) return k_why_deformed;
  const uint64_t last_word = ((uint64_t*)p->prev_visibility)[local.y * size.x + local.x];
  if (instance_of(p, last_word) != own) return k_why_other;
  const float2 own_motion = float2(f16tof32(own_packed & 0xffffu), f16tof32(own_packed >> 16));
  if (dot(own_motion, own_motion) > p->motion_match * p->motion_match ||
      (p->moved_count != 0 && ever_moved(p, own)))
    return k_why_moving;
  return rigid ? k_why_rigid : k_why_terrain;
}

// Catmull-Rom's four weights for a sample `t` past the second of four texels: the cubic through
// the two inner texels with the outer ones setting its slopes (Catmull and Rom 1974). Karis 2014
// names the blur a bilinear history read leaves, "reprojection diffusion"; this is the usual
// answer to it, derived here and not taken from a source read for this row.
float4 catmull_rom_weights(float t) {
  const float t2 = t * t;
  const float t3 = t2 * t;
  return float4(-0.5 * t3 + t2 - 0.5 * t, 1.5 * t3 - 2.5 * t2 + 1.0, -1.5 * t3 + 2.0 * t2 + 0.5 * t,
                0.5 * t3 - 0.5 * t2);
}

// **The sharper read** (R158 leg 3): the history at `base + t` through the 4x4 texels round it,
// Catmull-Rom in both axes, as the display shows them. Only where the four bilinear taps all held
// (the caller's test), so every texel it weighs is of a surface the pixel kept; the outer ring is
// not tested by name, and its weight is at most 0.07 a texel. The result is held between the four
// inner texels' least and greatest, so an edge does not ring. False when a texel is off the view
// or not a number: the bilinear read stands.
bool history_catmull_rom(AccumulateParams* p, int2 corner, int2 size, float2 base, float2 t,
                         out float4 result) {
  result = float4(0.0, 0.0, 0.0, 0.0);
  const int2 first = int2(base) - 1;
  if (first.x < 0 || first.y < 0 || first.x + 3 >= size.x || first.y + 3 >= size.y) return false;
  const float4 wx = catmull_rom_weights(t.x);
  const float4 wy = catmull_rom_weights(t.y);
  float4 lo = float4(65504.0, 65504.0, 65504.0, 65504.0);
  float4 hi = -lo;
  for (int j = 0; j < 4; ++j) {
    float4 row = float4(0.0, 0.0, 0.0, 0.0);
    for (int i = 0; i < 4; ++i) {
      const float4 h = g_storage_images[p->history][corner + first + int2(i, j)];
      if (!all(h == h) || any(abs(h) > 65504.0)) return false;
      const float4 s = shown(p, h);
      row += s * wx[i];
      if (i >= 1 && i <= 2 && j >= 1 && j <= 2) {
        lo = min(lo, s);
        hi = max(hi, s);
      }
    }
    result += row * wy[j];
  }
  result = clamp(result, lo, hi);
  return true;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void accumulate_main(uint3 dispatched : SV_DispatchThreadID) {
  AccumulateParams* p = (AccumulateParams*)g_push.params;
  const uint2 id = uint2(dispatched.x, dispatched.y + g_push.first_row);
  if (id.x >= p->width || id.y >= p->height) return;
  const int2 local = int2(id.xy);
  const int2 size = int2(p->width, p->height);
  const int2 corner = int2(p->rect_x, p->rect_y);
  const int2 at = corner + local;
  const float4 colour = shown(p, g_storage_images[p->color][at]);
  float4 result = colour;
  if ((p->flags & k_accumulate_mean) != 0) {
    if ((p->flags & k_accumulate_history) != 0) {
      const float4 before = shown(p, g_storage_images[p->history][at]);
      result = before + (colour - before) * p->weight;
    }
    g_storage_images[p->output][at] = exposed(p, result);
    return;
  }
  // What this pixel took, for the census (R194 leg 2).
  bool counted_taken = false;
  bool counted_trusted = false;
  bool counted_fresh = false;
  const bool counted_had = (p->flags & k_accumulate_history) != 0;
  bool counted_witnessed = false;
  // This frame's sample at the pixel, for the next frame's witness (R272).
  if (p->light_now != 0) {
    ((float*)p->light_now)[at.y * p->light_stride + at.x] = to_ycocg(colour.rgb).x;
  }
  // The second witness's state (R317): stepped where the pixel is still and kept one, else started
  // again at the store below, so with the witness off nothing here is computed.
  uint2 moment_state = uint2(0u, 0u);
  bool moment_stepped = false;
  bool moment_cut = false;
  bool moment_run = false;
  float moment_share = 0.0;
  float4 view_colour = float4(-1.0, -1.0, -1.0, -1.0);  // the witnesses' view's, when it is on
  if ((p->flags & k_accumulate_history) != 0) {
    // The 3x3 round the pixel: its colours' mean and spread, the nearest surface (reversed-Z, so
    // the largest depth; an empty pixel is the farthest) and the instances it holds.
    uint64_t* now = (uint64_t*)p->visibility;
    const bool names = (p->flags & k_accumulate_names) != 0;
    float3 sum = float3(0.0, 0.0, 0.0);
    float3 sum2 = float3(0.0, 0.0, 0.0);
    float alpha_lo = colour.a;
    float alpha_hi = colour.a;
    float y_lo = 65504.0;  // the 3x3's least and greatest Y, the witness's bracket (R272)
    float y_hi = -65504.0;
    uint held[9];
    float nearest = -1.0;
    int2 nearest_at = local;
    int nearest_k = 4;
    for (int k = 0; k < 9; ++k) {
      const int2 n = clamp(local + int2(k % 3 - 1, k / 3 - 1), int2(0, 0), size - 1);
      const float4 c = k == 4 ? colour : shown(p, g_storage_images[p->color][corner + n]);
      const float3 y = to_ycocg(c.rgb);
      sum += y;
      sum2 += y * y;
      y_lo = min(y_lo, y.x);
      y_hi = max(y_hi, y.x);
      alpha_lo = min(alpha_lo, c.a);
      alpha_hi = max(alpha_hi, c.a);
      const uint64_t word = now[n.y * size.x + n.x];
      held[k] = names ? instance_of(p, word) : (word == 0 ? k_sky : 0u);
      const float depth = asfloat(uint(word >> 32));
      if (depth > nearest) {
        nearest = depth;
        nearest_at = n;
        nearest_k = k;
      }
    }
    // **A pixel at a moving boundary reads its own surface's history** (R194). Where the nearest
    // surface in the 3x3 moves otherwise than the pixel's own (by more than the match: a near post
    // passing over a far wall, an animal over the ground), the nearest surface's vector would look
    // the pixel up where that surface was, and its history there is the other surface's: kept, it
    // is carried on by the pixel's own vector in every frame after, unclipped where the pixel's
    // own surface hardly moves (the far wall), and that is a trail. Such a pixel is looked up by its
    // own vector, held to its own name and depth, and clipped as a moving one.
    const uint own_packed = ((uint*)p->motion)[local.y * size.x + local.x];
    const uint near_packed = ((uint*)p->motion)[nearest_at.y * size.x + nearest_at.x];
    bool boundary = false;
    if (any(nearest_at != local)) {
      if (own_packed != k_motion_invalid && near_packed != k_motion_invalid &&
          own_packed != near_packed) {
        const float2 apart =
            float2(f16tof32(own_packed & 0xffffu), f16tof32(own_packed >> 16)) -
            float2(f16tof32(near_packed & 0xffffu), f16tof32(near_packed >> 16));
        boundary = dot(apart, apart) > p->motion_match * p->motion_match;
      }
    }
    // **And so does every pixel of a frame whose vectors may be wrong** (not `trusted`): a mover of
    // a tail that was placed again has the camera's vectors, the same as the ground it crosses, so
    // no boundary shows, and the nearest surface's vector looks the ground at its trailing edge up
    // where the mover was, a column a frame that stays (a comb of the mover's colour behind it).
    // **Since R194's second leg a layout change costs what it touched**: a frame whose tables only
    // wrote some slots (a tile arrived, left, changed) says which (`fresh`), and only a pixel of an
    // instance new to its slot, or beside one as its nearest surface, takes that frame's distrust;
    // every other pixel keeps its vector, its dilation and its names.
    const bool own_fresh = names && fresh_slot(p, held[4]);
    const bool near_fresh = names && nearest_k != 4 && fresh_slot(p, held[nearest_k]);
    const bool trusted = (p->flags & k_accumulate_trusted) != 0 &&
                         (p->fresh_count == 0 || names) && !own_fresh && !near_fresh;
    counted_trusted = trusted;
    counted_fresh = own_fresh;
    const bool own_only = boundary || !trusted;
    const int2 source = own_only ? local : nearest_at;
    const uint packed = own_only ? own_packed : near_packed;
    const uint64_t source_word = now[source.y * size.x + source.x];
    const float source_depth = asfloat(uint(source_word >> 32));
    const bool depths = p->prev_depth != 0;
    const float expected = depths ? ((float*)p->prev_depth)[source.y * size.x + source.x] : 0.0;
    const float slope = depths ? depth_slope(now, source, size, source_depth) : 0.0;
    const uint own = held[4];
    // **The witness: light that moved over a still surface** (R272). The clip runs only where a
    // surface moved (`clip_still` is 0, for the thin leaves above), so a shadow sweeping a still
    // ground used to follow over the blend's length. Here the pixel's surface is the one it was last
    // frame (the same instance at the pixel), rigid, never moved by the host and still on the
    // screen, and last frame's sample at the pixel lies outside the least and greatest of this
    // frame's nine, by more than the margin: the offsets move a sample by under a pixel, so a still
    // picture's last sample is bracketed by this one's neighbours, and one that is not saw other
    // light. A thin leaf every sample of this frame missed is not witnessed: last frame named it
    // at the pixel, or saw the same ground. The frame's gate (the CPU's) is that something that
    // casts can move: a deformed-vertex pool, or an instance the host has moved.
    bool witnessed = false;
    bool light_mark = false;  // witnessed by its own samples (not only beside one): kept marked
    // The still test, once for both witnesses and the view, and only where one of them reads it.
    const bool moments_asks = p->moments != 0 && (p->moments_flags & k_moments_read) != 0;
    const bool viewed = (p->flags & k_accumulate_witness_view) != 0;
    const uint why = p->light_before != 0 || moments_asks || viewed
                         ? why_not_still(p, local, size, names, own_fresh, own, own_packed)
                         : k_why_unnamed;
    if (p->light_before != 0 && why <= k_why_terrain) {
      // A witnessed sample is kept negated less one (`light_mark`), so last frame's witness is
      // read with its value. **And a pixel beside one witnessed last frame is taken too**: at the
      // frame an edge jumps, the pixels at its new place hold both lights in their 3x3 and are
      // not witnessed, and in the frame after, the edge gone on, nothing changes at them, so they
      // would keep the old light for the blend's length (the case's residual: a tenth of the
      // contrast at a jump of 13 pixels a frame). Their neighbours, deeper in the jump, were.
      float* before = (float*)p->light_before;
      float was = before[at.y * p->light_stride + at.x];
      bool beside = was < 0.0;
      was = beside ? -was - 1.0 : was;
      for (int k = 0; k < 9; ++k) {
        const int2 n = corner + clamp(local + int2(k % 3 - 1, k / 3 - 1), int2(0, 0), size - 1);
        beside = beside || before[n.y * p->light_stride + n.x] < 0.0;
      }
      const float margin = p->light_margin * max(max(was, y_hi), 1e-4);
      light_mark = was < y_lo - margin || was > y_hi + margin;
      witnessed = light_mark || beside;
    }
    if (light_mark) {
      ((float*)p->light_now)[at.y * p->light_stride + at.x] = -to_ycocg(colour.rgb).x - 1.0;
    }
    // **The second witness** (R317): the same pixel's surface as last frame, still on the screen
    // and never moved by the host, rigid or a still terrain level's (a sward's blades are not
    // asked: what trails on them is their own sway, shadows or not; the page); its state stepped.
    if (moments_asks && why <= k_why_terrain) {
      moment_state = moments_step(p, ((uint2*)p->moments)[at.y * p->light_stride + at.x],
                                  to_ycocg(colour.rgb).x, moment_cut, moment_run, moment_share);
      moment_stepped = true;
    }
    counted_witnessed = witnessed || moment_cut;
    // **The witnesses' view** (R317 leg 2, a measurement): a terrain level's pixel drawn as the
    // colour of where the still test stopped, or of what was asked (cyan) and taken (white); every
    // other pixel black. Not the picture: the history it leaves is the view's.
    if (viewed) {
      view_colour = float4(0.0, 0.0, 0.0, 1.0);
      if (names && own != k_sky && own < 0xfffffffdu && terrain_word(p, own) != 0u) {
        const float3 k_why_colour[6] = {float3(0, 1, 1), float3(0, 1, 1), float3(0, 1, 0),
                                        float3(0, 0, 1), float3(1, 1, 0), float3(1, 0, 1)};
        view_colour.rgb = (witnessed || moment_cut) ? float3(1, 1, 1) : k_why_colour[why];
        if (!(p->light_before != 0 || moments_asks)) view_colour.rgb = float3(1, 0, 0);
      }
    }
    if (packed != k_motion_invalid) {
      const float2 motion = float2(f16tof32(packed & 0xffffu), f16tof32(packed >> 16));
      // Where the pixel's centre was, in last frame's picture; its four neighbours there.
      const float2 was = float2(local) - motion;
      const float2 base = floor(was);
      const float2 t = was - base;
      uint64_t* before = (uint64_t*)p->prev_visibility;
      float4 history = float4(0.0, 0.0, 0.0, 0.0);
      float total = 0.0;
      for (int k = 0; k < 4; ++k) {
        const int2 tap = int2(base) + int2(k & 1, k >> 1);
        if (tap.x < 0 || tap.y < 0 || tap.x >= size.x || tap.y >= size.y) continue;
        const float w = ((k & 1) != 0 ? t.x : 1.0 - t.x) * ((k >> 1) != 0 ? t.y : 1.0 - t.y);
        if (w <= 0.0) continue;
        // A tap is this pixel's own if what it showed was moving as this pixel's surface is (a
        // held view, a pan, a crown whose sway is under the match: nothing can have been
        // uncovered), or else if what it showed is among what the 3x3 holds now.
        // Not for an instance the host moves, which may have stood still last frame and be
        // somewhere else in this one: its place is the names' to decide, always.
        const uint moved = ((uint*)p->prev_motion)[tap.y * size.x + tap.x];
        const uint64_t word = before[tap.y * size.x + tap.x];
        uint was_held = names ? instance_of(p, word) : (word == 0 ? k_sky : 0u);
        // A name this frame's table puts in a slot written since is not the one last frame drew.
        if (names && fresh_slot(p, was_held)) was_held = 0xfffffffdu;
        // What last frame drew there against where this pixel's point was (R194): true when no
        // depths are kept, as before them.
        const bool deep = !depths || depth_holds(asfloat(uint(word >> 32)), expected, slope);
        bool known = false;
        if (own_only) {
          // Its own surface only: by name where the names hold, else by depth.
          known = names && !own_fresh ? was_held == own : deep;
        } else {
          // The match proves nothing on a frame whose vectors may be wrong (`trusted`).
          // Nor for a tap that showed an instance whose slot was written since, or a pair past this
          // frame's table (R194 leg 2): a tile that left was as still as the ground it stood on,
          // and its last colour is not the ground's.
          if (trusted && moved != k_motion_invalid && p->motion_match > 0.0 &&
              (was_held < 0xfffffffdu || was_held == k_sky) &&
              (p->moved_count == 0 || (names && !ever_moved(p, was_held)))) {
            const float2 apart = float2(f16tof32(moved & 0xffffu), f16tof32(moved >> 16)) - motion;
            known = dot(apart, apart) <= p->motion_match * p->motion_match;
          }
          // Past the match a tap's surface must be among the 3x3's and at the point's depth:
          // membership alone kept what a mover still beside the pixel left there (R194).
          if (!known && deep) {
            if (names && p->moved_count != 0 && ever_moved(p, was_held)) {
              // A mover's history only where the pixel still shows it: where it stands on the
              // ground its foot and the ground are at one depth, and membership let its last
              // place's colour into the ground beside it, a streak along its path.
              known = was_held == own;
            } else {
              for (int j = 0; j < 9; ++j)
                known = known || held[j] == was_held;
            }
          }
        }
        if (!known) continue;
        const float4 h = g_storage_images[p->history][corner + tap];
        // A value that is not a number (a frame that shaded one) must not be kept for ever.
        if (!all(h == h) || any(h > 65504.0)) continue;
        history += shown(p, h) * w;
        total += w;
      }
      if (total > 1e-3) {
        counted_taken = true;
        history /= total;
        // All four taps held and the read is the sharper one: the bilinear read softens a picture
        // that moves by fractions of a pixel over the blend's length (a slow pan, a sway).
        float4 sharp;
        if (p->filter == k_filter_catmull_rom && total > 0.999 &&
            history_catmull_rom(p, corner, size, base, t, sharp)) {
          history = sharp;
        }
        // A pixel whose surface moved no further than the match is clipped by `clip_still`, which
        // is none by default: its history is its own, and a clip there pulls every thin feature
        // the nine samples of this frame happened to miss back out of the picture. A reactive
        // surface is clipped as a moving one is, whatever it did, and weighs the new frame more.
        const bool shifting = reactive(p, now[local.y * size.x + local.x]);
        // A witnessed pixel (R272) is clipped as a moving one, or takes this frame's sample alone.
        const float gamma = shifting || boundary || witnessed ||
                                    dot(motion, motion) > p->motion_match * p->motion_match
                                ? p->clip_moving
                                : p->clip_still;
        float weight = shifting ? max(p->weight, p->reactive_weight) : p->weight;
        if (witnessed && p->light_follow == k_light_cut) weight = 1.0;
        // The second witness (R317): a restart takes this frame's sample alone, and the frames
        // after it are a running mean until it reaches the blend's weight.
        if (moment_cut) {
          weight = 1.0;
        } else if (moment_run) {
          weight = max(weight, moment_share);
        }
        if (gamma > 0.0) {
          const float3 mean = sum / 9.0;
          const float3 extent = gamma * sqrt(max(sum2 / 9.0 - mean * mean, 0.0)) + 1e-6;
          // Towards the mean until it is inside the box: the clip that keeps the hue.
          const float3 offset = to_ycocg(history.rgb) - mean;
          const float3 over = abs(offset) / extent;
          const float most = max(over.x, max(over.y, over.z));
          if (most > 1.0) history.rgb = from_ycocg(mean + offset / most);
          history.a = clamp(history.a, alpha_lo, alpha_hi);
        }
        result = history + (colour - history) * weight;
      }
    }
  }
  if (view_colour.a >= 0.0) result = float4(view_colour.rgb * p->ceiling, colour.a);
  g_storage_images[p->output][at] = exposed(p, max(result, 0.0));
  if (p->moments != 0) {
    ((uint2*)p->moments)[at.y * p->light_stride + at.x] =
        moment_stepped ? moment_state : moments_reset(to_ycocg(colour.rgb).x);
  }
  // **The census** (R194 leg 2; the frame record's `history_*`; `renderer.reconstruction.census`,
  // off): one add a word a wave. The block is host-visible, so every add crosses the bus: 2.5 ms of
  // the pass at 4K into four words, 5.7 into 64 buckets by workgroup (the forest staging's walk), so
  // it is a measurement's switch; the buckets stay for a device-local block (8 + 4 * bucket words in).
  if (p->census != 0) {
    const uint bucket = 0u;
    uint* counts = (uint*)p->census + 8u + 4u * bucket;
    const uint had = WaveActiveCountBits(counted_had);
    const uint taken = WaveActiveCountBits(counted_taken);
    const uint trusted = WaveActiveCountBits(counted_taken && counted_trusted);
    const uint fresh = WaveActiveCountBits(counted_fresh);
    const uint witnessed_count = WaveActiveCountBits(counted_witnessed);
    if (WaveIsFirstLane()) {
      // The header's word 6: the pixels the light's witness took (R272).
      if (witnessed_count != 0) InterlockedAdd(((uint*)p->census)[6], witnessed_count);
      if (had != 0) InterlockedAdd(counts[0], had);
      if (taken != 0) InterlockedAdd(counts[1], taken);
      if (trusted != 0) InterlockedAdd(counts[2], trusted);
      if (fresh != 0) InterlockedAdd(counts[3], fresh);
    }
  }
}
