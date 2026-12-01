// **A walk never reads its ground from disk on its own thread** (W235; docs/subsystems/tileset.md,
// "Reading ahead of a walker"): engine-view's walker on an authored ground built into the test's
// scratch directory, with no GPU, in every build that carries the tileset capability (the CMake
// list names this file only there).

#include "../walk.h"

#include <core/json/json_value.h>
#include <domain/scene_gen/tile_source.h>
#include <domain/tileset/tileset.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/scene.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <cmath>
#include <schemas/scene.h>
#include <string>

using namespace engine;

namespace {

// A seeded ridge 1,025 points a side at 1 m round the origin, in tiles of 32 cells, built into
// the test's scratch directory, and a scene whose terrain is that set.
struct Ridge {
  test::TempDir tmp{"engine_view_walk_ahead"};
  tileset::BuildResult built;
  renderer::SceneData scene;
  Ridge() {
    const tileset::Heightfield field =
        tileset::synth_heightfield(tileset::SynthKind::ridge, 1025, 1000, 11, -512000, -512000);
    std::string error;
    REQUIRE_MESSAGE(tileset::write_heightfield(tmp.file("ridge.json"), field, error), error);
    tileset::BuildOptions options;
    options.cells = 32;
    options.vertical_scale = 0.25;
    REQUIRE_MESSAGE(tileset::ensure_tileset(tmp.file("ridge.json"), options, tmp.file("set"), "",
                                            false, built, error),
                    error);
    scene.terrain.enabled = true;
    scene.terrain.provider = "tiles";
    scene.terrain.tiles = scene::TerrainTileSet{};
    scene.terrain.tiles->manifest = built.manifest;
  }
};

// `walk.ground.ahead_m` back to its default however a case leaves, so no later case in the
// executable walks with this one's radius.
struct ResetTunable {
  tunables::Tunable* tunable;
  ~ResetTunable() { tunable->reset(); }
};

// A drawn ground that answers through a tile set's source until it is told to refuse, and then
// writes a height no ground has into what it was asked for and refuses: the worst a refused ask
// can leave in its caller's output.
struct Refusing {
  const scene_gen::TileSource* inner = nullptr;
  bool refuse = false;
};
bool refusing_heights(const void* state, f64 time_s, i64 spacing_mm, i64 filter_mm, i32 i0, i32 j0,
                      u32 nx, u32 nz, u32 block_begin, u32 block_end, std::span<f32> out) noexcept {
  const Refusing& r = *static_cast<const Refusing*>(state);
  if (r.refuse) {
    for (f32& h : out)
      h = 1.0e6f;
    return false;
  }
  return r.inner->filtered(time_s, spacing_mm, filter_mm, i0, j0, nx, nz, block_begin, block_end,
                           out);
}
constexpr scene_gen::TileSourceOps k_refusing{refusing_heights, nullptr};

}  // namespace

// **A walk never reads its ground from disk on its own thread** (W235; tileset.md, "Reading ahead
// of a walker"): a walker dropped on an authored ground a cold reader has not read, sprinting 200 m
// east across it with a game asking the ground under two actors beside it every frame, four ticks a
// frame and the frame's remaining time given to the sets' read-ahead threads (`settle`). With the
// read-ahead off (`walk.ground.ahead_m` 0, the walker as it was) its thread reads the tiles its
// steps, the drawn ground and the game's asks cross; on, it reads none and waits for no other
// thread's read, the summary's fault is zero, nothing asked for a stand-in so none is pinned, and
// the walk is the same walk to the bit, since a read ahead changes no answer. A walker that is gone
// leaves nothing pinned on the renderer's set.
TEST_CASE(
    "walk: a walk into authored ground a cold reader has not read reads nothing on its thread") {
  const Ridge ridge;
  tunables::Tunable* ahead_m = tunables::find("walk.ground.ahead_m");
  REQUIRE(ahead_m != nullptr);
  const ResetTunable reset{ahead_m};
  struct Run {
    view::WalkTiming timing;
    u64 hash = 0;
    u64 summary_frame = ~u64{0};
    f64 travelled = 0.0;
    f32 max_error = 0.0f;
    u32 standin_tiles = 0;
    u32 drawn_left = ~0u;
  };
  const auto walk = [&](const char* radius) {
    REQUIRE(ahead_m->set_from_text(radius, nullptr));
    // The drawn ground, as engine-view hands it over: the renderer's set, opened cold.
    tileset::TileSet drawn_set;
    std::string why;
    REQUIRE_MESSAGE(drawn_set.open(ridge.built.manifest, why), why);
    const scene_gen::TileSource source = drawn_set.source();
    view::DrawnGround drawn;
    drawn.tiles = &source;
    drawn.lattice.spacing_mm = 1000;
    drawn.lattice.spacing = 1.0;
    Run out;
    {
      view::Walker walker;
      REQUIRE_MESSAGE(walker.start(view::WalkParams{}, 240, ridge.scene, &why, &source), why);
      REQUIRE(walker.available());
      const tileset::TileSet* own_set = tileset::tile_set_of(*walker.ground());
      REQUIRE(own_set != nullptr);
      REQUIRE(own_set != &drawn_set);
      walker.set_drawn(drawn);
      const WorldPos start = walker.drop(WorldPos{-300.0, 60.0, 0.0});
      own_set->settle();
      drawn_set.settle();
      walker.set_speed_scale(1.0f, 4.0f);  // 20 m/s: 200 m in 10 s
      view::WalkInput in;
      in.move = Vec2{0.0f, 1.0f};
      in.yaw = -1.5707963f;  // +x
      in.sprint = true;
      const view::WalkTiming dropped = walker.timing();
      for (u32 frame = 0; frame < 600; ++frame) {
        walker.set_drawn(drawn);
        const WorldPos feet = walker.feet();
        f64 h = 0.0;
        CHECK(walker.ground_height(feet.x + 20.0, feet.z + 30.0, h));
        CHECK(walker.ground_height(feet.x - 10.0, feet.z - 25.0, h));
        for (u32 tick = 0; tick < 4; ++tick)
          (void)walker.step(in);
        own_set->settle();
        drawn_set.settle();
      }
      out.timing = walker.timing();
      out.timing.frame_reads -= dropped.frame_reads;
      out.timing.frame_waits -= dropped.frame_waits;
      out.hash = walker.stats().hash;
      out.max_error = walker.stats().max_ground_error_m;
      out.travelled = walker.feet().x - start.x;
      out.standin_tiles =
          own_set->hold_stats().standin_tiles + drawn_set.hold_stats().standin_tiles;
      const JsonValue summary = walker.summary_json();
      const JsonValue* reads = summary.find("ground_reads");
      REQUIRE(reads != nullptr);
      const JsonValue* frame_reads = reads->find("frame");
      REQUIRE(frame_reads != nullptr);
      REQUIRE(frame_reads->get_u64(out.summary_frame));
    }
    drawn_set.settle();
    out.drawn_left = drawn_set.hold_stats().tiles;
    return out;
  };
  const Run base = walk("0");
  const Run ahead = walk("96");
  MESSAGE("the walker's thread read "
          << base.timing.frame_reads << " tiles walking " << base.travelled
          << " m without the read-ahead, " << ahead.timing.frame_reads << " with it ("
          << ahead.timing.frame_waits << " waited for, " << ahead.timing.ahead_reads
          << " read ahead, " << ahead.timing.ahead_tiles << " tiles and "
          << ahead.timing.ahead_bytes << " bytes held at the end; " << ahead.timing.drop_reads
          << " at the drop, " << ahead.timing.unread
          << " drawn asks skipped; the drawn ground's error " << base.max_error << " m without, "
          << ahead.max_error << " m with)");
  CHECK(base.travelled > 150.0);
  CHECK(base.timing.frame_reads > 0);
  CHECK(ahead.timing.frame_reads == 0);
  CHECK(ahead.timing.frame_waits == 0);
  CHECK(ahead.summary_frame == 0);
  CHECK(ahead.timing.ahead_reads > 0);
  CHECK(ahead.timing.ahead_tiles > 0);
  CHECK(ahead.standin_tiles == 0);
  CHECK(ahead.drawn_left == 0);
  CHECK(ahead.max_error <= base.max_error);
  CHECK(ahead.hash == base.hash);
}

