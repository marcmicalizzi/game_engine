// **A walk never reads its ground from disk on its own thread** (W235; docs/subsystems/tileset.md,
// "Reading ahead of a walker"): engine-view's walker on an authored ground built into the test's
// scratch directory, with no GPU, in every build that carries the tileset capability (the CMake
// list names this file only there).

#include "../fly_camera.h"
#include "../walk.h"

#include <core/hash/hash.h>
#include <core/json/json_value.h>
#include <core/memory/memory.h>
#include <domain/scene_gen/tile_source.h>
#include <domain/tileset/tileset.h>
#include <foundation/input/input.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/scene.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <bit>
#include <cmath>
#include <schemas/scene.h>
#include <string>
#include <vector>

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

// **Whose reads they are, each kind exactly** (W235; tileset.md, "Whose reads are on the frame's
// thread"): the walker on three cold sets with the read-ahead off — its own provider's (its steps
// and a game's queries), the collision's (the ring and its activations, where the build has one)
// and the drawn ground's — walking east while a game asks one point a frame in a tile of its own
// 400 m from the walk. A game's reads are exactly its tiles, the drawn ground's exactly the drawn
// set's, the walker's own set's exactly that set's, the kinds sum to the fault with nothing
// untagged, and the sets' tagged reads sum to it too.
TEST_CASE("walk: every read on the walker's thread says who asked it") {
  const Ridge ridge;
  tunables::Tunable* ahead_m = tunables::find("walk.ground.ahead_m");
  tunables::Tunable* prefetch = tunables::find("walk.collision.prefetch_tiles");
  REQUIRE(ahead_m != nullptr);
  REQUIRE(prefetch != nullptr);
  const ResetTunable reset{ahead_m};
  const ResetTunable reset_prefetch{prefetch};
  REQUIRE(ahead_m->set_from_text("0", nullptr));
  // The collision's tiles built on the tick, not on its workers: an activation's reads are the
  // frame's (where the build has a collision at all).
  REQUIRE(prefetch->set_from_text("0", nullptr));
  std::string why;
  tileset::TileSet collision_set;
  REQUIRE_MESSAGE(collision_set.open(ridge.built.manifest, why), why);
  tileset::TileSet drawn_set;
  REQUIRE_MESSAGE(drawn_set.open(ridge.built.manifest, why), why);
  const scene_gen::TileSource collision = collision_set.source();
  const scene_gen::TileSource drawn_source = drawn_set.source();
  view::DrawnGround drawn;
  drawn.tiles = &drawn_source;
  drawn.lattice.spacing_mm = 1000;
  drawn.lattice.spacing = 1.0;
  view::Walker walker;
  REQUIRE_MESSAGE(walker.start(view::WalkParams{}, 240, ridge.scene, &why, &collision), why);
  REQUIRE(walker.available());
  const tileset::TileSet* own = tileset::tile_set_of(*walker.ground());
  REQUIRE(own != nullptr);
  REQUIRE(own != &collision_set);
  walker.set_drawn(drawn);
  (void)walker.drop(WorldPos{-300.0, 60.0, 0.0});
  walker.set_speed_scale(1.0f, 4.0f);  // 20 m/s: 40 m over the case's 2 s
  const view::WalkTiming t0 = walker.timing();
  const u64 own0 = own->reader_stats().misses;
  const u64 drawn0 = drawn_set.reader_stats().misses;
  const u64 drawn_tagged0 = drawn_set.asked_misses();
  const u64 collision_tagged0 = collision_set.asked_misses();
  view::WalkInput in;
  in.move = Vec2{0.0f, 1.0f};
  in.yaw = -1.5707963f;  // +x
  in.sprint = true;
  u32 game_tiles = 0;
  for (u32 frame = 0; frame < 120; ++frame) {
    walker.set_drawn(drawn);
    if (frame < 24) {
      // A tile of its own each (tiles of 32 m: the middle of tile (frame - 12, 12)), asked twice.
      const f64 x = (static_cast<f64>(frame) - 12.0) * 32.0 + 16.0;
      f64 h = 0.0;
      CHECK(walker.ground_height(x, 400.0, h));
      CHECK(walker.ground_height(x + 0.5, 400.5, h));
      ++game_tiles;
    }
    for (u32 tick = 0; tick < 4; ++tick)
      (void)walker.step(in);
  }
  const view::WalkTiming t = walker.timing();
  const auto kind = [&](scene_gen::GroundAsk k) {
    const u32 i = static_cast<u32>(k);
    return t.frame_asks[i] - t0.frame_asks[i];
  };
  const u64 reads = t.frame_reads - t0.frame_reads;
  u64 kinds = 0;
  for (u32 k = 0; k < scene_gen::k_ground_asks; ++k)
    kinds += t.frame_asks[k] - t0.frame_asks[k];
  const u64 own_reads = t.frame_own_reads - t0.frame_own_reads;
  MESSAGE("the walker's thread read "
          << reads << " tiles: " << kind(scene_gen::GroundAsk::step) << " its steps, "
          << kind(scene_gen::GroundAsk::drawn) << " the drawn ground, "
          << kind(scene_gen::GroundAsk::ring) << " the ring, "
          << kind(scene_gen::GroundAsk::activation_ground) << " activations' ground, "
          << kind(scene_gen::GroundAsk::activation_placements) << " their placements, "
          << kind(scene_gen::GroundAsk::game) << " a game's; " << own_reads << " on its own set, "
          << (t.frame_far_reads - t0.frame_far_reads) << " far");
  CHECK(reads > 0);
  CHECK(kind(scene_gen::GroundAsk::game) == game_tiles);
  CHECK(kind(scene_gen::GroundAsk::drawn) == drawn_set.reader_stats().misses - drawn0);
  CHECK(kind(scene_gen::GroundAsk::drawn) > 0);
  CHECK(own_reads == own->reader_stats().misses - own0);
  CHECK(own_reads == kind(scene_gen::GroundAsk::game) + kind(scene_gen::GroundAsk::step));
  CHECK(kind(scene_gen::GroundAsk::none) == 0);
  CHECK(kind(scene_gen::GroundAsk::drop) == 0);
  CHECK(kinds == reads);
  CHECK(kind(scene_gen::GroundAsk::ring) + kind(scene_gen::GroundAsk::activation_ground) +
            kind(scene_gen::GroundAsk::activation_placements) ==
        collision_set.asked_misses() - collision_tagged0);
  CHECK(own_reads + (drawn_set.asked_misses() - drawn_tagged0) +
            (collision_set.asked_misses() - collision_tagged0) ==
        reads);
  CHECK(t.frame_far_reads == t0.frame_far_reads);
  // With a collision, its activations read the collision's set on the tick; without, nothing does.
  const u64 activations = kind(scene_gen::GroundAsk::activation_ground) +
                          kind(scene_gen::GroundAsk::activation_placements);
  const JsonValue summary = walker.summary_json();
  const JsonValue* mode = summary.find("collision");
  REQUIRE(mode != nullptr);
  if (mode->as_string() == "physics") {
    CHECK(activations > 0);
  } else {
    CHECK(activations == 0);
  }
}

