#pragma once

// The economy capability (docs/subsystems/economy.md; docs/plan/05-simulation.md §5.7; ADR-0027;
// roadmap S54).
//
// The mechanism only: bounded values that events push and that settle back to a baseline, stocks
// that only a transfer, a production or a consumption moves, prices that follow a stock's cover of
// a need, and standings between two parties. Which goods exist, what a fire does to flour and what
// a price means are the game's (05 §5.1): it declares them, and maps its own events onto pushes by
// a table of rules.
//
// **Fixed point throughout.** Every amount is an i64 in thousandths of a unit, every time an i64 of
// microseconds, and nothing here is a float, so two machines hold the same bytes.
//
// **A value is a function of when it is asked.** A variable keeps where it was at its last push and
// when; what it is now is worked out from that in one step however long ago it was
// (`domain/economy/decay.h`). So one step of a month and 720 steps of an hour leave the same state,
// a skipped month costs nothing, and the hourly step exists only to say what crossed a band and to
// let go of what has settled.
//
// **Rounding, once:** toward zero. A stock is moved in whole thousandths and a share's remainder
// stays in the account that paid, so nothing appears or vanishes; a deviation loses its fraction,
// so it settles instead of stalling a thousandth away.
//
// Determinism stance (ADR-0010): `hashed`. LOD policy: none of its own by distance; it holds
// aggregates, never people, runs the same at every tier, and a fast-forward passes it by
// (`schedule`). Not thread-safe: the bus delivers serially, and a host calls it from one thread.

#include <core/base/macros.h>
#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/ids/id128.h>
#include <core/time/time.h>
#include <domain/economy/decay.h>
#include <domain/events/events.h>
#include <domain/sim/scheduler.h>
#include <domain/sim/timing_wheel.h>

#include <schemas/economy.h>
#include <span>

namespace engine::economy {

inline constexpr u32 k_none = 0xFFFF'FFFFu;
// What a good may have produced, and consumed, since the economy was made: past it a production is
// refused, so the ledger's sums stay inside an i64. Four thousand times the largest stock.
inline constexpr i64 k_max_flow = 4'000'000'000'000'000'000;
// `TimerPayload::kind` of the economy's periodic timer.
inline constexpr u32 k_step_timer = 0x45434F4Eu;  // "ECON"

// Places in the economy's arrays, in the order things were defined. They never move.
struct VariableRef {
  u32 index = k_none;
  bool valid() const noexcept { return index != k_none; }
};
struct AccountRef {
  u32 index = k_none;
  bool valid() const noexcept { return index != k_none; }
};
struct CurveRef {
  u32 index = k_none;
  bool valid() const noexcept { return index != k_none; }
};

// A bounded value. It starts settled at its baseline.
struct VariableDesc {
  Id128 id;
  i64 baseline = 0;
  i64 low = 0;
  i64 high = 0;
  // How long half of a deviation takes to go. Above zero; there is no default, because none of the
  // sources gives one (docs/experiments/economy-grounding.md).
  GameTime half_life;
  // A `Changed` is raised when the value is in another band than the last one said: whole bands
  // from the baseline, toward zero. 0 never says anything.
  i64 band = 0;
  // The tile its `Changed` carries, for subscribers that filter by it.
  u64 tile = events::k_any_tile;
};

// The standing of `from` toward `to`. Whether the two directions are one value is the economy's
// `EconomyConfig::symmetric_standings`.
struct StandingDesc {
  Id128 from;
  Id128 to;
  i64 baseline = 0;
  i64 low = 0;
  i64 high = 0;
  GameTime half_life;
  i64 band = 0;
  u64 tile = events::k_any_tile;
};

// A stock of one good at one place. What the place is, is the game's.
struct AccountDesc {
  Id128 id;
  Id128 good;
  i64 opening = 0;
};

// A price: a variable whose target is its baseline times the curve's ratio at the account's cover
// of the need. It starts settled at that target.
struct PriceDesc {
  Id128 id;
  AccountRef account;
  // The stock at which the need is covered whole. Above zero.
  i64 need = 0;
  i64 baseline = 0;
  // The price's bounds, as ratios to the baseline in thousandths.
  i64 low_ratio = k_unit;
  i64 high_ratio = k_unit;
  CurveRef curve;
  GameTime half_life;
  i64 band = 0;
  u64 tile = events::k_any_tile;
};

// One line of a game's table: an event of this type pushes this target by this amount. Several
// rules answer one event in the order of their ids, whatever order the table lists them in: two
// pushes at one bound leave different values either way round.
struct Rule {
  Id128 id;  // the rule's own, unlike any other rule's of the table
  u16 type = events::k_invalid_type;
  Id128 target;
  i64 amount = 0;
  // Optional: whether this event counts, from its payload. Must be a function of the event and of
  // simulation state alone. Null takes every event of the type.
  bool (*accepts)(void* context, const events::Event& event) = nullptr;
  void* context = nullptr;
};

// How a movement of stock ended. Anything but `Done` moved nothing.
enum class Flow : u8 {
  Done,
  UnknownAccount,
  BadAmount,       // zero or less, or past `k_max_amount`
  DifferentGoods,  // a transfer between two goods
  NotEnough,       // more than is there
  OverLimit,       // the good's stock or ledger would pass its limit
};

struct PushResult {
  bool known = false;  // the target is a variable or an account, and the amount within its limit
  i64 applied = 0;     // what moved, signed
  i64 lost = 0;        // what did not fit, unsigned
};

// One good's ledger. `stock == opening + produced - consumed`, always.
struct GoodTotals {
  Id128 good;
  i64 opening = 0;
  i64 produced = 0;
  i64 consumed = 0;
  i64 stock = 0;  // the sum over its accounts
  u64 lost = 0;   // what pushes asked for and did not get; stops at the largest u64
};

struct EconomyCounters {
  u64 pushes = 0;           // pushes that found their target
  u64 clamped = 0;          // ... of which some part was lost
  u64 unknown_targets = 0;  // pushes that name nothing here (another economy's, a mistake)
  u64 refused_amounts = 0;  // pushes past `k_max_amount`
  u64 changed_raised = 0;
  u64 changed_refused = 0;  // `Changed` the bus refused; said again at the next step
  u64 steps = 0;
  u64 visited = 0;  // variables the steps looked at
};

struct EconomyConfig {
  // How often the economy looks for crossed bands and settled variables.
  GameTime step = GameTime::from_hours(1);
  // One value for both directions of a pair, or one each. The game's choice.
  bool symmetric_standings = true;
};

// The tunable `sim.economy.step_minutes`, read once.
EconomyConfig config_from_tunables();

class Economy {
 public:
  explicit Economy(const EconomyConfig& config = {});
  ENGINE_NON_COPYABLE(Economy);

