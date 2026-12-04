// **R299: the resolve's read of the cache shares a level's probes across a quad**
// (docs/experiments/gi-cache-read.md, "R299: a level's probes shared across a quad";
// `renderer.gi.quad_share`, `renderer.gi.quad_count`). Included last by the `_quad` resolve modules
// alone (visibility_resolve_rt_quad.slang and visibility_resolve_rt_water_terrain_stochastic_quad
// .slang), which also define RESOLVE_GI_QUAD: gi_cache.slang's `gi_read_level` and the resolve's
// call site reach this file only under that define, so **every other module is the bytes it was**
// and runs no subgroup operation. The renderer draws with a `_quad` module only where the switch
// is on and the device's fragment stage has the subgroup's ballot and shuffle
// (gfx::DeviceFeatures::fragment_subgroup_shuffle).
//
// What is shared: four lanes that are all at a level's read and agree on its base cell, its level
// and its face read the same eight cells, so each looks up two corners and the four exchange the
// answers; every lane then adds the same eight terms in the same corner order and by the same
// arithmetic as `gi_read_level`'s own loop, so the picture is the same bytes. Whether the four are
// whole and agree is two ballots the four share, so all four take the same branch. The four are a
// subgroup's lanes 4n to 4n + 3; exactness rests on the ballots and the agreement, never on those
// lanes being a 2 x 2 quad of pixels (the count says how often they agree).

// gfx::k_spec_gi_quad_count: the count (a measurement, never the frame's path), set only on a
// `_quad` module's resolve pipeline where `renderer.gi.quad_count` is on.
[vk::constant_id(299)] const bool k_gi_quad_count = false;

// gfx::k_gi_quad_count_words and the words' places (gi_cache.h, "R299's count").
static const uint k_gi_quad_lanes = 0u;
static const uint k_gi_quad_readers = 1u;
static const uint k_gi_quad_whole = 2u;
static const uint k_gi_quad_helper = 3u;
static const uint k_gi_quad_probes = 4u;
static const uint k_gi_quad_hits = 5u;
static const uint k_gi_quad_made = 6u;
static const uint k_gi_quad_apart = 7u;
static const uint k_gi_quad_level_reads = 8u;
static const uint k_gi_quad_level_whole = 16u;
static const uint k_gi_quad_level_agree = 24u;
static const uint k_gi_quad_probe_bins = 32u;
static const uint k_gi_quad_read_bins = 40u;
static const uint k_gi_quad_depth_bins = 48u;
static const uint k_gi_quad_bins = 8u;
static const uint k_gi_quad_cells_apart = 56u;

// Set by `gi_quad_begin` round the resolve's own read and cleared by `gi_quad_end`: a bounce's hit,
// a reflection's and every other reader in the module read as ever.
static bool g_gi_quad = false;
static uint64_t g_gi_quad_counts = 0;  // the count's words, behind the cache's guides
static uint g_gi_quad_pixel_probes = 0u;
static uint g_gi_quad_pixel_hits = 0u;
static uint g_gi_quad_pixel_levels = 0u;
static uint g_gi_quad_pixel_made = 0u;

void gi_quad_add(uint word, uint n) {
  if (n != 0u && g_gi_quad_counts != 0) InterlockedAdd(*(uint*)(g_gi_quad_counts + uint64_t(word) * 4u), n);
}
// A count of the wave's lanes, added once by its first.
void gi_quad_count_lanes(uint word, bool lane) {
  const uint n = WaveActiveCountBits(lane);
  if (WaveIsFirstLane()) gi_quad_add(word, n);
}
void gi_quad_sum_lanes(uint word, uint value) {
  const uint n = WaveActiveSum(value);
  if (WaveIsFirstLane()) gi_quad_add(word, n);
}
void gi_quad_histogram(uint first_word, uint bin) {
  [unroll]
  for (uint b = 0u; b < k_gi_quad_bins; ++b) gi_quad_count_lanes(first_word + b, bin == b);
}

// Lanes `first` to `first + 3` of a ballot.
bool gi_quad_lanes_set(uint4 ballot, uint first) {
  return ((ballot[first >> 5] >> (first & 31u)) & 0xfu) == 0xfu;
}

