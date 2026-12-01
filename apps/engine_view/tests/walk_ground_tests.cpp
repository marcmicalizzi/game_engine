// **A walk never reads its ground from disk on its own thread** (W235; docs/subsystems/tileset.md,
// "Reading ahead of a walker"): engine-view's walker on an authored ground built into the test's
// scratch directory, with no GPU, in every build that carries the tileset capability (the CMake
// list names this file only there).

#include "../walk.h"

#include <core/json/json_value.h>
#include <domain/tileset/tileset.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/scene.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <schemas/scene.h>
#include <string>

using namespace engine;

// **A walk never reads its ground from disk on its own thread** (W235; tileset.md, "Reading ahead
// of a walker"): a walker dropped on an authored ground a cold reader has not read, sprinting 600 m
// east across it with a game asking the ground under two actors beside it every frame, four ticks a
// frame and the frame's remaining time given to the sets' read-ahead threads (`settle`). With the
// read-ahead off (`walk.ground.ahead_m` 0, the walker as it was) its thread reads the tiles its
// steps, the drawn ground and the game's asks cross; on, it reads none, the summary's fault is
// zero, and the walk is the same walk to the bit, since a read ahead changes no answer.
TEST_CASE(
    "walk: a walk into authored ground a cold reader has not read reads nothing on its thread") {
  const test::TempDir tmp("engine_view_walk_ahead");
  // A seeded ridge 1,025 points a side at 1 m round the origin, in tiles of 32 cells.
  const tileset::Heightfield field =
      tileset::synth_heightfield(tileset::SynthKind::ridge, 1025, 1000, 11, -512000, -512000);
  std::string error;
  REQUIRE_MESSAGE(tileset::write_heightfield(tmp.file("ridge.json"), field, error), error);
  tileset::BuildOptions options;
  options.cells = 32;
  options.vertical_scale = 0.25;
  tileset::BuildResult built;
  REQUIRE_MESSAGE(tileset::ensure_tileset(tmp.file("ridge.json"), options, tmp.file("set"), "",
                                          false, built, error),
                  error);
  renderer::SceneData scene;
  scene.terrain.enabled = true;
  scene.terrain.provider = "tiles";
  scene.terrain.tiles = scene::TerrainTileSet{};
  scene.terrain.tiles->manifest = built.manifest;
  tunables::Tunable* ahead_m = tunables::find("walk.ground.ahead_m");
  REQUIRE(ahead_m != nullptr);
  struct Run {
    view::WalkTiming timing;
    u64 hash = 0;
    u64 summary_frame = ~u64{0};
    f64 travelled = 0.0;
  };
  const auto walk = [&](const char* radius) {
    REQUIRE(ahead_m->set_from_text(radius, nullptr));
    // The drawn ground, as engine-view hands it over: the renderer's set, opened cold.
    tileset::TileSet drawn_set;
    std::string why;
    REQUIRE_MESSAGE(drawn_set.open(built.manifest, why), why);
    const scene_gen::TileSource source = drawn_set.source();
    view::DrawnGround drawn;
    drawn.tiles = &source;
    drawn.lattice.spacing_mm = 1000;
    drawn.lattice.spacing = 1.0;
    view::Walker walker;
    REQUIRE_MESSAGE(walker.start(view::WalkParams{}, 240, scene, &why, &source), why);
    REQUIRE(walker.available());
    const tileset::TileSet* own_set = tileset::tile_set_of(*walker.ground());
    REQUIRE(own_set != nullptr);
    REQUIRE(own_set != &drawn_set);
    walker.set_drawn(drawn);
    const WorldPos start = walker.drop(WorldPos{-300.0, 60.0, 0.0});
    own_set->settle();
    drawn_set.settle();
    walker.set_speed_scale(1.0f, 4.0f);  // 20 m/s: 600 m in 30 s
    view::WalkInput in;
    in.move = Vec2{0.0f, 1.0f};
    in.yaw = -1.5707963f;  // +x
    in.sprint = true;
    const view::WalkTiming dropped = walker.timing();
    for (u32 frame = 0; frame < 1800; ++frame) {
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
    Run out;
    out.timing = walker.timing();
    out.timing.frame_reads -= dropped.frame_reads;
    out.hash = walker.stats().hash;
    out.travelled = walker.feet().x - start.x;
    const JsonValue summary = walker.summary_json();
    const JsonValue* reads = summary.find("ground_reads");
    REQUIRE(reads != nullptr);
    const JsonValue* frame_reads = reads->find("frame");
    REQUIRE(frame_reads != nullptr);
    REQUIRE(frame_reads->get_u64(out.summary_frame));
    return out;
  };
  const Run base = walk("0");
  const Run ahead = walk("96");
  MESSAGE("the walker's thread read "
          << base.timing.frame_reads << " tiles walking " << base.travelled
          << " m without the read-ahead, " << ahead.timing.frame_reads << " with it ("
          << ahead.timing.ahead_reads << " read ahead, " << ahead.timing.ahead_tiles
          << " tiles and " << ahead.timing.ahead_bytes << " bytes held at the end; "
          << ahead.timing.drop_reads << " at the drop, " << ahead.timing.unread
          << " drawn asks skipped)");
  CHECK(base.travelled > 500.0);
  CHECK(base.timing.frame_reads > 0);
  CHECK(ahead.timing.frame_reads == 0);
  CHECK(ahead.summary_frame == 0);
  CHECK(ahead.timing.ahead_reads > 0);
  CHECK(ahead.timing.ahead_tiles > 0);
  CHECK(ahead.hash == base.hash);
}
