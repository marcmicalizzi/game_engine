// The entity store's hook (domain/ecs/materialize.h) under the driver (domain/sim/materialize.h):
// a document becomes entities keyed by its records' ids, the parent becomes `ChildOf`, later passes
// follow the document, and what systems change goes back.
#include <core/json/json.h>
#include <core/memory/memory.h>
#include <domain/doc/document.h>
#include <domain/ecs/components.h>
#include <domain/ecs/identity.h>
#include <domain/ecs/materialize.h>
#include <domain/ecs/scheduled_tick.h>
#include <domain/ecs/sim_world.h>
#include <domain/ecs/systems.h>
#include <domain/sim/materialize.h>
#include <domain/sim/scheduler.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <schemas/ecs_demo.h>
#include <schemas/ecs_demo_ecs.h>
#include <string>
#include <vector>

using namespace engine;
using namespace engine::ecs;

namespace {

const char* const k_stall = "engine.ecs.demo.Stall";
const char* const k_market = "engine.ecs.demo.Market";
const char* const k_note = "engine.ecs.demo.DemoNote";

Id128 rid(u64 n) { return Id128::from_parts(0xEC5, n); }

JsonValue vec3(f64 x, f64 y, f64 z) {
  JsonValue v = JsonValue::array();
  v.push_back(JsonValue(x));
  v.push_back(JsonValue(y));
  v.push_back(JsonValue(z));
  return v;
}

void create(doc::Document& d, u64 n, const char* type, u64 parent, JsonValue initial) {
  REQUIRE(d.apply(
      doc::cmd_create(rid(n), type, parent != 0 ? rid(parent) : Id128{}, std::move(initial)),
      nullptr, nullptr));
}

JsonValue stall(f64 x, const char* sign) {
  JsonValue p = JsonValue::object();
  p.set("position", vec3(x, 0, 0));
  p.set("sign", JsonValue(sign));
  return p;
}

//   M 30 Market          S2 20 Stall (root)
//   └ S1 10 Stall        N 5 DemoNote (document-only)
doc::Document market() {
  doc::Document d;
  d.add_layer("base", doc::LayerRole::Base);
  JsonValue m = JsonValue::object();
  m.set("position", vec3(100, 0, 0));
  create(d, 30, k_market, 0, std::move(m));
  create(d, 10, k_stall, 30, stall(101, "fish"));
  create(d, 20, k_stall, 0, stall(5, "bread"));
  JsonValue note = JsonValue::object();
  note.set("text", JsonValue("the market opens at dawn"));
  create(d, 5, k_note, 0, std::move(note));
  return d;
}

// A world with the demo components, the scheduler, the entity store's hook first in the table, and
// the driver bound to it — what a host assembles.
struct Rig {
  SimWorld world;
  sim::SimScheduler scheduler;
  RecordMaterializer records;
  sim::Materializer driver;

  explicit Rig(const RecordMaterializerConfig& records_config = {})
      : records(world.world(), records_config), driver(scheduler, config()) {
    demo::register_ecs_demo_components(world.world());
    scheduler.add_hooks(records.hooks());
    driver.set_target(records.target());
  }
  static sim::MaterializeConfig config() {
    sim::MaterializeConfig c;
    c.tier = 0;
    return c;
  }
  flecs::entity entity(u64 n) { return entity_for(world.world(), rid(n)); }
};

// FNV-1a over the materialized world in record-id order: each entity's id, its Standing bytes, its
// label and its parent's id. What two runs must agree on, and what a test pins.
u64 world_hash(Rig& rig, const std::vector<u64>& ids) {
  u64 hash = 1469598103934665603ull;
  const auto mix = [&hash](const void* data, usize size) {
    const auto* bytes = static_cast<const u8*>(data);
    for (usize i = 0; i < size; ++i) {
      hash ^= bytes[i];
      hash *= 1099511628211ull;
    }
  };
  for (const u64 n : ids) {
    const flecs::entity e = rig.entity(n);
    REQUIRE(e.is_valid());
    const Id128 id = rid(n);
    mix(&id, sizeof(id));
    const demo::Standing& s = e.get<demo::Standing>();
    mix(&s.position, sizeof(s.position));
    mix(&s.wealth, sizeof(s.wealth));
    mix(&s.importance, sizeof(s.importance));
    if (const demo::Label* label = e.try_get<demo::Label>())
      mix(label->text.data(), label->text.size());
    const flecs::entity target = e.target(flecs::ChildOf);
    const Id128 parent = target.is_valid() ? id_of(target) : Id128{};
    mix(&parent, sizeof(parent));
  }
  return hash;
}

struct DocumentSink {
  doc::Document* document = nullptr;
  u32 commits = 0;
  static bool commit(void* context, const sim::WriteBackBatch& batch) {
    auto* self = static_cast<DocumentSink*>(context);
    doc::Transaction t = self->document->begin(batch.attribution);
    for (const doc::Command& c : batch.commands) {
      if (!t.apply(c)) return false;
    }
    ++self->commits;
    return t.commit();
  }
};

}  // namespace

