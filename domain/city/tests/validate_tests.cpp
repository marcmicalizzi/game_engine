// The validators (docs/subsystems/city.md, "Validators"): every rule on a passing fixture (a
// generated building or plan, as the grammar makes it) and on a failing one (the same, with the
// thing the rule guards taken away), and E18's yield — the floor the default island must hold, the
// same table on any thread count, the parameter sets that break a rule the grammar does not adapt
// to, each caught by the validator that guards it, and the two limits the grammar does adapt to
// (the span and the bed clearance): tightened, they change the building and not its verdict, and
// set against each other they fail the build with a sentence.
#include "city_fixtures.h"

#include <core/jobs/job_system.h>
#include <domain/city/city.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <string>

using namespace engine;
using namespace engine::city;
using engine::city::test::default_plan;
using engine::city::test::k_golden_seed;
using engine::city::test::make_params;
using engine::city::test::make_plan;

namespace {

u32 lot_of(const Plan& plan, Archetype a, u32 skip = 0) {
  Vector<u32> lots;
  choose_yield_lots(plan, 7 * (skip + 1), lots);
  for (const u32 l : lots) {
    if (plan.lots[l].archetype != a) continue;
    if (skip-- == 0) return l;
  }
  return k_no_id;
}

Building make(const Plan& plan, u32 lot) {
  Grammar grammar(plan);
  Building b;
  std::string error;
  const bool ok = grammar.generate(lot, Stage::Rooms, b, &error);
  REQUIRE_MESSAGE(ok, error);
  return b;
}

Report check(const Plan& plan, const Building& b) {
  Report r;
  validate_building(plan, b, r);
  return r;
}

// True when the report holds this rule and nothing the fixture did not break.
bool only(const Report& r, std::initializer_list<Rule> rules) {
  if (r.findings.empty()) return false;
  for (const Finding& f : r.findings) {
    bool listed = false;
    for (const Rule rule : rules)
      listed = listed || f.rule == rule;
    if (!listed) return false;
  }
  return true;
}

std::string rules_of(const Report& r) {
  std::string s;
  for (const Finding& f : r.findings)
    s += std::string(rule_name(f.rule)) + " ";
  return s;
}

void drop_openings(Building& b, auto&& pred) {
  Vector<Opening> kept;
  for (const Opening& o : b.openings) {
    if (!pred(o)) kept.push_back(o);
  }
  b.openings = std::move(kept);
}

}  // namespace

TEST_CASE("city validators: every archetype as generated passes every rule") {
  const Plan& plan = default_plan();
  for (u32 a = 0; a < city::test::k_shipped_archetypes; ++a) {
    const Building b = make(plan, lot_of(plan, static_cast<Archetype>(a)));
    const Report r = check(plan, b);
    CHECK_MESSAGE(r.passed(), std::string(archetype_name(b.archetype)) << ": " << rules_of(r));
  }
}

TEST_CASE("city validators: reachability") {
  const Plan& plan = default_plan();
  Building b = make(plan, lot_of(plan, Archetype::MidRiseOverShops));
  // A room whose only door is taken away: its unit's bedroom.
  u32 bedroom = k_no_id;
  for (u32 s = 0; s < b.spaces.size() && bedroom == k_no_id; ++s) {
    if (b.spaces[s].kind == SpaceKind::Bedroom) bedroom = s;
  }
  REQUIRE(bedroom != k_no_id);
  Building room = b;
  drop_openings(room, [&](const Opening& o) {
    const Wall& w = room.walls[o.wall];
    return o.kind == OpeningKind::Door && (w.a == bedroom || w.b == bedroom);
  });
  const Report r1 = check(plan, room);
  CHECK_MESSAGE(only(r1, {Rule::ReachRoom}), rules_of(r1));
  // A unit whose door onto the corridor is taken away: it and every room in it.
  const Unit& unit = b.units[b.spaces[bedroom].unit];
  Building unit_cut = b;
  drop_openings(unit_cut, [&](const Opening& o) {
    const Wall& w = unit_cut.walls[o.wall];
    const u32 other = w.a == unit.entry ? w.b : (w.b == unit.entry ? w.a : k_no_id);
    return other != k_no_id && other != k_outside && unit_cut.spaces[other].unit == k_no_id;
  });
  const Report r2 = check(plan, unit_cut);
  CHECK_MESSAGE(r2.by_rule[static_cast<u32>(Rule::ReachUnit)] >= 1, rules_of(r2));
  // The street entrances taken away: nothing inside is reachable, the cores first.
  Building shut = b;
  drop_openings(shut, [](const Opening& o) { return o.kind == OpeningKind::Entrance; });
  const Report r3 = check(plan, shut);
  CHECK(r3.by_rule[static_cast<u32>(Rule::ReachCore)] > 0);
  CHECK(r3.by_rule[static_cast<u32>(Rule::ReachUnit)] > 0);
  CHECK(r3.by_rule[static_cast<u32>(Rule::SiteFrontage)] == 1);
}

