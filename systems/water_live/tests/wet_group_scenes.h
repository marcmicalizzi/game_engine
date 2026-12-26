#pragma once

// The flows the wet workgroups' rule is held over (roadmap W403), once for the cases without a
// device (tests/wet_groups_tests.cpp, on the reference) and once for the card's
// (tests/wet_groups_device_tests.cpp). Cells are 0.5 m, a workgroup 16 of them a side, and every
// step is at most 1/64 s: exact in both precisions, and finite, since a dry grid sets no limit.

#include <domain/water_state/water_state.h>
#include <systems/water_live/wet_groups.h>

#include <array>
#include <vector>

namespace engine::water_live_test {

inline constexpr f64 k_scene_dt = 1.0 / 64.0;

struct WetScene {
  const char* name = "";
  water_state::Config config;
  std::vector<f64> bed, manning, h, hu, hv;
  std::vector<f64> source;  // m/s, given at step `source_from`; empty: none
  u32 source_from = 0;
  bool compensate = false;
  u32 steps = 0;
};

inline WetScene dry_scene(const char* name, u32 nx, u32 ny, u32 steps) {
  WetScene s;
  s.name = name;
  s.config.nx = nx;
  s.config.ny = ny;
  s.config.cell_m = 0.5;
  s.steps = steps;
  const usize cells = usize{nx} * ny;
  s.bed.assign(cells, 0.0);
  s.manning.assign(cells, 0.03);
  s.h.assign(cells, 0.0);
  s.hu.assign(cells, 0.0);
  s.hv.assign(cells, 0.0);
  return s;
}

inline u32 groups_of(const WetScene& s) {
  return water_live::wet_groups_along(s.config.nx) * water_live::wet_groups_along(s.config.ny);
}

/// A metre of water let go over a dry floor: 20 of 80 columns, so workgroup columns 0 and 1 of 5.
inline WetScene dam_break() {
  WetScene s = dry_scene("dam break", 80, 48, 120);
  for (u32 y = 0; y < 48; ++y)
    for (u32 x = 0; x < 20; ++x)
      s.h[usize{y} * 80 + x] = 1.0;
  return s;
}

/// Rain that starts at step 5 on ground that has never been wet: a patch inside workgroup (1, 0) of
/// a rough bed whose sides do not end on a workgroup (70 by 37 cells: 5 by 3 workgroups).
inline WetScene rain_on_dry() {
  WetScene s = dry_scene("rain on dry ground", 70, 37, 48);
  for (u32 y = 0; y < 37; ++y)
    for (u32 x = 0; x < 70; ++x)
      s.bed[usize{y} * 70 + x] = 0.01 * static_cast<f64>((x * 7 + y * 13) % 11) + 0.004 * x;
  s.source.assign(s.h.size(), 0.0);
  for (u32 y = 4; y < 12; ++y)
    for (u32 x = 18; x < 28; ++x)
      s.source[usize{y} * 70 + x] = 1e-3;
  s.source_from = 5;
  s.compensate = true;
  return s;
}

/// A spring in the last column of workgroup (1, 1), over a floor that falls to the east.
inline WetScene spring() {
  WetScene s = dry_scene("spring", 64, 48, 64);
  for (u32 y = 0; y < 48; ++y)
    for (u32 x = 0; x < 64; ++x)
      s.bed[usize{y} * 64 + x] = 0.02 * static_cast<f64>(63 - x);
  s.source.assign(s.h.size(), 0.0);
  s.source[usize{20} * 64 + 31] = 0.05;
  s.compensate = true;
  return s;
}

/// A centimetre of water on a flat floor that takes 2 cm/s everywhere: dry in about half a second,
/// and the run is two seconds long.
inline WetScene draining() {
  WetScene s = dry_scene("a body that drains to nothing", 48, 48, 128);
  for (u32 y = 10; y < 30; ++y)
    for (u32 x = 10; x < 30; ++x)
      s.h[usize{y} * 48 + x] = 0.01;
  s.source.assign(s.h.size(), -0.02);
  return s;
}

/// One cell of water in the corner of workgroup (0, 0): in one step it is in the workgroups to the
/// east and to the north, and not in the one across the corner.
inline WetScene crossing() {
  WetScene s = dry_scene("water across a workgroup's edge in one step", 48, 48, 40);
  s.h[usize{15} * 48 + 15] = 1.0;
  return s;
}

inline std::array<WetScene, 5> wet_scenes() {
  return {dam_break(), rain_on_dry(), spring(), draining(), crossing()};
}

}  // namespace engine::water_live_test
