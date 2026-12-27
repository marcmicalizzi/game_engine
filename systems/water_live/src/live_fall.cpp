// A fall between two tiled areas (roadmap W255; docs/subsystems/water_live.md, "A fall's two
// ends"): the reference's join and the sleeping end's three policies.

#include <core/base/assert.h>
#include <foundation/tunables/tunables.h>
#include <systems/water_live/live_fall.h>

#include <algorithm>
#include <cmath>
#include <utility>

namespace engine::water_live {

namespace {

using water_state::FootToe;
using water_state::SleepingEnd;

// SleepingEnd's order (tunables::Enum: choice i is enumerator value i).
constexpr const char* k_sleeping_end_choices[] = {"seam_count", "wake_both", "both_awake"};
tunables::Enum<SleepingEnd> g_sleeping_end{
    "water_live.fall.sleeping_end", SleepingEnd::seam_count, k_sleeping_end_choices,
    "What a live fall does where one of its two ends sleeps (W255): seam_count counts the landing "
    "water against the sleeping foot, which wakes by need; wake_both wakes the two ends together; "
    "both_awake carries the lip's live water only while both are awake"};

// FootToe's order.
constexpr const char* k_foot_toe_choices[] = {"jet", "toe", "pool"};
tunables::Enum<FootToe> g_foot_toe{
    "water_live.fall.toe", FootToe::jet, k_foot_toe_choices,
    "What a live fall's foot is given beside the jet's own momentum (W377), read when the fall is "
    "made: jet gives nothing, so a shallow floor runs out near critical; toe gives the wall's push "
    "that makes the run-out Rand's toe; pool gives the push of Rand's water behind the nappe. The "
    "two part under a critical depth of about 0.08 of the drop"};

bool fail(std::string* error, const char* why) {
  if (error != nullptr) *error = why;
  return false;
}

}  // namespace

SleepingEnd fall_sleeping_end() noexcept { return g_sleeping_end.get(); }

FootToe fall_foot_toe() noexcept { return g_foot_toe.get(); }

bool LiveFall::create(const LiveFallDesc& desc, std::string* error) {
  if (desc.upper == nullptr || desc.lower == nullptr || desc.upper == desc.lower)
    return fail(error, "a live fall joins two areas");
  if (desc.side >= 4) return fail(error, "a live fall's lip is one of an area's four sides");
  if (desc.cells.empty()) return fail(error, "a live fall needs cells to land in");
  const DomainDesc& pool = desc.lower->desc();
  const u32 pool_cells = pool.grid.nx * pool.grid.ny;
  for (const u32 cell : desc.cells)
    if (cell >= pool_cells) return fail(error, "a live fall's foot lies outside its lower area");
  const f64 length = desc.direction_x * desc.direction_x + desc.direction_z * desc.direction_z;
  if (!(std::fabs(length - 1.0) <= 1e-6))
    return fail(error, "a live fall's direction is not a unit vector");
  if (!(desc.solved_m3s > 0.0) || !std::isfinite(desc.solved_m3s) || !(desc.width_m > 0.0) ||
      !std::isfinite(desc.width_m))
    return fail(error, "a live fall needs a solved discharge and a width");
  // The critical depth of the solved discharge, from the brink's speed so that no cube root is
  // taken twice: v_b = q / (0.715 d_c), and the critical section's own speed is 0.715 of that.
  const f64 q = desc.solved_m3s / desc.width_m;
  const f64 critical_speed = 0.715 * water_state::brink_speed_m_per_s(q, desc.gravity);
  const f64 critical_depth = critical_speed > 0.0 ? q / critical_speed : 0.0;
  if (!(critical_depth > 0.0) || !water_state::is_free_fall(desc.drop_m, critical_depth))
    return fail(error, "a live fall's drop is under three critical depths");
  // Kept apart until nothing can refuse it: a fall already made keeps its own cells.
  Vector<u32> back;
  if (desc.toe != FootToe::jet) {
    if (!(desc.wall_m > 0.0) || !std::isfinite(desc.wall_m))
      return fail(error, "a live fall whose foot takes the toe's branch needs its wall's height");
    if (!water_state::foot_back_cells({desc.cells.data(), desc.cells.size()}, pool.grid.nx,
                                      pool.grid.ny, desc.direction_x, desc.direction_z, back))
      return fail(error, "a live fall's foot has no cells behind it");
  }
  const f64 delay = water_state::free_fall_delay_s(desc.drop_m, desc.gravity);
  desc_ = desc;
  back_cells_ = std::move(back);
  behind_m_.clear();
  behind_m_.resize(back_cells_.size());
  link_.emplace(delay, water_state::fall_ring_ticks(delay, desc.lowest_rate),
                water_state::FallLip{desc.width_m, desc.gravity});
  if (!link_->valid()) return fail(error, "a live fall's link has no delay");

  // The lip's tiles and each one's share of the solved discharge, as the baked answer crosses it.
  lip_tiles_.clear();
  lip_solved_m3s_.clear();
  f64 baked = 0.0;
  for (u32 i = 0; i < desc.upper->tile_count(); ++i) {
    if (!desc.upper->on_edge(i, desc.side)) continue;
    const f64 out = desc.upper->baked_out_m3s(i, desc.side);
    lip_tiles_.push_back(i);
    lip_solved_m3s_.push_back(out > 0.0 ? out : 0.0);
    baked += out > 0.0 ? out : 0.0;
  }
  for (f64& share : lip_solved_m3s_)
    share = baked > 0.0 ? desc.solved_m3s * (share / baked)
                        : desc.solved_m3s / static_cast<f64>(lip_tiles_.size());

  // The foot's tiles, and the baked water there that a need is read against.
  foot_tiles_.clear();
  f64 depth = 0.0;
  for (const u32 cell : desc.cells) {
    depth += pool.depth_m[cell];
    const u32 tile = desc.lower->tile_of_cell(cell);
    if (std::find(foot_tiles_.begin(), foot_tiles_.end(), tile) == foot_tiles_.end())
      foot_tiles_.push_back(tile);
  }
  foot_depth_m_ = depth / static_cast<f64>(desc.cells.size());
  const f64 area = static_cast<f64>(pool.grid.cell_m) * static_cast<f64>(pool.grid.cell_m);
  foot_wet_m2_ = 0.0;
  for (const u32 tile : foot_tiles_) {
    const TileRect r = desc.lower->rect(tile);
    for (u32 y = r.y0; y < r.y0 + r.ny; ++y)
      for (u32 x = r.x0; x < r.x0 + r.nx; ++x)
        if (pool.depth_m[y * pool.grid.nx + x] >= k_settle_floor_m) foot_wet_m2_ += area;
  }
  deep_foot_ = foot_depth_m_ >= water_state::plunge_pool_depth_m(desc.drop_m, critical_depth);
  desc.lower->accept_feet();
  desc.upper->accept_lip(desc.side);
  account_ = {};
  landed_m3_ = 0.0;
  resting_s_ = 0.0;
  foot_gathered_m3_ = 0.0;
  running_ = false;
  foot_was_awake_ = false;
  return true;
}

bool LiveFall::lip_awake() const noexcept {
  for (const u32 tile : lip_tiles_)
    if (desc_.upper->awake(tile)) return true;
  return false;
}

bool LiveFall::foot_awake() const noexcept {
  for (const u32 tile : foot_tiles_)
    if (desc_.lower->awake(tile)) return true;
  return false;
}

f64 LiveFall::save() noexcept {
  if (!running_) return 0.0;
  const f64 dropped = link_->drop();
  account_.saved_m3 += dropped;
  running_ = false;
  resting_s_ = 0.0;
  return dropped;
}

// The toe's branch of what has just landed (W377), from the depths behind the foot as the tick
// finds them. A foot whose tile sleeps reads the baked answer there and is given nothing.
void LiveFall::land_toe(const water_state::Foot& foot, f64 tick_s) {
  const DomainDesc& pool = desc_.lower->desc();
  const u32 nx = pool.grid.nx;
  for (u32 k = 0; k < back_cells_.size(); ++k) {
    const u32 at = desc_.cells[k];
    const u32 back = back_cells_[k];
    behind_m_[k] = water_state::foot_behind_m(
        pool.bed_m[at], desc_.lower->depth(at % nx, at / nx), pool.bed_m[back],
        desc_.lower->depth(back % nx, back / nx));
  }
  const water_state::FootWall wall{desc_.toe, desc_.wall_m, desc_.width_m, desc_.gravity};
  const bool taken =
      desc_.lower->land_toe(foot, wall, {behind_m_.data(), behind_m_.size()}, tick_s);
  ENGINE_VERIFY(taken, "water_live: a fall's toe was refused by its lower area");
}

void LiveFall::before_step(const TileTick& t, SleepingEnd policy) {
  landed_m3_ = 0.0;
  bool lip = lip_awake();
  bool foot = foot_awake();
  if (policy == SleepingEnd::wake_both) {
    // An end that woke this tick wakes the other at the same tick, before either steps. The foot
    // stays awake while the lip is; the lip retires by its own settling, so the two do not hold
    // each other awake for ever.
    if (foot && !foot_was_awake_ && !lip)
      for (const u32 tile : lip_tiles_)
        desc_.upper->wake(tile, TileWake::need);
    lip = lip_awake();
    if (lip)
      for (const u32 tile : foot_tiles_) {
        desc_.lower->wake(tile, TileWake::need);  // nothing on a tile already awake
        desc_.lower->hold_linked(tile);
      }
    foot = foot_awake();
  }
  foot_was_awake_ = foot;
  if (!running_) {
    if (!lip && !foot) return;  // both ends are the baked answer, which carries the fall itself
    // A woken link carries the baked answer's water in the air (ADR-0080's fourth decision).
    link_->fill(desc_.solved_m3s);
    running_ = true;
    resting_s_ = 0.0;
  }
  if (!(t.length_s > 0.0)) return;
  ++account_.ticks[(lip ? 1u : 0u) + (foot ? 2u : 0u)];
  const water_state::Landing landing = link_->land(t.length_s);
  landed_m3_ = landing.volume_m3;
  water_state::Foot at;
  at.id = desc_.id;
  at.cells = {desc_.cells.data(), desc_.cells.size()};
  at.volume_m3 = landing.volume_m3;
  at.momentum_m4_per_s = landing.momentum_m4_per_s;
  at.direction_x = desc_.direction_x;
  at.direction_y = desc_.direction_z;
  const f64 asleep = foot ? desc_.lower->asleep_share(at.cells) : 1.0;
  if (asleep < 1.0) {
    // create() checked the cells and the direction, and a link lands no negative water or momentum.
    const bool taken = desc_.lower->land(at, t.length_s);
    ENGINE_VERIFY(taken, "water_live: a fall's landing was refused by its lower area");
    if (desc_.toe != FootToe::jet) land_toe(at, t.length_s);
  }
  account_.landed_awake_m3 += landing.volume_m3 * (1.0 - asleep);
  account_.landed_asleep_m3 += landing.volume_m3 * asleep;
  const f64 over = (landing.volume_m3 - desc_.solved_m3s * t.length_s) * asleep;
  account_.foot_count_m3 += over;
  // The need reads what has gathered since the foot last slept; the account keeps all of it.
  foot_gathered_m3_ = asleep > 0.0 ? foot_gathered_m3_ + over : 0.0;
  if (lip || foot) {
    resting_s_ = 0.0;
    return;
  }
  // Both ends asleep: the ring takes the solved discharge until everything live has landed, one
  // delay of state time later, and what is in the air then is the baked answer's.
  resting_s_ += t.length_s;
  if (resting_s_ >= link_->delay_s()) {
    account_.rested_m3 += link_->drop();
    running_ = false;
  }
}

// Whether what lands on a sleeping foot is more, or less, than the baked answer there can stand for
// (ADR-0083's fifth decision, W176's bound on the baked depth E): the long wave the discharge's
// change sends over the pool, |dq| / sqrt(g E) high (live-falls-grounding.md, "The foot"), or the
// count so far spread over the baked water of the foot's tiles.
bool LiveFall::foot_needed(f64 landed_m3, f64 tick_s) const noexcept {
  const f64 bound = std::max(k_settle_fraction * foot_depth_m_, k_settle_floor_m);
  const f64 change = std::fabs(landed_m3 / tick_s - desc_.solved_m3s) / desc_.width_m;
  const f64 deep = std::max(foot_depth_m_, k_settle_floor_m);
  if (change > bound * std::sqrt(desc_.gravity * deep)) return true;
  return std::fabs(foot_gathered_m3_) > bound * foot_wet_m2_;
}

void LiveFall::after_step(const TileTick& t, SleepingEnd policy) {
  if (!running_ || !(t.length_s > 0.0)) return;
  const bool foot = foot_awake();
  f64 live = 0.0;
  f64 solved_awake = 0.0;
  f64 solved_asleep = 0.0;
  for (u32 k = 0; k < lip_tiles_.size(); ++k) {
    const f64 solved = lip_solved_m3s_[k] * t.length_s;
    if (desc_.upper->awake(lip_tiles_[k])) {
      live += desc_.upper->lip_out_m3(lip_tiles_[k], desc_.side);
      solved_awake += solved;
    } else {
      solved_asleep += solved;
    }
  }
  if (policy == SleepingEnd::both_awake && !foot) {
    // The fall is the baked one until both its ends are live: what the lip let out beyond it is
    // the lip's own count, as a stage seam's would be.
    account_.lip_count_m3 += live - solved_awake;
    live = 0.0;
    solved_asleep += solved_awake;
  }
  account_.live_in_m3 += live;
  account_.solved_in_m3 += solved_asleep;
  link_->push(live + solved_asleep, t.length_s);
  if (policy != SleepingEnd::seam_count || t.tick % k_check_ticks != 0) return;
  bool needed = false;
  for (const u32 tile : foot_tiles_) {
    if (desc_.lower->awake(tile)) continue;
    if (!foot_needed(landed_m3_, t.length_s)) break;
    desc_.lower->need(tile, t.tick);
    needed = true;
  }
  account_.needs += needed ? 1u : 0u;
}

bool tick_falls(std::span<TiledArea* const> areas, std::span<LiveFall* const> falls,
                const TileTick& t, SleepingEnd policy) {
  for (usize a = 0; a < falls.size(); ++a)
    for (usize b = a + 1; b < falls.size(); ++b)
      if (falls[a]->id() == falls[b]->id()) return false;
  for (TiledArea* area : areas)
    area->begin_tick(t);
  // Ascending id: each round takes the smallest id above the last one taken.
  LiveFall* last = nullptr;
  for (usize round = 0; round < falls.size(); ++round) {
    LiveFall* next = nullptr;
    for (LiveFall* fall : falls) {
      if (last != nullptr && fall->id() <= last->id()) continue;
      if (next == nullptr || fall->id() < next->id()) next = fall;
    }
    next->before_step(t, policy);
    last = next;
  }
  for (TiledArea* area : areas)
    area->finish_tick(t);
  for (LiveFall* fall : falls)
    fall->after_step(t, policy);
  return true;
}

bool landing_cells(const DomainDesc& lower, f64 x, f64 z, f64 direction_x, f64 direction_z,
                   f64 width_m, Vector<u32>& out) {
  out.clear();
  const f64 cell = static_cast<f64>(lower.grid.cell_m);
  if (!(cell > 0.0) || !(width_m > 0.0) || !std::isfinite(width_m)) return false;
  // Points along the line across the flow, an eighth of a cell apart: every cell it crosses over
  // more than that holds one.
  const u32 steps = static_cast<u32>(std::ceil(8.0 * width_m / cell));
  for (u32 k = 0; k < steps; ++k) {
    const f64 along = ((static_cast<f64>(k) + 0.5) / steps - 0.5) * width_m;
    const f64 px = (x - direction_z * along - lower.grid.origin.x) / cell;
    const f64 pz = (z + direction_x * along - lower.grid.origin.z) / cell;
    if (!(px >= 0.0) || !(pz >= 0.0) || !(px < lower.grid.nx) || !(pz < lower.grid.ny)) continue;
    const u32 i = static_cast<u32>(pz) * lower.grid.nx + static_cast<u32>(px);
    if (std::find(out.begin(), out.end(), i) == out.end()) out.push_back(i);
  }
  std::sort(out.begin(), out.end());
  return !out.empty();
}

}  // namespace engine::water_live
