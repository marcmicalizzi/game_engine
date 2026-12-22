// The resident cluster structure cache's keys for the meshes that arrive with a tile (roadmap R434;
// rt_cache_tiles.h; docs/subsystems/renderer.md, "A tile's mesh in the cache"), off any device: the
// sizes with the switch off are the load's alone, what a frame is handed after an admission and a
// retirement, the list handed again after a frame that failed and only then, the runs disjoint
// however many there are, and the instances that name a slot counted whichever of the two leaves
// first. What the card does with the list is mesh_room_tests.cpp's.

#include <domain/gfx/cluster_acceleration.h>
#include <systems/renderer/rt_cache_tiles.h>
#include <systems/renderer/rt_capacity.h>

#include <doctest/doctest.h>

using namespace engine;
using namespace engine::renderer;

namespace {

// Four mesh slots over an arena of 1,000 clusters at 5,000, keyed after a load of 300.
RtCacheTiles::Room small_room() {
  RtCacheTiles::Room room;
  room.first_mesh = 7;
  room.slots = 4;
  room.first_cluster = 5000;
  room.clusters = 1000;
  return room;
}

constexpr u32 k_load = 300;

}  // namespace

TEST_CASE("rt cache tiles: off, the cache asks the slots and keys the load alone asks") {
  constexpr u64 k_slot = 8832;  // bytes a slot on the RTX 5090 with micromaps (T129)
  for (const u64 load : {u64{1}, u64{300}, u64{101989}}) {
    CAPTURE(load);
    CHECK(rt_cache_tile_clusters(0, load, 50000) == 0);
    CHECK(rt_cache_tile_slots(0, 50000, k_slot) == 0);
    CHECK(rt_cache_slots_asked(0, load, 0, k_slot) == 2 * load + 1);  // the rule before R434
  }
  // On, with no room or with one, and with no mesh of the load served: the room's keys, and slots
  // of the asked memory up to both forms of every cluster of the room.
  CHECK(rt_cache_tile_clusters(64, 300, 0) == 0);
  CHECK(rt_cache_tile_clusters(64, 300, 50000) == 50000);
  CHECK(rt_cache_tile_clusters(64, 0, 50000) == 50000);
  CHECK(rt_cache_tile_slots(64, 50000, k_slot) == (u64{64} << 20) / k_slot);
  CHECK(rt_cache_tile_slots(64, 100, k_slot) == 200);
  CHECK(rt_cache_slots_asked(64, 0, 100, k_slot) == 201);
  CHECK(rt_cache_slots_asked(64, 300, 100, k_slot) == 801);
  // A room whose keys would reach the marks gets none, and the load keeps its own.
  constexpr u32 k_most = 0xfff00000u / gfx::k_cluster_cache_forms;
  CHECK(rt_cache_tile_clusters(64, 300, k_most - 300) == k_most - 300);
  CHECK(rt_cache_tile_clusters(64, 300, k_most - 299) == 0);

  RtCacheTiles off;
  CHECK_FALSE(off.on());
  CHECK(off.clusters() == 0);
  CHECK(off.admit(7, 5000, 10) == ~0u);
  off.retire(7, 5000, 10);
  off.name(7, true);
  CHECK(off.named(7) == 0);
  CHECK(off.hand() == nullptr);
}

