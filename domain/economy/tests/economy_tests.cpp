// The economy without a bus (docs/subsystems/economy.md): bounded variables that settle, stocks
// that are conserved, prices that follow a stock, standings, and what the limits refuse.

#include <core/containers/vector.h>
#include <core/hash/hash.h>
#include <core/ids/id128.h>
#include <core/memory/memory.h>
#include <core/time/time.h>
#include <domain/economy/economy.h>
#include <domain/sim/timing_wheel.h>

#include <doctest/doctest.h>

using namespace engine;
using namespace engine::economy;

namespace {

constexpr Id128 id(u64 n) { return Id128::from_parts(0x5354ull, n); }

VariableDesc variable(u64 n, i64 baseline, i64 low, i64 high, i64 half_life_hours) {
  VariableDesc desc;
  desc.id = id(n);
  desc.baseline = baseline;
  desc.low = low;
  desc.high = high;
  desc.half_life = GameTime::from_hours(half_life_hours);
  return desc;
}

AccountRef account(Economy& economy, u64 n, u64 good, i64 opening) {
  AccountDesc desc;
  desc.id = id(n);
  desc.good = id(good);
  desc.opening = opening;
  AccountRef out;
  REQUIRE(economy.define_account(desc, out));
  return out;
}

bool same_state(const Economy& a, const Economy& b) {
  Vector<u64> words_a;
  Vector<u64> words_b;
  a.append_state(words_a);
  b.append_state(words_b);
  if (words_a.size() != words_b.size()) return false;
  for (u32 i = 0; i < words_a.size(); ++i) {
    if (words_a[i] != words_b[i]) return false;
  }
  return true;
}

}  // namespace

