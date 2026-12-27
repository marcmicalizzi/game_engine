// What a check costs over a square scatter (docs/subsystems/placement_check.md, "Performance
// notes"): the sort along one axis brings some sqrt(N) / 2 pairs together a box, so ten times the
// boxes is about 32 times the pairs. The ground is flat and no navigation mesh is asked, which
// leaves the boxes' own arithmetic and the sweep. Two rows more have one box among them that is a
// million times too large, in its footprint or on every axis, and needs access: what a record gone
// wrong costs.
#include <core/containers/vector.h>
#include <core/ids/id128.h>
#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/placement_check/placement_check.h>
#include <foundation/bench/bench.h>

#include <span>

using namespace engine;

namespace {

// A deterministic, cheap hash: the same scatter every run.
// lowbias32 (Chris Wellons, hash-prospector, The Unlicense): the credit is at `hex_hash` in
// domain/gfx/shaders/hex_lattice.slang.
// engine-credit: hash-prospector
u32 mix(u32 x) noexcept {
  x ^= x >> 16;
  x *= 0x7feb352du;
  x ^= x >> 15;
  x *= 0x846ca68bu;
  x ^= x >> 16;
  return x;
}

// Up to 0.4 m either way.
f64 jitter(u32 seed) noexcept { return static_cast<f64>(mix(seed) % 801u) * 0.001 - 0.4; }

// Boxes a metre across standing on the ground, one to a cell of a square grid two metres apart and
// moved within it. No two touch, so there is nothing to report and the time is the search's.
Vector<placement_check::PlacedBox> square_scatter(u32 count) {
  u32 side = 1;
  while (static_cast<u64>(side) * side < count)
    ++side;
  Vector<placement_check::PlacedBox> boxes;
  boxes.reserve(count);
  for (u32 n = 0; n < count; ++n) {
    placement_check::PlacedBox box;
    box.id = Id128::from_parts(1, n + 1u);
    box.box = Aabb3{Vec3(-0.5f, 0.0f, -0.5f), Vec3(0.5f, 1.0f, 0.5f)};
    box.position = WorldPos{2.0 * static_cast<f64>(n / side) + jitter(2u * n), 0.0,
                            2.0 * static_cast<f64>(n % side) + jitter(2u * n + 1u)};
    boxes.push_back(box);
  }
  return boxes;
}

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

// The scatter with its middle box scaled by `scale`, which needs access.
void check_one_misscaled(bench::State& state, Vec3 scale) {
  const u32 count = bench::smoke_mode() ? 100u : static_cast<u32>(state.arg());
  Vector<placement_check::PlacedBox> boxes = square_scatter(count);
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

}  // namespace

ENGINE_BENCH_ARGS(square_scatter_check, "placement_check.square_scatter", 10000, 100000) {
  const u32 count = bench::smoke_mode() ? 100u : static_cast<u32>(state.arg());
  const Vector<placement_check::PlacedBox> boxes = square_scatter(count);
  const std::span<const placement_check::PlacedBox> all(boxes.data(), boxes.size());
  while (state.keep_running()) {
    const placement_check::CheckReport report = placement_check::check(
        all, placement_check::CheckConfig{}, placement_check::CheckGround{}, nullptr);
    bench::keep(report.pairs_swept);
    bench::keep(report.findings.size());
  }
  state.set_items(count);
}

// Beside the plain rows and not in them, so that the plain figures stay the sweep's alone and the
// difference is what the one box costs: a pair with every other box, and no more points on the
// navigation mesh than `max_access_points`, where a 1.2 m step along its sides would be 3,333,336.
ENGINE_BENCH_ARGS(square_scatter_one_misscaled_check,
                  "placement_check.square_scatter_one_misscaled", 100000) {
  check_one_misscaled(state, Vec3(1.0e6f, 1.0f, 1.0e6f));
}

// On every axis, its middle is 500 km above the others'. The pairs are the row's above, because the
// sweep's axis is chosen by the middle half of the boxes; chosen by all of them it would be the
// upright one, and the pairs five thousand million.
ENGINE_BENCH_ARGS(square_scatter_one_misscaled_all_axes_check,
                  "placement_check.square_scatter_one_misscaled_all_axes", 100000) {
  check_one_misscaled(state, Vec3(1.0e6f, 1.0e6f, 1.0e6f));
}
