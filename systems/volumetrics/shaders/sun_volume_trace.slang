// **The rays of the sun's visibility in the air** (roadmap R465; docs/subsystems/volumetrics.md,
// "Shafts under traced shadows"): the tiles of each view's farthest surface, and a bit a cell from
// one shadow ray. Made and dispatched only with `volumetrics.shafts.on`, on a device with ray
// queries, in a frame whose sun is traced and has no maps.
//
// **The ray is the tree's one shadow query** (`shadow_ray_blocked`, visibility_resolve.slang): the
// frame's top-level structure, its caster mask, the alpha masks, the micromaps, the opaque proxy,
// the cross-fade and the solid-by-distance rule, whatever the resolve's own block says of them. It
// leaves from the cell's middle, with no offset (there is no surface to leave), towards the sun's
// middle, and has no far end: the structures hold what the frame's sweep towards the sun holds.

#define RESOLVE_RAY_SHADOWS 1
#define RESOLVE_HALF_PASS 1
#include "../../../domain/gfx/shaders/visibility_resolve.slang"
#include "sun_volume.slang"

// The push constant is the resolve's own (`ResolvePush`, eight bytes): here its address is a
// `SunVolumeParams`, whose `resolve` is the view's block the shadow query reads.

// ---- the farthest surface of each tile ---------------------------------------------------------

groupshared uint g_tile_far;

// A group a tile: each thread walks every sixteenth pixel of it each way, so every pixel is read
// once. Distances are along the pixel's ray, as the apply takes them; a pixel with nothing drawn is
// farther than anything. Positive floats order as their bits do.
[shader("compute")]
[numthreads(16, 16, 1)]
void sun_volume_tiles_main(uint3 group : SV_GroupID, uint3 id : SV_GroupThreadID,
                           uint index : SV_GroupIndex) {
  SunVolumeParams* p = (SunVolumeParams*)g_push.params;
  const SunVolumeView v = p->view[group.z];
  if (index == 0u) g_tile_far = 0u;
  GroupMemoryBarrierWithGroupSync();
  float farthest = 0.0;
  if (v.width != 0u) {
    uint64_t* visibility = (uint64_t*)v.visibility;
    const uint2 first = uint2(group.x * v.tile_w, group.y * v.tile_h);
    const uint2 end = min(first + uint2(v.tile_w, v.tile_h), uint2(v.width, v.height));
    for (uint y = first.y + id.y; y < end.y; y += 16u) {
      for (uint x = first.x + id.x; x < end.x; x += 16u) {
        const float depth = asfloat(uint(visibility[y * v.width + x] >> 32));
        if (depth <= 0.0) {
          farthest = 3.0e38;
          continue;
        }
        const float2 ndc = float2((float(x) + 0.5) / float(v.width) * 2.0 - 1.0,
                                  1.0 - (float(y) + 0.5) / float(v.height) * 2.0);
        const float4 h = mul(v.clip_to_eye, float4(ndc, depth, 1.0));
        farthest = max(farthest, length(h.xyz / h.w));
      }
    }
  }
  InterlockedMax(g_tile_far, asuint(farthest));
  GroupMemoryBarrierWithGroupSync();
  if (index == 0u) {
    ((float*)p->tiles)[group.z * k_sun_tiles + group.y * k_sun_tiles_x + group.x] =
        asfloat(g_tile_far);
  }
}

// ---- the rays ----------------------------------------------------------------------------------

// A whole number of a cell of the world's lattice, for the query's two uses of a pixel: the
// cross-fade's pattern, which then stands still in the world and is the same in a world moved by
// whole 64 m cells (`at` is the index inside one), and a column inside the picture's middle where
// the frame has one, so the solid side columns' rule is never taken (`sun_casters_solid`).
uint2 sun_volume_fade_pixel(ResolveParams* params, uint3 at, uint level) {
  uint h = at.x * 2246822519u ^ at.y * 3266489917u ^ at.z * 668265263u ^ level * 374761393u;
  h = (h ^ (h >> 15)) * 2246822519u;
  h ^= h >> 13;
  const uint columns = params->sun_solid_x1 > params->sun_solid_x0
                           ? params->sun_solid_x1 - params->sun_solid_x0
                           : 65536u;
  return uint2(params->sun_solid_x0 + (h & 0xffffu) % columns, h >> 16);
}

groupshared uint g_blocked_word;
groupshared uint g_known_word;

// A group a word of 32 cells. What a cell keeps and what it asks (volumetrics.md, "Which cells a
// frame asks"): a cell some froxel needs asks when it is its turn or when it has no answer; one
// nothing needs loses its answer at its turn, so nothing held is older than `refresh` frames. With
// `refresh` 1 every turn is every cell's and the words are a function of this frame alone.
[shader("compute")]
[numthreads(32, 1, 1)]
void sun_volume_trace_main(uint3 group : SV_GroupID, uint3 id : SV_GroupThreadID) {
  SunVolumeParams* p = (SunVolumeParams*)g_push.params;
  const uint level = group.z;
  const uint row_words = p->side / 32u;
  if (id.x == 0u) {
    g_blocked_word = 0u;
    g_known_word = 0u;
  }
  GroupMemoryBarrierWithGroupSync();
  // The place in the buffer, and the window's cell that is stored there this frame.
  const uint3 stored =
      uint3((group.x % row_words) * 32u + id.x, group.x / row_words, group.y);
  const uint3 mask = uint3(p->side - 1u, p->side - 1u, p->side / 2u - 1u);
  const uint3 c = (stored - uint3(p->level[level].lo)) & mask;
  uint bit;
  const uint word = sun_volume_word(p, level, c, bit);
  uint2* cells = (uint2*)p->cells;
  const uint2 held = cells[word];
  const bool known = sun_volume_kept(p, level, c) && ((held.y >> bit) & 1u) != 0u;
  const bool turn = sun_volume_turn(p, level, c);
  bool blocked = known && ((held.x >> bit) & 1u) != 0u;
  bool answered = known && !turn;
  if ((turn || !known) && sun_volume_needed(p, level, c)) {
    ResolveParams* params = (ResolveParams*)p->resolve;
    g_fade_pixel = sun_volume_fade_pixel(params, sun_volume_cell_index(p, level, c), level);
    const float3 origin = sun_volume_from_uva(p->axis, sun_volume_centre_uva(p, level, c));
    blocked = shadow_ray_blocked(params, k_shadow_sun, origin, p->sun.xyz, 1e30);
    answered = true;
  }
  if (answered) {
    InterlockedOr(g_known_word, 1u << bit);
    if (blocked) InterlockedOr(g_blocked_word, 1u << bit);
  }
  // Every thread has read the word it shares before the first one writes it.
  AllMemoryBarrierWithGroupSync();
  if (id.x == 0u) cells[word] = uint2(g_blocked_word, g_known_word);
}
