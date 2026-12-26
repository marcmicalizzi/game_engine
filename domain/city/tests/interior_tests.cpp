// Interior cells (docs/subsystems/city.md, "Interior cells"; P30): a floor made alone is that floor
// of the building made whole, in any order; what a cell draws in each state adds up to what the
// building draws today; the default policy on a stair and past a tower; the budget, the jobs, and
// what is left when everything has gone. No device, no world.
#include "city_fixtures.h"

#include <core/hash/hash.h>
#include <core/jobs/job_system.h>
#include <core/memory/memory.h>
#include <domain/city/city.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <limits>
#include <span>
#include <string>
#include <thread>
#include <utility>

using namespace engine;
using namespace engine::city;
using engine::city::test::default_plan;
using engine::city::test::k_golden_seed;
using engine::city::test::k_shipped_archetypes;
using engine::city::test::make_plan;

namespace {

// The default island with the point tower dealt downtown, held to a stair and nothing else. The
// weight is the shipped slab's and the stair's three figures are this file's own.
Plan point_tower_plan() {
  IslandParams source = default_island_params();
  source.seed = k_golden_seed;
  for (DistrictStyle& s : source.styles) {
    if (s.kind != DistrictKind::Downtown) continue;
    ArchetypeWeight w;
    w.archetype = Archetype::PointTower;
    w.weight = 5.0f;
    s.archetypes.push_back(w);
  }
  PointTowerLimits stair;
  stair.riser_max = 0.18f;
  stair.tread_min = 0.28f;
  stair.flight_width = 1.1f;
  source.building.tower = stair;
  Params p;
  std::string error;
  const bool ok = params_from_schema(source, p, error);
  REQUIRE_MESSAGE(ok, error);
  return make_plan(p);
}

Building make(const Plan& plan, u32 lot, Stage stage) {
  Grammar grammar(plan);
  Building b;
  std::string error;
  const bool ok = grammar.generate(lot, stage, b, &error);
  REQUIRE_MESSAGE(ok, error);
  return b;
}

// The lot of an archetype whose building has the most floors, the first of them in the plan's
// order: a tower one climbs a while. `k_no_id` for an archetype the plan has none of.
u32 tallest_of(const Plan& plan, Archetype a) {
  Grammar grammar(plan);
  Building b;
  std::string error;
  u32 best = k_no_id;
  u32 floors = 0;
  for (u32 l = 0; l < plan.lots.size(); ++l) {
    if (plan.lots[l].use == LotUse::Park || plan.lots[l].archetype != a) continue;
    REQUIRE_MESSAGE(grammar.generate(l, Stage::Massing, b, &error), error);
    if (b.floors.size() <= floors) continue;
    floors = b.floors.size();
    best = l;
  }
  return best;
}

u32 tower_lot() {
  static const u32 lot = tallest_of(default_plan(), Archetype::ApartmentTower);
  return lot;
}

// The order the grammar puts a building's openings in: entrances, the doors onto the corridors, the
// doors inside the units, the windows, each of them floor by floor.
u32 opening_phase(const Building& b, const Opening& o) {
  if (o.kind == OpeningKind::Entrance || o.kind == OpeningKind::Loading) return 0;
  if (o.kind == OpeningKind::Window) return 3;
  const Wall& w = b.walls[o.wall];
  const u32 ua = w.a != k_outside ? b.spaces[w.a].unit : k_no_id;
  const u32 ub = w.b != k_outside ? b.spaces[w.b].unit : k_no_id;
  return ua == ub && ua != k_no_id ? 2 : 1;
}

// A whole building out of its floors, renumbered: what the grammar would have written.
Building assemble(const Building& shell, const Vector<Building>& floors) {
  Building b = shell;
  b.stage = Stage::Rooms;
  b.spaces.clear();
  b.units.clear();
  b.walls.clear();
  b.openings.clear();
  b.zones.clear();
  b.links.clear();
  for (u32 f = 0; f < floors.size(); ++f) {
    const Building& one = floors[f];
    const u32 s0 = b.spaces.size();
    const u32 u0 = b.units.size();
    const u32 w0 = b.walls.size();
    for (Space s : one.spaces) {
      if (s.unit != k_no_id) s.unit += u0;
      b.spaces.push_back(s);
    }
    for (Unit u : one.units) {
      if (u.space_count > 0) {
        u.first_space += s0;
        u.entry += s0;
      }
      b.units.push_back(u);
    }
    for (Wall w : one.walls) {
      if (w.a != k_outside) w.a += s0;
      if (w.b != k_outside) w.b += s0;
      b.walls.push_back(w);
    }
    for (Zone z : one.zones) {
      z.space += s0;
      b.zones.push_back(z);
    }
    b.floors[f].first_space = s0;
    b.floors[f].space_count = one.spaces.size();
    b.floors[f].first_wall = w0;
    b.floors[f].wall_count = one.walls.size();
  }
  for (u32 phase = 0; phase < 4; ++phase) {
    for (u32 f = 0; f < floors.size(); ++f) {
      for (Opening o : floors[f].openings) {
        if (opening_phase(floors[f], o) != phase) continue;
        o.wall += b.floors[f].first_wall;
        b.openings.push_back(o);
      }
    }
  }
  // A link joins two of the shell's own spaces, which come first on their floors.
  const auto moved = [&](u32 s) {
    const u32 f = shell.spaces[s].floor;
    return b.floors[f].first_space + (s - shell.floors[f].first_space);
  };
  for (const Link& l : shell.links)
    b.links.push_back(Link{moved(l.below), moved(l.above)});
  return b;
}

u64 sorted_hash(Vector<Proxy> proxies) {
  sort_proxies(proxies);
  return hash_proxies(proxies);
}

// A shell held by cells of its own, and an observer beside it or on one of its floors.
struct Stand {
  const Plan& plan = default_plan();
  Building shell;
  u32 lot_id = 0;
  Rect foot;