// **A game with many actors far apart** (W235; tileset.md, "A game's actors far apart"): a test's
// own game of 100 actors, a tile of 32 m each over 600 m of the ridge, moving half a metre a second
// and each asking the exact ground every frame, while the walker walks the ridge's far corner and
// another reader (the terrain's workers' stand-in) reads windows of 64 tiles a frame through the
// walker's own set, whose cache (2 MiB, about 430 tiles) holds less than the actors and that
// traffic together. With the asks held as one box round them all (`walk.ground.asked_mib` 0, the
// walker as batch 81 left it) the box's middle alone is held and the rest are read again whenever
// the traffic evicted them; held a tile each, nearest the walker first, each tile is read once, at
// its first ask. The walk and every answer are the same either way.
TEST_CASE("walk: a game's actors far apart are read once a tile, at their first ask") {
  const Ridge ridge;
  tunables::Tunable* ahead_m = tunables::find("walk.ground.ahead_m");
  tunables::Tunable* asked_mib = tunables::find("walk.ground.asked_mib");
  tunables::Tunable* cache_mib = tunables::find("tileset.cache_mib");
  REQUIRE(ahead_m != nullptr);
  REQUIRE(asked_mib != nullptr);
  REQUIRE(cache_mib != nullptr);
  const ResetTunable reset_ahead{ahead_m};
  const ResetTunable reset_asked{asked_mib};
  const ResetTunable reset_cache{cache_mib};
  REQUIRE(ahead_m->set_from_text("96", nullptr));
  REQUIRE(cache_mib->set_from_text("2", nullptr));
  struct Run {
    u64 game_reads = 0;
    u64 frame_reads = 0;
    u64 hash = 0;
    u64 answers = 0;
    u32 asked_tiles = 0;
  };
  const auto play = [&](const char* mib) {
    REQUIRE(asked_mib->set_from_text(mib, nullptr));
    std::string why;
    tileset::TileSet drawn_set;
    REQUIRE_MESSAGE(drawn_set.open(ridge.built.manifest, why), why);
    const scene_gen::TileSource source = drawn_set.source();
    view::DrawnGround drawn;
    drawn.tiles = &source;
    drawn.lattice.spacing_mm = 1000;
    drawn.lattice.spacing = 1.0;
    Run out;
    view::Walker walker;
    REQUIRE_MESSAGE(walker.start(view::WalkParams{}, 240, ridge.scene, &why, &source), why);
    REQUIRE(walker.available());
    const tileset::TileSet* own = tileset::tile_set_of(*walker.ground());
    REQUIRE(own != nullptr);
    walker.set_drawn(drawn);
    (void)walker.drop(WorldPos{400.0, 60.0, 400.0});
    own->settle();
    drawn_set.settle();
    const view::WalkTiming t0 = walker.timing();
    view::WalkInput in;
    in.move = Vec2{0.0f, 1.0f};
    in.yaw = -1.5707963f;  // +x
    std::vector<f32> traffic(256 * 256);
    for (u32 frame = 0; frame < 240; ++frame) {
      walker.set_drawn(drawn);  // posts last frame's asks
      own->settle();
      drawn_set.settle();
      // The traffic: 8 by 8 tiles a frame over x 128 to 512 m, z -512 to 192 m, away from the
      // actors and the walker.
      const u32 cell = frame % 33;
      const i32 i0 = 128 + static_cast<i32>(cell % 3) * 128;
      const i32 j0 = -512 + static_cast<i32>(cell / 3) * 64;
      CHECK(own->heights(1000, 0, i0, j0, 256, 256, 0, scene_gen::window_blocks(256, 256),
                         std::span<f32>(traffic.data(), traffic.size())));
      // The actors: tile (-15 + 2a, -15 + 2b)'s middle, half a metre a second north-east.
      const f64 drift = 0.5 * static_cast<f64>(frame) / 60.0;
      for (u32 k = 0; k < 100; ++k) {
        const f64 x = (-15.0 + 2.0 * static_cast<f64>(k % 10)) * 32.0 + 16.0 + drift;
        const f64 z = (-15.0 + 2.0 * static_cast<f64>(k / 10)) * 32.0 + 16.0 + drift;
        f64 h = 0.0;
        CHECK(walker.ground_height(x, z, h));
        out.answers = hash_combine(out.answers, std::bit_cast<u64>(h));
      }
      for (u32 tick = 0; tick < 4; ++tick)
        (void)walker.step(in);
    }
    const view::WalkTiming t = walker.timing();
    out.game_reads = t.frame_asks[static_cast<u32>(scene_gen::GroundAsk::game)] -
                     t0.frame_asks[static_cast<u32>(scene_gen::GroundAsk::game)];
    out.frame_reads = t.frame_reads - t0.frame_reads;
    out.hash = walker.stats().hash;
    out.asked_tiles = t.ahead_asked;
    return out;
  };
  const Run box = play("0");
  const Run each = play("16");
  MESSAGE("100 actors over 4 s read "
          << box.game_reads << " tiles on the walker's thread held as one "
          << "box (" << static_cast<f64>(box.game_reads) / 4.0 << " a second), " << each.game_reads
          << " held a tile each (" << each.asked_tiles << " tiles held); every read "
          << box.frame_reads << " and " << each.frame_reads);
  CHECK(box.game_reads > 100);
  CHECK(each.game_reads == 100);
  CHECK(each.frame_reads == each.game_reads);
  CHECK(each.asked_tiles == 100);
  CHECK(each.hash == box.hash);
  CHECK(each.answers == box.answers);
}