TEST_CASE("city validators: egress") {
  const Plan& plan = default_plan();
  const Building b = make(plan, lot_of(plan, Archetype::ApartmentTower));
  REQUIRE(b.floors.size() >= plan.params.rules.two_stair_floors);
  // One stair where two are needed.
  Building one = b;
  for (Core& c : one.cores)
    c.stair = c.main;
  const Report r1 = check(plan, one);
  CHECK(r1.by_rule[static_cast<u32>(Rule::EgressStairs)] == 1);
  // Two stairs side by side.
  Building close = b;
  REQUIRE(close.cores.size() >= 2);
  close.cores[1].rect = close.cores[0].rect;
  const Report r2 = check(plan, close);
  CHECK(r2.by_rule[static_cast<u32>(Rule::EgressSeparation)] == 1);
  // A travel distance the corridor cannot meet: the same building under a stricter rule.
  Plan strict = plan;
  strict.params.rules.max_travel_cm = 100;
  const Report r3 = check(strict, b);
  CHECK_MESSAGE(only(r3, {Rule::EgressTravel}), rules_of(r3));
}

TEST_CASE("city validators: daylight") {
  const Plan& plan = default_plan();
  Building b = make(plan, lot_of(plan, Archetype::Office));
  drop_openings(b, [](const Opening& o) { return o.kind == OpeningKind::Window; });
  const Report r = check(plan, b);
  CHECK_MESSAGE(only(r, {Rule::Daylight}), rules_of(r));
  // Every habitable room, and nothing else.
  u32 habitable = 0;
  for (const Space& s : b.spaces)
    habitable += (s.flags & k_space_habitable) != 0 ? 1u : 0u;
  CHECK(r.by_rule[static_cast<u32>(Rule::Daylight)] == habitable);
}

TEST_CASE("city validators: fit") {
  const Plan& plan = default_plan();
  Building b = make(plan, lot_of(plan, Archetype::DetachedHouse));
  u32 bedroom = k_no_id;
  for (u32 s = 0; s < b.spaces.size() && bedroom == k_no_id; ++s) {
    if (b.spaces[s].kind == SpaceKind::Bedroom) bedroom = s;
  }
  REQUIRE(bedroom != k_no_id);
  Building small = b;
  Rect& r = small.spaces[bedroom].rect;
  r.x1 = r.x0 + 180;
  r.z1 = r.z0 + 180;
  const Report r1 = check(plan, small);
  CHECK(r1.by_rule[static_cast<u32>(Rule::FitRoom)] >= 1);
  CHECK(r1.by_rule[static_cast<u32>(Rule::FitBed)] == 1);
  // The bed rule at its edge, in numbers and not through the arithmetic the grammar shares with it
  // (src/rule_limits.h): a 160 by 200 cm bed with 60 cm at its side and foot is 220 by 260 cm.
  // Those are the declared defaults, choices and not published figures (SOURCE-OWED, roadmap P75).
  const auto bed_failures = [&](i32 w, i32 d) {
    r.x1 = r.x0 + w;
    r.z1 = r.z0 + d;
    return check(plan, small).by_rule[static_cast<u32>(Rule::FitBed)];
  };
  CHECK(bed_failures(220, 260) == 0);
  CHECK(bed_failures(260, 220) == 0);
  CHECK(bed_failures(219, 260) == 1);
  CHECK(bed_failures(220, 259) == 1);
  // A corridor narrower than its building's.
  Building bar = make(plan, lot_of(plan, Archetype::Office));
  Building narrow = bar;
  for (Space& s : narrow.spaces) {
    if (s.kind == SpaceKind::Corridor) s.rect.z1 = s.rect.z0 + 90;
  }
  const Report r2 = check(plan, narrow);
  CHECK(r2.by_rule[static_cast<u32>(Rule::FitCorridor)] == narrow.floors.size());
}