TEST_CASE("ecs: a document becomes entities keyed by its records' ids, parents as ChildOf") {
  doc::Document d = market();
  Rig rig;
  const sim::MaterializeReport report = rig.driver.materialize(d);
  CHECK(report.created == 3);
  CHECK(report.skipped == 1);  // the note: document-only by design
  CHECK(report.live == 3);
  CHECK(identity_map(rig.world.world()).size() == 3);
  CHECK(rig.records.stats().created == 3);

  const flecs::entity s1 = rig.entity(10);
  const flecs::entity m = rig.entity(30);
  REQUIRE(s1.is_valid());
  REQUIRE(m.is_valid());
  CHECK(id_of(s1) == rid(10));
  // The document's parent is the entity's ChildOf; a root stays a root.
  CHECK(s1.target(flecs::ChildOf) == m);
  CHECK_FALSE(rig.entity(20).target(flecs::ChildOf).is_valid());

  const demo::Standing& standing = s1.get<demo::Standing>();
  CHECK(standing.position == Vec3{101.0f, 0.0f, 0.0f});
  CHECK(standing.wealth == 100);                        // the record type's default
  CHECK(standing.importance == doctest::Approx(1.0f));  // 100 percent, as a ratio
  CHECK(s1.get<demo::Label>().text == "fish");
  // A market maps only its position: it has Standing and no Label.
  CHECK(m.has<demo::Standing>());
  CHECK_FALSE(m.has<demo::Label>());
  CHECK(rig.records.watched() == 2);  // the two stalls carry write-back rows
}

TEST_CASE("ecs: later passes update, dematerialize without cascading, and relink") {
  doc::Document d = market();
  Rig rig;
  rig.driver.materialize(d);
  const u64 calls = rig.driver.stats().hook_calls;

  // Unchanged: nothing is handed to the hook, and the hook writes nothing.
  const u64 writes = rig.records.stats().component_writes;
  rig.driver.materialize(d);
  CHECK(rig.driver.stats().hook_calls == calls);
  CHECK(rig.records.stats().component_writes == writes);

  // A changed property reaches its field; the fields no mapping names are left alone.
  rig.entity(10).get_mut<demo::Standing>().faction = 7;
  REQUIRE(d.apply(doc::cmd_set(rid(10), "sign", JsonValue("closed")), nullptr, nullptr));
  rig.driver.materialize(d);
  CHECK(rig.entity(10).get<demo::Label>().text == "closed");
  CHECK(rig.entity(10).get<demo::Standing>().faction == 7);

  // The market goes: its stall keeps its entity, moved to the root, not deleted with it.
  REQUIRE(d.apply(doc::cmd_delete(rid(30)), nullptr, nullptr));
  sim::MaterializeReport gone = rig.driver.materialize(d);
  CHECK(gone.dematerialized == 1);
  CHECK(gone.orphans == 1);
  CHECK_FALSE(rig.entity(30).is_valid());
  REQUIRE(rig.entity(10).is_valid());
  CHECK_FALSE(rig.entity(10).target(flecs::ChildOf).is_valid());
  CHECK(rig.records.stats().unlinked_children == 1);

  // And comes back: the stall is linked again.
  JsonValue m = JsonValue::object();
  m.set("position", vec3(100, 0, 0));
  REQUIRE(d.apply(doc::cmd_create(rid(30), k_market, Id128{}, std::move(m)), nullptr, nullptr));
  sim::MaterializeReport back = rig.driver.materialize(d);
  CHECK(back.created == 1);
  CHECK(back.relinked == 1);
  CHECK(back.orphans == 0);
  CHECK(rig.entity(10).target(flecs::ChildOf) == rig.entity(30));
}