  // --- declaration (cold) --------------------------------------------------------------------
  //
  // False, and nothing added, for a description that breaks a stated limit or an id already in
  // use: one id names one variable, account or good. `why` is then a sentence.

  bool define_variable(const VariableDesc& desc, VariableRef& out, const char** why = nullptr);
  bool define_standing(const StandingDesc& desc, VariableRef& out, const char** why = nullptr);
  bool define_account(const AccountDesc& desc, AccountRef& out, const char** why = nullptr);
  bool add_curve(std::span<const PricePoint> curve, CurveRef& out, const char** why = nullptr);
  bool define_price(const PriceDesc& desc, VariableRef& out, const char** why = nullptr);

  // The id of the standing of `from` toward `to`: a function of the two, and of which comes first
  // only when standings are not symmetric.
  Id128 standing_id(Id128 from, Id128 to) const noexcept;

  // --- the bus -------------------------------------------------------------------------------

  // Subscribes to `Push` and to every type the rules name, and raises `Changed`. Once; the types
  // are registered with the bus before, the rules are copied, and the bus outlives the economy. A
  // rule with no id or another's, no type, no target or an amount past `k_max_amount` refuses the
  // table.
  //
  // With a rule on `Changed`, one this economy says while answering an event is heard the tick
  // after (the bus's guard against self-loops). One its step says answers no event, so it is heard
  // at the bus's next delivery, which is that tick's under `install`, and the rule pushes then;
  // what that push says is the tick after's.
  bool attach(events::EventBus& bus, std::span<const Rule> rules = {}, const char** why = nullptr);

  // Adds the economy's clock to the scheduler's table and its step to the wheel. The host's event
  // sink hands `on_timer` what the wheel delivers. Once.
  void install(sim::SimScheduler& scheduler);
  // The step alone, on a wheel: a periodic of `system` on the whole step, and a summarizer that
  // moves the clock, since a value needs no catching up.
  void schedule(sim::TimingWheel& wheel, u16 system);
  // True when the timer was the economy's, which then stepped.
  bool on_timer(const sim::TimerEvent& event);

  // --- time ----------------------------------------------------------------------------------

  // What pushes and reads are at. Never goes back.
  void set_time(GameTime now) noexcept;
  GameTime now() const noexcept { return now_; }

  // The step: every variable away from rest, in id order, says so if it is in another band and is
  // let go once it has settled. Returns how many it visited.
  u32 step(GameTime at);

  // --- moving things -------------------------------------------------------------------------