TEST_CASE("city validators: services") {
  const Plan& plan = default_plan();
  const Building b = make(plan, lot_of(plan, Archetype::ApartmentTower));
  REQUIRE(b.floors.size() >= plan.params.rules.elevator_floors);
  Building no_cars = b;
  for (Core& c : no_cars.cores)
    c.elevators = 0;
  const Report r1 = check(plan, no_cars);
  CHECK_MESSAGE(only(r1, {Rule::ServicesElevators}), rules_of(r1));
  Building no_shaft = b;
  for (Core& c : no_shaft.cores)
    c.shaft = 0;
  const Report r2 = check(plan, no_shaft);
  CHECK_MESSAGE(only(r2, {Rule::ServicesShaft}), rules_of(r2));
}

TEST_CASE("city validators: structure") {
  const Plan& plan = default_plan();
  Building b = make(plan, lot_of(plan, Archetype::Warehouse));
  CHECK(check(plan, b).passed());
  b.bay_z_cm = plan.params.rules.max_span_hall_cm + 100;
  const Report r = check(plan, b);
  CHECK_MESSAGE(only(r, {Rule::StructureSpan}), rules_of(r));
  // A frame's limit and a house's, each at the limit and a centimetre past it, in numbers and not
  // through the arithmetic the grammar shares with the rule (src/rule_limits.h). 900 and 700 are
  // the declared defaults, choices and not published figures (SOURCE-OWED, roadmap P75).
  Building frame = make(plan, lot_of(plan, Archetype::ApartmentTower));
  frame.bay_z_cm = 900;
  CHECK(check(plan, frame).passed());
  frame.bay_z_cm = 901;
  const Report past_frame = check(plan, frame);
  CHECK_MESSAGE(only(past_frame, {Rule::StructureSpan}), rules_of(past_frame));
  Building house = make(plan, lot_of(plan, Archetype::DetachedHouse));
  house.bay_z_cm = 700;
  CHECK(check(plan, house).passed());
  house.bay_z_cm = 701;
  const Report past_house = check(plan, house);
  CHECK_MESSAGE(only(past_house, {Rule::StructureSpan}), rules_of(past_house));
}

TEST_CASE("city validators: site") {
  const Plan& plan = default_plan();
  const Building b = make(plan, lot_of(plan, Archetype::DetachedHouse));
  // Onto the street: the front setback.
  Building forward = b;
  forward.footprint.z0 -= 200;
  const Report r1 = check(plan, forward);
  CHECK(r1.by_rule[static_cast<u32>(Rule::SiteSetback)] == 1);
  // Over the whole lot: coverage (and every setback with it).
  Building sprawl = b;
  sprawl.footprint = sprawl.lot_rect;
  const Report r2 = check(plan, sprawl);
  CHECK(r2.by_rule[static_cast<u32>(Rule::SiteCoverage)] == 1);
  // Taller than the district allows.
  Plan low = plan;
  for (Style& s : low.params.styles)
    s.height_max_cm = 300;
  const Report r3 = check(low, b);
  CHECK_MESSAGE(only(r3, {Rule::SiteHeight}), rules_of(r3));
  // No entrance on the street's side.
  Building blind = b;
  drop_openings(blind, [](const Opening& o) { return o.kind == OpeningKind::Entrance; });
  const Report r4 = check(plan, blind);
  CHECK(r4.by_rule[static_cast<u32>(Rule::SiteFrontage)] == 1);
}

