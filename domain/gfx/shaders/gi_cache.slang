// **Indirect light: the world-space cache** (docs/subsystems/renderer.md, "Indirect light: the
// world-space cache"; roadmap R69 stage 1). Mirrors domain/gfx/gi_cache.h, which has the layout
// and the rules; this file is the key, the lookup, the insert and the resolve's read. The passes
// that fill it are gi_update.slang's.
//
// No bindings and no entry points: material.slang includes it for the resolve's ambient
// (`scene_ambient`), and gi_update.slang reaches it through the resolve's own source.

#ifndef ENGINE_GI_CACHE_SLANG
#define ENGINE_GI_CACHE_SLANG

#include "scene.slang"

static const uint k_gi_cell_words = 8u;
static const uint k_gi_bucket = 8u;
static const uint k_gi_levels = 9u;
static const int64_t k_gi_cell_min_mm = 25;
static const float k_gi_cell_min_m = 0.025;
static const float k_gi_fixed = 1024.0;  // 2^k_gi_fraction_bits
static const float k_gi_ratio_max = 15.99;
static const uint k_gi_max_samples = 256u;
static const uint k_gi_max_age = 240u;
// gfx::k_gi_history_frames: a cell's history is 256 samples or this many frames' samples, the
// longer.
static const uint k_gi_history_frames = 16u;
// gfx::k_gi_crown_history_frames, gfx::k_gi_stamp_crown (stage 8): a foliage cell remembers this
// many frames, and its stamp's top bit says it is one (the fold has a cell's words and not its
// key's tag). The stamp is the second word's low half since R171's third leg (gfx::gi_stamp_age);
// the high half is the short mean (gfx::gi_memory_fold).
static const uint k_gi_crown_history_frames = 64u;
static const uint k_gi_stamp_crown = 0x8000u;
static const uint k_gi_stamp_frames = 0x7fffu;
// gfx::k_gi_memory_times, k_gi_memory_count_max, k_gi_change_sigmas, k_gi_frame_drop,
// k_gi_cell_changed (R171's third leg).
static const uint k_gi_memory_times = 16u;
// gfx::k_gi_memory_ramp (R171's fourth leg): past today's history the count grows by this share of
// a frame's samples.
static const uint k_gi_memory_ramp = 2u;
static const uint k_gi_memory_count_max = 0xfff0u;
static const float k_gi_change_sigmas = 4.0;
static const uint k_gi_memory_back = 4u;
static const uint k_gi_frame_drop = 0x80000000u;
static const uint k_gi_cell_changed = 0x80000000u;
// gfx::k_gi_follow_sigmas, k_gi_test_samples, k_gi_frame_follow, k_gi_frame_flags,
// k_gi_cell_following (R171's fourth leg).
static const float k_gi_follow_sigmas = 2.5;
static const uint k_gi_test_samples = 64u;
static const uint k_gi_frame_follow = 0x40000000u;
static const uint k_gi_frame_flags = 0xc0000000u;
static const uint k_gi_cell_following = 0x00010000u;
// gfx::gi_round_hash and gfx::gi_half_unbiased (R171's fourth leg): a long mean rounded to the
// half below or above it with the chance its distance from each says, so a long memory's small
// steps are not lost one way and kept the other.
uint gi_round_hash(uint a, uint b, uint c, uint d) {
  uint h = a * 0x9e3779b1u ^ (b + 0x7f4a7c15u);
  h = (h ^ (h >> 16)) * 0x85ebca6bu;
  h ^= c * 0xc2b2ae35u;
  h = (h ^ (h >> 13)) * 0x27d4eb2fu;
  h ^= d * 0x165667b1u;
  return h ^ (h >> 16);
}
uint gi_half_unbiased(float x, float u) {
  if (!(x > 0.0)) return 0u;
  const uint h = f32tof16(min(x, 65504.0)) & 0xffffu;
  const float taken = f16tof32(h);
  if (taken == x || h >= 0x7bffu) return h;
  const uint other = taken > x ? h - 1u : h + 1u;
  const float beyond = f16tof32(other);
  const float t = (x - taken) / (beyond - taken);
  return u < t ? other : h;
}
static const uint k_gi_no_slot = 0xffffffffu;
// gfx::k_gi_dispatch_pitch: the groups a row of a pass's two-dimensional dispatch.
static const uint k_gi_dispatch_pitch = 32768u;

static const uint k_gi_read = 1u;
static const uint k_gi_bounce = 2u;
// gfx::k_gi_show: the resolve's read takes one level whole, the own plus two bits at
// `k_gi_show_shift` (stage 6's diagnostic, `renderer.gi.show_level`).
static const uint k_gi_show = 4u;
static const uint k_gi_show_shift = 6u;
static const uint k_gi_faces = 8u;
static const uint k_gi_young_rays = 16u;
static const uint k_gi_hit_fallback = 32u;
// gfx::k_gi_reveal: a level is taken by what its difference from the next one up shows (stage 6).
static const uint k_gi_reveal = 1u << 23;
// gfx::k_gi_spread (R171): the read's answer against the ladder's last level by the cells'
// measured spreads (`gi_spread_keep`). The evict age's sixth bit until R171.
static const uint k_gi_spread = 1u << 22;
// gfx::k_gi_memory (R171's third leg): a face's cell remembers longer while its light holds still.
// The evict age's fifth bit until then.
static const uint k_gi_memory = 1u << 21;
// gfx::gi_flag_numbers: the samples a cell is read whole at, and the evict age (five bits).
uint gi_confident(uint flags) { return max((flags >> 8) & 0xffu, 1u); }
uint gi_evict_age(uint flags) { return (flags >> 16) & 0x1fu; }
// gfx::gi_pressure_stamp: the high half of a bucket's first word, this frame's low fifteen bits
// with the top bit set (a bucket never stamped never reads as under pressure). The low half is
// the cell's spread (`gi_cell_spread`).
uint gi_pressure_stamp(uint frame) { return (frame & 0x7fffu) | 0x8000u; }
float gi_far_lift(uint flags) { return float(flags >> 24) / 255.0; }

float gi_luminance(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }

// gfx::gi_level: the smallest level whose cell is at least `distance * scale` wide.
uint gi_level(float distance, float scale) {
  const float size = max(distance * scale, k_gi_cell_min_m);
  uint level = 0u;
  while (level + 1u < k_gi_levels && size > k_gi_cell_min_m * float(1u << level)) ++level;
  return level;
}

int64_t gi_cell_mm(uint level) { return k_gi_cell_min_mm << level; }

