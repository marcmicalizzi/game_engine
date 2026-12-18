#include <domain/water_state/fall_link.h>

#include <cmath>

// A fall as a link (roadmap W255; docs/subsystems/water_state.md, "A fall as a link"). Only + - * /
// and sqrt decide anything here, every sum is taken in a fixed order (the ring's, oldest first; the
// feet's, by id), and the tree compiles with contraction off (ADR-0035), so a link given the same
// sums and ticks holds the same bytes on MSVC, GCC and Clang.

namespace engine::water_state {

namespace {

bool positive_finite(f64 x) noexcept { return x > 0.0 && std::isfinite(x); }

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

FallLink::FallLink(f64 delay, u32 entries) {
  valid_ = positive_finite(delay) && entries >= 2u;
  if (!valid_) return;
  delay_s_ = delay;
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

f64 FallLink::release(f64 tick_s) noexcept {
  if (!positive_finite(tick_s) || count_ == 0) return 0.0;
  f64 total = 0.0;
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
      e.left_m3 = 0.0;
      e.end_s = 0.0;
      e.span_s = 0.0;
    } else {
      // The window's share inside the tick, then the split: rest = fl(held - estimate), and
      // piece = fl(held - rest) is held - rest with no rounding (when the first subtraction is
      // exact the difference is the estimate itself; when it rounds, the estimate was under half
      // of held, so rest is at least held / 2 and Sterbenz's lemma makes the second exact). So
      // piece + rest == held in real arithmetic, and an entry's pieces add up to its sum exactly.
      f64 estimate = held * ((tick_s - begin) / e.span_s);
      estimate = estimate < held ? estimate : held;
      estimate = estimate > 0.0 ? estimate : 0.0;
      const f64 rest = held - estimate;
      piece = held - rest;
      e.left_m3 = rest;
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
  return total;
}

void FallLink::append(f64 volume_m3, f64 end_s, f64 span_s) noexcept {
  if (count_ < capacity_) {
    u32 slot = head_ + count_;
    if (slot >= capacity_) slot -= capacity_;
    ring_[slot] = Entry{volume_m3, end_s, span_s};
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
  append(lip_m3, delay_s_, tick_s);
  return true;
}

bool FallLink::fill(f64 discharge_m3_per_s) noexcept {
  if (!valid_ || count_ != 0 || !std::isfinite(discharge_m3_per_s) || discharge_m3_per_s < 0.0)
    return false;
  if (discharge_m3_per_s == 0.0) return true;
  // What left the lip over the delay before the wake, landing over the delay after it.
  const f64 volume = discharge_m3_per_s * delay_s_;
  ledger_.filled_m3 += volume;
  append(volume, delay_s_, delay_s_);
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
  const usize slots = source_m_per_s.size();
  bool lands = false;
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
  if (!lands) return true;
  if (!positive_finite(tick_s) || !positive_finite(cell_area_m2)) return false;
  // Ascending id: each round takes the smallest id above the last one taken (the ids are
  // distinct), so the additions into a shared cell come in one order whatever the list's.
  bool taken_any = false;
  u64 last_id = 0;
  for (usize round = 0; round < feet.size(); ++round) {
    const Foot* next = nullptr;
    for (const Foot& foot : feet) {
      if (taken_any && foot.id <= last_id) continue;
      if (next == nullptr || foot.id < next->id) next = &foot;
    }
    if (next == nullptr) break;
    taken_any = true;
    last_id = next->id;
    if (next->volume_m3 == 0.0) continue;
    const f64 rate =
        next->volume_m3 / (static_cast<f64>(next->cells.size()) * cell_area_m2 * tick_s);
    for (const u32 cell : next->cells)
      source_m_per_s[cell] += rate;
  }
  return true;
}

}  // namespace engine::water_state