TEST_CASE("ecs: materialization is the same entities in the same order every run") {
  std::vector<flecs::entity_t> handles[2];
  u64 hashes[2] = {};
  u64 orders[2] = {};
  for (u32 run = 0; run < 2; ++run) {
    doc::Document d = market();
    Rig rig;
    rig.driver.materialize(d);
    orders[run] = rig.driver.last_order_hash();
    hashes[run] = world_hash(rig, {10, 20, 30});
    // Even flecs' own ids agree, because the order of creation does.
    for (const u64 n : {10u, 20u, 30u})
      handles[run].push_back(rig.entity(n).id());
  }
  CHECK(orders[0] == orders[1]);
  CHECK(hashes[0] == hashes[1]);
  CHECK(handles[0] == handles[1]);
  // Pinned: the world a document makes is a function of the document.
  CHECK(hashes[0] == 6156574484176281038ull);
}

TEST_CASE("ecs: what a system changes goes back to the document at Persist, attributed to system") {
  doc::Document d = market();
  Rig rig;
  DocumentSink sink;
  sink.document = &d;
  rig.driver.set_writeback_sink(sim::WriteBackSink{&sink, &DocumentSink::commit});
  rig.driver.install_writeback();

  // A system that moves every stall a metre a tick, pays it, and repaints its sign. Position and
  // wealth are write-back rows; the sign is not, so it stays in the world.
  flecs::world& w = rig.world.world();
  sim::SystemDesc desc;
  desc.name = "test.drift";
  desc.phase = TickPhase::Systems;
  desc.writes = mask_of<demo::Standing, demo::Label>(w);
  register_system(rig.world, desc, [](flecs::world& world, flecs::entity phase) {
    return world.system<demo::Standing, demo::Label>("test.drift")
        .kind(phase)
        .each([](demo::Standing& s, demo::Label& l) {
          s.position.x += 1.0f;
          s.wealth += 5;
          l.text = "moved";
        });
  });
  rig.driver.materialize(d);
  const u32 journal = d.journal().size();

  ScheduledTick tick(rig.world, rig.scheduler);
  for (int i = 0; i < 3; ++i)
    tick.step();

  // One transaction a tick, each attributed to the system.
  CHECK(sink.commits == 3);
  REQUIRE(d.journal().size() == journal + 3);
  const doc::Patch& last = d.journal().back();
  CHECK(last.attribution.actor == "system");
  CHECK(last.attribution.task == "sim.write_back");
  CHECK(last.forward.size() == 4);  // two stalls, two writable fields each
  CHECK((*d.property(rid(10), "position"))[0].as_float() == doctest::Approx(104.0));
  CHECK(d.property(rid(20), "wealth")->as_int() == 115);
  // Not a write-back row: the document still says what it said.
  CHECK(d.property(rid(10), "sign")->as_string() == "fish");
  // The market has no system moving it and no write-back rows.
  CHECK((*d.property(rid(30), "position"))[0].as_float() == doctest::Approx(100.0));

  // The world wrote it, so the world is in sync with it: the next pass calls no hook.
  const u64 calls = rig.driver.stats().hook_calls;
  sim::MaterializeReport after = rig.driver.materialize(d);
  CHECK(after.unchanged == 2);
  CHECK(rig.driver.stats().hook_calls == calls);
  CHECK(rig.records.stats().writeback_changes == 12);
}

namespace {

//   M 30 Market            S 20, 21, 22 Stall (roots: a second table)
//   └ S 10, 11, 12 Stall   (one table: the children of 30)
doc::Document two_tables() {
  doc::Document d;
  d.add_layer("base", doc::LayerRole::Base);
  JsonValue m = JsonValue::object();
  m.set("position", vec3(100, 0, 0));
  create(d, 30, k_market, 0, std::move(m));
  for (u64 n : {10u, 11u, 12u})
    create(d, n, k_stall, 30, stall(static_cast<f64>(n), "fish"));
  for (u64 n : {20u, 21u, 22u})
    create(d, n, k_stall, 0, stall(static_cast<f64>(n), "bread"));
  return d;
}

std::vector<std::string> collect(Rig& rig) {
  Vector<sim::WriteBackChange> out;
  const sim::MaterializeTarget target = rig.records.target();
  target.collect_writeback(target.context, out);
  std::vector<std::string> lines;
  for (const sim::WriteBackChange& c : out) {
    lines.push_back(std::to_string(c.record.lo) + "." + c.mapping->fields[c.row].property + "=" +
                    write_json(c.value, JsonWriteOptions{}));
  }
  return lines;
}

}  // namespace

