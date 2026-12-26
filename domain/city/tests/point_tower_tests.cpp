// The point tower (docs/subsystems/city.md, "The point tower"; docs/experiments/
// point-tower-grounding.md): that no shipped table deals one, that a table which does puts them on
// the lots the rule admits and nowhere else, that each is inside the limits its sources give, that
// every dwelling has a window and reaches both stairs, and that the whole is the same on any
// thread count and, by the pinned numbers, on every toolchain that has run them (the pins say
// which).
#include "city_fixtures.h"

#include <core/hash/hash.h>
#include <core/jobs/job_system.h>
#include <core/json/json.h>
#include <core/schema/json_reflect.h>
#include <domain/city/city.h>
#include <foundation/io/vfs.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <optional>
#include <string>

using namespace engine;
using namespace engine::city;
using engine::city::test::default_plan;
using engine::city::test::k_golden_seed;
using engine::city::test::make_plan;

namespace {

constexpr u32 k_downtown = static_cast<u32>(DistrictKind::Downtown);
constexpr u32 k_point = static_cast<u32>(Archetype::PointTower);

// The limits the first point towers were built to, every one set and written out here apart from
// the named examples: the pins below are theirs. The ratio and the dwelling's depth are this set's
// own. The stair's three and the cars a hoistway are the Building Code's, not yet compared with its
// publisher's page.
PointTowerLimits first_limits() {
  PointTowerLimits l;
  l.storey_area_max = 929.0304f;
  l.short_side_max = 30.48f;
  l.long_side_max = 39.62f;
  l.side_ratio_max = 1.3f;
  l.side_clearance = 6.1f;
  l.coverage_max = 0.65f;
  l.tall_coverage_max = 0.5f;
  l.tall_height = 91.44f;
  l.travel_max = 30.0f;
  l.riser_max = 0.1778f;
  l.tread_min = 0.2794f;
  l.flight_width = 1.1176f;
  l.dwelling_depth_max = 9.14f;
  l.cars_per_hoistway = 4;
  return l;
}

// A stair and nothing else, the least that sizes a core. The three figures are this file's own.
PointTowerLimits stair_only() {
  PointTowerLimits l;
  l.riser_max = 0.18f;
  l.tread_min = 0.28f;
  l.flight_width = 1.1f;
  return l;
}

PointTowerLimits example(const char* name) {
  PointTowerLimits l;
  REQUIRE(point_tower_example(name, l));
  return l;
}

TowerLimits converted(const PointTowerLimits& limits) {
  TowerLimits t;
  std::string error;
  const bool ok = convert_tower_limits(limits, t, error);
  REQUIRE_MESSAGE(ok, error);
  return t;
}

// The default island with the point tower's switch on: the weight the shipped downtown gives the
// slab, beside the slab's. `lot_width_max` widens downtown's lots where a case wants wide ones.
IslandParams weighted_params_source(u64 seed, f32 radius, f32 lot_width_max = 0.0f) {
  IslandParams source = default_island_params();
  source.seed = seed;
  source.radius = radius;
  for (DistrictStyle& s : source.styles) {
    if (s.kind != DistrictKind::Downtown) continue;
    ArchetypeWeight w;
    w.archetype = Archetype::PointTower;
    w.weight = 5.0f;
    s.archetypes.push_back(w);
    if (lot_width_max > 0.0f) s.lot_width_max = lot_width_max;
  }
  return source;
}

Params params_of(IslandParams source, const PointTowerLimits& limits) {
  source.building.tower = limits;
  Params p;
  std::string error;
  const bool ok = params_from_schema(source, p, error);
  REQUIRE_MESSAGE(ok, error);
  return p;
}

Plan plan_of(const IslandParams& source, const PointTowerLimits& limits = first_limits()) {
  return make_plan(params_of(source, limits));
}

Params weighted_params(u64 seed, f32 radius, f32 lot_width_max = 0.0f) {
  return params_of(weighted_params_source(seed, radius, lot_width_max), first_limits());
}

const Plan& weighted_plan() {
  static const Plan plan = make_plan(weighted_params(k_golden_seed, 2000.0f));
  return plan;
}

// What a plan holds, as its file writes it: every member but the island it was made from, that
// island's key and the hash that starts from the key. For plans of two islands whose limits differ,
// whose hashes differ with their keys whatever the plans hold.
JsonValue records_of(const Plan& plan) {
  PlanFile file;
  plan_to_schema(plan, file);
  JsonValue records = schema::to_json(file);
  for (const char* name : {"params", "key", "hash"})
    REQUIRE(records.as_object().erase(name) == 1);
  return records;
}

Vector<u32> towers_of(const Plan& plan) {
  Vector<u32> lots;
  for (u32 l = 0; l < plan.lots.size(); ++l) {
    if (plan.lots[l].use == LotUse::Building && plan.lots[l].archetype == Archetype::PointTower)
      lots.push_back(l);
  }
  return lots;
}

// Every point tower of a plan, at the rooms stage.
Vector<Building> towers_on(const Plan& plan) {
  const Vector<u32> lots = towers_of(plan);
  Vector<Building> out;
  std::string error;
  const bool ok = generate_buildings(plan, std::span<const u32>(lots.data(), lots.size()),
                                     Stage::Rooms, nullptr, out, &error);
  REQUIRE_MESSAGE(ok, error);
  return out;
}

const Vector<Building>& towers() {
  static const Vector<Building> made = towers_on(weighted_plan());
  return made;
}

i32 lot_width(const Lot& l) {
  return l.front == 1 || l.front == 3 ? l.rect.width() : l.rect.depth();
}

std::string hex(u64 h) {
  char text[19];
  std::snprintf(text, sizeof(text), "0x%016llx", static_cast<unsigned long long>(h));
  return text;
}

std::string rules_of(const Report& r) {
  std::string s;
  for (const Finding& f : r.findings)
    s += std::string(rule_name(f.rule)) + " ";
  return s;
}

struct Spot {
  f64 x = 0.0;
  f64 z = 0.0;
};

Spot spot_of(const Building& b, const Opening& o) {
  const Wall& w = b.walls[o.wall];
  const bool along_x = w.z0 == w.z1;
  return along_x ? Spot{f64(w.x0 + o.at_cm), f64(w.z0)} : Spot{f64(w.x0), f64(w.z0 + o.at_cm)};
}

// The walk from one opening to another through a floor's corridors: every corridor space is a
// rectangle, so two openings of one space are a straight line apart, and the shortest way is over
// the openings between the spaces. Nothing of the grammar's or the validator's ring is used.
struct Walk {
  Vector<u32> openings;  // those with a corridor on at least one side
  Vector<f64> cost;

  Walk(const Building& b, u32 floor) {
    for (u32 o = 0; o < b.openings.size(); ++o) {
      const Wall& w = b.walls[b.openings[o].wall];
      if (w.floor == floor && (corridor(b, w.a) || corridor(b, w.b))) openings.push_back(o);
    }
  }

