#include "tier_scoring.h"

#include <core/base/assert.h>
#include <core/base/macros.h>
#include <domain/sim/tiers.h>

#include <algorithm>
#include <limits>

// SSE2 is guaranteed by x86-64 itself, so both CPU baselines take the batch kernel below and
// nothing is dispatched; the scalar run alone is for a target that is not x86, which nothing here
// has been compiled for (domain/anim/src/skeleton.cpp has the same guard).
#if defined(_M_X64) || defined(_M_AMD64) || defined(__x86_64__) || defined(__SSE2__)
#define ENGINE_SIM_SSE2 1
#include <emmintrin.h>
#else
#define ENGINE_SIM_SSE2 0
#endif

namespace engine::sim {

void ObserverSet::clear() noexcept {
  positions_.clear();
  weights_.clear();
}

void ObserverSet::add(WorldPos observer_position, f32 observer_weight) {
  positions_.push_back(observer_position);
  weights_.push_back(observer_weight > 0.0f ? observer_weight : 1.0f);
}

f32 TierAssignment::score(WorldPos position, f32 importance, const ObserverSet& observers,
                          const TierParams& params) noexcept {
  const u32 count = observers.size();
  if (count == 0) return std::numeric_limits<f32>::max();
  f32 scale = importance > params.min_importance ? importance : params.min_importance;
  if (!(scale > 0.0f)) scale = 1.0f;
  f32 best = std::numeric_limits<f32>::max();
  for (u32 i = 0; i < count; ++i) {
    const f32 weight = observers.weight(i);
    // The displacement and its length in f64, then the length as a float32: the one narrowing on
    // this path (tiers.h), so the distance a score is made of is within half a float step of the
    // true one wherever the two are. Narrowing the displacement first and taking its length in
    // float32 would round each axis and then the sum, two to three times that. (Measured
    // 2026-10-06, docs/subsystems/sim.md "Positions are f64": this costs the 100,000-entity pass a
    // tenth over the float32 one, and taking one root per entity instead of one per observer saved
    // none of it.)
    const f32 metres = static_cast<f32>(length(position - observers.position(i)));
    const f32 value = metres / (weight * scale);
    if (value < best) best = value;
  }
  return best;
}

u8 TierAssignment::tier_of(f32 value, const TierParams& params) noexcept {
  const u32 count = params.tier_count < 2u ? 2u : params.tier_count;
  const u32 last = (count < k_max_tiers ? count : k_max_tiers) - 1u;
  for (u32 tier = 0; tier < last; ++tier) {
    if (value < params.boundaries[tier]) return static_cast<u8>(tier);
  }
  return static_cast<u8>(last);
}

namespace {

// Both bands for one entity, packed into a byte: the tight tier in the low nibble, the widened
// one in the high nibble. Computed in the scoring pass rather than the serial selection pass,
// because the serial pass is the scaling limit and this is the largest thing that can leave it.
// One walk of the boundary table serves both bands, which is why it is not two calls.
u8 bands_of(f32 value, const TierParams& params) noexcept {
  const u32 count = params.tier_count < 2u ? 2u : params.tier_count;
  const u32 last = (count < k_max_tiers ? count : k_max_tiers) - 1u;
  const f32 widen = 1.0f + (params.hysteresis > 0.0f ? params.hysteresis : 0.0f);
  u32 tight = last;
  u32 wide = last;
  for (u32 tier = 0; tier < last; ++tier) {
    const f32 boundary = params.boundaries[tier];
    if (wide == last && value < boundary * widen) wide = tier;
    if (value < boundary) {
      // The widened boundary is never below the tight one, so by the time the tight tier is
      // found the widened one already is: there is nothing left to look for.
      tight = tier;
      break;
    }
  }
  return static_cast<u8>(tight | (wide << 4));
}

#if ENGINE_SIM_SSE2

// p[0] and p[1], turned from two records into a register an axis. Three 16-byte loads that start
// at a member each and together cover the two positions' 48 bytes exactly.
ENGINE_FORCE_INLINE void load_pair(const WorldPos* p, __m128d& x, __m128d& y, __m128d& z) noexcept {
  static_assert(sizeof(WorldPos) == 3 * sizeof(f64));
  const __m128d x0y0 = _mm_loadu_pd(&p[0].x);
  const __m128d z0x1 = _mm_loadu_pd(&p[0].z);
  const __m128d y1z1 = _mm_loadu_pd(&p[1].y);
  x = _mm_shuffle_pd(x0y0, z0x1, _MM_SHUFFLE2(1, 0));
  y = _mm_shuffle_pd(x0y0, y1z1, _MM_SHUFFLE2(0, 1));
  z = _mm_shuffle_pd(z0x1, y1z1, _MM_SHUFFLE2(1, 0));
}

// The distances of two entities from one observer, in the low two lanes: `score`'s
// `static_cast<f32>(length(position - observer))`, with `dot`'s additions in `dot`'s order.
ENGINE_FORCE_INLINE __m128 pair_metres(__m128d x, __m128d y, __m128d z, __m128d ox, __m128d oy,
                                       __m128d oz) noexcept {
  const __m128d dx = _mm_sub_pd(x, ox);
  const __m128d dy = _mm_sub_pd(y, oy);
  const __m128d dz = _mm_sub_pd(z, oz);
  const __m128d squared =
      _mm_add_pd(_mm_add_pd(_mm_mul_pd(dx, dx), _mm_mul_pd(dy, dy)), _mm_mul_pd(dz, dz));
  return _mm_cvtpd_ps(_mm_sqrt_pd(squared));
}

#endif  // ENGINE_SIM_SSE2

}  // namespace

namespace detail {

void score_run_scalar(const WorldPos* positions, const f32* importance, u32 count,
                      const ObserverSet& observers, const TierParams& params,
                      f32* scores) noexcept {
  for (u32 i = 0; i < count; ++i)
    scores[i] = TierAssignment::score(positions[i], importance[i], observers, params);
}

// `TierAssignment::score` for four entities at a time, every operation of it in its order and at
// its precision, so each lane is the scalar function's bits and not an approximation of them:
// subtract, multiply, add, square root, narrow and divide are the same correctly rounded
// operations in a packed instruction as in a scalar one, and nothing fuses across them (ADR-0035,
// which covers GCC's intrinsics too, since they are plain vector arithmetic to it). The two
// comparisons are the ones the scalar function writes, by the operands' order: `minps(a, b)` is
// `a < b ? a : b` and `maxps(a, b)` is `a > b ? a : b`, both giving `b` when either is NaN
// (docs/subsystems/sim.md, "The batch kernel on trial").
void score_run(const WorldPos* positions, const f32* importance, u32 count,
               const ObserverSet& observers, const TierParams& params, f32* scores) noexcept {
  u32 first = 0;
#if ENGINE_SIM_SSE2
  static_assert(k_score_width == 4);
  const std::span<const WorldPos> from = observers.positions();
  const std::span<const f32> weights = observers.weights();
  const u32 observer_count = observers.size();
  const __m128 least = _mm_set1_ps(params.min_importance);
  const __m128 one = _mm_set1_ps(1.0f);
  const __m128 nobody = _mm_set1_ps(std::numeric_limits<f32>::max());
  const u32 whole = count - count % k_score_width;
  for (; first < whole; first += k_score_width) {
    __m128d x01, y01, z01, x23, y23, z23;
    load_pair(positions + first, x01, y01, z01);
    load_pair(positions + first + 2u, x23, y23, z23);
    __m128 scale = _mm_max_ps(_mm_loadu_ps(importance + first), least);
    // `if (!(scale > 0.0f)) scale = 1.0f`, a lane at a time.
    const __m128 positive = _mm_cmpgt_ps(scale, _mm_setzero_ps());
    scale = _mm_or_ps(_mm_and_ps(positive, scale), _mm_andnot_ps(positive, one));
    __m128 best = nobody;
    for (u32 o = 0; o < observer_count; ++o) {
      const __m128d ox = _mm_set1_pd(from[o].x);
      const __m128d oy = _mm_set1_pd(from[o].y);
      const __m128d oz = _mm_set1_pd(from[o].z);
      const __m128 metres = _mm_movelh_ps(pair_metres(x01, y01, z01, ox, oy, oz),
                                          pair_metres(x23, y23, z23, ox, oy, oz));
      const __m128 value = _mm_div_ps(metres, _mm_mul_ps(_mm_set1_ps(weights[o]), scale));
      best = _mm_min_ps(value, best);
    }
    _mm_storeu_ps(scores + first, best);
  }
#endif
  score_run_scalar(positions + first, importance + first, count - first, observers, params,
                   scores + first);
}

void bands_run(const f32* scores, u32 count, const TierParams& params, u8* bands) noexcept {
  for (u32 i = 0; i < count; ++i)
    bands[i] = bands_of(scores[i], params);
}

}  // namespace detail

void TierAssignment::reserve(u32 entities) {
  scores_.reserve(entities);
  bands_.reserve(entities);
  promotions_.reserve(entities);
  demotions_.reserve(entities);
  accepted_.reserve(entities);
}

TierStats TierAssignment::assign_tiers(const TierInput& entities, const ObserverSet& observers,
                                       const TierParams& params, Vector<TierChange>& changes) {
  TierStats stats;
  const u32 count = static_cast<u32>(entities.positions.size());
  ENGINE_ASSERT(entities.importance.size() == entities.positions.size(),
                "assign_tiers: importance and positions must be the same length");
  ENGINE_ASSERT(entities.tiers.size() == entities.positions.size(),
                "assign_tiers: tiers and positions must be the same length");
  if (count == 0) return stats;
  stats.evaluated = count;

  scores_.resize(count);
  bands_.resize(count);
  f32* scores = scores_.data();
  u8* bands = bands_.data();
  const WorldPos* positions = entities.positions.data();
  const f32* importance = entities.importance.data();

  // Scoring is a pure function of the inputs, entity by entity, so splitting it over workers
  // cannot change a single bit of the result; only how long it takes. Nor can the batches a range
  // is scored in, whose lanes are the scalar function's bits wherever the range begins and ends.
  const auto score_range = [scores, bands, positions, importance, &observers, &params](u32 begin,
                                                                                       u32 end) {
    // In blocks, so the bands read their scores back from the nearest cache.
    constexpr u32 k_block = 1024;
    while (begin < end) {
      const u32 block = end - begin < k_block ? end - begin : k_block;
      detail::score_run(positions + begin, importance + begin, block, observers, params,
                        scores + begin);
      detail::bands_run(scores + begin, block, params, bands + begin);
      begin += block;
    }
  };
  if (jobs_ != nullptr && count >= grain_ * 2u) {
    // A temporary, because `parallel_for` keeps a pointer to the callable's own type and takes no
    // named one.
    jobs_->parallel_for(jobs::Pool::Performance, count, grain_,
                        [&score_range](u32 begin, u32 end) { score_range(begin, end); });
  } else {
    score_range(0, count);
  }

  promotions_.clear();
  demotions_.clear();
  accepted_.clear();

  const u32 tier_cap = (params.tier_count < 2u
                            ? 2u
                            : (params.tier_count < k_max_tiers ? params.tier_count : k_max_tiers)) -
                       1u;
  for (u32 i = 0; i < count; ++i) {
    u8 current = entities.tiers[i];
    // A tier the params no longer have (a game that shrank `tier_count` between ticks, or an
    // uninitialized byte) is repaired in place rather than trusted. It is not a transition, so
    // no change is emitted: nothing was ever materialized at a tier that does not exist.
    if (static_cast<u32>(current) > tier_cap) {
      current = static_cast<u8>(tier_cap);
      entities.tiers[i] = current;
    }
    const u8 tight = static_cast<u8>(bands[i] & 0x0Fu);
    if (tight < current) {
      promotions_.push_back(Candidate{scores[i], i, current, tight});
      continue;
    }
    const u8 wide = static_cast<u8>(bands[i] >> 4);
    if (wide > current) demotions_.push_back(Candidate{scores[i], i, current, wide});
  }

  stats.deferred_promotions = promotions_.size();
  stats.deferred_demotions = demotions_.size();

  // Nearest promotes first, farthest demotes first: under a rate limit the work that buys the
  // most fidelity per tick is the work that happens. Index breaks ties so the order is total.
  std::sort(promotions_.begin(), promotions_.end(), [](const Candidate& a, const Candidate& b) {
    if (a.value != b.value) return a.value < b.value;
    return a.index < b.index;
  });
  std::sort(demotions_.begin(), demotions_.end(), [](const Candidate& a, const Candidate& b) {
    if (a.value != b.value) return a.value > b.value;
    return a.index < b.index;
  });

  const u32 promote_count =
      promotions_.size() < params.max_promotions ? promotions_.size() : params.max_promotions;
  const u32 demote_count =
      demotions_.size() < params.max_demotions ? demotions_.size() : params.max_demotions;

  for (u32 i = 0; i < promote_count; ++i) {
    const Candidate& candidate = promotions_[i];
    entities.tiers[candidate.index] = candidate.to;
    accepted_.push_back(TierChange{candidate.index, candidate.from, candidate.to});
  }
  for (u32 i = 0; i < demote_count; ++i) {
    const Candidate& candidate = demotions_[i];
    entities.tiers[candidate.index] = candidate.to;
    accepted_.push_back(TierChange{candidate.index, candidate.from, candidate.to});
  }
  stats.promoted = promote_count;
  stats.demoted = demote_count;
  stats.deferred_promotions -= promote_count;
  stats.deferred_demotions -= demote_count;

  // Emitted in entity order, not in the order the rate limit accepted them, so a consumer that
  // walks the changes touches its own arrays forwards and two runs produce identical bytes.
  std::sort(accepted_.begin(), accepted_.end(),
            [](const TierChange& a, const TierChange& b) { return a.index < b.index; });
  for (u32 i = 0; i < accepted_.size(); ++i)
    changes.push_back(accepted_[i]);
  return stats;
}

}  // namespace engine::sim
