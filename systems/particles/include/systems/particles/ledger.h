#pragma once

// **Who is born, where and for how long** (roadmap R474; docs/subsystems/particles.md, "The
// ledger"). The ledger is the host's half of a pool of a fixed size. Each tick it retires the slots
// whose life has ended, works out every emitter's births, drops what the budget has no room for by
// one stated rule, and names a slot for each birth. It never asks a particle anything: a life is a
// number of ticks drawn at birth, so the ledger knows which slots are free without a read-back, and
// whoever holds the particles (`ParticleField` here, a device's buffers through device_particles.h)
// is told only what to write.
//
// Everything is a function of the emitters, their ids and the ticks since the ledger started: not
// of a frame, a thread or the order the emitters are given in.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/ids/id128.h>
#include <core/math/math.h>
#include <core/math/world.h>
#include <systems/particles/kernel.h>

#include <span>
#include <string>

#include <schemas/particles.h>

namespace engine::particles {

/// The air a particle flies through, still and at ground level: every number is
/// docs/experiments/particles-grounding.md's, "The air and gravity".
struct Air {
  f64 density_kg_m3 = 1.205;
  f64 viscosity_pa_s = 1.733e-5;
  f64 temperature_k = 288.15;  // what the viscosity is at
  f64 gravity_m_s2 = 9.80665;
};

/// The drag law's constant (the page's "How a small sphere slows").
inline constexpr f64 k_drag_delta = 9.06;

struct Range {
  f64 min = 0.0;
  f64 mean = 0.0;
  f64 max = 0.0;
};

/// An emitter as the ledger reads it: SI units, its times in ticks of the ledger's clock.
struct EmitterDesc {
  Id128 id;
  WorldPos position;
  Quat orientation;  // particles leave about its +y
  u32 seed = 0;
  f64 rate_per_s = 0.0;
  u32 burst = 0;
  u64 start_tick = 0;
  u64 duration_ticks = 0;  // 0: for ever
  Range speed_m_s;
  f64 spread_rad = 0.0;
  Range diameter_m;
  f64 density_kg_m3 = 0.0;
  Range life_s;
  f64 updraft_m_s = 0.0;
  Thermal thermal = Thermal::Cold;
  f64 temperature_k = 0.0;
  f64 cooling_s = 0.0;
  f64 diffusivity_m2_s = 0.0;
};

/// The ledger's form of a component at a place. `tick_seconds` is the ledger's tick, which a
/// duration is counted in; `clock_seconds` is what the game clock moves in one, which `start` is a
/// time of, and is longer where the world runs in time-lapse.
EmitterDesc emitter_desc(const Id128& id, WorldPos position, Quat orientation,
                         const Emitter& emitter, f64 tick_seconds, f64 clock_seconds) noexcept;

/// False, with a sentence naming the field, for an emitter that leaves unstated something it needs
/// (a zero), or states what cannot be: a mean outside its range, a spread past a half turn, a hot
/// particle no hotter than the air, a number that is not finite.
bool check_emitter(const EmitterDesc& emitter, const Air& air, std::string* error = nullptr);

/// A value in the range from `u` in (0, 1), whose mean over u is the range's: the least plus the
/// width times u^p, p = (max - mean) / (mean - min). The shape is a choice; the three numbers are
/// what sources give.
f64 draw(const Range& range, f64 u) noexcept;

/// How many particles the emitter throws on `tick`: the whole ones its rate completes in it, and on
/// its first the burst. Over any run of ticks from the first they sum to floor(rate * time).
u64 births_on_tick(const EmitterDesc& emitter, u64 tick, f64 tick_seconds) noexcept;

/// The `index`th particle the emitter throws on `tick`: a function of its arguments alone.
void make_particle(const EmitterDesc& emitter, const Air& air, u64 tick, u32 index,
                   f64 tick_seconds, u32 substeps, ParticleState& state,
                   ParticleBirth& birth) noexcept;

/// A birth and the slot it takes. Mirrored by `Spawn` in shaders/particle_step.slang.
struct Spawn {
  ParticleState state;
  ParticleBirth birth;
  u32 slot = 0;
  u32 pad[3] = {};
};

struct LedgerConfig {
  u32 capacity = 0;  // slots; the budget. Nothing is made for 0
  f64 tick_seconds = 1.0 / 60.0;
  u32 substeps = 1;
  Air air;
};

/// The last tick's account, but for `alive`: born + refused is what the emitters threw.
struct LedgerStats {
  u32 alive = 0;             // slots held after the tick
  u32 born = 0;              // spawns of the tick
  u32 retired = 0;           // lives that ended
  u32 evicted = 0;           // particles in flight dropped for a birth
  u64 refused = 0;           // births dropped
  u32 emitters_refused = 0;  // emitters check_emitter turned away, or that share an id
};

class ParticleLedger {
 public:
  /// Makes the slots and the room a tick of the most births needs, 140 bytes a slot: no later tick
  /// allocates for a particle. What a tick keeps of the emitters, two words each, grows to the most
  /// there have been. False, with a sentence and nothing held, for a capacity, a substep count or a
  /// tick of nothing.
  bool configure(const LedgerConfig& config, std::string* error = nullptr);
  /// Back to nothing held, memory included.
  void release() noexcept;
  bool configured() const noexcept { return config_.capacity != 0; }
  const LedgerConfig& config() const noexcept { return config_; }

