// What one sound costs to resolve (docs/subsystems/perception.md, "Performance notes";
// docs/plan/11-performance-principles.md §11.8).
//
//   perception.hearing.budget     one event from the middle of a 12 x 12 tile open field (144
//                                 regions), its budget N metres: the cost follows the regions
//                                 inside the budget. Items are regions settled.
//   perception.hearing.world      the same event with a 150 m budget in worlds of N x N tiles:
//                                 the cost must not follow the world. Items are regions settled.
//   perception.hearing.listeners  one event, N listeners spread over the regions it reaches: the
//                                 per-listener cost. Items are listeners.
//
// One iteration is one `Hearing::resolve`. The worlds are built once, before any timing.

#include "../tests/hearing_test_world.h"

#include <domain/perception/perception.h>
#include <foundation/bench/bench.h>

using namespace engine;
using namespace engine::perception;
using namespace engine::perception::testing;

namespace {

// An open field of `side` x `side` tiles as a region graph; built on first use and kept.
const nav::RegionGraph& field(u32 side) {
  struct Entry {
    u32 side = 0;
    nav::RegionGraph graph;
  };
  static Entry entries[4];
  for (Entry& entry : entries) {
    if (entry.side == side) return entry.graph;
    if (entry.side != 0) continue;
    World world;
    (void)world.build(open_field(side, side), side, side);
    world.apply(entry.graph);
    entry.side = side;
    return entry.graph;
  }
  return entries[0].graph;
}

Vec3 middle(u32 side) {
  const i32 mid = static_cast<i32>(side / 2);
  return tile_centre(mid, mid);
}

SoundSource shot(u32 side, i32 budget_m) {
  SoundSource source;
  source.position = middle(side);
  source.loudness_cdb = 14000;
  source.budget_cm = budget_m * 100;
  return source;
}

// `count` listeners on a seeded scatter within `reach` metres of the field's middle.
Vector<Listener> scatter(const nav::RegionGraph& graph, u32 side, u32 count, f32 reach) {
  Vector<Listener> listeners;
  listeners.reserve(count);
  Lcg lcg{7};
  const Vec3 centre = middle(side);
  for (u32 i = 0; i < count; ++i) {
    const f32 dx = lcg.metres(-reach, reach);  // one draw a statement: argument order is the
    const f32 dz = lcg.metres(-reach, reach);  // compiler's
    const Vec3 at = centre + Vec3(dx, 0.0f, dz);
    listeners.push_back(listener_at(graph, i, at, 3000));
  }
  return listeners;
}

HearingConfig roomy() {
  HearingConfig config;
  config.max_visits = 4096;
  return config;
}

}  // namespace

ENGINE_BENCH_ARGS(hearing_budget, "perception.hearing.budget", 60, 130, 260, 400) {
  const u32 side = 12;
  const nav::RegionGraph& graph = field(side);
  const Vector<Listener> listeners = scatter(graph, side, 64, 300.0f);
  const SoundSource source = shot(side, static_cast<i32>(state.arg()));
  Hearing hearing(roomy());
  Vector<Heard> heard;
  u32 visited = 0;
  while (state.keep_running()) {
    heard.clear();
    const HearingResult result = hearing.resolve(
        graph, source, std::span<const Listener>(listeners.data(), listeners.size()), heard);
    visited = result.visited;
    bench::keep(result.heard);
  }
  state.set_items(visited);
}

ENGINE_BENCH_ARGS(hearing_world, "perception.hearing.world", 4, 8, 12) {
  const u32 side = static_cast<u32>(state.arg());
  const nav::RegionGraph& graph = field(side);
  const Vector<Listener> listeners = scatter(graph, side, 64, 100.0f);
  const SoundSource source = shot(side, 150);
  Hearing hearing(roomy());
  Vector<Heard> heard;
  u32 visited = 0;
  while (state.keep_running()) {
    heard.clear();
    const HearingResult result = hearing.resolve(
        graph, source, std::span<const Listener>(listeners.data(), listeners.size()), heard);
    visited = result.visited;
    bench::keep(result.heard);
  }
  state.set_items(visited);
}

ENGINE_BENCH_ARGS(hearing_listeners, "perception.hearing.listeners", 16, 256, 4096) {
  const u32 side = 8;
  const u32 count = static_cast<u32>(state.arg());
  const nav::RegionGraph& graph = field(side);
  const Vector<Listener> listeners = scatter(graph, side, count, 120.0f);
  const SoundSource source = shot(side, 150);
  Hearing hearing(roomy());
  Vector<Heard> heard;
  while (state.keep_running()) {
    heard.clear();
    const HearingResult result = hearing.resolve(
        graph, source, std::span<const Listener>(listeners.data(), listeners.size()), heard);
    bench::keep(result.heard);
  }
  state.set_items(count);
}