// **A game's held tiles take no read from the walker's own** (W235; tileset.md, "A game's actors
// far apart"): holding a game's asks a tile each lets a set pin three quarters of its cache where
// it pinned half, and the room comes from its other readers. Here the walker steps, draws and
// collides on one set, its own, whose 2 MiB cache another reader's windows on this thread keep
// full, while 160 actors (more than the quarter the hold may take) ask every frame and the walker
// sprints 80 m. The walker's own reads on its thread (its steps, the drawn ground, the ring and its
// activations) and its refused drawn asks are no more with the actors held a tile each than with
// the one box; the actors' reads fall; the other reader's are said, not bounded (they are the
// room the hold took); the walk's hash and every answer are the same.
TEST_CASE("walk: a game's held tiles take no read from the walker's own on a shared set") {
  const Ridge ridge;
  tunables::Tunable* ahead_m = tunables::find("walk.ground.ahead_m");
  tunables::Tunable* asked_mib = tunables::find("walk.ground.asked_mib");
  tunables::Tunable* cache_mib = tunables::find("tileset.cache_mib");
  REQUIRE(ahead_m != nullptr);
  REQUIRE(asked_mib != nullptr);
  REQUIRE(cache_mib != nullptr);
  tunables::Tunable* prefetch = tunables::find("walk.collision.prefetch_tiles");
  REQUIRE(prefetch != nullptr);
  const ResetTunable reset_ahead{ahead_m};
  const ResetTunable reset_asked{asked_mib};
  const ResetTunable reset_cache{cache_mib};
  const ResetTunable reset_prefetch{prefetch};
  REQUIRE(ahead_m->set_from_text("96", nullptr));
  REQUIRE(cache_mib->set_from_text("2", nullptr));
  // The collision's tiles built on the tick, where the build has one: no worker's read races the
  // walker's for the cache, so both sides see the same evictions.
  REQUIRE(prefetch->set_from_text("0", nullptr));
  struct Shared {
    u64 walker_reads = 0;  // the step's, the drawn ground's, the ring's and its activations'
    u64 game_reads = 0;
    u64 other_reads = 0;  // the traffic's, untagged on this thread
    u64 unread = 0;
    u64 hash = 0;
    u64 answers = 0;
    u32 asked_tiles = 0;
  };
  const auto fly = [&](const char* mib) {
    REQUIRE(asked_mib->set_from_text(mib, nullptr));
    std::string why;
    Shared got;
    view::Walker walker;
    REQUIRE_MESSAGE(walker.start(view::WalkParams{}, 240, ridge.scene, &why, nullptr), why);
    REQUIRE(walker.available());
    const tileset::TileSet* own = tileset::tile_set_of(*walker.ground());
    REQUIRE(own != nullptr);
    const scene_gen::TileSource own_source = own->source();
    view::DrawnGround drawn;
    drawn.tiles = &own_source;
    drawn.lattice.spacing_mm = 1000;
    drawn.lattice.spacing = 1.0;
    walker.set_drawn(drawn);
    (void)walker.drop(WorldPos{250.0, 60.0, 400.0});
    walker.set_speed_scale(1.0f, 4.0f);  // 20 m/s: 80 m over the case's 4 s
    own->settle();
    const view::WalkTiming t0 = walker.timing();
    const u64 untagged0 =
        tileset::TileSet::thread_reader_stats().asked[static_cast<u32>(scene_gen::GroundAsk::none)];
    view::WalkInput in;
    in.move = Vec2{0.0f, 1.0f};
    in.yaw = -1.5707963f;  // +x
    in.sprint = true;
    std::vector<f32> traffic(256 * 256);
    for (u32 frame = 0; frame < 240; ++frame) {
      walker.set_drawn(drawn);  // posts last frame's asks
      own->settle();
      const u32 cell = frame % 33;
      const i32 i0 = 128 + static_cast<i32>(cell % 3) * 128;
      const i32 j0 = -512 + static_cast<i32>(cell / 3) * 64;
      CHECK(own->heights(1000, 0, i0, j0, 256, 256, 0, scene_gen::window_blocks(256, 256),
                         std::span<f32>(traffic.data(), traffic.size())));
      const f64 drift = 0.5 * static_cast<f64>(frame) / 60.0;
      for (u32 k = 0; k < 160; ++k) {
        const f64 x = (-15.0 + 2.0 * static_cast<f64>(k % 10)) * 32.0 + 16.0 + drift;
        const f64 z = (-15.0 + 2.0 * static_cast<f64>(k / 10)) * 32.0 + 16.0 + drift;
        f64 h = 0.0;
        CHECK(walker.ground_height(x, z, h));
        got.answers = hash_combine(got.answers, std::bit_cast<u64>(h));
      }
      for (u32 tick = 0; tick < 4; ++tick)
        (void)walker.step(in);
    }
    const view::WalkTiming t = walker.timing();
    const auto kind = [&](scene_gen::GroundAsk which) {
      const u32 i = static_cast<u32>(which);
      return t.frame_asks[i] - t0.frame_asks[i];
    };
    got.walker_reads = kind(scene_gen::GroundAsk::step) + kind(scene_gen::GroundAsk::drawn) +
                       kind(scene_gen::GroundAsk::ring) +
                       kind(scene_gen::GroundAsk::activation_ground) +
                       kind(scene_gen::GroundAsk::activation_placements);
    got.game_reads = kind(scene_gen::GroundAsk::game);
    got.other_reads = tileset::TileSet::thread_reader_stats()
                          .asked[static_cast<u32>(scene_gen::GroundAsk::none)] -
                      untagged0;
    got.unread = t.unread - t0.unread;
    got.hash = walker.stats().hash;
    got.asked_tiles = t.ahead_asked;
    return got;
  };
  const Shared box = fly("0");
  const Shared each = fly("16");
  MESSAGE("160 actors and a sprint on one 2 MiB set: the walker's own reads "
          << box.walker_reads << " held as one box, " << each.walker_reads << " a tile each ("
          << each.asked_tiles << " held); refused drawn asks " << box.unread << " and "
          << each.unread << "; the actors' reads " << box.game_reads << " and " << each.game_reads
          << "; the other reader's " << box.other_reads << " and " << each.other_reads);
  CHECK(each.asked_tiles > 0);
  CHECK(each.walker_reads <= box.walker_reads);
  CHECK(each.unread <= box.unread);
  CHECK(each.game_reads < box.game_reads);
  CHECK(each.hash == box.hash);
  CHECK(each.answers == box.answers);
}

// ---- a jump to ground nobody read (W239; tileset.md, "A jump waits for its ground") ----------