  /// One tick. `tick` follows the last one given; any other (a load, a rewind, a skip) empties the
  /// pool first, which `restarted` then says and whoever holds the particles must follow. The
  /// emitters come in any order.
  ///
  /// **The budget's rule.** When the births want more slots than are free, the particle that has
  /// lived the largest share of its life goes first, so nothing newborn is refused while something
  /// older flies. Between equal shares goes the one thrown later within its emitter's tick, then
  /// the one born earlier, then the larger emitter id: a total order, and one that takes a crowd of
  /// births evenly from every emitter.
  void advance(u64 tick, std::span<const EmitterDesc> emitters);

  /// The tick's births, in ascending slots; valid until the next advance.
  std::span<const Spawn> spawns() const noexcept { return {spawns_.data(), spawns_.size()}; }
  /// Whether the last advance emptied the pool before it began.
  bool restarted() const noexcept { return restarted_; }
  const LedgerStats& stats() const noexcept { return stats_; }
  /// Why the last emitter was refused; empty while none has been.
  const std::string& refusal() const noexcept { return refusal_; }

  /// Who holds a slot.
  struct Occupant {
    Id128 emitter;
    u64 born = 0;
    u32 life_ticks = 0;
    u32 index = 0;  // among its emitter's births of that tick
  };
  bool held(u32 slot) const noexcept { return ends_[slot] != 0; }
  const Occupant& occupant(u32 slot) const noexcept { return occupants_[slot]; }

 private:
  void make_room(u32 wanted, u64 tick);
  void share_slots();

  LedgerConfig config_;
  Vector<u64> ends_;  // the tick a slot frees on; 0 is free
  Vector<Occupant> occupants_;
  Vector<u32> order_;       // the emitters that may throw, by id
  Vector<u32> counts_;      // the tick's births of each, in order_'s order
  Vector<u32> candidates_;  // make_room's
  Vector<Spawn> spawns_;
  LedgerStats stats_;
  std::string refusal_;
  u64 last_tick_ = 0;
  bool started_ = false;
  bool restarted_ = false;
};

/// The reference pool: the particles themselves on the CPU, stepped by the kernel. What a device's
/// buffers are held to, and what the capability keeps until a stage draws them.
class ParticleField {
 public:
  void configure(u32 capacity);
  void release() noexcept;
  /// One tick after the ledger's: everything that flies steps, then the tick's births are written,
  /// so a birth is seen at the emitter's mouth before it moves.
  void tick(const ParticleLedger& ledger, Vec3 wind);

  std::span<const ParticleState> states() const noexcept {
    return {states_.data(), states_.size()};
  }
  std::span<const ParticleBirth> births() const noexcept {
    return {births_.data(), births_.size()};
  }

 private:
  Vector<ParticleState> states_;
  Vector<ParticleBirth> births_;
};

/// The constants of a ledger's step in this wind.
StepConstants ledger_constants(const ParticleLedger& ledger, Vec3 wind) noexcept;

}  // namespace engine::particles