// gfx::gi_face: the normal's dominant axis and its sign.
uint gi_face(float3 n) {
  const float3 a = abs(n);
  if (a.x >= a.y && a.x >= a.z) return n.x >= 0.0 ? 0u : 1u;
  if (a.y >= a.z) return n.y >= 0.0 ? 2u : 3u;
  return n.z >= 0.0 ? 4u : 5u;
}

// gfx::gi_axis_mm: one axis of a point `from_eye` metres from the frame's eye, in whole millimetres
// of the world. The eye's offset in its cell plus the point's offset from the eye is a float the
// size of the distance from the eye, never of the world; the cell is added in 64-bit integers.
int64_t gi_axis_mm(int eye_cell, float eye_local, float from_eye) {
  precise const float local = eye_local + from_eye;
  precise const float mm = floor(local * 1000.0 + 0.5);
  return int64_t(eye_cell) * 64000 + int64_t(mm);
}

int64_t3 gi_point_mm(FrameEye eye, float3 from_eye) {
  return int64_t3(gi_axis_mm(eye.cell.x, eye.local.x, from_eye.x),
                  gi_axis_mm(eye.cell.y, eye.local.y, from_eye.y),
                  gi_axis_mm(eye.cell.z, eye.local.z, from_eye.z));
}

uint64_t gi_mix(uint64_t h) {
  h ^= h >> 33;
  h *= 0xff51afd7ed558ccdULL;
  h ^= h >> 33;
  h *= 0xc4ceb9fe1a85ec53ULL;
  h ^= h >> 33;
  return h;
}

// gfx::k_gi_face_crown: the face of a foliage sample's cells (stage 7): none of the six. A crown's
// leaves face every way at every depth, so a face in their key splits their samples six ways and
// describes nothing; what a leaf's own facing does to its light is in its prior.
static const uint k_gi_face_crown = 6u;

// gfx::gi_hash. A crown's cells take the tags past the six faces' (9 levels of 6 faces end at 53).
uint64_t gi_hash(int64_t3 c, uint level, uint face) {
  const uint tag = face == k_gi_face_crown ? 54u + level : level * 6u + face;
  uint64_t h = gi_mix(uint64_t(c.x) ^ (uint64_t(tag) << 58));
  h = gi_mix(h ^ uint64_t(c.y));
  return gi_mix(h ^ uint64_t(c.z));
}

uint gi_key_of(uint64_t h) { return uint(h >> 32) | 1u; }
uint gi_bucket_of(uint64_t h, uint count) {
  return uint(h & 0xffffffffULL) & (count - 1u) & ~(k_gi_bucket - 1u);
}

// **The buffer** (gi_cache.h): the 64-byte header, the keys (one u32 a slot, so a bucket's eight
// are one 32-byte block), then the cells (eight words a slot).
static const uint64_t k_gi_header_bytes = 64;
static const uint k_gi_stat_rays = 0u;
static const uint k_gi_stat_samples = 1u;
static const uint k_gi_stat_young = 2u;
static const uint k_gi_stat_dropped = 3u;
static const uint k_gi_stat_cells = 4u;
static const uint k_gi_stat_young_cells = 5u;
static const uint k_gi_stat_evicted = 6u;
static const uint k_gi_stat_expired = 7u;
// The header's ninth word: the frame's young claims on the ray budget; a young candidate whose
// claim comes at or past the half of `ResolveParams::gi_rays` the trickle leaves takes no ray.
static const uint k_gi_ray_count = 8u;
static const uint k_gi_confident = 255u;
static const uint k_gi_young = 8u;
static const uint k_gi_evict_age = 16u;
static const float k_gi_face_blend = 0.6;
static const float k_gi_open_near_m = 1.0;
static const float k_gi_open_far_m = 10.0;

uint64_t gi_keys(uint64_t cache) { return cache + k_gi_header_bytes; }
uint64_t gi_cell_words(uint64_t cache, uint count) {
  return cache + k_gi_header_bytes + uint64_t(count) * 4u;
}

// The slot holding `h`'s key, or k_gi_no_slot: the bucket's eight keys in two 16-byte loads of
// one 32-byte block. The whole bucket is scanned, so a slot the fold freed in the middle of it
// breaks nothing.
uint gi_find(uint64_t cache, uint count, uint64_t h) {
  const uint bucket = gi_bucket_of(h, count);
  const uint key = gi_key_of(h);
  uint4* keys = (uint4*)(gi_keys(cache) + uint64_t(bucket) * 4u);
  const uint4 a = keys[0];
  const uint4 b = keys[1];
  if (a.x == key) return bucket;
  if (a.y == key) return bucket + 1u;
  if (a.z == key) return bucket + 2u;
  if (a.w == key) return bucket + 3u;
  if (b.x == key) return bucket + 4u;
  if (b.y == key) return bucket + 5u;
  if (b.z == key) return bucket + 6u;
  if (b.w == key) return bucket + 7u;
  return k_gi_no_slot;
}

// The slot holding `h`'s key, claiming the bucket's first empty one where none does; k_gi_no_slot
// when the bucket is full of other keys (the sample is dropped, the bucket marked as under
// pressure for the fold, and the read falls back). Two threads inserting one key claim the same
// slot: each tries the empty slots in the same order, and the loser's compare-exchange returns the
// winner's key.
uint gi_insert(uint64_t cache, uint count, uint frame, uint64_t h) {
  const uint found = gi_find(cache, count, h);
  if (found != k_gi_no_slot) return found;
  const uint bucket = gi_bucket_of(h, count);
  const uint key = gi_key_of(h);
  Atomic<uint>* keys = (Atomic<uint>*)gi_keys(cache);
  for (uint i = 0u; i < k_gi_bucket; ++i) {
    const uint previous = keys[bucket + i].compareExchange(0u, key);
    if (previous == 0u || previous == key) return bucket + i;
  }
  // The pressure is the high half of the bucket's first word; the low half is that cell's spread,
  // which only the fold writes, so every writer here keeps the same low half and stores the same
  // high one: the race between them writes one value.
  uint* words = (uint*)gi_cell_words(cache, count);
  const uint first = words[bucket * k_gi_cell_words];
  words[bucket * k_gi_cell_words] = (gi_pressure_stamp(frame) << 16) | (first & 0xffffu);
  Atomic<uint>* header = (Atomic<uint>*)cache;
  header[k_gi_stat_dropped].add(1u);
  return k_gi_no_slot;
}