  static bool corridor(const Building& b, u32 s) {
    return s != k_outside && b.spaces[s].kind == SpaceKind::Corridor;
  }
  static bool share(const Building& b, u32 o, u32 q) {
    const Wall& v = b.walls[b.openings[o].wall];
    const Wall& w = b.walls[b.openings[q].wall];
    return (corridor(b, v.a) && (v.a == w.a || v.a == w.b)) ||
           (corridor(b, v.b) && (v.b == w.a || v.b == w.b));
  }

  void from(const Building& b, u32 start) {
    const f64 unreached = 1e18;
    cost.clear();
    cost.resize(openings.size(), unreached);
    Vector<u8> done;
    done.resize(openings.size(), u8{0});
    for (u32 i = 0; i < openings.size(); ++i) {
      if (openings[i] == start) cost[i] = 0.0;
    }
    for (;;) {
      u32 at = k_no_id;
      for (u32 i = 0; i < openings.size(); ++i) {
        if (done[i] == 0 && cost[i] < unreached && (at == k_no_id || cost[i] < cost[at])) at = i;
      }
      if (at == k_no_id) return;
      done[at] = 1;
      const Spot p = spot_of(b, b.openings[openings[at]]);
      for (u32 i = 0; i < openings.size(); ++i) {
        if (done[i] != 0 || !share(b, openings[at], openings[i])) continue;
        const Spot q = spot_of(b, b.openings[openings[i]]);
        cost[i] = std::min(cost[i], cost[at] + std::hypot(p.x - q.x, p.z - q.z));
      }
    }
  }
};

// Taken on Clang 18 and GCC 13, both on libstdc++, on 2026-12-23, and reproduced by MSVC (debug) and
// its own library on 2026-12-24. A plan's number is its `hash_plan`; a town's towers are every field
// of every one, folded in lot order.
//
// The weighted island under `first_limits`: the town names its limits, which the key hashes, and
// the hash starts from the key.
// PIN-OWED(P26): k_generator_version went from 1 to 2 and hash_plan starts from the key that holds
// it, so the three plans' numbers here are version 1's values; take the new ones from their cases'
// messages. The towers' hold neither the key nor the version.
constexpr u64 k_weighted_plan_golden = 0xdd5115731821ab48ull;
// The same island under the `new_york_city` example's limits: the town names them, so its key and
// its hash are its own though its records are the town's above.
constexpr u64 k_new_york_plan_golden = 0xe1deb6a8f158c6c6ull;
// The towers of either.
constexpr u64 k_towers_golden = 0x7809d49290f9ac83ull;
// The same island under `stair_only`'s stair and England's walk to one: the town names its limits,
// which the key hashes.
constexpr u64 k_england_plan_golden = 0xbb11fa787e5469f7ull;
constexpr u64 k_england_towers_golden = 0x6fda3981e83192a6ull;

// Half the way round the ring by its centre line, which is what the travel limit is held to.
i32 half_ring(const Building& b) {
  Rect ring = b.footprint;
  bool first = true;
  for (const Space& s : b.spaces) {
    if (s.kind != SpaceKind::Corridor) continue;
    ring = first ? s.rect
                 : Rect{std::min(ring.x0, s.rect.x0), std::min(ring.z0, s.rect.z0),
                        std::max(ring.x1, s.rect.x1), std::max(ring.z1, s.rect.z1)};
    first = false;
  }
  return ring.width() + ring.depth() - 2 * b.corridor_cm;
}

u64 fold(const Vector<Building>& made) {
  u64 h = 0;
  for (const Building& b : made)
    h = hash_combine(h, hash_building(b));
  return h;
}

}  // namespace

// Fails when a shipped table gains the archetype, by a weight or by an entry of zero (an entry is a
// different plan key, so every cached plan would be made again).
TEST_CASE("city point tower: no shipped district deals one") {
  const IslandParams source = default_island_params();
  for (const DistrictStyle& s : source.styles) {
    for (const ArchetypeWeight& w : s.archetypes)
      CHECK_MESSAGE(w.archetype != Archetype::PointTower, std::string(district_kind_name(s.kind)));
  }
  PlanStats st;
  plan_stats(default_plan(), st);
  CHECK(st.lots_by_archetype[k_point] == 0);
}

// Fails when a tower is dealt to a lot the rule refuses. The rule is written out again here from
// the lot's sides and the style: too narrow for a slab twice as long as it is deep between its six
// metre sides, downtown, and wide and deep enough for the smallest plate that stands on it.
TEST_CASE("city point tower: a weighted town puts them on the lots the rule admits") {
  // Downtown's own lots, and lots of up to 80 m, a hundred of which a full slab fits.
  const Plan wide = make_plan(weighted_params(k_golden_seed, 2000.0f, 80.0f));
  for (const Plan* plan : {&weighted_plan(), &wide}) {
    const Rules& r = plan->params.rules;
    const Style& style = plan->params.styles[k_downtown];
    const i32 slab =
        2 * (2 * r.unit_depth_max_cm + r.corridor_cm) / (3 * r.module_cm) * (3 * r.module_cm);
    u32 count = 0, too_wide = 0, slabs = 0;
    for (const Lot& l : plan->lots) {
      if (l.use != LotUse::Building) continue;
      const bool room_for_slab = lot_width(l) - 1200 >= slab;
      if (plan->districts[l.district].kind == DistrictKind::Downtown) {
        too_wide += room_for_slab ? 1u : 0u;
        slabs += l.archetype == Archetype::ApartmentTower ? 1u : 0u;
      }
      if (l.archetype != Archetype::PointTower) continue;
      ++count;
      CHECK(plan->districts[l.district].kind == DistrictKind::Downtown);
      CHECK_MESSAGE(!room_for_slab, "lot " << l.id << " is " << lot_width(l) << " cm wide");
      // Two dwellings, two corridors and a stair's row twice, 6.1 m clear at each side.
      CHECK(lot_width(l) >= 2 * (610 + r.unit_depth_min_cm + r.corridor_cm));
    }
    MESSAGE("downtown lots to " << style.lot_width_max_cm << " cm wide: " << count
                                << " point towers, " << slabs << " slabs, " << too_wide
                                << " lots a full slab fits");
    CHECK(count > 0);
    CHECK(slabs > 0);
    if (plan == &wide) CHECK(too_wide > 0);  // else the rule's width half was asked of nothing
  }
}

// Fails when a tower breaks any rule the validators hold a building to, or the validators stop
// seeing its ring: a travel limit under what the ring asks must be reported.
TEST_CASE("city point tower: every one of a weighted town passes every validator") {
  Report report;
  REQUIRE(!towers().empty());
  for (const Building& b : towers()) {
    report.clear();
    validate_building(weighted_plan(), b, report);
    CHECK_MESSAGE(report.passed(), "lot " << b.lot_id << ": " << rules_of(report));
  }
  Plan strict = weighted_plan();
  strict.params.rules.max_travel_cm = 300;
  report.clear();
  validate_building(strict, towers()[0], report);
  CHECK(report.by_rule[static_cast<u32>(Rule::EgressTravel)] > 0);
  // The second stair away, and the first moved onto it, are the two egress rules on its core.
  Building b = towers()[0];
  b.cores[2].stair = 0;
  report.clear();
  validate_building(weighted_plan(), b, report);
  CHECK(report.by_rule[static_cast<u32>(Rule::EgressStairs)] > 0);
  b.cores[2].stair = 1;
  b.cores[2].rect = b.cores[0].rect;
  report.clear();
  validate_building(weighted_plan(), b, report);
  CHECK(report.by_rule[static_cast<u32>(Rule::EgressSeparation)] > 0);
}

