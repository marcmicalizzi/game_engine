#include <core/math/deterministic.h>
#include <domain/water_state/fall_link.h>

#include <cmath>

// A fall as a link (roadmap W255; docs/subsystems/water_state.md, "A fall as a link"). Only + - * /,
// sqrt and core/math's deterministic log and exp decide anything here, every sum is taken in a
// fixed order (the ring's, oldest first; the feet's, by id), and the tree compiles with contraction
// off (ADR-0035), so a link given the same sums and ticks holds the same bytes on MSVC, GCC and
// Clang.

namespace engine::water_state {

namespace {

// Rouse's brink depth over the critical depth (live-falls-grounding.md, the sources' table).
constexpr f64 k_brink_over_critical = 0.715;
// Rand's sequent depth, y_2 = 1.66 H (d_c / H)^0.81 (the same table).
constexpr f64 k_rand_sequent = 1.66;
constexpr f64 k_rand_sequent_power = 0.81;

bool positive_finite(f64 x) noexcept { return x > 0.0 && std::isfinite(x); }

// The part of `held` that lands and the part that stays, when `share` of it is due: rest =
// fl(held - estimate), and landed = fl(held - rest) is held - rest with no rounding (when the first
// subtraction is exact the difference is the estimate itself; when it rounds, the estimate was
// under half of held, so rest is at least held / 2 and Sterbenz's lemma makes the second exact). So
// landed + rest == held in real arithmetic, and an entry's pieces add up to its sum exactly.
struct Split {
  f64 landed;
  f64 rest;
};
Split split(f64 held, f64 share) noexcept {
  f64 estimate = held * share;
  estimate = estimate < held ? estimate : held;
  estimate = estimate > 0.0 ? estimate : 0.0;
  const f64 rest = held - estimate;
  return {held - rest, rest};
}

// Whether the feet may be added over `slots` cells: every one names cells the array has, water
// names a cell, no two share an id. `lands` says whether any carries water.
bool feet_fit(std::span<const Foot> feet, usize slots, bool& lands) noexcept {
  lands = false;
  for (usize a = 0; a < feet.size(); ++a) {
    const Foot& foot = feet[a];
    if (!std::isfinite(foot.volume_m3) || foot.volume_m3 < 0.0) return false;
    if (foot.volume_m3 > 0.0 && foot.cells.empty()) return false;
    for (const u32 cell : foot.cells)
      if (cell >= slots) return false;
    for (usize b = a + 1; b < feet.size(); ++b)
      if (feet[b].id == foot.id) return false;
    lands = lands || foot.volume_m3 > 0.0;
  }
  return true;
}

// The foot with the smallest id above `last`'s, or the smallest of all for a null `last`: walked
// from null it gives each foot once in ascending id (the ids are distinct), whatever the list's
// order, so the additions into a shared cell come in one order.
const Foot* next_foot(std::span<const Foot> feet, const Foot* last) noexcept {
  const Foot* next = nullptr;
  for (const Foot& foot : feet) {
    if (last != nullptr && foot.id <= last->id) continue;
    if (next == nullptr || foot.id < next->id) next = &foot;
  }
  return next;
}

}  // namespace

f64 free_fall_delay_s(f64 drop_m, f64 gravity) noexcept {
  if (!positive_finite(drop_m) || !positive_finite(gravity)) return 0.0;
  return std::sqrt(2.0 * drop_m / gravity);
}

f64 film_delay_s(f64 face_length_m, f64 film_speed_m_per_s) noexcept {
  if (!positive_finite(face_length_m) || !positive_finite(film_speed_m_per_s)) return 0.0;
  return face_length_m / film_speed_m_per_s;
}

f64 critical_discharge_m2_per_s(f64 energy_head_m, f64 gravity) noexcept {
  if (!positive_finite(energy_head_m) || !positive_finite(gravity)) return 0.0;
  // Critical depth 2E/3 (the critical edge's ghost, water_state.cpp), q = sqrt(g d) d.
  const f64 depth = 2.0 * energy_head_m / 3.0;
  return std::sqrt(gravity * depth) * depth;
}

f64 brink_speed_m_per_s(f64 q_m2_per_s, f64 gravity) noexcept {
  if (!positive_finite(q_m2_per_s) || !positive_finite(gravity)) return 0.0;
  // The critical section's speed is (g q)^(1/3); the brink is thinner, so its water is faster.
  const f64 cubed = gravity * q_m2_per_s;
  if (!positive_finite(cubed)) return 0.0;
  return det::exp(det::log(cubed) / 3.0) / k_brink_over_critical;
}

f64 plunge_pool_depth_m(f64 drop_m, f64 critical_depth_m) noexcept {
  if (!positive_finite(drop_m) || !positive_finite(critical_depth_m)) return 0.0;
  const f64 ratio = critical_depth_m / drop_m;
  if (!positive_finite(ratio)) return 0.0;
  return k_rand_sequent * drop_m * det::exp(k_rand_sequent_power * det::log(ratio));
}

bool is_free_fall(f64 drop_m, f64 critical_depth_m) noexcept {
  if (!positive_finite(drop_m) || !(critical_depth_m >= 0.0) || !std::isfinite(critical_depth_m))
    return false;
  return drop_m >= 3.0 * critical_depth_m;
}

u32 fall_ring_ticks(f64 delay_s, f64 lowest_rate) noexcept {
  if (!positive_finite(delay_s) || !positive_finite(lowest_rate)) return 2u;
  const f64 ticks = delay_s * 60.0 / lowest_rate;
  if (!(ticks < 4.0e9)) return 4000000002u;
  return static_cast<u32>(ticks) + 2u;
}

FallLink::FallLink(f64 delay, u32 entries, const FallLip& lip) {
  valid_ = positive_finite(delay) && entries >= 2u;
  if (!valid_) return;
  delay_s_ = delay;
  lip_ = lip;
  capacity_ = entries;
  ring_.resize(entries);
}

f64 FallLink::store_m3() const noexcept {
  f64 sum = 0.0;
  for (u32 k = 0; k < count_; ++k) {
    u32 slot = head_ + k;
    if (slot >= capacity_) slot -= capacity_;
    sum += ring_[slot].left_m3;
  }
  return sum;
}

f64 FallLink::store_momentum_m4_per_s() const noexcept {
  f64 sum = 0.0;
  for (u32 k = 0; k < count_; ++k) {
    u32 slot = head_ + k;
    if (slot >= capacity_) slot -= capacity_;
    sum += ring_[slot].momentum_m4_per_s;
  }
  return sum;
}

// What `volume_m3` leaving over `over_s` seconds carries along the flow, over the density: its
// volume at the speed its own discharge a metre leaves the brink with.
f64 FallLink::brink_momentum(f64 volume_m3, f64 over_s) const noexcept {
  if (!positive_finite(lip_.width_m)) return 0.0;
  return volume_m3 * brink_speed_m_per_s(volume_m3 / (over_s * lip_.width_m), lip_.gravity);
}

Landing FallLink::land(f64 tick_s) noexcept {
  if (!positive_finite(tick_s) || count_ == 0) return {};
  f64 total = 0.0;
  f64 momentum = 0.0;
  f64 lost = 0.0;  // what the pieces' sum rounded away, by Knuth's two-sum
  for (u32 k = 0; k < count_; ++k) {
    u32 slot = head_ + k;
    if (slot >= capacity_) slot -= capacity_;
    Entry& e = ring_[slot];
    if (e.span_s == 0.0) continue;  // wholly landed, leaving from the head below
    const f64 begin = e.end_s - e.span_s;
    if (begin >= tick_s) {
      // Still wholly in the air at the tick's end: its window comes a tick nearer.
      e.end_s -= tick_s;
      continue;
    }
    const f64 held = e.left_m3;
    // A window that starts before this tick is overdue: its tick was longer than the delay, and
    // water cannot land in the tick it left. It lands now, counted late.
    const f64 overdue = begin < 0.0 ? (-begin < e.span_s ? -begin / e.span_s : 1.0) : 0.0;
    f64 piece = held;
    if (e.end_s <= tick_s) {
      momentum += e.momentum_m4_per_s;
      e = Entry{};
    } else {
      // The window's share inside the tick, of the water and of its momentum alike.
      const f64 share = (tick_s - begin) / e.span_s;
      const Split water = split(held, share);
      const Split carried = split(e.momentum_m4_per_s, share);
      piece = water.landed;
      momentum += carried.landed;
      e.left_m3 = water.rest;
      e.momentum_m4_per_s = carried.rest;
      e.span_s = e.end_s - tick_s;
      e.end_s = e.span_s;
    }
    if (overdue > 0.0) ledger_.late_m3 += held * overdue;
    const f64 sum = total + piece;
    const f64 piece_part = sum - total;
    const f64 total_part = sum - piece_part;
    lost += (total - total_part) + (piece - piece_part);
    total = sum;
  }
  // Windows are ordered and end in order, so what has wholly landed is the ring's oldest.
  while (count_ > 0 && ring_[head_].span_s == 0.0) {
    ring_[head_] = Entry{};
    head_ = head_ + 1 == capacity_ ? 0u : head_ + 1;
    --count_;
  }
  ledger_.out_m3 += total;
  ledger_.roundoff_m3 += lost;
  return Landing{total, momentum};
}

void FallLink::append(f64 volume_m3, f64 momentum_m4_per_s, f64 end_s, f64 span_s) noexcept {
  if (count_ < capacity_) {
    u32 slot = head_ + count_;
    if (slot >= capacity_) slot -= capacity_;
    ring_[slot] = Entry{volume_m3, end_s, span_s, momentum_m4_per_s};
    ++count_;
    return;
  }
  // Full (a world rate under the one the ring was sized for): the newest entry takes the sum, its
  // window stretched over both windows, so no water is lost and its landing is smeared by at most
  // that span. The sum's rounding is counted by Knuth's two-sum, exact with contraction off.
  u32 slot = head_ + count_ - 1;
  if (slot >= capacity_) slot -= capacity_;
  Entry& newest = ring_[slot];
  const f64 newest_begin = newest.end_s - newest.span_s;
  const f64 own_begin = end_s - span_s;
  const f64 begin = newest_begin < own_begin ? newest_begin : own_begin;
  const f64 sum = newest.left_m3 + volume_m3;
  const f64 b_part = sum - newest.left_m3;
  const f64 a_part = sum - b_part;
  const f64 lost = (newest.left_m3 - a_part) + (volume_m3 - b_part);
  newest.left_m3 = sum;
  newest.momentum_m4_per_s += momentum_m4_per_s;
  newest.end_s = end_s;
  newest.span_s = end_s - begin;
  ledger_.roundoff_m3 += lost;
  ++ledger_.merges;
}

bool FallLink::push(f64 lip_m3, f64 tick_s) noexcept {
  if (!std::isfinite(lip_m3)) return false;
  if (lip_m3 < 0.0) {
    ledger_.backflow_m3 -= lip_m3;
    return false;
  }
  if (lip_m3 == 0.0) return true;
  if (!valid_ || !positive_finite(tick_s)) {
    ledger_.refused_m3 += lip_m3;
    return false;
  }
  ledger_.in_m3 += lip_m3;
  // The tick's sum left evenly over [-tick_s, 0) before the next tick, so it lands over
  // [delay - tick_s, delay) from that tick's start.
  append(lip_m3, brink_momentum(lip_m3, tick_s), delay_s_, tick_s);
  return true;
}

bool FallLink::fill(f64 discharge_m3_per_s) noexcept {
  if (!valid_ || count_ != 0 || !std::isfinite(discharge_m3_per_s) || discharge_m3_per_s < 0.0)
    return false;
  if (discharge_m3_per_s == 0.0) return true;
  // What left the lip over the delay before the wake, landing over the delay after it.
  const f64 volume = discharge_m3_per_s * delay_s_;
  ledger_.filled_m3 += volume;
  append(volume, brink_momentum(volume, delay_s_), delay_s_, delay_s_);
  return true;
}

f64 FallLink::drop() noexcept {
  const f64 held = store_m3();
  for (u32 k = 0; k < count_; ++k) {
    u32 slot = head_ + k;
    if (slot >= capacity_) slot -= capacity_;
    ring_[slot] = Entry{};
  }
  head_ = 0;
  count_ = 0;
  ledger_.dropped_m3 += held;
  return held;
}

bool add_foot_sources(std::span<const Foot> feet, f64 tick_s, f64 cell_area_m2,
                      std::span<f64> source_m_per_s) noexcept {
  bool lands = false;
  if (!feet_fit(feet, source_m_per_s.size(), lands)) return false;
  if (!lands) return true;
  if (!positive_finite(tick_s) || !positive_finite(cell_area_m2)) return false;
  for (const Foot* foot = next_foot(feet, nullptr); foot != nullptr; foot = next_foot(feet, foot)) {
    if (foot->volume_m3 == 0.0) continue;
    const f64 rate =
        foot->volume_m3 / (static_cast<f64>(foot->cells.size()) * cell_area_m2 * tick_s);
    for (const u32 cell : foot->cells)
      source_m_per_s[cell] += rate;
  }
  return true;
}

bool add_foot_momentum(std::span<const Foot> feet, f64 tick_s, f64 cell_area_m2,
                       std::span<f64> momentum_x_m2_per_s2,
                       std::span<f64> momentum_y_m2_per_s2) noexcept {
  if (momentum_x_m2_per_s2.size() != momentum_y_m2_per_s2.size()) return false;
  bool lands = false;
  if (!feet_fit(feet, momentum_x_m2_per_s2.size(), lands)) return false;
  for (const Foot& foot : feet)
    if (!std::isfinite(foot.momentum_m4_per_s) || foot.momentum_m4_per_s < 0.0 ||
        !std::isfinite(foot.direction_x) || !std::isfinite(foot.direction_y))
      return false;
  if (!lands) return true;
  if (!positive_finite(tick_s) || !positive_finite(cell_area_m2)) return false;
  for (const Foot* foot = next_foot(feet, nullptr); foot != nullptr; foot = next_foot(feet, foot)) {
    if (foot->volume_m3 == 0.0 || foot->momentum_m4_per_s == 0.0) continue;
    const f64 rate =
        foot->momentum_m4_per_s / (static_cast<f64>(foot->cells.size()) * cell_area_m2 * tick_s);
    const f64 along_x = rate * foot->direction_x;
    const f64 along_y = rate * foot->direction_y;
    for (const u32 cell : foot->cells) {
      momentum_x_m2_per_s2[cell] += along_x;
      momentum_y_m2_per_s2[cell] += along_y;
    }
  }
  return true;
}

// ---- the ring's windows alone ------------------------------------------------------------------

FallWindows::FallWindows(f64 delay, u32 entries) {
  valid_ = positive_finite(delay) && entries >= 2u;
  if (!valid_) return;
  delay_s_ = delay;
  capacity_ = entries;
  ring_.resize(entries);
}

FallPlan FallWindows::land(f64 tick_s) noexcept {
  FallPlan plan;
  plan.first = head_;
  if (!positive_finite(tick_s) || count_ == 0) return plan;
  // FallLink::land's walk, its windows' arithmetic and nothing else.
  for (u32 k = 0; k < count_; ++k) {
    u32 slot = head_ + k;
    if (slot >= capacity_) slot -= capacity_;
    Window& w = ring_[slot];
    const f64 begin = w.end_s - w.span_s;
    if (w.end_s <= tick_s && plan.split == 0) {
      w = Window{};
      ++plan.whole;
      continue;
    }
    if (begin >= tick_s || plan.split == 2) {
      w.end_s -= tick_s;
      continue;
    }
    plan.share[plan.split++] = (tick_s - begin) / w.span_s;
    w.span_s = w.end_s - tick_s;
    w.end_s = w.span_s;
  }
  for (u32 k = 0; k < plan.whole; ++k)
    head_ = head_ + 1 == capacity_ ? 0u : head_ + 1;
  count_ -= plan.whole;
  return plan;
}

FallSlot FallWindows::append(f64 end_s, f64 span_s) noexcept {
  FallSlot out;
  if (count_ < capacity_) {
    out.slot = head_ + count_;
    if (out.slot >= capacity_) out.slot -= capacity_;
    ring_[out.slot] = Window{end_s, span_s};
    ++count_;
    return out;
  }
  out.slot = head_ + count_ - 1;
  if (out.slot >= capacity_) out.slot -= capacity_;
  out.merge = true;
  Window& newest = ring_[out.slot];
  const f64 newest_begin = newest.end_s - newest.span_s;
  const f64 own_begin = end_s - span_s;
  const f64 begin = newest_begin < own_begin ? newest_begin : own_begin;
  newest.end_s = end_s;
  newest.span_s = end_s - begin;
  return out;
}

bool FallWindows::push(f64 tick_s, FallSlot& out) noexcept {
  if (!valid_ || !positive_finite(tick_s)) return false;
  out = append(delay_s_, tick_s);
  return true;
}

bool FallWindows::fill(FallSlot& out) noexcept {
  if (!valid_ || count_ != 0) return false;
  out = append(delay_s_, delay_s_);
  return true;
}

void FallWindows::clear() noexcept {
  for (Window& w : ring_)
    w = Window{};
  head_ = 0;
  count_ = 0;
}

}  // namespace engine::water_state