  explicit Stand(u32 lot) : shell(make(default_plan(), lot, Stage::Floors)) {
    lot_id = shell.lot_id;
    foot = footprint_on_plan(shell);
  }
  void add_to(InteriorCells& cells) const {
    std::string error;
    REQUIRE_MESSAGE(cells.add(Building(shell), 0.0, &error), error);
  }
  f64 elevation(u32 floor) const {
    return static_cast<f64>(shell.floors[floor].elevation_cm) / 100.0;
  }
  // At the footprint's centre, `up` metres above a floor.
  WorldPos on(u32 floor, f64 up) const {
    return WorldPos{static_cast<f64>(i64{foot.x0} + foot.x1) / 200.0, elevation(floor) + up,
                    static_cast<f64>(i64{foot.z0} + foot.z1) / 200.0};
  }
};

constexpr f64 k_eye = 1.6;

struct One {
  WorldPos position;
  f32 weight = 1.0f;
  std::span<const WorldPos> positions() const { return {&position, 1}; }
  std::span<const f32> weights() const { return {&weight, 1}; }
};

void settle_at(InteriorCells& cells, const WorldPos& at) {
  const One o{at, 1.0f};
  cells.settle(o.positions(), o.weights());
}
void update_at(InteriorCells& cells, const WorldPos& at) {
  const One o{at, 1.0f};
  cells.update(o.positions(), o.weights());
}

constexpr WorldPos k_far_away{1.0e6, 0.0, 1.0e6};

// Every cell's state and what it draws, as one number.
u64 hash_cells(const InteriorCells& cells, std::span<const u32> lot_ids) {
  u64 h = 0;
  for (const u32 id : lot_ids) {
    Vector<Proxy> proxies;
    REQUIRE(cells.append_proxies(id, proxies));
    h = hash_combine(h, hash_proxies(proxies));
    for (u32 c = 0; cells.cell(id, c) != nullptr; ++c) {
      h = hash_combine(h, static_cast<u64>(cells.cell(id, c)->state));
      const FloorRooms* rooms = cells.rooms(id, c);
      h = hash_combine(h, rooms->rooms != nullptr ? hash_building(*rooms->rooms) : u64{0});
    }
  }
  return h;
}

}  // namespace