// Each bound is a source's own, converted to centimetres and rounded towards the strict side, and
// is written here apart from the limits the towers were built to. Fails when a tower leaves one.
// The core's share of a floor, the dwellings a floor and the slenderness have no bound here because
// no source that gives one could be read (the grounding page lists them): the case prints what they
// are.
TEST_CASE("city point tower: the plates are inside the limits their sources give") {
  f64 ratio_max = 0.0, share_min = 1.0, share_max = 0.0, slender_max = 0.0;
  i64 area_min = i64{1} << 40, area_max = 0;
  u32 per_min = 1000, per_max = 0, floors_min = 1000, floors_max = 0, cars_max = 0;
  i32 depth_min = 100000, depth_max = 0;
  REQUIRE(!towers().empty());
  MESSAGE(
      "WAITING, not yet compared with the publisher's page: the Building Code's bounds here, "
      "BC 3002.2, 1006.3.1, 3002.4 and 1007.1.1");
  for (const Building& b : towers()) {
    const i64 w = b.footprint.width();
    const i64 d = b.footprint.depth();
    // New York Zoning Resolution 62-343(d)(2)(i), 117-344(a), 87-323(c): a residential tower's
    // storey at most 10,000 sq ft.
    CHECK(w * d <= 9'290'304);
    // ZR 62-343(d)(1): at most 100 ft wide along one frontage and 130 ft along the others.
    CHECK(std::max(w, d) <= 3962);
    CHECK(std::max(w, d) * 100 <= std::min(w, d) * 130);
    // ZR 23-435: a tower covers at most 65 per cent of its lot to 300 ft, and 50 above.
    CHECK(w * d * 100 <= b.lot_rect.area() * (b.height_cm() > 9144 ? 50 : 65));
    // ZR 23-371(c)(2): 40 ft between two buildings, half of it on each lot.
    CHECK(2 * (b.footprint.x0 - b.lot_rect.x0) >= 1219);
    CHECK(2 * (b.lot_rect.x1 - b.footprint.x1) >= 1219);
    u32 stairs = 0, cars = 0;
    i32 sx[2] = {}, sz[2] = {};
    for (const Core& c : b.cores) {
      // New York Building Code (BC) 3002.2, not yet compared: at most four cars in a hoistway.
      CHECK(c.elevators <= 4);
      cars += c.elevators;
      if (c.stair != 0 && stairs < 2) {
        sx[stairs] = (c.rect.x0 + c.rect.x1) / 2;
        sz[stairs] = (c.rect.z0 + c.rect.z1) / 2;
      }
      stairs += c.stair;
    }
    // Approved Document B vol. 1, 3.30: two stairs from a top storey 18 m up. BC 1006.3.1, not yet
    // compared: two exits a storey.
    CHECK(stairs == 2);
    // BC 3002.4, not yet compared: an elevator from five storeys.
    CHECK(cars >= 1);
    // BC 1007.1.1, not yet compared: with sprinklers, the exits at least a third of the plan's
    // diagonal apart. The building rules' own figure is 0.33, a hair under a third, and is what
    // holds centre to centre; the clause measures door to door, which the walk's case holds to the
    // third.
    const f64 apart = std::hypot(f64(sx[0] - sx[1]), f64(sz[0] - sz[1]));
    CHECK(apart >= 0.33 * std::hypot(f64(w), f64(d)) - 1.0);
    // The dwellings: from the facade to the corridor at most 30 ft, New York's Multiple Dwelling
    // Law 30(3) for a room lit from the street or a yard. `first_limits` sets its own 9.14 m.
    u32 per = 0;
    i64 core = 0;
    for (const Unit& u : b.units) {
      if (u.floor != 1) continue;
      ++per;
      const bool side = u.rect.z0 > b.footprint.z0 && u.rect.z1 < b.footprint.z1;
      const i32 depth = side ? u.rect.width() : u.rect.depth();
      CHECK(depth <= 914);
      depth_min = std::min(depth_min, depth);
      depth_max = std::max(depth_max, depth);
    }
    for (const Core& c : b.cores)
      core += c.rect.area();
    const f64 share = f64(core) / f64(w * d);
    ratio_max = std::max(ratio_max, f64(std::max(w, d)) / f64(std::min(w, d)));
    share_min = std::min(share_min, share);
    share_max = std::max(share_max, share);
    slender_max = std::max(slender_max, f64(b.height_cm()) / f64(std::min(w, d)));
    area_min = std::min(area_min, w * d);
    area_max = std::max(area_max, w * d);
    per_min = std::min(per_min, per);
    per_max = std::max(per_max, per);
    floors_min = std::min(floors_min, b.floors.size());
    floors_max = std::max(floors_max, b.floors.size());
    cars_max = std::max(cars_max, cars);
  }
  MESSAGE(towers().size() << " towers: plates " << area_min / 10000 << " to " << area_max / 10000
                          << " m2, sides to " << ratio_max << " : 1, dwellings " << depth_min
                          << " to " << depth_max << " cm deep, " << floors_min << " to "
                          << floors_max << " floors, cars to " << cars_max);
  MESSAGE("no bound read: core " << share_min << " to " << share_max << " of a floor, " << per_min
                                 << " to " << per_max << " dwellings a floor, height to "
                                 << slender_max << " times the shorter side");
}