TEST_CASE("variable: half of a push is left after one half-life") {
  Economy economy;
  VariableRef v;
  REQUIRE(economy.define_variable(variable(1, 5'000, 0, 20'000, 24), v));
  CHECK(economy.value(v) == 5'000);
  const PushResult pushed = economy.push(id(1), 10'001);
  CHECK(pushed.known);
  CHECK(pushed.applied == 10'001);
  CHECK(pushed.lost == 0);
  CHECK(economy.value(v) == 15'001);
  economy.set_time(GameTime::from_hours(24));
  CHECK(economy.value(v) == 10'000);  // 5,000 and the half of 10,001 with its fraction dropped
  economy.set_time(GameTime::from_hours(23));
  CHECK(economy.now() == GameTime::from_hours(24));  // the clock never goes back
}

TEST_CASE("variable: one step of a month and 720 of an hour leave the same state") {
  Economy once;
  Economy hourly;
  VariableRef a;
  VariableRef b;
  REQUIRE(once.define_variable(variable(1, 0, 0, 2'000'000, 168), a));
  REQUIRE(hourly.define_variable(variable(1, 0, 0, 2'000'000, 168), b));
  once.push(id(1), 1'000'000);
  hourly.push(id(1), 1'000'000);
  once.step(GameTime::from_hours(720));
  for (i64 hour = 1; hour <= 720; ++hour)
    hourly.step(GameTime::from_hours(hour));
  CHECK(once.value(a) == 51'270);
  CHECK(hourly.value(b) == 51'270);
  CHECK(same_state(once, hourly));
  CHECK(once.state_hash() == hourly.state_hash());
  // And past the end of it: 10^6 is gone after twenty half-lives, 3,360 hours.
  once.step(GameTime::from_hours(4'000));
  for (i64 hour = 721; hour <= 4'000; ++hour)
    hourly.step(GameTime::from_hours(hour));
  CHECK(once.active() == 0u);
  CHECK(hourly.active() == 0u);
  CHECK(same_state(once, hourly));
}

TEST_CASE("variable: a fast-forward past the hourly step loses nothing") {
  Economy forwarded;
  Economy hourly;
  VariableRef a;
  VariableRef b;
  REQUIRE(forwarded.define_variable(variable(1, 0, 0, 2'000'000, 168), a));
  REQUIRE(hourly.define_variable(variable(1, 0, 0, 2'000'000, 168), b));
  forwarded.push(id(1), 1'000'000);
  hourly.push(id(1), 1'000'000);

  sim::TimingWheel wheel;
  constexpr u16 k_system = 3;
  forwarded.schedule(wheel, k_system);
  auto deliver = [&forwarded](const sim::TimerEvent& event) { CHECK(forwarded.on_timer(event)); };
  const sim::EventSink sink = sim::make_sink(deliver);
  // 720 hours hold 720 steps; a budget of ten summarizes them away.
  const sim::FastForwardResult result =
      wheel.advance(GameTime{}, GameTime::from_hours(720), 10, sink);
  CHECK(result.over_budget);
  CHECK(result.coarsened == 1u);
  CHECK(result.delivered == 0u);
  for (i64 hour = 1; hour <= 720; ++hour)
    hourly.step(GameTime::from_hours(hour));
  CHECK(forwarded.counters().steps == 0u);
  CHECK(forwarded.value(a) == 51'270);
  CHECK(same_state(forwarded, hourly));
  // The step goes on where it left off, on the hour.
  wheel.advance(GameTime::from_hours(720), GameTime::from_hours(721), 10, sink);
  CHECK(forwarded.counters().steps == 1u);
  CHECK(forwarded.now() == GameTime::from_hours(721));
}

TEST_CASE("variable: no push leaves the range, and what is cut off is counted") {
  Economy economy;
  VariableRef v;
  REQUIRE(economy.define_variable(variable(1, 5'000, 0, 10'000, 24), v));
  PushResult result = economy.push(id(1), 7'000);
  CHECK(result.applied == 5'000);
  CHECK(result.lost == 2'000);
  CHECK(economy.value(v) == 10'000);
  result = economy.push(id(1), -12'000);
  CHECK(result.applied == -10'000);
  CHECK(result.lost == 2'000);
  CHECK(economy.value(v) == 0);
  CHECK(economy.lost(v) == 4'000u);
  CHECK(economy.counters().clamped == 2u);

  u64 random = k_hash_seed;
  u64 lost = economy.lost(v);
  for (i64 i = 1; i <= 2'000; ++i) {
    random = mix64(random + static_cast<u64>(i));
    economy.set_time(GameTime::from_minutes(i * 7));
    const i64 amount = static_cast<i64>(random % 40'001u) - 20'000;
    const i64 before = economy.value(v);
    const PushResult push = economy.push(id(1), amount);
    lost += static_cast<u64>(push.lost);
    CHECK(economy.value(v) == before + push.applied);
    CHECK(economy.value(v) >= 0);
    CHECK(economy.value(v) <= 10'000);
  }
  CHECK(economy.lost(v) == lost);
}

TEST_CASE("variable: it settles on its baseline and leaves the list the step walks") {
  Economy economy;
  VariableRef v;
  VariableRef still;
  REQUIRE(economy.define_variable(variable(1, 5'000, 0, 10'000, 24), v));
  REQUIRE(economy.define_variable(variable(2, 5'000, 0, 10'000, 24), still));
  CHECK(economy.active() == 0u);
  economy.push(id(1), 1'000);
  CHECK(economy.active() == 1u);
  // 1,000 is under 2^10: a thousandth is left at 239 hours and nothing at 240, ten half-lives.
  for (i64 hour = 1; hour <= 239; ++hour)
    CHECK(economy.step(GameTime::from_hours(hour)) == 1u);
  CHECK(economy.value(v) == 5'001);
  CHECK(economy.active() == 1u);
  CHECK(economy.step(GameTime::from_hours(240)) == 1u);
  CHECK(economy.value(v) == 5'000);
  CHECK(economy.active() == 0u);
  CHECK(economy.step(GameTime::from_hours(241)) == 0u);
  CHECK(economy.counters().visited == 240u);
  // Pushed out and back at once, it is at rest already: the next step lets it go.
  economy.push(id(1), 500);
  economy.push(id(1), -500);
  economy.step(GameTime::from_hours(242));
  CHECK(economy.active() == 0u);
}

TEST_CASE("stock: ten thousand random transfers keep the sum to the thousandth") {
  Economy economy;
  constexpr u64 k_good = 1;
  constexpr u32 k_accounts = 16;
  Vector<AccountRef> accounts;
  i64 opened = 0;
  for (u32 i = 0; i < k_accounts; ++i) {
    const i64 opening = static_cast<i64>(i) * 1'000 + 7;
    accounts.push_back(account(economy, 100u + i, k_good, opening));
    opened += opening;
  }
  REQUIRE(opened == 120'112);  // 1,000 * (0 + ... + 15) + 16 * 7

  u64 random = k_hash_seed;
  u32 done = 0;
  u32 refused = 0;
  for (u32 i = 0; i < 10'000u; ++i) {
    random = mix64(random + i);
    const AccountRef from = accounts[static_cast<u32>(random % k_accounts)];
    const AccountRef to = accounts[static_cast<u32>((random >> 8) % k_accounts)];
    Flow flow = Flow::Done;
    if ((random >> 63) != 0u) {
      flow = economy.transfer_share(from, to, static_cast<i64>((random >> 16) % 1'001u));
    } else {
      flow = economy.transfer(from, to, static_cast<i64>((random >> 16) % 10'000u) + 1);
    }
    if (flow == Flow::Done) {
      ++done;
    } else {
      CHECK(flow == Flow::NotEnough);
      ++refused;
    }
  }
  CHECK(done > 0u);
  CHECK(refused > 0u);
  i64 sum = 0;
  for (const AccountRef ref : accounts) {
    CHECK(economy.stock(ref) >= 0);
    sum += economy.stock(ref);
  }
  CHECK(sum == opened);
  GoodTotals totals;
  REQUIRE(economy.totals(id(k_good), totals));
  CHECK(totals.opening == opened);
  CHECK(totals.stock == opened);
  CHECK(totals.produced == 0);
  CHECK(totals.consumed == 0);
  CHECK(economy.conserved());
}

TEST_CASE("stock: a share's remainder stays with the account that paid") {
  Economy economy;
  const AccountRef a = account(economy, 1, 9, 1'001);
  const AccountRef b = account(economy, 2, 9, 0);
  i64 moved = 0;
  CHECK(economy.transfer_share(a, b, 500, &moved) == Flow::Done);  // half of 1,001
  CHECK(moved == 500);
  CHECK(economy.stock(a) == 501);
  CHECK(economy.stock(b) == 500);
  CHECK(economy.transfer_share(b, a, 1'000, &moved) == Flow::Done);
  CHECK(moved == 500);
  CHECK(economy.stock(b) == 0);
  CHECK(economy.transfer_share(b, a, 1'000, &moved) == Flow::Done);  // all of nothing
  CHECK(moved == 0);
  CHECK(economy.transfer_share(a, b, 1'001) == Flow::BadAmount);
}

TEST_CASE("stock: what cannot be done whole is not done at all") {
  Economy economy;
  const AccountRef a = account(economy, 1, 9, 1'000);
  const AccountRef b = account(economy, 2, 9, 0);
  const AccountRef other = account(economy, 3, 8, 0);
  const u64 before = economy.state_hash();
  CHECK(economy.transfer(a, b, 1'001) == Flow::NotEnough);
  CHECK(economy.consume(a, 1'001) == Flow::NotEnough);
  CHECK(economy.transfer(a, b, 0) == Flow::BadAmount);
  CHECK(economy.transfer(a, b, -5) == Flow::BadAmount);
  CHECK(economy.produce(a, -5) == Flow::BadAmount);
  CHECK(economy.transfer(a, other, 1) == Flow::DifferentGoods);
  CHECK(economy.transfer(a, AccountRef{}, 1) == Flow::UnknownAccount);
  CHECK(economy.state_hash() == before);
  CHECK(economy.transfer(a, b, 1'000) == Flow::Done);
  CHECK(economy.stock(a) == 0);
  CHECK(economy.stock(b) == 1'000);
  CHECK(economy.consume(b, 400) == Flow::Done);
  CHECK(economy.produce(a, 50) == Flow::Done);
  GoodTotals totals;
  REQUIRE(economy.totals(id(9), totals));
  CHECK(totals.opening == 1'000);
  CHECK(totals.produced == 50);
  CHECK(totals.consumed == 400);
  CHECK(totals.stock == 650);
  CHECK(economy.conserved());
}

TEST_CASE("stock: a push takes what is there, and counts what was not") {
  Economy economy;
  const AccountRef a = account(economy, 1, 9, 1'000);
  const PushResult burned = economy.push(id(1), -1'500);
  CHECK(burned.known);
  CHECK(burned.applied == -1'000);
  CHECK(burned.lost == 500);
  CHECK(economy.stock(a) == 0);
  GoodTotals totals;
  REQUIRE(economy.totals(id(9), totals));
  CHECK(totals.consumed == 1'000);
  CHECK(totals.lost == 500u);
  CHECK(economy.conserved());
}

TEST_CASE("price: a halved stock makes it dear, inside its bound, and refilling brings it back") {
  Economy economy;
  const AccountRef granary = account(economy, 1, 9, 1'000'000);
  CurveRef curve;
  REQUIRE(economy.add_curve(davenant_curve(), curve));
  PriceDesc desc;
  desc.id = id(2);
  desc.account = granary;
  desc.need = 1'000'000;
  desc.baseline = 2'000;
  desc.low_ratio = 500;
  desc.high_ratio = 4'000;
  desc.curve = curve;
  desc.half_life = GameTime::from_hours(72);
  VariableRef price;
  REQUIRE(economy.define_price(desc, price));
  CHECK(economy.value(price) == 2'000);
  CHECK(economy.active() == 0u);

  // Half the need is 5.5 times the price by the curve; the bound holds it at 4: 8,000.
  REQUIRE(economy.consume(granary, 500'000) == Flow::Done);
  CHECK(economy.target(price) == 8'000);
  CHECK(economy.value(price) == 2'000);  // nothing jumps
  i64 last = 2'000;
  for (i64 hour = 1; hour <= 720; ++hour) {
    economy.step(GameTime::from_hours(hour));
    CHECK(economy.value(price) >= last);
    CHECK(economy.value(price) < 8'000);
    last = economy.value(price);
    if (hour == 72) CHECK(last == 5'000);  // half of the way
  }
  CHECK(last == 7'995);  // 6,000 / 2^10 is 5.86, and its fraction is dropped

  REQUIRE(economy.produce(granary, 500'000) == Flow::Done);
  CHECK(economy.target(price) == 2'000);
  economy.step(GameTime::from_hours(720 + 72));
  CHECK(economy.value(price) == 4'997);  // 2,000 and the half of 5,995
  economy.step(GameTime::from_hours(720 + 12 * 72));
  CHECK(economy.value(price) == 2'001);  // 5,995 / 2^12 is 1.46
  economy.step(GameTime::from_hours(720 + 13 * 72));
  CHECK(economy.value(price) == 2'000);
  CHECK(economy.active() == 0u);

  // The need moves it as the stock does: twice the need is half the cover.
  CHECK(economy.set_need(price, 2'000'000));
  CHECK(economy.target(price) == 8'000);
  CHECK_FALSE(economy.set_need(price, 0));
  // More than is needed is no cheaper by this curve, which says nothing there.
  CHECK(economy.set_need(price, 500'000));
  CHECK(economy.target(price) == 2'000);
}

TEST_CASE("standing: one value for a pair, or one each way") {
  EconomyConfig config;
  Economy shared(config);
  CHECK(shared.standing_id(id(1), id(2)) == shared.standing_id(id(2), id(1)));
  config.symmetric_standings = false;
  Economy directed(config);
  CHECK(directed.standing_id(id(1), id(2)) != directed.standing_id(id(2), id(1)));
  CHECK(shared.standing_id(id(1), id(2)) == directed.standing_id(id(1), id(2)));

  StandingDesc desc;
  desc.from = id(1);
  desc.to = id(2);
  desc.low = -100'000;
  desc.high = 100'000;
  desc.half_life = GameTime::from_days(30);
  VariableRef one;
  REQUIRE(directed.define_standing(desc, one));
  desc.from = id(2);
  desc.to = id(1);
  VariableRef two;
  REQUIRE(directed.define_standing(desc, two));
  directed.push(directed.standing_id(id(1), id(2)), -40'000);
  CHECK(directed.value(one) == -40'000);
  CHECK(directed.value(two) == 0);
  directed.set_time(GameTime::from_days(30));
  CHECK(directed.value(one) == -20'000);

  VariableRef pair;
  REQUIRE(shared.define_standing(desc, pair));
  desc.from = id(1);
  desc.to = id(2);
  const char* why = nullptr;
  CHECK_FALSE(shared.define_standing(desc, pair, &why));  // the same value, already there
  CHECK(why != nullptr);
  desc.to = id(1);
  CHECK_FALSE(shared.define_standing(desc, pair));
}

TEST_CASE("limits: the largest legal values hold, and one past them is refused") {
  Economy economy;
  VariableRef v;
  // From one end to the other: a deviation of twice the largest amount.
  REQUIRE(economy.define_variable(variable(1, -k_max_amount, -k_max_amount, k_max_amount, 24), v));
  CHECK(economy.push(id(1), k_max_amount).lost == 0);
  CHECK(economy.push(id(1), k_max_amount).lost == 0);
  CHECK(economy.value(v) == k_max_amount);
  const PushResult full = economy.push(id(1), k_max_amount);
  CHECK(full.applied == 0);
  CHECK(full.lost == k_max_amount);
  economy.set_time(GameTime::from_hours(24));
  CHECK(economy.value(v) == 0);  // half of 2 * 10^15 above -10^15

  const PushResult past = economy.push(id(1), k_max_amount + 1);
  CHECK_FALSE(past.known);
  CHECK(past.applied == 0);
  CHECK(economy.counters().refused_amounts == 1u);
  CHECK(economy.value(v) == 0);

  VariableRef none;
  CHECK_FALSE(economy.define_variable(variable(2, 0, 0, k_max_amount + 1, 24), none));
  CHECK_FALSE(economy.define_variable(variable(2, 5, 6, 10, 24), none));  // baseline out of range
  CHECK_FALSE(economy.define_variable(variable(2, 0, 0, 10, 0), none));   // no half-life
  CHECK_FALSE(economy.define_variable(variable(1, 0, 0, 10, 24), none));  // the id is taken
  CHECK_FALSE(none.valid());

  // A good's whole stock is one largest amount over all of its accounts.
  const AccountRef a = account(economy, 10, 20, k_max_amount - 1);
  const AccountRef b = account(economy, 11, 20, 0);
  CHECK(economy.produce(b, 2) == Flow::OverLimit);
  CHECK(economy.stock(b) == 0);
  CHECK(economy.produce(b, 1) == Flow::Done);
  CHECK(economy.transfer(a, b, k_max_amount - 1) == Flow::Done);
  CHECK(economy.stock(b) == k_max_amount);
  CHECK(economy.push(id(11), 5).lost == 5);
  CHECK(economy.conserved());

  // A price's bound, not its baseline alone, is what has to fit.
  CurveRef curve;
  REQUIRE(economy.add_curve(davenant_curve(), curve));
  PriceDesc price;
  price.id = id(30);
  price.account = b;
  price.need = 1;
  price.baseline = k_max_amount * k_unit / k_max_ratio + 1;
  price.high_ratio = k_max_ratio;
  price.curve = curve;
  price.half_life = GameTime::from_hours(1);
  VariableRef ref;
  CHECK_FALSE(economy.define_price(price, ref));
  price.baseline -= 1;
  REQUIRE(economy.define_price(price, ref));
  REQUIRE(economy.consume(b, k_max_amount) == Flow::Done);
  CHECK(economy.target(ref) == price.baseline * 5'500 / k_unit);  // 5.5 * 10^12
}

TEST_CASE("the ledger: a good that is made and used for ever stops at its limit") {
  Economy economy;
  const AccountRef a = account(economy, 1, 9, 0);
  for (u32 i = 0; i < 4'000u; ++i) {
    REQUIRE(economy.produce(a, k_max_amount) == Flow::Done);
    REQUIRE(economy.consume(a, k_max_amount) == Flow::Done);
  }
  CHECK(economy.produce(a, 1) == Flow::OverLimit);  // 4,000 times 10^15 is `k_max_flow`
  CHECK(economy.conserved());

  // What pushes lose is counted up to the largest u64 and stops there: 18,446 pushes of 10^15 that
  // move nothing still fit under 2^64, and one more would have wrapped to 255,926,290,448,384.
  VariableRef full;
  REQUIRE(economy.define_variable(variable(2, 0, 0, 0, 24), full));
  for (u32 i = 0; i < 18'446u; ++i) {
    economy.push(id(1), -k_max_amount);  // the account is empty
    economy.push(id(2), k_max_amount);
  }
  GoodTotals totals;
  REQUIRE(economy.totals(id(9), totals));
  CHECK(totals.lost == 18'446'000'000'000'000'000u);
  CHECK(economy.lost(full) == 18'446'000'000'000'000'000u);
  for (u32 i = 0; i < 2u; ++i) {
    economy.push(id(1), -k_max_amount);
    economy.push(id(2), k_max_amount);
  }
  REQUIRE(economy.totals(id(9), totals));
  CHECK(totals.lost == ~u64{0});
  CHECK(economy.lost(full) == ~u64{0});
  CHECK(economy.conserved());
}

TEST_CASE("a push and a step allocate nothing") {
  Economy economy;
  for (u64 n = 1; n <= 200u; ++n) {
    VariableRef v;
    REQUIRE(economy.define_variable(variable(n, 0, -10'000, 10'000, 24), v));
  }
  const u64 before = mem::allocation_counter();
  for (u64 n = 200; n >= 1u; --n)
    economy.push(id(n), static_cast<i64>(n) * 10);
  const u32 moving = economy.active();
  for (i64 hour = 1; hour <= 400; ++hour)
    economy.step(GameTime::from_hours(hour));
  CHECK(mem::allocation_counter() == before);
  CHECK(moving == 200u);  // every push was taken, so the list was filled while it was counted
  CHECK(economy.active() == 0u);
}
