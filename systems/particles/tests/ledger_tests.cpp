// Who is born, what a draw is, and the budget's rule (roadmap R474; docs/subsystems/particles.md,
// "The ledger" and "The budget").
#include "particles_fixtures.h"

#include <core/containers/vector.h>
#include <core/hash/hash.h>
#include <core/memory/memory.h>
#include <systems/particles/kernel.h>
#include <systems/particles/ledger.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <span>
#include <string>
#include <vector>

using namespace engine;
using namespace engine::particles;
using namespace engine::particles_test;

namespace {

u64 bytes_of(const ParticleField& field) {
  const u64 states = hash_bytes(field.states().data(), field.states().size_bytes());
  return hash_bytes(field.births().data(), field.births().size_bytes(), states);
}

u32 flying(const ParticleField& field) {
  u32 n = 0;
  for (usize slot = 0; slot < field.states().size(); ++slot)
    n += alive(field.states()[slot], field.births()[slot]) ? 1u : 0u;
  return n;
}

struct Pool {
  ParticleLedger ledger;
  ParticleField field;
  explicit Pool(const LedgerConfig& c) {
    std::string error;
    REQUIRE_MESSAGE(ledger.configure(c, &error), error);
    field.configure(c.capacity);
  }
  void tick(u64 now, const std::vector<EmitterDesc>& emitters, Vec3 wind = {}) {
    ledger.advance(now, emitters);
    field.tick(ledger, wind);
  }
};

// The slots an emitter holds, as the indices of its births, ascending.
std::vector<u32> kept(const ParticleLedger& ledger, const Id128& emitter) {
  std::vector<u32> out;
  for (u32 slot = 0; slot < ledger.config().capacity; ++slot)
    if (ledger.held(slot) && ledger.occupant(slot).emitter == emitter)
      out.push_back(ledger.occupant(slot).index);
  std::sort(out.begin(), out.end());
  return out;
}

}  // namespace

TEST_CASE("particles: an emitter throws its rate's whole particles and its burst once") {
  EmitterDesc e = grinder(1);
  e.start_tick = 7;
  e.rate_per_s = 90.0;
  e.burst = 5;
  CHECK(births_on_tick(e, 6, k_tick) == 0);
  CHECK(births_on_tick(e, 7, k_tick) == 6);  // the burst and the first of the rate
  for (const f64 rate : {0.5, 25.0, 90.0, 1234.5}) {
    CAPTURE(rate);
    e.rate_per_s = rate;
    e.burst = 0;
    u64 sum = 0;
    bool kept_up = true;
    for (u64 t = 7; t < 7 + 600; ++t) {
      sum += births_on_tick(e, t, k_tick);
      // Never a whole particle behind the rate, nor ahead of it.
      const f64 owed = rate * static_cast<f64>(t - 6) * k_tick;
      kept_up = kept_up && std::fabs(static_cast<f64>(sum) - owed) <= 1.0;
    }
    CHECK(kept_up);
  }
  e.rate_per_s = 60.0;
  e.duration_ticks = 30;
  u64 sum = 0;
  for (u64 t = 0; t < 600; ++t)
    sum += births_on_tick(e, t, k_tick);
  CHECK(sum >= 29);
  CHECK(sum <= 30);
}

TEST_CASE("particles: a start is a time of the game clock and a duration one of the flight") {
  const Id128 id = Id128::from_parts(1, 1);
  Emitter c;
  c.duration = 0.5f;
  // The world's first tick is 1, and an emitter that starts at 0 throws on it.
  CHECK(emitter_desc(id, WorldPos{}, Quat{}, c, k_tick, k_tick).start_tick == 1);
  // At an hour of a clock of 16,667 us a tick, 215,996 ticks have gone; made then, it throws next.
  c.start = 215996.0 * 0.016667;
  const EmitterDesc hour = emitter_desc(id, WorldPos{}, Quat{}, c, k_tick, 0.016667);
  CHECK(hour.start_tick == 215997);
  CHECK(hour.duration_ticks == 30);
  // In a time-lapse of a second a tick the flight's half second is still thirty ticks.
  c.start = 20.0;
  const EmitterDesc lapse = emitter_desc(id, WorldPos{}, Quat{}, c, k_tick, 1.0);
  CHECK(lapse.start_tick == 21);
  CHECK(lapse.duration_ticks == 30);
}

