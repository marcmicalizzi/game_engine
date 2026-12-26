#include <core/base/assert.h>
#include <core/hash/hash.h>
#include <domain/economy/economy.h>
#include <foundation/tunables/tunables.h>

#include <utility>

namespace engine::economy {

namespace {

// Run-time sizes and bounds (ADR-0011): read once, by the host, into an `EconomyConfig`.
tunables::Int t_step_minutes{"sim.economy.step_minutes", 60, 1, 1440,
                             "Game minutes between the economy's steps"};

bool refuse(const char** why, const char* reason) noexcept {
  if (why != nullptr) *why = reason;
  return false;
}

constexpr bool within(i64 amount) noexcept {
  return amount >= -k_max_amount && amount <= k_max_amount;
}

constexpr u64 magnitude(i64 amount) noexcept {
  return amount < 0 ? u64{0} - static_cast<u64>(amount) : static_cast<u64>(amount);
}

// A count of what was lost stops at the largest u64 instead of starting again from nothing: 18,447
// of the largest pushes get there. `lost` is not below zero.
constexpr void add_lost(u64& total, i64 lost) noexcept {
  const u64 room = ~u64{0} - total;
  const u64 more = static_cast<u64>(lost);
  total += more < room ? more : room;
}

}  // namespace

EconomyConfig config_from_tunables() {
  EconomyConfig config;
  config.step = GameTime::from_minutes(static_cast<i64>(t_step_minutes.get()));
  return config;
}

Economy::Economy(const EconomyConfig& config) : config_(config) {
  ENGINE_VERIFY(config_.step.us > 0, "economy: a step is above zero");
}

// ---- names -------------------------------------------------------------------------------------

u32 Economy::name_position(Id128 id) const noexcept {
  u32 low = 0;
  u32 high = names_.size();
  while (low < high) {
    const u32 middle = low + (high - low) / 2u;
    if (names_[middle].id < id) {
      low = middle + 1u;
    } else {
      high = middle;
    }
  }
  return low;
}

const Economy::Name* Economy::find(Id128 id) const noexcept {
  const u32 position = name_position(id);
  if (position >= names_.size() || names_[position].id != id) return nullptr;
  return &names_[position];
}

void Economy::add_name(Id128 id, Kind kind, u32 index) {
  Name name;
  name.id = id;
  name.kind = kind;
  name.index = index;
  names_.insert(name_position(id), name);
}

// ---- declaration -------------------------------------------------------------------------------

bool Economy::add_variable(const VariableDesc& desc, i64 target, u32 price, VariableRef& out,
                           const char** why) {
  if (desc.id.is_null()) return refuse(why, "a variable needs an id");
  if (find(desc.id) != nullptr) return refuse(why, "the id is already in use");
  if (!within(desc.low) || !within(desc.high)) {
    return refuse(why, "a bound is past the largest amount");
  }
  if (desc.low > desc.baseline || desc.baseline > desc.high) {
    return refuse(why, "the baseline is outside the bounds");
  }
  if (desc.half_life.us <= 0 || desc.half_life.us > k_max_half_life_us) {
    return refuse(why, "the half-life is not above zero and within its limit");
  }
  if (desc.band < 0) return refuse(why, "a band is not below zero");

  Variable variable;
  variable.id = desc.id;
  variable.anchor = target;
  variable.target = target;
  variable.baseline = desc.baseline;
  variable.low = desc.low;
  variable.high = desc.high;
  variable.half_life_us = desc.half_life.us;
  variable.band = desc.band;
  variable.said = band_of(variable, target);
  variable.tile = desc.tile;
  variable.price = price;
  variables_.push_back(variable);
  // The step and a push never allocate: the list has room for every variable from here on.
  active_.reserve(variables_.capacity());
  out.index = variables_.size() - 1u;
  add_name(desc.id, Kind::Variable, out.index);
  return true;
}

bool Economy::define_variable(const VariableDesc& desc, VariableRef& out, const char** why) {
  return add_variable(desc, desc.baseline, k_none, out, why);
}

Id128 Economy::standing_id(Id128 from, Id128 to) const noexcept {
  if (config_.symmetric_standings && to < from) {
    const Id128 first = to;
    to = from;
    from = first;
  }
  // Two hashes of the four words in order, from two seeds, as one id.
  const u64 words[] = {from.hi, from.lo, to.hi, to.lo};
  u64 hi = 0x7374616E64696E67ull;  // "standing"
  u64 lo = k_hash_seed;
  for (const u64 word : words) {
    hi = hash_combine(hi, word);
    lo = hash_combine(lo, word);
  }
  return Id128::from_parts(hi, lo);
}

bool Economy::define_standing(const StandingDesc& desc, VariableRef& out, const char** why) {
  if (desc.from.is_null() || desc.to.is_null()) return refuse(why, "a standing needs two parties");
  if (desc.from == desc.to) return refuse(why, "a standing is between two parties, not one");
  VariableDesc variable;
  variable.id = standing_id(desc.from, desc.to);
  variable.baseline = desc.baseline;
  variable.low = desc.low;
  variable.high = desc.high;
  variable.half_life = desc.half_life;
  variable.band = desc.band;
  variable.tile = desc.tile;
  return define_variable(variable, out, why);
}

bool Economy::define_account(const AccountDesc& desc, AccountRef& out, const char** why) {
  if (desc.id.is_null() || desc.good.is_null()) {
    return refuse(why, "an account needs an id and a good");
  }
  if (desc.id == desc.good || find(desc.id) != nullptr) {
    return refuse(why, "the id is already in use");
  }
  if (desc.opening < 0 || desc.opening > k_max_amount) {
    return refuse(why, "an opening stock is from zero to the largest amount");
  }
  u32 good = 0;
  if (const Name* name = find(desc.good); name != nullptr) {
    if (name->kind != Kind::Good) return refuse(why, "the good's id names something else");
    good = name->index;
    if (desc.opening > k_max_amount - goods_[good].stock) {
      return refuse(why, "the good's stock would pass the largest amount");
    }
  } else {
    GoodTotals totals;
    totals.good = desc.good;
    goods_.push_back(totals);
    good = goods_.size() - 1u;
    add_name(desc.good, Kind::Good, good);
  }
  // Accounts opened as others are emptied add openings past the largest stock, so the ledger has a
  // limit of its own.
  if (desc.opening > k_max_flow - goods_[good].opening) {
    return refuse(why, "the good's openings would pass the ledger's limit");
  }
  goods_[good].opening += desc.opening;
  goods_[good].stock += desc.opening;

  Account account;
  account.id = desc.id;
  account.stock = desc.opening;
  account.good = good;
  accounts_.push_back(account);
  out.index = accounts_.size() - 1u;
  add_name(desc.id, Kind::Account, out.index);
  return true;
}

bool Economy::add_curve(std::span<const PricePoint> curve, CurveRef& out, const char** why) {
  if (!valid_curve(curve)) {
    return refuse(why, "a curve has one to eight points, coverage rising and ratio not");
  }
  Curve copy;
  for (usize i = 0; i < curve.size(); ++i)
    copy.points[i] = curve[i];
  copy.count = static_cast<u32>(curve.size());
  curves_.push_back(copy);
  out.index = curves_.size() - 1u;
  return true;
}

bool Economy::define_price(const PriceDesc& desc, VariableRef& out, const char** why) {
  if (desc.account.index >= accounts_.size()) return refuse(why, "a price follows an account");
  if (desc.curve.index >= curves_.size()) return refuse(why, "a price needs a curve");
  if (desc.need <= 0 || desc.need > k_max_amount) return refuse(why, "a need is above zero");
  if (desc.low_ratio < 0 || desc.low_ratio > k_unit || desc.high_ratio < k_unit ||
      desc.high_ratio > k_max_ratio) {
    return refuse(why, "a price's bounds hold its baseline and stay within the largest ratio");
  }
  // So that baseline * ratio stays inside an i64 and the bound inside the largest amount.
  if (desc.baseline <= 0 || desc.baseline > k_max_amount * k_unit / desc.high_ratio) {
    return refuse(why, "a baseline price is above zero, its upper bound within the largest amount");
  }
  Price price;
  price.need = desc.need;
  price.low_ratio = desc.low_ratio;
  price.high_ratio = desc.high_ratio;
  price.variable = variables_.size();
  price.account = desc.account.index;
  price.curve = desc.curve.index;
  price.next = accounts_[desc.account.index].first_price;

  VariableDesc variable;
  variable.id = desc.id;
  variable.baseline = desc.baseline;
  variable.low = desc.baseline * desc.low_ratio / k_unit;
  variable.high = desc.baseline * desc.high_ratio / k_unit;
  variable.half_life = desc.half_life;
  variable.band = desc.band;
  variable.tile = desc.tile;
  if (!add_variable(variable, price_target(price, desc.baseline), prices_.size(), out, why)) {
    return false;
  }
  prices_.push_back(price);
  accounts_[desc.account.index].first_price = prices_.size() - 1u;
  return true;
}

// ---- the bus -----------------------------------------------------------------------------------

bool Economy::attach(events::EventBus& bus, std::span<const Rule> rules, const char** why) {
  ENGINE_VERIFY(bus_ == nullptr, "economy: an economy attaches to one bus, once");
  Vector<Rule> sorted;
  sorted.reserve(static_cast<u32>(rules.size()));
  for (const Rule& rule : rules) {
    if (rule.id.is_null()) return refuse(why, "a rule needs an id");
    if (rule.type >= bus.type_count()) return refuse(why, "a rule names a type the bus carries");
    if (rule.target.is_null()) return refuse(why, "a rule names a target");
    if (!within(rule.amount)) return refuse(why, "a rule's amount is past the largest amount");
    // By id, so that which rule answers first is the game's data and not the order it was read in.
    u32 position = sorted.size();
    while (position > 0 && rule.id < sorted[position - 1u].id)
      --position;
    if (position > 0 && sorted[position - 1u].id == rule.id) {
      return refuse(why, "two rules have one id");
    }
    sorted.insert(position, rule);
  }
  rules_ = std::move(sorted);
  bus_ = &bus;
  push_type_ = bus.register_type<Push>();
  changed_type_ = bus.register_type<Changed>();
  source_ = bus.add_source("economy");
  Vector<u16> types;
  types.push_back(push_type_.index);
  for (const Rule& rule : rules_)
    types.push_back(rule.type);
  events::SubscriberDesc desc;
  desc.name = "economy";
  desc.context = this;
  desc.types = types;
  desc.handle = &Economy::handle;
  bus.subscribe(desc);
  return true;
}

void Economy::handle(void* context, const events::Event& event, events::Emitter& emit) {
  auto* self = static_cast<Economy*>(context);
  if (event.type() == self->push_type_.index) {
    const Push& push = event.as(self->push_type_);
    self->push_with(push.target, push.amount, &emit);
  }
  for (const Rule& rule : self->rules_) {
    if (rule.type != event.type()) continue;
    if (rule.accepts != nullptr && !rule.accepts(rule.context, event)) continue;
    self->push_with(rule.target, rule.amount, &emit);
  }
}

void Economy::clock(sim::SystemContext& context) {
  static_cast<Economy*>(context.context)->set_time(context.time);
}

void Economy::install(sim::SimScheduler& scheduler) {
  ENGINE_VERIFY(system_ == sim::k_no_system, "economy: an economy installs once");
  sim::SystemDesc desc;
  desc.name = "economy.clock";
  // `Input`, so the clock stands at the tick before the wheel and the bus are heard at `EventsIn`.
  desc.phase = sim::TickPhase::Input;
  desc.tiers = 0xFFu;
  desc.context = this;
  desc.begin_tick = &Economy::clock;
  const u16 system = scheduler.add_system(desc);
  set_time(scheduler.game_time());
  schedule(scheduler.wheel(), system);
}

void Economy::schedule(sim::TimingWheel& wheel, u16 system) {
  ENGINE_VERIFY(system_ == sim::k_no_system, "economy: an economy is scheduled once");
  system_ = system;
  sim::TimerPayload payload;
  payload.kind = k_step_timer;
  wheel.schedule_periodic(system, config_.step, GameTime{}, payload);
  sim::Summarizer summarizer;
  summarizer.name = "economy";
  summarizer.fn = &Economy::summarize;
  summarizer.context = this;
  summarizer.system = system;
  wheel.add_summarizer(summarizer);
}

void Economy::summarize(void* context, const sim::SummarizeInterval& interval) {
  // A value is worked out from its last push when it is asked for, so an interval needs no work;
  // what crossed a band in it is said once, at the next step, since a summarized interval raises
  // no events (docs/subsystems/sim.md).
  static_cast<Economy*>(context)->set_time(interval.to);
}

bool Economy::on_timer(const sim::TimerEvent& event) {
  if (system_ == sim::k_no_system || event.system != system_) return false;
  if (event.payload.kind != k_step_timer) return false;
  step(event.at);
  return true;
}

// ---- time --------------------------------------------------------------------------------------

void Economy::set_time(GameTime now) noexcept {
  if (now > now_) now_ = now;
}

i64 Economy::value_at(const Variable& variable, i64 at_us) noexcept {
  return variable.target + decay(variable.anchor - variable.target, at_us - variable.anchor_us,
                                 variable.half_life_us);
}

i64 Economy::band_of(const Variable& variable, i64 value) noexcept {
  return variable.band == 0 ? 0 : (value - variable.baseline) / variable.band;
}

bool Economy::say(Variable& variable, i64 value, events::Emitter* emit) {
  const i64 band = band_of(variable, value);
  if (band == variable.said) return true;
  if (bus_ != nullptr) {
    if (emit == nullptr) return false;  // a direct push: the next step says it
    Changed changed;
    changed.subject = variable.id;
    changed.value = value;
    changed.target = variable.target;
    changed.band = band;
    changed.previous_band = variable.said;
    events::RaiseOptions options;
    options.tile = variable.tile;
    if (!emit->raise(changed_type_, changed, options)) {
      ++counters_.changed_refused;
      return false;
    }
    ++counters_.changed_raised;
  }
  variable.said = band;
  return true;
}

u32 Economy::step(GameTime at) {
  set_time(at);
  ++counters_.steps;
  const u32 visited = active_.size();
  counters_.visited += visited;
  events::Emitter emit;
  // Keyed by the step's own time: two steps in one tick are two keys.
  if (bus_ != nullptr) emit = bus_->emitter(source_, static_cast<u64>(at.us));
  u32 kept = 0;
  for (u32 i = 0; i < visited; ++i) {
    const u32 index = active_[i];
    Variable& variable = variables_[index];
    const i64 value = value_at(variable, at.us);
    const bool settled = value == variable.target;
    if (settled) {
      // One spelling of rest, whichever step found it.
      variable.anchor = variable.target;
      variable.anchor_us = 0;
    }
    const bool said = say(variable, value, &emit);
    if (settled && said) {
      variable.is_active = 0;
    } else {
      active_[kept++] = index;
    }
  }
  active_.resize(kept);
  return visited;
}

void Economy::activate(u32 variable) {
  if (variables_[variable].is_active != 0) return;
  variables_[variable].is_active = 1;
  const Id128 id = variables_[variable].id;
  u32 low = 0;
  u32 high = active_.size();
  while (low < high) {
    const u32 middle = low + (high - low) / 2u;
    if (variables_[active_[middle]].id < id) {
      low = middle + 1u;
    } else {
      high = middle;
    }
  }
  active_.insert(low, variable);
}

// ---- moving things -----------------------------------------------------------------------------

PushResult Economy::push(Id128 target, i64 amount) { return push_with(target, amount, nullptr); }

PushResult Economy::push_with(Id128 target, i64 amount, events::Emitter* emit) {
  PushResult result;
  if (!within(amount)) {
    ++counters_.refused_amounts;
    return result;
  }
  const Name* name = find(target);
  if (name == nullptr || name->kind == Kind::Good) {
    ++counters_.unknown_targets;
    return result;
  }
  result = name->kind == Kind::Variable ? push_variable(name->index, amount, emit)
                                        : push_account(name->index, amount);
  ++counters_.pushes;
  if (result.lost != 0) ++counters_.clamped;
  return result;
}

PushResult Economy::push_variable(u32 index, i64 amount, events::Emitter* emit) {
  Variable& variable = variables_[index];
  const i64 before = value_at(variable, now_.us);
  // Each at most 10^15 from zero, so the sum is inside an i64.
  i64 after = before + amount;
  if (after < variable.low) after = variable.low;
  if (after > variable.high) after = variable.high;
  PushResult result;
  result.known = true;
  result.applied = after - before;
  result.lost = static_cast<i64>(magnitude(amount - result.applied));
  add_lost(variable.lost, result.lost);
  if (result.applied == 0) return result;
  variable.anchor = after;
  // Pushed back to its target is at rest, spelled as the step spells it.
  variable.anchor_us = after == variable.target ? 0 : now_.us;
  const bool said = say(variable, after, emit);
  if (after != variable.target || !said) activate(index);
  return result;
}

PushResult Economy::push_account(u32 index, i64 amount) {
  GoodTotals& good = goods_[accounts_[index].good];
  PushResult result;
  result.known = true;
  if (amount >= 0) {
    const i64 room = room_to_produce(good);
    result.applied = amount < room ? amount : room;
    good.produced += result.applied;
  } else {
    const i64 there = accounts_[index].stock;
    result.applied = -amount < there ? amount : -there;
    good.consumed -= result.applied;
  }
  result.lost = static_cast<i64>(magnitude(amount - result.applied));
  add_lost(good.lost, result.lost);
  good.stock += result.applied;
  move_stock(index, result.applied);
  return result;
}

i64 Economy::room_to_produce(const GoodTotals& good) const noexcept {
  const i64 stock = k_max_amount - good.stock;
  const i64 ledger = k_max_flow - good.produced;
  return stock < ledger ? stock : ledger;
}

void Economy::move_stock(u32 account, i64 delta) {
  if (delta == 0) return;
  accounts_[account].stock += delta;
  for (u32 i = accounts_[account].first_price; i != k_none; i = prices_[i].next)
    follow(prices_[i]);
}

i64 Economy::price_target(const Price& price, i64 baseline) const noexcept {
  const Curve& curve = curves_[price.curve];
  i64 ratio = price_ratio(std::span<const PricePoint>(curve.points, curve.count),
                          coverage_of(accounts_[price.account].stock, price.need));
  if (ratio < price.low_ratio) ratio = price.low_ratio;
  if (ratio > price.high_ratio) ratio = price.high_ratio;
  return baseline * ratio / k_unit;
}

void Economy::follow(const Price& price) {
  Variable& variable = variables_[price.variable];
  const i64 target = price_target(price, variable.baseline);
  if (target == variable.target) return;
  // The value stands where it is and settles to the new target from there.
  variable.anchor = value_at(variable, now_.us);
  variable.anchor_us = now_.us;
  variable.target = target;
  activate(price.variable);
}

bool Economy::set_need(VariableRef price, i64 need) {
  if (price.index >= variables_.size() || variables_[price.index].price == k_none) return false;
  if (need <= 0 || need > k_max_amount) return false;
  Price& changed = prices_[variables_[price.index].price];
  changed.need = need;
  follow(changed);
  return true;
}

Flow Economy::transfer(AccountRef from, AccountRef to, i64 amount) {
  if (from.index >= accounts_.size() || to.index >= accounts_.size()) return Flow::UnknownAccount;
  if (amount <= 0 || amount > k_max_amount) return Flow::BadAmount;
  if (accounts_[from.index].good != accounts_[to.index].good) return Flow::DifferentGoods;
  if (amount > accounts_[from.index].stock) return Flow::NotEnough;
  if (from.index == to.index) return Flow::Done;
  // The receiver cannot pass the limit: both are within one good's stock, which has not moved.
  move_stock(from.index, -amount);
  move_stock(to.index, amount);
  return Flow::Done;
}

Flow Economy::transfer_share(AccountRef from, AccountRef to, i64 share, i64* moved) {
  if (moved != nullptr) *moved = 0;
  if (from.index >= accounts_.size() || to.index >= accounts_.size()) return Flow::UnknownAccount;
  if (share < 0 || share > k_unit) return Flow::BadAmount;
  if (accounts_[from.index].good != accounts_[to.index].good) return Flow::DifferentGoods;
  const i64 amount = accounts_[from.index].stock * share / k_unit;
  if (amount == 0) return Flow::Done;
  const Flow flow = transfer(from, to, amount);
  if (flow == Flow::Done && moved != nullptr) *moved = amount;
  return flow;
}

Flow Economy::produce(AccountRef account, i64 amount) {
  if (account.index >= accounts_.size()) return Flow::UnknownAccount;
  if (amount <= 0 || amount > k_max_amount) return Flow::BadAmount;
  GoodTotals& good = goods_[accounts_[account.index].good];
  if (amount > room_to_produce(good)) return Flow::OverLimit;
  good.produced += amount;
  good.stock += amount;
  move_stock(account.index, amount);
  return Flow::Done;
}

Flow Economy::consume(AccountRef account, i64 amount) {
  if (account.index >= accounts_.size()) return Flow::UnknownAccount;
  if (amount <= 0 || amount > k_max_amount) return Flow::BadAmount;
  if (amount > accounts_[account.index].stock) return Flow::NotEnough;
  GoodTotals& good = goods_[accounts_[account.index].good];
  good.consumed += amount;
  good.stock -= amount;
  move_stock(account.index, -amount);
  return Flow::Done;
}

// ---- reading -----------------------------------------------------------------------------------

i64 Economy::value(VariableRef variable) const noexcept {
  return value_at(variables_[variable.index], now_.us);
}
i64 Economy::target(VariableRef variable) const noexcept {
  return variables_[variable.index].target;
}
u64 Economy::lost(VariableRef variable) const noexcept { return variables_[variable.index].lost; }
i64 Economy::stock(AccountRef account) const noexcept { return accounts_[account.index].stock; }

bool Economy::totals(Id128 good, GoodTotals& out) const noexcept {
  const Name* name = find(good);
  if (name == nullptr || name->kind != Kind::Good) return false;
  out = goods_[name->index];
  return true;
}

bool Economy::conserved() const {
  Vector<i64> sums(goods_.size(), i64{0});
  for (const Account& account : accounts_) {
    if (account.stock < 0) return false;
    sums[account.good] += account.stock;
  }
  for (u32 i = 0; i < goods_.size(); ++i) {
    const GoodTotals& good = goods_[i];
    if (sums[i] != good.stock) return false;
    if (good.opening + good.produced - good.consumed != good.stock) return false;
  }
  return true;
}

void Economy::append_state(Vector<u64>& out) const {
  const auto put = [&out](i64 word) { out.push_back(static_cast<u64>(word)); };
  put(now_.us);
  for (const Name& name : names_) {
    out.push_back(name.id.hi);
    out.push_back(name.id.lo);
    if (name.kind == Kind::Variable) {
      const Variable& variable = variables_[name.index];
      put(variable.anchor);
      put(variable.anchor_us);
      put(variable.target);
      put(variable.said);
      out.push_back(variable.lost);
      if (variable.price != k_none) put(prices_[variable.price].need);
    } else if (name.kind == Kind::Account) {
      put(accounts_[name.index].stock);
    } else {
      const GoodTotals& good = goods_[name.index];
      put(good.opening);
      put(good.produced);
      put(good.consumed);
      put(good.stock);
      out.push_back(good.lost);
    }
  }
}

u64 Economy::state_hash() const {
  Vector<u64> words;
  append_state(words);
  return hash_bytes(words.data(), words.size() * sizeof(u64));
}

}  // namespace engine::economy