TEST_CASE("city validators: the plan's rules on failing fixtures") {
  const Plan& good = default_plan();
  {
    Report r;
    validate_plan(good, r);
    CHECK(r.passed());
  }
  // A street off on its own: two components, and an arterial with nothing at either end.
  {
    Plan plan = good;
    Street s;
    s.id = 0xfffffff0u;
    s.cls = StreetClass::Arterial;
    s.width_cm = 3200;
    plan.streets.push_back(s);
    plan.nodes.push_back(Node{90000000, 90000000});
    plan.nodes.push_back(Node{90010000, 90000000});
    plan.segments.push_back(Segment{plan.streets.size() - 1,
                                    plan.nodes.size() - 2,
                                    plan.nodes.size() - 1,
                                    StreetClass::Arterial,
                                    {0, 0, 0}});
    Report r;
    validate_plan(plan, r);
    CHECK(r.by_rule[static_cast<u32>(Rule::PlanConnectivity)] == 2);
    CHECK(r.by_rule[static_cast<u32>(Rule::PlanDeadEndArterial)] == 1);
  }
  // A block cut down below its district's smallest.
  {
    Plan plan = good;
    for (Block& b : plan.blocks) {
      if (b.park == ParkKind::None) {
        b.rect.x1 = b.rect.x0 + 1000;
        break;
      }
    }
    Report r;
    validate_plan(plan, r);
    CHECK_MESSAGE(only(r, {Rule::PlanBlockSize}), rules_of(r));
  }
  // No parks at all: every district short of its share, every dwelling out of reach.
  {
    Plan plan = good;
    plan.parks.clear();
    Report r;
    validate_plan(plan, r);
    CHECK(r.by_rule[static_cast<u32>(Rule::PlanParkShare)] > 0);
    CHECK(r.by_rule[static_cast<u32>(Rule::PlanParkDistance)] > 0);
    CHECK_MESSAGE(only(r, {Rule::PlanParkShare, Rule::PlanParkDistance}), rules_of(r));
  }
  // A lot that fronts nothing, and one on an alley.
  {
    Plan plan = good;
    u32 at = k_no_id;
    for (u32 l = 0; l < plan.lots.size() && at == k_no_id; ++l) {
      if (plan.lots[l].use != LotUse::Park) at = l;
    }
    REQUIRE(at != k_no_id);
    plan.lots[at].street = k_no_id;
    Report r;
    validate_plan(plan, r);
    CHECK_MESSAGE(only(r, {Rule::PlanFrontage}), rules_of(r));
    plan.lots[at].street = good.lots[at].street;
    plan.streets[plan.lots[at].street].cls = StreetClass::Alley;
    Report r2;
    validate_plan(plan, r2);
    CHECK(r2.by_rule[static_cast<u32>(Rule::PlanFrontage)] >= 1);
  }
}

// E18's floor. The default island's 200 buildings across the archetypes all pass: the floor is
// 1.0 because the default rules are the ones the grammar is built to satisfy (every rule a
// validator checks is one the grammar also knows), and all 255,757 buildings of 21 islands (seven
// seeds at three sizes) passed when this was written. So a failure here is not noise: it is a
// change to the grammar that broke one of its own rules, and the failure names the rule.
TEST_CASE("city yield: the default island's 200 E18 buildings all pass, on any thread count") {
  const Plan& plan = default_plan();
  Vector<u32> lots;
  choose_yield_lots(plan, 200, lots);
  REQUIRE(lots.size() == 200);
  u32 per[k_archetypes] = {};
  for (const u32 l : lots)
    ++per[static_cast<u32>(plan.lots[l].archetype)];
  for (u32 a = 0; a < city::test::k_shipped_archetypes; ++a)
    CHECK(per[a] >= 200 / city::test::k_shipped_archetypes - 1);  // every archetype about equally
  YieldTable one;
  std::string error;
  REQUIRE_MESSAGE(
      measure_yield(plan, std::span<const u32>(lots.data(), lots.size()), nullptr, one, &error),
      error);
  std::string failed;
  for (u32 k = 0; k < k_rules; ++k) {
    if (one.all.failures_by_rule[k] != 0)
      failed += std::string(rule_name(static_cast<Rule>(k))) + " " +
                std::to_string(one.all.failures_by_rule[k]) + "; ";
  }
  CHECK_MESSAGE(one.all.passed == one.all.buildings, failed);
  CHECK(one.all.units_passed == one.all.units);
  MESSAGE("E18: " << one.all.passed << " of " << one.all.buildings << " buildings, "
                  << one.all.units_passed << " of " << one.all.units << " units");
  jobs::JobSystem js(jobs::JobSystemConfig{
      .performance_workers = 3, .efficiency_workers = 1, .pin_threads = false});
  YieldTable pooled;
  REQUIRE(measure_yield(plan, std::span<const u32>(lots.data(), lots.size()), &js, pooled, &error));
  CHECK(pooled.all.passed == one.all.passed);
  CHECK(pooled.all.units == one.all.units);
  for (u32 a = 0; a < k_archetypes; ++a)
    CHECK(pooled.by_archetype[a].units_passed == one.by_archetype[a].units_passed);
}

