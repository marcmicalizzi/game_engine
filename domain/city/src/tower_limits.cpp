// A point tower's limits as data (docs/subsystems/city.md, "The point tower's limits"): the
// conversion of the authored set, and the named examples a caller may pick. Every figure below is
// cited by clause in docs/experiments/point-tower-grounding.md, which also says which of them have
// been compared with their publisher's page.
#include <domain/city/params.h>

#include <cmath>

namespace engine::city {

namespace {

constexpr f32 k_foot = 0.3048f;
constexpr const char* k_examples[] = {"new_york_city", "england"};

// The city's Zoning Resolution (ZR) and Building Code (BC) and the state's Multiple Dwelling Law
// (MDL), which hold there together.
PointTowerLimits new_york_city() {
  PointTowerLimits l;
  l.storey_area_max = 929.0304f;       // 10,000 sq ft: ZR 62-343(d)(2)(i), 117-344(a), 87-323(c)
  l.short_side_max = 100.0f * k_foot;  // the side that faces a shoreline: ZR 62-343(d)(1)
  l.long_side_max = 130.0f * k_foot;   // the other frontages: ZR 62-343(d)(1)
  l.side_clearance = 20.0f * k_foot;   // half of the 40 ft between two buildings: ZR 23-371(c)(2)
  l.coverage_max = 0.65f;              // ZR 23-435
  l.tall_coverage_max = 0.50f;         // ZR 23-435
  l.tall_height = 300.0f * k_foot;     // ZR 23-435
  l.riser_max = 0.1778f;               // 7 in: BC 1011.5.2
  l.tread_min = 0.2794f;               // 11 in: BC 1011.5.2
  l.flight_width = 1.1176f;            // 44 in: BC 1011.2 and 1011.6
  l.dwelling_depth_max = 30.0f * k_foot;  // MDL 30(3)
  l.cars_per_hoistway = 4;                // BC 3002.2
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

bool convert_tower_limits(const PointTowerLimits& source, TowerLimits& out, std::string& error) {
  TowerLimits to;
  // One field: nothing when it is left out, else inside its range (a NaN is in none).
  auto take = [&](const std::optional<f32>& v, f64 low, f64 high, f64 scale, auto& field,
                  const char* name) {
    if (!v) return true;
    const f64 x = static_cast<f64>(*v);
    if (!(x >= low && x <= high)) {
      error = std::string("point tower limits: ") + name + " is out of range";
      return false;
    }
    field = static_cast<std::remove_reference_t<decltype(field)>>(std::llround(x * scale));
    return true;
  };
  constexpr f64 k_longest = 100'000.0;
  const bool ok =
      take(source.storey_area_max, 1.0, 1.0e10, 1.0e4, to.storey_area_max_cm2, "storey_area_max") &&
      take(source.short_side_max, 1.0, k_longest, 100.0, to.short_side_max_cm, "short_side_max") &&
      take(source.long_side_max, 1.0, k_longest, 100.0, to.long_side_max_cm, "long_side_max") &&
      take(source.side_ratio_max, 1.0, 1000.0, 1.0e4, to.side_ratio_max, "side_ratio_max") &&
      take(source.side_clearance, 0.01, k_longest, 100.0, to.side_clearance_cm, "side_clearance") &&
      take(source.coverage_max, 0.0001, 1.0, 1.0e4, to.coverage_max, "coverage_max") &&
      take(source.tall_coverage_max, 0.0001, 1.0, 1.0e4, to.tall_coverage_max,
           "tall_coverage_max") &&
      take(source.tall_height, 1.0, k_longest, 100.0, to.tall_height_cm, "tall_height") &&
      take(source.travel_max, 1.0, k_longest, 100.0, to.travel_max_cm, "travel_max") &&
      take(source.riser_max, 0.05, 1.0, 1.0e4, to.riser_max, "riser_max") &&
      take(source.tread_min, 0.05, 2.0, 1.0e4, to.tread_min, "tread_min") &&
      take(source.flight_width, 0.3, 10.0, 1.0e4, to.flight_width, "flight_width") &&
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

}  // namespace engine::city
