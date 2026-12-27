// The reach the long bench steps (roadmap W435; docs/experiments/water-step-on-the-card.md, "A
// river's worth of tiles"): that it holds the share it is named for, that it is one
// body with its tributary in it and lies in every tile, and that its water stays between its banks.
// No device: the bench's own times are its output, and what they are times of is held here.
#include "winding_reach.h"

#include <domain/water_state/water_state.h>
#include <systems/water_live/tiles.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

using namespace engine;
using water_live::TiledArea;
using water_live::TileWake;
using water_live_test::winding_domain;
using water_live_test::winding_reach;
using water_live_test::WindingReach;

namespace {

// The wet cells reached from `from` through the four sides of each.
std::vector<char> flood(const WindingReach& r, usize from) {
  const u32 nx = r.config.nx;
  const u32 ny = r.config.ny;
  std::vector<char> seen(r.h.size(), 0);
  std::vector<usize> open;
  const auto visit = [&](usize i) {
    if (!(r.h[i] > 0.0) || seen[i] != 0) return;
    seen[i] = 1;
    open.push_back(i);
  };
  visit(from);
  while (!open.empty()) {
    const usize i = open.back();
    open.pop_back();
    const usize x = i % nx;
    const usize y = i / nx;
    if (x > 0) visit(i - 1);
    if (x + 1 < nx) visit(i + 1);
    if (y > 0) visit(i - nx);
    if (y + 1 < ny) visit(i + nx);
  }
  return seen;
}

}  // namespace

TEST_CASE("water_live: a winding reach is one body of the share asked for, in every tile") {
  for (const u32 tiles : {8u, 64u}) {
    for (const u32 percent : {10u, 25u, 50u, 100u}) {
      CAPTURE(tiles);
      CAPTURE(percent);
      const WindingReach r = winding_reach(tiles, percent);
      const u32 nx = r.config.nx;
      const u32 ny = r.config.ny;
      REQUIRE(usize{nx} * ny == usize{tiles} * water_live::k_tile_cells * water_live::k_tile_cells);

      usize wet = 0;
      std::vector<u32> in_tile(tiles, 0u);
      u32 low_banks = 0;  // dry cells that do not stand well over the water beside them
      for (u32 y = 0; y < ny; ++y) {
        for (u32 x = 0; x < nx; ++x) {
          const usize i = usize{y} * nx + x;
          if (!(r.h[i] > 0.0)) continue;
          ++wet;
          ++in_tile[y / water_live::k_tile_cells * (nx / water_live::k_tile_cells) +
                    x / water_live::k_tile_cells];
          const f64 level = r.bed[i] + r.h[i];
          const auto bank = [&](usize j) {
            if (!(r.h[j] > 0.0) && r.bed[j] < level + 0.9) ++low_banks;
          };
          if (x > 0) bank(i - 1);
          if (x + 1 < nx) bank(i + 1);
          if (y > 0) bank(i - nx);
          if (y + 1 < ny) bank(i + nx);
        }
      }
      CHECK(wet == r.h.size() * percent / 100);
      CHECK(wet == r.wet_cells);
      CHECK(low_banks == 0u);
      CHECK(*std::min_element(in_tile.begin(), in_tile.end()) > 0u);

      // One body: from the main channel's west end the water reaches every wet cell, the
      // tributary's head on the north side among them.
      REQUIRE(r.h[r.inlet] > 0.0);
      const std::vector<char> seen = flood(r, r.inlet);
      CHECK(static_cast<usize>(std::count(seen.begin(), seen.end(), char{1})) == wet);
      CHECK(seen[r.head] != 0);
    }
  }
}

TEST_CASE("water_live: a winding reach's water stays between its banks, every tile awake") {
  // The reference's tiles over the smallest reach at a tenth, a second of it: a bank stands a metre
  // over water that starts at under a metre a second, whose whole head (u^2 / 2g) is centimetres,
  // so no dry cell is wetted; and the shallowest cell holds 15 cm on a fall of 2 in a thousand, so
  // none runs dry in a second. The share the bench names is then the share it steps.
  const WindingReach r = winding_reach(8, 10);
  TiledArea area;
  std::string error;
  REQUIRE_MESSAGE(area.create(winding_domain(r), {}, &error), error);
  REQUIRE(area.tile_count() == 8u);
  for (u32 t = 0; t < area.tile_count(); ++t)
    area.wake(t, TileWake::event);
  REQUIRE(area.awake_count() == 8u);
  u64 steps = 0;
  for (u32 tick = 0; tick < 60; ++tick)
    steps += area.advance(1.0 / 60.0);
  CHECK(steps >= 60u);

  u32 wetted = 0;
  u32 dried = 0;
  f64 changed = 0.0;
  for (u32 y = 0; y < r.config.ny; ++y) {
    for (u32 x = 0; x < r.config.nx; ++x) {
      const f64 was = r.h[usize{y} * r.config.nx + x];
      const f64 is = area.depth(x, y);
      if (is > 0.0 && !(was > 0.0)) ++wetted;
      if (was > 0.0 && !(is > 0.0)) ++dried;
      changed = std::max(changed, std::fabs(is - was));
    }
  }
  CHECK(changed > 0.0);  // it did move
  CHECK(wetted == 0u);
  CHECK(dried == 0u);
}