// The review loop's other half: parameters the grammar does not read when it decides are caught by
// the validators that read them, and the table says which rule. Each set changes one limit. (The
// span of a bar's bay and a bedroom's bed clearance were this case's two examples until the
// grammar learned to read them, below; the validators' own proofs for those are the hand-broken
// buildings of "structure" and "fit" above.)
TEST_CASE("city yield: a limit the grammar does not adapt to is caught by its validator") {
  struct Case {
    const char* what;
    void (*change)(IslandParams&);
    Rule rule;
  };
  static const Case k_cases[] = {
      // A warehouse's bay along its front is six modules whatever the portal frame spans: the
      // grammar reads max_span_hall for the hall's depth alone.
      {"max_span_hall 10 m", [](IslandParams& p) { p.building.max_span_hall = 10.0f; },
       Rule::StructureSpan},
      // The stairs are spread evenly along a bar, by the travel distance and never by the
      // separation rule: nine tenths of the diagonal is more than an even spread gives.
      {"stair separation 0.9", [](IslandParams& p) { p.building.stair_separation = 0.9f; },
       Rule::EgressSeparation},
  };
  for (const Case& c : k_cases) {
    IslandParams source = default_island_params();
    source.seed = k_golden_seed;
    source.radius = 1200.0f;
    c.change(source);
    Params p;
    std::string error;
    REQUIRE_MESSAGE(params_from_schema(source, p, error), error);
    const Plan plan = make_plan(p);
    Vector<u32> lots;
    choose_yield_lots(plan, 140, lots);
    YieldTable t;
    REQUIRE(
        measure_yield(plan, std::span<const u32>(lots.data(), lots.size()), nullptr, t, &error));
    const std::string what = c.what;
    CHECK_MESSAGE(t.all.passed < t.all.buildings, what);
    CHECK_MESSAGE(t.all.failures_by_rule[static_cast<u32>(c.rule)] > 0, what);
    MESSAGE(what << ": " << t.all.passed << " of " << t.all.buildings << " pass, "
                 << t.all.failures_by_rule[static_cast<u32>(c.rule)] << " "
                 << std::string(rule_name(c.rule)));
  }
}

namespace {

// The default island at the golden seed with its building rules changed, and E18's 200 lots of it.
struct Stressed {
  Plan plan;
  Vector<u32> lots;
};

Stressed stressed(void (*change)(BuildingRules&)) {
  IslandParams source = default_island_params();
  source.seed = k_golden_seed;
  source.radius = 2000.0f;
  change(source.building);
  Params p;
  std::string error;
  REQUIRE_MESSAGE(params_from_schema(source, p, error), error);
  Stressed s{make_plan(p), {}};
  choose_yield_lots(s.plan, 200, s.lots);
  // The plan reads no building rule but the module where no district weighs the point tower, and a
  // default island's weigh none, so these are the default island's 200 lots.
  Vector<u32> same;
  choose_yield_lots(default_plan(), 200, same);
  REQUIRE(s.lots.size() == same.size());
  for (u32 i = 0; i < same.size(); ++i)
    REQUIRE(s.plan.lots[s.lots[i]].id == default_plan().lots[same[i]].id);
  return s;
}

YieldTable yield_of(const Stressed& s) {
  YieldTable t;
  std::string error;
  REQUIRE_MESSAGE(
      measure_yield(s.plan, std::span<const u32>(s.lots.data(), s.lots.size()), nullptr, t, &error),
      error);
  return t;
}

std::string failures(const YieldTable& t) {
  std::string failed;
  for (u32 k = 0; k < k_rules; ++k) {
    if (t.all.failures_by_rule[k] != 0)
      failed += std::string(rule_name(static_cast<Rule>(k))) + " " +
                std::to_string(t.all.failures_by_rule[k]) + "; ";
  }
  return failed;
}

std::string units_by_archetype(const YieldTable& t) {
  std::string text;
  for (u32 a = 0; a < k_archetypes; ++a)
    text += std::string(archetype_name(static_cast<Archetype>(a))) + " " +
            std::to_string(t.by_archetype[a].units) + " in " +
            std::to_string(t.by_archetype[a].buildings) + "; ";
  return text;
}

// What a building is for, counted over a table's lots: a tighter limit may cost floor, and so
// units, but a building that passes by holding no dwelling, no bedroom or no workplace has lost
// its program.
struct Program {
  u64 dwellings = 0, bedrooms = 0, residents = 0, workplaces = 0;
  u32 empty = 0;      // buildings with no unit, or a dwelling archetype with no dwelling
  Vector<u32> units;  // per lot, in the lots' order
};

Program program_of(const Stressed& s) {
  Program out;
  Grammar grammar(s.plan);
  Building b;
  std::string error;
  for (const u32 l : s.lots) {
    REQUIRE_MESSAGE(grammar.generate(l, Stage::Rooms, b, &error), error);
    out.dwellings += b.occupancy.dwellings;
    out.bedrooms += b.occupancy.bedrooms;
    out.residents += b.occupancy.residents;
    u64 work = 0;
    for (const u32 w : b.occupancy.workplaces)
      work += w;
    out.workplaces += work;
    const bool homes =
        b.archetype == Archetype::ApartmentTower || b.archetype == Archetype::MidRiseOverShops ||
        b.archetype == Archetype::TerracedHouse || b.archetype == Archetype::DetachedHouse;
    if (b.units.empty() || (homes ? b.occupancy.dwellings == 0 : work == 0)) ++out.empty;
    out.units.push_back(b.units.size());
    // Every bedroom the description counts is a room that holds its bed.
    if (homes) {
      u32 rooms = 0;
      for (const Space& sp : b.spaces)
        rooms += sp.kind == SpaceKind::Bedroom ? 1u : 0u;
      CHECK(rooms == b.occupancy.bedrooms);
    }
  }
  return out;
}

void report(const char* what, const YieldTable& t, const Program& p) {
  MESSAGE(std::string(what) << ": " << t.all.passed << " of " << t.all.buildings << " buildings, "
                            << t.all.units_passed << " of " << t.all.units << " units; "
                            << units_by_archetype(t) << p.dwellings << " dwellings, " << p.bedrooms
                            << " bedrooms, " << p.residents << " residents, " << p.workplaces
                            << " workplaces");
}

}  // namespace

