// **The sun's visibility in the air** (roadmap R465; docs/subsystems/volumetrics.md, "Shafts under
// traced shadows"): the block, the storage, the schedule, the question of which cells a frame needs,
// and the read a froxel makes. The CPU's half is systems/volumetrics/sun_volume.h and .cpp, the same
// arithmetic in the same order, name for name; change one and the other in the same commit.
//
// No binding, no push constant and no entry point: the module that asks the rays
// (sun_volume_trace.slang) and the medium's two fills with shafts (medium_shafts.slang, and
// medium_fog_shafts.slang for a scene with a water fog) include it.
//
// Positions are metres from the eye (ADR-0053). `uva` is the volume's order: `a` the world axis the
// slices are across, `u` and `v` the two after it.

#ifndef ENGINE_SUN_VOLUME_SLANG
#define ENGINE_SUN_VOLUME_SLANG

static const uint k_sun_volume_max_levels = 6u;
static const uint k_sun_volume_max_views = 8u;
static const uint k_sun_tiles_x = 20u;
static const uint k_sun_tiles_y = 12u;
static const uint k_sun_tiles = 240u;
static const float k_sun_volume_band = 4.0;

// Mirrors volumetrics::SunVolumeLevel (48 bytes).
struct SunVolumeLevel {
  float3 corner;
  float cell;
  int3 lo;
  float slice;
  int3 shift;
  uint kept;
};

// Mirrors volumetrics::SunVolumeView (144 bytes).
struct SunVolumeView {
  float4 row_x;
  float4 row_y;
  float4 row_w;
  column_major float4x4 clip_to_eye;
  uint64_t visibility;
  uint width;
  uint height;
  uint tile_w;
  uint tile_h;
  float column_x;
  float column_y;
};

// Mirrors volumetrics::SunVolumeParams (1,536 bytes).
struct SunVolumeParams {
  float4 sun;  // xyz towards the sun's middle, w the depth ratio of two froxel slices
  float lean_u;
  float lean_v;
  float sunward;
  uint axis;
  uint side;
  uint levels;
  uint refresh;
  uint turn;
  float reach;
  float near_m;
  uint view_count;
  uint level_words;
  uint64_t cells;    // uint2[]: blocked bits, known bits
  uint64_t tiles;    // float[view_count * k_sun_tiles]
  uint64_t resolve;  // gfx::ResolveParams, read by sun_volume_trace.slang alone
  uint64_t frame;
  SunVolumeLevel level[k_sun_volume_max_levels];
  SunVolumeView view[k_sun_volume_max_views];
};

float3 sun_volume_to_uva(uint axis, float3 x) {
  return axis == 0u ? x.yzx : (axis == 1u ? x.zxy : x);
}
float3 sun_volume_from_uva(uint axis, float3 x) {
  return axis == 0u ? x.zxy : (axis == 1u ? x.yzx : x);
}

float3 sun_volume_centre_uva(SunVolumeParams* p, uint level, uint3 c) {
  const SunVolumeLevel g = p->level[level];
  return float3(g.corner.x + (float(c.x) + 0.5) * g.cell, g.corner.y + (float(c.y) + 0.5) * g.cell,
                g.corner.z + (float(c.z) + 0.5) * g.slice);
}

// The low bits of a window's cell's index in the world's lattice.
uint3 sun_volume_world_index(SunVolumeParams* p, uint level, uint3 c) {
  return uint3(p->level[level].lo) + c;
}

// The cell's index inside its own 64 m cell of the world: what a pattern fixed in the world is keyed
// on, so that a scene and its eye moved by whole cells keep it (ADR-0053). A step divides the 64 m
// by a power of two, so the mask is the steps less one. The quotient is rounded and not cut: a
// device's division may fall just under the whole number, and one step cut to none masks nothing.
uint3 sun_volume_cell_index(SunVolumeParams* p, uint level, uint3 c) {
  const SunVolumeLevel g = p->level[level];
  const uint across = uint(64.0 / g.cell + 0.5) - 1u;
  const uint along = uint(64.0 / g.slice + 0.5) - 1u;
  return sun_volume_world_index(p, level, c) & uint3(across, across, along);
}

uint sun_volume_word(SunVolumeParams* p, uint level, uint3 c, out uint bit) {
  const uint3 w = sun_volume_world_index(p, level, c);
  const uint u = w.x & (p->side - 1u);
  const uint v = w.y & (p->side - 1u);
  const uint a = w.z & (p->side / 2u - 1u);
  bit = u & 31u;
  return level * p->level_words + (a * p->side + v) * (p->side / 32u) + (u >> 5);
}

