#include <core/base/assert.h>
#include <core/hash/hash.h>
#include <core/math/deterministic.h>
#include <systems/particles/ledger.h>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace engine::particles {

namespace {

constexpr f64 k_half_turn = std::numbers::pi;

bool fail(std::string* error, const char* message) {
  if (error != nullptr) *error = message;
  return false;
}

// A whole number of ticks nearest `seconds`, saturating well inside a u64.
u64 ticks_of(f64 seconds, f64 tick_seconds) noexcept {
  const f64 ticks = std::floor(seconds / tick_seconds + 0.5);
  if (!(ticks > 0.0)) return 0;
  return ticks >= 0x1p62 ? u64{1} << 62 : static_cast<u64>(ticks);
}

bool finite(const Range& r) noexcept {
  return std::isfinite(r.min) && std::isfinite(r.mean) && std::isfinite(r.max);
}

// The three equal, or the mean strictly between.
bool ordered(const Range& r) noexcept {
  return (r.min == r.mean && r.mean == r.max) || (r.min < r.mean && r.mean < r.max);
}

// The stream of numbers one particle is drawn from: a counter hashed, so a draw is a function of
// the particle and of which draw it is.
class Draws {
 public:
  Draws(const EmitterDesc& emitter, u64 tick, u32 index) noexcept {
    u64 h = hash_combine(mix64(emitter.id.hi), emitter.id.lo);
    h = hash_combine(h, emitter.seed);
    h = hash_combine(h, tick);
    key_ = hash_combine(h, index);
  }
  u64 bits(u32 which) const noexcept { return hash_combine(key_, which); }
  // In (0, 1), never either end.
  f64 unit(u32 which) const noexcept {
    return (static_cast<f64>(bits(which) >> 11) + 0.5) * 0x1p-53;
  }

 private:
  u64 key_ = 0;
};

constexpr u32 k_draw_speed = 0;
constexpr u32 k_draw_tilt = 1;
constexpr u32 k_draw_turn = 2;
constexpr u32 k_draw_diameter = 3;
constexpr u32 k_draw_life = 4;
constexpr u32 k_draw_walk = 5;

// A particle's place in the budget's order.
struct Rank {
  u64 lived = 0;
  u64 life = 1;
  u32 index = 0;
  u64 born = 0;
  Id128 emitter;
};

// Whether `a` is dropped before `b`: ParticleLedger::advance states the rule. Both products are of
// numbers under 2^32.
bool goes_before(const Rank& a, const Rank& b) noexcept {
  const u64 share_a = a.lived * b.life;
  const u64 share_b = b.lived * a.life;
  if (share_a != share_b) return share_a > share_b;
  if (a.index != b.index) return a.index > b.index;
  if (a.born != b.born) return a.born < b.born;
  return b.emitter < a.emitter;
}

}  // namespace

EmitterDesc emitter_desc(const Id128& id, WorldPos position, Quat orientation,
                         const Emitter& emitter, f64 tick_seconds, f64 clock_seconds) noexcept {
  EmitterDesc d;
  d.id = id;
  d.position = position;
  d.orientation = orientation;
  d.seed = emitter.seed;
  d.rate_per_s = static_cast<f64>(emitter.rate_per_s);
  d.burst = emitter.burst;
  // Tick n ends at n ticks of game time and the world's first is 1, so the first tick past `start`
  // is one more than the ticks in it: an emitter made with the time it is made at throws on the
  // next.
  d.start_tick = ticks_of(emitter.start, clock_seconds) + 1;
  if (emitter.duration > 0.0f)
    d.duration_ticks = std::max<u64>(1, ticks_of(static_cast<f64>(emitter.duration), tick_seconds));
  d.speed_m_s = Range{static_cast<f64>(emitter.speed_min), static_cast<f64>(emitter.speed_mean),
                      static_cast<f64>(emitter.speed_max)};
  d.spread_rad = static_cast<f64>(emitter.spread);
  d.diameter_m =
      Range{static_cast<f64>(emitter.diameter_min), static_cast<f64>(emitter.diameter_mean),
            static_cast<f64>(emitter.diameter_max)};
  d.density_kg_m3 = static_cast<f64>(emitter.density_kg_m3);
  d.life_s = Range{static_cast<f64>(emitter.life_min), static_cast<f64>(emitter.life_mean),
                   static_cast<f64>(emitter.life_max)};
  d.updraft_m_s = static_cast<f64>(emitter.updraft);
  d.thermal = emitter.thermal;
  d.temperature_k = static_cast<f64>(emitter.temperature);
  d.cooling_s = static_cast<f64>(emitter.cooling);
  d.diffusivity_m2_s = static_cast<f64>(emitter.diffusivity_m2_s);
  return d;
}