// P26: the grammar lays a bar's bay and a bedroom out by the arithmetic the span and bed rules
// judge them with (src/rule_limits.h), so a tighter limit changes the building and not its
// verdict. E18 measured these two on the same 200 lots before the grammar read them: 90 buildings
// and 158 units passing at a 7 m span, 136 and 3,697 at a 1.5 m clearance.
TEST_CASE("city yield: a tighter span or bed clearance changes the building, not its verdict") {
  const Stressed base = stressed([](BuildingRules&) {});
  const YieldTable base_yield = yield_of(base);
  const Program base_program = program_of(base);
  report("defaults", base_yield, base_program);
  REQUIRE(base_yield.all.units == 4838);
  REQUIRE(base_program.empty == 0);  // the shares below divide by each building's units

  struct Case {
    const char* what;
    void (*change)(BuildingRules&);
  };
  static const Case k_cases[] = {
      {"max_span 7 m", [](BuildingRules& r) { r.max_span = 7.0f; }},
      {"bed_clearance 1.5 m", [](BuildingRules& r) { r.bed_clearance = 1.5f; }},
      {"max_span 7 m and bed_clearance 1.5 m",
       [](BuildingRules& r) {
         r.max_span = 7.0f;
         r.bed_clearance = 1.5f;
       }},
      // Just inside feasible: a span of exactly the least unit depth.
      {"max_span 6.4 m", [](BuildingRules& r) { r.max_span = 6.4f; }},
  };
  for (const Case& c : k_cases) {
    const std::string what = c.what;
    const Stressed s = stressed(c.change);
    const YieldTable t = yield_of(s);
    const Program p = program_of(s);
    report(c.what, t, p);
    CHECK_MESSAGE(t.all.buildings == 200, what);
    CHECK_MESSAGE(t.all.passed == t.all.buildings, what << ": " << failures(t));
    CHECK_MESSAGE(t.all.units_passed == t.all.units, what);
    CHECK_MESSAGE(t.all.failures_by_rule[static_cast<u32>(Rule::StructureSpan)] == 0, what);
    CHECK_MESSAGE(t.all.failures_by_rule[static_cast<u32>(Rule::FitBed)] == 0, what);
    // The program survives: no building emptied, no building under half the units it held, and
    // every archetype's units and the island's dwellings within a fifth of the default's.
    CHECK_MESSAGE(p.empty == 0, what);
    u32 least_pct = 100000;
    for (u32 i = 0; i < p.units.size(); ++i)
      least_pct = std::min(least_pct, p.units[i] * 100 / base_program.units[i]);
    MESSAGE(what << ": the building that kept the fewest of its units kept " << least_pct << "%");
    CHECK_MESSAGE(least_pct >= 50, what);
    for (u32 a = 0; a < k_archetypes; ++a) {
      CHECK_MESSAGE(t.by_archetype[a].buildings == base_yield.by_archetype[a].buildings, what);
      CHECK_MESSAGE(t.by_archetype[a].units * 5 >= base_yield.by_archetype[a].units * 4, what);
    }
    CHECK_MESSAGE(p.dwellings * 5 >= base_program.dwellings * 4, what);
    // What a tighter limit does cost, bounded so that it is seen if it grows. A shallower bay is
    // less floor, and workplaces are counted by area: 6.4 m of 8.8 m is 73% of it. A bedroom that
    // holds a 1.5 m clearance is 3.1 m wide where it was 2.6 m, and unit widths are whole modules:
    // a one-bedroom unit is four modules where it was three, so a run of one 6 m bay that held one
    // holds a studio, and about a third of the bars' bedrooms go with them.
    CHECK_MESSAGE(p.workplaces * 10 >= base_program.workplaces * 7, what);
    CHECK_MESSAGE(p.bedrooms * 5 >= base_program.bedrooms * 3, what);
  }
}