bool sun_volume_turn(SunVolumeParams* p, uint level, uint3 c) {
  const uint3 w = sun_volume_world_index(p, level, c);
  const uint order =
      ((w.x ^ w.y ^ w.z) & 1u) | (((w.y ^ w.z) & 1u) << 1) | ((w.z & 1u) << 2);
  return ((order + p->turn) & (p->refresh - 1u)) == 0u;
}

bool sun_volume_kept(SunVolumeParams* p, uint level, uint3 c) {
  const SunVolumeLevel g = p->level[level];
  if (g.kept == 0u) return false;
  const int3 was = int3(c) + g.shift;
  const int3 count = int3(int(p->side), int(p->side), int(p->side / 2u));
  return all(was >= int3(0, 0, 0)) && all(was < count);
}

float sun_volume_most(float4 row, float3 middle, float3 half_size) {
  return dot(row.xyz, middle) + row.w + dot(abs(row.xyz), half_size);
}

uint sun_volume_tile(float at, float pixels, float size, uint count) {
  return min(uint(floor(clamp(at, 0.0, 1.0) * pixels / size)), count - 1u);
}

// Whether a box of the air stands in a view's picture and in front of its farthest surface there.
bool sun_volume_view_needs(SunVolumeParams* p, uint index, float3 middle, float3 half_size) {
  const SunVolumeView v = p->view[index];
  if (v.width == 0u) return false;
  const float4 w = v.row_w;
  if (sun_volume_most(w, middle, half_size) < 0.0 ||
      sun_volume_most(w + v.row_x, middle, half_size) < 0.0 ||
      sun_volume_most(w - v.row_x, middle, half_size) < 0.0 ||
      sun_volume_most(w + v.row_y, middle, half_size) < 0.0 ||
      sun_volume_most(w - v.row_y, middle, half_size) < 0.0) {
    return false;
  }
  float2 lo = float2(1.0e30, 1.0e30);
  float2 hi = float2(-1.0e30, -1.0e30);
  for (uint k = 0; k < 8u; ++k) {
    const float4 q = float4(middle.x + ((k & 1u) != 0u ? half_size.x : -half_size.x),
                            middle.y + ((k & 2u) != 0u ? half_size.y : -half_size.y),
                            middle.z + ((k & 4u) != 0u ? half_size.z : -half_size.z), 1.0);
    const float qw = dot(w, q);
    if (qw <= 1.0e-4) return true;  // it reaches behind the eye: its place has no edges
    const float2 at = float2(dot(v.row_x, q), dot(v.row_y, q)) / qw;
    lo = min(lo, at);
    hi = max(hi, at);
  }
  const float width = float(v.width);
  const float height = float(v.height);
  const float tile_w = float(v.tile_w);
  const float tile_h = float(v.tile_h);
  const uint x0 = sun_volume_tile((lo.x - v.column_x) * 0.5 + 0.5, width, tile_w, k_sun_tiles_x);
  const uint x1 = sun_volume_tile((hi.x + v.column_x) * 0.5 + 0.5, width, tile_w, k_sun_tiles_x);
  const uint y0 = sun_volume_tile(0.5 - (hi.y + v.column_y) * 0.5, height, tile_h, k_sun_tiles_y);
  const uint y1 = sun_volume_tile(0.5 - (lo.y - v.column_y) * 0.5, height, tile_h, k_sun_tiles_y);
  if ((x1 - x0 + 1u) * (y1 - y0 + 1u) > 16u) return true;  // a large box near the eye
  float* tiles = (float*)p->tiles;
  float far_m = p->near_m;
  for (uint y = y0; y <= y1; ++y) {
    for (uint x = x0; x <= x1; ++x)
      far_m = max(far_m, tiles[index * k_sun_tiles + y * k_sun_tiles_x + x]);
  }
  const float3 gap = max(abs(middle) - half_size, float3(0.0, 0.0, 0.0));
  return length(gap) <= far_m * p->sun.w;
}