// A cell's mean ratio, and how many samples it averages (0: nothing yet), from its last two words.
float3 gi_mean_of(uint2 m, out uint samples) {
  samples = m.y >> 16;
  return float3(f16tof32(m.x & 0xffffu), f16tof32(m.x >> 16), f16tof32(m.y & 0xffffu));
}
float3 gi_mean(uint64_t cache, uint count, uint slot, out uint samples) {
  uint2* words = (uint2*)(gi_cell_words(cache, count) + uint64_t(slot) * 32u + 24u);
  return gi_mean_of(words[0], samples);
}

// A cell's measured spread (gfx::gi_spread_fold, R171): a sample's variance in luminance as the
// cell's count sees it, the low half of its first word.
float gi_cell_spread(uint64_t cache, uint count, uint slot) {
  uint* words = (uint*)(gi_cell_words(cache, count) + uint64_t(slot) * 32u);
  return f16tof32(words[0] & 0xffffu);
}

// The samples a cell averages, 0 for no cell.
uint gi_samples(uint64_t cache, uint count, uint slot) {
  if (slot == k_gi_no_slot) return 0u;
  uint* words = (uint*)(gi_cell_words(cache, count) + uint64_t(slot) * 32u);
  return words[7] >> 16;
}

// **Stage 5: the ladder** (gfx::k_gi_ladder; renderer.md, "Indirect light", "Stage 5"). Every
// sample is added to its surface's own level and the three coarser, and every read walks the same
// four, finest first. A surface's cells are a quarter as many a level up, so a cell `l` levels up
// takes about 4^l times the samples of the own cell: the last of the four about 700 in the one
// frame a surface is first seen at 3840x2160, where its own cell takes 11. So there is a level
// whose mean is already quiet on the first frame, and the read shows that one and sharpens below
// it as the finer cells fill, in place of showing a fine cell's first samples.
static const uint k_gi_ladder = 4u;
// A walk stops once this share or less is left to the coarser levels (gfx::k_gi_read_stop): a
// converged neighbourhood reads one level's eight cells.
static const float k_gi_read_stop = 1.0 / 32.0;
// **Stage 6: what a difference between two levels shows** (gfx::gi_reveal, the same arithmetic;
// renderer.md, "Indirect light", "Stage 6"): the share a level of mean `m` over `n` samples takes
// of a read whose next level up has mean `m_up` over `n_up`, by their difference alone. A sample's
// variance is taken as `k_gi_sample_cv2` times the square of the larger mean; the difference's
// square less what that noise explains of it is the detail between the two levels, and the share
// is that detail over itself plus the finer mean's own noise — the shrinkage weight of a noisy
// mean towards a prior of known spread, the spread estimated by its positive part. Nothing where
// the levels agree within their noise; and where it is something, the noise the level adds to the
// read is under the difference it shows.
static const float k_gi_sample_cv2 = 2.0;
float gi_reveal(float m, float n, float m_up, float n_up) {
  const float top = max(m, m_up);
  const float s2 = k_gi_sample_cv2 * top * top;
  const float d = m - m_up;
  const float d2 = max(d * d - s2 * (1.0 / n + 1.0 / n_up), 0.0);
  const float den = d2 + s2 / n;
  return den > 0.0 ? d2 / den : 0.0;
}
// **R171: the read by its cells' measured spread** (gfx::gi_spread_keep, the same arithmetic;
// renderer.md, "Indirect light", "R171: the grain on a plain wall"): the share the walk's answer
// (variance `var_r`, measured) keeps against the ladder's last level (`var_u`): the detail at the
// own level's scale plus the last level's own noise, over that plus the answer's noise. All of it
// where nothing is measured.
float gi_spread_keep(float detail, float var_r, float var_u) {
  const float prior = detail + var_u;
  const float den = prior + var_r;
  return den > 0.0 ? prior / den : 1.0;
}
// Below this much confidence in all the levels together the read leans on the caller's prior (the
// harmonics for a pixel, the bounded fallback for a bounce's hit), in proportion
// (gfx::k_gi_read_floor): a surface whose coarsest cell holds a handful of samples is not shown
// their mean whole.
static const float k_gi_read_floor = 1.0 / 16.0;
// The shares a level's cells must hold between them for its mean to be taken by its samples
// alone: an eighth, the least trilinear weight of the cell a point is in (gfx::k_gi_read_cover is
// its inverse).
static const float k_gi_read_cover = 8.0;

// One level's read round a point (gfx::GiLevelRead): over the eight cells round it on `face`, with
// each cell's share `s` its trilinear weight times its confidence `min(samples / confident, 1)`:
// the shares times the cells' means, the shares, the shares squared, and the shares squared over
// the cells' samples. The level's mean is `sum / confidence`, and `square / spread` is **the
// samples a cell of that mean holds** — the cells' counts averaged as the mean's variance weighs
// them (harmonically, by the shares squared): a cell's own count at its centre, and between eight
// cells of eleven samples, eleven. The level takes that count over `confident` of the read, at
// most all, so a level sharpens at one rate everywhere and its noise is never more than a mean of
// `confident` samples' (it is less wherever several cells share the point). A cell enters every
// sum continuously from its first sample, so nothing steps when a cell appears; a corner the
// surface never passes through (the layer above a floor) has no cell and counts for nothing, where
// counting it as unknown would send half of every floor's read to the coarser level for good.
struct GiLevelRead {
  float3 sum;
  float confidence;
  float square;
  float spread;
  float weight;  // the trilinear weights of the cells that hold a sample (stage 6's cover)
  float noise;   // R171: the shares squared times each cell's measured spread over its samples
  // R171: the cells as a population, by their shares: the shares, and the shares times the
  // luminances, their squares and the means' variances.
  float cells;
  float lum;
  float lum2;
  float cell_noise;
};

// gfx::gi_spread_detail: the detail at the own level's scale about the last level's mean `u`,
// pooled over the own level's cells; negative where it has none.
float gi_spread_detail(GiLevelRead own, float u, float var_u) {
  if (!(own.cells > 0.0)) return -1.0;
  const float about = (own.lum2 - 2.0 * u * own.lum + own.cells * u * u) / own.cells;
  return max(about - own.cell_noise / own.cells - var_u, 0.0);
}