TEST_CASE("city interior: floors made one at a time in any order are the building made whole") {
  const auto hold = [](const Plan& plan, Archetype archetype) {
    const u32 lot = tallest_of(plan, archetype);
    REQUIRE_MESSAGE(lot != k_no_id, std::string(archetype_name(archetype)));
    const Building whole = make(plan, lot, Stage::Rooms);
    const Building shell = make(plan, lot, Stage::Floors);
    const u32 n = shell.floors.size();
    REQUIRE(cell_count(shell) == n);
    Grammar grammar(plan);
    std::string error;
    // Up, down, and every third floor three times over, through one reused building.
    for (u32 order = 0; order < 3; ++order) {
      Vector<Building> floors(n);
      Building scratch;
      u32 made = 0;
      const auto one = [&](u32 f) {
        REQUIRE_MESSAGE(grammar.generate_floor(shell, f, scratch, &error), error);
        floors[f] = scratch;
        ++made;
      };
      if (order == 0) {
        for (u32 f = 0; f < n; ++f)
          one(f);
      } else if (order == 1) {
        for (u32 f = n; f-- > 0;)
          one(f);
      } else {
        for (u32 first = 0; first < 3; ++first) {
          for (u32 f = first; f < n; f += 3)
            one(f);
        }
      }
      REQUIRE(made == n);
      for (u32 f = 0; f < n; ++f) {
        const Building& b = floors[f];
        CHECK(b.spaces.size() == whole.floors[f].space_count);
        CHECK(b.walls.size() == whole.floors[f].wall_count);
        for (const Space& s : b.spaces)
          CHECK(s.floor == f);
      }
      CHECK_MESSAGE(hash_building(assemble(shell, floors)) == hash_building(whole),
                    std::string(archetype_name(archetype)) << ", order " << order);
    }
  };
  u32 split = 0;
  for (u32 a = 0; a < k_shipped_archetypes; ++a) {
    if (!splits_by_floor(static_cast<Archetype>(a))) continue;
    hold(default_plan(), static_cast<Archetype>(a));
    ++split;
  }
  CHECK(split >= 4);
  // No shipped district deals a point tower, so its floors are asked of a town that does: a ring of
  // corridor, and dwellings down its sides whose rooms are laid with x and z exchanged.
  REQUIRE(splits_by_floor(Archetype::PointTower));
  hold(point_tower_plan(), Archetype::PointTower);
}

TEST_CASE("city interior: a floor that cannot be made alone is refused with a sentence") {
  const Plan& plan = default_plan();
  Grammar grammar(plan);
  Building out;
  const auto refused = [&](const Building& shell, u32 floor) {
    std::string error;
    const bool made = grammar.generate_floor(shell, floor, out, &error);
    CHECK_FALSE(made);
    CHECK_FALSE(error.empty());
  };
  const Building shell = make(plan, tower_lot(), Stage::Floors);
  refused(shell, shell.floors.size());
  refused(make(plan, tower_lot(), Stage::Rooms), 0);
  refused(make(plan, tower_lot(), Stage::Massing), 0);
  const u32 house = tallest_of(plan, Archetype::DetachedHouse);
  REQUIRE(house != k_no_id);
  refused(make(plan, house, Stage::Floors), 0);
}

// The counts the page's arithmetic is about, printed for the tallest apartment tower of the default
// island: what a building made whole holds, and how many of them are one floor's.
TEST_CASE("city interior: what a tower holds, and what one of its floors does") {
  const Plan& plan = default_plan();
  const Building b = make(plan, tower_lot(), Stage::Rooms);
  const Building shell = make(plan, tower_lot(), Stage::Floors);
  const u32 n = b.floors.size();
  u32 most_walls = 0;
  for (const Floor& f : b.floors) {
    // Euler's formula on a floor tiled by rectangles: three walls a space and one, less one for
    // every point where four meet.
    CHECK(f.wall_count <= 3 * f.space_count + 1);
    most_walls = std::max(most_walls, f.wall_count);
  }
  u32 windows = 0;
  for (const Opening& o : b.openings)
    windows += o.kind == OpeningKind::Window ? 1u : 0u;
  Vector<Proxy> at_rooms, at_floors;
  append_building_proxies(plan, b, Stage::Rooms, at_rooms);
  append_building_proxies(plan, shell, Stage::Floors, at_floors);
  CHECK(at_rooms.size() == n + 1 + b.cores.size() + b.walls.size() + windows);
  CHECK(at_floors.size() <= 9 * n + 1 + b.cores.size());
  MESSAGE("lot " << b.lot_id << ": " << n << " floors, " << b.units.size() << " units, "
                 << b.spaces.size() << " spaces, " << b.walls.size() << " walls (at most "
                 << most_walls << " a floor), " << b.openings.size() << " openings (" << windows
                 << " windows), " << b.zones.size() << " zones, " << b.cores.size() << " cores; "
                 << at_rooms.size() << " proxies at the rooms stage, " << at_floors.size()
                 << " at the floors stage");
}

