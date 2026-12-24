// A point tower's limits as data (docs/subsystems/city.md, "The point tower's limits"): the
// conversion of the authored set, and the named examples an island's parameters may pick. Every
// figure below is cited by clause in docs/experiments/point-tower-grounding.md, which also says
// which of them have been compared with their publisher's page.
#include "grid.h"

#include <domain/city/params.h>

#include <cmath>
#include <iterator>

namespace engine::city {

namespace {

constexpr const char* k_examples[] = {"new_york_city", "england"};

// The city's Zoning Resolution (ZR) and Building Code (BC) and the state's Multiple Dwelling Law
// (MDL), which hold there together.
PointTowerLimits new_york_city() {
  PointTowerLimits l;
  l.storey_area_max = 929.0304f;  // 10,000 sq ft: ZR 62-343(d)(2)(i), 117-344(a), 87-323(c)
  l.short_side_max = 30.48f;      // 100 ft, the side that faces a shoreline: ZR 62-343(d)(1)
  l.long_side_max = 39.624f;      // 130 ft, the other frontages: ZR 62-343(d)(1)
  l.side_clearance = 6.096f;      // half of the 40 ft between two buildings: ZR 23-371(c)(2)
  l.coverage_max = 0.65f;         // ZR 23-435
  l.tall_coverage_max = 0.50f;    // ZR 23-435
  l.tall_height = 91.44f;         // 300 ft: ZR 23-435
  l.dwelling_depth_max = 9.144f;  // 30 ft: MDL 30(3)
  // WAITING: none of these four has been compared with its publisher's page.
  l.riser_max = 0.1778f;     // 7 in: BC 1011.5.2, not yet compared
  l.tread_min = 0.2794f;     // 11 in: BC 1011.5.2, not yet compared
  l.flight_width = 1.1176f;  // 44 in: BC 1011.2 and 1011.6, not yet compared
  l.cars_per_hoistway = 4;   // BC 3002.2, not yet compared
  return l;
}

// Approved Document B volume 1. It sizes no stair, so by itself it builds no point tower.
PointTowerLimits england() {
  PointTowerLimits l;
  l.travel_max = 30.0f;  // escape in more than one direction: 3.36, Table 3.1
  return l;
}

}  // namespace

std::span<const char* const> point_tower_examples() noexcept { return k_examples; }

bool point_tower_example(std::string_view name, PointTowerLimits& out) {
  if (name == k_examples[0]) {
    out = new_york_city();
  } else if (name == k_examples[1]) {
    out = england();
  } else {
    return false;
  }
  return true;
}

bool fill_tower_limits(BuildingRules& rules, std::string& error) {
  if (!rules.tower_example) return true;
  PointTowerLimits whole;
  if (!point_tower_example(*rules.tower_example, whole)) {
    error = "building.tower_example is '" + *rules.tower_example + "', not one of ";
    for (usize i = 0; i < std::size(k_examples); ++i)
      error += std::string(i == 0 ? "" : ", ") + k_examples[i];
    return false;
  }
  if (rules.tower) {
    const PointTowerLimits& given = *rules.tower;
    auto over = [&](auto PointTowerLimits::*field) {
      if (given.*field) whole.*field = given.*field;
    };
    over(&PointTowerLimits::storey_area_max);
    over(&PointTowerLimits::short_side_max);
    over(&PointTowerLimits::long_side_max);
    over(&PointTowerLimits::side_ratio_max);
    over(&PointTowerLimits::side_clearance);
    over(&PointTowerLimits::coverage_max);
    over(&PointTowerLimits::tall_coverage_max);
    over(&PointTowerLimits::tall_height);
    over(&PointTowerLimits::travel_max);
    over(&PointTowerLimits::riser_max);
    over(&PointTowerLimits::tread_min);
    over(&PointTowerLimits::flight_width);
    over(&PointTowerLimits::dwelling_depth_max);
    over(&PointTowerLimits::cars_per_hoistway);
  }
  rules.tower = whole;
  return true;
}

bool convert_tower_limits(const PointTowerLimits& source, TowerLimits& out, std::string& error) {
  TowerLimits to;
  // One field: nothing when it is left out, else inside its range (a NaN is in none). A figure
  // between two units goes to the stricter, a maximum down and a minimum up; one that is a whole
  // number of units, as nearly as an f32 can say it, is that number.
  enum class Limit : u8 { Most, Least };
  auto take = [&](const std::optional<f32>& v, f64 low, f64 high, f64 scale, auto& field,
                  const char* name, Limit limit = Limit::Most) {
    if (!v) return true;
    const f64 x = static_cast<f64>(*v);
    if (!(x >= low && x <= high)) {
      error = std::string("point tower limits: ") + name + " is out of range";
      return false;
    }
    f64 units = std::round(x * scale);
    if (static_cast<f32>(units / scale) != *v)
      units = limit == Limit::Most ? std::floor(x * scale) : std::ceil(x * scale);
    field = static_cast<std::remove_reference_t<decltype(field)>>(units);
    return true;
  };
  constexpr f64 k_longest = static_cast<f64>(grid::k_max_length_m);
  constexpr f64 k_largest = static_cast<f64>(grid::k_max_area_m2);
  const bool ok =
      take(source.storey_area_max, 1.0, k_largest, 1.0e4, to.storey_area_max_cm2,
           "storey_area_max") &&
      take(source.short_side_max, 1.0, k_longest, 100.0, to.short_side_max_cm, "short_side_max") &&
      take(source.long_side_max, 1.0, k_longest, 100.0, to.long_side_max_cm, "long_side_max") &&
      take(source.side_ratio_max, 1.0, 1000.0, 1.0e4, to.side_ratio_max, "side_ratio_max") &&
      take(source.side_clearance, 0.01, k_longest, 100.0, to.side_clearance_cm, "side_clearance",
           Limit::Least) &&
      take(source.coverage_max, 0.0001, 1.0, 1.0e4, to.coverage_max, "coverage_max") &&
      take(source.tall_coverage_max, 0.0001, 1.0, 1.0e4, to.tall_coverage_max,
           "tall_coverage_max") &&
      take(source.tall_height, 1.0, k_longest, 100.0, to.tall_height_cm, "tall_height") &&
      take(source.travel_max, 1.0, k_longest, 100.0, to.travel_max_cm, "travel_max") &&
      take(source.riser_max, 0.05, 1.0, 1.0e4, to.riser_max, "riser_max") &&
      take(source.tread_min, 0.05, 2.0, 1.0e4, to.tread_min, "tread_min", Limit::Least) &&
      take(source.flight_width, 0.3, 10.0, 1.0e4, to.flight_width, "flight_width", Limit::Least) &&
      take(source.dwelling_depth_max, 1.0, k_longest, 100.0, to.dwelling_depth_max_cm,
           "dwelling_depth_max");
  if (!ok) return false;
  if (source.cars_per_hoistway) {
    if (*source.cars_per_hoistway == 0) {
      error = "point tower limits: cars_per_hoistway is zero";
      return false;
    }
    to.cars_per_hoistway = *source.cars_per_hoistway;
  }
  if (source.tall_coverage_max.has_value() != source.tall_height.has_value()) {
    error = "point tower limits: tall_coverage_max and tall_height go together";
    return false;
  }
  if (source.riser_max.has_value() != source.tread_min.has_value() ||
      source.riser_max.has_value() != source.flight_width.has_value()) {
    error = "point tower limits: riser_max, tread_min and flight_width go together";
    return false;
  }
  out = to;
  return true;
}

bool check_tower_limits(const Params& params, std::string& error) {
  constexpr usize k_tower = static_cast<usize>(Archetype::PointTower);
  const char* district = nullptr;
  for (const Style& s : params.styles) {
    if (district == nullptr && s.archetype_q[k_tower] > 0) district = district_kind_name(s.kind);
  }
  // The authored weight too: one so light that its share comes to nothing is refused the same.
  for (const DistrictStyle& s : params.source.styles) {
    for (const ArchetypeWeight& w : s.archetypes) {
      if (district == nullptr && w.archetype == Archetype::PointTower && w.weight > 0.0f)
        district = district_kind_name(s.kind);
    }
  }
  if (district == nullptr) return true;
  const TowerLimits& t = params.rules.tower;
  std::string missing;
  auto need = [&](i32 value, const char* name) {
    if (value > 0) return;
    if (!missing.empty()) missing += ", ";
    missing += name;
  };
  need(t.riser_max, "riser_max");
  need(t.tread_min, "tread_min");
  need(t.flight_width, "flight_width");
  if (missing.empty()) return true;
  error = std::string("styles[") + district + "]: archetypes gives PointTower a weight, and the " +
          "limits its stair is drawn from are missing from building.tower: " + missing;
  return false;
}

}  // namespace engine::city