#ifdef TERRAIN_PARTS_OUT
// **R224's count: what a pixel's read does** (gfx::k_resolve_diagnose_read_count, gfx::GiReadCount;
// docs/experiments/gi-cache-read.md, "R224: a pixel's read counted"). A measurement, a wrong
// picture by design, compiled only in the module that defines TERRAIN_PARTS_OUT as the resolve's
// diagnose word (visibility_resolve_rt_terrain_stochastic_parts.slang), whose other codes take the
// layered ground's parts out (terrain_material.slang). With bit 30 and all three bits of the
// code's field set, the walk below adds up what it did and `fs_resolve` returns the sums as the
// pixel's codes where it would have shaded on: one 24-bit word, red its low byte. The shifts and
// the caps are the C++ side's (gi_cache.h); a sum past its cap is written as the cap.
static const uint k_gi_count_word = 1074659328u;  // bit 30, and 7 at bits 17 to 19
static const uint k_gi_count_hits_shift = 7u;
static const uint k_gi_count_first_shift = 14u;
static const uint k_gi_count_second_shift = 17u;
static const uint k_gi_count_empty_shift = 20u;
static const uint k_gi_count_probes_cap = 127u;
static const uint k_gi_count_levels_cap = 7u;
static const uint k_gi_count_empty_cap = 15u;
static uint g_gi_count_faces = 0u;
static uint g_gi_count_probes = 0u;  // buckets looked up
static uint g_gi_count_hits = 0u;    // of those, the ones that held the cell's key
static uint g_gi_count_first = 0u;   // levels read on the first face, one after another
static uint g_gi_count_second = 0u;  // and on the second, where the normal is near a face's edge
static uint g_gi_count_empty = 0u;   // levels of either face where no probe hit
bool gi_counting() { return (TERRAIN_PARTS_OUT & k_gi_count_word) == k_gi_count_word; }
float4 gi_count_codes() {
  const uint word =
      min(g_gi_count_probes, k_gi_count_probes_cap) |
      (min(g_gi_count_hits, k_gi_count_probes_cap) << k_gi_count_hits_shift) |
      (min(g_gi_count_first, k_gi_count_levels_cap) << k_gi_count_first_shift) |
      (min(g_gi_count_second, k_gi_count_levels_cap) << k_gi_count_second_shift) |
      (min(g_gi_count_empty, k_gi_count_empty_cap) << k_gi_count_empty_shift);
  return float4(float(word & 255u) / 255.0, float((word >> 8) & 255u) / 255.0,
                float((word >> 16) & 255u) / 255.0, 1.0);
}
#endif

// **R430: a level's corners read together** (gfx::k_spec_gi_corners, `renderer.gi.corners`;
// docs/experiments/gi-cache-read.md, "R430: a level's corners read together"). The loop of
// `gi_read_level` asks for a corner's keys, leaves the turn where the key is absent, reads the
// cell, and only then asks for the next corner's keys: as written, up to sixteen waits a level. The
// corners do not depend on each other, so the forms below ask for 4 or for all 8 corners' key
// blocks first, then for their cells, with no branch between, and hand the held words to **the
// same loop**: only the loads move. 0 is the loop's own reads, and the rest is under tests of this
// constant, which the driver should fold away (the page says how that is checked).
// The measurement module that counts the read (R224) always counts form 0, so its probes and hits
// mean the same at every setting.
#ifdef TERRAIN_PARTS_OUT
static const uint k_gi_corners = 0u;
#else
[vk::constant_id(430)] const uint k_gi_corners = 0u;  // gfx::k_spec_gi_corners
#endif
// The widths whose text a module holds, added: 4, 8, or 12 for both. A width costs every module that
// reads the cache its text whatever the constant says (both, in the largest, were 4.8 MB of SPIR-V),
// so the frame's modules hold one, gfx::k_gi_corners_width, and the bench's module, which chooses
// between them, both. A module asked for a width it does not hold would read no cell at all;
// `renderer.gi.corners` offers no other.
#ifndef GI_CORNERS_WIDTHS
#define GI_CORNERS_WIDTHS 4
#endif

// Four corners' key blocks, with the key and the bucket each was asked for.
struct GiKeyBlocks {
  uint4 lo[4];  // a bucket's first four keys
  uint4 hi[4];  // and its last four
  uint key[4];
  uint bucket[4];
};
// The key blocks of corners `first` to `first + 3`: four hashes, then eight loads.
GiKeyBlocks gi_key_blocks(uint64_t cache, uint count, int64_t3 base, uint l, uint face,
                          uint first) {
  GiKeyBlocks out;
  [ForceUnroll]
  for (int i = 0; i < 4; ++i) {
    const uint corner = first + uint(i);
    const int64_t3 o = int64_t3(corner & 1u, (corner >> 1) & 1u, (corner >> 2) & 1u);
    const uint64_t h = gi_hash(base + o, l, face);
    out.key[i] = gi_key_of(h);
    out.bucket[i] = gi_bucket_of(h, count);
  }
  [ForceUnroll]
  for (int i = 0; i < 4; ++i) {
    uint4* keys = (uint4*)(gi_keys(cache) + uint64_t(out.bucket[i]) * 4u);
    out.lo[i] = keys[0];
    out.hi[i] = keys[1];
  }
  return out;
}

// `gi_find`'s answer from a held block, by selects and no branch: the first slot that holds the
// key, or k_gi_no_slot.
uint gi_slot_in(uint4 lo, uint4 hi, uint key, uint bucket) {
  const uint4 key4 = uint4(key);
  const uint4 none = uint4(k_gi_no_slot);
  const uint4 a = select(lo == key4, bucket + uint4(0u, 1u, 2u, 3u), none);
  const uint4 b = select(hi == key4, bucket + uint4(4u, 5u, 6u, 7u), none);
  // A slot is under k_gi_no_slot, the largest word there is, so the least is the first found.
  return min(min(min(a.x, a.y), min(a.z, a.w)), min(min(b.x, b.y), min(b.z, b.w)));
}

