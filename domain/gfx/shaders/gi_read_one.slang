// **The cache read by one probe a level** (docs/subsystems/renderer.md, "One probe a level";
// roadmap R562 for a bounce's hit, R585 for the resolve's ambient; both off). `gi_read`
// (gi_cache.slang) blends the eight cells round a point, on up to two faces, up to four levels: 8 to
// 64 probes, a number that differs from read to read, so a wave's lanes wait for its longest walk.
// This one draws the face by the blend's weight and the corner by its trilinear weight (the point
// moved by a random part of a cell, then the cell it falls in), and goes up only while the cells it
// meets are not whole. It suits a read that is one of many: a bounce's hit, whose light is a sample
// of a mean over many frames, and a pixel the accumulation averages.
//
// No bindings and no entry points. material.slang includes it for `scene_ambient`; gi_update.slang
// reaches it through that. **The random state is the caller's**, passed in: nothing here seeds, and
// nothing here is a static.

#ifndef ENGINE_GI_READ_ONE_SLANG
#define ENGINE_GI_READ_ONE_SLANG

#include "gi_cache.slang"
#include "sampling.slang"

// A cell's slot, or none where it is not there **or holds no folded sample**: whether a cell one of
// this step's rays made stands when a hit asks is the threads' order, so it is no cell to the read
// below, as it is none to the full read (`gi_read_level`).
uint gi_find_folded(uint64_t cache, uint count, uint64_t hash) {
  const uint slot = gi_find(cache, count, hash);
#ifdef TERRAIN_PARTS_OUT
  gi_count_probe(slot != k_gi_no_slot);  // R224
#endif
  return gi_samples(cache, count, slot) == 0u ? k_gi_no_slot : slot;
}

// **It is biased, and not only noisier.** `gi_read` weighs the cells of a level by their samples,
// so a thin cell beside a whole one counts for little; here the thin one is drawn as often as its
// place says, and each time it sends a share up to the next level. Two cells of equal weight and
// light 1, one whole and one with a tenth of the samples, under a whole coarser cell of light 4:
// 1.25 by the full read's counts and 1.05 with `renderer.gi.reveal`; 2.35 on average here by the
// counts and 1.21 with `reveal` (gfx::gi_one_probe_blend, held by a case). The two reads agree on
// average only where the cells round the point are all there and whole.
//
// **`reveal`** is stage 6's rule on the cells drawn: one that is not whole waits for the cell drawn
// a level up, and takes what their difference shows (`gi_reveal`) where that is more than its count
// gives it. It costs no probe, for a cell that is not whole sent the walk up already. A bounce's hit
// reads without it, as R562 was built. The measured spread (`k_gi_spread`) has no part here: it
// needs the own level's cells together and the ladder's last level, which this read is made not to
// look up.
//
// **A corner with no cell is drawn again** at the same level, `k_gi_read_one_draws` times in all,
// and then the point's own cell is asked: half the corners round a wall lie off it, where no sample
// ever lands, and `gi_read` divides by the weight of the cells that are there. Sent up a level
// instead, a dim room read cells metres wide that hold its lit window, and stood brighter than it
// is. The draws end, so this too is near that division and not it. `taken` and `ratio` are
// `gi_read`'s.
static const uint k_gi_read_one_draws = 3u;
float gi_read_one(uint64_t cache, uint count, uint flags, FrameEye eye, float3 from_eye, uint level,
                  uint levels, float3 normal, bool crown, bool reveal, inout uint rng,
                  out float3 ratio) {
  ratio = float3(0.0);
  uint face = k_gi_face_crown;
  float confident = float(gi_confident(flags));
  if (crown) {
    confident = min(confident * float(k_gi_crown_weight), 65535.0);
  } else {
    float second_size;
    float largest;
    const uint second = gi_second_face(normal, second_size, largest);
    const float w = (flags & k_gi_faces) != 0u ? gi_face_blend(largest, second_size) : 0.0;
    face = rng_next(rng) < w ? second : gi_face(normal);
  }
#ifdef TERRAIN_PARTS_OUT
  gi_count_face();  // R224: the one face, drawn, so always the first
#endif
  const int64_t3 mm = gi_point_mm(eye, from_eye);
  const uint last = min(level + levels, k_gi_levels);
  float remaining = 1.0;
  float3 acc = float3(0.0);
  float3 held = float3(0.0);  // the cell that waits for the one a level up, and its samples
  float held_samples = 0.0;
  [loop] for (uint l = level; l < last && remaining > k_gi_read_stop; ++l) {
    const int64_t size = gi_cell_mm(l);
    uint slot = k_gi_no_slot;
    [loop] for (uint draw = 0u; draw <= k_gi_read_one_draws && slot == k_gi_no_slot; ++draw) {
      float3 jitter = float3(0.5);  // the last: the point's own cell
      if (draw < k_gi_read_one_draws) {
        const float2 uv = rng_next2(rng);
        jitter = float3(uv, rng_next(rng));
      }
      const int64_t3 at = mm - int64_t3(size / 2) + int64_t3(jitter * float(size));
      const int64_t3 cell =
          int64_t3(terrain_floor_div(at.x, size), terrain_floor_div(at.y, size),
                   terrain_floor_div(at.z, size));
      slot = gi_find_folded(cache, count, gi_hash(cell, l, face));
    }
#ifdef TERRAIN_PARTS_OUT
    gi_count_level(slot == k_gi_no_slot);  // R224
#endif
    if (slot == k_gi_no_slot) continue;
    uint samples;
    const float3 mean = gi_mean(cache, count, slot, samples);
    const float n = float(samples);
    if (held_samples > 0.0) {
      const float shown =
          gi_reveal(gi_luminance(held), held_samples, gi_luminance(mean), n);
      const float waited = remaining * max(min(held_samples / confident, 1.0), shown);
      acc += waited * held;
      remaining -= waited;
      held_samples = 0.0;
      if (remaining <= k_gi_read_stop) break;
    }
    const float share = remaining * min(n / confident, 1.0);
    if (reveal && remaining - share > k_gi_read_stop) {
      held = mean;
      held_samples = n;
      continue;
    }
    acc += share * mean;
    remaining -= share;
  }
  if (held_samples > 0.0) {  // nothing stood above it: by its count
    const float share = remaining * min(held_samples / confident, 1.0);
    acc += share * held;
    remaining -= share;
  }
  const float taken = 1.0 - remaining;
  if (!(taken > 0.0)) return 0.0;
  ratio = acc / taken;
  return taken;
}

#endif  // ENGINE_GI_READ_ONE_SLANG