// Roadmap S11: a flush compares the shadow only in the tables flecs' change detection says a
// tracked write touched since the last flush, reports exactly what the scan of every entity reports
// for every tracked write, and holds nothing until a mapping that writes back has an entity. What
// it cannot see — a write through a raw pointer with no `modified` — the scan of every entity does,
// and `verify` counts.
TEST_CASE("ecs: write-back compares only the tables a tracked write touched") {
  doc::Document d = two_tables();
  RecordMaterializerConfig verify;
  verify.verify = true;
  RecordMaterializerConfig every;
  every.scan = WritebackScan::Every;
  Rig tracked;
  Rig checked(verify);
  Rig oracle(every);
  Rig* rigs[] = {&tracked, &checked, &oracle};
  for (Rig* rig : rigs) {
    CHECK(rig->records.writeback_queries() == 0);  // nothing held before anything is watched
    rig->driver.materialize(d);
    CHECK(rig->records.watched() == 6);
  }
  // One query, for the stalls' mapping; the market writes nothing back. The scan of every entity
  // holds none.
  CHECK(tracked.records.writeback_queries() == 1);
  CHECK(oracle.records.writeback_queries() == 0);

  // The first flush sees the two tables the creation touched, and nothing differs from what was
  // just written. The second sees no table changed and compares nothing.
  for (Rig* rig : rigs)
    CHECK(collect(*rig).empty());
  // The children of 30, the root stalls, and the market's table (it has `Identity` and `Standing`,
  // and nothing in it is watched).
  CHECK(tracked.records.stats().writeback_tables == 3);
  const RecordStats quiet = tracked.records.stats();
  CHECK(collect(tracked).empty());
  CHECK(tracked.records.stats().writeback_tables == quiet.writeback_tables);
  CHECK(tracked.records.stats().writeback_rows == quiet.writeback_rows);

  // A tracked write to one root stall: its table is compared, the children's is skipped.
  for (Rig* rig : rigs) {
    const flecs::entity e = rig->entity(21);
    e.get_mut<demo::Standing>().wealth = 250;
    e.modified<demo::Standing>();
  }
  const RecordStats before = tracked.records.stats();
  const std::vector<std::string> one = collect(tracked);
  REQUIRE(one.size() == 1);
  CHECK(one[0] == "21.wealth=250");
  CHECK(tracked.records.stats().writeback_tables == before.writeback_tables + 1);
  CHECK(tracked.records.stats().writeback_skipped == before.writeback_skipped + 2);
  CHECK(tracked.records.stats().writeback_rows == before.writeback_rows + 3);
  CHECK(collect(checked) == one);
  CHECK(collect(oracle) == one);
  CHECK(checked.records.stats().writeback_missed == 0);

  // The same value written again and marked: the table is compared and nothing is a change, as the
  // full scan would say — a write-back is a function of the values, never of who touched them.
  for (Rig* rig : rigs) {
    rig->entity(21).get_mut<demo::Standing>().wealth = 250;
    rig->entity(21).modified<demo::Standing>();
    CHECK(collect(*rig).empty());
  }

  // A write past the tracking: a raw pointer and no `modified`. The tracked scan does not see it;
  // the full scan does, and so does `verify`, which counts it.
  for (Rig* rig : rigs)
    rig->entity(11).get_mut<demo::Standing>().position.x = 77.0f;
  CHECK(collect(tracked).empty());
  const std::vector<std::string> missed = collect(oracle);
  REQUIRE(missed.size() == 1);
  CAPTURE(missed[0]);
  CHECK(missed[0].rfind("11.position=", 0) == 0);
  CHECK(missed[0].find("77") != std::string::npos);
  CHECK(collect(checked) == missed);
  CHECK(checked.records.stats().writeback_missed == 1);
  // The tracked rig catches up the next time anything tracked touches the table.
  tracked.entity(10).modified<demo::Standing>();
  CHECK(collect(tracked) == missed);

  // A system's `inout` term marks what it iterates: four ticks of a system that pays every stall
  // and moves the roots, flushed between ticks, write the same changes under all three.
  std::unique_ptr<ScheduledTick> ticks[3];
  for (u32 i = 0; i < 3; ++i) {
    Rig* rig = rigs[i];
    sim::SystemDesc desc;
    desc.name = "test.pay";
    desc.phase = TickPhase::Systems;
    desc.writes = mask_of<demo::Standing>(rig->world.world());
    register_system(rig->world, desc, [](flecs::world& world, flecs::entity phase) {
      return world.system<demo::Standing>("test.pay")
          .kind(phase)
          .each([](flecs::entity e, demo::Standing& s) {
            s.wealth += 3;
            if (!e.target(flecs::ChildOf).is_valid()) s.position.z += 0.5f;
          });
    });
    ticks[i] = std::make_unique<ScheduledTick>(rig->world, rig->scheduler);
  }
  for (int t = 0; t < 4; ++t) {
    std::vector<std::string> flushed[3];
    for (u32 i = 0; i < 3; ++i) {
      ticks[i]->step();
      flushed[i] = collect(*rigs[i]);
    }
    CHECK(flushed[0].size() == 9);  // six wealths, three root positions
    CHECK(flushed[0] == flushed[2]);
    CHECK(flushed[1] == flushed[2]);
  }
  CHECK(checked.records.stats().writeback_missed == 1);
}

