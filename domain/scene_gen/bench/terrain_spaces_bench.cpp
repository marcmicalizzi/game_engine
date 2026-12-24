// What asking whether a point is in a declared space costs (terrain_spaces.h; docs/subsystems/
// terrain.md, "Spaces under the ground"; W323): over a set with none, which is what every scene
// that declares no space pays, and over a hundred, ten thousand and a hundred thousand rooms laid
// on a square grid as cellars are under a town — a city's count, which the bins are for. Items are
// points, half of them at a room's height and half on the street.
#include <domain/scene_gen/terrain_spaces.h>
#include <foundation/bench/bench.h>

#include <utility>

using namespace engine;
using namespace engine::scene_gen;

namespace {

constexpr f64 k_pitch_m = 20.0;

// `side` by `side` six-cornered rooms, 12 m across on a 20 m pitch, 3 m high under the street.
TerrainSpaces town(u32 side) {
  Vector<scene::TerrainSpace> list;
  list.reserve(side * side);
  for (u32 j = 0; j < side; ++j) {
    for (u32 i = 0; i < side; ++i) {
      const f64 x = k_pitch_m * static_cast<f64>(i);
      const f64 z = k_pitch_m * static_cast<f64>(j);
      scene::TerrainSpace s;
      s.polygon = {WorldPos{x, 0.0, z},
                   WorldPos{x + 12.0, 0.0, z},
                   WorldPos{x + 12.0, 0.0, z + 5.0},
                   WorldPos{x + 5.0, 0.0, z + 5.0},
                   WorldPos{x + 5.0, 0.0, z + 12.0},
                   WorldPos{x, 0.0, z + 12.0}};
      s.floor_m = -4.0;
      s.roof_m = -1.0;
      list.push_back(std::move(s));
    }
  }
  TerrainSpaces out;
  (void)out.build({list.data(), list.size()}, {});
  return out;
}

// Built once a size: the harness may call a case more than once.
template <u32 Side>
void run(bench::State& state) {
  static const TerrainSpaces spaces = town(Side);
  constexpr u64 across_mm = u64{Side == 0 ? 100u : Side} * 20000u;
  u64 at = 0;
  state.set_items(1024);
  while (state.keep_running()) {
    u32 inside = 0;
    for (u32 i = 0; i < 1024; ++i) {
      at += 7919u * 1009u;
      const f64 x = static_cast<f64>(at % across_mm) / 1000.0;
      const f64 z = static_cast<f64>((at * 3u) % across_mm) / 1000.0;
      const WorldPos point{x, (i & 1u) != 0 ? -2.5 : 0.0, z};
      // As a reader asks it: `empty()` first.
      if (!spaces.empty() && spaces.contains(point)) ++inside;
    }
    bench::keep(inside);
  }
}

}  // namespace

ENGINE_BENCH(spaces_none, "scene_gen.terrain_spaces.none") { run<0>(state); }
ENGINE_BENCH(spaces_100, "scene_gen.terrain_spaces.100") { run<10>(state); }
ENGINE_BENCH(spaces_10k, "scene_gen.terrain_spaces.10000") { run<100>(state); }
ENGINE_BENCH(spaces_100k, "scene_gen.terrain_spaces.100000") { run<316>(state); }