bool check_emitter(const EmitterDesc& e, const Air& air, std::string* error) {
  if (e.id.is_null()) return fail(error, "particles: an emitter with no id");
  if (!std::isfinite(e.rate_per_s) || !std::isfinite(e.spread_rad) ||
      !std::isfinite(e.density_kg_m3) || !std::isfinite(e.updraft_m_s) ||
      !std::isfinite(e.temperature_k) || !std::isfinite(e.cooling_s) ||
      !std::isfinite(e.diffusivity_m2_s) || !finite(e.speed_m_s) || !finite(e.diameter_m) ||
      !finite(e.life_s))
    return fail(error, "particles: an emitter's number is not finite");
  if (!world_cell_valid(e.position))
    return fail(error, "particles: an emitter's position is outside the world");
  if (e.rate_per_s < 0.0) return fail(error, "particles: rate_per_s is negative");
  if (e.rate_per_s == 0.0 && e.burst == 0)
    return fail(error, "particles: neither rate_per_s nor burst is stated");
  if (!(e.speed_m_s.max > 0.0)) return fail(error, "particles: speed_max is not stated");
  if (e.speed_m_s.min < 0.0 || !ordered(e.speed_m_s))
    return fail(error, "particles: speed_mean is not between speed_min and speed_max");
  if (e.spread_rad < 0.0 || e.spread_rad > k_half_turn * 1.000001)
    return fail(error, "particles: spread is not between nothing and a half turn");
  if (!(e.diameter_m.min > 0.0)) return fail(error, "particles: diameter_min is not stated");
  if (!ordered(e.diameter_m))
    return fail(error, "particles: diameter_mean is not between diameter_min and diameter_max");
  if (!(e.density_kg_m3 > 0.0)) return fail(error, "particles: density_kg_m3 is not stated");
  if (!(e.life_s.min > 0.0)) return fail(error, "particles: life_min is not stated");
  if (!ordered(e.life_s))
    return fail(error, "particles: life_mean is not between life_min and life_max");
  if (e.thermal != Thermal::Cold && !(e.temperature_k > air.temperature_k))
    return fail(error, "particles: a hot particle's temperature is not stated over the air's");
  if (e.thermal == Thermal::Cooling && !(e.cooling_s > 0.0))
    return fail(error, "particles: a cooling particle's cooling is not stated");
  if (e.diffusivity_m2_s < 0.0) return fail(error, "particles: diffusivity_m2_s is negative");
  return true;
}

f64 draw(const Range& r, f64 u) noexcept {
  if (r.max == r.min) return r.min;
  const f64 power = (r.max - r.mean) / (r.mean - r.min);
  return r.min + (r.max - r.min) * det::exp(power * det::log(u));
}

u64 births_on_tick(const EmitterDesc& e, u64 tick, f64 tick_seconds) noexcept {
  if (tick < e.start_tick) return 0;
  const u64 k = tick - e.start_tick;
  const u64 burst = k == 0 ? e.burst : 0;
  if (e.duration_ticks != 0 && k >= e.duration_ticks) return burst;
  const f64 before = std::floor(e.rate_per_s * (static_cast<f64>(k) * tick_seconds));
  const f64 after = std::floor(e.rate_per_s * (static_cast<f64>(k + 1) * tick_seconds));
  const f64 whole = after - before;
  return burst + (whole >= 0x1p32 ? u64{1} << 32 : static_cast<u64>(whole));
}