namespace {

// A game's teleports, asked from the tick observer as game_runner.h's `walker_teleport` is.
struct Teleports {
  view::FlySession* session = nullptr;
  u64 tick = 0;
  WorldPos to{};
  u64 flying_tick = 0;
  WorldPos flying_to{};
};
void ask_teleports(void* user, const view::FlySession& session, const input::InputState&) {
  Teleports& t = *static_cast<Teleports*>(user);
  if (session.tick().value == t.tick) t.session->request_teleport(t.to, 0.0f, -0.2f);
  if (session.tick().value == t.flying_tick) t.session->request_teleport(t.flying_to, 1.0f, -0.2f);
}

constexpr u32 k_key_f = 9;  // `walk`

// The walk switched off at 400 and on again at 421: a drop where the flight's teleport left it.
Vector<input::RawEvent> jump_events() {
  Vector<input::RawEvent> events;
  for (const u64 t : {400u, 421u}) {
    events.push_back(input::RawEvent{SimTick{t}, input::Source::Key, k_key_f, 1.0f, 0});
    events.push_back(input::RawEvent{SimTick{t + 1}, input::Source::Key, k_key_f, 0.0f, 0});
  }
  return events;
}

// Walking from the ridge's west, 800 ticks at 240 Hz.
view::SessionHeader jump_header() {
  view::SessionHeader header;
  header.start.position = WorldPos{-300.0, 60.0, 0.0};
  header.start.pitch = -0.3f;
  header.params.tick_hz = 240;
  header.has_walk = true;
  header.walking = true;
  header.walk = view::WalkParams{};
  header.ticks = 800;
  return header;
}

struct JumpRun {
  u64 teleport_reads = 0;
  u64 drop_reads = 0;
  view::WalkTiming timing;
  view::WalkTiming started;      // after the session's start, whose own drop is not a jump
  view::WalkTiming before_drop;  // after tick 400, the walk switched off: the teleport behind it
  view::SessionHeader header;
  u64 walk_hash = 0;
  u64 trajectory_hash = 0;
  u32 drops = 0;
  u32 teleports = 0;
  bool walking = false;
  WorldPos feet{};
  std::string collision;
};

// One session over `ridge`, four ticks a frame, `walk.ground.ahead_m` at `radius`, a game's
// teleport 740 m off at tick 100 and one while flying at 420. **With `settle` the read-ahead and
// the collision's builds ahead are given each frame's rest and nothing else**: both sets' threads
// and the walker's collision workers are parked while a frame's four ticks run
// (`TileSet::pause_ahead`, `Walker::pause_collision_ahead`) and let go between frames, the sets'
// threads to settle first and then the workers. So a jump asked in a frame waits to the next
// frame's first tick, a build handed over in a frame is made on the tick if a tick of that frame
// wants it and is finished by the next frame if not, and how long each wait lasts is the case's,
// in ticks. Left to the machine it was not: a read-ahead thread that won its race read a drop's
// tiles before the walker asked them, and one that ran fast landed a drop within a tick that the
// case meant to find still waiting two ticks on (the merge gate's Linux leg was red once each way,
// 2026-12-03). Without `settle` nothing is parked or given time. Without `collision_rests` the
// sets' threads still get each frame's rest and the collision's workers never do: a jump's ground
// is read and its ring is never built ahead.
JumpRun jump_session(const Ridge& ridge, tunables::Tunable& ahead_m, const input::ActionMap& map,
                     const Vector<input::RawEvent>& events, const view::SessionHeader& header,
                     const char* radius, bool settle, u64 teleport_tick = 100,
                     bool collision_rests = true) {
  REQUIRE(ahead_m.set_from_text(radius, nullptr));
  tileset::TileSet drawn_set;
  std::string why;
  REQUIRE_MESSAGE(drawn_set.open(ridge.built.manifest, why), why);
  const scene_gen::TileSource source = drawn_set.source();
  view::DrawnGround drawn;
  drawn.tiles = &source;
  drawn.lattice.spacing_mm = 1000;
  drawn.lattice.spacing = 1.0;
  JumpRun out;
  view::Walker walker;
  REQUIRE_MESSAGE(walker.start(header.walk, header.params.tick_hz, ridge.scene, &why, &source),
                  why);
  REQUIRE(walker.available());
  out.collision = walker.collision();
  const tileset::TileSet* own_set = tileset::tile_set_of(*walker.ground());
  REQUIRE(own_set != nullptr);
  walker.set_drawn(drawn);
  view::FlySession session;
  session.set_walker(&walker);
  Teleports teleports{&session, teleport_tick, WorldPos{350.0, 60.0, 350.0}, 420,
                      WorldPos{-250.0, 60.0, -400.0}};
  session.set_tick_observer(&ask_teleports, &teleports);
  REQUIRE_MESSAGE(session.start(map, header, &why), why);
  REQUIRE(session.walking());
  own_set->settle();
  drawn_set.settle();
  walker.settle_collision_ahead();
  // A jump's fault: its tiles read on the walker's thread, or found in flight on a read-ahead's
  // and waited for (a drop posts its region, then asks it at once).
  const auto fault = [&walker] { return walker.timing().drop_reads + walker.timing().drop_waits; };
  const u64 started = fault();  // the start's own drop, not a jump
  out.started = walker.timing();
  u64 before_drop = started;
  out.before_drop = out.started;
  u32 cursor = 0;
  const auto park = [&](bool parked) {
    if (!settle) return;
    own_set->pause_ahead(parked);
    drawn_set.pause_ahead(parked);
    walker.pause_collision_ahead(parked);
  };
  park(true);
  for (u64 t = 4; t <= header.ticks; t += 4) {
    walker.set_drawn(drawn);
    cursor = session.run(std::span<const input::RawEvent>(events.data(), events.size()), cursor,
                         SimTick{t});
    if (t == 400) {
      before_drop = fault();
      out.before_drop = walker.timing();
    }
    if (settle) {
      own_set->pause_ahead(false);
      drawn_set.pause_ahead(false);
      own_set->settle();
      drawn_set.settle();
      if (collision_rests) {
        walker.pause_collision_ahead(false);
        walker.settle_collision_ahead();
      }
      park(true);
    }
  }
  park(false);
  out.timing = walker.timing();
  out.teleport_reads = before_drop - started;
  out.drop_reads = fault() - before_drop;
  out.header = session.header();
  out.walk_hash = walker.stats().hash;
  out.trajectory_hash = session.trajectory().hash;
  out.drops = walker.stats().drops;
  out.teleports = session.teleports();
  out.walking = session.walking();
  out.feet = walker.feet();
  return out;
}

// The collision's activations between two readings of a walk's timing, by what each found of its
// tile's build ahead: finished, running (waited for), or not started (made on the tick).
struct Activations {
  u64 all = 0;
  u64 ready = 0;
  u64 waited = 0;
  u64 on_tick = 0;
};
Activations activations_between(const view::WalkTiming& from, const view::WalkTiming& to) {
  Activations out;
  out.all = to.activations - from.activations;
  out.ready = to.prefetched - from.prefetched;
  out.waited = to.prefetch_waits - from.prefetch_waits;
  out.on_tick = to.prefetch_inline - from.prefetch_inline;
  return out;
}

}  // namespace

