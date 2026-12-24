#pragma once

// What the resolve's cases on a basin share (resolve_class_water_tests.cpp,
// resolve_class_under_water_tests.cpp, resolve_sweep_water_tests.cpp): the basin, a tunable set for
// a scope, and two captures compared. Three files and not one because each compiles its own forms
// of the traced water resolve on a card that has not met them, and a file is what a part of the
// suite is dealt (T454; docs/ci/what-to-run.md, "Parts dealt by cost").

#include <core/base/types.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>

#include <doctest/doctest.h>

#include <cstdlib>
#include <string>

namespace engine::resolve_water_test {

// The shore test's basin (shore_scene_tests.cpp): a smooth bowl 4 m deep in a plain, filled to
// 1.5 m below the plain, with a wet band a metre high round the waterline.
inline constexpr const char* k_basin = R"({
  "format": "engine.scene.v1",
  "name": "resolve-class-water-test",
  "terrain": {"size": 129, "extent": 64, "seed": 2, "dune_height": 0,
              "basins": [{"center": [0, 0], "radius": 14, "depth": 4}]},
  "water": [{"name": "basin", "level_m": -1.5,
             "shape": {"fill": {"seed": [0, 0, 0], "max_extent_m": 30}},
             "wind_follow": false, "wave_amplitude_m": 0.03, "wave_length_m": 1.5,
             "wet_m": 1.0, "foam_m": 0}]
})";

struct ScopedTunable {
  tunables::Tunable* tunable = nullptr;
  std::string previous;
  ScopedTunable(const char* name, const char* value) {
    tunable = tunables::find(name);
    REQUIRE_MESSAGE(tunable != nullptr, name);
    tunable->append_value(previous);
    REQUIRE(tunable->set_from_text(value));
  }
  void set(const char* value) { REQUIRE(tunable->set_from_text(value)); }
  ~ScopedTunable() {
    if (tunable != nullptr) (void)tunable->set_from_text(previous);
  }
};

struct Apart {
  u32 pixels = 0;
  i32 worst = 0;
};

inline Apart apart(const renderer::CapturedFrame& a, const renderer::CapturedFrame& b) {
  Apart out;
  for (u32 p = 0; p * 4 + 3 < a.color.size(); ++p) {
    i32 worst = 0;
    for (u32 c = 0; c < 4; ++c) {
      const i32 d =
          std::abs(static_cast<i32>(a.color[p * 4 + c]) - static_cast<i32>(b.color[p * 4 + c]));
      worst = d > worst ? d : worst;
    }
    out.pixels += worst != 0 ? 1u : 0u;
    out.worst = worst > out.worst ? worst : out.worst;
  }
  return out;
}

}  // namespace engine::resolve_water_test
