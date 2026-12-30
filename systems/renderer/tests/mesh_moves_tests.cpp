// The mesh room's compaction, planned (mesh_moves.h; docs/subsystems/renderer.md, "The arena
// compacts"; roadmap R222). No device: which resident runs a plan slides together, that it never
// moves more than its bound or a run a copy not yet recorded writes, and that applying plans until
// one says `made` leaves the run asked for, over arenas laid out by a counter's arithmetic.

#include <systems/renderer/mesh_moves.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <span>

using namespace engine;
using namespace engine::renderer;

namespace {

std::span<const MeshPlace> places(const Vector<MeshPlace>& v) { return {v.data(), v.size()}; }
std::span<const ClusterRun> runs(const Vector<ClusterRun>& v) { return {v.data(), v.size()}; }

// The longest free run between the residents, which are sorted.
u64 longest_free(const ClusterRun& arena, const Vector<MeshPlace>& residents) {
  u64 end = arena.first;
  u64 longest = 0;
  for (const MeshPlace& place : residents) {
    longest = std::max(longest, place.first - end);
    end = place.first + place.count;
  }
  return std::max(longest, arena.first + arena.count - end);
}

// The plan's moves applied in order; every one must be a slide towards the front that lands on
// nothing but free clusters and the mesh's own.
void apply(const ClusterRun& arena, Vector<MeshPlace>& residents, const Vector<MeshMove>& moves) {
  for (const MeshMove& move : moves) {
    bool named = false;
    for (u32 r = 0; r < residents.size(); ++r) {
      if (residents[r].slot != move.slot) continue;
      named = true;
      CHECK(residents[r].first == move.from);
      CHECK(residents[r].count == move.count);
      CHECK(move.to < move.from);
      const u64 floor = r == 0 ? arena.first : residents[r - 1].first + residents[r - 1].count;
      CHECK(move.to >= floor);
      residents[r].first = move.to;
    }
    CHECK(named);
  }
}

u64 moved_clusters(const Vector<MeshMove>& moves) {
  u64 total = 0;
  for (const MeshMove& move : moves)
    total += move.count;
  return total;
}

}  // namespace

TEST_CASE("mesh moves: the cheapest window is slid to its start") {
  // Free 5, A 10, free 5, B 3, free 5, C 10, free 2: a run of 10 is made by B's three clusters.
  const ClusterRun arena{100, 40};
  Vector<MeshPlace> residents;
  residents.push_back(MeshPlace{7, 105, 10});
  residents.push_back(MeshPlace{2, 120, 3});
  residents.push_back(MeshPlace{9, 128, 10});
  Vector<MeshMove> moves;
  moves.reserve(16);
  CHECK(plan_mesh_moves(arena, places(residents), {}, 10, 64, moves) == MeshRun::made);
  REQUIRE(moves.size() == 1);
  CHECK(moves[0].slot == 2);
  CHECK(moves[0].from == 120);
  CHECK(moves[0].to == 115);
  CHECK(moves[0].count == 3);
  apply(arena, residents, moves);
  CHECK(longest_free(arena, residents) == 10);
}

TEST_CASE("mesh moves: a free run long enough moves nothing, and a short total has no plan") {
  const ClusterRun arena{0, 30};
  Vector<MeshPlace> residents;
  residents.push_back(MeshPlace{0, 4, 10});
  residents.push_back(MeshPlace{1, 20, 5});
  Vector<MeshMove> moves;
  moves.reserve(16);
  CHECK(plan_mesh_moves(arena, places(residents), {}, 6, 64, moves) == MeshRun::made);
  CHECK(moves.empty());
  // 15 free in all.
  CHECK(plan_mesh_moves(arena, places(residents), {}, 15, 64, moves) == MeshRun::made);
  CHECK(moves.size() == 2);
  CHECK(plan_mesh_moves(arena, places(residents), {}, 16, 64, moves) == MeshRun::none);
  CHECK(moves.empty());
}

TEST_CASE("mesh moves: a mesh past the bound is never moved, and the bound cuts a plan short") {
  const ClusterRun arena{0, 40};
  Vector<MeshPlace> residents;
  residents.push_back(MeshPlace{0, 5, 10});
  residents.push_back(MeshPlace{1, 20, 10});
  Vector<MeshMove> moves;
  moves.reserve(16);
  CHECK(plan_mesh_moves(arena, places(residents), {}, 20, 9, moves) == MeshRun::none);
  CHECK(moves.empty());
  // Ten a gap: the first mesh now, the second next time.
  CHECK(plan_mesh_moves(arena, places(residents), {}, 20, 10, moves) == MeshRun::moving);
  REQUIRE(moves.size() == 1);
  CHECK(moves[0].slot == 0);
  apply(arena, residents, moves);
  CHECK(plan_mesh_moves(arena, places(residents), {}, 20, 10, moves) == MeshRun::made);
  REQUIRE(moves.size() == 1);
  CHECK(moves[0].slot == 1);
  apply(arena, residents, moves);
  CHECK(longest_free(arena, residents) == 20);
}

