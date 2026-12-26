// What a turn of the wind costs the frame's thread in a scene with a wind field (wind_places.h;
// docs/subsystems/wind_field.md, "What the readers cost, a frame"; roadmap W231): each swaying
// tree's place sampled again, every tree in one frame or a slice of them.
//
// Rows: `whole` is every tree of the count, what the turning frame pays by default; `slice` is one
// frame of `renderer.wind.trees_a_frame`, the next slice each time round the list. Items are trees.
// The field is a hand-made square of tiles as a city's are (256 m, 4 m cells, two slices), 1 MiB
// each, and the trees stand over all of it in an order that jumps between tiles, so a tree's cells
// are rarely in cache already: a scene whose neighbours in the list are neighbours on the ground
// pays less. The wind turns between two frames, untimed, as a wind that keeps turning does.
#include <core/base/types.h>
#include <core/containers/vector.h>
#include <foundation/bench/bench.h>
#include <systems/renderer/wind_places.h>

#include <algorithm>
#include <cmath>
#include <span>
#include <utility>

using namespace engine;
using namespace engine::renderer;

namespace {

struct Field {
  Vector<gfx::WindFieldTile> tiles;
  Vector<gfx::InstanceDesc> instances;
  Vector<FloraInstance> trees;
  Vector<FloraPlace> out;
};

void make_field(u32 trees, u32 tiles_side, Field& f) {
  constexpr u32 k_cells = 64;
  for (u32 t = 0; t < tiles_side * tiles_side; ++t) {
    gfx::WindFieldTile tile;
    tile.corner_x_mm = i64{t % tiles_side} * 256000;
    tile.corner_z_mm = i64{t / tiles_side} * 256000;
    tile.nx = tile.nz = k_cells;
    tile.cell_m = 4.0f;
    tile.layers_m.push_back(2.0f);
    tile.layers_m.push_back(6.0f);
    tile.cells.resize(2 * k_cells * k_cells * gfx::k_wind_place_sectors);
    for (u32 c = 0; c < tile.cells.size(); ++c)
      tile.cells[c].along = static_cast<i8>(8 + static_cast<i32>(c * 7u % 57u));
    tile.blend_m.resize(k_cells * k_cells, u8{12});
    f.tiles.push_back(std::move(tile));
  }
  const u32 side_m = tiles_side * 256u;
  for (u32 i = 0; i < trees; ++i) {
    gfx::InstanceDesc d;
    d.rows[0].w = static_cast<f32>(i * 7919u % side_m) + 0.5f;
    d.rows[2].w = static_cast<f32>(i * 104729u % side_m) + 0.25f;
    f.instances.push_back(d);
    FloraInstance tree;
    tree.instance = i;
    f.trees.push_back(tree);
  }
  f.out.resize(trees, FloraPlace{});
}

// `a_frame` 0: every tree a frame.
void run(bench::State& state, u32 trees, u32 tiles_side, u32 a_frame) {
  if (bench::smoke_mode()) {
    trees = std::min(trees, 256u);
    tiles_side = 1;
    a_frame = std::min(a_frame, 64u);
  }
  Field f;
  make_field(trees, tiles_side, f);
  const Vec4 bounds[1] = {Vec4{0.0f, 5.0f, 0.0f, 6.0f}};  // the crown's middle, between the slices
  const gfx::WindFieldView view{
      std::span<const gfx::WindFieldTile>(f.tiles.data(), f.tiles.size())};
  const u32 count = a_frame == 0 ? trees : a_frame;
  u32 at = 0;
  f64 angle = 0.0;
  while (state.keep_running()) {
    state.pause_timing();
    angle += 0.0175;  // a degree
    const Vec2 to{static_cast<f32>(std::cos(angle)), static_cast<f32>(std::sin(angle))};
    const u32 begin = at + count <= trees ? at : 0u;
    at = begin + count;
    state.resume_timing();
    const f32 most = sample_tree_range(
        view, to, std::span<const FloraInstance>(f.trees.data(), f.trees.size()),
        std::span<const gfx::InstanceDesc>(f.instances.data(), f.instances.size()), bounds, begin,
        begin + count, std::span<FloraPlace>(f.out.data(), f.out.size()));
    bench::keep(most);
    bench::keep(f.out[begin]);
  }
  state.set_items(count);
}

}  // namespace

ENGINE_BENCH(wind_places_whole_10k, "renderer.wind.places.whole.10000") {
  run(state, 10'000, 8, 0);
}
ENGINE_BENCH(wind_places_whole_100k, "renderer.wind.places.whole.100000") {
  run(state, 100'000, 8, 0);
}
// The most tiles a field keeps by default is 64 (8 a side); one tile is the least a tree's tile can
// cost to find.
ENGINE_BENCH(wind_places_whole_100k_one, "renderer.wind.places.whole.100000.one_tile") {
  run(state, 100'000, 1, 0);
}
ENGINE_BENCH(wind_places_slice_2k, "renderer.wind.places.slice.2000_of_100000") {
  run(state, 100'000, 8, 2'000);
}
ENGINE_BENCH(wind_places_slice_4k, "renderer.wind.places.slice.4000_of_100000") {
  run(state, 100'000, 8, 4'000);
}