TEST_CASE("city interior: the cells' proxies add up to what the building draws today") {
  const auto hold = [](const Plan& plan, Archetype archetype) {
    Grammar grammar(plan);
    std::string error;
    const u32 lot = tallest_of(plan, archetype);
    REQUIRE_MESSAGE(lot != k_no_id, std::string(archetype_name(archetype)));
    const std::string name(archetype_name(archetype));
    const Building shell = make(plan, lot, Stage::Floors);
    const Building whole = make(plan, lot, Stage::Rooms);
    const u32 n = cell_count(shell);
    CHECK(n == (splits_by_floor(archetype) ? shell.floors.size() : 1u));

    Vector<Proxy> bands, built, today_floors, today_rooms;
    append_frame_proxies(shell, bands);
    append_frame_proxies(shell, built);
    append_building_proxies(plan, shell, Stage::Floors, today_floors);
    append_building_proxies(plan, whole, Stage::Rooms, today_rooms);
    const Rect foot = footprint_on_plan(shell);
    Building scratch;
    for (u32 c = 0; c < n; ++c) {
      FloorRooms outside, both, inside;
      REQUIRE_MESSAGE(make_cell(grammar, shell, c, FloorState::Proxy, FloorState::Planned, scratch,
                                outside, &error),
                      error);
      REQUIRE_MESSAGE(make_cell(grammar, shell, c, FloorState::Proxy, FloorState::Built, scratch,
                                both, &error),
                      error);
      REQUIRE_MESSAGE(make_cell(grammar, shell, c, FloorState::Planned, FloorState::Built, scratch,
                                inside, &error),
                      error);
      // The street sees the same boxes in the same order whether the rooms are made or not, and
      // only a cell with rooms holds any of them.
      CHECK(!outside.outside.empty());
      CHECK(hash_proxies(outside.outside) == hash_proxies(both.outside));
      CHECK(outside.inside.empty());
      CHECK(outside.rooms.get() == nullptr);
      CHECK(inside.outside.empty());
      CHECK(hash_proxies(inside.inside) == hash_proxies(both.inside));
      REQUIRE(both.rooms.get() != nullptr);
      REQUIRE(inside.rooms.get() != nullptr);
      CHECK(hash_building(*both.rooms) == hash_building(*inside.rooms));
      if (!splits_by_floor(archetype))
        CHECK(hash_building(*both.rooms) == hash_building(whole));
      for (const Proxy& p : both.inside) {
        const bool within = p.x >= foot.x0 && p.x <= foot.x1 && p.z >= foot.z0 && p.z <= foot.z1;
        CHECK(within);
        CHECK(p.mesh == ProxyMesh::interior_wall);
      }
      append_cell_proxies(plan, shell, c, FloorState::Proxy, both, bands);
      append_cell_proxies(plan, shell, c, FloorState::Built, both, built);
    }
    CHECK(bands.size() == today_floors.size());
    CHECK_MESSAGE(sorted_hash(bands) == sorted_hash(today_floors), name);
    CHECK(built.size() == today_rooms.size());
    CHECK_MESSAGE(sorted_hash(built) == sorted_hash(today_rooms), name);
  };
  for (u32 a = 0; a < k_shipped_archetypes; ++a)
    hold(default_plan(), static_cast<Archetype>(a));
  hold(point_tower_plan(), Archetype::PointTower);
}

