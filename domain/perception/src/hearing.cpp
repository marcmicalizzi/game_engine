#include <core/hash/hash.h>
#include <core/math/deterministic.h>
#include <domain/perception/hearing.h>
#include <foundation/tunables/tunables.h>

#include <algorithm>
#include <bit>
#include <cmath>

namespace engine::perception {
namespace {

// Run-time bounds and the model's two constants (ADR-0011): read once, by the host, into a
// `HearingConfig`.
tunables::Int t_max_visits{"perception.hearing.max_visits", 256, 1, 1 << 20,
                           "Regions one sound's flood settles before it stops and says so"};
tunables::Int t_absorption{"perception.hearing.absorption_cdb_per_km", 498, 0, 100000,
                           "The air's absorption of a heard sound, hundredths of a dB a kilometre"};
// The opening's 1000 is a choice known from search excerpts only: no source behind it was opened,
// and it waits for one that someone opens (docs/experiments/perception-hearing.md, "The loss
// through an opening").
tunables::Int t_opening_loss{
    "perception.hearing.opening_loss_cdb", 1000, 0, 10000,
    "Loss at each door or breach a heard sound crosses, hundredths of a dB"};

// The table's fixed point: 2^-16 of a hundredth of a decibel. An octave's entry is added once
// for each power of two in the path, so its rounding is paid up to thirty times over: at 1/64
// that reached 0.07 of a unit against the law, here it is under a thousandth.
constexpr i64 k_table_one = 65536;
// 20 log10(100 cm / 1 cm) there: the level's reference is a metre.
constexpr i64 k_metre_ref = 4000 * k_table_one;
constexpr i64 k_cm_limit = i64{1} << 30;

u64 isqrt(u64 value) noexcept {
  // The square root is correctly rounded by IEEE 754 and the two loops make the answer the exact
  // floor whatever the conversion of a 64-bit value to a double lost, so this is a function of
  // `value` alone. `value` is at most 3 * 2^62, so `(root + 1)^2` cannot overflow.
  u64 root = static_cast<u64>(std::sqrt(static_cast<f64>(value)));
  while (root * root > value)
    --root;
  while ((root + 1) * (root + 1) <= value)
    ++root;
  return root;
}

constexpr bool finite(f32 v) noexcept { return v - v == 0.0f; }
constexpr bool finite(Vec3 v) noexcept { return finite(v.x) && finite(v.y) && finite(v.z); }

// The order regions are settled in: by path, then openings, then by what the region is (its tile
// and its component of it), never by its index in the graph, which depends on the order tiles
// were handed over.
struct Before {
  std::span<const nav::RegionNode> nodes;