// **A refused drawn ask leaves no cell behind** (W235): the drawn ground's cell is answered, then
// a step into the next cell is refused by a source that has written a height no ground has into
// the ask, and the walker steps back into the first cell while asks are still refused. The cell
// must not answer the first cell with what the refusal left: the drawn ground there is asked again
// (refused, so the statistic skips it), never read from the refused ask's output.
TEST_CASE("walk: a refused drawn-ground ask never answers the cell before it") {
  const Ridge ridge;
  // The read-ahead off, so the drawn asks are refused by the source below alone.
  tunables::Tunable* ahead_m = tunables::find("walk.ground.ahead_m");
  REQUIRE(ahead_m != nullptr);
  const ResetTunable reset{ahead_m};
  REQUIRE(ahead_m->set_from_text("0", nullptr));
  tileset::TileSet drawn_set;
  std::string why;
  REQUIRE_MESSAGE(drawn_set.open(ridge.built.manifest, why), why);
  const scene_gen::TileSource inner = drawn_set.source();
  Refusing refusing{&inner, false};
  const scene_gen::TileSource source(&k_refusing, &refusing);
  view::DrawnGround drawn;
  drawn.tiles = &source;
  drawn.lattice.spacing_mm = 1000;
  drawn.lattice.spacing = 1.0;
  view::Walker walker;
  // The collision (where the build has one) reads the set itself; only the drawn ground refuses.
  REQUIRE_MESSAGE(walker.start(view::WalkParams{}, 240, ridge.scene, &why, &inner), why);
  REQUIRE(walker.available());
  walker.set_drawn(drawn);
  (void)walker.drop(WorldPos{10.5, 60.0, 0.5});
  const auto cell = [&] { return static_cast<i64>(std::floor(walker.feet().x)); };
  view::WalkInput east;
  east.move = Vec2{0.0f, 1.0f};
  east.yaw = -1.5707963f;  // +x
  view::WalkInput west = east;
  west.yaw = 1.5707963f;  // -x
  // A few steps answered in the first cell.
  for (u32 tick = 0; tick < 8; ++tick)
    (void)walker.step(east);
  const i64 first = cell();
  const f32 answered = walker.stats().max_ground_error_m;
  CHECK(answered < 0.25f);
  // Refused from here: into the next cell, then back.
  refusing.refuse = true;
  u32 ticks = 0;
  while (cell() == first && ticks < 4000) {
    (void)walker.step(east);
    ++ticks;
  }
  REQUIRE(cell() == first + 1);
  while (cell() != first && ticks < 8000) {
    (void)walker.step(west);
    ++ticks;
  }
  REQUIRE(cell() == first);
  for (u32 tick = 0; tick < 8; ++tick)
    (void)walker.step(west);
  MESSAGE("the drawn ground's error: " << answered << " m answered, "
                                       << walker.stats().max_ground_error_m
                                       << " m after the refusals");
  CHECK(walker.stats().max_ground_error_m < 0.25f);
}