// ADR-0053: a `worldpos` row fills a `WorldPos` field with the record's double, exactly, at 420 km,
// 10,000 km and 1e8 m; a km row converts in f64 (the values are chosen so that ×1000 is exact);
// write-back writes nothing while nothing moved, and a 1/1024 m move comes back as the double it
// is.
TEST_CASE("ecs far: world positions materialize and write back exactly far from the origin") {
  constexpr f64 k_step = 1.0 / 1024.0;
  struct Site {
    WorldPos at;
    WorldPos survey_km;
  };
  const Site sites[] = {
      {{419072.0, 1.5, -419072.0 - k_step}, {419.0703125, 0.0, -0.25}},
      {{10000000.0 - k_step, -3.0, 10000000.0}, {10000.0, 0.001953125, -10000.0}},
      {{100000000.25, 0.0, -100000000.0}, {100000.25, 0.0, 1e8}},
      {{419070.2, -10000000.4, 100000000.25}, {0.5, 0.5, 0.5}},
  };
  doc::Document d;
  d.add_layer("base", doc::LayerRole::Base);
  for (u64 i = 0; i < 4; ++i) {
    JsonValue p = JsonValue::object();
    p.set("at", vec3(sites[i].at.x, sites[i].at.y, sites[i].at.z));
    p.set("survey", vec3(sites[i].survey_km.x, sites[i].survey_km.y, sites[i].survey_km.z));
    create(d, 100 + i, "engine.ecs.demo.Post", 0, std::move(p));
  }
  Rig rig;
  DocumentSink sink;
  sink.document = &d;
  rig.driver.set_writeback_sink(sim::WriteBackSink{&sink, &DocumentSink::commit});
  rig.driver.install_writeback();
  rig.driver.materialize(d);
  for (u64 i = 0; i < 4; ++i) {
    CAPTURE(i);
    // A copy, not a reference through the temporary entity: GCC's -Wdangling-reference cannot see
    // that the component outlives the handle, and warnings are errors.
    const demo::Beacon b = rig.entity(100 + i).get<demo::Beacon>();
    CHECK(b.at == sites[i].at);
    CHECK(b.survey == WorldPos{sites[i].survey_km.x * 1000.0, sites[i].survey_km.y * 1000.0,
                               sites[i].survey_km.z * 1000.0});
  }

  // Ticks with nothing moving: no write-back at all, so the document keeps the doubles it had.
  const u32 journal = d.journal().size();
  ScheduledTick tick(rig.world, rig.scheduler);
  tick.step();
  tick.step();
  CHECK(sink.commits == 0);
  CHECK(d.journal().size() == journal);

  // Moved by 1/1024 m along x: the document receives the new position to the bit, and the survey,
  // moved by 1 m, comes back in km as (m - 0) / 1000 in f64.
  for (u64 i = 0; i < 4; ++i) {
    demo::Beacon& b = rig.entity(100 + i).get_mut<demo::Beacon>();
    b.at += DVec3{k_step, 0.0, 0.0};
    b.survey += DVec3{0.0, 0.0, 1.0};
    rig.entity(100 + i).modified<demo::Beacon>();
  }
  tick.step();
  CHECK(sink.commits == 1);
  for (u64 i = 0; i < 4; ++i) {
    CAPTURE(i);
    const JsonValue& at = *d.property(rid(100 + i), "at");
    CHECK(at[0].as_float() == sites[i].at.x + k_step);
    CHECK(at[1].as_float() == sites[i].at.y);
    CHECK(at[2].as_float() == sites[i].at.z);
    const JsonValue& survey = *d.property(rid(100 + i), "survey");
    CHECK(survey[2].as_float() == (sites[i].survey_km.z * 1000.0 + 1.0) / 1000.0);
  }
}