// Fails when a dwelling is laid out with no wall on the outside or no window in one, when the ring
// stops joining up, or when a door ends up farther from a stair than Approved Document B vol. 1
// allows a flat whose escape goes two ways: 30 m from its entrance door to the stair (3.36,
// Table 3.1). Both stairs are held to it, not only the nearer. And when the two stairs' doors
// come nearer each other than a third of the plate's diagonal, which is New York's Building Code
// 1007.1.1 with sprinklers, measured between the doorways' centres as its 1007.1.1.1 says; neither
// clause has been compared with its publisher's page yet.
TEST_CASE("city point tower: every dwelling has a window and walks to both stairs") {
  MESSAGE(
      "WAITING, not yet compared with the publisher's page: the third of the diagonal between "
      "the stairs' doors, BC 1007.1.1 and 1007.1.1.1");
  f64 near_max = 0.0, far_max = 0.0, doors_min = 1.0;
  u32 dwellings = 0;
  REQUIRE(!towers().empty());
  for (const Building& b : towers()) {
    Vector<u8> windowed;
    windowed.resize(b.units.size(), u8{0});
    Vector<u32> entry;  // the opening from the unit to a corridor
    entry.resize(b.units.size(), k_no_id);
    for (u32 o = 0; o < b.openings.size(); ++o) {
      const Wall& w = b.walls[b.openings[o].wall];
      const u32 in = w.a == k_outside ? w.b : w.a;
      if (b.openings[o].kind == OpeningKind::Window && w.kind == WallKind::Exterior &&
          b.spaces[in].unit != k_no_id)
        windowed[b.spaces[in].unit] = 1;
      if (w.a == k_outside || w.b == k_outside) continue;
      const u32 ua = b.spaces[w.a].unit;
      const u32 ub = b.spaces[w.b].unit;
      if (ua != k_no_id && Walk::corridor(b, w.b)) entry[ua] = o;
      if (ub != k_no_id && Walk::corridor(b, w.a)) entry[ub] = o;
    }
    // The floors above the ground repeat, so the ground, the first and the last are walked.
    for (const u32 f : {0u, 1u, b.floors.size() - 1u}) {
      Walk walk(b, f);
      Spot at[2];
      u32 stair_doors = 0;
      for (const u32 o : walk.openings) {
        const Wall& w = b.walls[b.openings[o].wall];
        for (const u32 s : {w.a, w.b}) {
          if (s == k_outside || b.spaces[s].kind != SpaceKind::Stair) continue;
          if (stair_doors < 2) at[stair_doors] = spot_of(b, b.openings[o]);
          ++stair_doors;
        }
      }
      REQUIRE(stair_doors == 2);
      const f64 apart = std::hypot(at[0].x - at[1].x, at[0].z - at[1].z) /
                        std::hypot(f64(b.footprint.width()), f64(b.footprint.depth()));
      CHECK_MESSAGE(apart * 3.0 >= 1.0, "lot " << b.lot_id << " floor " << f << ": " << apart);
      doors_min = std::min(doors_min, apart);
      for (u32 ui = 0; ui < b.units.size(); ++ui) {
        if (b.units[ui].floor != f) continue;
        REQUIRE_MESSAGE(entry[ui] != k_no_id, "lot " << b.lot_id << " unit " << ui);
        walk.from(b, entry[ui]);
        f64 to[2] = {1e18, 1e18};
        for (u32 i = 0; i < walk.openings.size(); ++i) {
          const Wall& w = b.walls[b.openings[walk.openings[i]].wall];
          for (const u32 s : {w.a, w.b}) {
            if (s == k_outside || b.spaces[s].kind != SpaceKind::Stair) continue;
            f64& t = to[b.spaces[s].core == 0 ? 0 : 1];
            t = std::min(t, walk.cost[i]);
          }
        }
        CHECK_MESSAGE(std::max(to[0], to[1]) <= 3000.0, "lot " << b.lot_id << " unit " << ui);
        near_max = std::max(near_max, std::min(to[0], to[1]));
        far_max = std::max(far_max, std::max(to[0], to[1]));
      }
    }
    for (u32 ui = 0; ui < b.units.size(); ++ui) {
      const Rect& q = b.units[ui].rect;
      const Rect& f = b.footprint;
      const bool outside = q.x0 == f.x0 || q.x1 == f.x1 || q.z0 == f.z0 || q.z1 == f.z1;
      CHECK_MESSAGE(outside, "lot " << b.lot_id << " unit " << ui);
      CHECK_MESSAGE(windowed[ui] != 0, "lot " << b.lot_id << " unit " << ui);
      ++dwellings;
    }
  }
  MESSAGE(dwellings << " dwellings; to the nearer stair at most " << near_max / 100.0
                    << " m, to the farther " << far_max / 100.0 << " m; the stairs' doors at least "
                    << doors_min << " of the diagonal apart");
}

// Fails when any of three limits is loosened that the town above never reaches, because another
// binds there first: 65 per cent of the lot, 1.3 to 1, and the travel rule round half the ring.
// Hand-made lots, in a downtown with no rear setback, under rules that ask for stairs farther
// apart or a shorter walk, so each of the three is the one that stops a plate somewhere.
TEST_CASE("city point tower: the coverage, the ratio and the walk each stop a plate") {
  struct Limits {
    f32 separation;
    f32 travel;
  };
  Plan plan = weighted_plan();
  REQUIRE(!towers().empty());
  const u32 lot = towers()[0].lot;
  Lot& l = plan.lots[lot];
  Style& style = plan.params.styles[k_downtown];
  style.setback_rear_cm = 0;
  plan.params.rules.tower.travel_max_cm = 0;  // the walk here is the building rules' own
  const Rect at = l.rect;
  const bool along_x = l.front == 1 || l.front == 3;
  for (const Limits rules : {Limits{0.33f, 30.0f}, Limits{0.36f, 60.0f}, Limits{0.28f, 26.0f}}) {
    plan.params.rules.stair_separation_q = to_q16(rules.separation);
    plan.params.rules.max_travel_cm = to_cm(rules.travel);
    Grammar grammar(plan);
    Building b;
    std::string error;
    u32 built = 0, refused = 0;
    f64 cover = 0.0, ratio = 0.0;
    i32 half_max = 0;
    for (i32 w = 3600; w <= 6000; w += 80) {
      for (i32 d = 2600; d <= 6000; d += 80) {
        l.rect = Rect{at.x0, at.z0, at.x0 + (along_x ? w : d), at.z0 + (along_x ? d : w)};
        if (!grammar.generate(lot, Stage::Floors, b, &error)) {
          ++refused;
          continue;
        }
        ++built;
        const i64 fw = b.footprint.width();
        const i64 fd = b.footprint.depth();
        const i32 half = half_ring(b);
        CHECK(fw * fd * 100 <= i64{w} * d * 65);
        CHECK(std::max(fw, fd) * 10 <= std::min(fw, fd) * 13);
        CHECK(half <= plan.params.rules.max_travel_cm);
        cover = std::max(cover, f64(fw * fd) / (f64(w) * d));
        ratio = std::max(ratio, f64(std::max(fw, fd)) / f64(std::min(fw, fd)));
        half_max = std::max(half_max, half);
      }
    }
    MESSAGE("stairs " << rules.separation << " of the diagonal, " << rules.travel << " m: " << built
                      << " lots built on, " << refused << " refused; to " << cover
                      << " of the lot, " << ratio << " : 1, half the ring " << half_max << " cm");
    CHECK(built > 0);
    CHECK(refused > 0);
  }
}

