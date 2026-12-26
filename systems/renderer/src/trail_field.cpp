// The walker's trail in the cover (trail_field.h; roadmap W222;
// docs/experiments/trail-in-cover.md).
#include "renderer_log.h"

#include <foundation/tunables/tunables.h>
#include <systems/renderer/flora_motion.h>
#include <systems/renderer/trail_field.h>

#include <cmath>
#include <cstring>
#include <string>

namespace engine::renderer {

namespace {

tunables::Bool trail_enabled{
    "renderer.trail.enabled", false,
    "Keep the trail a walker leaves in a field (the sward): blades lie down along the way they "
    "were "
    "walked and stand up again over the cover's time (W222; read at the load with every "
    "renderer.trail tunable but eye_stamps; off: the base's shader modules, nothing kept)"};
tunables::Bool trail_eye_stamps{
    "renderer.trail.eye_stamps", false,
    "With renderer.trail.enabled, a frame with no walker stamps the ground under its eye as a "
    "walker would (a --camera-path flight's trail)"};
tunables::Float trail_cell_m{"renderer.trail.cell_m", 0.25, 0.05, 4.0,
                             "Metres: the width of one of the trail's cells (read at the load)"};
tunables::Int trail_cells{
    "renderer.trail.cells", 512, 16, 4096,
    "The trail window's cells a side, rounded down to a power of two (read at "
    "the load; 512 at 0.25 m is 128 m, 2 MiB on the host)"};
tunables::Float trail_angle{"renderer.trail.angle", 1.2, 0.0, 1.5,
                            "Radians from upright a blade laid the whole way by the trail lies at"};
tunables::Float trail_pass{
    "renderer.trail.pass", 0.6, 0.0, 1.0,
    "The share of the way down one pass of a walker lays the blades it walks "
    "over"};
tunables::Float trail_rebound{"renderer.trail.rebound", 0.35, 0.0, 1.0,
                              "The share of a trail's lean that springs back within "
                              "renderer.trail.rebound_s"};
tunables::Float trail_rebound_s{"renderer.trail.rebound_s", 30.0, 0.0625, 86'400.0,
                                "World seconds over which the springing share of a lean recovers"};
tunables::Float trail_recovery_s{"renderer.trail.recovery_s", 14'400.0, 0.0625, 3.0e7,
                                 "World seconds over which the rest of a lean recovers: after it, "
                                 "a walked patch is its unwalked bytes again"};
tunables::Float trail_radius_m{"renderer.trail.radius_m", 0.3, 0.01, 10.0,
                               "Metres: the radius of an eye's stamps (renderer.trail.eye_stamps)"};
tunables::Float trail_step_m{"renderer.trail.step_m", 0.25, 0.01, 10.0,
                             "Metres of travel between a walker's stamps"};

u32 floor_pow2(u32 v) noexcept {
  u32 p = 1;
  while (p * 2 <= v && p < (1u << 15))
    p *= 2;
  return p;
}

f64 eye_axis(i32 cell, f32 local, f32 residual) noexcept {
  return static_cast<f64>(cell) * k_world_cell_m + static_cast<f64>(local) +
         static_cast<f64>(residual);
}

i32 lattice(f64 v, f64 cell_m) noexcept { return static_cast<i32>(std::floor(v / cell_m)); }

i16 to_snorm(f32 v) noexcept {
  const f32 c = v < -1.0f ? -1.0f : (v > 1.0f ? 1.0f : v);
  const f32 s = c * gfx::k_trail_snorm;
  return static_cast<i16>(static_cast<i32>(s < 0.0f ? s - 0.5f : s + 0.5f));
}

u32 pack(Vec2 v) noexcept {
  return static_cast<u32>(static_cast<u16>(to_snorm(v.x))) |
         (static_cast<u32>(static_cast<u16>(to_snorm(v.y))) << 16);
}

// The block's recovery words for a config, as the frame writes them and a stamp reads them.
void recovery_words(const TrailConfig& c, gfx::FloraFieldFrame& out) noexcept {
  out.trail_rebound = c.rebound;
  out.trail_rebound_inv =
      static_cast<f32>(1.0 / std::fmax(c.rebound_s * gfx::k_trail_ticks_per_s, 1.0));
  out.trail_recovery_inv =
      static_cast<f32>(1.0 / std::fmax(c.recovery_s * gfx::k_trail_ticks_per_s, 1.0));
}

}  // namespace

TrailConfig trail_config_from_tunables() noexcept {
  TrailConfig c;
  c.cell_m = static_cast<f32>(trail_cell_m.get());
  c.side = floor_pow2(static_cast<u32>(trail_cells.get()));
  c.angle = static_cast<f32>(trail_angle.get());
  c.pass = static_cast<f32>(trail_pass.get());
  c.rebound = static_cast<f32>(trail_rebound.get());
  c.rebound_s = trail_rebound_s.get();
  c.recovery_s = trail_recovery_s.get();
  c.radius_m = static_cast<f32>(trail_radius_m.get());
  c.step_m = static_cast<f32>(trail_step_m.get());
  return c;
}
bool trail_enabled_tunable() noexcept { return trail_enabled.get(); }
bool trail_eye_stamps_tunable() noexcept { return trail_eye_stamps.get(); }

u32 trail_tick(f64 time_s) noexcept {
  const f64 t = std::floor(time_s * gfx::k_trail_ticks_per_s);
  // Modulo 2^32: the shader's ages are differences of ticks, which wrap with it (8.5 years).
  const f64 wrapped = t - std::floor(t / 4294967296.0) * 4294967296.0;
  return static_cast<u32>(wrapped);
}

f32 trail_stamp_strength(f32 pass, f32 step_m, f32 radius_m) noexcept {
  // A point on the centre line takes stamps of weight s (1 - (x / r)^2)^2 at every step x; their
  // sum is about s (16 / 15) r / step, and a lean lerped towards the way of travel by each comes
  // to 1 - exp(-sum) of the way down. Solved for the sum that gives `pass`.
  // -ln(1 - p) as its series, so the strength is the same double on every C library (the
  // pass is held to 0.95, where 400 terms leave 1e-9).
  if (!(pass > 0.0f) || !(radius_m > 0.0f) || !(step_m > 0.0f)) return 0.0f;
  const f64 p = pass > 0.95f ? 0.95 : static_cast<f64>(pass);
  f64 sum = 0.0;
  f64 power = 1.0;
  for (u32 k = 1; k <= 400; ++k) {
    power *= p;
    sum += power / static_cast<f64>(k);
  }
  const f64 s = sum * static_cast<f64>(step_m) * 15.0 / (16.0 * static_cast<f64>(radius_m));
  return static_cast<f32>(s > 1.0 ? 1.0 : s);
}

void TrailField::allocate(const WorldPos& centre) {
  const u32 n = config_.side;
  cells_.resize(u64{n} * n);
  std::memset(static_cast<void*>(cells_.data()), 0, cells_.size() * sizeof(gfx::TrailCell));
  const u32 words = (n + 63) / 64;
  dirty_.resize(u64{slots_} * words);
  taken_.resize(words);
  owed_ = false;
  // Every row of every slot dirty: a slot's first upload is the whole ring (zeros round the stamp).
  for (u64& w : dirty_)
    w = ~u64{0};
  if (n % 64 != 0) {
    for (u32 s = 0; s < slots_; ++s)
      dirty_[u64{s} * words + words - 1] = (u64{1} << (n % 64)) - 1;
  }
  corner_[0] = lattice(centre.x, static_cast<f64>(config_.cell_m)) - static_cast<i32>(n / 2);
  corner_[1] = lattice(centre.z, static_cast<f64>(config_.cell_m)) - static_cast<i32>(n / 2);
  ENGINE_LOG_INFO(log_renderer, "the trail's window", log::field("cells", n),
                  log::field("cell_m", config_.cell_m), log::field("host_bytes", host_bytes()));
}

void TrailField::mark_row(u32 row) {
  const u32 words = (config_.side + 63) / 64;
  for (u32 s = 0; s < slots_; ++s)
    dirty_[u64{s} * words + row / 64] |= u64{1} << (row % 64);
}

void TrailField::owe_taken() noexcept {
  if (!owed_) return;
  // The region they were taken from, not the one about to be written: a renderer made again after
  // a failed recording starts at the first place.
  const u32 words = taken_.size();
  for (u32 w = 0; w < words; ++w)
    dirty_[taken_slot_ * words + w] |= taken_[w];
  owed_ = false;
}

void TrailField::clear_ring_row(u32 row) {
  std::memset(static_cast<void*>(&cells_[u64{row} * config_.side]), 0,
              u64{config_.side} * sizeof(gfx::TrailCell));
  mark_row(row);
}

void TrailField::clear_ring_column(u32 column) {
  for (u32 row = 0; row < config_.side; ++row) {
    gfx::TrailCell& c = cells_[u64{row} * config_.side + column];
    if (c.lean == 0 && c.tick == 0) continue;
    c = gfx::TrailCell{};
    mark_row(row);
  }
}

void TrailField::follow(const WorldPos& centre) {
  if (!allocated()) return;
  const i32 n = static_cast<i32>(config_.side);
  const i32 mask = n - 1;
  const i32 at[2] = {lattice(centre.x, static_cast<f64>(config_.cell_m)),
                     lattice(centre.z, static_cast<f64>(config_.cell_m))};
  for (u32 axis = 0; axis < 2; ++axis) {
    const i32 middle = corner_[axis] + n / 2;
    const i32 off = at[axis] - middle;
    if (off <= n / 4 && off >= -(n / 4)) continue;
    const i32 to = at[axis] - n / 2;
    const i32 from = corner_[axis];
    // The lattice lines that leave: [from, to) moving up, [to + n, from + n) moving down; their
    // ring places are the ones the new ground takes.
    const i32 lo = to > from ? from : to + n;
    const i32 hi = to > from ? to : from + n;
    if (hi - lo >= n) {
      for (u32 row = 0; row < config_.side; ++row)
        clear_ring_row(row);
    } else {
      for (i32 g = lo; g < hi; ++g) {
        const u32 ring = static_cast<u32>(g & mask);
        if (axis == 0)
          clear_ring_column(ring);
        else
          clear_ring_row(ring);
      }
    }
    corner_[axis] = to;
  }
}

void TrailField::stamp(const TrailStamp& s) {
  if (!(s.radius_m > 0.0f) || !(s.strength > 0.0f)) return;
  const f32 dlen = std::sqrt(s.direction.x * s.direction.x + s.direction.y * s.direction.y);
  if (!(dlen > 0.0f)) return;
  if (!allocated()) allocate(s.at);
  const Vec2 dir{s.direction.x / dlen, s.direction.y / dlen};
  const f32 strength = s.strength > 1.0f ? 1.0f : s.strength;
  const u32 now = trail_tick(s.time_s);
  gfx::FloraFieldFrame words;
  recovery_words(config_, words);
  const f64 cell = static_cast<f64>(config_.cell_m);
  const f64 r = static_cast<f64>(s.radius_m);
  const i32 n = static_cast<i32>(config_.side);
  const i32 mask = n - 1;
  const i32 i_lo = lattice(s.at.x - r, cell);
  const i32 i_hi = lattice(s.at.x + r, cell);
  const i32 j_lo = lattice(s.at.z - r, cell);
  const i32 j_hi = lattice(s.at.z + r, cell);
  bool wrote = false;
  for (i32 j = j_lo; j <= j_hi; ++j) {
    if (j < corner_[1] || j >= corner_[1] + n) continue;
    bool row_written = false;
    const u32 row = static_cast<u32>(j & mask);
    for (i32 i = i_lo; i <= i_hi; ++i) {
      if (i < corner_[0] || i >= corner_[0] + n) continue;
      // The cell's centre from the stamp's, in double, then the falloff in float.
      const f64 dx = (static_cast<f64>(i) + 0.5) * cell - s.at.x;
      const f64 dz = (static_cast<f64>(j) + 0.5) * cell - s.at.z;
      const f32 q = static_cast<f32>((dx * dx + dz * dz) / (r * r));
      if (!(q < 1.0f)) continue;
      const f32 fall = (1.0f - q) * (1.0f - q);
      const f32 w = strength * fall;
      gfx::TrailCell& c = cells_[u64{row} * config_.side + static_cast<u32>(i & mask)];
      // The lean as it stands now, then lerped towards the way of travel by the stamp's weight.
      Vec2 lean{};
      if (c.lean != 0) {
        const f32 k = gfx::trail_recovered(words, now - c.tick);
        const Vec2 was = gfx::trail_unpack(c.lean);
        lean = Vec2{was.x * k, was.y * k};
      }
      lean = Vec2{lean.x + (dir.x - lean.x) * w, lean.y + (dir.y - lean.y) * w};
      const u32 packed = pack(lean);
      if (packed == c.lean && c.tick == now) continue;
      c.lean = packed;
      c.tick = now;
      row_written = true;
    }
    if (row_written) {
      mark_row(row);
      wrote = true;
    }
  }
  if (wrote) {
    last_tick_ = now;
    ++stamps_;
  }
}

bool TrailField::active(f64 time_s) const noexcept {
  if (!allocated() || stamps_ == 0) return false;
  const f64 ticks = std::fmax(config_.rebound_s, config_.recovery_s) * gfx::k_trail_ticks_per_s;
  return static_cast<f64>(trail_tick(time_s) - last_tick_) < ticks;
}

void TrailField::frame_words(const WorldEye& eye, f64 time_s, u64 address,
                             gfx::FloraFieldFrame& out) const noexcept {
  out.trail_address[0] = out.trail_address[1] = 0;
  out.trail_corner = Vec2{};
  out.trail_cell[0] = out.trail_cell[1] = 0;
  out.trail_side = 0;
  out.trail_cell_m = 0.0f;
  out.trail_now = 0;
  out.trail_angle = 0.0f;
  out.trail_rebound = out.trail_rebound_inv = out.trail_recovery_inv = 0.0f;
  if (address == 0 || !active(time_s)) return;
  out.trail_address[0] = static_cast<u32>(address);
  out.trail_address[1] = static_cast<u32>(address >> 32);
  const f64 cell = static_cast<f64>(config_.cell_m);
  // The corner from the eye in double, then down to a float (ADR-0053: the card sees no world
  // position, only this offset and the corner's lattice index the ring is addressed by).
  const f64 ex = eye_axis(eye.cell.x, eye.local.x, eye.residual.x);
  const f64 ez = eye_axis(eye.cell.z, eye.local.z, eye.residual.z);
  out.trail_corner = Vec2{static_cast<f32>(static_cast<f64>(corner_[0]) * cell - ex),
                          static_cast<f32>(static_cast<f64>(corner_[1]) * cell - ez)};
  out.trail_cell[0] = corner_[0];
  out.trail_cell[1] = corner_[1];
  out.trail_side = config_.side;
  out.trail_cell_m = config_.cell_m;
  out.trail_now = trail_tick(time_s);
  out.trail_angle = config_.angle;
  recovery_words(config_, out);
}

u32 TrailWalk::step(TrailField& field, const WorldPos& at, f32 radius_m, f64 time_s) {
  if (!have_) {
    last_ = at;
    travelled_ = 0.0;
    have_ = true;
    return 0;
  }
  const f64 step = static_cast<f64>(field.config().step_m);
  const f64 dx = at.x - last_.x;
  const f64 dz = at.z - last_.z;
  const f64 d = std::sqrt(dx * dx + dz * dz);
  if (!(d > 1.0e-6) || !(step > 0.0)) return 0;
  // A jump (a teleport) is no walk: start again from where it landed.
  if (d > 8.0) {
    last_ = at;
    travelled_ = 0.0;
    return 0;
  }
  const f32 strength = trail_stamp_strength(field.config().pass, field.config().step_m, radius_m);
  u32 written = 0;
  f64 next = step - travelled_;  // metres along this segment to the next stamp
  while (next <= d) {
    const f64 t = next / d;
    TrailStamp s;
    s.at = WorldPos{last_.x + dx * t, last_.y + (at.y - last_.y) * t, last_.z + dz * t};
    s.direction = Vec2{static_cast<f32>(dx / d), static_cast<f32>(dz / d)};
    s.radius_m = radius_m;
    s.strength = strength;
    s.time_s = time_s;
    field.stamp(s);
    ++written;
    next += step;
  }
  travelled_ = d - (next - step);
  last_ = at;
  return written;
}

void TrailState::arm(bool on, u32 slots) {
  on_ = on;
  slots_ = slots == 0 ? 1u : slots;
  field_ = TrailField(trail_config_from_tunables());
  field_.set_slots(slots_);
  walker_.reset();
  eye_.reset();
}

void TrailState::set_padding(u32 mesh, f32 padding) {
  if (padding_.size() <= mesh) padding_.resize(u64{mesh} + 1, 0.0f);
  padding_[mesh] = padding;
}

bool TrailState::frame(const gfx::Device& device, u32 slot, const FrameFlora& flora,
                       const WorldEye& eye, f64 world_time_s, gfx::FloraFieldFrame& block) {
  copies_.clear();
  copied_bytes_ = 0;
  if (!on_) {
    field_.frame_words(eye, world_time_s, 0, block);
    return true;
  }
  const WorldPos eye_at{eye_axis(eye.cell.x, eye.local.x, eye.residual.x),
                        eye_axis(eye.cell.y, eye.local.y, eye.residual.y),
                        eye_axis(eye.cell.z, eye.local.z, eye.residual.z)};
  if (flora.walker && flora.walker_radius > 0.0f) {
    // A walker in the air lays nothing, and lands where it lands: no chord across the jump.
    if (flora.walker_grounded)
      walker_.step(field_, flora.walker_feet, flora.walker_radius, world_time_s);
    else
      walker_.reset();
    eye_.reset();
  } else if (trail_eye_stamps_tunable()) {
    eye_.step(field_, eye_at, field_.config().radius_m, world_time_s);
    walker_.reset();
  }
  field_.follow(eye_at);
  if (!field_.allocated() || failed_ || slot >= slots_) {
    field_.frame_words(eye, world_time_s, 0, block);
    return !failed_;
  }
  const u64 region = field_.host_bytes();
  const u32 side = field_.config().side;
  if (staging_.mapped == nullptr) {
    // Once, at the first frame after the first stamp: the slots' device regions the pool pass
    // reads, the slots' staging the rows go up through, and room for a copy a ring row, so no
    // later frame allocates. Every row of every slot is dirty then (the field marks them at its
    // allocation), so the first upload carries the whole ring, zeros and the first stamps.
    std::string error;
    if (!gfx::create_buffer(device, region * slots_,
                            gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress |
                                gfx::BufferUsage::TransferDst,
                            false, device_, &error) ||
        !gfx::create_buffer(device, region * slots_, gfx::BufferUsage::TransferSrc, true, staging_,
                            &error) ||
        staging_.mapped == nullptr) {
      failed_ = true;
      ENGINE_LOG_INFO(log_renderer, "the trail's buffers were refused", log::field("error", error));
      gfx::destroy_buffer(device, device_);
      gfx::destroy_buffer(device, staging_);
      device_ = gfx::BufferResource{};
      staging_ = gfx::BufferResource{};
      field_.frame_words(eye, world_time_s, 0, block);
      return false;
    }
    copies_.reserve(side);
    device_bytes_ = region * slots_;
    staging_bytes_ = region * slots_;
  }
  const u64 offset = region * slot;
  u8* base = static_cast<u8*>(staging_.mapped) + offset;
  const u64 row_bytes = u64{side} * sizeof(gfx::TrailCell);
  const u8* cells = reinterpret_cast<const u8*>(field_.cells());
  // The slot's dirty rows, ascending: each into the slot's staging, and a run of neighbours one
  // copy into the slot's device region at the same offset.
  field_.take_dirty(slot, [&](u32 row) {
    std::memcpy(base + row * row_bytes, cells + row * row_bytes, row_bytes);
    const u64 at = offset + u64{row} * row_bytes;
    if (!copies_.empty() && copies_.back().src_offset + copies_.back().size == at) {
      copies_.back().size += row_bytes;
    } else {
      copies_.push_back(gfx::BufferCopy{at, at, row_bytes});
    }
    copied_bytes_ += row_bytes;
  });
  field_.frame_words(eye, world_time_s, device_.address + offset, block);
  return true;
}

void TrailState::destroy(const gfx::Device& device) noexcept {
  gfx::destroy_buffer(device, device_);
  gfx::destroy_buffer(device, staging_);
  device_ = gfx::BufferResource{};
  staging_ = gfx::BufferResource{};
  device_bytes_ = staging_bytes_ = copied_bytes_ = 0;
  copies_.clear();
  padding_.clear();
  field_ = TrailField{};
  walker_.reset();
  eye_.reset();
  on_ = false;
  failed_ = false;
}
}  // namespace engine::renderer