bool sun_volume_needed(SunVolumeParams* p, uint level, uint3 c) {
  const SunVolumeLevel g = p->level[level];
  const float3 at = sun_volume_centre_uva(p, level, c);
  // The points that read the cell lie up to two slices behind it along the sun's line, and within
  // the spline's two cells of that line.
  const float back = -2.0 * g.slice * p->sunward;
  const float3 behind = float3(p->lean_u * back, p->lean_v * back, back);
  const float3 pad = float3(2.0 * g.cell, 2.0 * g.cell, 0.0);
  const float3 lo = at + min(behind, float3(0.0, 0.0, 0.0)) - pad;
  const float3 hi = at + max(behind, float3(0.0, 0.0, 0.0)) + pad;
  // The level answers only between the last one's hand-over and its own reach.
  const float3 off = max(max(lo, -hi), float3(0.0, 0.0, 0.0));
  if (max(off.x, max(off.y, off.z)) > p->reach * g.cell) return false;
  if (level > 0u) {
    const float3 out_to = max(-lo, hi);
    if (max(out_to.x, max(out_to.y, out_to.z)) <
        0.5 * (p->reach - k_sun_volume_band) * g.cell) {
      return false;
    }
  }
  const float3 middle = sun_volume_from_uva(p->axis, (lo + hi) * 0.5);
  const float3 half_size = sun_volume_from_uva(p->axis, (hi - lo) * 0.5);
  for (uint v = 0; v < p->view_count; ++v)
    if (sun_volume_view_needs(p, v, middle, half_size)) return true;
  return false;
}

float4 sun_volume_spline(float t) {
  const float s = 1.0 - t;
  const float t2 = t * t;
  const float s2 = s * s;
  return float4(s2 * s, 4.0 - 6.0 * t2 + 3.0 * t2 * t, 4.0 - 6.0 * s2 + 3.0 * s2 * s, t2 * t) / 6.0;
}

// One level's answer at `x` (uva): lit where no answer is blocked, exactly, and dark where every one
// is, exactly, since the same weights are summed in the same order above and below the line.
float sun_volume_level_lit(SunVolumeParams* p, uint level, float3 x) {
  const SunVolumeLevel g = p->level[level];
  const int side = int(p->side);
  uint2* cells = (uint2*)p->cells;
  // One slice sunward of the point: both slices it lies between are then on the sun's side of it.
  const float q = (x.z - g.corner.z) / g.slice - 0.5 + p->sunward;
  const float q0 = floor(q);
  float blocked = 0.0;
  float known = 0.0;
  for (int k = 0; k < 2; ++k) {
    const int slice = int(q0) + k;
    if (slice < 0 || slice >= side / 2) continue;
    const float slice_weight = k == 0 ? 1.0 - (q - q0) : q - q0;
    const float along = g.corner.z + (float(slice) + 0.5) * g.slice - x.z;
    const float at_u = (x.x + p->lean_u * along - g.corner.x) / g.cell - 0.5;
    const float at_v = (x.y + p->lean_v * along - g.corner.y) / g.cell - 0.5;
    const float u0 = floor(at_u);
    const float v0 = floor(at_v);
    const float4 wu = sun_volume_spline(at_u - u0);
    const float4 wv = sun_volume_spline(at_v - v0);
    for (int j = 0; j < 4; ++j) {
      const int cv = int(v0) - 1 + j;
      if (cv < 0 || cv >= side) continue;
      uint held = 0xffffffffu;  // the word `bits` holds: four neighbours are in one or two
      uint2 bits = uint2(0u, 0u);
      for (int i = 0; i < 4; ++i) {
        const int cu = int(u0) - 1 + i;
        if (cu < 0 || cu >= side) continue;
        uint bit;
        const uint word =
            sun_volume_word(p, level, uint3(uint(cu), uint(cv), uint(slice)), bit);
        if (word != held) {
          held = word;
          bits = cells[word];
        }
        if (((bits.y >> bit) & 1u) == 0u) continue;
        const float weight = slice_weight * wv[j] * wu[i];
        known += weight;
        if (((bits.x >> bit) & 1u) != 0u) blocked += weight;
      }
    }
  }
  return known > 0.0 ? 1.0 - blocked / known : 1.0;
}

bool sun_volume_pick(SunVolumeParams* p, float r, out uint level, out float next) {
  level = 0u;
  next = 0.0;
  for (uint l = 0; l < p->levels; ++l) {
    const float cells = r / p->level[l].cell;
    if (cells >= p->reach) continue;
    level = l;
    next = clamp((cells - (p->reach - k_sun_volume_band)) / k_sun_volume_band, 0.0, 1.0);
    return true;
  }
  return false;
}

// The sun's visibility at `x`, metres from the eye; 1 past the last level's reach.
float sun_volume_lit(SunVolumeParams* p, float3 x) {
  uint level;
  float next;
  const float3 off = abs(x);
  if (!sun_volume_pick(p, max(off.x, max(off.y, off.z)), level, next)) return 1.0;
  const float3 at = sun_volume_to_uva(p->axis, x);
  const float own = sun_volume_level_lit(p, level, at);
  if (next <= 0.0) return own;
  const float other = level + 1u < p->levels ? sun_volume_level_lit(p, level + 1u, at) : 1.0;
  return own + (other - own) * next;
}

#endif  // ENGINE_SUN_VOLUME_SLANG