TEST_CASE("city interior: a walk up a tower makes the floors ahead and lets the floors behind go") {
  const Stand tower(tower_lot());
  const u32 n = tower.shell.floors.size();
  REQUIRE_MESSAGE(n >= 10, "the tallest tower of the default island has " << n << " floors");
  // Two storeys either way, so a tower of ten floors is never all rooms.
  InteriorParams params;
  params.built_m = 6.0f;
  InteriorCells cells(tower.plan, params);
  tower.add_to(cells);
  const f64 top = tower.elevation(n - 1) + k_eye;
  u32 most = 0;
  for (f64 y = k_eye; y <= top; y += 0.25) {
    WorldPos at = tower.on(0, 0.0);
    at.y = y;
    settle_at(cells, at);
    // The floor stood on has its rooms, and the floors with rooms are one run about it.
    u32 runs = 0;
    bool before = false;
    bool own = false;
    for (u32 c = 0; c < n; ++c) {
      const bool built = cells.cell(tower.lot_id, c)->state == FloorState::Built;
      if (built && !before) ++runs;
      before = built;
      const f64 y0 = tower.elevation(c);
      const f64 y1 = y0 + static_cast<f64>(tower.shell.floors[c].height_cm) / 100.0;
      if (y >= y0 && y < y1) own = built;
    }
    CHECK(own);
    CHECK(runs == 1);
    most = std::max(most, cells.stats().built);
  }
  CHECK(most < n);
  CHECK(cells.stats().refused == 0);
  // Up through each floor's own distances once: a floor changes state four times at the most.
  for (u32 c = 0; c < n; ++c)
    CHECK(cells.cell(tower.lot_id, c)->version <= 4);

  // Swaying on a landing moves nothing: the band is wider than the sway.
  const u32 middle = n / 2;
  settle_at(cells, tower.on(middle, k_eye - 0.3));
  settle_at(cells, tower.on(middle, k_eye + 0.3));
  settle_at(cells, tower.on(middle, k_eye - 0.3));
  const u64 made = cells.stats().made;
  const u64 dropped = cells.stats().dropped;
  for (u32 k = 0; k < 40; ++k)
    settle_at(cells, tower.on(middle, k_eye + (k % 2 == 0 ? 0.3 : -0.3)));
  CHECK(cells.stats().made == made);
  CHECK(cells.stats().dropped == dropped);
  MESSAGE(n << " floors, at most " << most << " with rooms at once; " << made << " made and "
            << dropped << " let go on the way up");
}

TEST_CASE("city interior: flying past a tower makes no rooms, and leaves nothing behind") {
  const Stand tower(tower_lot());
  const InteriorParams params;
  InteriorCells cells(tower.plan, params);
  tower.add_to(cells);
  const f64 beside = static_cast<f64>(tower.foot.z1) / 100.0 + 20.0;
  WorldPos at = tower.on(static_cast<u32>(tower.shell.floors.size()) / 2, k_eye);
  const f64 middle = at.x;
  at.z = beside;
  u32 most_planned = 0;
  for (f64 x = -250.0; x <= 250.0; x += 2.0) {
    at.x = middle + x;
    update_at(cells, at);
    CHECK(cells.stats().built == 0);
    most_planned = std::max(most_planned, cells.stats().planned);
  }
  CHECK(most_planned > 0);
  settle_at(cells, at);
  CHECK(cells.stats().planned == 0);
  CHECK(cells.held_bytes() == 0);
  CHECK(cells.stats().made == cells.stats().dropped);
}

TEST_CASE("city interior: the policy is the caller's to choose, and an observer's weight counts") {
  const Stand tower(tower_lot());
  const u32 n = tower.shell.floors.size();
  // One that wants a single floor, whoever stands where: a lift's, or a window's.
  struct Lift {
    u32 floor = 0;
    u32 asked = 0;
  } lift{n - 1, 0};
  const FloorPolicy policy{
      [](void* context, const FloorQuery& query, std::span<FloorWant> out) noexcept {
        Lift& l = *static_cast<Lift*>(context);
        ++l.asked;
        (void)query;
        for (usize c = 0; c < out.size(); ++c)
          out[c].state = c == l.floor ? FloorState::Built : FloorState::Proxy;
      },
      &lift};
  {
    InteriorCells cells(tower.plan, InteriorParams{}, policy);
    tower.add_to(cells);
    settle_at(cells, tower.on(0, k_eye));
    CHECK(lift.asked > 0);
    CHECK(cells.stats().built == 1);
    CHECK(cells.stats().planned == 0);
    CHECK(cells.cell(tower.lot_id, n - 1)->state == FloorState::Built);
  }
  // The default: twice the weight is half the distance, and one that counts for nothing, or stands
  // nowhere, brings nothing in.
  WorldPos at = tower.on(0, k_eye);
  at.z = static_cast<f64>(tower.foot.z1) / 100.0 + 20.0;
  const auto built_with = [&](f32 weight, const WorldPos& where) {
    InteriorCells cells(tower.plan, InteriorParams{});
    tower.add_to(cells);
    const One o{where, weight};
    cells.settle(o.positions(), o.weights());
    return cells.stats().built + cells.stats().planned * 1000;
  };
  CHECK(built_with(1.0f, at) % 1000 == 0);
  CHECK(built_with(2.0f, at) % 1000 > 0);
  CHECK(built_with(0.0f, at) == 0);
  CHECK(built_with(-1.0f, at) == 0);
  at.y = std::numeric_limits<f64>::quiet_NaN();
  CHECK(built_with(1.0f, at) == 0);
}