// **A jump lands once a worker has read its ground** (W239; tileset.md, "A jump waits for its
// ground"): a session walking on a cold authored ground, four ticks a frame and the frame's
// remaining time given to the sets' read-ahead threads, makes two jumps no read-ahead could know
// of: a game's teleport 740 m off while walking (tick 100), and a drop onto ground 400 m from
// anywhere it went (the walk switched off at 400, a game's teleport while flying at 420, the walk
// switched on at 421). Landing at once (`landing_s` 0, every walk recorded before), each reads its
// tiles on the walker's thread or waits there for the read-ahead's read of them (`drop_reads`,
// `drop_waits`); landing once its ground is resident (0.5 s at most), neither reads or waits, each
// lands a frame or so late, and the session records how many ticks each waited. Its replay, with
// the read-ahead off so nothing it reads is ready in time, lands each at the recorded tick: the
// same walk and the same trajectory to the bit.
TEST_CASE("walk: a jump to ground nobody read lands once a worker has read it") {
  const Ridge ridge;
  tunables::Tunable* ahead_m = tunables::find("walk.ground.ahead_m");
  tunables::Tunable* prefetch = tunables::find("walk.collision.prefetch_tiles");
  REQUIRE(ahead_m != nullptr);
  REQUIRE(prefetch != nullptr);
  const ResetTunable reset{ahead_m};
  const ResetTunable reset_prefetch{prefetch};
  // The collision's tiles built on the tick, not on its workers, so a jump's activations read on
  // the walker's thread where it has a collision (with workers, the tick waits for their builds:
  // the next case's).
  REQUIRE(prefetch->set_from_text("0", nullptr));
  const input::ActionMap map = view::default_fly_map();
  Vector<input::RawEvent> events = jump_events();
  using Run = JumpRun;
  const auto session_run = [&](const view::SessionHeader& header, const char* radius, bool settle) {
    return jump_session(ridge, *ahead_m, map, events, header, radius, settle);
  };
  view::SessionHeader header = jump_header();
  const Run at_once = session_run(header, "96", true);
  // The same jumps landing at once with no read-ahead at all: no thread but the walker's exists to
  // read their ground. With the read-ahead on (`at_once`) a jump posts its region and asks it in
  // the same breath; in a session, whether its thread then reads a tile, waits for the
  // read-ahead's read of it or finds it read already is which thread ran first, and here, the
  // read-ahead parked while the ticks run, the walker's thread reads them all.
  const Run unread = session_run(header, "0", true);
  header.walk.landing_s = 0.5f;
  const Run waited = session_run(header, "96", true);
  const Run replay = session_run(waited.header, "0", false);
  MESSAGE("landing at once, the teleport read "
          << at_once.teleport_reads << " tiles on the walker's thread and the drop "
          << at_once.drop_reads << " (with no read-ahead " << unread.teleport_reads << " and "
          << unread.drop_reads << "); landing once read, " << waited.teleport_reads << " and "
          << waited.drop_reads << " (" << waited.timing.landing_waits << " jumps waited "
          << waited.timing.landing_ticks << " ticks, " << waited.timing.landing_unread
          << " landed unread); the replay read " << replay.teleport_reads << " and "
          << replay.drop_reads);
  // Both jumps were made, and ended walking where they were sent.
  for (const Run* run : {&at_once, &unread, &waited, &replay}) {
    CHECK(run->drops == 3);
    CHECK(run->teleports == 2);
    CHECK(run->walking);
    CHECK(std::abs(run->feet.x - -250.0) < 1.0);
    CHECK(std::abs(run->feet.z - -400.0) < 1.0);
  }
  CHECK(!at_once.header.has_landings);
  CHECK(at_once.teleport_reads > 0);
  CHECK(at_once.drop_reads > 0);
  CHECK(!unread.header.has_landings);
  CHECK(unread.teleport_reads > 0);
  CHECK(unread.drop_reads > 0);
  // Who read a jump's ground is not the walk's: the same walk with the read-ahead and without.
  CHECK(unread.walk_hash == at_once.walk_hash);
  CHECK(unread.trajectory_hash == at_once.trajectory_hash);
  CHECK(waited.teleport_reads == 0);
  CHECK(waited.drop_reads == 0);
  CHECK(waited.timing.landing_unread == 0);
  REQUIRE(waited.header.has_landings);
  REQUIRE(waited.header.landings.size() == 2);
  CHECK(waited.timing.landing_waits == 2);
  for (const u32 ticks : waited.header.landings) {
    CHECK(ticks > 0);
    CHECK(ticks < 120);
  }
  // The replay lands where the recording did, its own reads on its thread notwithstanding.
  CHECK(replay.header.landings.size() == 2);
  CHECK(replay.walk_hash == waited.walk_hash);
  CHECK(replay.trajectory_hash == waited.trajectory_hash);
  CHECK(replay.teleport_reads + replay.drop_reads > 0);

  // A recording from before the bound (its header read back with no `landing_s`) lands every jump
  // at once on replay, with the read-ahead on and not given time: the walk it recorded.
  view::SessionHeader old;
  std::string read_error;
  REQUIRE_MESSAGE(view::session_from_json(view::session_to_json(at_once.header), old, &read_error),
                  read_error);
  CHECK(old.walk.landing_s == 0.0f);
  const Run old_replay = session_run(old, "96", false);
  CHECK(!old_replay.header.has_landings);
  CHECK(old_replay.walk_hash == at_once.walk_hash);
  CHECK(old_replay.trajectory_hash == at_once.trajectory_hash);

  // A recording that ends with the drop still waiting has no entry for it, and its replay holds
  // the drop to the end as the recording did rather than landing it at once.
  view::SessionHeader cut = header;
  cut.ticks = 424;
  const Run cut_live = session_run(cut, "96", true);
  CHECK(!cut_live.walking);
  CHECK(cut_live.header.landings.size() == 1);
  const Run cut_replay = session_run(cut_live.header, "0", false);
  CHECK(!cut_replay.walking);
  CHECK(cut_replay.drops == cut_live.drops);
  CHECK(cut_replay.walk_hash == cut_live.walk_hash);
  CHECK(cut_replay.trajectory_hash == cut_live.trajectory_hash);

  // A drop forgotten by a second `walk` (421, 423) and one on ground now resident (441): the
  // forgotten one is recorded as never landing, so the replay's drop at 421 does not take the
  // entry of the drop at 441 (0 ticks) and land at once where the recording flew on.
  events.clear();
  for (const u64 t : {400u, 421u, 423u, 441u}) {
    events.push_back(input::RawEvent{SimTick{t}, input::Source::Key, k_key_f, 1.0f, 0});
    events.push_back(input::RawEvent{SimTick{t + 1}, input::Source::Key, k_key_f, 0.0f, 0});
  }
  const Run forgot = session_run(header, "96", true);
  const Run forgot_replay = session_run(forgot.header, "0", false);
  MESSAGE("forgotten drop: landings "
          << forgot.header.landings.size() << ", the last "
          << (forgot.header.landings.empty() ? 0u : forgot.header.landings.back()));
  for (const Run* run : {&forgot, &forgot_replay}) {
    CHECK(run->drops == 3);
    CHECK(run->walking);
    CHECK(std::abs(run->feet.x - -250.0) < 1.0);
    CHECK(std::abs(run->feet.z - -400.0) < 1.0);
  }
  CHECK(forgot_replay.walk_hash == forgot.walk_hash);
  CHECK(forgot_replay.trajectory_hash == forgot.trajectory_hash);
  REQUIRE(forgot.header.landings.size() == 3);
  CHECK(forgot.header.landings[1] == view::k_landing_never);
  CHECK(forgot.header.landings[2] == 0);
}

// **A jump under the collision's own workers** (W239, T285; tileset.md, "A jump waits for its
// ground"): the jump case's session landing once read with `walk.collision.prefetch_tiles` at its
// default, the walker's collision built ahead on its workers as a person's is, beside the same
// session with the collision built on the tick (`prefetch_tiles` 0). The workers are parked with
// the sets' threads while a frame's ticks run and given the frames' rest after them
// (`Walker::pause_collision_ahead`), so which build each activation found is the case's, counted
// in ticks, never the scheduler's. The drop, whose wait builds the collision round its landing
// every tick it waits (`Walker::look_ahead`), takes every tile of its ring from a build a worker
// finished: none waited for, none made on the tick. The teleport waits walking where it was, so
// its ring's builds are handed over at its landing and the tick takes each as it finds it (here,
// parked, makes them itself). Neither reads a tile on the walker's thread, and the walk, its
// trajectory and the ticks each jump waited are the ones with the collision built on the tick.
TEST_CASE("walk: a jump under the collision's workers lands on the builds they finished") {
  const Ridge ridge;
  tunables::Tunable* ahead_m = tunables::find("walk.ground.ahead_m");
  tunables::Tunable* prefetch = tunables::find("walk.collision.prefetch_tiles");
  REQUIRE(ahead_m != nullptr);
  REQUIRE(prefetch != nullptr);
  const ResetTunable reset{ahead_m};
  const ResetTunable reset_prefetch{prefetch};
  const input::ActionMap map = view::default_fly_map();
  const Vector<input::RawEvent> events = jump_events();
  view::SessionHeader header = jump_header();
  header.walk.landing_s = 0.5f;
  prefetch->reset();  // the default a person runs
  const JumpRun workers = jump_session(ridge, *ahead_m, map, events, header, "96", true);
  REQUIRE(prefetch->set_from_text("0", nullptr));
  const JumpRun on_tick = jump_session(ridge, *ahead_m, map, events, header, "96", true);
  const Activations teleport = activations_between(workers.started, workers.before_drop);
  const Activations drop = activations_between(workers.before_drop, workers.timing);
  MESSAGE("under the collision's workers, the teleport's ring: "
          << teleport.all << " activations, " << teleport.ready << " ready, " << teleport.waited
          << " waited for, " << teleport.on_tick << " made on the tick; the drop's: " << drop.all
          << ", " << drop.ready << ", " << drop.waited << ", " << drop.on_tick
          << "; read on the walker's thread " << workers.teleport_reads << " and "
          << workers.drop_reads << "; the jumps waited " << workers.timing.landing_ticks
          << " ticks (" << on_tick.timing.landing_ticks << " with the collision on the tick)");
  for (const JumpRun* run : {&workers, &on_tick}) {
    CHECK(run->drops == 3);
    CHECK(run->teleports == 2);
    CHECK(run->walking);
    CHECK(std::abs(run->feet.x - -250.0) < 1.0);
    CHECK(std::abs(run->feet.z - -400.0) < 1.0);
  }
  CHECK(workers.teleport_reads == 0);
  CHECK(workers.drop_reads == 0);
  CHECK(workers.timing.landing_unread == 0);
  CHECK(workers.timing.landing_waits == 2);
  // The workers change neither a wait nor the walk.
  REQUIRE(workers.header.landings.size() == 2);
  REQUIRE(on_tick.header.landings.size() == 2);
  CHECK(workers.header.landings[0] == on_tick.header.landings[0]);
  CHECK(workers.header.landings[1] == on_tick.header.landings[1]);
  CHECK(workers.walk_hash == on_tick.walk_hash);
  CHECK(workers.trajectory_hash == on_tick.trajectory_hash);
  if (workers.collision == "physics") {
    // The mend under the default: the drop's ring built ahead while it waited.
    CHECK(drop.all > 0);
    CHECK(drop.ready == drop.all);
    CHECK(drop.waited == 0);
    CHECK(drop.on_tick == 0);
    // Parked, no build is running at a tick: each is ready or made there.
    CHECK(teleport.all > 0);
    CHECK(teleport.waited == 0);
    CHECK(teleport.ready + teleport.on_tick == teleport.all);
    CHECK(on_tick.timing.prefetched + on_tick.timing.prefetch_waits +
              on_tick.timing.prefetch_inline ==
          0);
  }
}