  bool operator()(u32 a_node, i64 a_cost, u32 a_openings, u32 b_node, i64 b_cost,
                  u32 b_openings) const noexcept {
    if (a_cost != b_cost) return a_cost < b_cost;
    if (a_openings != b_openings) return a_openings < b_openings;
    const nav::RegionNode& a = nodes[a_node];
    const nav::RegionNode& b = nodes[b_node];
    if (a.coord.x != b.coord.x) return a.coord.x < b.coord.x;
    if (a.coord.y != b.coord.y) return a.coord.y < b.coord.y;
    return a.component < b.component;
  }
};

}  // namespace

i64 to_cm(f32 metres) noexcept {
  if (!(metres == metres)) return 0;
  const f64 cm = static_cast<f64>(metres) * 100.0;
  if (cm >= static_cast<f64>(k_cm_limit)) return k_cm_limit;
  if (cm <= -static_cast<f64>(k_cm_limit)) return -k_cm_limit;
  // Half away from zero. A float's product with 100 is exact in a double, and the cast truncates.
  return cm < 0.0 ? -static_cast<i64>(0.5 - cm) : static_cast<i64>(cm + 0.5);
}

PointCm to_cm(Vec3 point) noexcept {
  return PointCm{to_cm(point.x), to_cm(point.y), to_cm(point.z)};
}

i64 distance_cm(const PointCm& a, const PointCm& b) noexcept {
  const auto square = [](i64 p, i64 q) noexcept {
    const u64 d = static_cast<u64>(p > q ? p - q : q - p);  // at most 2^31
    return d * d;
  };
  return static_cast<i64>(isqrt(square(a.x, b.x) + square(a.y, b.y) + square(a.z, b.z)));
}

SoundSource source_from(const Sound& sound, WorldPos nav_origin) noexcept {
  SoundSource source;
  source.position = relative(sound.at, nav_origin);
  source.loudness_cdb = sound.loudness_cdb;
  source.budget_cm = sound.budget_cm;
  return source;
}

HearingConfig config_from_tunables() {
  HearingConfig config;
  config.max_visits = static_cast<u32>(t_max_visits.get());
  config.absorption_cdb_per_km = static_cast<i32>(t_absorption.get());
  config.opening_loss_cdb = static_cast<i32>(t_opening_loss.get());
  return config;
}

bool is_opening(const nav::RegionNode& a, const nav::RegionNode& b) noexcept {
  const i64 dx = static_cast<i64>(a.coord.x) - b.coord.x;
  const i64 dy = static_cast<i64>(a.coord.y) - b.coord.y;
  const i64 steps = (dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy);
  return steps != 1;
}

Hearing::Hearing(const HearingConfig& config) : config_(config) {
  // 2000 log10(1 + i / 256) in the table's fixed point, from the deterministic logarithm: IEEE
  // arithmetic alone, so the same integers from every compiler and C library.
  const f64 scale = static_cast<f64>(2000 * k_table_one) / det::log(10.0);
  for (u32 i = 0; i <= 256; ++i) {
    const f64 value = det::log(1.0 + static_cast<f64>(i) / 256.0) * scale;
    octave_[i] = static_cast<i32>(value + 0.5);
  }
}

i32 Hearing::spreading_cdb(i64 path_cm) const noexcept {
  if (path_cm <= 100) return 0;
  const u64 d = static_cast<u64>(path_cm);
  const u32 exponent = 63u - static_cast<u32>(std::countl_zero(d));
  const u64 mantissa = d << (63u - exponent);  // the leading one at bit 63
  const u32 index = static_cast<u32>(mantissa >> 55) & 0xFFu;
  const i64 rest = static_cast<i64>((mantissa >> 39) & 0xFFFFu);
  const i64 step = static_cast<i64>(octave_[index + 1]) - octave_[index];
  const i64 value = static_cast<i64>(exponent) * octave_[256] + octave_[index] +
                    ((step * rest) >> 16) - k_metre_ref;
  const i64 cdb = (value + k_table_one / 2) / k_table_one;
  return cdb < 0 ? 0 : static_cast<i32>(cdb);
}

i32 Hearing::absorption_cdb(i64 path_cm) const noexcept {
  if (path_cm <= 0) return 0;
  // Centimetres times hundredths of a decibel a kilometre, a kilometre being 100,000 cm.
  const i64 cdb = (path_cm * config_.absorption_cdb_per_km + 50000) / 100000;
  return cdb > 0x7FFFFFFF ? 0x7FFFFFFF : static_cast<i32>(cdb);
}

i32 Hearing::level_after(i32 loudness_cdb, i64 path_cm, u32 openings) const noexcept {
  const i64 loss = static_cast<i64>(spreading_cdb(path_cm)) + absorption_cdb(path_cm) +
                   static_cast<i64>(openings) * config_.opening_loss_cdb;
  const i64 level = static_cast<i64>(loudness_cdb) - loss;
  constexpr i64 k_floor = -0x7FFFFFFF - 1;
  return level < k_floor ? static_cast<i32>(k_floor) : static_cast<i32>(level);
}

void Hearing::flood(const nav::RegionGraph& graph, u32 start, i64 budget_cm,
                    HearingResult& result) {
  const std::span<const nav::RegionNode> nodes = graph.nodes();
  // Grown when the graph's array is longer than it was, which is the world streaming in and not
  // an event: new entries carry stamp 0, which no flood has.
  if (reach_.size() < nodes.size()) reach_.resize(static_cast<u32>(nodes.size()));
  ++epoch_;
  heap_.clear();

  const Before before{nodes};
  // `std::push_heap` keeps the greatest at the front, so "greater" here is "settled later".
  const auto later = [&before](const Frontier& a, const Frontier& b) noexcept {
    return before(b.node, b.cost, b.openings, a.node, a.cost, a.openings);
  };

  reach_[start] = Reach{epoch_, 0, 0, 0};
  heap_.push_back(Frontier{0, 0, start});
  while (!heap_.empty()) {
    std::pop_heap(heap_.begin(), heap_.end(), later);
    const Frontier front = heap_.back();
    heap_.pop_back();
    Reach& here = reach_[front.node];
    // A region reached again by a shorter path leaves its earlier entry behind; skip those.
    if (here.settled != 0 || front.cost != here.cost || front.openings != here.openings) continue;
    if (result.visited >= config_.max_visits) {
      result.capped = true;
      break;
    }
    here.settled = 1;
    ++result.visited;

    const nav::RegionNode& from = nodes[front.node];
    const PointCm from_cm = to_cm(from.centroid);
    const u32 count = graph.neighbour_count(front.node);
    for (u32 slot = 0; slot < count; ++slot) {
      const u32 next = graph.neighbour(front.node, slot);
      const nav::RegionNode* to = graph.node(next);
      if (to == nullptr) continue;
      const i64 cost = front.cost + distance_cm(from_cm, to_cm(to->centroid));
      if (cost > budget_cm) continue;
      const u32 openings = front.openings + (is_opening(from, *to) ? 1u : 0u);
      Reach& there = reach_[next];
      if (there.stamp == epoch_) {
        if (there.settled != 0) continue;
        if (cost > there.cost || (cost == there.cost && openings >= there.openings)) continue;
      }
      there = Reach{epoch_, cost, openings, 0};
      heap_.push_back(Frontier{cost, openings, next});
      std::push_heap(heap_.begin(), heap_.end(), later);
    }
  }
}

HearingResult Hearing::resolve(const nav::RegionGraph& graph, const SoundSource& source,
                               std::span<const Listener> listeners, Vector<Heard>& out) {
  HearingResult result;
  if (!finite(source.position)) {
    result.refusal = Refusal::SourceNotFinite;
    return result;
  }
  const u32 start = graph.find_region(source.position);
  if (start == nav::k_invalid_region || graph.node(start) == nullptr) {
    result.refusal = Refusal::SourceOnNoRegion;
    return result;
  }

  // Who is asked at all. With nobody, there is no flood: no listeners, no work.
  u32 asked = 0;
  for (const Listener& listener : listeners) {
    if (!asks(listener.tier)) {
      ++result.not_asked;
    } else if (graph.node(listener.region) == nullptr ||
               (listener.region == start && !finite(listener.position))) {
      ++result.on_no_region;
    } else {
      ++asked;
    }
  }
  if (asked == 0) return result;

  const i64 budget = source.budget_cm;
  if (budget >= 0) flood(graph, start, budget, result);

  const PointCm source_cm = to_cm(source.position);
  const u32 first = out.size();
  for (const Listener& listener : listeners) {
    if (!asks(listener.tier) || graph.node(listener.region) == nullptr) continue;
    i64 path = 0;
    u32 openings = 0;
    bool reached = false;
    if (listener.region == start) {
      if (!finite(listener.position)) continue;
      // The source's own region: the straight distance, and only if the flood settled it.
      path = distance_cm(source_cm, to_cm(listener.position));
      reached = budget >= 0 && path <= budget && reach_[start].stamp == epoch_ &&
                reach_[start].settled != 0;
    } else if (budget >= 0) {
      const Reach& reach = reach_[listener.region];
      reached = reach.stamp == epoch_ && reach.settled != 0;
      path = reach.cost;
      openings = reach.openings;
    }
    const i32 level = reached ? level_after(source.loudness_cdb, path, openings) : 0;
    if (!reached || level < listener.threshold_cdb) {
      ++result.unheard;
      continue;
    }
    out.push_back(Heard{listener.id, level, static_cast<i32>(path)});
    ++result.heard;
  }
  std::sort(out.begin() + first, out.end(), [](const Heard& a, const Heard& b) noexcept {
    if (a.listener != b.listener) return a.listener < b.listener;
    if (a.loudness_cdb != b.loudness_cdb) return a.loudness_cdb < b.loudness_cdb;
    return a.path_cm < b.path_cm;
  });
  return result;
}

u64 hash_heard(u64 seed, const SoundSource& source, const HearingResult& result,
               std::span<const Heard> heard) noexcept {
  const PointCm at = to_cm(source.position);
  u64 h = seed;
  h = hash_combine(h, static_cast<u64>(at.x));
  h = hash_combine(h, static_cast<u64>(at.y));
  h = hash_combine(h, static_cast<u64>(at.z));
  h = hash_combine(h, static_cast<u64>(static_cast<u32>(source.loudness_cdb)));
  h = hash_combine(h, static_cast<u64>(static_cast<u32>(source.budget_cm)));
  h = hash_combine(h, (static_cast<u64>(result.refusal) << 1) | (result.capped ? 1u : 0u));
  h = hash_combine(h, heard.size());
  for (const Heard& one : heard) {
    h = hash_combine(h, one.listener);
    h = hash_combine(h, (static_cast<u64>(static_cast<u32>(one.loudness_cdb)) << 32) |
                            static_cast<u32>(one.path_cm));
  }
  return h;
}

}  // namespace engine::perception
