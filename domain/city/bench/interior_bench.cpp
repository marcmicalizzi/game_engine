// What a floor's rooms cost to make alone, beside `city.building/2`, which makes every floor of a
// building; and what an update of the interior cells costs when nothing moves, which is what a
// frame pays for having them (docs/subsystems/city.md, "Interior cells"; P30).
#include <domain/city/city.h>
#include <foundation/bench/bench.h>

#include <algorithm>
#include <span>
#include <string>

using namespace engine;
using namespace engine::city;

namespace {

// Kept apart from city_bench.cpp's own: the default island at the golden seed.
const Plan& interior_plan() {
  static const Plan plan = [] {
    IslandParams source = default_island_params();
    source.seed = 2026;
    Params params;
    Plan out;
    std::string error;
    (void)params_from_schema(source, params, error);
    (void)generate_plan(params, out, error);
    return out;
  }();
  return plan;
}

// The shells of the plan's apartment towers, in the plan's order.
const Vector<Building>& tower_shells() {
  static const Vector<Building> shells = [] {
    const Plan& plan = interior_plan();
    Vector<u32> lots;
    for (u32 l = 0; l < plan.lots.size(); ++l) {
      if (plan.lots[l].use != LotUse::Park && plan.lots[l].archetype == Archetype::ApartmentTower)
        lots.push_back(l);
    }
    Vector<Building> out;
    std::string error;
    (void)generate_buildings(plan, std::span<const u32>(lots.data(), lots.size()), Stage::Floors,
                             nullptr, out, &error);
    return out;
  }();
  return shells;
}

}  // namespace

// One floor of an apartment tower, cycling through the towers and up each: what one cell of a job
// costs, its proxies and its kept description with it.
ENGINE_BENCH(city_interior_floor, "city.interiors.floor") {
  const Vector<Building>& shells = tower_shells();
  Grammar grammar(interior_plan());
  Building scratch;
  FloorRooms made;
  std::string error;
  u32 tower = 0;
  u32 floor = 0;
  u64 walls = 0;
  while (state.keep_running()) {
    (void)make_cell(grammar, shells[tower], floor, FloorState::Proxy, FloorState::Built, scratch,
                    made, &error);
    walls += scratch.walls.size();
    bench::keep(made.inside.data());
    if (++floor >= shells[tower].floors.size()) {
      floor = 0;
      tower = tower + 1 == shells.size() ? 0 : tower + 1;
    }
  }
  bench::keep(walls);
  state.set_items(1);
}

// An update over this many towers with an observer in the first of them, every cell already where
// the policy wants it. The items are the cells walked.
ENGINE_BENCH_ARGS(city_interior_update, "city.interiors.update", 1, 16) {
  const Vector<Building>& shells = tower_shells();
  const u32 towers = std::min(static_cast<u32>(state.arg()), static_cast<u32>(shells.size()));
  InteriorCells cells(interior_plan(), InteriorParams{});
  std::string error;
  for (u32 t = 0; t < towers; ++t)
    (void)cells.add(Building(shells[t]), 0.0, &error);
  const Rect foot = footprint_on_plan(shells[0]);
  const WorldPos at{static_cast<f64>(foot.x0) / 100.0 + 5.0, 10.0,
                    static_cast<f64>(foot.z0) / 100.0 + 5.0};
  const f32 weight = 1.0f;
  cells.settle(std::span<const WorldPos>(&at, 1), std::span<const f32>(&weight, 1));
  while (state.keep_running())
    cells.update(std::span<const WorldPos>(&at, 1), std::span<const f32>(&weight, 1));
  bench::keep(cells.stats().made);
  state.set_items(cells.stats().cells);
}