// ---- the walker held, not the frame (W200; scene_collision.md, "The walker held, not the frame")

namespace {

// When the collision's workers may run, four ticks a frame: always; between every two frames;
// between every eighth and the next, so that a tile first wanted in a frame is up to 32 ticks
// late; or never. Parked and let go like this, how late a build is belongs to the case, in ticks.
enum class Rest { free, each_frame, eighth_frame, never };

struct HeldWalk {
  view::WalkTiming started;  // after the session's start, whose own drop fills the first ring
  view::WalkTiming timing;
  view::SessionHeader header;
  u64 walk_hash = 0;
  u64 trajectory_hash = 0;
  WorldPos feet{};
  u64 held_seen = 0;   // held ticks the observer saw
  u64 held_moved = 0;  // of them, the feet not where the tick before left them
  u64 held_blind = 0;  // of them, the pitch not turned by the tick's mouse
  // Frames held on all their ticks after one held on all of its own, so that the run's first look
  // for tiles is behind them, and what this thread allocated in those frames' ticks.
  u32 still_frames = 0;
  u64 still_allocations = 0;
  std::string collision;
};

struct HeldWatch {
  const view::Walker* walker = nullptr;
  HeldWalk* out = nullptr;
  u64 held = 0;
  WorldPos feet{};
  f32 pitch = 0.0f;
};
bool same_place(const WorldPos& a, const WorldPos& b) {
  return a.x == b.x && a.y == b.y && a.z == b.z;
}
void watch_held(void* user, const view::FlySession& session, const input::InputState&) {
  HeldWatch& w = *static_cast<HeldWatch*>(user);
  const u64 held = w.walker->timing().held_ticks;
  if (held != w.held) {
    ++w.out->held_seen;
    if (!same_place(w.walker->feet(), w.feet)) ++w.out->held_moved;
    if (session.state().pitch == w.pitch) ++w.out->held_blind;
  }
  w.held = held;
  w.feet = w.walker->feet();
  w.pitch = session.state().pitch;
}

// Sprinting east at 40 m/s from the ridge's west for 800 ticks at 240 Hz, the mouse nodding a
// pixel up and a pixel down on alternate ticks, so the look turns on every one.
view::SessionHeader run_header(f32 hold_s) {
  view::SessionHeader header = jump_header();
  header.start.yaw = -1.5707963f;
  header.walk.sprint = 40.0f;
  header.walk.hold_s = hold_s;
  return header;
}
Vector<input::RawEvent> run_events() {
  constexpr u32 k_key_w = 26;
  constexpr u32 k_key_shift = 225;
  const u32 nod = static_cast<u32>(input::MouseAxisCode::Y);
  Vector<input::RawEvent> events;
  events.push_back(input::RawEvent{SimTick{1}, input::Source::Key, k_key_w, 1.0f, 0});
  events.push_back(input::RawEvent{SimTick{1}, input::Source::Key, k_key_shift, 1.0f, 0});
  for (u64 t = 1; t <= 800; ++t)
    events.push_back(input::RawEvent{SimTick{t}, input::Source::MouseAxis, nod,
                                     (t & 1) != 0 ? 1.0f : -1.0f, 0});
  return events;
}

// The run with nothing built before the ring wants it: no lead, and a reach a hundredth of a tile
// past the ring's, so every edge the walker crosses finds tiles nobody has begun. `ahead` false
// builds nothing ahead at all (`prefetch_tiles` 0).
HeldWalk held_walk(const Ridge& ridge, const view::SessionHeader& header, Rest rest,
                   bool ahead = true) {
  tunables::Tunable* ahead_m = tunables::find("walk.ground.ahead_m");
  tunables::Tunable* prefetch = tunables::find("walk.collision.prefetch_tiles");
  tunables::Tunable* lead = tunables::find("walk.collision.lead_s");
  REQUIRE(ahead_m != nullptr);
  REQUIRE(prefetch != nullptr);
  REQUIRE(lead != nullptr);
  const ResetTunable reset_ahead{ahead_m};
  const ResetTunable reset_prefetch{prefetch};
  const ResetTunable reset_lead{lead};
  REQUIRE(ahead_m->set_from_text("0", nullptr));
  REQUIRE(prefetch->set_from_text(ahead ? "0.01" : "0", nullptr));
  REQUIRE(lead->set_from_text("0", nullptr));
  const input::ActionMap map = view::default_fly_map();
  const Vector<input::RawEvent> events = run_events();
  HeldWalk out;
  std::string why;
  view::Walker walker;
  REQUIRE_MESSAGE(walker.start(header.walk, header.params.tick_hz, ridge.scene, &why, nullptr),
                  why);
  REQUIRE(walker.available());
  out.collision = walker.collision();
  view::FlySession session;
  session.set_walker(&walker);
  HeldWatch watch{&walker, &out};
  session.set_tick_observer(&watch_held, &watch);
  REQUIRE_MESSAGE(session.start(map, header, &why), why);
  REQUIRE(session.walking());
  walker.settle_collision_ahead();
  out.started = walker.timing();
  watch.feet = walker.feet();
  watch.pitch = session.state().pitch;
  walker.pause_collision_ahead(rest != Rest::free);
  u32 cursor = 0;
  u32 frame = 0;
  bool frame_held = false;
  for (u64 t = 4; t <= header.ticks; t += 4) {
    const u64 held = walker.timing().held_ticks;
    const u64 allocated = mem::allocations_on_thread();
    cursor = session.run(std::span<const input::RawEvent>(events.data(), events.size()), cursor,
                         SimTick{t});
    const u64 made = mem::allocations_on_thread() - allocated;
    const bool all_held = walker.timing().held_ticks - held == 4;
    if (frame_held && all_held) {
      ++out.still_frames;
      out.still_allocations += made;
    }
    frame_held = all_held;
    ++frame;
    if (rest == Rest::each_frame || (rest == Rest::eighth_frame && frame % 8 == 0)) {
      walker.pause_collision_ahead(false);
      walker.settle_collision_ahead();
      walker.pause_collision_ahead(true);
    }
  }
  walker.pause_collision_ahead(false);
  out.timing = walker.timing();
  out.header = session.header();
  out.walk_hash = walker.stats().hash;
  out.trajectory_hash = session.trajectory().hash;
  out.feet = walker.feet();
  return out;
}

// A header as a log keeps it: written and read back.
view::SessionHeader through_json(const view::SessionHeader& header) {
  view::SessionHeader back;
  std::string error;
  REQUIRE_MESSAGE(view::session_from_json(view::session_to_json(header), back, &error), error);
  return back;
}

u64 ticks_of(const view::SessionHeader& header) {
  u64 ticks = 0;
  for (const view::HoldRun& run : header.holds)
    ticks += run.ticks;
  return ticks;
}

void check_same_walk(const HeldWalk& a, const HeldWalk& b) {
  CHECK(a.walk_hash == b.walk_hash);
  CHECK(a.trajectory_hash == b.trajectory_hash);
  CHECK(same_place(a.feet, b.feet));
  CHECK(a.timing.held_ticks == b.timing.held_ticks);
}

}  // namespace