// Fails when a limit is not read, or when one left out still limits. One large hand-made lot, under
// rules whose own figures are out of the way: a tower with a stair and no other limit breaks every
// one of these, and the same with that one limit set keeps it.
TEST_CASE("city point tower: each limit binds when it is set, and limits nothing when it is not") {
  Plan plan = weighted_plan();
  REQUIRE(!towers().empty());
  const u32 lot = towers()[0].lot;
  Lot& l = plan.lots[lot];
  l.rect = Rect{l.rect.x0, l.rect.z0, l.rect.x0 + 6000, l.rect.z0 + 6000};
  Style& style = plan.params.styles[k_downtown];
  style.setback_rear_cm = 0;
  style.coverage_q = k_q16;
  style.floors_min = 40;
  style.floors_max = 40;
  style.height_max_cm = 20000;
  plan.params.rules.max_travel_cm = 6000;
  auto build = [&](const PointTowerLimits& limits) {
    plan.params.rules.tower = converted(limits);
    Grammar grammar(plan);
    Building b;
    std::string error;
    REQUIRE_MESSAGE(grammar.generate(lot, Stage::Floors, b, &error), error);
    return b;
  };
  auto sides = [](const Building& b, bool longer) {
    const i32 w = b.footprint.width(), d = b.footprint.depth();
    return f64(longer ? std::max(w, d) : std::min(w, d));
  };
  // The core's two rows, which is what a stair's length sets.
  auto rows = [](const Building& b) {
    return -f64(std::min(b.cores[0].rect.width(), b.cores[0].rect.depth())) -
           f64(std::max(b.cores[0].rect.width(), b.cores[0].rect.depth()));
  };
  struct Limit {
    const char* what;
    void (*set)(PointTowerLimits&);
    f64 most;  // the measure below is at most this with the limit, and more without
  };
  const Limit limits[] = {
      {"storey_area_max", [](PointTowerLimits& x) { x.storey_area_max = 900.0f; }, 9.0e6},
      {"short_side_max", [](PointTowerLimits& x) { x.short_side_max = 27.0f; }, 2700.0},
      {"long_side_max", [](PointTowerLimits& x) { x.long_side_max = 35.0f; }, 3500.0},
      {"side_ratio_max", [](PointTowerLimits& x) { x.side_ratio_max = 1.24f; }, 1.24},
      {"side_clearance", [](PointTowerLimits& x) { x.side_clearance = 16.0f; }, -1600.0},
      {"coverage_max", [](PointTowerLimits& x) { x.coverage_max = 0.25f; }, 0.25},
      {"tall_height",
       [](PointTowerLimits& x) {
         x.tall_coverage_max = 0.25f;
         x.tall_height = 40.0f;
       },
       4000.0},
      {"travel_max", [](PointTowerLimits& x) { x.travel_max = 29.5f; }, 2950.0},
      {"dwelling_depth_max", [](PointTowerLimits& x) { x.dwelling_depth_max = 7.0f; }, 700.0},
      {"cars_per_hoistway", [](PointTowerLimits& x) { x.cars_per_hoistway = 1; }, 1.0},
  };
  auto measure = [&](u32 i, const Building& b) -> f64 {
    switch (i) {
      case 0: return f64(b.footprint.area());
      case 1: return sides(b, false);
      case 2: return sides(b, true);
      case 3: return sides(b, true) / sides(b, false);
      case 4: return -f64(std::min(b.footprint.x0, b.lot_rect.x1 - b.footprint.x1));
      case 5: return f64(b.footprint.area()) / f64(b.lot_rect.area());
      case 6: return f64(b.height_cm());
      case 7: return f64(half_ring(b));
      case 8: return f64(b.bay_x_cm);
      default: break;
    }
    u32 cars = 0;
    for (const Core& c : b.cores)
      cars = std::max<u32>(cars, c.elevators);
    return f64(cars);
  };
  const Building open = build(stair_only());
  for (u32 i = 0; i < std::size(limits); ++i) {
    PointTowerLimits one = stair_only();
    limits[i].set(one);
    const f64 without = measure(i, open);
    const f64 with = measure(i, build(one));
    CHECK_MESSAGE(without > limits[i].most, std::string(limits[i].what) << ": " << without);
    CHECK_MESSAGE(with <= limits[i].most, std::string(limits[i].what) << ": " << with);
  }
  // A lower riser is more of them, a deeper tread and a wider landing a longer flight.
  for (const auto change : {+[](PointTowerLimits& x) { x.riser_max = 0.15f; },
                            +[](PointTowerLimits& x) { x.tread_min = 0.32f; },
                            +[](PointTowerLimits& x) { x.flight_width = 1.4f; }}) {
    PointTowerLimits one = stair_only();
    change(one);
    CHECK(rows(build(one)) < rows(open));
  }
  MESSAGE("a stair and no other limit: " << open.footprint.width() << " by "
                                         << open.footprint.depth() << " cm, " << open.floors.size()
                                         << " floors");
}

// Fails when the separation's arithmetic wraps on a very wide lot, which no area limit now stops:
// stairs 0.97 of the diagonal apart need a core over 500 m long, and the squares pass 64 bits.
TEST_CASE("city point tower: the stairs' separation holds on a plate half a kilometre long") {
  Plan plan = weighted_plan();
  REQUIRE(!towers().empty());
  const u32 lot = towers()[0].lot;
  Lot& l = plan.lots[lot];
  l.rect = Rect{l.rect.x0, l.rect.z0, l.rect.x0 + 80000, l.rect.z0 + 80000};
  Rules& r = plan.params.rules;
  r.tower = converted(stair_only());
  r.stair_separation_q = to_q16(0.97f);
  r.max_travel_cm = 200000;
  Grammar grammar(plan);
  Building b;
  std::string error;
  REQUIRE_MESSAGE(grammar.generate(lot, Stage::Floors, b, &error), error);
  auto middle = [](const Rect& q) { return Spot{(q.x0 + q.x1) / 2.0, (q.z0 + q.z1) / 2.0}; };
  const Spot p = middle(b.cores[0].rect), q = middle(b.cores[2].rect);
  const f64 apart = std::hypot(p.x - q.x, p.z - q.z) /
                    std::hypot(f64(b.footprint.width()), f64(b.footprint.depth()));
  CHECK_MESSAGE(apart >= 0.9699, "apart " << apart);
  CHECK(std::max(b.footprint.width(), b.footprint.depth()) > 50000);
}

// Fails when a hoistway is given more cars than its record can hold: a core keeps the count in
// eight bits, and with no limit on the cars and one asked for every dwelling a lot 3 km deep has
// room for hundreds a row. What the core records is held to the cars drawn on the floor.
TEST_CASE("city point tower: a hoistway holds no more cars than its core can record") {
  Plan plan = weighted_plan();
  REQUIRE(!towers().empty());
  const u32 lot = towers()[0].lot;
  Lot& l = plan.lots[lot];
  l.rect = Rect{l.rect.x0, l.rect.z0, l.rect.x0 + 300000, l.rect.z0 + 300000};
  Rules& r = plan.params.rules;
  r.tower = converted(stair_only());
  r.stair_separation_q = to_q16(0.98f);
  r.max_travel_cm = 1000000;
  r.units_per_elevator = 1;
  Grammar grammar(plan);
  Building b;
  std::string error;
  REQUIRE_MESSAGE(grammar.generate(lot, Stage::Floors, b, &error), error);
  u32 recorded = 0, most = 0, drawn = 0;
  for (const Core& c : b.cores) {
    recorded += c.elevators;
    most = std::max(most, u32{c.elevators});
  }
  const Floor& ground = b.floors[0];
  for (u32 s = ground.first_space; s < ground.first_space + ground.space_count; ++s)
    drawn += b.spaces[s].kind == SpaceKind::Elevator ? 1u : 0u;
  MESSAGE("a footprint " << b.footprint.width() << " by " << b.footprint.depth() << " cm, "
                         << b.floors.size() << " floors: " << drawn << " cars drawn, " << recorded
                         << " recorded, " << most << " in a hoistway");
  CHECK(recorded == drawn);
  CHECK(most > 128);  // else the lot asked for too few to tell
}

