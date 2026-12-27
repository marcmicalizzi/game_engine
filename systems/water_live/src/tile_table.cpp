// The tiles' table, the host's half (roadmap W253; docs/experiments/water-tiles.md, "The card's
// table").

#include <core/base/assert.h>
#include <systems/water_live/tile_table.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>

namespace engine::water_live {

// shaders/water_tiles.slang's own copies of these: a change here is a change there.
static_assert(k_tile_cells == 64 && k_page_plane == 4096 && k_page_copy == 16384);
static_assert(k_page_baked == 45184);
static_assert(u64{k_page_baked} * sizeof(f32) == 180736);  // TiledArea::card_tile_bytes
static_assert(k_edge_west == 0 && k_edge_east == 1 && k_edge_south == 2 && k_edge_north == 3);
static_assert(offsetof(TileEntry, nx) == 8 && offsetof(TileEntry, awake) == 16 &&
              offsetof(TileEntry, copy) == 20 && offsetof(TileEntry, tick_hi) == 28);
static_assert(offsetof(TileChange, tile) == 8 && offsetof(TileChange, kind) == 12 &&
              offsetof(TileChange, nx) == 16 && offsetof(TileChange, tick_hi) == 28);
static_assert(offsetof(TileReading, flags) == 12 && offsetof(TileReading, speed_x) == 16 &&
              offsetof(TileReading, most_over_m) == 24 && offsetof(TileReading, wet_cells) == 28);

namespace {

u32 low(u64 tick) noexcept { return static_cast<u32>(tick & 0xffffffffu); }
u32 high(u64 tick) noexcept { return static_cast<u32>(tick >> 32); }

}  // namespace

bool TileTable::create(const DomainDesc& desc, std::string* error) {
  const auto fail = [error](const char* why) {
    if (error != nullptr) *error = why;
    return false;
  };
  if (desc.grid.nx == 0 || desc.grid.ny == 0 || !(desc.grid.cell_m > 0.0f))
    return fail("a tiled area needs a grid of at least one cell");
  const f64 cell = static_cast<f64>(desc.grid.cell_m);
  const f64 corner[2] = {desc.grid.origin.x / cell, desc.grid.origin.z / cell};
  u32 offset[2] = {0, 0};
  for (u32 a = 0; a < 2; ++a) {
    const f64 whole = std::round(corner[a]);
    if (std::fabs(corner[a] - whole) > 1e-6)
      return fail("a tiled area's corner is not on the world's grid of its cells");
    const f64 m = whole - std::floor(whole / k_tile_cells) * k_tile_cells;
    offset[a] = static_cast<u32>(m) % k_tile_cells;
  }
  cell_m_ = cell;
  origin_x_ = desc.grid.origin.x;
  origin_z_ = desc.grid.origin.z;
  nx_ = desc.grid.nx;
  ny_ = desc.grid.ny;
  off_x_ = offset[0];
  off_y_ = offset[1];
  tiles_x_ = (nx_ + off_x_ + k_tile_cells - 1) / k_tile_cells;
  tiles_y_ = (ny_ + off_y_ + k_tile_cells - 1) / k_tile_cells;
  const u32 count = tile_count();
  tiles_.clear();
  tiles_.resize(count);
  awake_count_ = 0;
  folded_any_ = false;
  last_folded_ = 0;
  stats_ = {};
  pending_.clear();
  pending_.reserve(2u * count);
  ticks_.clear();
  ticks_.reserve(k_owed_capacity);
  changes_.clear();
  changes_.reserve(2u * count);
  checks_.clear();
  checks_.reserve(k_recording_checks);
  check_tiles_.clear();
  check_tiles_.reserve(k_recording_checks * count);
  read_.assign(count, u8{0});
  needed_.assign(count, u8{0});
  tick_first_change_ = 0;
  return true;
}

TileRect TileTable::rect(u32 tile) const noexcept {
  const u32 tx = tile % tiles_x_;
  const u32 ty = tile / tiles_x_;
  const u32 x0 = tx * k_tile_cells > off_x_ ? tx * k_tile_cells - off_x_ : 0;
  const u32 y0 = ty * k_tile_cells > off_y_ ? ty * k_tile_cells - off_y_ : 0;
  const u32 x1 = std::min(nx_, (tx + 1) * k_tile_cells - off_x_);
  const u32 y1 = std::min(ny_, (ty + 1) * k_tile_cells - off_y_);
  return TileRect{x0, y0, x1 - x0, y1 - y0};
}

i32 TileTable::neighbour(u32 tile, u32 side) const noexcept {
  const u32 tx = tile % tiles_x_;
  const u32 ty = tile / tiles_x_;
  switch (side) {
    case k_edge_west: return tx > 0 ? static_cast<i32>(tile - 1) : -1;
    case k_edge_east: return tx + 1 < tiles_x_ ? static_cast<i32>(tile + 1) : -1;
    case k_edge_south: return ty > 0 ? static_cast<i32>(tile - tiles_x_) : -1;
    default: return ty + 1 < tiles_y_ ? static_cast<i32>(tile + tiles_x_) : -1;
  }
}

bool TileTable::touches(u32 tile, const TileEvent& e) const noexcept {
  const TileRect r = rect(tile);
  const f64 x0 = origin_x_ + r.x0 * cell_m_;
  const f64 x1 = origin_x_ + (r.x0 + r.nx) * cell_m_;
  const f64 z0 = origin_z_ + r.y0 * cell_m_;
  const f64 z1 = origin_z_ + (r.y0 + r.ny) * cell_m_;
  return e.x0 <= x1 && e.x1 >= x0 && e.z0 <= z1 && e.z1 >= z0;
}

u32 TileTable::need_margin(f64 world_rate) const noexcept {
  const f64 rate = world_rate > 0.0 ? world_rate : 0.0;
  const f64 m = std::ceil(k_need_margin_m * rate / cell_m_);
  const f64 most = k_tile_cells;
  return static_cast<u32>(m < most ? m : most);
}

TileChange TileTable::change(u32 tile, TileChangeKind kind, u64 tick) const noexcept {
  const TileRect r = rect(tile);
  TileChange c;
  c.tile = tile;
  c.kind = kind;
  c.nx = r.nx;
  c.ny = r.ny;
  c.tick_lo = low(tick);
  c.tick_hi = high(tick);
  return c;
}

void TileTable::wake(u32 tile, TileWake reason, u64 tick, const TilePageGrower& pages) {
  Tile& t = tiles_[tile];
  if (t.awake || t.refused) return;
  if (!t.page) {
    // Asked once, before the tick is planned: a refusal lets the tick go without this wake
    // (ADR-0081 decision 12), and stands, since a need is asked again at every check.
    if (pages.grow != nullptr && !pages.grow(pages.context, tile)) {
      t.refused = true;
      ++stats_.wakes_refused;
      return;
    }
    t.page = true;
  }
  t.awake = true;
  t.settled_run = false;
  t.disturbed_at = tick;
  ++awake_count_;
  ++stats_.wakes;
  ++(reason == TileWake::need ? stats_.wakes_by_need : stats_.wakes_by_event);
  // A tile that retired at this same tick wakes over it: one change, the wake, so that no two
  // groups of the tick's apply write one page.
  for (u32 c = tick_first_change_; c < changes_.size(); ++c) {
    if (changes_[c].tile != tile) continue;
    changes_[c].kind = TileChangeKind::wake;
    return;
  }
  changes_.push_back(change(tile, TileChangeKind::wake, tick));
}

void TileTable::retire(u32 tile, u64 tick) {
  Tile& t = tiles_[tile];
  t.awake = false;
  t.settled_run = false;
  --awake_count_;
  ++stats_.retires;
  changes_.push_back(change(tile, TileChangeKind::retire, tick));
}

// A run that ends takes the settle it queued with it: the reference drops that decision when it
// falls due, for the same reason, and a late one must not meet a run begun since.
void TileTable::end_run(u32 tile) noexcept {
  Tile& t = tiles_[tile];
  t.settled_run = false;
  if (!t.settle_queued) return;
  t.settle_queued = false;
  for (u32 d = 0; d < pending_.size(); ++d) {
    if (pending_[d].wake || pending_[d].tile != tile) continue;
    pending_.erase_at(d);
    return;
  }
}

void TileTable::begin_recording() noexcept {
  ticks_.clear();
  changes_.clear();
  checks_.clear();
  check_tiles_.clear();
  tick_first_change_ = 0;
}

void TileTable::decide(const TileDue& due, const TilePageGrower& pages) {
  tick_first_change_ = changes_.size();
  // The decisions due, in the order they were read: `fold` refuses a check older than the last, so
  // the queue's order is the checks', late or not.
  u32 kept = 0;
  for (u32 d = 0; d < pending_.size(); ++d) {
    const Decision dec = pending_[d];
    if (dec.apply_at > due.tick) {
      pending_[kept++] = dec;
      continue;
    }
    if (dec.apply_at < due.tick) {
      ++stats_.late;
      stats_.most_late_ticks = std::max(stats_.most_late_ticks, due.tick - dec.apply_at);
    }
    Tile& t = tiles_[dec.tile];
    if (dec.wake) {
      t.wake_queued = false;
      wake(dec.tile, TileWake::need, due.tick, pages);
    } else {
      t.settle_queued = false;
      if (t.awake && t.settled_run) retire(dec.tile, due.tick);
    }
  }
  pending_.resize(kept);
  // Events wake what they touch at their own tick, and end a settled run of a tile already awake.
  for (const TileEvent& e : due.events) {
    for (u32 i = 0; i < tile_count(); ++i) {
      if (!touches(i, e)) continue;
      wake(i, TileWake::event, due.tick, pages);
      if (!tiles_[i].awake) continue;
      end_run(i);
      tiles_[i].disturbed_at = due.tick;
    }
  }
  TileTickPlan plan;
  plan.tick = due.tick;
  plan.length_s = due.length_s;
  plan.first_change = tick_first_change_;
  plan.change_count = changes_.size() - tick_first_change_;
  if (due.tick % k_check_ticks == 0 && awake_count_ != 0) {
    if (checks_.size() < k_recording_checks) {
      TileCheck check;
      check.tick = due.tick;
      check.world_rate = due.world_rate;
      check.margin = need_margin(due.world_rate);
      check.first = check_tiles_.size();
      check.count = awake_count_;
      for (u32 i = 0; i < tile_count(); ++i)
        if (tiles_[i].awake) check_tiles_.push_back(i);
      plan.check = static_cast<i32>(checks_.size());
      checks_.push_back(check);
    } else {
      ++stats_.checks_skipped;
    }
  }
  ticks_.push_back(plan);
}

bool TileTable::fold(const TileCheck& check, std::span<const u32> tiles,
                     std::span<const TileReading> readings) {
  bool whole = tiles.size() == readings.size() && !(folded_any_ && check.tick <= last_folded_);
  for (usize k = 0; k < tiles.size() && whole; ++k) {
    const TileReading& r = readings[k];
    whole = tiles[k] < tile_count() && r.tile == tiles[k] && r.tick_lo == low(check.tick) &&
            r.tick_hi == high(check.tick) && (r.flags & k_reading_read) != 0 &&
            (r.flags & k_reading_asleep) == 0;
  }
  if (!whole) {
    ++stats_.checks_refused;
    return false;
  }
  folded_any_ = true;
  last_folded_ = check.tick;
  ++stats_.checks_read;
  const u64 apply_at = check.tick + k_check_ticks;
  // The needs. A neighbour this check read and that is awake still does not settle here. One it did
  // not read slept, and is woken; so is one a late settle has retired since the check, which the
  // reference had retired before it and woke by it.
  read_.assign(tile_count(), u8{0});
  needed_.assign(tile_count(), u8{0});
  for (const u32 tile : tiles)
    read_[tile] = 1;
  for (const TileReading& r : readings) {
    for (u32 side = 0; side < 4; ++side) {
      if ((r.flags & (1u << side)) == 0) continue;
      const i32 nb = neighbour(r.tile, side);
      if (nb < 0) continue;
      const u32 to = static_cast<u32>(nb);
      if (read_[to] != 0 && tiles_[to].awake) {
        needed_[to] = 1;
        continue;
      }
      Tile& t = tiles_[to];
      if (t.awake || t.refused || t.wake_queued) continue;
      t.wake_queued = true;
      pending_.push_back(Decision{apply_at, to, true});
    }
  }
  // The settling: every wet cell within the bound at two checks a crossing apart.
  for (const TileReading& r : readings) {
    Tile& t = tiles_[r.tile];
    // Retired, woken again or touched by an event since the check's tick: what it read is of a
    // state that is gone. A run begins only at a check after the last wake or event.
    if (!t.awake || check.tick <= t.disturbed_at) continue;
    if ((r.flags & k_reading_outside) != 0 || needed_[r.tile] != 0) {
      end_run(r.tile);
      continue;
    }
    if (!t.settled_run) {
      t.settled_run = true;
      t.settled_since = check.tick;
      continue;
    }
    const f64 speed = static_cast<f64>(std::max(r.speed_x, r.speed_y));
    u64 crossing = k_check_ticks;
    if (speed > 0.0 && check.world_rate > 0.0) {
      const TileRect rc = rect(r.tile);
      const f64 s = static_cast<f64>(std::max(rc.nx, rc.ny)) * cell_m_ / speed;
      const f64 ticks = std::ceil(s * 60.0 / check.world_rate);
      if (ticks > static_cast<f64>(crossing)) crossing = static_cast<u64>(ticks);
    }
    if (check.tick - t.settled_since < crossing || t.settle_queued) continue;
    t.settle_queued = true;
    pending_.push_back(Decision{apply_at, r.tile, false});
  }
  return true;
}

// ---- the reduction in single precision, water_tiles.slang's lines -------------------------------

namespace {

// water_step.slang's rcp_fixed and rsqrt_fixed.
f32 rcp_fixed(f32 x) noexcept {
  const u32 bits = std::bit_cast<u32>(x);
  if (bits >= 0x7e800000u) return 0.0f;
  if (bits < 0x00800000u) return std::bit_cast<f32>(0x7f7fffffu);
  f32 r = std::bit_cast<f32>(0x7ef311c3u - bits);
  for (u32 i = 0; i < 4; ++i) {
    const f32 t = x * r;
    const f32 e = 2.0f - t;
    r = r * e;
  }
  return r;
}

f32 rsqrt_fixed(f32 x) noexcept {
  f32 y = std::bit_cast<f32>(0x5f375a86u - (std::bit_cast<u32>(x) >> 1));
  const f32 half_x = 0.5f * x;
  for (u32 i = 0; i < 3; ++i) {
    const f32 yy = y * y;
    const f32 t = half_x * yy;
    const f32 e = 1.5f - t;
    y = y * e;
  }
  return y;
}

void fold_speed(f32 h, f32 hu, f32 hv, f32 gravity, f32 dry, f32& a, f32& b) noexcept {
  f32 u = 0.0f;
  f32 v = 0.0f;
  if (h >= dry) {
    const f32 r = rcp_fixed(h);
    u = hu * r;
    v = hv * r;
  }
  const f32 gh = gravity * h;
  f32 s = 0.0f;
  if (gh >= std::bit_cast<f32>(0x00800000u)) s = gh * rsqrt_fixed(gh);
  const f32 au = std::fabs(u) + s;
  const f32 av = std::fabs(v) + s;
  a = au > a ? au : a;
  b = av > b ? av : b;
}

}  // namespace

TileReading read_tile(std::span<const f32> page, const TileEntry& entry, u32 tile, u64 tick,
                      u32 margin) noexcept {
  ENGINE_ASSERT(page.size() * sizeof(f32) >= k_tile_page_bytes, "water_live: a short tile page");
  const water_state::Config c{};
  const f32 gravity = static_cast<f32>(c.gravity);
  const f32 dry = static_cast<f32>(c.dry_depth_m);
  const f32 fraction = static_cast<f32>(k_settle_fraction);
  const f32 least = static_cast<f32>(k_settle_floor_m);
  TileReading out;
  out.tile = tile;
  out.tick_lo = low(tick);
  out.tick_hi = high(tick);
  out.flags = k_reading_read | (entry.awake != 0 ? 0u : k_reading_asleep);
  if (entry.awake == 0) return out;
  const u32 live_at = entry.copy * k_page_copy;
  for (u32 y = 0; y < entry.ny; ++y) {
    for (u32 x = 0; x < entry.nx; ++x) {
      const u32 i = y * k_tile_cells + x;
      const f32 live = page[live_at + i];
      const f32 baked = page[k_page_baked + i];
      fold_speed(live, page[live_at + k_page_plane + i], page[live_at + 2 * k_page_plane + i],
                 gravity, dry, out.speed_x, out.speed_y);
      fold_speed(baked, page[k_page_baked + k_page_plane + i],
                 page[k_page_baked + 2 * k_page_plane + i], gravity, dry, out.speed_x, out.speed_y);
      const bool live_wet = live >= dry;
      if (!live_wet && !(baked >= dry)) continue;
      ++out.wet_cells;
      const f32 over = live - baked;
      const f32 off = std::fabs(over);
      const f32 part = fraction * baked;
      const f32 bound = part > least ? part : least;
      out.most_over_m = off > out.most_over_m ? off : out.most_over_m;
      if (off > bound) out.flags |= k_reading_outside;
      if (!live_wet || !(over > bound)) continue;
      if (x < margin) out.flags |= 1u << k_edge_west;
      if (entry.nx - 1 - x < margin) out.flags |= 1u << k_edge_east;
      if (y < margin) out.flags |= 1u << k_edge_south;
      if (entry.ny - 1 - y < margin) out.flags |= 1u << k_edge_north;
    }
  }
  return out;
}

void lay_tile_inputs(const DomainDesc& desc, const TileRect& rect, std::span<f32> ground,
                     std::span<f32> baked) noexcept {
  ENGINE_ASSERT(ground.size() >= 3 * usize{k_page_plane} && baked.size() >= 3 * usize{k_page_plane},
                "water_live: a tile's inputs need three planes each");
  std::fill(ground.begin(), ground.end(), 0.0f);
  std::fill(baked.begin(), baked.end(), 0.0f);
  const auto at = [](const Vector<f64>& plane, u32 i) {
    return plane.empty() ? 0.0f : static_cast<f32>(plane[i]);
  };
  for (u32 y = 0; y < rect.ny; ++y) {
    for (u32 x = 0; x < rect.nx; ++x) {
      const u32 k = y * k_tile_cells + x;
      const u32 i = (rect.y0 + y) * desc.grid.nx + rect.x0 + x;
      ground[k] = at(desc.bed_m, i);
      ground[k_page_plane + k] = static_cast<f32>(desc.manning);
      ground[2 * k_page_plane + k] = at(desc.source_m_per_s, i);
      baked[k] = at(desc.depth_m, i);
      baked[k_page_plane + k] = at(desc.hu_m2s, i);
      baked[2 * k_page_plane + k] = at(desc.hv_m2s, i);
    }
  }
}

}  // namespace engine::water_live