TEST_CASE("city interior: a floor refused for the budget is counted, planned, and not traded for") {
  const Stand tower(tower_lot());
  const u32 n = tower.shell.floors.size();
  REQUIRE(n >= 6);
  // Halfway up a floor, the one above is as far as the one below.
  const u32 middle = n / 2;
  const f64 half = static_cast<f64>(tower.shell.floors[middle].height_cm) / 200.0;
  InteriorParams params;
  params.max_built = 0;
  u32 wanted = 0;
  {
    InteriorCells cells(tower.plan, params);
    tower.add_to(cells);
    settle_at(cells, tower.on(middle, half));
    wanted = cells.stats().built;
    CHECK(cells.stats().refused == 0);
  }
  REQUIRE(wanted > 2);
  params.max_built = 2;
  InteriorCells cells(tower.plan, params);
  tower.add_to(cells);
  settle_at(cells, tower.on(middle, half));
  CHECK(cells.stats().built == 2);
  CHECK(cells.stats().refused == wanted - 2);
  CHECK(cells.cell(tower.lot_id, middle)->state == FloorState::Built);
  // The refused keep their windows.
  CHECK(cells.stats().planned >= wanted - 2);
  // The floor above and the one below are as good as each other, and whichever has the place keeps
  // it while the observer sways between them.
  const u64 made = cells.stats().made;
  for (u32 k = 0; k < 20; ++k)
    settle_at(cells, tower.on(middle, half + (k % 2 == 0 ? 0.05 : -0.05)));
  CHECK(cells.stats().made == made);
  CHECK(cells.stats().built == 2);
}

TEST_CASE("city interior: cells made by jobs are the cells made in place, whatever the order") {
  const Plan& plan = default_plan();
  Vector<u32> lots;
  choose_yield_lots(plan, 12, lots);
  REQUIRE(lots.size() >= 4);
  Vector<u32> ids;
  for (const u32 l : lots)
    ids.push_back(plan.lots[l].id);
  const Stand tower(tower_lot());
  // Wide enough that several buildings have some cells of each kind.
  InteriorParams params;
  params.built_m = 400.0f;
  params.planned_m = 1200.0f;
  params.max_built = 40;
  params.floors_per_job = 5;
  const WorldPos at = tower.on(0, k_eye);
  std::string error;

  InteriorCells here(plan, params);
  for (const u32 l : lots)
    REQUIRE_MESSAGE(here.add(make(plan, l, Stage::Floors), 0.0, &error), error);
  settle_at(here, at);
  const u64 expected = hash_cells(here, std::span<const u32>(ids.data(), ids.size()));

  jobs::JobSystem js(jobs::JobSystemConfig{
      .performance_workers = 1, .efficiency_workers = 2, .pin_threads = false});
  InteriorCells there(plan, params, {}, &js);
  for (u32 k = lots.size(); k-- > 0;)
    REQUIRE_MESSAGE(there.add(make(plan, lots[k], Stage::Floors), 0.0, &error), error);
  settle_at(there, at);
  CHECK(hash_cells(there, std::span<const u32>(ids.data(), ids.size())) == expected);
  CHECK(there.stats().built == here.stats().built);
  CHECK(there.stats().refused == here.stats().refused);

  // A building handed in twice, or at another stage, is refused.
  CHECK_FALSE(there.add(make(plan, lots[0], Stage::Floors), 0.0, &error));
  CHECK_FALSE(error.empty());
  InteriorCells empty(plan, params);
  CHECK_FALSE(empty.add(make(plan, lots[0], Stage::Rooms), 0.0, &error));
}

