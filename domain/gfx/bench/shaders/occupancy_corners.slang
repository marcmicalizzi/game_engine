// **The bounce's read, a level's corners in turn or together** (roadmap R430;
// docs/experiments/gi-cache-read.md, "R430: a level's corners read together"). The reads are the
// resolve's own function (`gi_read_face`, gi_cache.slang) over a table laid out as the cache is,
// so what is measured is the code a frame runs and not a copy of it; the form is the same
// specialization constant (`gfx::k_spec_gi_corners`: 0 in turn, 4, 8), one pipeline a form.
//
// The table is filled on the card by the cache's own insert: a heightfield's cells at 200 mm for
// one face, every one read whole, so a read of it is **one level**; and for another face that level
// and the two above it, of which only the last is read whole, so a read of it is **three levels**.
// Every position is in whole millimetres and every cell's words are a function of its key. Which
// slot of a bucket a key takes, and which key a full bucket turns away, is the fill's race; the
// table is filled once a process and every form reads that one, so the forms must return the same
// words: the smoke run holds that.

#include "occupancy_common.slang"
#define GI_CORNERS_WIDTHS 12  // both widths, which the frame's modules do not hold together
#include "../../shaders/gi_cache.slang"

static const uint k_corners_level = 3u;       // 200 mm cells
static const uint k_corners_pixel_mm = 20u;   // ten pixels a cell
static const uint k_corners_one_face = 2u;    // the face whose read ends at its first level
static const uint k_corners_three_face = 4u;  // the face whose read ends at its third
static const uint k_corners_whole = 511u;     // samples a cell is read whole with
static const uint k_corners_few = 8u;         // and those of a cell that leaves the read to the next
static const uint k_corners_confident = 255u;

uint corners_wave(uint v, uint period, uint height) {
  const uint rise = period / 2u;
  const uint p = v % period;
  return (p < rise ? p : period - p) * height / rise;
}
// The ground's height, in integers alone so that no two pipelines can round it apart.
uint corners_height(uint x, uint z) {
  return corners_wave(x, 9000u, 1200u) + corners_wave(z, 7000u, 900u) +
         corners_wave(x + z, 3200u, 300u);
}

void corners_put(uint64_t cache, uint count, int64_t3 mm, uint level, uint face, uint samples) {
  const int64_t size = gi_cell_mm(level);
  const int64_t3 c = int64_t3(terrain_floor_div(mm.x, size), terrain_floor_div(mm.y, size),
                              terrain_floor_div(mm.z, size));
  const uint64_t h = gi_hash(c, level, face);
  const uint slot = gi_insert(cache, count, 1u, h);
  if (slot == k_gi_no_slot) return;  // a full bucket: the read sees no cell there, in every form
  // Means within a twentieth of one, so no difference between two levels passes for detail
  // (`gi_reveal`) and the levels a read takes are the counts' alone.
  const uint a = mix(uint(h & 0xffffffffULL));
  const uint b = mix(a);
  const uint g = mix(b);
  const float3 mean = 0.95 + 0.1 * float3(unit_float(a), unit_float(b), unit_float(g));
  uint* words = (uint*)(gi_cell_words(cache, count) + uint64_t(slot) * 32u);
  words[6] = (f32tof16(mean.x) & 0xffffu) | (f32tof16(mean.y) << 16);
  words[7] = (f32tof16(mean.z) & 0xffffu) | (samples << 16);
}

// Fills a table the host has cleared: a thread a 200 mm square of the ground, `steps` squares a
// side, each putting the cells of sixteen points of it, 50 mm apart.
[shader("compute")]
[numthreads(128, 1, 1)]
void corners_fill(uint3 id : SV_DispatchThreadID) {
  if (id.x >= g_push.threads) return;
  const uint count = g_push.mask + 1u;
  for (uint i = 0u; i < 16u; ++i) {
    const uint x = (id.x % g_push.steps) * 200u + (i & 3u) * 50u;
    const uint z = (id.x / g_push.steps) * 200u + (i >> 2) * 50u;
    const int64_t3 mm = int64_t3(int64_t(x), int64_t(corners_height(x, z)), int64_t(z));
    corners_put(g_push.data, count, mm, k_corners_level, k_corners_one_face, k_corners_whole);
    corners_put(g_push.data, count, mm, k_corners_level, k_corners_three_face, k_corners_few);
    corners_put(g_push.data, count, mm, k_corners_level + 1u, k_corners_three_face, k_corners_few);
    corners_put(g_push.data, count, mm, k_corners_level + 2u, k_corners_three_face,
                k_corners_whole);
  }
}