// Four corners' cells: each one's last two words (`gi_mean_of`), two corners a vector, with the
// count 0 where the corner has no cell, and the slots they were read from. A corner with no cell
// reads its bucket's first cell, an address that is always the cache's, and its answer is dropped.
struct GiFourCells {
  uint4 a;  // corners 0 (xy) and 1 (zw)
  uint4 b;  // corners 2 and 3
  uint4 slots;
};
GiFourCells gi_four_cells(uint64_t cache, uint count, GiKeyBlocks blocks) {
  uint slot[4];
  uint keep[4];
  [ForceUnroll]
  for (int i = 0; i < 4; ++i) {
    const uint found = gi_slot_in(blocks.lo[i], blocks.hi[i], blocks.key[i], blocks.bucket[i]);
    // Every bit where there is a cell and none where there is not. The bucket is a multiple of
    // eight, and a slot found is one of its eight.
    keep[i] = uint(found != k_gi_no_slot) * 0xffffffffu;
    slot[i] = blocks.bucket[i] | (found & keep[i]);
  }
  const uint64_t cells = gi_cell_words(cache, count);
  uint2 words[4];
  [ForceUnroll]
  for (int i = 0; i < 4; ++i) {
    words[i] = ((uint2*)(cells + uint64_t(slot[i]) * 32u + 24u))[0];
  }
  GiFourCells out;
  out.a = uint4(words[0].x, words[0].y & keep[0], words[1].x, words[1].y & keep[1]);
  out.b = uint4(words[2].x, words[2].y & keep[2], words[3].x, words[3].y & keep[3]);
  out.slots = uint4(slot[0], slot[1], slot[2], slot[3]);
  return out;
}
// Their first words, the spread's (`gi_cell_spread`): asked for only by a measured read.
uint4 gi_four_first_words(uint64_t cache, uint count, uint4 slots) {
  const uint64_t cells = gi_cell_words(cache, count);
  return uint4(((uint*)(cells + uint64_t(slots.x) * 32u))[0],
               ((uint*)(cells + uint64_t(slots.y) * 32u))[0],
               ((uint*)(cells + uint64_t(slots.z) * 32u))[0],
               ((uint*)(cells + uint64_t(slots.w) * 32u))[0]);
}

// What the summing loop takes the held corners from: under form 8 the level's eight, under form 4
// the four of the turn's half in the first half's place.
struct GiHeld {
  uint4 a0;
  uint4 b0;
  uint4 a1;
  uint4 b1;
  uint4 first0;
  uint4 first1;
};
#if (GI_CORNERS_WIDTHS & 4) != 0
GiHeld gi_hold_four(uint64_t cache, uint count, int64_t3 base, uint l, uint face, uint first,
                    bool measured) {
  GiHeld out = (GiHeld)0;
  const GiFourCells c =
      gi_four_cells(cache, count, gi_key_blocks(cache, count, base, l, face, first));
  out.a0 = c.a;
  out.b0 = c.b;
  if (measured) out.first0 = gi_four_first_words(cache, count, c.slots);
  return out;
}
#endif
#if (GI_CORNERS_WIDTHS & 8) != 0
GiHeld gi_hold_eight(uint64_t cache, uint count, int64_t3 base, uint l, uint face, bool measured) {
  GiHeld out = (GiHeld)0;
  // Every key block is asked for before the first of them is looked at.
  const GiKeyBlocks near = gi_key_blocks(cache, count, base, l, face, 0u);
  const GiKeyBlocks far = gi_key_blocks(cache, count, base, l, face, 4u);
  const GiFourCells c0 = gi_four_cells(cache, count, near);
  const GiFourCells c1 = gi_four_cells(cache, count, far);
  out.a0 = c0.a;
  out.b0 = c0.b;
  out.a1 = c1.a;
  out.b1 = c1.b;
  if (measured) {
    out.first0 = gi_four_first_words(cache, count, c0.slots);
    out.first1 = gi_four_first_words(cache, count, c1.slots);
  }
  return out;
}
#endif
// One corner's words out of the held ones, by selects and never by an index into an array: an index
// the driver does not see as a constant (the loop left rolled) puts the array in local memory.
uint2 gi_held_mean(GiHeld held, uint corner) {
  const bool4 upper = bool4(k_gi_corners == 8u && (corner & 4u) != 0u);
  const uint4 a = select(upper, held.a1, held.a0);
  const uint4 b = select(upper, held.b1, held.b0);
  const uint4 pair = select(bool4((corner & 2u) != 0u), b, a);
  return select(bool2((corner & 1u) != 0u), pair.zw, pair.xy);
}
uint gi_held_first(GiHeld held, uint corner) {
  const bool4 upper = bool4(k_gi_corners == 8u && (corner & 4u) != 0u);
  const uint4 four = select(upper, held.first1, held.first0);
  const uint2 pair = select(bool2((corner & 2u) != 0u), four.zw, four.xy);
  return (corner & 1u) != 0u ? pair.y : pair.x;
}

GiLevelRead gi_read_level(uint64_t cache, uint count, int64_t3 mm, uint l, uint face,
                          uint confident, bool measured = false) {
  GiLevelRead out;
  out.sum = float3(0.0);
  out.confidence = 0.0;
  out.square = 0.0;
  out.spread = 0.0;
  out.weight = 0.0;
  out.noise = 0.0;
  out.cells = 0.0;
  out.lum = 0.0;
  out.lum2 = 0.0;
  out.cell_noise = 0.0;
  const int64_t size = gi_cell_mm(l);
  const int64_t3 shifted = mm - int64_t3(size / 2);
  const int64_t3 base = int64_t3(terrain_floor_div(shifted.x, size),
                                 terrain_floor_div(shifted.y, size),
                                 terrain_floor_div(shifted.z, size));
  const float3 f = float3(shifted - base * size) / float(size);
#ifdef TERRAIN_PARTS_OUT
  const uint gi_count_hits_before = g_gi_count_hits;  // R224
#endif
  GiHeld held = (GiHeld)0;  // R430: the corners read together, under forms 4 and 8
#if (GI_CORNERS_WIDTHS & 8) != 0
  if (k_gi_corners == 8u) held = gi_hold_eight(cache, count, base, l, face, measured);
#endif
  for (uint corner = 0u; corner < 8u; ++corner) {
#if (GI_CORNERS_WIDTHS & 4) != 0
    if (k_gi_corners == 4u && (corner & 3u) == 0u)
      held = gi_hold_four(cache, count, base, l, face, corner, measured);
#endif
    const int64_t3 o = int64_t3(corner & 1u, (corner >> 1) & 1u, (corner >> 2) & 1u);
    const float3 w3 = lerp(1.0 - f, f, float3(o));
    const float w = w3.x * w3.y * w3.z;
    if (w <= 0.0) continue;
    uint slot = k_gi_no_slot;
    uint samples;
    float3 mean;
    if (k_gi_corners == 0u) {
      slot = gi_find(cache, count, gi_hash(base + o, l, face));
#ifdef TERRAIN_PARTS_OUT
      if (gi_counting()) {  // R224: a probe, and whether it found its key
        ++g_gi_count_probes;
        if (slot != k_gi_no_slot) ++g_gi_count_hits;
      }
#endif
      if (slot == k_gi_no_slot) continue;
      mean = gi_mean(cache, count, slot, samples);
    } else {
      mean = gi_mean_of(gi_held_mean(held, corner), samples);  // no cell: no samples
    }
    if (samples == 0u) continue;
    const float c = w * min(float(samples) / float(confident), 1.0);
    out.sum += mean * c;
    out.confidence += c;
    out.square += c * c;
    out.spread += c * c / float(samples);
    out.weight += w;
    // The spread is the cell's first word, in the 32-byte block its mean was read from.
    if (measured) {
      float spread;
      if (k_gi_corners == 0u) {
        spread = gi_cell_spread(cache, count, slot);
      } else {
        spread = f16tof32(gi_held_first(held, corner) & 0xffffu);
      }
      const float variance = spread / float(samples);
      const float y = gi_luminance(mean);
      out.noise += c * c * variance;
      out.cells += c;
      out.lum += c * y;
      out.lum2 += c * y * y;
      out.cell_noise += c * variance;
    }
  }
#ifdef TERRAIN_PARTS_OUT
  if (gi_counting()) {  // R224: a level of the face being walked, and whether every probe missed
    if (g_gi_count_faces > 1u) {
      ++g_gi_count_second;
    } else {
      ++g_gi_count_first;
    }
    if (g_gi_count_hits == gi_count_hits_before) ++g_gi_count_empty;
  }
#endif
  return out;
}