TEST_CASE("city interior: a floor being made when its observer or its building goes is let go") {
  const Stand tower(tower_lot());
  jobs::JobSystem js(jobs::JobSystemConfig{
      .performance_workers = 1, .efficiency_workers = 1, .pin_threads = false});
  const InteriorParams params;
  // The only worker is held, so the job is certainly in flight while the test changes its mind.
  std::atomic<bool> hold{true};
  jobs::Counter held;
  const auto block = [&] {
    hold.store(true);
    held.add(1);
    js.schedule(jobs::Pool::Efficiency, jobs::Job{[](void* p) {
                                                    auto* flag = static_cast<std::atomic<bool>*>(p);
                                                    while (flag->load())
                                                      std::this_thread::yield();
                                                  },
                                                  &hold, &held});
  };

  InteriorCells cells(tower.plan, params, {}, &js);
  tower.add_to(cells);
  block();
  update_at(cells, tower.on(0, k_eye));
  CHECK(cells.stats().jobs == 1);
  update_at(cells, k_far_away);
  CHECK(cells.stats().waited == 1);
  CHECK(cells.stats().built == 0);
  hold.store(false);
  js.wait(held);
  settle_at(cells, k_far_away);
  CHECK(cells.stats().discarded > 0);
  CHECK(cells.stats().built == 0);
  CHECK(cells.stats().planned == 0);
  CHECK(cells.held_bytes() == 0);

  // The building itself goes while its floors are being made.
  const u64 discarded = cells.stats().discarded;
  block();
  update_at(cells, tower.on(0, k_eye));
  REQUIRE(cells.remove(tower.lot_id));
  CHECK_FALSE(cells.remove(tower.lot_id));
  CHECK(cells.shell(tower.lot_id) == nullptr);
  hold.store(false);
  js.wait(held);
  settle_at(cells, tower.on(0, k_eye));
  CHECK(cells.stats().discarded > discarded);
  CHECK(cells.stats().buildings == 0);

  // And the whole object goes with a job in flight: the destructor waits for it.
  block();
  {
    InteriorCells brief(tower.plan, params, {}, &js);
    tower.add_to(brief);
    update_at(brief, tower.on(0, k_eye));
    hold.store(false);
  }
  js.wait(held);
}

TEST_CASE("city interior: an update that moves nothing allocates nothing, and all of it is freed") {
  const Stand tower(tower_lot());
  jobs::JobSystem js(jobs::JobSystemConfig{
      .performance_workers = 1, .efficiency_workers = 1, .pin_threads = false});
  const auto life = [&](jobs::JobSystem* jobs) {
    const InteriorParams params;
    InteriorCells cells(tower.plan, params, {}, jobs);
    tower.add_to(cells);
    settle_at(cells, tower.on(2, k_eye));
    CHECK(cells.stats().built > 0);
    CHECK(cells.held_bytes() > 0);
    const u64 before = mem::allocations_on_thread();
    const u64 made = cells.stats().made;
    for (u32 k = 0; k < 100; ++k)
      update_at(cells, tower.on(2, k_eye + (k % 2 == 0 ? 0.05 : 0.0)));
    CHECK(mem::allocations_on_thread() == before);
    CHECK(cells.stats().made == made);
    // Nor, on this thread, do updates that move floors by jobs once the lists have grown: what a
    // job made is swapped in, and what is let go is the next job's to free.
    if (jobs != nullptr) {
      const auto climb = [&] {
        for (u32 f = 0; f < tower.shell.floors.size(); ++f)
          settle_at(cells, tower.on(f, k_eye));
      };
      climb();
      const u64 grown = mem::allocations_on_thread();
      const u64 moved = cells.stats().made;
      climb();
      CHECK(mem::allocations_on_thread() == grown);
      CHECK(cells.stats().made > moved);
    }
    // Everything let go leaves the cells holding nothing, and the building with them.
    settle_at(cells, k_far_away);
    CHECK(cells.held_bytes() == 0);
    REQUIRE(cells.remove(tower.lot_id));
    settle_at(cells, k_far_away);
    CHECK(cells.stats().cells == 0);
  };
  // Once first, for whatever a first use keeps for good (the log's, the job system's).
  life(nullptr);
  life(&js);
  const u64 before = mem::total_stats().bytes_current;
  life(nullptr);
  CHECK(mem::total_stats().bytes_current == before);
  life(&js);
  CHECK(mem::total_stats().bytes_current == before);
}

TEST_CASE("city interior: the tunables' defaults are the parameters'") {
  InteriorParams read;
  read.built_m = 0.0f;
  read.max_built = 1;
  interior_tunables(read);
  const InteriorParams params;
  CHECK(read.built_m == params.built_m);
  CHECK(read.planned_m == params.planned_m);
  CHECK(read.hysteresis == params.hysteresis);
  CHECK(read.max_built == params.max_built);
  CHECK(read.floors_per_job == params.floors_per_job);
  for (const FloorState s : {FloorState::Proxy, FloorState::Planned, FloorState::Built})
    CHECK(std::string(floor_state_name(s)) != "unknown");
}