// Each refusal below fails when a weight above zero is taken with no limits that size a stair, when
// the sentence stops naming the district or a missing limit, or when a caller can go round it.
const char* const k_stair_fields[] = {"riser_max", "tread_min", "flight_width"};

void refused_by_name(bool taken, const std::string& error) {
  CHECK(!taken);
  CHECK_MESSAGE(error.find("downtown") != std::string::npos, error);
  CHECK_MESSAGE(error.find("PointTower") != std::string::npos, error);
  for (const char* field : k_stair_fields)
    CHECK_MESSAGE(error.find(field) != std::string::npos, error);
}

TEST_CASE("city point tower: a weight with no limits picked is refused by name") {
  IslandParams source = weighted_params_source(k_golden_seed, 2000.0f);
  Params p;
  std::string error;
  refused_by_name(params_from_schema(source, p, error), error);
  MESSAGE(error);
  // An empty set is no limits either, and neither is a set with everything but the stair.
  source.building.tower = PointTowerLimits{};
  error.clear();
  refused_by_name(params_from_schema(source, p, error), error);
  PointTowerLimits limits = first_limits();
  for (std::optional<f32>* field : {&limits.riser_max, &limits.tread_min, &limits.flight_width})
    field->reset();
  source.building.tower = limits;
  error.clear();
  refused_by_name(params_from_schema(source, p, error), error);
  source.building.tower.reset();
  // A weight too light to come to any share is still a weight.
  for (DistrictStyle& s : source.styles) {
    for (ArchetypeWeight& w : s.archetypes)
      w.weight = w.archetype == Archetype::PointTower ? 1.0e-9f : w.weight;
  }
  error.clear();
  refused_by_name(params_from_schema(source, p, error), error);
  // With the limits it is taken, and gets no lots.
  CHECK(towers_of(plan_of(source)).empty());
}

TEST_CASE("city point tower: england alone sizes no stair, so its weight is refused by name") {
  IslandParams source = weighted_params_source(k_golden_seed, 900.0f);
  source.building.tower_example = "england";
  Params p;
  std::string error;
  refused_by_name(params_from_schema(source, p, error), error);
  // With a stair of the island's own beside the name it is taken, with the example's walk.
  source.building.tower = stair_only();
  REQUIRE_MESSAGE(params_from_schema(source, p, error), error);
  CHECK(p.rules.tower.travel_max_cm == 3000);
  CHECK(p.rules.tower.riser_max == 1800);
}

// Fails when a name that is no example's is taken, or refused without saying which there are.
TEST_CASE("city point tower: an example that is not one is refused by name") {
  for (const char* name : {"nowhere", "", "England"}) {
    IslandParams source = default_island_params();  // with no weight to use it, too
    source.building.tower_example = name;
    Params p;
    std::string error;
    CHECK(!params_from_schema(source, p, error));
    CHECK_MESSAGE(error.find("tower_example") != std::string::npos, error);
    CHECK_MESSAGE(error.find("'" + std::string(name) + "'") != std::string::npos, error);
    for (const char* known : point_tower_examples())
      CHECK_MESSAGE(error.find(known) != std::string::npos, error);
    MESSAGE(error);
  }
}

// Fails when a field given beside an example's name does not take the place of the example's, when
// it disturbs another, or when a field added to the limits is left out of the joining: each field
// the schema has is given in turn.
TEST_CASE("city point tower: a limit given beside an example takes its place, field by field") {
  const JsonValue base = schema::to_json(example("new_york_city"));
  u32 fields = 0;
  for (const auto [name, unset] : base.as_object()) {
    ++fields;
    JsonValue one = JsonValue::object();
    one.set(name, JsonValue(u64{2}));
    PointTowerLimits given;
    schema::ReadContext ctx;
    REQUIRE(schema::from_json(given, one, ctx));
    BuildingRules rules = default_building_rules();
    rules.tower = given;
    rules.tower_example = "new_york_city";
    std::string error;
    REQUIRE_MESSAGE(fill_tower_limits(rules, error), error);
    REQUIRE(rules.tower.has_value());
    const JsonValue got = schema::to_json(*rules.tower);
    for (const auto [other, value] : got.as_object()) {
      f64 number = 0.0;
      if (other == name) {
        CHECK_MESSAGE((value.get_f64(number) && number == 2.0), other);
      } else {
        CHECK_MESSAGE(value == *base.find(other), other);
      }
    }
  }
  CHECK(fields >= 14);
}

TEST_CASE("city point tower: a plan is refused when its limits were taken away after conversion") {
  Params p = weighted_params(k_golden_seed, 900.0f);
  Plan plan;
  std::string error;
  p.rules.tower.tread_min = 0;
  CHECK(!generate_plan(p, plan, error));
  CHECK_MESSAGE(error.find("tread_min") != std::string::npos, error);
  CHECK_MESSAGE(error.find("riser_max") == std::string::npos, error);
  p.rules.tower = TowerLimits{};
  error.clear();
  refused_by_name(generate_plan(p, plan, error), error);
  CHECK(plan.lots.empty());
}

// A parameter file that weighs the archetype and picks nothing is refused whole, and so is a plan
// file whose parameters do, which is how a scene and the world come by a plan.
TEST_CASE("city point tower: a parameter file or a plan file that weighs one is refused by name") {
  const engine::test::TempDir tmp("city_point_tower_params");
  const std::string path = tmp.file("params.json");
  std::string error;
  REQUIRE(write_params_file(path, weighted_params_source(k_golden_seed, 900.0f), &error));
  Params p;
  refused_by_name(read_params_file(path, p, error), error);
  CHECK_MESSAGE(error.find("params.json") != std::string::npos, error);

  PlanFile file;
  plan_to_schema(make_plan(engine::city::test::make_params(k_golden_seed, 900.0f)), file);
  Plan back;
  error.clear();
  REQUIRE_MESSAGE(plan_from_schema(file, back, error), error);
  file.params = weighted_params_source(k_golden_seed, 900.0f);
  refused_by_name(plan_from_schema(file, back, error), error);
}