// **The walk up the ladder** (gfx::gi_blend_levels, the same arithmetic): finest first, each level
// takes its share — the samples a cell of its mean holds over `confident`, at most all — of what the finer
// ones left and passes the rest up; the walk ends when `k_gi_read_stop` or less is left. So what a
// level adds to the read never carries more noise than a mean of `confident` samples would, however
// few its cells hold: with m samples a cell it takes m / confident of the read, and its noise is
// at most a sample's spread times sqrt(m) / confident. `acc` is what the levels took times their
// means and the return what they took in all, 0 to 1: the caller divides, and leans on its prior
// below `k_gi_read_floor`. Every term is continuous in every cell's sample count, so neither a
// cell's first samples nor a level's hand-over steps in time; in space each level is trilinear, so
// it does not step between cells either.
//
// **Stage 6** (`reveal`, `k_gi_reveal`): a level its count does not read whole waits for the next
// one up, and takes what their difference shows (`gi_reveal`) where that is more than its count
// gives it — by the weight of the cells that are there where they hold under an eighth of it, so a
// far corner's mean is not shown as the point's. No level is read that the count's walk did not
// read: a level that is not whole always sent the walk on to the next.
//
// **R171** (`measured`, `k_gi_spread`): the walk's answer, whatever levels it took, is compared
// with the ladder's last level by the cells' measured spreads (`gi_spread_keep`) and leans on that
// level wherever the two agree within their noise, by the last level's own count's share. The
// last level is read here only if the walk stopped before it: a converged neighbourhood pays one
// level's eight lookups more.
float gi_read_face(uint64_t cache, uint count, int64_t3 mm, uint level, uint levels, uint face,
                   uint confident, bool reveal, out float3 acc, bool measured = false) {
  acc = float3(0.0);
#ifdef TERRAIN_PARTS_OUT
  if (gi_counting()) ++g_gi_count_faces;  // R224
#endif
  float remaining = 1.0;
  float variance = 0.0;  // R171: the answer's variance times its share squared
  const uint last = min(level + levels, k_gi_levels);
  GiLevelRead held;
  held.sum = float3(0.0);
  held.confidence = 0.0;
  held.square = 0.0;
  held.spread = 0.0;
  held.weight = 0.0;
  held.noise = 0.0;
  held.cells = 0.0;
  held.lum = 0.0;
  held.lum2 = 0.0;
  held.cell_noise = 0.0;
  bool have = false;
  GiLevelRead top = held;
  GiLevelRead own = held;
  bool top_read = false;
  for (uint l = level; l < last; ++l) {
    const GiLevelRead r = gi_read_level(cache, count, mm, l, face, confident, measured);
    if (l == level) own = r;
    if (l + 1u == last) {
      top = r;
      top_read = true;
    }
    if (!(r.confidence > 1e-6)) continue;
    if (have) {
      // The level below, now that the one above it is known: its share by its count, or — where
      // the two differ by more than their samples' noise explains — by what the difference shows.
      const float shown = gi_reveal(gi_luminance(held.sum) / held.confidence,
                                    held.square / held.spread,
                                    gi_luminance(r.sum) / r.confidence, r.square / r.spread) *
                          min(k_gi_read_cover * held.weight, 1.0);
      const float take = max(min(held.square / (held.spread * float(confident)), 1.0) *
                                 min(k_gi_read_cover * held.confidence, 1.0),
                             shown);
      const float share = remaining * take / held.confidence;
      acc += share * held.sum;
      variance += share * share * held.noise;
      remaining *= 1.0 - take;
      have = false;
      if (remaining <= k_gi_read_stop) break;
    }
    // The samples a cell of the level's mean holds over `confident`, and — where the cells that are there
    // hold under an eighth of the weight between them, which a point's own cell alone holds once
    // it is read whole — that share of it: a mean extrapolated from a far corner is not taken
    // whole, so the point's own cell arriving beside it is no step.
    const float take = min(r.square / (r.spread * float(confident)), 1.0) *
                       min(k_gi_read_cover * r.confidence, 1.0);
    // A level that takes all that is left by its own count needs no look at the one above it.
    // Nor does one after which the count's walk would stop: the reveal reads no level the count's
    // walk does not.
    if (!reveal || remaining * (1.0 - take) <= k_gi_read_stop) {
      const float share = remaining * take / r.confidence;
      acc += share * r.sum;
      variance += share * share * r.noise;
      remaining *= 1.0 - take;
      if (remaining <= k_gi_read_stop) break;
      continue;
    }
    held = r;
    have = true;
  }
  if (have) {
    const float take = min(held.square / (held.spread * float(confident)), 1.0) *
                       min(k_gi_read_cover * held.confidence, 1.0);
    const float share = remaining * take / held.confidence;
    acc += share * held.sum;
    variance += share * share * held.noise;
    remaining *= 1.0 - take;
  }
  const float taken = 1.0 - remaining;
  if (measured && last > level + 1u && taken > 0.0) {
    if (!top_read) top = gi_read_level(cache, count, mm, last - 1u, face, confident, true);
    if (top.confidence > 1e-6) {
      const float u = gi_luminance(top.sum) / top.confidence;
      const float var_u = top.noise / (top.confidence * top.confidence);
      const float detail = gi_spread_detail(own, u, var_u);
      const float keep =
          detail < 0.0 ? 1.0 : gi_spread_keep(detail, variance / (taken * taken), var_u);
      const float lean = (1.0 - keep) *
                         min(top.square / (top.spread * float(confident)), 1.0) *
                         min(k_gi_read_cover * top.confidence, 1.0);
      // `acc` is the answer times `taken`: lean it towards the last level's mean at that scale.
      acc += (top.sum * (taken / top.confidence) - acc) * lean;
    }
  }
  return taken;
}