void make_particle(const EmitterDesc& e, const Air& air, u64 tick, u32 index, f64 tick_seconds,
                   u32 substeps, ParticleState& state, ParticleBirth& birth) noexcept {
  const Draws draws(e, tick, index);
  state = ParticleState{};
  birth = ParticleBirth{};

  const WorldCell place = to_cell(e.position);
  birth.cell = place.cell;
  state.position = place.local;

  // Even over the cone's solid angle: the tilt's cosine is even between the cone's and 1.
  const f64 rim = det::cos(std::min(e.spread_rad, k_half_turn));
  const f64 up = 1.0 - draws.unit(k_draw_tilt) * (1.0 - rim);
  const f64 out = std::sqrt(std::max(0.0, 1.0 - up * up));
  const f64 turn = 2.0 * k_half_turn * draws.unit(k_draw_turn);
  const Vec3 leaving{static_cast<f32>(out * det::cos(turn)), static_cast<f32>(up),
                     static_cast<f32>(out * det::sin(turn))};
  const f32 speed = static_cast<f32>(draw(e.speed_m_s, draws.unit(k_draw_speed)));
  state.velocity = rotate(e.orientation, leaving) * speed;

  const f64 diameter = draw(e.diameter_m, draws.unit(k_draw_diameter));
  birth.diameter_m = static_cast<f32>(diameter);
  birth.follow_per_s = static_cast<f32>(18.0 * air.viscosity_pa_s /
                                        (e.density_kg_m3 * diameter * diameter));
  birth.drag_root = static_cast<f32>(
      std::sqrt(air.density_kg_m3 * diameter / air.viscosity_pa_s) / k_drag_delta);
  birth.fall_m_s2 =
      static_cast<f32>(air.gravity_m_s2 * (1.0 - air.density_kg_m3 / e.density_kg_m3));
  birth.updraft_m_s = static_cast<f32>(e.updraft_m_s);

  state.temperature_k =
      static_cast<f32>(e.thermal == Thermal::Cold ? air.temperature_k : e.temperature_k);
  if (e.thermal == Thermal::Cooling) birth.cooling_per_s = static_cast<f32>(1.0 / e.cooling_s);

  // A walk whose substeps are even over [-w, w] an axis has variance w^2 / 3 a substep; diffusion's
  // is 2 K dt.
  const f64 substep = tick_seconds / static_cast<f64>(substeps);
  birth.wander_m = still(static_cast<f32>(std::sqrt(6.0 * e.diffusivity_m2_s * substep)));
  birth.seed = static_cast<u32>(draws.bits(k_draw_walk) >> 32);

  const u64 life = ticks_of(draw(e.life_s, draws.unit(k_draw_life)), tick_seconds);
  birth.life_ticks = static_cast<u32>(std::clamp<u64>(life, 1, 0xffffffffu));
}

bool ParticleLedger::configure(const LedgerConfig& config, std::string* error) {
  release();
  if (config.capacity == 0) return fail(error, "particles: a pool of no particles");
  if (config.substeps == 0) return fail(error, "particles: a tick of no substeps");
  if (!(config.tick_seconds > 0.0) || !std::isfinite(config.tick_seconds))
    return fail(error, "particles: a tick of no length");
  config_ = config;
  ends_.assign(config.capacity, u64{0});
  occupants_.assign(config.capacity, Occupant{});
  candidates_.reserve(config.capacity);
  spawns_.reserve(config.capacity);
  return true;
}

void ParticleLedger::release() noexcept {
  config_ = LedgerConfig{};
  ends_ = Vector<u64>{};
  occupants_ = Vector<Occupant>{};
  order_ = Vector<u32>{};
  counts_ = Vector<u32>{};
  candidates_ = Vector<u32>{};
  spawns_ = Vector<Spawn>{};
  stats_ = LedgerStats{};
  refusal_.clear();
  last_tick_ = 0;
  started_ = false;
  restarted_ = false;
}

// Frees `wanted` held slots, the first by the budget's order.
void ParticleLedger::make_room(u32 wanted, u64 tick) {
  candidates_.clear();
  for (u32 slot = 0; slot < config_.capacity; ++slot)
    if (ends_[slot] != 0) candidates_.push_back(slot);
  ENGINE_ASSERT(wanted <= candidates_.size(), "more room asked for than there are particles");
  const auto rank = [this, tick](u32 slot) {
    const Occupant& o = occupants_[slot];
    return Rank{tick - o.born, o.life_ticks, o.index, o.born, o.emitter};
  };
  // The order is total, so which are the first `wanted` does not depend on how they are found.
  if (wanted < candidates_.size()) {
    std::nth_element(candidates_.begin(), candidates_.begin() + wanted, candidates_.end(),
                     [&rank](u32 a, u32 b) { return goes_before(rank(a), rank(b)); });
  }
  for (u32 i = 0; i < wanted; ++i)
    ends_[candidates_[i]] = 0;
}

// Cuts counts_, which sum to more than the pool has slots, to what the budget's order keeps of a
// crowd of births: the lowest indices of every emitter, and at the index the slots run out at, the
// smaller emitter ids. That is one level for all of them and one more each for the first few.
void ParticleLedger::share_slots() {
  const auto up_to = [this](u32 most) {
    u64 sum = 0;
    for (const u32 count : counts_)
      sum += std::min(count, most);
    return sum;
  };
  // The highest level that fits. The capacity itself does not: no count is past it, so there the
  // sum is the whole crowd.
  u32 level = 0;
  u32 over = config_.capacity;
  while (over - level > 1) {
    const u32 middle = level + (over - level) / 2;
    if (up_to(middle) <= config_.capacity)
      level = middle;
    else
      over = middle;
  }
  u64 left = config_.capacity - up_to(level);
  for (u32& count : counts_) {
    if (count <= level) continue;
    count = level;
    if (left == 0) continue;
    ++count;
    --left;
  }
}