// The resolve's own read begins (visibility_resolve.slang, `fs_resolve`).
void gi_quad_begin(uint64_t cache, uint count, uint shell_word) {
  g_gi_quad = true;
  if (!k_gi_quad_count || cache == 0) return;  // no cache this frame: nothing to count into
  // Behind the cells and the guides (gfx::gi_buffer_bytes(count, guides); gi_guide.slang's
  // `gi_guides`, `gi_guide_count` and `k_gi_guide_bytes`, which the resolve does not include).
  const bool guides = (shell_word & (1u << 25)) != 0u;  // gfx::k_gi_guide
  g_gi_quad_counts = gi_cell_words(cache, count) + uint64_t(count) * 32u +
                     (guides ? uint64_t(max(count / 256u, 64u)) * 800u : 0u);
  g_gi_quad_pixel_probes = 0u;
  g_gi_quad_pixel_hits = 0u;
  g_gi_quad_pixel_levels = 0u;
  g_gi_quad_pixel_made = 0u;
  const uint lane = WaveGetLaneIndex();
  const uint first = lane & ~3u;
  const bool whole = gi_quad_lanes_set(WaveActiveBallot(true), first);
  const uint4 helpers = WaveActiveBallot(IsHelperLane());
  const bool helper = ((helpers[first >> 5] >> (first & 31u)) & 0xfu) != 0u;
  gi_quad_count_lanes(k_gi_quad_lanes, true);
  gi_quad_count_lanes(k_gi_quad_whole, lane == first && whole);
  gi_quad_count_lanes(k_gi_quad_helper, lane == first && whole && helper);
}

// The resolve's own read is over: the pixel's counts, where the count is on.
void gi_quad_end() {
  g_gi_quad = false;
  if (!k_gi_quad_count) return;
  const bool read = g_gi_quad_pixel_levels != 0u;
  const uint probes = g_gi_quad_pixel_probes;
  const uint reads = probes + g_gi_quad_pixel_hits;
  gi_quad_count_lanes(k_gi_quad_readers, read);
  gi_quad_sum_lanes(k_gi_quad_probes, probes);
  gi_quad_sum_lanes(k_gi_quad_hits, g_gi_quad_pixel_hits);
  gi_quad_sum_lanes(k_gi_quad_made, g_gi_quad_pixel_made);
  const uint none = k_gi_quad_bins;  // a pixel that read nothing is in no bin
  gi_quad_histogram(k_gi_quad_probe_bins, read ? min((probes + 7u) / 8u, 7u) : none);
  gi_quad_histogram(k_gi_quad_read_bins, read ? min((reads + 15u) / 16u, 7u) : none);
  gi_quad_histogram(k_gi_quad_depth_bins, read ? min(g_gi_quad_pixel_levels, 7u) : none);
}

// One cell's terms, as `gi_read_level`'s own loop adds them: the same expressions in the same
// order, so a lane adds the same bits whichever lane looked the cell up.
void gi_quad_level_add(inout GiLevelRead out, float w, uint2 m, uint spread_word, uint confident,
                       bool measured) {
  const uint samples = m.y >> 16;
  const float3 mean = float3(f16tof32(m.x & 0xffffu), f16tof32(m.x >> 16), f16tof32(m.y & 0xffffu));
  const float c = w * min(float(samples) / float(confident), 1.0);
  out.sum += mean * c;
  out.confidence += c;
  out.square += c * c;
  out.spread += c * c / float(samples);
  out.weight += w;
  if (measured) {
    const float variance = f16tof32(spread_word & 0xffffu) / float(samples);
    const float y = gi_luminance(mean);
    out.noise += c * c * variance;
    out.cells += c;
    out.lum += c * y;
    out.lum2 += c * y * y;
    out.cell_noise += c * variance;
  }
}

// One corner's cell: its last two words (0 and 0 for no cell) and, `measured`, its first.
bool gi_quad_probe(uint64_t cache, uint count, int64_t3 cell, uint l, uint face, bool measured,
                   out uint2 m, out uint spread_word) {
  m = uint2(0u);
  spread_word = 0u;
  const uint slot = gi_find(cache, count, gi_hash(cell, l, face));
  if (slot == k_gi_no_slot) return false;
  const uint64_t words = gi_cell_words(cache, count) + uint64_t(slot) * 32u;
  m = ((uint2*)(words + 24u))[0];
  if (measured) spread_word = ((uint*)words)[0];
  return true;
}

// The trilinear weight of `corner` (gi_read_level's).
float gi_quad_weight(float3 f, uint corner) {
  const int64_t3 o = int64_t3(corner & 1u, (corner >> 1) & 1u, (corner >> 2) & 1u);
  const float3 w3 = lerp(1.0 - f, f, float3(o));
  return w3.x * w3.y * w3.z;
}

bool gi_quad_same(GiLevelRead a, GiLevelRead b) {
  return all(asuint(a.sum) == asuint(b.sum)) && asuint(a.confidence) == asuint(b.confidence) &&
         asuint(a.square) == asuint(b.square) && asuint(a.spread) == asuint(b.spread) &&
         asuint(a.weight) == asuint(b.weight) && asuint(a.noise) == asuint(b.noise) &&
         asuint(a.cells) == asuint(b.cells) && asuint(a.lum) == asuint(b.lum) &&
         asuint(a.lum2) == asuint(b.lum2) && asuint(a.cell_noise) == asuint(b.cell_noise);
}