// The face blend's weight for the second face (gfx::gi_face_blend).
float gi_face_blend(float largest, float second) {
  if (!(largest > 0.0)) return 0.0;
  const float t = saturate((second / largest - k_gi_face_blend) / (1.0 - k_gi_face_blend));
  return 0.5 * t * t * (3.0 - 2.0 * t);
}

// The second face of a normal: the axis of its second-largest component, with its sign, and that
// component's size.
uint gi_second_face(float3 n, out float second, out float largest) {
  const float3 a = abs(n);
  const uint first = gi_face(n) >> 1;
  uint axis;
  if (first == 0u) axis = a.y >= a.z ? 1u : 2u;
  else if (first == 1u) axis = a.x >= a.z ? 0u : 2u;
  else axis = a.x >= a.y ? 0u : 1u;
  largest = first == 0u ? a.x : (first == 1u ? a.y : a.z);
  second = axis == 0u ? a.x : (axis == 1u ? a.y : a.z);
  const float component = axis == 0u ? n.x : (axis == 1u ? n.y : n.z);
  return axis * 2u + (component >= 0.0 ? 0u : 1u);
}

// The cache's ratio at a point: the walk up `levels` levels from the point's own on the normal's
// face and — where the normal is within the blend of a face's edge (rounded rocks, trunks) — the
// next face's too, weighted by the normal's components, so the read does not step where the
// dominant axis changes. Returns the confidence the levels took in all (`gi_read_face`), 0 where no
// level of either face has a sample: the caller keeps its prior there, and leans on it below
// `k_gi_read_floor` (`gi_confidence_weight`).
//
// `crown` (stage 7): the point is foliage with a prior, and `level` and `levels` are its walk on
// the crown's own cells (`k_gi_face_crown`) — one face, so eight lookups a level, and no blend.
float gi_read(uint64_t cache, uint count, uint flags, FrameEye eye, float3 from_eye, uint level,
              uint levels, float3 normal, out float3 ratio, bool crown = false) {
  ratio = float3(0.0);
  const int64_t3 mm = gi_point_mm(eye, from_eye);
  float3 first;
  const uint confident = gi_confident(flags);
  const bool reveal = (flags & k_gi_reveal) != 0u;
  if (crown) {
    // The counts are in sixteenths of a sample (`k_gi_crown_weight`), and there is no reveal: the
    // detail between a crown's levels is its prior's, not its cells'.
    const float taken_crown =
        gi_read_face(cache, count, mm, level, levels, k_gi_face_crown,
                     min(confident * k_gi_crown_weight, 0xffffu), false, first);
    if (!(taken_crown > 0.0)) return 0.0;
    ratio = first / taken_crown;
    return taken_crown;
  }
  const bool measured = (flags & k_gi_spread) != 0u;
  const float taken_first = gi_read_face(cache, count, mm, level, levels, gi_face(normal),
                                         confident, reveal, first, measured);
  float second_size;
  float largest;
  const uint second_face = gi_second_face(normal, second_size, largest);
  const float w = (flags & k_gi_faces) != 0u ? gi_face_blend(largest, second_size) : 0.0;
  float3 second = float3(0.0);
  float taken_second = 0.0;
  if (w > 0.0) {
    taken_second = gi_read_face(cache, count, mm, level, levels, second_face, confident, reveal,
                                second, measured);
  }
  // Each face's share by the blend's weight and by what its levels took, so a face with nothing
  // leaves the other whole and one that is young comes in as it fills.
  const float3 acc = lerp(first, second, w);
  const float taken = lerp(taken_first, taken_second, w);
  if (!(taken > 0.0)) return 0.0;
  ratio = acc / taken;
  return taken;
}

// How much of a read's value stands against the caller's prior (gfx::gi_confidence_weight): all of
// it from `k_gi_read_floor` of confidence up, in proportion below.
float gi_confidence_weight(float taken) { return saturate(taken / k_gi_read_floor); }

// The openness of a bounce's ray `t` metres long (gfx::gi_openness).
float gi_openness(float t) {
  const float x = saturate((t - k_gi_open_near_m) / (k_gi_open_far_m - k_gi_open_near_m));
  return x * x * (3.0 - 2.0 * x);
}

// **Stage 7: a crown's shade as a prior** (gfx::CrownPriorDesc, crown_prior.h; renderer.md,
// "Indirect light", "Stage 7"). A mesh with a crown has a small grid over its own bounds: the mean
// fraction of diffuse light its own leaves let through from the upper hemisphere and from the
// lower one, at each cell's centre (Beer-Lambert in the leaf area the mesh's leaves were gathered
// into). A foliage sample divides what its ray brought back by its own prior before the cells take
// it, and a foliage pixel multiplies its own back: what the cells hold for foliage is the light
// outside the crown's own shade, which is smooth, so a coarse cell holds it well, fills in a frame
// and is read alone.
struct CrownPrior {
  float3 origin;    // mesh space: the centre of the grid's first cell
  uint offset;      // bytes from the table's start to the grid; k_no_crown: none
  float3 inv_cell;  // cells a metre
  uint dims;        // x | y << 8 | z << 16
};
static const uint k_no_crown = 0xffffffffu;
// gfx::k_crown_floor: the prior is never read below this (a sample divides by it).
static const float k_gi_crown_floor = 1.0 / 16.0;
// The levels above a foliage surface's own that its samples are added to (the own level's
// leaf-sized cells never fill, and nothing reads them), and the one its read starts at: the field
// is smooth, so the read takes the level two up — sixteen times the own cell's samples, and every
// facing's together — and the one above only while that is young.
static const uint k_gi_crown_first = 1u;
static const uint k_gi_crown_read = 2u;
static const uint k_gi_crown_read_levels = 2u;
// **A crown's cell holds a ratio of sums** (gfx::k_gi_crown_weight). What a cell must hold for
// foliage is the light over the prior; the mean of each sample's own quotient would do it, and
// multiplies a deep sample's noise by up to sixteen (the first build: the still picture's change
// between frames half as large again) and the cell's total light by whatever the samples' light
// that does not follow the prior adds. So a foliage sample adds its light **undivided** and its
// prior to the cell's count, in sixteenths: the cell's mean is then the sum of its samples'
// light over the sum of their priors — the ratio estimator, whose noise is the samples' own and
// which gives back, over the pixels that read it with their own priors, exactly the light the
// samples brought. A crown's cell therefore counts sixteen for a sample in the open; its reads'
// counts (the samples a level is read whole at, the young test) are in the same sixteenths.
static const uint k_gi_crown_weight = 16u;
uint gi_crown_weight(float crown) {
  return uint(clamp(crown * float(k_gi_crown_weight) + 0.5, 1.0, float(k_gi_crown_weight)));
}