void ParticleLedger::advance(u64 tick, std::span<const EmitterDesc> emitters) {
  ENGINE_ASSERT(configured(), "a ledger is configured before it advances");
  const u32 capacity = config_.capacity;
  restarted_ = !started_ || tick != last_tick_ + 1;
  if (restarted_) std::fill(ends_.begin(), ends_.end(), u64{0});
  started_ = true;
  last_tick_ = tick;
  stats_ = LedgerStats{};
  spawns_.clear();

  u32 flying = 0;
  for (u64& end : ends_) {
    if (end == 0) continue;
    if (end <= tick) {
      end = 0;
      ++stats_.retired;
    } else {
      ++flying;
    }
  }

  // The emitters that may throw, by id. Two of one id would share their draws and leave the order
  // to the caller's list, so neither throws.
  order_.clear();
  for (u32 i = 0; i < emitters.size(); ++i) {
    if (check_emitter(emitters[i], config_.air, &refusal_))
      order_.push_back(i);
    else
      ++stats_.emitters_refused;
  }
  std::sort(order_.begin(), order_.end(),
            [emitters](u32 a, u32 b) { return emitters[a].id < emitters[b].id; });

  counts_.clear();
  u64 thrown = 0;
  u64 wanted = 0;
  for (u32 at = 0; at < order_.size(); ++at) {
    const Id128 id = emitters[order_[at]].id;
    const bool twin = (at > 0 && emitters[order_[at - 1]].id == id) ||
                      (at + 1 < order_.size() && emitters[order_[at + 1]].id == id);
    if (twin) {
      refusal_ = "particles: two emitters share an id";
      ++stats_.emitters_refused;
      counts_.push_back(0);
      continue;
    }
    const u64 count = births_on_tick(emitters[order_[at]], tick, config_.tick_seconds);
    thrown += count;
    // Past `capacity` births of one emitter the rest are always the first the rule drops.
    counts_.push_back(static_cast<u32>(std::min<u64>(count, capacity)));
    wanted += counts_.back();
  }

  // More births than slots: everything in flight has lived some share of its life and a birth none,
  // so all of it goes, and then the births by the same rule, whose shares and ticks are equal.
  if (wanted > capacity) share_slots();
  const u32 born = static_cast<u32>(std::min<u64>(wanted, capacity));
  stats_.born = born;
  stats_.refused = thrown - born;
  const u32 room = capacity - flying;
  if (born > room) {
    stats_.evicted = born - room;
    make_room(stats_.evicted, tick);
  }
  stats_.alive = flying - stats_.evicted + born;

  // Births by emitter and index into the free slots in ascending order.
  u32 slot = 0;
  for (u32 at = 0; at < order_.size(); ++at) {
    const EmitterDesc& e = emitters[order_[at]];
    for (u32 index = 0; index < counts_[at]; ++index) {
      while (ends_[slot] != 0)
        ++slot;
      Spawn spawn;
      make_particle(e, config_.air, tick, index, config_.tick_seconds, config_.substeps,
                    spawn.state, spawn.birth);
      spawn.slot = slot;
      ends_[slot] = tick + spawn.birth.life_ticks;
      occupants_[slot] = Occupant{e.id, tick, spawn.birth.life_ticks, index};
      spawns_.push_back(spawn);
    }
  }
}

StepConstants ledger_constants(const ParticleLedger& ledger, Vec3 wind) noexcept {
  const LedgerConfig& c = ledger.config();
  return step_constants(wind, static_cast<f32>(c.air.temperature_k),
                        static_cast<f32>(c.tick_seconds), c.substeps, c.capacity);
}

void ParticleField::configure(u32 capacity) {
  states_.assign(capacity, ParticleState{});
  births_.assign(capacity, ParticleBirth{});
}

void ParticleField::release() noexcept {
  states_ = Vector<ParticleState>{};
  births_ = Vector<ParticleBirth>{};
}

void ParticleField::tick(const ParticleLedger& ledger, Vec3 wind) {
  ENGINE_ASSERT(states_.size() == ledger.config().capacity, "a field of the ledger's size");
  if (ledger.restarted()) configure(ledger.config().capacity);
  step_particles({states_.data(), states_.size()}, {births_.data(), births_.size()},
                 ledger_constants(ledger, wind));
  for (const Spawn& spawn : ledger.spawns()) {
    states_[spawn.slot] = spawn.state;
    births_[spawn.slot] = spawn.birth;
  }
}

}  // namespace engine::particles