TEST_CASE("particles: a draw keeps its range and its mean") {
  // The page's steel spheres. The shape's deviation is 0.298 of the width, 17.9 um; five of the
  // mean's over 20,000 draws is 0.63 um.
  const Range sizes{10e-6, 30e-6, 70e-6};
  EmitterDesc e = grinder(1);
  f64 sum = 0.0;
  bool inside = true;
  constexpr u32 k_draws = 20000;
  for (u32 i = 0; i < k_draws; ++i) {
    ParticleState s;
    ParticleBirth b;
    make_particle(e, Air{}, 3, i, k_tick, 1, s, b);
    const f64 d = static_cast<f64>(b.diameter_m);
    inside = inside && d >= sizes.min * 0.999999 && d <= sizes.max * 1.000001;
    sum += d;
  }
  CHECK(inside);
  CHECK(std::fabs(sum / k_draws - sizes.mean) < 0.63e-6);
  CHECK(draw(one(3.0), 0.25) == 3.0);
}

TEST_CASE("particles: particles leave inside the cone, about the emitter's own up") {
  EmitterDesc e = fire(1);
  e.orientation = quat_from_axis_angle(Vec3{1.0f, 0.0f, 0.0f}, 0.7f);
  const Vec3 axis = rotate(e.orientation, Vec3{0.0f, 1.0f, 0.0f});
  const f32 rim = static_cast<f32>(std::cos(e.spread_rad));
  bool inside = true;
  f32 widest = 1.0f;
  for (u32 i = 0; i < 2000; ++i) {
    ParticleState s;
    ParticleBirth b;
    make_particle(e, Air{}, 0, i, k_tick, 1, s, b);
    const f32 speed = length(s.velocity);
    const f32 along = dot(s.velocity, axis) / speed;
    inside = inside && along >= rim - 1e-5f && speed >= 0.4999f && speed <= 4.0001f;
    widest = std::min(widest, along);
  }
  CHECK(inside);
  CHECK(widest < rim + 0.01f);  // and they fill it
}

TEST_CASE("particles: an emitter that states too little is refused by the field's name") {
  const Air air;
  const auto refusal = [&air](EmitterDesc e) {
    std::string error;
    CHECK_FALSE(check_emitter(e, air, &error));
    return error;
  };
  std::string error;
  CHECK_MESSAGE(check_emitter(grinder(1), air, &error), error);
  CHECK_MESSAGE(check_emitter(fire(1), air, &error), error);
  CHECK_MESSAGE(check_emitter(puff(1, 4, 0), air, &error), error);

  EmitterDesc e = grinder(1);
  e.density_kg_m3 = 0.0;
  CHECK(refusal(e).find("density_kg_m3") != std::string::npos);
  e = grinder(1);
  e.speed_m_s = Range{};
  CHECK(refusal(e).find("speed_max") != std::string::npos);
  e = grinder(1);
  e.diameter_m = Range{};
  CHECK(refusal(e).find("diameter_min") != std::string::npos);
  e = grinder(1);
  e.life_s = Range{};
  CHECK(refusal(e).find("life_min") != std::string::npos);
  e = grinder(1);
  e.temperature_k = 0.0;
  CHECK(refusal(e).find("temperature") != std::string::npos);
  e = grinder(1);
  e.cooling_s = 0.0;
  CHECK(refusal(e).find("cooling") != std::string::npos);
  e = grinder(1);
  e.rate_per_s = 0.0;
  CHECK(refusal(e).find("rate_per_s") != std::string::npos);
  e = grinder(1);
  e.diameter_m.mean = e.diameter_m.max;
  CHECK(refusal(e).find("diameter_mean") != std::string::npos);
  e = grinder(1);
  e.life_s.max = std::numeric_limits<f64>::infinity();
  CHECK(refusal(e).find("finite") != std::string::npos);
  e = grinder(1);
  e.id = Id128{};
  CHECK(refusal(e).find("id") != std::string::npos);
}