// One cell's two means (gfx::crown_prior_sample reads the same bytes): the upper hemisphere's in
// the low byte of a pair, the lower one's in the high.
float2 gi_crown_cell(uint64_t grid, uint3 dims, uint3 c) {
  const uint i = (c.z * dims.y + c.y) * dims.x + c.x;
  const uint word = ((uint*)grid)[i >> 1];
  const uint pair = (word >> ((i & 1u) * 16u)) & 0xffffu;
  return float2(float(pair & 0xffu), float(pair >> 8)) * (1.0 / 255.0);
}

// The prior of an alpha-tested surface of `instance` at `position` (from the frame's eye) with
// normal `normal`: the grid's two means at the point in mesh space, trilinear between the cells'
// centres and held at the grid's edge, weighted by the share of the surface's hemisphere that is
// above the horizon (gfx::crown_prior), never under the floor. A negative number where the frame
// has no table (`renderer.gi.crown_prior` off) or the mesh no record (one that arrived after the
// load): the surface keeps its faces.
//
// **Only a crown has a record** (stage 8 tried the rest; renderer.md, "Stage 8"). A sward, a
// shrub and an impostor are alpha-tested too, and a record of one cell that lets everything
// through would make them foliage with no rule here. It was built and flown on the forest twice
// (every mesh, then low leaves only) and the resolve was dearer both times: this lookup, on
// every pixel of theirs, costs more than the walk it replaces. A one for a mesh with no grid
// returned here, before the lookup, is the form that pays nothing; it changes the resolve's
// modules and was not flown.
float gi_crown_prior(uint64_t table, uint count, InstanceDesc instance, FrameEye eye,
                     float3 position, float3 normal) {
  if (table == 0 || instance.mesh >= count) return -1.0;
  const CrownPrior crown = ((CrownPrior*)table)[instance.mesh];
  if (crown.offset == k_no_crown) return -1.0;
  // Into mesh space: the inverse of the instance's linear part, by its rows' cross products.
  const float3 d = position - instance_from_eye(instance, eye);
  const float3 r0 = instance.rows[0].xyz;
  const float3 r1 = instance.rows[1].xyz;
  const float3 r2 = instance.rows[2].xyz;
  const float3 c0 = cross(r1, r2);
  const float det = dot(r0, c0);
  if (!(abs(det) > 1e-30)) return -1.0;
  const float3 p = (c0 * d.x + cross(r2, r0) * d.y + cross(r0, r1) * d.z) / det;
  const uint3 dims = uint3(crown.dims & 0xffu, (crown.dims >> 8) & 0xffu, (crown.dims >> 16) & 0xffu);
  const float3 at = clamp((p - crown.origin) * crown.inv_cell, float3(0.0), float3(dims - 1u));
  const uint3 base = uint3(at);
  const uint3 next = min(base + 1u, dims - 1u);
  const float3 f = at - float3(base);
  const uint64_t grid = table + uint64_t(crown.offset);
  const float2 x00 = lerp(gi_crown_cell(grid, dims, uint3(base.x, base.y, base.z)),
                          gi_crown_cell(grid, dims, uint3(next.x, base.y, base.z)), f.x);
  const float2 x10 = lerp(gi_crown_cell(grid, dims, uint3(base.x, next.y, base.z)),
                          gi_crown_cell(grid, dims, uint3(next.x, next.y, base.z)), f.x);
  const float2 x01 = lerp(gi_crown_cell(grid, dims, uint3(base.x, base.y, next.z)),
                          gi_crown_cell(grid, dims, uint3(next.x, base.y, next.z)), f.x);
  const float2 x11 = lerp(gi_crown_cell(grid, dims, uint3(base.x, next.y, next.z)),
                          gi_crown_cell(grid, dims, uint3(next.x, next.y, next.z)), f.x);
  const float2 means = lerp(lerp(x00, x10, f.y), lerp(x01, x11, f.y), f.z);
  return max(lerp(means.y, means.x, 0.5 + 0.5 * normal.y), k_gi_crown_floor);
}

// **Stage 4: the shell's directions** (gfx::gi_shell_base, gfx::gi_shell_columns; renderer.md,
// "Indirect light", "Stage 4"). Direction `index` of `count` is a cell of an equal-area grid on
// the sphere, `columns` of longitude by enough rows of the height to hold `count`, jittered inside
// its cell by a hash of the cache's frame count and the index — never of a position, so a scene
// moved by whole cells traces the same directions.
static const uint k_gi_stat_shell = 9u;
static const uint k_gi_stat_shell_hits = 10u;
static const uint k_gi_stat_shell_near = 11u;
// gfx::k_gi_stat_shell_kept (stage 8): the directions that met a surface whose cells are whole,
// and stopped at the eye's ray.
static const uint k_gi_stat_shell_kept = 12u;
// gfx::k_gi_shell_first (`ResolveParams::gi_shell_word`): the directions are the sample pass's
// first threads.
static const uint k_gi_shell_first = 1u << 24;
static const float k_gi_shell_near_m = 50.0;
uint gi_shell_hash(uint v) {
  v = v * 747796405u + 2891336453u;
  const uint w = ((v >> ((v >> 28u) + 4u)) ^ v) * 277803737u;
  return (w >> 22u) ^ w;
}
float3 gi_shell_direction(uint index, uint count, uint columns, uint frame) {
  const uint c = max(columns, 1u);
  const uint rows = (count + c - 1u) / c;
  const uint h = gi_shell_hash(index ^ gi_shell_hash(frame));
  const float ju = float(h & 0xffffu) / 65536.0;
  const float jv = float(h >> 16) / 65536.0;
  const float u = (float(index % c) + ju) / float(c);
  const float v = (float(index / c) + jv) / float(rows);
  const float y = 1.0 - 2.0 * v;
  const float r = sqrt(max(1.0 - y * y, 0.0));
  const float phi = 6.28318530718 * u;
  return float3(r * cos(phi), y, r * sin(phi));
}
#endif  // ENGINE_GI_CACHE_SLANG