// Just inside feasible for the bed: at 2.6 m a house's half, the service band and a bedroom 4.6 m
// deep, is exactly the 7 m its walls span. Lots too small for the house that asks for are refused
// with a sentence, as a lot too small for any house always was; every building that is built
// passes.
TEST_CASE("city yield: a bed clearance just inside feasible builds only passing buildings") {
  const Stressed s = stressed([](BuildingRules& r) { r.bed_clearance = 2.6f; });
  Grammar grammar(s.plan);
  Building b;
  u32 built = 0, refused = 0, built_by[k_archetypes] = {};
  for (const u32 l : s.lots) {
    std::string error;
    if (!grammar.generate(l, Stage::Rooms, b, &error)) {
      ++refused;
      const bool room = error.find("leaves no room for") != std::string::npos ||
                        error.find("leaves less than two bays") != std::string::npos ||
                        error.find("narrower than a bedroom") != std::string::npos;
      CHECK_MESSAGE(room, error);
      CHECK_MESSAGE(error.find("contradict") == std::string::npos, error);
      continue;
    }
    ++built;
    ++built_by[static_cast<u32>(b.archetype)];
    const Report r = check(s.plan, b);
    CHECK_MESSAGE(r.passed(), std::string(archetype_name(b.archetype)) << ": " << rules_of(r));
  }
  MESSAGE("bed_clearance 2.6 m: " << built << " built and passing, " << refused << " refused");
  // Every archetype a default island deals: none of them holds a point tower.
  for (u32 a = 0; a < city::test::k_shipped_archetypes; ++a)
    CHECK_MESSAGE(built_by[a] > 0, std::string(archetype_name(static_cast<Archetype>(a))));
}

// A unit's depth is cut to whole decimetres, so a least and a most that are both 6.45 m hold no
// decimetre between them and still do not contradict each other: the bar is 6.4 m deep.
TEST_CASE("city yield: equal unit depths between two decimetres build and do not contradict") {
  const Stressed s = stressed([](BuildingRules& r) {
    r.unit_depth_min = 6.45f;
    r.unit_depth_max = 6.45f;
  });
  Grammar grammar(s.plan);
  Building b;
  u32 bars = 0;
  for (const u32 l : s.lots) {
    const Archetype a = s.plan.lots[l].archetype;
    if (a != Archetype::ApartmentTower && a != Archetype::Office) continue;
    std::string error;
    if (!grammar.generate(l, Stage::Rooms, b, &error)) {
      CHECK_MESSAGE(error.find("contradict") == std::string::npos, error);
      continue;
    }
    ++bars;
    CHECK(b.bay_z_cm == 640);
    const Report r = check(s.plan, b);
    CHECK_MESSAGE(r.passed(), rules_of(r));
  }
  CHECK(bars > 0);
}