TEST_CASE("particles: a full pool drops the most-lived first, and by index between equals") {
  // Six thrown on tick 0, five on tick 3, room for eight: three must go, and the six are equal in
  // every share, so the three thrown last do.
  Pool pool(config(8));
  EmitterDesc a = puff(1, 6, 0);
  a.life_s = one(1.0);
  EmitterDesc b = puff(2, 5, 3);
  b.life_s = one(1.0);
  const std::vector<EmitterDesc> both = {b, a};
  for (u64 t = 0; t < 3; ++t)
    pool.tick(t, both);
  CHECK(pool.ledger.stats().alive == 6);
  pool.tick(3, both);
  CHECK(pool.ledger.stats().born == 5);
  CHECK(pool.ledger.stats().evicted == 3);
  CHECK(pool.ledger.stats().refused == 0);
  CHECK(pool.ledger.stats().alive == 8);
  CHECK(kept(pool.ledger, a.id) == std::vector<u32>{0, 1, 2});
  CHECK(kept(pool.ledger, b.id) == std::vector<u32>{0, 1, 2, 3, 4});

  // The share of the life and not the age: of an old one with long to go and a younger one nearly
  // done, the younger goes.
  Pool shares(config(2));
  EmitterDesc slow = puff(3, 1, 0);
  slow.life_s = one(10.0);
  EmitterDesc quick = puff(4, 1, 20);
  quick.life_s = one(0.25);
  EmitterDesc late = puff(5, 1, 30);
  const std::vector<EmitterDesc> three = {slow, quick, late};
  for (u64 t = 0; t <= 30; ++t)
    shares.tick(t, three);
  CHECK(kept(shares.ledger, slow.id).size() == 1);
  CHECK(kept(shares.ledger, quick.id).empty());
  CHECK(kept(shares.ledger, late.id).size() == 1);
}

TEST_CASE("particles: a crowd of births is dropped evenly from every emitter") {
  Pool pool(config(8));
  const EmitterDesc a = puff(1, 100, 1);
  const EmitterDesc b = puff(2, 100, 1);
  const EmitterDesc old = puff(3, 8, 0);
  const std::vector<EmitterDesc> all = {a, old, b};
  pool.tick(0, all);
  CHECK(pool.ledger.stats().alive == 8);
  pool.tick(1, all);
  CHECK(pool.ledger.stats().evicted == 8);  // a birth has lived nothing, so what flew goes first
  CHECK(pool.ledger.stats().born == 8);
  CHECK(pool.ledger.stats().refused == 192);
  CHECK(kept(pool.ledger, a.id) == std::vector<u32>{0, 1, 2, 3});
  CHECK(kept(pool.ledger, b.id) == std::vector<u32>{0, 1, 2, 3});

  // One that asks for less than its part keeps all of it, and the slot that is left after an even
  // cut goes to the smaller id.
  Pool uneven(config(9));
  const EmitterDesc few = puff(1, 2, 0);
  const EmitterDesc many = puff(2, 100, 0);
  const EmitterDesc more = puff(3, 100, 0);
  uneven.tick(0, {more, few, many});
  CHECK(uneven.ledger.stats().born == 9);
  CHECK(uneven.ledger.stats().refused == 193);
  CHECK(kept(uneven.ledger, few.id) == std::vector<u32>{0, 1});
  CHECK(kept(uneven.ledger, many.id) == std::vector<u32>{0, 1, 2, 3});
  CHECK(kept(uneven.ledger, more.id) == std::vector<u32>{0, 1, 2});
}

TEST_CASE("particles: the pool holds its bounds, and the ledger knows who flies without asking") {
  // Three emitters wanting several times the pool, ten seconds.
  Pool pool(config(64));
  const std::vector<EmitterDesc> all = {grinder(1), fire(1), puff(1, 500, 90)};
  bool agree = true;
  bool bounded = true;
  u32 fullest = 0;
  for (u64 t = 0; t < 600; ++t) {
    pool.tick(t, all);
    const LedgerStats& s = pool.ledger.stats();
    agree = agree && s.alive == flying(pool.field);
    bounded = bounded && s.alive <= 64 && s.born == pool.ledger.spawns().size();
    u32 last = 0;
    for (usize i = 0; i < pool.ledger.spawns().size(); ++i) {
      const u32 slot = pool.ledger.spawns()[i].slot;
      bounded = bounded && slot < 64 && (i == 0 || slot > last);
      last = slot;
    }
    fullest = std::max(fullest, s.alive);
  }
  CHECK(agree);
  CHECK(bounded);
  CHECK(fullest == 64);

  // The emitters gone, what flies ends its life and the pool empties itself.
  for (u64 t = 600; t < 600 + 200; ++t)
    pool.tick(t, {});
  CHECK(pool.ledger.stats().alive == 0);
  CHECK(flying(pool.field) == 0);
}

TEST_CASE("particles: a replay is the same bytes, whatever order the emitters come in") {
  const std::vector<EmitterDesc> forward = {grinder(1), fire(1), puff(1, 90, 40), grinder(2)};
  const std::vector<EmitterDesc> backward(forward.rbegin(), forward.rend());
  const Vec3 wind{1.5f, 0.0f, -0.5f};
  Pool first(config(128, 2));
  Pool again(config(128, 2));
  Pool turned(config(128, 2));
  bool same = true;
  u32 evicted = 0;
  for (u64 t = 0; t < 240; ++t) {
    first.tick(t, forward, wind);
    again.tick(t, forward, wind);
    turned.tick(t, backward, wind);
    same = same && bytes_of(first.field) == bytes_of(again.field) &&
           bytes_of(first.field) == bytes_of(turned.field);
    evicted += first.ledger.stats().evicted;
  }
  CHECK(same);
  CHECK(evicted > 0);  // the budget's rule ran
  // Another seed is another flight.
  std::vector<EmitterDesc> seeded = forward;
  seeded[0].seed = 1;
  Pool other(config(128, 2));
  for (u64 t = 0; t < 240; ++t)
    other.tick(t, seeded, wind);
  CHECK(bytes_of(other.field) != bytes_of(first.field));
}