  // A variable or an account by id. What does not fit is lost and counted.
  PushResult push(Id128 target, i64 amount);
  // The need a price's stock is measured against. False for a variable that is no price, or a need
  // of zero or less.
  bool set_need(VariableRef price, i64 need);

  // Whole or not at all.
  Flow transfer(AccountRef from, AccountRef to, i64 amount);
  Flow produce(AccountRef account, i64 amount);
  Flow consume(AccountRef account, i64 amount);
  // Moves `share` thousandths (0 to 1,000) of what `from` holds, rounded down: the remainder stays
  // where it was. `moved` is what went.
  Flow transfer_share(AccountRef from, AccountRef to, i64 share, i64* moved = nullptr);

  // --- reading -------------------------------------------------------------------------------

  i64 value(VariableRef variable) const noexcept;
  i64 target(VariableRef variable) const noexcept;
  // What clamping has cost the variable in all; it stops at the largest u64.
  u64 lost(VariableRef variable) const noexcept;
  i64 stock(AccountRef account) const noexcept;
  bool totals(Id128 good, GoodTotals& out) const noexcept;
  // Variables the next step visits.
  u32 active() const noexcept { return active_.size(); }
  const EconomyCounters& counters() const noexcept { return counters_; }

  // The conservation check of 05 §5.7: every good's accounts add up to its ledger. Walks every
  // account and allocates; for tests and telemetry, not for a tick.
  bool conserved() const;

  // Everything that decides what the economy does next, in id order, as words; and their hash.
  void append_state(Vector<u64>& out) const;
  u64 state_hash() const;

 private:
  friend struct SizeProbe;  // tests/size_table.cpp

  // One bounded value: 112 bytes, no padding.
  struct Variable {
    Id128 id;
    i64 anchor = 0;     // its value at `anchor_us`
    i64 anchor_us = 0;  // 0 once settled, when the anchor is the target
    i64 target = 0;
    i64 baseline = 0;
    i64 low = 0;
    i64 high = 0;
    i64 half_life_us = 0;
    i64 band = 0;
    i64 said = 0;  // the band last said
    u64 lost = 0;
    u64 tile = 0;
    u32 price = k_none;
    u32 is_active = 0;
  };
  struct Account {
    Id128 id;
    i64 stock = 0;
    u32 good = 0;
    u32 first_price = k_none;  // the prices that follow it, a list through `Price::next`
  };
  struct Price {
    i64 need = 0;
    i64 low_ratio = 0;
    i64 high_ratio = 0;
    u32 variable = 0;
    u32 account = 0;
    u32 curve = 0;
    u32 next = k_none;
  };
  struct Curve {
    PricePoint points[k_max_curve_points];
    u32 count = 0;
    u32 pad = 0;
  };
  enum class Kind : u32 { Variable, Account, Good };
  struct Name {
    Id128 id;
    Kind kind = Kind::Variable;
    u32 index = 0;
  };

  static void clock(sim::SystemContext& context);
  static void handle(void* context, const events::Event& event, events::Emitter& emit);
  static void summarize(void* context, const sim::SummarizeInterval& interval);

  u32 name_position(Id128 id) const noexcept;
  const Name* find(Id128 id) const noexcept;
  void add_name(Id128 id, Kind kind, u32 index);
  bool add_variable(const VariableDesc& desc, i64 target, u32 price, VariableRef& out,
                    const char** why);
  void activate(u32 variable);

  static i64 value_at(const Variable& variable, i64 at_us) noexcept;
  static i64 band_of(const Variable& variable, i64 value) noexcept;
  bool say(Variable& variable, i64 value, events::Emitter* emit);
  PushResult push_with(Id128 target, i64 amount, events::Emitter* emit);
  PushResult push_variable(u32 index, i64 amount, events::Emitter* emit);
  PushResult push_account(u32 index, i64 amount);
  i64 room_to_produce(const GoodTotals& good) const noexcept;
  void move_stock(u32 account, i64 delta);
  i64 price_target(const Price& price, i64 baseline) const noexcept;
  void follow(const Price& price);

  EconomyConfig config_;
  GameTime now_;
  Vector<Variable> variables_;
  Vector<Account> accounts_;
  Vector<Price> prices_;
  Vector<Curve> curves_;
  Vector<GoodTotals> goods_;
  Vector<Name> names_;   // sorted by id
  Vector<u32> active_;   // variables away from rest or with a band unsaid, sorted by id
  Vector<Rule> rules_;   // sorted by id, once, when attached
  EconomyCounters counters_;

  events::EventBus* bus_ = nullptr;
  events::EventType<Push> push_type_;
  events::EventType<Changed> changed_type_;
  u32 source_ = 0;
  u16 system_ = sim::k_no_system;
};

}  // namespace engine::economy