namespace {

// The market with a driver that writes back into it, and an author. The cases below make every pass
// and every flush themselves, to put an edit between two.
struct EditedMarket {
  doc::Document d = market();
  Rig rig;
  DocumentSink sink;
  bool refuse = false;

  explicit EditedMarket(WritebackScan scan) : rig(config(scan)) {
    sink.document = &d;
    rig.driver.set_writeback_sink(sim::WriteBackSink{this, &EditedMarket::commit});
    pass();
    REQUIRE(rig.records.watched() == 2);
  }
  static RecordMaterializerConfig config(WritebackScan scan) {
    RecordMaterializerConfig c;
    c.scan = scan;
    return c;
  }
  static bool commit(void* context, const sim::WriteBackBatch& batch) {
    auto* self = static_cast<EditedMarket*>(context);
    return !self->refuse && DocumentSink::commit(&self->sink, batch);
  }
  void pass() { rig.driver.materialize(d); }
  u32 flush() { return rig.driver.flush_writeback(SimTick{1}, GameTime{0}); }
  // The world moves a stall along x and pays it, as a tracked writer does.
  void work(u64 n, f32 x, i64 wealth) {
    const flecs::entity e = rig.entity(n);
    demo::Standing& s = e.get_mut<demo::Standing>();
    s.position.x = x;
    s.wealth = wealth;
    e.modified<demo::Standing>();
  }
  void author(u64 n, const char* property, JsonValue value) {
    REQUIRE(d.apply(doc::cmd_set(rid(n), property, std::move(value)), nullptr, nullptr));
  }
  // What the document has: -1 where it has nothing.
  f64 written_x(u64 n) const {
    const JsonValue* v = d.property(rid(n), "position");
    return v != nullptr ? (*v)[0].as_float() : -1.0;
  }
  i64 written_wealth(u64 n) const {
    const JsonValue* v = d.property(rid(n), "wealth");
    return v != nullptr ? v->as_int() : -1;
  }
  f32 held_x(u64 n) {
    const flecs::entity e = rig.entity(n);
    return e.get<demo::Standing>().position.x;
  }
};

}  // namespace

// Roadmap S142 (ecs.md, "An edit the world has not read"): by the comparison every `@writeback` row
// carries, whichever scan found the change.
TEST_CASE("ecs: an author's edit between a pass and its flush stands until the world reads it") {
  for (const WritebackScan scan : {WritebackScan::Changed, WritebackScan::Every}) {
    const bool every = scan == WritebackScan::Every;
    CAPTURE(every);
    EditedMarket m(scan);
    // The world moves and pays both stalls. The author moves one and renames the other: the rename
    // holds back nothing, and the move only itself.
    m.work(10, 102.0f, 105);
    m.work(20, 6.0f, 105);
    m.author(10, "position", vec3(50, 0, 0));
    m.author(20, "name", JsonValue("the baker's"));
    CHECK(m.flush() == 3);
    CHECK(m.written_x(10) == 50.0);
    CHECK(m.written_wealth(10) == 105);
    CHECK(m.written_x(20) == 6.0);
    CHECK(m.written_wealth(20) == 105);

    // It stands at every flush until the world reads it, whether the world moves on or not, and no
    // flush reads it into the world.
    CHECK(m.flush() == 0);
    m.work(10, 103.0f, 110);
    CHECK(m.flush() == 1);
    CHECK(m.written_x(10) == 50.0);
    CHECK(m.written_wealth(10) == 110);
    CHECK(m.held_x(10) == 103.0f);

    // The next pass brings it in, and the world goes on from there.
    m.pass();
    CHECK(m.held_x(10) == 50.0f);
    CHECK(m.flush() == 0);
    m.work(10, 51.0f, 115);
    CHECK(m.flush() == 2);
    CHECK(m.written_x(10) == 51.0);
    CHECK(m.written_wealth(10) == 115);
  }
}

TEST_CASE("ecs: an author who puts a property back has not edited it") {
  for (const WritebackScan scan : {WritebackScan::Changed, WritebackScan::Every}) {
    const bool every = scan == WritebackScan::Every;
    CAPTURE(every);
    EditedMarket m(scan);
    m.work(10, 102.0f, 100);
    m.author(10, "position", vec3(50, 0, 0));
    CHECK(m.flush() == 0);
    CHECK(m.written_x(10) == 50.0);
    // Back to what the world read: the world's own is written after all, though nothing has touched
    // the stall since the flush that left it.
    m.author(10, "position", vec3(101, 0, 0));
    CHECK(m.flush() == 1);
    CHECK(m.written_x(10) == 102.0);
  }
}