// Fails when the default weight, which is none, starts to need limits, or when limits with no
// weight to use them change a lot.
TEST_CASE("city point tower: at the default weight limits are not asked for and change nothing") {
  IslandParams source = default_island_params();
  Params bare, given;
  std::string error;
  REQUIRE_MESSAGE(params_from_schema(source, bare, error), error);
  source.building.tower_example = "new_york_city";
  REQUIRE_MESSAGE(params_from_schema(source, given, error), error);
  CHECK(given.rules.tower != TowerLimits{});
  // Two islands, so two keys and two hashes; one town, record for record and building for building.
  const Plan without = make_plan(bare);
  const Plan with = make_plan(given);
  CHECK(without.key != with.key);
  CHECK(records_of(without) == records_of(with));
  // The street graph is made again from the streets and is not in the file.
  CHECK(without.nodes.size() == with.nodes.size());
  CHECK(without.segments.size() == with.segments.size());
  Vector<u32> lots;
  for (u32 l = 0; l < without.lots.size(); l += 16) {
    if (without.lots[l].use != LotUse::Park) lots.push_back(l);
  }
  const std::span<const u32> sample(lots.data(), lots.size());
  Vector<Building> plain, limited;
  REQUIRE_MESSAGE(generate_buildings(without, sample, Stage::Rooms, nullptr, plain, &error), error);
  REQUIRE_MESSAGE(generate_buildings(with, sample, Stage::Rooms, nullptr, limited, &error), error);
  CHECK(!plain.empty());
  CHECK(fold(plain) == fold(limited));
  // An entry of zero is no weight.
  IslandParams zero = weighted_params_source(k_golden_seed, 900.0f);
  for (DistrictStyle& s : zero.styles) {
    for (ArchetypeWeight& w : s.archetypes)
      w.weight = w.archetype == Archetype::PointTower ? 0.0f : w.weight;
  }
  CHECK_MESSAGE(params_from_schema(zero, bare, error), error);
}

// Fails when a plan made with limits does not come back from its file as it was, towers and all, or
// when it would be cached under the key of the same island without them.
TEST_CASE("city point tower: a plan made with limits is written and read back whole") {
  const engine::test::TempDir tmp("city_point_tower_plan");
  std::string error;
  IslandParams named = weighted_params_source(k_golden_seed, 2000.0f);
  named.building.tower_example = "new_york_city";
  Params by_name;
  REQUIRE(write_params_file(tmp.file("params.json"), named, &error));
  REQUIRE_MESSAGE(read_params_file(tmp.file("params.json"), by_name, error), error);
  const Plan picked = make_plan(by_name);
  for (const Plan* plan : {&weighted_plan(), &picked}) {
    const std::string path = tmp.file(plan == &picked ? "picked.json" : "given.json");
    REQUIRE_MESSAGE(write_plan_file(path, *plan, &error), error);
    Plan back;
    REQUIRE_MESSAGE(read_plan_file(path, back, error), error);
    CHECK(back.key == plan->key);
    CHECK(hash_plan(back) == hash_plan(*plan));
    CHECK(back.params.rules.tower == plan->params.rules.tower);
    const Vector<Building> made = towers_on(back);
    CHECK(!made.empty());
    CHECK(fold(made) == fold(towers_on(*plan)));
    IslandParams bare = plan->params.source;
    bare.building.tower.reset();
    bare.building.tower_example.reset();
    CHECK(plan->key != plan_key(bare));
  }
  CHECK(picked.key != weighted_plan().key);
}

// Fails when a figure between two units is taken to the looser one, or when a figure that is a
// whole number of units loses one to the width of an f32.
TEST_CASE("city point tower: a limit between two units goes to the stricter") {
  PointTowerLimits l = first_limits();
  l.short_side_max = 30.486f;  // maxima go down
  l.side_ratio_max = 1.30006f;
  l.travel_max = 29.999f;
  l.riser_max = 0.17788f;
  l.side_clearance = 6.092f;  // minima go up
  l.tread_min = 0.27941f;
  l.flight_width = 1.11761f;
  TowerLimits t = converted(l);
  CHECK(t.short_side_max_cm == 3048);
  CHECK(t.side_ratio_max == 13000);
  CHECK(t.travel_max_cm == 2999);
  CHECK(t.riser_max == 1778);
  CHECK(t.side_clearance_cm == 610);
  CHECK(t.tread_min == 2795);
  CHECK(t.flight_width == 11177);
  t = converted(example("new_york_city"));
  CHECK(t.storey_area_max_cm2 == 9'290'304);
  CHECK(t.short_side_max_cm == 3048);
  CHECK(t.long_side_max_cm == 3962);
  CHECK(t.side_clearance_cm == 610);
  CHECK(t.coverage_max == 6500);
  CHECK(t.tall_coverage_max == 5000);
  CHECK(t.tall_height_cm == 9144);
  CHECK(t.riser_max == 1778);
  CHECK(t.tread_min == 2794);
  CHECK(t.flight_width == 11176);
  CHECK(t.dwelling_depth_max_cm == 914);
}

// Fails when an example gains or loses a figure that changes what it builds, when a building can be
// made under rules that size no stair, or when a set that is out of range or half given is taken.
// New York's town is held to the first limits' record for record, beside its own hash.
// The new_york_city example's stair and its cars a hoistway are the Building Code's by clause and
// have not been compared with its publisher's page yet, so what is pinned for it is what those
// figures build and no statement that they are right.
TEST_CASE("city point tower: each named example builds its own") {
  MESSAGE(
      "WAITING, not yet compared with the publisher's page: new_york_city's riser, tread and "
      "flight (BC 1011.5.2, 1011.2, 1011.6) and its cars a hoistway (BC 3002.2)");
  const IslandParams source = weighted_params_source(k_golden_seed, 2000.0f);
  std::string error;
  // A lot that names the archetype under rules that size no stair fails, with the reason.
  Plan bare = default_plan();
  REQUIRE(!towers().empty());
  bare.lots[towers()[0].lot].archetype = Archetype::PointTower;
  Building b;
  Grammar grammar(bare);
  CHECK(!grammar.generate(towers()[0].lot, Stage::Massing, b, &error));
  CHECK_MESSAGE(error.find("pick no limits") != std::string::npos, error);

  REQUIRE(point_tower_examples().size() == 2);
  // England's document sizes no stair; with one of the island's own it builds towers, and New
  // York's builds the first towers over again.
  PointTowerLimits england_stair = stair_only();
  england_stair.travel_max = example("england").travel_max;
  struct Made {
    const char* what;
    PointTowerLimits limits;
    u64 plan_golden, towers_golden;
  };
  const Made sets[] = {
      {"new_york_city", example("new_york_city"), k_new_york_plan_golden, k_towers_golden},
      {"england and a stair", england_stair, k_england_plan_golden, k_england_towers_golden},
  };
  Report report;
  for (const Made& m : sets) {
    const Plan plan = plan_of(source, m.limits);
    const Vector<Building> made = towers_on(plan);
    REQUIRE(!made.empty());
    i64 least = i64{1} << 40, most = 0;
    f64 ratio = 0.0;
    u32 low = 1000, high = 0;
    for (const Building& t : made) {
      report.clear();
      validate_building(plan, t, report);
      CHECK_MESSAGE(report.passed(), std::string(m.what)
                                         << " lot " << t.lot_id << ": " << rules_of(report));
      const i64 w = t.footprint.width(), d = t.footprint.depth();
      least = std::min(least, w * d);
      most = std::max(most, w * d);
      ratio = std::max(ratio, f64(std::max(w, d)) / f64(std::min(w, d)));
      low = std::min(low, t.floors.size());
      high = std::max(high, t.floors.size());
    }
    const u64 plan_hash = hash_plan(plan);
    const u64 towers_hash = fold(made);
    MESSAGE(std::string(m.what) << ": " << made.size() << " towers, plates " << least / 10000
                                << " to " << most / 10000 << " m2, sides to " << ratio << " : 1, "
                                << low << " to " << high << " floors; plan " << hex(plan_hash)
                                << ", towers " << hex(towers_hash));
    CHECK_MESSAGE(plan_hash == m.plan_golden, std::string(m.what) << ": " << hex(plan_hash));
    CHECK_MESSAGE(towers_hash == m.towers_golden, std::string(m.what) << ": " << hex(towers_hash));
  }

  CHECK(records_of(plan_of(source, example("new_york_city"))) == records_of(weighted_plan()));
  CHECK(records_of(plan_of(source, england_stair)) != records_of(weighted_plan()));

  PointTowerLimits kept;
  CHECK(!point_tower_example("nowhere", kept));
  TowerLimits t;
  for (const auto spoil : {+[](PointTowerLimits& x) { x.coverage_max = 1.5f; },
                           +[](PointTowerLimits& x) { x.storey_area_max = -1.0f; },
                           +[](PointTowerLimits& x) { x.travel_max = std::nanf(""); },
                           +[](PointTowerLimits& x) { x.cars_per_hoistway = 0; },
                           +[](PointTowerLimits& x) { x.tall_height.reset(); },
                           +[](PointTowerLimits& x) { x.tread_min.reset(); }}) {
    PointTowerLimits bad = first_limits();
    spoil(bad);
    error.clear();
    CHECK(!convert_tower_limits(bad, t, error));
    CHECK(!error.empty());
  }
}