// **A run over tiles that come late: no tick blocks, and a replay holds where the recording did**
// (W200). The workers are let go between every eighth frame and the next, so each edge crossed
// finds its tiles unbuilt for up to 32 ticks. Live, the walker stands on those ticks, its feet
// where they were and its look turning, and every activation takes a finished build: by the
// consumer's own counts none waited and none built. Its replays, the header through JSON, hold on
// the same ticks with the workers given every frame, given no frame, left to run as they like and
// with nothing built ahead: the same walk, trajectory and feet to the bit. Red when a held tick
// moves the walker or drops the look, when a step is taken into an unbuilt tile, or when a replay
// decides a hold by its own builds. Without the physics capability there is no ring and no hold.
TEST_CASE("walk: a walker is held for a late tile, and a replay holds on the same ticks") {
  const Ridge ridge;
  const HeldWalk live = held_walk(ridge, run_header(0.5f), Rest::eighth_frame);
  const Activations took = activations_between(live.started, live.timing);
  MESSAGE("held " << live.timing.held_ticks << " of 800 ticks in " << live.timing.hold_runs
                  << " runs over " << live.feet.x + 300.0 << " m; " << took.all << " activations, "
                  << took.ready << " ready, " << took.waited << " waited for, " << took.on_tick
                  << " made on the tick");
  REQUIRE(live.header.has_holds);
  CHECK(live.feet.x > -260.0);
  CHECK(live.timing.held_ticks == ticks_of(live.header));
  CHECK(live.timing.hold_runs == live.header.holds.size());
  CHECK(live.timing.steps + live.timing.held_ticks == 800);
  CHECK(live.timing.holds_expired == 0);
  CHECK(live.timing.held_landing_ticks == 0);
  CHECK(live.held_seen == live.timing.held_ticks);
  CHECK(live.held_moved == 0);
  CHECK(live.held_blind == 0);
  if (live.collision == "physics") {
    CHECK(live.timing.hold_runs > 0);
    CHECK(took.all > 0);
    CHECK(took.ready == took.all);
    CHECK(took.waited == 0);
    CHECK(took.on_tick == 0);
  } else {
    CHECK(live.timing.held_ticks == 0);
  }
  const view::SessionHeader recorded = through_json(live.header);
  REQUIRE(recorded.has_holds);
  REQUIRE(recorded.holds.size() == live.header.holds.size());
  for (u32 i = 0; i < recorded.holds.size(); ++i) {
    CHECK(recorded.holds[i].tick == live.header.holds[i].tick);
    CHECK(recorded.holds[i].ticks == live.header.holds[i].ticks);
  }
  const HeldWalk fast = held_walk(ridge, recorded, Rest::each_frame);
  const HeldWalk slow = held_walk(ridge, recorded, Rest::never);
  const HeldWalk loose = held_walk(ridge, recorded, Rest::free);
  const HeldWalk none = held_walk(ridge, recorded, Rest::each_frame, false);
  for (const HeldWalk* replay : {&fast, &slow, &loose, &none}) {
    check_same_walk(live, *replay);
    CHECK(replay->timing.holds_expired == 0);
    CHECK(replay->held_moved == 0);
  }
  if (live.collision == "physics") {
    // The slow replay's tiles were built on its ticks, which the recording's hold did not wait for.
    CHECK(activations_between(slow.started, slow.timing).on_tick > 0);
  }
}

// **Off, nothing of it is there** (W200): the same run with `hold_s` 0 and the workers never let
// go. No tick is held, the counters are zero, the walk block names neither field, and no tile is
// taken finished: each is made on the tick that wants it, as in every walk before the field. Its
// recording replays to the same walk with the workers given time. Red when a header without
// `hold_s` holds, or an old log reads otherwise.
TEST_CASE("walk: with no hold the walk is the one it always was") {
  const Ridge ridge;
  const HeldWalk off = held_walk(ridge, run_header(0.0f), Rest::never);
  CHECK(!off.header.has_holds);
  CHECK(off.header.holds.empty());
  CHECK(off.timing.hold_runs == 0);
  CHECK(off.timing.held_ticks == 0);
  CHECK(off.timing.held_landing_ticks == 0);
  CHECK(off.timing.holds_expired == 0);
  CHECK(off.timing.steps == 800);
  const JsonValue written = view::session_to_json(off.header);
  const JsonValue* walk = written.find("walk");
  REQUIRE(walk != nullptr);
  CHECK(walk->find("hold_s") == nullptr);
  CHECK(walk->find("holds") == nullptr);
  if (off.collision == "physics") {
    // (`on_tick` counts only the tiles a build was waiting for, so it is not all of them here.)
    const Activations took = activations_between(off.started, off.timing);
    CHECK(took.all > 0);
    CHECK(took.ready + took.waited == 0);
  }
  const view::SessionHeader old = through_json(off.header);
  CHECK(old.walk.hold_s == 0.0f);
  check_same_walk(off, held_walk(ridge, old, Rest::each_frame));
}

// **A tile nobody ever builds ends the hold at its bound** (W200): the workers never let go. Each
// run is `hold_s` long, 15 ticks here, and no longer; the step after it builds the tile on the
// tick, as every step did before, so the walker goes on, and the expiries are counted. The replay,
// its workers given every frame, holds as long each time. A frame that goes on being held allocates
// nothing: the run is the header's reserved list, and the tiles were begun on its first tick. Red
// when a hold can outlast its bound, when the walker stays where a tile never came, or when a held
// tick allocates every time.
TEST_CASE("walk: a hold ends at its bound where a tile is never built") {
  const Ridge ridge;
  const HeldWalk stuck = held_walk(ridge, run_header(0.0625f), Rest::never);
  const Activations took = activations_between(stuck.started, stuck.timing);
  MESSAGE("held " << stuck.timing.held_ticks << " ticks in " << stuck.timing.hold_runs << " runs, "
                  << stuck.timing.holds_expired << " to the bound, over " << stuck.feet.x + 300.0
                  << " m");
  for (const view::HoldRun& run : stuck.header.holds)
    CHECK(run.ticks <= 15);
  CHECK(stuck.feet.x > -260.0);
  if (stuck.collision == "physics") {
    CHECK(stuck.timing.holds_expired > 0);
    CHECK(took.all > 0);
    CHECK(took.on_tick == took.all);
    CHECK(stuck.still_frames > 0);
    CHECK(stuck.still_allocations == 0);
  } else {
    CHECK(stuck.timing.held_ticks == 0);
  }
  check_same_walk(stuck, held_walk(ridge, through_json(stuck.header), Rest::each_frame));
}