// gi_cache.slang's `gi_read_level` asks this first, with `out` as it has made it empty: true with
// the level's read in `out` where the lane's group of four is whole and agrees (or, the count on,
// wherever the count read it whole); false, and the lane reads alone as ever.
bool gi_quad_read_level(uint64_t cache, uint count, int64_t3 base, float3 f, uint l, uint face,
                        uint confident, bool measured, inout GiLevelRead out) {
  if (!g_gi_quad) return false;
  const uint lane = WaveGetLaneIndex();
  const uint first = lane & ~3u;
  const bool whole = gi_quad_lanes_set(WaveActiveBallot(true), first);
  bool agree = false;
  if (whole) {
    const uint64_t3 b = uint64_t3(base);
    const uint4 key = uint4(uint(b.x), uint(b.x >> 32), uint(b.y), uint(b.y >> 32));
    const uint3 rest = uint3(uint(b.z), uint(b.z >> 32), l | (face << 8));
    const bool same =
        all(key == WaveReadLaneAt(key, first)) && all(rest == WaveReadLaneAt(rest, first));
    agree = gi_quad_lanes_set(WaveActiveBallot(same), first);
  }
  GiLevelRead own = out;
  uint level_probes = 0u;
  uint2 own_m[8];  // the count's: what the lane's own lookups found, corner by corner
  if (k_gi_quad_count) {
    // The lane's own read, as gi_read_level's loop makes it, counted: a probe a corner of nonzero
    // weight, a hit a cell found.
    for (uint corner = 0u; corner < 8u; ++corner) {
      own_m[corner] = uint2(0u);
      const float w = gi_quad_weight(f, corner);
      if (w <= 0.0) continue;
      const int64_t3 o = int64_t3(corner & 1u, (corner >> 1) & 1u, (corner >> 2) & 1u);
      uint2 m;
      uint s;
      ++level_probes;
      ++g_gi_quad_pixel_probes;
      if (!gi_quad_probe(cache, count, base + o, l, face, measured, m, s)) continue;
      own_m[corner] = m;
      ++g_gi_quad_pixel_hits;
      if ((m.y >> 16) == 0u) continue;
      gi_quad_level_add(own, w, m, s, confident, measured);
    }
    ++g_gi_quad_pixel_levels;
    const uint at = min(l, 7u);
    [unroll]
    for (uint i = 0u; i < 8u; ++i) {
      gi_quad_count_lanes(k_gi_quad_level_reads + i, at == i);
      gi_quad_count_lanes(k_gi_quad_level_whole + i, at == i && whole);
      gi_quad_count_lanes(k_gi_quad_level_agree + i, at == i && agree);
    }
  }
  if (!agree) {
    if (k_gi_quad_count) {
      g_gi_quad_pixel_made += level_probes;  // what this level took, read alone
      out = own;
      return true;
    }
    return false;
  }
  // Lane k of the four looks up corners 2k and 2k + 1 (y = k & 1, z = k >> 1, x = 0 and 1); all
  // eight answers are exchanged before any lane's own weight decides whether it keeps a corner.
  const uint k = lane & 3u;
  const int64_t3 o = int64_t3(0, int64_t(k & 1u), int64_t(k >> 1));
  uint2 m0, m1;
  uint s0, s1;
  gi_quad_probe(cache, count, base + o, l, face, measured, m0, s0);
  gi_quad_probe(cache, count, base + o + int64_t3(1, 0, 0), l, face, measured, m1, s1);
  // Every shuffle before any lane branches on its own weight, so the four run them together.
  uint2 m[8];
  uint s[8];
  [unroll]
  for (uint corner = 0u; corner < 8u; ++corner) {
    const bool odd = (corner & 1u) != 0u;
    m[corner] = WaveReadLaneAt(odd ? m1 : m0, first + (corner >> 1));
    s[corner] = WaveReadLaneAt(odd ? s1 : s0, first + (corner >> 1));  // 0 unless `measured`
  }
  // The terms in the shape of gi_read_level's own loop (a loop over the corners, each weight from
  // its corner's offset), so the compiler makes the same arithmetic of both.
  GiLevelRead shared = out;
  uint cells_apart = 0u;
  for (uint corner = 0u; corner < 8u; ++corner) {
    const int64_t3 c = int64_t3(corner & 1u, (corner >> 1) & 1u, (corner >> 2) & 1u);
    const float3 w3 = lerp(1.0 - f, f, float3(c));
    const float w = w3.x * w3.y * w3.z;
    if (w <= 0.0) continue;
    const uint2 mc = m[corner];
    if (k_gi_quad_count && any(mc != own_m[corner])) ++cells_apart;
    if ((mc.y >> 16) == 0u) continue;
    gi_quad_level_add(shared, w, mc, s[corner], confident, measured);
  }
  if (k_gi_quad_count) {
    g_gi_quad_pixel_made += 2u;
    gi_quad_count_lanes(k_gi_quad_apart, !gi_quad_same(own, shared));
    gi_quad_count_lanes(k_gi_quad_cells_apart, cells_apart != 0u);
  }
  out = shared;
  return true;
}