TEST_CASE("particles: slots stepped in any order or in pieces are the same bytes") {
  Pool pool(config(256));
  const std::vector<EmitterDesc> all = {grinder(1), fire(1), puff(1, 60, 0)};
  for (u64 t = 0; t < 30; ++t)
    pool.tick(t, all);
  const StepConstants c = ledger_constants(pool.ledger, Vec3{2.0f, 0.0f, 0.0f});
  const std::vector<ParticleState> start(pool.field.states().begin(), pool.field.states().end());
  const std::span<const ParticleBirth> births = pool.field.births();
  std::vector<ParticleState> whole = start;
  step_particles(whole, births, c);
  std::vector<ParticleState> pieces = start;
  step_particles(std::span(pieces).subspan(100), births.subspan(100), c);
  for (usize slot = 100; slot-- > 0;)
    step_particle(pieces[slot], births[slot], c);
  CHECK(std::memcmp(whole.data(), pieces.data(), whole.size() * sizeof(ParticleState)) == 0);
  CHECK(std::memcmp(whole.data(), start.data(), whole.size() * sizeof(ParticleState)) != 0);
}

TEST_CASE("particles: a tick that does not follow the last starts the pool again") {
  Pool pool(config(64));
  const std::vector<EmitterDesc> all = {grinder(1)};
  pool.tick(100, all);
  CHECK(pool.ledger.restarted());
  for (u64 t = 101; t < 130; ++t)
    pool.tick(t, all);
  CHECK_FALSE(pool.ledger.restarted());
  const u32 before = pool.ledger.stats().alive;
  pool.tick(110, all);  // a rewind
  CHECK(pool.ledger.restarted());
  CHECK(pool.ledger.stats().alive == pool.ledger.stats().born);
  CHECK(pool.ledger.stats().alive < before);
  CHECK(flying(pool.field) == pool.ledger.stats().alive);
}

TEST_CASE("particles: two emitters of one id throw nothing") {
  Pool pool(config(64));
  EmitterDesc twin = grinder(1);
  twin.seed = 9;
  pool.tick(0, {grinder(1), twin, fire(1)});
  CHECK(pool.ledger.stats().emitters_refused == 2);
  CHECK(pool.ledger.refusal().find("share an id") != std::string::npos);
}

TEST_CASE("particles: a full pool's tick allocates nothing") {
  Pool steady(config(64));
  const std::vector<EmitterDesc> all = {grinder(1), grinder(2), fire(1)};
  for (u64 t = 0; t < 120; ++t)
    steady.tick(t, all);
  const u64 allocations = mem::allocations_on_thread();
  for (u64 t = 120; t < 240; ++t)
    steady.tick(t, all);
  CHECK(mem::allocations_on_thread() == allocations);
}

TEST_CASE("particles: the first burst past the pool allocates nothing, however late it comes") {
  Pool pool(config(64));
  const std::vector<EmitterDesc> all = {grinder(1), puff(1, 500, 90)};
  for (u64 t = 0; t < 60; ++t)
    pool.tick(t, all);
  const u64 allocations = mem::allocations_on_thread();
  u32 most = 0;
  for (u64 t = 60; t < 120; ++t) {
    pool.tick(t, all);
    most = std::max(most, pool.ledger.stats().born);
  }
  CHECK(mem::allocations_on_thread() == allocations);
  CHECK(most == 64);
}

TEST_CASE("particles: a pool of nothing is refused and holds nothing") {
  ParticleLedger ledger;
  std::string error;
  CHECK_FALSE(ledger.configure(config(0), &error));
  CHECK(error == "particles: a pool of no particles");
  CHECK_FALSE(ledger.configured());
  LedgerConfig c = config(8);
  c.tick_seconds = 0.0;
  CHECK_FALSE(ledger.configure(c, &error));
  c = config(8);
  c.substeps = 0;
  CHECK_FALSE(ledger.configure(c, &error));
  CHECK_FALSE(ledger.configured());
}