// **A jump under a hold waits for its collision too** (W200): the jump case's teleport and drop,
// the teleport asked in the middle of a frame (tick 102), so the workers have not run when its
// first ticks come. The walker stands while it waits, and both rings are taken whole from finished
// builds, where the case before this one makes a teleport's on the tick. The replay lands each on
// the recorded tick and holds the same ticks. Red when a teleport lands on tiles still building.
TEST_CASE("walk: a teleport under a hold lands on the builds its workers finished") {
  const Ridge ridge;
  tunables::Tunable* ahead_m = tunables::find("walk.ground.ahead_m");
  REQUIRE(ahead_m != nullptr);
  const ResetTunable reset{ahead_m};
  const input::ActionMap map = view::default_fly_map();
  const Vector<input::RawEvent> events = jump_events();
  view::SessionHeader header = jump_header();
  header.walk.landing_s = 0.5f;
  header.walk.hold_s = 0.5f;
  const JumpRun live = jump_session(ridge, *ahead_m, map, events, header, "96", true, 102);
  const Activations teleport = activations_between(live.started, live.before_drop);
  const Activations drop = activations_between(live.before_drop, live.timing);
  MESSAGE("the teleport's ring: " << teleport.all << " activations, " << teleport.ready
                                  << " ready; the drop's: " << drop.all << ", " << drop.ready
                                  << "; held " << live.timing.held_landing_ticks
                                  << " ticks for the teleport");
  CHECK(live.teleports == 2);
  CHECK(live.drops == 3);
  CHECK(live.walking);
  CHECK(live.timing.held_landing_ticks > 0);
  CHECK(live.timing.held_ticks == live.timing.held_landing_ticks);
  CHECK(live.timing.holds_expired == 0);
  CHECK(live.header.holds.empty());  // the landings' entries say these ticks
  REQUIRE(live.header.landings.size() == 2);
  if (live.collision == "physics") {
    CHECK(teleport.all > 0);
    CHECK(teleport.ready == teleport.all);
    CHECK(drop.all > 0);
    CHECK(drop.ready == drop.all);
  }
  const JumpRun replay =
      jump_session(ridge, *ahead_m, map, events, through_json(live.header), "0", false, 102);
  CHECK(replay.walk_hash == live.walk_hash);
  CHECK(replay.trajectory_hash == live.trajectory_hash);
  CHECK(replay.timing.held_ticks == live.timing.held_ticks);
}

// **The ground read is not enough** (W200): the same jumps with the collision's workers parked for
// the whole session, so each jump's ground is resident within a frame or so and its ring is never
// built ahead. Each waits the whole bound, half a second of ticks, and the bound is counted. The
// case before this one cannot say it: there the builds are finished as soon as the ground is read.
// Red when a jump lands on its ground alone.
TEST_CASE("walk: a teleport under a hold waits to its bound for a ring that is never built") {
  const Ridge ridge;
  tunables::Tunable* ahead_m = tunables::find("walk.ground.ahead_m");
  REQUIRE(ahead_m != nullptr);
  const ResetTunable reset{ahead_m};
  const input::ActionMap map = view::default_fly_map();
  const Vector<input::RawEvent> events = jump_events();
  view::SessionHeader header = jump_header();
  header.walk.landing_s = 0.5f;
  header.walk.hold_s = 0.5f;
  const JumpRun live = jump_session(ridge, *ahead_m, map, events, header, "96", true, 102, false);
  REQUIRE(live.header.landings.size() == 2);
  MESSAGE("the jumps waited " << live.header.landings[0] << " and " << live.header.landings[1]
                              << " ticks, " << live.timing.holds_expired << " waits to the bound");
  CHECK(live.teleports == 2);
  CHECK(live.walking);
  if (live.collision == "physics") {
    CHECK(live.header.landings[0] == 120u);
    CHECK(live.header.landings[1] == 120u);
    CHECK(live.timing.holds_expired >= 2);
  }
}

// **A held walker is exactly where it was, in the air too** (W200): two walkers jump; one is held
// for 100 ticks on the way up and the other is not. No gravity acts on a held tick, so after as
// many steps they are the same walker to the bit. Red when anything of the walk's state moves on a
// held tick.
TEST_CASE("walk: a walker held in the air falls on from where it was") {
  const Ridge ridge;
  tunables::Tunable* prefetch = tunables::find("walk.collision.prefetch_tiles");
  REQUIRE(prefetch != nullptr);
  const ResetTunable reset{prefetch};
  REQUIRE(prefetch->set_from_text("0", nullptr));
  struct End {
    u64 hash = 0;
    WorldPos feet{};
  };
  const auto jump = [&](u32 held) {
    std::string why;
    view::Walker walker;
    REQUIRE_MESSAGE(walker.start(view::WalkParams{}, 240, ridge.scene, &why, nullptr), why);
    (void)walker.drop(WorldPos{-300.0, 60.0, 0.0});
    view::WalkInput in;
    for (u32 i = 0; i < 20; ++i)
      (void)walker.step(in);
    const f64 ground = walker.feet().y;
    in.jump = true;
    (void)walker.step(in);
    in.jump = false;
    for (u32 i = 0; i < 20; ++i)
      (void)walker.step(in);
    CHECK(walker.feet().y > ground + 0.1);
    const u64 before = walker.stats().hash;
    const WorldPos feet = walker.feet();
    for (u32 i = 0; i < held; ++i)
      (void)walker.hold_still(i == 0 ? view::WalkHold::first : view::WalkHold::goes_on);
    CHECK(walker.stats().hash == before);
    CHECK(same_place(walker.feet(), feet));
    CHECK(walker.timing().held_ticks == held);
    for (u32 i = 0; i < 300; ++i)
      (void)walker.step(in);
    return End{walker.stats().hash, walker.feet()};
  };
  const End straight = jump(0);
  const End held = jump(100);
  CHECK(held.hash == straight.hash);
  CHECK(same_place(held.feet, straight.feet));
}

// **The bound's tunable, and a header that lies about its holds** (W200): the walk block a live
// session starts from reads `walk.collision.hold_s` (where the build has a collision to hold for),
// and a `holds` list without the bound, out of order, over itself or with an empty run is refused
// with its reason rather than replayed as something else.
TEST_CASE("walk: a header's holds are read whole or refused") {
  tunables::Tunable* hold_s = tunables::find("walk.collision.hold_s");
  REQUIRE(hold_s != nullptr);
  const ResetTunable reset{hold_s};
  CHECK(view::walk_params_from_tunables().hold_s == 0.0f);
  REQUIRE(hold_s->set_from_text("2", nullptr));
  // The collision's own tunables are there only where a build links it, and so is a hold.
  const bool collides = tunables::find("walk.collision.spacing_m") != nullptr;
  CHECK(view::walk_params_from_tunables().hold_s == (collides ? 2.0f : 0.0f));
  view::SessionHeader header = run_header(2.0f);
  header.has_holds = true;
  header.holds.push_back(view::HoldRun{10, 5});
  header.holds.push_back(view::HoldRun{15, 1});
  CHECK(ticks_of(through_json(header)) == 6);
  const auto refused = [](const view::SessionHeader& bad) {
    view::SessionHeader back;
    std::string error;
    const bool ok = view::session_from_json(view::session_to_json(bad), back, &error);
    return !ok && !error.empty();
  };
  view::SessionHeader over = header;
  over.holds[1].tick = 14;
  CHECK(refused(over));
  view::SessionHeader empty = header;
  empty.holds[0].ticks = 0;
  CHECK(refused(empty));
  view::SessionHeader unbounded = header;
  unbounded.walk.hold_s = 0.0f;
  CHECK(refused(unbounded));
}