TEST_CASE("mesh moves: the list's room bounds a plan, which never grows it") {
  const ClusterRun arena{0, 200};
  Vector<MeshPlace> residents;
  for (u32 r = 0; r < 60; ++r)
    residents.push_back(MeshPlace{r, 1 + u64{r} * 3, 2});
  Vector<MeshMove> moves;
  moves.reserve(1);
  const u32 capacity = moves.capacity();
  REQUIRE(capacity < 60);
  CHECK(plan_mesh_moves(arena, places(residents), {}, 80, 1000, moves) == MeshRun::moving);
  CHECK(moves.size() == capacity);
  CHECK(moves.capacity() == capacity);
}

TEST_CASE("mesh moves: nothing a copy not yet recorded writes is moved or landed on") {
  const ClusterRun arena{0, 40};
  Vector<MeshPlace> residents;
  residents.push_back(MeshPlace{0, 5, 5});
  residents.push_back(MeshPlace{1, 15, 5});
  residents.push_back(MeshPlace{2, 25, 10});
  Vector<MeshMove> moves;
  moves.reserve(16);
  CHECK(plan_mesh_moves(arena, places(residents), {}, 10, 64, moves) == MeshRun::made);
  REQUIRE(moves.size() == 1);
  CHECK(moves[0].slot == 0);
  // Mesh 0 was admitted this gap: the window over mesh 1 instead.
  Vector<ClusterRun> written;
  written.push_back(ClusterRun{5, 5});
  CHECK(plan_mesh_moves(arena, places(residents), runs(written), 10, 64, moves) == MeshRun::made);
  REQUIRE(moves.size() == 1);
  CHECK(moves[0].slot == 1);
  // A run written in front of mesh 1 this gap, whose mesh is gone again. Its copies went with it
  // (R441), and the run is in no plan until the frame all the same. What is left is mesh 2's
  // window.
  written.push_back(ClusterRun{12, 2});
  CHECK(plan_mesh_moves(arena, places(residents), runs(written), 10, 64, moves) == MeshRun::made);
  REQUIRE(moves.size() == 1);
  CHECK(moves[0].slot == 2);
  written.push_back(ClusterRun{38, 1});
  CHECK(plan_mesh_moves(arena, places(residents), runs(written), 10, 64, moves) == MeshRun::none);
}

TEST_CASE("mesh moves: over many arenas, plans applied until made leave the run asked for") {
  Vector<MeshPlace> residents;
  Vector<MeshMove> moves;
  moves.reserve(256);
  u32 made = 0;
  u32 refused = 0;
  u32 rounds_most = 0;
  u32 state = 0x9e37'79b9u;
  const auto next = [&](u32 below) {
    state = state * 1664525u + 1013904223u;
    return (state >> 16) % below;
  };
  for (u32 arena_index = 0; arena_index < 400; ++arena_index) {
    residents.clear();
    const u64 first = next(1000);
    u64 end = first;
    u64 free = 0;
    const u32 count = 1 + next(40);
    for (u32 r = 0; r < count; ++r) {
      const u64 gap = next(3) == 0 ? 0 : next(30);
      const u64 clusters = 1 + next(60);
      residents.push_back(MeshPlace{1000 - r, end + gap, clusters});
      free += gap;
      end += gap + clusters;
    }
    const u64 tail = next(30);
    free += tail;
    const ClusterRun arena{first, end + tail - first};
    const u64 wanted = 1 + next(90);
    const u64 bound = 60 + next(60);  // every mesh here may be moved
    MeshRun answer = MeshRun::none;
    u32 rounds = 0;
    do {
      answer = plan_mesh_moves(arena, places(residents), {}, wanted, bound, moves);
      CHECK(moved_clusters(moves) <= bound);
      if (answer == MeshRun::none) CHECK(moves.empty());
      if (answer == MeshRun::moving) REQUIRE_FALSE(moves.empty());
      apply(arena, residents, moves);
      ++rounds;
    } while (answer == MeshRun::moving && rounds < 200);
    REQUIRE(answer != MeshRun::moving);
    // With nothing in the way, a run is made exactly when the free total holds it.
    CHECK((answer == MeshRun::made) == (free >= wanted));
    if (answer == MeshRun::made) {
      CHECK(longest_free(arena, residents) >= wanted);
      ++made;
    } else {
      ++refused;
    }
    rounds_most = std::max(rounds_most, rounds);
  }
  MESSAGE(made << " runs made, " << refused << " refused, " << rounds_most
               << " rounds at the most for one");
  CHECK(made > 0);
  CHECK(refused > 0);
}