TEST_CASE("ecs: a row left to an edit is asked about once, and its flushes allocate nothing") {
  for (const WritebackScan scan : {WritebackScan::Changed, WritebackScan::Every}) {
    const bool every = scan == WritebackScan::Every;
    CAPTURE(every);
    EditedMarket m(scan);
    const RecordStats& stats = m.rig.records.stats();
    m.work(10, 102.0f, 100);
    m.author(10, "position", vec3(50, 0, 0));
    // The premise: the flush that asks makes the value it asks about, and the counter sees it.
    const u64 asking = mem::allocation_counter();
    CHECK(m.flush() == 0);
    REQUIRE(mem::allocation_counter() > asking);
    const u64 said = stats.writeback_changes;
    REQUIRE(said != 0);

    // The world goes on moving the stall, and no pass comes.
    for (u32 i = 0; i < 8; ++i) {
      CAPTURE(i);
      m.work(10, 103.0f + static_cast<f32>(i), 100);
      const u64 before = mem::allocation_counter();
      const u32 written = m.flush();
      const u64 after = mem::allocation_counter();
      CHECK(written == 0);
      CHECK(after == before);
    }
    CHECK(stats.writeback_changes == said);

    // Paid as well, only the pay is said: the world's own commit to the record is no reason to ask
    // again about the place.
    for (u32 i = 0; i < 3; ++i) {
      m.work(10, 120.0f + static_cast<f32>(i), 105 + static_cast<i64>(i));
      CHECK(m.flush() == 1);
    }
    CHECK(stats.writeback_changes == said + 3);
    // A rename is somebody else's: asked once more, and left once more.
    m.author(10, "name", JsonValue("the fishmonger's"));
    CHECK(m.flush() == 0);
    CHECK(m.flush() == 0);
    CHECK(stats.writeback_changes == said + 4);
    CHECK(m.written_x(10) == 50.0);

    // Read, the stall is the world's to move again.
    m.pass();
    CHECK(m.held_x(10) == 50.0f);
    m.work(10, 51.0f, 107);
    CHECK(m.flush() == 1);
    CHECK(m.written_x(10) == 51.0);
  }
}

TEST_CASE("ecs: a refused flush is said again, and is no edit of the author's") {
  for (const WritebackScan scan : {WritebackScan::Changed, WritebackScan::Every}) {
    const bool every = scan == WritebackScan::Every;
    CAPTURE(every);
    EditedMarket m(scan);
    m.refuse = true;
    m.work(10, 102.0f, 105);
    CHECK(m.flush() == 0);
    REQUIRE(m.rig.driver.stats().writeback_refused == 1);
    CHECK(m.written_x(10) == 101.0);
    // The document still has where the stall was, which is what the world last read. A rename makes
    // the record one that was edited, and the refused position is written all the same, though
    // nothing has touched the stall since.
    m.refuse = false;
    m.author(10, "name", JsonValue("the fishmonger's"));
    CHECK(m.flush() == 2);
    CHECK(m.written_x(10) == 102.0);
    CHECK(m.written_wealth(10) == 105);
    CHECK(m.flush() == 0);

    // Edited after a refusal, or before it, the author's stands.
    for (const bool before : {false, true}) {
      CAPTURE(before);
      m.pass();
      const f64 put = before ? 70.0 : 60.0;
      const f32 x = m.held_x(10);
      const i64 wealth = m.written_wealth(10) + 5;
      m.refuse = true;
      m.work(10, x + 1.0f, wealth);
      if (before) m.author(10, "position", vec3(put, 0, 0));
      CHECK(m.flush() == 0);
      m.refuse = false;
      if (!before) m.author(10, "position", vec3(put, 0, 0));
      CHECK(m.flush() == 1);
      CHECK(m.written_x(10) == put);
      CHECK(m.written_wealth(10) == wealth);
      m.pass();
      CHECK(m.held_x(10) == static_cast<f32>(put));
    }
  }
}