// The bedrooms of a unit share its width in whole decimetres. A partition thinner than the
// decimetre leaves less than that rounding may take: three bedrooms of 2.92 m and their 1 cm
// partitions beside a 3.2 m living room are 11.99 m, in a unit 12 m wide, and a third of what is
// left of it rounds down to 2.9 m.
TEST_CASE("city yield: a thin partition does not round a bedroom under its bed") {
  const Stressed s = stressed([](BuildingRules& r) {
    r.partition = 0.01f;
    r.bed_clearance = 1.32f;
  });
  Grammar grammar(s.plan);
  Building b;
  u32 exact = 0;  // three-bedroom units with nothing to spare
  for (const u32 l : s.lots) {
    if (s.plan.lots[l].archetype != Archetype::ApartmentTower) continue;
    std::string error;
    REQUIRE_MESSAGE(grammar.generate(l, Stage::Rooms, b, &error), error);
    for (const Unit& u : b.units)
      exact += u.kind == UnitKind::ThreeBed && u.rect.width() == 1200 ? 1u : 0u;
    const Report r = check(s.plan, b);
    CHECK_MESSAGE(r.passed(), rules_of(r));
  }
  REQUIRE(exact > 0);
}

// Limits that leave nothing between them are not a building to validate: the build fails, at every
// stage, with a sentence naming both, and the archetypes the pair does not bind still build.
TEST_CASE("city building: limits that contradict each other fail the build, naming both") {
  struct Case {
    void (*change)(BuildingRules&);
    Archetype fails;
    Archetype builds;
    const char* sentence;
  };
  static const Case k_cases[] = {
      // A span under the least unit depth: no bay of a bar can hold a unit.
      {[](BuildingRules& r) { r.max_span = 6.3f; }, Archetype::ApartmentTower,
       Archetype::DetachedHouse,
       "the building rules contradict each other: a unit's depth is at least 640 cm "
       "(unit_depth_min) and at most 630 cm (max_span)"},
      {[](BuildingRules& r) { r.max_span = 6.3f; }, Archetype::Office, Archetype::Warehouse,
       "the building rules contradict each other: a unit's depth is at least 640 cm "
       "(unit_depth_min) and at most 630 cm (max_span)"},
      // A bed whose room is deeper than half a house may be.
      {[](BuildingRules& r) { r.bed_clearance = 2.7f; }, Archetype::TerracedHouse,
       Archetype::ApartmentTower,
       "the building rules contradict each other: half a house's depth is at least 710 cm "
       "(service_band and a bedroom holding its bed with bed_clearance) and at most 700 cm "
       "(max_span_house)"},
      // A dwelling's service band and bedroom deeper than the bay.
      {[](BuildingRules& r) {
         r.bed_clearance = 2.5f;
         r.max_span = 6.4f;
       },
       Archetype::MidRiseOverShops, Archetype::Office,
       "the building rules contradict each other: a unit's depth is at least 650 cm "
       "(service_band and a bedroom holding its bed with bed_clearance) and at most 640 cm "
       "(max_span)"},
      // The same past the deepest unit the rules allow, under the span.
      {[](BuildingRules& r) { r.bed_clearance = 4.9f; }, Archetype::ApartmentTower,
       Archetype::Office,
       "the building rules contradict each other: a unit's depth is at least 890 cm "
       "(service_band and a bedroom holding its bed with bed_clearance) and at most 880 cm "
       "(unit_depth_max)"},
      // A span the unit's depth fits and two modules of the front do not.
      {[](BuildingRules& r) {
         r.unit_depth_min = 3.0f;
         r.max_span = 3.9f;
       },
       Archetype::Office, Archetype::DetachedHouse,
       "the building rules contradict each other: a structural bay is at least 400 cm "
       "(two of module) and at most 390 cm (max_span)"},
  };
  for (const Case& c : k_cases) {
    const Stressed s = stressed(c.change);
    Grammar grammar(s.plan);
    Building b;
    for (const Stage stage : {Stage::Massing, Stage::Floors, Stage::Rooms}) {
      std::string error;
      const u32 lot = lot_of(s.plan, c.fails);
      REQUIRE(lot != k_no_id);
      CHECK(!grammar.generate(lot, stage, b, &error));
      const std::string want = "lot " + std::to_string(s.plan.lots[lot].id) + " (" +
                               archetype_name(c.fails) + "): " + c.sentence;
      CHECK_MESSAGE(error == want, error);
      CHECK(b.floors.empty());
      CHECK_MESSAGE(grammar.generate(lot_of(s.plan, c.builds), stage, b, &error), error);
    }
  }
}
