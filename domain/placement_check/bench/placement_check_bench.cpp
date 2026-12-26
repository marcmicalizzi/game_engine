// What a check costs (docs/subsystems/placement_check.md, "Performance notes"): over a square
// scatter, over that with one box among them that is a million times too large, in its footprint or
// on every axis, and needs access, as a record gone wrong is, over the three shapes a sort along
// one axis compares every pair of or near it, and over beams woven along all three axes, which make
// the search match along each. The ground is flat and no navigation mesh is asked but for the large
// box, which leaves the boxes' own arithmetic and the search for neighbours. No two boxes touch, so
// there is nothing to report, but for the large box: it holds all the others, and each is a
// finding.
//
// Then that search alone against the sort it took the place of, the same bounds to both: over the
// scatter, which the sort does well, and over the other shapes, at smaller sizes since the sort's
// pairs there grow as the square.
#include "../src/neighbours.h"
#include "../tests/axis_sweep.h"
#include "../tests/neighbour_scenes.h"

#include <core/containers/vector.h>
#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/placement_check/placement_check.h>
#include <foundation/bench/bench.h>

#include <span>

using namespace engine;
namespace scenes = engine::placement_check::scenes;

namespace {

using MakeScene = Vector<placement_check::PlacedBox> (*)(u32 count, u32 seed);

// A mesh with nothing walkable near anything, so that every point is asked for.
bool nowhere_nearest(const void* context, WorldPos at, f64 within_m, WorldPos& out) {
  (void)context;
  (void)at;
  (void)within_m;
  (void)out;
  return false;
}

bool nowhere_connected(const void* context, WorldPos from, WorldPos to) {
  (void)context;
  (void)from;
  (void)to;
  return false;
}

u32 count_of(const bench::State& state) {
  return bench::smoke_mode() ? 100u : static_cast<u32>(state.arg());
}

// The scatter with its middle box scaled by `scale`, which needs access.
void check_one_misscaled(bench::State& state, Vec3 scale) {
  const u32 count = count_of(state);
  Vector<placement_check::PlacedBox> boxes = scenes::square_scatter(count, 0);
  boxes[count / 2u].scale = scale;
  boxes[count / 2u].flags = placement_check::k_needs_access;
  const std::span<const placement_check::PlacedBox> all(boxes.data(), boxes.size());
  placement_check::CheckNav nav;
  nav.nearest = &nowhere_nearest;
  nav.connected = &nowhere_connected;
  nav.walker_width_m = 1.2;
  while (state.keep_running()) {
    const placement_check::CheckReport report = placement_check::check(
        all, placement_check::CheckConfig{}, placement_check::CheckGround{}, &nav);
    bench::keep(report.pairs_swept);
    bench::keep(report.access_widened);
    bench::keep(report.findings.size());
  }
  state.set_items(count);
}

void check_scene(bench::State& state, MakeScene make) {
  const u32 count = count_of(state);
  const Vector<placement_check::PlacedBox> boxes = make(count, 0);
  const std::span<const placement_check::PlacedBox> all(boxes.data(), boxes.size());
  while (state.keep_running()) {
    const placement_check::CheckReport report = placement_check::check(
        all, placement_check::CheckConfig{}, placement_check::CheckGround{}, nullptr);
    bench::keep(report.pairs_swept);
    bench::keep(report.findings.size());
  }
  state.set_items(count);
}

// Both leave the bounds in another order, so each asks a fresh copy, whose time is in both.
void search_scene(bench::State& state, MakeScene make) {
  const u32 count = count_of(state);
  const Vector<placement_check::UprightBounds> bounds =
      scenes::upright_bounds(make(count, 0), placement_check::CheckConfig{}.float_m);
  u64 handed = 0;
  while (state.keep_running()) {
    Vector<placement_check::UprightBounds> copy = bounds;
    const placement_check::NeighbourCost cost = placement_check::meeting_pairs(
        copy.begin(), copy.end(), [&handed](u32 a, u32 b) { handed += a ^ b; });
    bench::keep(cost.swept);
    bench::keep(handed);
  }
  state.set_items(count);
}

void sweep_scene(bench::State& state, MakeScene make) {
  const u32 count = count_of(state);
  const Vector<placement_check::UprightBounds> bounds =
      scenes::upright_bounds(make(count, 0), placement_check::CheckConfig{}.float_m);
  u64 handed = 0;
  while (state.keep_running()) {
    Vector<placement_check::UprightBounds> copy = bounds;
    const placement_check::NeighbourCost cost =
        placement_check::reference::axis_sweep(copy, [&handed](u32 a, u32 b) { handed += a ^ b; });
    bench::keep(cost.swept);
    bench::keep(handed);
  }
  state.set_items(count);
}

}  // namespace