// Fails when a legal rule that a point tower cannot be built under deals one all the same, or when
// a finer module takes the lobby under its least width.
TEST_CASE(
    "city point tower: a corridor with no room for a door deals none, and a 1 m module fits") {
  IslandParams source = weighted_params_source(k_golden_seed, 2000.0f);
  source.building.corridor_width = 1.18f;  // a door of 0.9 m and 0.15 m each side is 1.2
  PlanStats st;
  plan_stats(plan_of(source), st);
  CHECK(st.lots_by_archetype[k_point] == 0);
  CHECK(st.lots_by_archetype[static_cast<u32>(Archetype::ApartmentTower)] > 0);

  source.building.corridor_width = 1.2f;
  source.building.module = 1.0f;
  const Plan fine = plan_of(source);
  const Vector<u32> lots = towers_of(fine);
  REQUIRE(!lots.empty());
  Grammar grammar(fine);
  Building b;
  Report report;
  std::string error;
  for (const u32 lot : lots) {
    REQUIRE_MESSAGE(grammar.generate(lot, Stage::Rooms, b, &error), error);
    report.clear();
    validate_building(fine, b, report);
    CHECK_MESSAGE(report.passed(), "lot " << b.lot_id << ": " << rules_of(report));
  }
  MESSAGE(lots.size() << " towers at a 1.2 m corridor and a 1 m module");
}

// Fails when two spaces overlap or leave a gap, when a floor above the first differs from it, or
// when a stage is not a prefix of the next.
TEST_CASE("city point tower: the floors tile the plate and repeat, and the stages are prefixes") {
  REQUIRE(!towers().empty());
  for (const Building& b : towers()) {
    CHECK(b.footprint.x0 >= 0);
    for (u32 f = 0; f < b.floors.size(); ++f) {
      const Floor& fl = b.floors[f];
      i64 area = 0;
      u32 overlaps = 0;
      for (u32 s = fl.first_space; s < fl.first_space + fl.space_count; ++s) {
        const Rect& q = b.spaces[s].rect;
        CHECK(q.width() > 0);
        CHECK(q.depth() > 0);
        area += q.area();
        for (u32 t = s + 1; f < 2 && t < fl.first_space + fl.space_count; ++t) {
          const Rect& o = b.spaces[t].rect;
          overlaps += q.x0 < o.x1 && o.x0 < q.x1 && q.z0 < o.z1 && o.z0 < q.z1 ? 1u : 0u;
        }
      }
      CHECK_MESSAGE(area == b.footprint.area(), "lot " << b.lot_id << " floor " << f);
      CHECK_MESSAGE(overlaps == 0, "lot " << b.lot_id << " floor " << f);
      if (f < 2) continue;
      const Floor& first = b.floors[1];
      REQUIRE(fl.space_count == first.space_count);
      u32 moved = 0;
      for (u32 s = 0; s < fl.space_count; ++s) {
        const Space& x = b.spaces[first.first_space + s];
        const Space& y = b.spaces[fl.first_space + s];
        moved += x.rect == y.rect && x.kind == y.kind ? 0u : 1u;
      }
      CHECK_MESSAGE(moved == 0, "lot " << b.lot_id << " floor " << f);
    }
    Grammar grammar(weighted_plan());
    Building massing, floors;
    std::string error;
    REQUIRE_MESSAGE(grammar.generate(b.lot, Stage::Massing, massing, &error), error);
    REQUIRE_MESSAGE(grammar.generate(b.lot, Stage::Floors, floors, &error), error);
    CHECK(massing.footprint == b.footprint);
    CHECK(massing.height_cm() == b.height_cm());
    CHECK(massing.floors.size() == b.floors.size());
    REQUIRE(floors.units.size() == b.units.size());
    for (u32 u = 0; u < b.units.size(); ++u)
      CHECK(floors.units[u].rect == b.units[u].rect);
    REQUIRE(floors.cores.size() == b.cores.size());
    CHECK(floors.occupancy.residents == b.occupancy.residents);
    CHECK(b.occupancy.dwellings == b.units.size());
  }
}

// Fails when a thread count, a toolchain or a change to the grammar moves a weighted town or a
// tower. The numbers are the same draws and integers as every other archetype's.
TEST_CASE("city point tower: a weighted town is the committed one, on any pool") {
  const Params p = weighted_params(k_golden_seed, 2000.0f);
  const u64 plan_hash = hash_plan(weighted_plan());
  const u64 towers_hash = fold(towers());
  const Vector<u32> lots = towers_of(weighted_plan());
  REQUIRE(!lots.empty());
  for (const u32 workers : {1u, 5u}) {
    jobs::JobSystem js(jobs::JobSystemConfig{
        .performance_workers = workers, .efficiency_workers = 1, .pin_threads = false});
    Plan plan;
    std::string error;
    REQUIRE_MESSAGE(generate_plan(p, plan, error, &js), error);
    CHECK(hash_plan(plan) == plan_hash);
    Vector<Building> made;
    REQUIRE_MESSAGE(generate_buildings(plan, std::span<const u32>(lots.data(), lots.size()),
                                       Stage::Rooms, &js, made, &error),
                    error);
    CHECK(fold(made) == towers_hash);
  }
  MESSAGE("weighted plan " << hex(plan_hash) << ", " << lots.size() << " towers "
                           << hex(towers_hash));
  CHECK_MESSAGE(plan_hash == k_weighted_plan_golden, "this build's is " << hex(plan_hash));
  CHECK_MESSAGE(towers_hash == k_towers_golden, "this build's is " << hex(towers_hash));
}