// `steps` reads a thread, one after another, each of a view laid somewhere else on the ground: a
// group is 16 x 8 neighbouring pixels in Morton order, so a warp's threads share cells as a
// frame's do. Bit 0 of the word says every read found its light.
uint corners_reads(uint seed, uint tid, uint face) {
  const uint tiles = max(g_push.threads / 128u, 1u);
  const uint across = 1u << ((firstbithigh(tiles) + 1u) / 2u);
  const uint tile = tid / 128u;
  const uint i = tid & 127u;
  const uint2 pixel =
      uint2((tile % across) * 16u + ((i & 1u) | ((i >> 1) & 2u) | ((i >> 2) & 4u) | ((i >> 3) & 8u)),
            (tile / across) * 8u + (((i >> 1) & 1u) | ((i >> 2) & 2u) | ((i >> 3) & 4u)));
  // The view is no taller than it is wide, so one bound keeps both of its sides on the ground.
  const uint span = uint(g_push.extent * 1000.0 + 0.5) - across * 16u * k_corners_pixel_mm;
  uint r = seed;
  bool lit = true;
  uint after = 0u;
  for (uint turn = 0u; turn < g_push.steps; ++turn) {
    const uint h = mix(mix(g_push.salt) + turn + after);
    const uint x = h % span + pixel.x * k_corners_pixel_mm;
    const uint z = mix(h + 1u) % span + pixel.y * k_corners_pixel_mm;
    const int64_t3 mm = int64_t3(int64_t(x), int64_t(corners_height(x, z)), int64_t(z));
    float3 acc;
    const float taken = gi_read_face(g_push.data, g_push.mask + 1u, mm, k_corners_level, 3u, face,
                                     k_corners_confident, true, acc);
    lit = lit && taken > 0.9;
    // Never true, which the compiler cannot know: the next read's place waits for this one's
    // answer, so no two rounds overlap and what overlaps is a level's own corners.
    after |= taken > 2.0 ? 1u : 0u;
    r = fold(r, asuint(acc.x));
    r = fold(r, asuint(acc.y));
    r = fold(r, asuint(acc.z));
    r = fold(r, asuint(taken));
  }
  return (r & ~1u) | (lit ? 1u : 0u);
}

// OCCUPANCY_CAPPED's cap at 12 warps an SM, the traced resolve's own, written out: that macro reads
// a word of the group's array that nothing wrote, which is harmless where words are not compared.
// Here a thread writes its whole slice first, so its word is a function of the push block alone.
void corners_load(uint tid, uint lane, uint face) {
  const uint s = mix(tid ^ g_push.salt);
  const uint per = CAP_WORDS_12 / 128u;
  const uint base = lane * per;
  for (uint i = 0u; i < per; ++i) g_cap12[base + i] = s ^ i;
  if (tid >= g_push.threads) return;
  const uint r = corners_reads(s, tid, face);
  const uint kept = g_cap12[base + (r >> 7) % per];
  ((uint*)g_push.out)[tid] = (fold(r, kept) & ~1u) | (r & 1u);
}

[shader("compute")]
[numthreads(128, 1, 1)]
void corners_one(uint3 id : SV_DispatchThreadID, uint3 gt : SV_GroupThreadID) {
  corners_load(id.x, gt.x, k_corners_one_face);
}

[shader("compute")]
[numthreads(128, 1, 1)]
void corners_three(uint3 id : SV_DispatchThreadID, uint3 gt : SV_GroupThreadID) {
  corners_load(id.x, gt.x, k_corners_three_face);
}