ENGINE_BENCH_ARGS(square_scatter_check, "placement_check.square_scatter", 10000, 100000) {
  check_scene(state, &scenes::square_scatter);
}

// Beside the plain rows and not in them, so that the plain figures stay the scatter's alone and the
// difference is what the one box costs: a pair with every other box, and no more points on the
// navigation mesh than `max_access_points`, where a 1.2 m step along its sides would be 3,333,336.
ENGINE_BENCH_ARGS(square_scatter_one_misscaled_check,
                  "placement_check.square_scatter_one_misscaled", 100000) {
  check_one_misscaled(state, Vec3(1.0e6f, 1.0f, 1.0e6f));
}

ENGINE_BENCH_ARGS(square_scatter_one_misscaled_all_axes_check,
                  "placement_check.square_scatter_one_misscaled_all_axes", 100000) {
  check_one_misscaled(state, Vec3(1.0e6f, 1.0e6f, 1.0e6f));
}

ENGINE_BENCH_ARGS(beams_check, "placement_check.beams", 10000, 100000) {
  check_scene(state, &scenes::beams);
}

ENGINE_BENCH_ARGS(tall_column_check, "placement_check.tall_column", 10000, 100000) {
  check_scene(state, &scenes::tall_column);
}

ENGINE_BENCH_ARGS(crowd_check, "placement_check.crowd", 10000, 100000) {
  check_scene(state, &scenes::crowd);
}

ENGINE_BENCH_ARGS(woven_beams_check, "placement_check.woven_beams", 10000, 100000) {
  check_scene(state, &scenes::woven_beams);
}

// A forest's staging holds some 470,000 placements.
ENGINE_BENCH_ARGS(scatter_search, "placement_check.search.square_scatter", 10000, 100000, 470000) {
  search_scene(state, &scenes::square_scatter);
}

ENGINE_BENCH_ARGS(scatter_sweep, "placement_check.sweep.square_scatter", 10000, 100000, 470000) {
  sweep_scene(state, &scenes::square_scatter);
}

ENGINE_BENCH_ARGS(beams_search, "placement_check.search.beams", 1000, 4000, 16000) {
  search_scene(state, &scenes::beams);
}

ENGINE_BENCH_ARGS(beams_sweep, "placement_check.sweep.beams", 1000, 4000, 16000) {
  sweep_scene(state, &scenes::beams);
}

ENGINE_BENCH_ARGS(tall_column_search, "placement_check.search.tall_column", 1000, 4000, 16000) {
  search_scene(state, &scenes::tall_column);
}

ENGINE_BENCH_ARGS(tall_column_sweep, "placement_check.sweep.tall_column", 1000, 4000, 16000) {
  sweep_scene(state, &scenes::tall_column);
}

ENGINE_BENCH_ARGS(crowd_search, "placement_check.search.crowd", 1000, 4000, 16000) {
  search_scene(state, &scenes::crowd);
}

ENGINE_BENCH_ARGS(crowd_sweep, "placement_check.sweep.crowd", 1000, 4000, 16000) {
  sweep_scene(state, &scenes::crowd);
}

ENGINE_BENCH_ARGS(woven_beams_search, "placement_check.search.woven_beams", 1000, 4000, 16000) {
  search_scene(state, &scenes::woven_beams);
}

ENGINE_BENCH_ARGS(woven_beams_sweep, "placement_check.sweep.woven_beams", 1000, 4000, 16000) {
  sweep_scene(state, &scenes::woven_beams);
}