TEST_CASE("rt cache tiles: a mesh's keys are its run's, and its going empties them") {
  RtCacheTiles tiles;
  tiles.lay_out(small_room(), k_load);
  REQUIRE(tiles.on());
  CHECK(tiles.hand() == nullptr);           // nothing came or went
  CHECK(tiles.admit(6, 5000, 10) == ~0u);   // the load's or a ring's mesh, not the room's
  CHECK(tiles.admit(11, 5000, 10) == ~0u);  // past the room
  CHECK(tiles.admit(7, 5000, 0) == ~0u);    // no cluster to key
  CHECK(tiles.hand() == nullptr);

  // It came: its word, and nothing to forget.
  CHECK(tiles.admit(8, 5020, 30) == k_load + 20);
  const RtCacheTiles::Forgets* now = tiles.hand();
  REQUIRE(now != nullptr);
  CHECK(now->runs.empty());
  REQUIRE(now->bases.size() == 1);
  CHECK(now->bases[0].mesh == 8);
  CHECK(now->bases[0].base == k_load + 20);
  // A recording that failed says so and the next is handed the same; one that does not ends it.
  tiles.repeat();
  now = tiles.hand();
  REQUIRE(now != nullptr);
  REQUIRE(now->bases.size() == 1);
  CHECK(now->bases[0].base == k_load + 20);
  CHECK(tiles.hand() == nullptr);

  // It went and another took its slot and part of its run, between two frames: the whole of the
  // first's run is forgotten and the slot's word is the second's, once.
  tiles.retire(8, 5020, 30);
  CHECK(tiles.admit(8, 5020, 12) == k_load + 20);
  now = tiles.hand();
  REQUIRE(now != nullptr);
  REQUIRE(now->runs.size() == 1);
  CHECK(now->runs[0].first == k_load + 20);
  CHECK(now->runs[0].count == 30);
  REQUIRE(now->bases.size() == 1);
  CHECK(now->bases[0].base == k_load + 20);

  // What comes or goes after a frame took the list is the next frame's alone: the run that frame
  // forgot is not in it, or the mesh that stands there now would be built again.
  CHECK(tiles.admit(9, 5100, 8) == k_load + 100);
  now = tiles.hand();
  REQUIRE(now != nullptr);
  CHECK(now->runs.empty());
  REQUIRE(now->bases.size() == 1);
  CHECK(now->bases[0].mesh == 9);
  // ... and after a frame that failed it is both.
  tiles.retire(9, 5100, 8);
  REQUIRE(tiles.hand() != nullptr);
  tiles.repeat();
  tiles.retire(8, 5020, 12);
  now = tiles.hand();
  REQUIRE(now != nullptr);
  CHECK(now->runs.size() == 2);
  CHECK(now->bases.size() == 2);

  // A second retirement of a slot with no served mesh changes nothing.
  tiles.retire(8, 5020, 12);
  CHECK(tiles.hand() == nullptr);
}

TEST_CASE("rt cache tiles: the runs a frame forgets are disjoint, however many") {
  RtCacheTiles tiles;
  tiles.lay_out(small_room(), k_load);
  const auto come_and_go = [&tiles](u32 mesh, u32 first, u32 count) {
    REQUIRE(tiles.admit(mesh, first, count) != ~0u);
    tiles.retire(mesh, first, count);
  };
  // The list as a frame would be handed it, and left as it was.
  const auto listed = [&tiles]() {
    const RtCacheTiles::Forgets* list = tiles.hand();
    tiles.repeat();
    return list;
  };
  // Apart, then one that joins them, then the same again.
  come_and_go(7, 5000, 10);
  come_and_go(8, 5020, 10);
  REQUIRE(listed() != nullptr);
  CHECK(listed()->runs.size() == 2);
  come_and_go(9, 5010, 10);
  REQUIRE(listed()->runs.size() == 1);
  CHECK(listed()->runs[0].first == k_load);
  CHECK(listed()->runs[0].count == 30);
  come_and_go(7, 5005, 5);
  REQUIRE(listed()->runs.size() == 1);
  CHECK(listed()->runs[0].count == 30);

  // Frames that record no cache keep the list: past a run a slot it is one run over them all, so
  // every key a retired mesh had is still in it and the list never grows.
  for (u32 k = 0; k < 40; ++k)
    come_and_go(7 + k % 4, 5100 + (k * 7 % 40) * 20, 10);
  const RtCacheTiles::Forgets* now = tiles.hand();
  REQUIRE(now != nullptr);
  CHECK(now->runs.size() <= 4);
  CHECK(now->bases.size() == 3 + 1);  // one a slot
  u32 end = 0;
  for (u32 r = 0; r < now->runs.size(); ++r) {
    const bool apart = r == 0 || now->runs[r].first > end;  // and in order
    CHECK(apart);
    end = now->runs[r].first + now->runs[r].count;
  }
  const auto covered = [&now](u32 key) {
    for (const RtCacheTiles::Run& run : now->runs) {
      if (key >= run.first && key < run.first + run.count) return true;
    }
    return false;
  };
  CHECK(covered(k_load + 29));
  u32 missed = 0;
  for (u32 k = 0; k < 40; ++k) {
    for (u32 c = 0; c < 10; ++c)
      missed += covered(k_load + 100 + k * 20 + c) ? 0u : 1u;
  }
  CHECK(missed == 0);
}

TEST_CASE("rt cache tiles: the instances that name a slot outlive its mesh") {
  RtCacheTiles tiles;
  tiles.lay_out(small_room(), k_load);
  tiles.name(9, true);  // before a mesh is in
  tiles.name(9, true);
  tiles.name(3, true);  // a mesh of the load's: not the room's to count
  CHECK(tiles.named(9) == 2);
  CHECK(tiles.named(3) == 0);
  REQUIRE(tiles.admit(9, 5000, 10) != ~0u);
  tiles.retire(9, 5000, 10);
  CHECK(tiles.named(9) == 2);  // the mesh left first
  tiles.name(9, false);
  CHECK(tiles.named(9) == 1);
  tiles.forget_names();
  CHECK(tiles.named(9) == 0);
}