TEST_CASE("ecs: a value that does not convert back to the same bytes is not taken for an edit") {
  // What the world wrote: a survey held in metres and recorded in kilometres. Between 1000 and
  // 1024 m about half of all doubles do not come back from the division as they were.
  doc::Document d;
  d.add_layer("base", doc::LayerRole::Base);
  constexpr u32 k_posts = 32;
  for (u64 i = 0; i < k_posts; ++i) {
    JsonValue p = JsonValue::object();
    p.set("survey", vec3(0.5, 0, 0));
    create(d, 100 + i, "engine.ecs.demo.Post", 0, std::move(p));
  }
  // What the world read: a double no f32 is, on a row that does not convert.
  create(d, 10, k_stall, 0, stall(0.1, "fish"));
  Rig rig;
  DocumentSink sink;
  sink.document = &d;
  rig.driver.set_writeback_sink(sim::WriteBackSink{&sink, &DocumentSink::commit});
  rig.driver.materialize(d);
  const auto survey_at = [&rig](u64 i, f64 x) {
    const flecs::entity e = rig.entity(100 + i);
    e.get_mut<demo::Beacon>().survey.x = x;
    e.modified<demo::Beacon>();
  };
  u32 lossy = 0;
  for (u64 i = 0; i < k_posts; ++i) {
    const f64 x = 1000.1 + 0.7 * static_cast<f64>(i);
    lossy += (x / 1000.0) * 1000.0 != x ? 1u : 0u;
    survey_at(i, x);
  }
  REQUIRE(lossy > 0);
  CHECK(rig.driver.flush_writeback(SimTick{1}, GameTime{0}) == k_posts);

  // Renamed, every record is one somebody edited; no survey and no position is.
  for (u64 i = 0; i < k_posts; ++i) {
    REQUIRE(d.apply(doc::cmd_set(rid(100 + i), "name", JsonValue("post")), nullptr, nullptr));
    survey_at(i, 2000.0);
  }
  REQUIRE(d.apply(doc::cmd_set(rid(10), "name", JsonValue("stall")), nullptr, nullptr));
  const flecs::entity e = rig.entity(10);
  REQUIRE(static_cast<f64>(e.get<demo::Standing>().position.x) != 0.1);
  e.get_mut<demo::Standing>().position.x = 7.0f;
  e.modified<demo::Standing>();
  CHECK(rig.driver.flush_writeback(SimTick{2}, GameTime{0}) == k_posts + 1);
  CHECK((*d.property(rid(10), "position"))[0].as_float() == 7.0);
  for (u64 i = 0; i < k_posts; ++i) {
    CAPTURE(i);
    CHECK((*d.property(rid(100 + i), "survey"))[0].as_float() == 2.0);
  }
}

TEST_CASE("ecs: with nobody editing, a flush writes what a target that is not asked would have") {
  // The same twelve ticks with the target as it is and with the two questions taken out of it,
  // which is the flush as it was before roadmap S142: the same transactions, value for value.
  doc::Document documents[2];
  for (u32 side = 0; side < 2; ++side) {
    doc::Document& d = documents[side];
    d = two_tables();
    Rig rig;
    sim::MaterializeTarget target = rig.records.target();
    REQUIRE(target.knew != nullptr);
    REQUIRE(target.put_back != nullptr);
    if (side == 1) {
      target.knew = nullptr;
      target.put_back = nullptr;
    }
    rig.driver.set_target(target);
    DocumentSink sink;
    sink.document = &d;
    rig.driver.set_writeback_sink(sim::WriteBackSink{&sink, &DocumentSink::commit});
    rig.driver.materialize(d);
    for (u32 t = 1; t <= 12; ++t) {
      for (const u64 n : {10u, 11u, 12u, 20u, 21u, 22u}) {
        if ((n + t) % 3 == 0) continue;
        const flecs::entity e = rig.entity(n);
        e.get_mut<demo::Standing>().position.x += 0.1f;
        if (t % 2 == 0) e.get_mut<demo::Standing>().wealth += 3;
        e.modified<demo::Standing>();
      }
      rig.driver.flush_writeback(SimTick{t}, GameTime{0});
      if (t % 4 == 0) rig.driver.materialize(d);
    }
    REQUIRE(sink.commits == 12);
  }
  REQUIRE(documents[0].journal().size() == documents[1].journal().size());
  for (u32 i = 0; i < documents[0].journal().size(); ++i) {
    CAPTURE(i);
    const doc::Patch& a = documents[0].journal()[i];
    const doc::Patch& b = documents[1].journal()[i];
    CHECK(a.attribution.rationale == b.attribution.rationale);
    REQUIRE(a.forward.size() == b.forward.size());
    for (u32 k = 0; k < a.forward.size(); ++k) {
      CHECK(a.forward[k].id == b.forward[k].id);
      CHECK(a.forward[k].name == b.forward[k].name);
      CHECK(a.forward[k].value == b.forward[k].value);
    }
  }
}
