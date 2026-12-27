// A mesh a kilometre across under a block of facades (W272; docs/subsystems/scene_collision.md,
// "A mesh a kilometre across"; the Toronto proof of concept's gaps G-T76 and G-T37). The city's
// ground, streets and rail are each one imported mesh about a kilometre wide, binned on every 32 m
// tile it reaches; until W272 every held tile's compound held its whole proxy, which the debug draw
// walked a tile at a time (so a frame drew nothing) and a landing built whole. No device and no
// window: the scene is facade_fixture.h's block and its sheet, a twenty-fifth of a city mesh's
// density, so the cases run in seconds in a debug build; the city's density is the bench's
// (`scene_collision.landing_kilometre`).

#include <core/jobs/job_system.h>
#include <core/log/log.h>
#include <core/time/time.h>
#include <domain/gfx/cluster_cull.h>
#include <domain/physics/character.h>
#include <domain/physics/physics.h>
#include <systems/renderer/scene.h>
#include <systems/scene_collision/collision_draw.h>
#include <systems/scene_collision/proxy_source.h>
#include <systems/scene_collision/scene_collision.h>
#include <systems/world/world.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <facade_fixture.h>
#include <limits>
#include <span>
#include <string>
#include <thread>

using namespace engine;
using namespace engine::scene_collision;

namespace {

world::RingParams block_ring(u32 budget) {
  world::RingParams p;
  p.tile_size = 32.0f;
  p.ring_count = 1;
  for (f32& r : p.radius)
    r = 0.0f;
  p.radius[0] = 1.5f;
  p.max_activations = budget;
  p.max_deactivations = 2 * budget;
  return p;
}

physics::WorldOptions block_physics() {
  physics::WorldOptions o;
  o.max_bodies = 1024;
  o.max_body_pairs = 4096;
  o.max_contact_constraints = 4096;
  return o;
}

f64 ms(i64 ns) { return static_cast<f64>(ns) / 1.0e6; }

// The block (eight small facades at eight scales) and a sheet a kilometre across under it, the
// sheet the scene's last instance: 10 m squares, 20,000 triangles.
void city(renderer::SceneData& scene, const facade_fixture::Sheet& sheet = {}) {
  std::string error;
  REQUIRE_MESSAGE(facade_fixture::facade_scene(8, 8, true, scene, error, false, 12.0f, 8, &sheet),
                  error);
}

constexpr u32 k_sheet_triangles = 20000;

WorldPos middle() {
  return WorldPos{static_cast<f64>(facade_fixture::k_block_middle.x), 0.0,
                  static_cast<f64>(facade_fixture::k_block_middle.z)};
}

Config with_clip(u32 tiles, f32 own_reach_m = k_own_reach_m) {
  Config c;
  c.clip_tiles = tiles;
  c.own_reach_m = own_reach_m;
  return c;
}

// W272's rule alone: every tile keeps every triangle that reaches it or its skirt, which since W286
// is the rule for a triangle larger than `k_own_reach_m` and for a host whose ring is too small to
// hold a triangle's own tile (`Config::own_reach_m` 0; docs: "A triangle has one tile").
Config reach_rule() { return with_clip(k_clip_tiles, 0.0f); }

// A point of a piece in its tile's frame, as the cut puts it (`rotate`, then the offset).
Vec3 in_tile(const HeldPiece& piece, Vec3 v) {
  const Vec3 turned = rotate(piece.rotation, v);
  return piece.offset + turned;
}

// Whether a triangle of a piece reaches the tile's square and its skirt.
bool reaches(const HeldPiece& piece, u32 t) {
  f32 x0 = 1e30f, x1 = -1e30f, z0 = 1e30f, z1 = -1e30f;
  for (u32 k = 0; k < 3; ++k) {
    const Vec3 q = in_tile(piece, piece.vertices[piece.indices[t + k]]);
    x0 = std::min(x0, q.x);
    x1 = std::max(x1, q.x);
    z0 = std::min(z0, q.z);
    z1 = std::max(z1, q.z);
  }
  const f32 lo = -k_clip_skirt_m;
  const f32 hi = 32.0f + k_clip_skirt_m;
  return !(x1 < lo || x0 > hi || z1 < lo || z0 > hi);
}

// Whether a triangle's centre stands in the piece's tile (W286's rule for one within the reach).
bool centred(const HeldPiece& piece, u32 t) {
  const Vec3 sum = piece.vertices[piece.indices[t]] + piece.vertices[piece.indices[t + 1]] +
                   piece.vertices[piece.indices[t + 2]];
  const Vec3 centre = in_tile(piece, sum * (1.0f / 3.0f));
  return centre.x >= 0.0f && centre.x < 32.0f && centre.z >= 0.0f && centre.z < 32.0f;
}

// A piece's triangles as their corners' bits, in the piece's order: every one, or those `kept`
// answers for.
void corners(const HeldPiece& piece, bool (*kept)(const HeldPiece&, u32), Vector<u32>& out) {
  out.clear();
  for (u32 t = 0; t + 2 < piece.indices.size(); t += 3) {
    if (kept != nullptr && !kept(piece, t)) continue;
    for (u32 k = 0; k < 3; ++k) {
      const Vec3 v = piece.vertices[piece.indices[t + k]];
      out.push_back(std::bit_cast<u32>(v.x));
      out.push_back(std::bit_cast<u32>(v.y));
      out.push_back(std::bit_cast<u32>(v.z));
    }
  }
}

// The held piece of instance `instance` on held tile `t`, if the tile holds one.
bool piece_of(const SceneCollision& collision, u32 t, u32 instance, HeldPiece& out) {
  HeldTile tile;
  if (!collision.held_tile(t, tile)) return false;
  for (u32 p = 0; p < tile.pieces; ++p)
    if (collision.held_piece(t, p, out) && out.instance == instance) return true;
  return false;
}

}  // namespace

// **A tile holds what reaches it of a mesh a kilometre across** (W272). The sheet reaches 33 x 33
// tiles, more than a ring holds, so each held tile's compound holds the sheet's triangles that
// reach the tile or its metre of skirt — the whole proxy's triangles, the same floats in the same
// order, and none else — where it held all 20,000. The cuts go with their tiles: a walker gone a
// kilometre away leaves none resident, and back it builds them again. **Since W286 this is the
// rule with `own_reach_m` 0** (`reach_rule`), which the case sets. By default a triangle this size
// is its centre's tile's alone, and the case holds that beside it: a tile's cut is the whole
// proxy's triangles whose centre stands in the tile, in the same order. cut_seam_tests.cpp walks
// it, and `a tile's cut is the triangles W272's cut kept` reads both rules a second way.
TEST_CASE("scene_collision: a tile holds what reaches it of a mesh a kilometre across") {
  renderer::SceneData scene;
  city(scene);
  const u32 sheet = scene.instances.size() - 1;
  std::string error;
  CollisionView cut;
  CollisionView whole;
  CollisionView owned;
  REQUIRE_MESSAGE(cut.create(scene, nullptr, reach_rule(), 1.5f, &error), error);
  REQUIRE_MESSAGE(whole.create(scene, nullptr, with_clip(0), 1.5f, &error), error);
  REQUIRE_MESSAGE(owned.create(scene, nullptr, Config{}, 1.5f, &error), error);
  cut.update(middle());
  whole.update(middle());
  owned.update(middle());
  const SceneCollision& a = cut.collision();
  const SceneCollision& b = whole.collision();
  const SceneCollision& o = owned.collision();
  REQUIRE(a.held_tiles() == 9);
  REQUIRE(b.held_tiles() == 9);
  REQUIRE(o.held_tiles() == 9);
  CHECK(a.stats().own_reach_m == 0.0f);
  CHECK(o.stats().own_reach_m == k_own_reach_m);
  u64 held = 0;
  u64 once = 0;
  u32 most = 0;
  Vector<u32> got;
  Vector<u32> want;
  for (u32 t = 0; t < 9; ++t) {
    HeldTile ta;
    HeldTile tb;
    REQUIRE(a.held_tile(t, ta));
    REQUIRE(b.held_tile(t, tb));
    REQUIRE(ta.coord.x == tb.coord.x);
    REQUIRE(ta.coord.z == tb.coord.z);
    HeldPiece pa;
    HeldPiece pb;
    REQUIRE(piece_of(a, t, sheet, pa));
    REQUIRE(piece_of(b, t, sheet, pb));
    CHECK(pb.indices.size() / 3 == k_sheet_triangles);
    // No triangle outside its reach, and every one of the whole proxy's that is in it.
    u32 outside = 0;
    for (u32 i = 0; i + 2 < pa.indices.size(); i += 3)
      outside += reaches(pa, i) ? 0u : 1u;
    CHECK(outside == 0);
    corners(pa, nullptr, got);
    corners(pb, reaches, want);
    CHECK(got == want);
    // The default: the triangles whose centre stands in the tile, and no other's.
    HeldTile to;
    HeldPiece po;
    REQUIRE(o.held_tile(t, to));
    REQUIRE(to.coord.x == tb.coord.x);
    REQUIRE(to.coord.z == tb.coord.z);
    REQUIRE(piece_of(o, t, sheet, po));
    corners(po, nullptr, got);
    corners(pb, centred, want);
    CHECK(got == want);
    once += po.indices.size() / 3;
    // The piece stands where the whole proxy stood.
    CHECK(pa.offset.x == pb.offset.x);
    CHECK(pa.offset.z == pb.offset.z);
    const u32 n = static_cast<u32>(pa.indices.size() / 3);
    held += n;
    most = std::max(most, n);
  }
  // The squares 10 m on a side, their edges 2 m west and south of each tile's corner: four of them
  // across a tile and its skirt each way, two triangles each.
  CHECK(most == 32);
  CHECK(held == 9 * 32);
  CHECK(once < held);
  CHECK(once == o.stats().clip_triangles);
  const Stats& s = a.stats();
  const Stats& w = b.stats();
  MESSAGE("the sheet in nine tiles: "
          << held << " triangles cut to their tiles, against " << 9 * k_sheet_triangles
          << " whole; proxies " << s.proxies << " of " << s.proxy_triangles << " triangles and "
          << s.proxy_bytes << " bytes, against " << w.proxies << " of " << w.proxy_triangles
          << " and " << w.proxy_bytes << "; compounds " << s.compound_bytes << " bytes against "
          << w.compound_bytes);
  CHECK(s.clipped_instances == 1);
  CHECK(w.clipped_instances == 0);
  CHECK(s.clip_proxies == 9);
  CHECK(s.clip_triangles == held);
  CHECK(s.clip_builds == 9);
  // The whole sheet's proxy is never built: the cut view holds the facades' proxies and the cuts.
  CHECK(s.proxy_triangles + k_sheet_triangles == w.proxy_triangles + s.clip_triangles);
  CHECK(s.proxy_bytes < w.proxy_bytes);
  // Gone with the tiles a kilometre and a half away (no tile of the sheet there), back with them.
  cut.update(WorldPos{2048.0, 0.0, 48.0});
  CHECK(a.stats().clip_proxies == 0);
  CHECK(a.stats().clip_triangles == 0);
  cut.update(middle());
  CHECK(a.stats().clip_proxies == 9);
  CHECK(a.stats().clip_builds == 18);
}

// **The draw draws a mesh a kilometre across** (W272; docs: "Seeing the collision"). A tile draws
// the triangles whose centre stands in it, so the nine tiles draw the same lines, bit for bit,
// whether each holds the sheet cut to it or whole, within a budget of exactly those lines — which
// the whole proxy drawn whole by every tile, three lines a triangle, passed in the nearest tiles,
// as the city's passed a million in its nearest tile. And past the budget the nearest tile still
// draws, its pieces in order while they fit.
TEST_CASE("scene_collision: the draw draws a mesh a kilometre across, the nearest tile first") {
  renderer::SceneData scene;
  city(scene);
  std::string error;
  CollisionView cut;
  CollisionView whole;
  REQUIRE_MESSAGE(cut.create(scene, nullptr, Config{}, 1.5f, &error), error);
  REQUIRE_MESSAGE(whole.create(scene, nullptr, with_clip(0), 1.5f, &error), error);
  cut.update(middle());
  whole.update(middle());
  const WorldPos eye{48.0, 1.6, 48.0};
  Vector<DrawLine> a;
  Vector<DrawLine> b;
  DrawStats sa;
  DrawStats sb;
  // The budget: three lines a triangle whose centre stands in its tile, counted here from what the
  // nine tiles hold with the whole proxy — which, drawn whole by every tile, passes it by the
  // sheet's 60,000 lines a tile.
  u64 owned = 0;
  for (u32 t = 0; t < whole.collision().held_tiles(); ++t) {
    HeldTile tile;
    REQUIRE(whole.collision().held_tile(t, tile));
    for (u32 p = 0; p < tile.pieces; ++p) {
      HeldPiece piece;
      REQUIRE(whole.collision().held_piece(t, p, piece));
      for (u32 i = 0; i + 2 < piece.indices.size(); i += 3) {
        const Vec3 v0 = piece.vertices[piece.indices[i]];
        const Vec3 v1 = piece.vertices[piece.indices[i + 1]];
        const Vec3 v2 = piece.vertices[piece.indices[i + 2]];
        const Vec3 centre = in_tile(piece, (v0 + v1 + v2) * (1.0f / 3.0f));
        const bool in =
            centre.x >= 0.0f && centre.x < 32.0f && centre.z >= 0.0f && centre.z < 32.0f;
        owned += in ? 1u : 0u;
      }
    }
  }
  DrawOptions options;
  options.max_lines = static_cast<u32>(3 * owned);
  collision_lines(cut.collision(), eye, middle(), nullptr, options, a, sa);
  collision_lines(whole.collision(), eye, middle(), nullptr, options, b, sb);
  MESSAGE("cut: " << sa.tiles_drawn << " tiles, " << sa.lines << " lines, " << sa.outside_lines
                  << " left to other tiles, " << ms(sa.build_ns) << " ms; whole: " << sb.tiles_drawn
                  << " tiles, " << sb.lines << " lines, " << sb.outside_lines << " left, "
                  << ms(sb.build_ns) << " ms");
  CHECK(sa.tiles_drawn == 9);
  CHECK(sb.tiles_drawn == 9);
  CHECK(sb.tiles_dropped == 0);
  CHECK(sb.tiles_partial == 0);
  CHECK(sb.proxy_lines == 3 * owned);
  CHECK(sa.proxy_lines == sb.proxy_lines);
  REQUIRE(a.size() == b.size());
  u32 differ = 0;
  for (u32 k = 0; k < a.size(); ++k) {
    const bool same = std::bit_cast<u32>(a[k].a.x) == std::bit_cast<u32>(b[k].a.x) &&
                      std::bit_cast<u32>(a[k].a.y) == std::bit_cast<u32>(b[k].a.y) &&
                      std::bit_cast<u32>(a[k].a.z) == std::bit_cast<u32>(b[k].a.z) &&
                      std::bit_cast<u32>(a[k].b.x) == std::bit_cast<u32>(b[k].b.x) &&
                      std::bit_cast<u32>(a[k].b.y) == std::bit_cast<u32>(b[k].b.y) &&
                      std::bit_cast<u32>(a[k].b.z) == std::bit_cast<u32>(b[k].b.z) &&
                      a[k].color == b[k].color;
    differ += same ? 0u : 1u;
  }
  CHECK(differ == 0);
  // What a tile looks at and leaves to another: the cut's skirt, the whole proxy's kilometre.
  CHECK(sa.outside_lines < sb.outside_lines);

  // The walker's tile alone (a radius of a metre round its middle), then a budget a line short of
  // it: the tile draws its pieces in order until one would pass, and no other tile draws.
  DrawOptions own;
  own.radius_m = 1.0f;
  collision_lines(whole.collision(), eye, middle(), nullptr, own, b, sb);
  REQUIRE(sb.tiles_drawn == 1);
  const u32 lines = sb.lines;
  DrawOptions short_by_one;
  short_by_one.max_lines = lines - 1;
  collision_lines(whole.collision(), eye, middle(), nullptr, short_by_one, b, sb);
  MESSAGE("the walker's tile: " << lines << " lines; a line short: " << sb.lines << " drawn, "
                                << sb.pieces_dropped << " pieces left, " << sb.tiles_dropped
                                << " tiles dropped");
  CHECK(sb.tiles_drawn == 1);
  CHECK(sb.tiles_partial == 1);
  CHECK(sb.tiles_dropped == 8);
  CHECK(sb.pieces_dropped >= 1);
  CHECK(sb.lines > 0);
  CHECK(sb.lines < lines);
}

namespace {

struct CityWalk {
  Vector<u64> hashes;     // the character's state after every step
  Vector<WorldPos> path;  // its feet after every step
  Stats stats;
  WorldPos feet{};
};

// A walker's host over the block and the sheet, as engine-view's, with no job system: dropped in
// the street at (42.3, 47), the ring filled at once, then a step a tick with the ring's update
// before it — south into the fourth row's facade, east along it past its neighbours and across
// two tiles' edges, then south-east over the bare sheet across a third.
CityWalk walk_city(u32 clip_tiles, const facade_fixture::Sheet& sheet = {}) {
  renderer::SceneData scene;
  city(scene, sheet);
  physics::World physics;
  REQUIRE(physics.init(block_physics()) == physics::Status::Ok);
  SceneCollision collision;
  std::string error;
  REQUIRE_MESSAGE(collision.create(physics, scene, nullptr, with_clip(clip_tiles), &error), error);
  world::World world(block_ring(2));
  world.add_consumer(collision.consumer());
  const WorldPos start{42.3, 0.3, 47.0};
  sim::ObserverSet observers;
  observers.add(start, 1.0f);
  world.update(observers, 0, true);
  physics::CharacterBody body;
  physics::CharacterConfig c;
  c.step_hz = 240;
  c.walk_speed = 5.0f;
  REQUIRE(body.create(physics, c, start) == physics::Status::Ok);
  physics::CharacterInput input;
  CityWalk out;
  for (u64 tick = 1; tick <= 4800; ++tick) {
    input.move = tick <= 1200   ? Vec3{0.0f, 0.0f, -1.0f}
                 : tick <= 3600 ? Vec3{1.0f, 0.0f, 0.0f}
                                : Vec3{0.7071068f, 0.0f, -0.7071068f};
    observers.clear();
    observers.add(body.feet(), 1.0f);
    world.update(observers, tick, false);
    (void)collision.follow(body);
    REQUIRE(body.step(input) == physics::Status::Ok);
    out.hashes.push_back(body.hash());
    out.path.push_back(body.feet());
  }
  out.stats = collision.stats();
  out.feet = body.feet();
  return out;
}

}  // namespace

// **The walker meets the same surface** (W272). The same walk with the sheet cut to each tile and
// with its whole proxy in every tile. The states are not the same bits: with the whole proxy every
// held tile's body holds the surface under the walker, so it met each triangle there in nine bodies
// at once, where the cut leaves it in one, its centre's tile's (before W286 in the one to four
// bodies whose tile or skirt it reaches), and the solver sums different contact lists. The walk is
// the same walk: its feet within a millimetre of each other at every one of the 4,800 ticks. And
// the cut walk is a function of its inputs: run twice, every state the same.
TEST_CASE("scene_collision: a walk over a mesh a kilometre across meets the same surface cut") {
  const CityWalk cut = walk_city(k_clip_tiles);
  const CityWalk again = walk_city(k_clip_tiles);
  const CityWalk whole = walk_city(0);
  REQUIRE(cut.hashes.size() == whole.hashes.size());
  REQUIRE(cut.hashes.size() == again.hashes.size());
  u32 differ = 0;
  u32 first = ~0u;
  u32 repeat_differ = 0;
  f64 apart = 0.0;
  u32 apart_at = 0;
  for (u32 k = 0; k < cut.hashes.size(); ++k) {
    repeat_differ += cut.hashes[k] == again.hashes[k] ? 0u : 1u;
    const DVec3 d = cut.path[k] - whole.path[k];
    const f64 distance = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
    if (distance > apart) {
      apart = distance;
      apart_at = k;
    }
    if (cut.hashes[k] == whole.hashes[k]) continue;
    ++differ;
    first = std::min(first, k);
  }
  MESSAGE("4,800 ticks, " << cut.stats.activated << " tiles activated; against the whole proxy "
                          << differ << " states differ (the first at " << first
                          << "), the feet at most " << apart * 1000.0 << " mm apart (at tick "
                          << apart_at << "); the walker ends at (" << cut.feet.x << ", "
                          << cut.feet.y << ", " << cut.feet.z << "), whole at (" << whole.feet.x
                          << ", " << whole.feet.y << ", " << whole.feet.z << "); cuts built "
                          << cut.stats.clip_builds << "; run again, " << repeat_differ
                          << " states differ");
  CHECK(repeat_differ == 0);
  CHECK(apart < 0.001);
  CHECK(cut.stats.activated == whole.stats.activated);
  CHECK(cut.stats.activated > 9);  // the walk crossed tiles' edges
  CHECK(cut.stats.clip_builds == cut.stats.activated);
  // It stood on the sheet, on one of its three heights, past the block's east edge.
  CHECK(cut.feet.y > -0.05);
  CHECK(cut.feet.y < 0.25);
  CHECK(cut.feet.x > 96.0);
}

// **A landing builds the cuts, never the whole** (W272). The drop with no job system: the tick
// builds the nine tiles' cuts of the sheet and the facades' proxies, and never the sheet's whole
// proxy; the compounds hold the same pieces as with the whole proxy in each, and a ninth or so of
// the sheet's triangles each. The times are printed (the city's density is the bench row's).
TEST_CASE("scene_collision: a landing on a mesh a kilometre across builds its tiles' cuts") {
  renderer::SceneData scene;
  city(scene);
  Stats both[2];
  for (const u32 clip : {k_clip_tiles, 0u}) {
    physics::World physics;
    REQUIRE(physics.init(block_physics()) == physics::Status::Ok);
    SceneCollision collision;
    std::string error;
    REQUIRE_MESSAGE(collision.create(physics, scene, nullptr, with_clip(clip), &error), error);
    world::World world(block_ring(0));
    world.add_consumer(collision.consumer());
    sim::ObserverSet at;
    at.add(middle(), 1.0f);
    const i64 start = time::monotonic_ns();
    world.update(at, 0, true);
    const i64 took = time::monotonic_ns() - start;
    const Stats& s = collision.stats();
    MESSAGE(std::string(clip != 0 ? "cut: " : "whole: ")
            << ms(took) << " ms, " << s.tiles << " tiles, " << s.placements << " pieces; proxies "
            << s.proxies << " of " << s.proxy_triangles << " triangles, " << s.proxy_bytes
            << " bytes; compounds " << s.compound_bytes << " bytes; activation most "
            << ms(s.max_activate_ns) << " ms, all " << ms(s.activate_ns) << " ms: placements "
            << ms(s.placement_ns) << " (proxies " << ms(s.proxy_ns) << ": the cut "
            << ms(s.proxy_cut_ns) << ", the shape " << ms(s.proxy_shape_ns) << "), bodies "
            << ms(s.body_ns));
    CHECK(s.tiles == 9);
    both[clip != 0 ? 0 : 1] = s;
  }
  const Stats& cut = both[0];
  const Stats& whole = both[1];
  CHECK(cut.placements == whole.placements);
  CHECK(cut.clip_builds == 9);
  // 9 * 32 until W286, when a tile kept every triangle that reaches it or its skirt: now a
  // triangle of the sheet's 10 m squares is its centre's tile's alone, and the 96 m of the nine
  // tiles hold the centres of two hundred (ten squares a side, each triangle's centre a third or
  // two thirds of the way across its square, the tiles' edges 2 m past a square's).
  CHECK(cut.clip_triangles == 200);
  CHECK(whole.clip_builds == 0);
  // The whole sheet's proxy is not built: the cut landing's proxies are the facades' and the cuts.
  CHECK(cut.proxy_triangles + k_sheet_triangles == whole.proxy_triangles + cut.clip_triangles);
  CHECK(cut.proxy_bytes < whole.proxy_bytes);
}

namespace {

// W272's sheet turned 30 degrees and stretched 1.5 by 0.75 (W275): its triangles reach about 2,400
// tiles and its bounds, the union of its clusters' spheres, more than 4,096.
facade_fixture::Sheet turned_sheet() {
  facade_fixture::Sheet s;
  s.turn = 0.5235988f;
  s.stretch = Vec3{1.5f, 1.0f, 0.75f};
  return s;
}

// A point inside the sheet's bounds and 225 m off its triangles: 600 m from its middle along its
// short side, which is 375 m from the middle to the edge.
WorldPos off_the_sheet(const facade_fixture::Sheet& s) {
  const Vec3 along = rotate(quat_from_axis_angle(Vec3::unit_y(), s.turn), Vec3{0.0f, 0.0f, 600.0f});
  return middle() + DVec3{along};
}

// The warnings `create` gave instance `instance` a refusal by (W275).
struct RefusalLines {
  u32 instance = 0;
  u32 named = 0;
  f64 tiles = 0.0;
  void operator()(const log::RingSink::Entry& e) {
    if (e.message != "an instance reaching too many tiles to be held whole has no body") return;
    bool ours = false;
    for (const log::Field& f : e.fields) {
      if (f.key == "instance" && f.kind == log::Field::Kind::Uint) ours = f.value.u == instance;
      if (f.key == "tiles" && f.kind == log::Field::Kind::Float) tiles = f.value.f;
    }
    named += ours ? 1u : 0u;
  }
};

}  // namespace

// **A mesh reaching more than 4,096 tiles is cut to its tiles too** (W275; docs: "A mesh tens of
// kilometres across"). Until W275 `create` gave an instance whose bounds reach more than 4,096 of
// the collision's tiles no body anywhere, without a word: the sheet turned and stretched past that
// fell through. Now it is cut to each tile as a kilometre's is: every held tile round the block
// holds the triangles of it that reach the tile, and none outside; a tile inside its bounds and off
// its triangles holds none of it; and a walk over it stands on it. Held whole in every tile
// (`clip_tiles` 0) it is still refused, and named.
TEST_CASE("scene_collision: a mesh reaching more than 4,096 tiles is cut to its tiles too") {
  const facade_fixture::Sheet turned = turned_sheet();
  renderer::SceneData scene;
  city(scene, turned);
  const u32 sheet = scene.instances.size() - 1;
  std::string error;
  log::RingSink ring(256);
  log::add_sink(&ring);
  CollisionView cut;
  CollisionView whole;
  const bool made_cut = cut.create(scene, nullptr, Config{}, 1.5f, &error);
  const bool made_whole = whole.create(scene, nullptr, with_clip(0), 1.5f, &error);
  log::remove_sink(&ring);
  REQUIRE_MESSAGE(made_cut, error);
  REQUIRE_MESSAGE(made_whole, error);
  RefusalLines lines;
  lines.instance = sheet;
  ring.for_each(0, lines);
  MESSAGE("the turned sheet, held whole: " << whole.collision().stats().refused_instances
                                           << " refused, named " << lines.named
                                           << " times, its bounds on " << lines.tiles << " tiles");
  CHECK(whole.collision().stats().refused_instances == 1);
  CHECK(lines.named == 1);
  CHECK(lines.tiles > static_cast<f64>(k_max_binned_tiles));
  const Stats& made = cut.collision().stats();
  CHECK(made.refused_instances == 0);
  CHECK(made.clipped_instances == 1);

  cut.update(middle());
  whole.update(middle());
  const SceneCollision& a = cut.collision();
  REQUIRE(a.held_tiles() == 9);
  u64 held = 0;
  for (u32 t = 0; t < 9; ++t) {
    HeldPiece piece;
    REQUIRE(piece_of(a, t, sheet, piece));
    u32 outside = 0;
    for (u32 i = 0; i + 2 < piece.indices.size(); i += 3)
      outside += reaches(piece, i) ? 0u : 1u;
    CHECK(outside == 0);
    CHECK(piece.indices.size() >= 3);
    held += piece.indices.size() / 3;
    HeldPiece none;
    CHECK_FALSE(piece_of(whole.collision(), t, sheet, none));
  }
  CHECK(a.stats().clip_triangles == held);
  MESSAGE("round the block: " << held
                              << " of the turned sheet's triangles in nine tiles, compounds "
                              << a.stats().compound_bytes << " bytes, against "
                              << whole.collision().stats().compound_bytes << " with it refused");

  // Inside its bounds and off its triangles: the tiles there ask for their cuts and hold none.
  const u64 builds = a.stats().clip_builds;
  cut.update(off_the_sheet(turned));
  // Every tile the ring holds there asked for its cut.
  MESSAGE("off the sheet: " << a.stats().clip_builds - builds << " cuts asked for, "
                            << a.held_tiles() << " tiles held");
  REQUIRE(a.held_tiles() > 0);
  CHECK(a.stats().clip_builds - builds == a.held_tiles());
  for (u32 t = 0; t < a.held_tiles(); ++t) {
    HeldPiece piece;
    CHECK_FALSE(piece_of(a, t, sheet, piece));
  }
  CHECK(a.stats().clip_triangles == 0);

  // The walk of W272's case over it: on it at the end, past the block's east edge.
  const CityWalk walk = walk_city(k_clip_tiles, turned);
  MESSAGE("the walk over the turned sheet ends at ("
          << walk.feet.x << ", " << walk.feet.y << ", " << walk.feet.z << "), "
          << walk.stats.activated << " tiles activated, " << walk.stats.clip_builds
          << " cuts built");
  CHECK(walk.feet.y > -0.05);
  CHECK(walk.feet.y < 0.25);
  CHECK(walk.feet.x > 96.0);
  CHECK(walk.stats.clip_builds == walk.stats.activated);
}

// **A mesh tens of kilometres across costs the bins a row** (W275). A cut instance is in no tile's
// bin: the kilometre sheet was an entry in each of the 2,112 tiles' bins its bounds reach, and the
// same sheet thirty times as wide, 30 km on a side and about 900,000 tiles, costs the bins what the
// kilometre's does, one row, and is held round the walker as the kilometre's is. What it still
// costs is the collision's own copy, which is the mesh's and not its tiles'.
TEST_CASE("scene_collision: a mesh tens of kilometres across costs the bins a row") {
  renderer::SceneData scene;
  city(scene);
  facade_fixture::Sheet wide_sheet;
  wide_sheet.stretch = Vec3{30.0f, 1.0f, 30.0f};
  renderer::SceneData far;
  city(far, wide_sheet);
  const u32 sheet = far.instances.size() - 1;
  ProxySource copy;
  copy.build(scene, Config{}.mesh_error_m);
  ProxySource wide_copy;
  wide_copy.build(far, Config{}.mesh_error_m);
  std::string error;
  CollisionView cut;
  CollisionView whole;
  CollisionView wide;
  CollisionView wide_whole;
  REQUIRE_MESSAGE(cut.create(scene, nullptr, Config{}, 1.5f, &error, nullptr, &copy), error);
  REQUIRE_MESSAGE(whole.create(scene, nullptr, with_clip(0), 1.5f, &error, nullptr, &copy), error);
  REQUIRE_MESSAGE(wide.create(far, nullptr, Config{}, 1.5f, &error, nullptr, &wide_copy), error);
  REQUIRE_MESSAGE(wide_whole.create(far, nullptr, with_clip(0), 1.5f, &error, nullptr, &wide_copy),
                  error);
  const Stats& s = cut.collision().stats();
  const Stats& w = whole.collision().stats();
  const Stats& x = wide.collision().stats();
  MESSAGE("bins: the kilometre sheet cut "
          << s.bin_bytes << " bytes, binned whole " << w.bin_bytes << "; 30 km cut " << x.bin_bytes
          << ", whole refused " << wide_whole.collision().stats().refused_instances << "; the copy "
          << copy.bytes() << " bytes, 30 km " << wide_copy.bytes());
  CHECK(s.bin_bytes < w.bin_bytes);
  CHECK(x.bin_bytes == s.bin_bytes);
  CHECK(x.clipped_instances == 1);
  CHECK(wide_whole.collision().stats().refused_instances == 1);
  wide.update(middle());
  REQUIRE(wide.collision().held_tiles() == 9);
  for (u32 t = 0; t < 9; ++t) {
    HeldPiece piece;
    CHECK(piece_of(wide.collision(), t, sheet, piece));
  }
  MESSAGE("30 km round the block: " << wide.collision().stats().clip_triangles
                                    << " triangles in nine cuts, compounds "
                                    << wide.collision().stats().compound_bytes << " bytes");
  CHECK(wide.collision().stats().clip_triangles > 0);
}

// **A scene whose only instance is cut builds its tiles ahead** (W275's read). A cut instance is in
// no tile's bin, so a scene of nothing else (an imported ground alone, here the sheet with no
// block) has empty bins, and with no ground provider whether a build ahead may run at all is
// whether a tile can hold placements: such a scene still can. Every job handed over has returned
// (`settle_ahead`) before the ring takes its nine tiles, so each finds its build ready, its cut in
// it: a count, not a worker's timing.
TEST_CASE("scene_collision: a scene whose only instance is cut builds its tiles ahead") {
  renderer::SceneData scene;
  std::string error;
  const facade_fixture::Sheet alone;
  REQUIRE_MESSAGE(facade_fixture::facade_scene(0, 0, true, scene, error, false, 12.0f, 8, &alone),
                  error);
  REQUIRE(scene.instances.size() == 1);
  physics::World physics;
  REQUIRE(physics.init(block_physics()) == physics::Status::Ok);
  jobs::JobSystemConfig pool;
  pool.performance_workers = 1;
  pool.pin_threads = false;
  jobs::JobSystem workers(pool);
  SceneCollision collision;
  Config config;
  config.prefetch_radius_tiles = 1.5f;
  config.keep_shapes = true;  // a held tile's pieces are counted only when kept (`held_tile`)
  REQUIRE_MESSAGE(collision.create(physics, scene, nullptr, config, &error, nullptr, &workers),
                  error);
  CHECK(collision.stats().clipped_instances == 1);
  world::World world(block_ring(0));
  world.add_consumer(collision.consumer());
  collision.prefetch(middle());
  const u64 submitted = collision.stats().prefetch_submitted;
  collision.settle_ahead();
  sim::ObserverSet at;
  at.add(middle(), 1.0f);
  world.update(at, 0, true);
  const Stats& s = collision.stats();
  MESSAGE("the sheet alone: " << submitted << " builds ahead, " << s.tiles << " tiles, "
                              << s.placements_ahead << " of them with their placements ahead");
  CHECK(submitted >= 9);
  CHECK(s.tiles == 9);
  CHECK(s.placements_ahead == 9);
  REQUIRE(collision.held_tiles() == 9);
  for (u32 t = 0; t < 9; ++t) {
    HeldPiece piece;
    CHECK(piece_of(collision, t, 0, piece));
  }
}

namespace {

// **What a tile's cut reads** (W289; docs: "A tile's cut reads its share"). For the sheet's cuts
// held round `at`: the copy's clusters the cuts read (`Stats::clip_clusters_read`), those whose
// sphere, put where the piece stands at the sheet's scale, reaches the tile and its skirt at any
// error (counted here, the cut's own sphere test over every cluster of the copy), and those the
// cuts selected; with the copy's clusters of the sheet's mesh and the cuts made.
struct CutCounts {
  u64 read = 0;
  u64 reaching = 0;
  u64 selected = 0;
  u64 copied = 0;
  u64 cuts = 0;
  u32 trees = 0;
  u64 tree_bytes = 0;  // the trees' (Stats::cluster_tree_bytes), and the copy's whole
  u64 copy_bytes = 0;
};

CutCounts cut_counts(const renderer::SceneData& scene, const facade_fixture::Sheet& sheet,
                     WorldPos at) {
  const u32 instance = scene.instances.size() - 1;
  const u32 mesh = scene.instances[instance].mesh;
  ProxySource copy;
  copy.build(scene, Config{}.mesh_error_m);
  std::string error;
  CollisionView view;
  REQUIRE_MESSAGE(view.create(scene, nullptr, Config{}, 1.5f, &error, nullptr, &copy), error);
  view.update(at);
  const SceneCollision& collision = view.collision();
  const ProxySource::Mesh* m = copy.mesh(mesh);
  REQUIRE(m != nullptr);
  CutCounts out;
  out.copied = m->cluster_count;
  out.read = collision.stats().clip_clusters_read;
  out.selected = collision.stats().clip_clusters_selected;
  out.cuts = collision.stats().clip_builds;
  out.trees = collision.stats().cluster_trees;
  out.tree_bytes = collision.stats().cluster_tree_bytes;
  out.copy_bytes = copy.bytes();
  const Vec3 scale = sheet.stretch;
  const f32 reach = std::max({std::fabs(scale.x), std::fabs(scale.y), std::fabs(scale.z)});
  const f32 lo = -k_clip_skirt_m;
  const f32 hi = 32.0f + k_clip_skirt_m;
  for (u32 t = 0; t < collision.held_tiles(); ++t) {
    HeldPiece piece;
    if (!piece_of(collision, t, instance, piece)) continue;
    for (u32 k = 0; k < m->cluster_count; ++k) {
      const ProxySource::Sphere c = copy.sphere(*m, k);
      const Vec3 p =
          in_tile(piece, Vec3{c.center.x * scale.x, c.center.y * scale.y, c.center.z * scale.z});
      const f32 r = c.radius * reach;
      out.reaching += (p.x + r >= lo && p.x - r <= hi && p.z + r >= lo && p.z - r <= hi) ? 1u : 0u;
    }
  }
  return out;
}

void print_counts(const char* what, const CutCounts& c) {
  MESSAGE(std::string(what) << ": " << c.cuts << " cuts read " << c.read
                            << " clusters of the copy's " << c.copied << " a cut ("
                            << c.copied * c.cuts << " in all); " << c.reaching
                            << " reach their tiles at any error, " << c.selected << " selected; "
                            << c.trees << " tree of " << c.tree_bytes << " bytes beside the copy's "
                            << c.copy_bytes);
}

}  // namespace

// **A tile's cut reads its share of the mesh** (W289; docs: "A tile's cut reads its share"). Until
// W289 a tile's cut of an instance reaching more tiles than a ring holds tested every cluster of
// the mesh's copy against the tile, so a tile's build cost the mesh's clusters, not the tile's
// share: the nine cuts round the block read the kilometre sheet's 1,515 clusters each, 13,635,
// where 510 reach their tiles. Counted on the sheet as W272 laid it, as W275 turned and stretched
// it, stretched to 30 km, and laid two kilometres across in the same squares (four times the
// clusters): the clusters read are at most `k_reads_a_reach` for each whose sphere reaches its
// tile, and the two-kilometre sheet's cuts read about what the kilometre's do, not four times.
TEST_CASE("scene_collision: a tile's cut reads its share of the mesh") {
  // A leaf of the tree is up to four clusters, read whole when the box round their centres, widened
  // by the largest of their spheres, reaches the tile; the sheet's clusters are 60 to 80 m across
  // against the tile's 34 with its skirt, so a leaf's reach is a few times one cluster's. Both
  // bounds are measured with room, not derived: on 2026-12-05 the most read a reaching cluster was
  // 3.21 (the 2 km sheet's 1,617 against 504; the others 2.58 to 2.66) and the 2 km sheet's
  // reads 1.19 times the kilometre's (1,617 against 1,359).
  constexpr u64 k_reads_a_reach = 6;
  facade_fixture::Sheet straight;
  facade_fixture::Sheet wide;
  wide.stretch = Vec3{30.0f, 1.0f, 30.0f};
  facade_fixture::Sheet larger;
  larger.size = 2000.0f;
  const facade_fixture::Sheet sheets[4] = {straight, turned_sheet(), wide, larger};
  const char* names[4] = {"the kilometre sheet", "turned and stretched", "30 km", "2 km"};
  CutCounts counts[4];
  for (u32 k = 0; k < 4; ++k) {
    renderer::SceneData scene;
    city(scene, sheets[k]);
    const CutCounts c = cut_counts(scene, sheets[k], middle());
    print_counts(names[k], c);
    CHECK(c.cuts == 9);
    CHECK(c.trees == 1);
    CHECK(c.selected > 0);
    CHECK(c.selected <= c.reaching);
    CHECK(c.reaching <= c.read);
    CHECK(c.read <= k_reads_a_reach * c.reaching);
    counts[k] = c;
  }
  // Four times the clusters (the clusterizer's own partition, so not exactly), the same share of
  // them round the block, read for about what the kilometre's cost: before W289, four times.
  CHECK(counts[3].copied >= 3 * counts[0].copied);
  CHECK(2 * counts[3].read < 3 * counts[0].read);
}
// **The same at a city's density** (W289): the sheet alone in 2 m squares, a kilometre across
// (500,000 triangles, about one of the city's meshes at the walk's 0.25 m cut) and two, counted as
// above. The fixture takes minutes to build in a debug build, so the case runs only when
// `ENGINE_COLLISION_CITY_SHEET` is set (any value), in `msvc-release`, through CTest and its
// timeout once `engine_scene_collision_tests` is built:
//   $env:ENGINE_COLLISION_CITY_SHEET='1'; ctest --preset msvc-release -R '^scene_collision$'
// The part's 112 cases, this one among them, took 58 s that way on 2026-12-06 on a loaded machine
// (the case alone about 16 s).
TEST_CASE("scene_collision: a tile's cut reads its share of a city's ground") {
#if defined(_WIN32)
  char* asked = nullptr;
  std::size_t asked_size = 0;
  const bool on =
      _dupenv_s(&asked, &asked_size, "ENGINE_COLLISION_CITY_SHEET") == 0 && asked != nullptr;
  std::free(asked);
#else
  const bool on = std::getenv("ENGINE_COLLISION_CITY_SHEET") != nullptr;
#endif
  if (!on) return;
  for (const f32 size : {1000.0f, 2000.0f}) {
    facade_fixture::Sheet sheet;
    sheet.size = size;
    sheet.cell = 2.0f;
    renderer::SceneData scene;
    std::string error;
    REQUIRE_MESSAGE(facade_fixture::facade_scene(0, 0, true, scene, error, false, 12.0f, 8, &sheet),
                    error);
    const CutCounts c = cut_counts(scene, sheet, middle());
    print_counts(size > 1500.0f ? "2 m squares, 2 km" : "2 m squares, 1 km", c);
    CHECK(c.cuts == 9);
    CHECK(c.trees == 1);
    CHECK(c.selected > 0);
    CHECK(c.selected <= c.reaching);
    CHECK(c.reaching <= c.read);
  }
}

// **A NaN or an infinite centre changes no answer of the tree** (W289). Neither can pass the cut's
// sphere test (every comparison with a NaN is false, and an infinite centre is past every tile),
// and neither may lose the tree a cluster that does, nor reach an integer cast: a NaN centre makes
// its 18-bit cell 0 and an infinite one makes every centre's cell on that axis 0. Built directly,
// since the copy is built from what `geometry::build_cluster_lod` hands it, which sorts a NaN
// position rather than refusing it (cluster.cpp, "NaN has bits too"). A grid of clusters 10 m
// apart, the tree's answer filtered by the cut's own test against that test over every cluster, on
// tiles across the grid and in a tipped, mirrored frame.
TEST_CASE("scene_collision: a NaN or an infinite centre changes no answer of the cluster tree") {
  Vector<ProxySource::Sphere> clusters;
  for (u32 j = 0; j < 8; ++j)
    for (u32 i = 0; i < 8; ++i) {
      ProxySource::Sphere c;
      c.center = Vec3{10.0f * static_cast<f32>(i), 0.0f, 10.0f * static_cast<f32>(j)};
      c.radius = (i + j) % 5 == 0 ? 20.0f : 6.0f;
      clusters.push_back(c);
    }
  clusters[9].center.x = std::numeric_limits<f32>::quiet_NaN();
  clusters[42].center.z = std::numeric_limits<f32>::infinity();
  ClusterTree tree;
  tree.build(std::span<const ProxySource::Sphere>(clusters.data(), clusters.size()));
  const Quat frames[2] = {
      quat_from_axis_angle(Vec3::unit_y(), 0.0f),
      quat_from_axis_angle(Vec3::unit_x(), 0.3f) * quat_from_axis_angle(Vec3::unit_y(), 0.35f)};
  const Vec3 scales[2] = {Vec3{1.0f, 1.0f, 1.0f}, Vec3{-1.25f, 1.0f, 0.8f}};
  const f32 lo = -k_clip_skirt_m;
  const f32 hi = 32.0f + k_clip_skirt_m;
  Vector<u32> asked;
  u32 tiles = 0;
  for (u32 f = 0; f < 2; ++f) {
    const f32 reach =
        std::max({std::fabs(scales[f].x), std::fabs(scales[f].y), std::fabs(scales[f].z)});
    for (i32 tz = -3; tz <= 3; ++tz)
      for (i32 tx = -3; tx <= 3; ++tx) {
        const Vec3 offset{-32.0f * static_cast<f32>(tx), 0.0f, -32.0f * static_cast<f32>(tz)};
        const auto passes = [&](const ProxySource::Sphere& c) {
          const Vec3 p =
              offset + rotate(frames[f], Vec3{c.center.x * scales[f].x, c.center.y * scales[f].y,
                                              c.center.z * scales[f].z});
          const f32 r = c.radius * reach;
          return p.x + r >= lo && p.x - r <= hi && p.z + r >= lo && p.z - r <= hi;
        };
        tree.query(scales[f], frames[f], offset, lo, hi, asked);
        Vector<u32> every;
        for (u32 k = 0; k < clusters.size(); ++k)
          if (passes(clusters[k])) every.push_back(k);
        Vector<u32> through;
        for (u32 k = 0; k < asked.size(); ++k) {
          if (k > 0) CHECK(asked[k - 1] < asked[k]);
          if (passes(clusters[asked[k]])) through.push_back(asked[k]);
        }
        CHECK(through.size() == every.size());
        CHECK(std::equal(through.begin(), through.end(), every.begin(), every.end()));
        if (!every.empty()) ++tiles;
      }
  }
  CHECK(tiles > 20);
}

namespace {

// **The cut as W272 made it** (W289): instance `i`'s proxy cut to the held tile `tile`, by W272's
// code over every cluster of the copy — the clusters within the error whose sphere reaches the
// tile's square and skirt, the triangles whose box does, welded by source vertex, a mirror put back
// round — placed as `add_clip_piece` places it, with the instance's scale and turn taken from its
// 3x4 as `decompose` takes them. The test's own reading of the rule, independent of any index.
// **And W286's rule over it** (`own_reach` above zero; docs: "A triangle has one tile"): a triangle
// whose scaled corners are all within `own_reach` of their centre is kept only where that centre,
// turned and added to the instance's place in f64, stands in the tile — its nearest millimetre's
// tile, an edge the tile's to its east or south — and only a larger one by its box.
void reference_cut(const renderer::SceneData& scene, const ProxySource& copy, u32 i,
                   const HeldTile& tile, f32 own_reach, Vector<Vec3>& vertices,
                   Vector<u32>& indices) {
  vertices.clear();
  indices.clear();
  const gfx::InstanceDesc& desc = scene.instances[i];
  const ProxySource::Mesh* m = copy.mesh(desc.mesh);
  if (m == nullptr) return;
  const Mat4 frame = gfx::instance_matrix(desc, WorldEye{desc.cell, Vec3{}, Vec3{}});
  const Vec3 c0 = frame.c[0].xyz();
  const Vec3 c1 = frame.c[1].xyz();
  const Vec3 c2 = frame.c[2].xyz();
  f32 sx = length(c0);
  const f32 sy = length(c1);
  const f32 sz = length(c2);
  if (determinant(Mat3(c0, c1, c2)) < 0.0f) sx = -sx;
  const Quat rotation = quat_from_mat3(Mat3(c0 / sx, c1 / sy, c2 / sz));
  const Vec3 scale{sx, sy, sz};
  const Vec3 offset = relative(to_world(gfx::instance_cell(desc)), tile.corner);
  const f32 reach = std::max({std::fabs(scale.x), std::fabs(scale.y), std::fabs(scale.z)});
  f32 threshold = Config{}.mesh_error_m / reach;
  if (threshold < m->floor) threshold = m->floor;
  const f32 lo = -k_clip_skirt_m;
  const f32 hi = 32.0f + k_clip_skirt_m;
  const auto in_tile_of = [&](const Vec3& p) {
    const Vec3 scaled{p.x * scale.x, p.y * scale.y, p.z * scale.z};
    const Vec3 turned = rotate(rotation, scaled);
    return offset + turned;
  };
  const bool mirrored = ((scale.x < 0.0f) != (scale.y < 0.0f)) != (scale.z < 0.0f);
  const std::span<const Vec3> points = copy.points();
  const std::span<const u32> sources = copy.sources();
  const std::span<const u32> triangles = copy.triangles();
  Vector<u32> keys;  // the weld: a source vertex, then its proxy vertex, in pairs (few: a tile's)
  const std::span<const ProxySource::Cluster> clusters = copy.clusters(*m);
  for (u32 nth = 0; nth < clusters.size(); ++nth) {
    const ProxySource::Cluster& cluster = clusters[nth];
    if (!(cluster.own_error <= threshold && threshold < cluster.parent_error)) continue;
    const ProxySource::Sphere sphere = copy.sphere(*m, nth);
    const Vec3 c = in_tile_of(sphere.center);
    const f32 r = sphere.radius * reach;
    if (!(c.x + r >= lo && c.x - r <= hi && c.z + r >= lo && c.z - r <= hi)) continue;
    for (u32 t = 0; t < cluster.triangle_count; ++t) {
      const u32 packed = triangles[cluster.first_triangle + t];
      const u32 local[3] = {packed & 0xFFu, (packed >> 8) & 0xFFu, (packed >> 16) & 0xFFu};
      Vec3 scaled[3];
      for (u32 k = 0; k < 3; ++k) {
        const Vec3 p = points[cluster.first_point + local[k]];
        scaled[k] = Vec3{p.x * scale.x, p.y * scale.y, p.z * scale.z};
      }
      const Vec3 centre = (scaled[0] + scaled[1] + scaled[2]) * (1.0f / 3.0f);
      bool owned = own_reach > 0.0f;
      for (u32 k = 0; k < 3; ++k)
        owned = owned && length_squared(scaled[k] - centre) <= own_reach * own_reach;
      if (owned) {
        const WorldPos at = to_world(gfx::instance_cell(desc)) + DVec3{rotate(rotation, centre)};
        const f64 tx = std::floor(std::floor(at.x * 1000.0 + 0.5) / 32000.0);
        const f64 tz = std::floor(std::floor(at.z * 1000.0 + 0.5) / 32000.0);
        if (tx != static_cast<f64>(tile.coord.x) || tz != static_cast<f64>(tile.coord.z)) continue;
      } else {
        f32 x0 = std::numeric_limits<f32>::max(), x1 = -x0, z0 = x0, z1 = -x0;
        for (u32 k = 0; k < 3; ++k) {
          const Vec3 q = in_tile_of(points[cluster.first_point + local[k]]);
          x0 = std::min(x0, q.x);
          x1 = std::max(x1, q.x);
          z0 = std::min(z0, q.z);
          z1 = std::max(z1, q.z);
        }
        if (x1 < lo || x0 > hi || z1 < lo || z0 > hi) continue;
      }
      u32 corner[3];
      for (u32 k = 0; k < 3; ++k) {
        const u32 v = cluster.first_point + local[k];
        corner[k] = k_no_index;
        for (u32 e = 0; e + 1 < keys.size() && corner[k] == k_no_index; e += 2)
          if (keys[e] == sources[v]) corner[k] = keys[e + 1];
        if (corner[k] != k_no_index) continue;
        const Vec3 p = points[v];
        corner[k] = vertices.size();
        vertices.push_back(Vec3{p.x * scale.x, p.y * scale.y, p.z * scale.z});
        keys.push_back(sources[v]);
        keys.push_back(corner[k]);
      }
      if (corner[0] == corner[1] || corner[1] == corner[2] || corner[0] == corner[2]) continue;
      indices.push_back(corner[0]);
      indices.push_back(mirrored ? corner[2] : corner[1]);
      indices.push_back(mirrored ? corner[1] : corner[2]);
    }
  }
}

bool same_piece(const HeldPiece& piece, const Vector<Vec3>& vertices, const Vector<u32>& indices) {
  if (vertices.size() != piece.vertices.size() || indices.size() != piece.indices.size())
    return false;
  for (u32 i = 0; i < vertices.size(); ++i)
    if (std::bit_cast<u32>(vertices[i].x) != std::bit_cast<u32>(piece.vertices[i].x) ||
        std::bit_cast<u32>(vertices[i].y) != std::bit_cast<u32>(piece.vertices[i].y) ||
        std::bit_cast<u32>(vertices[i].z) != std::bit_cast<u32>(piece.vertices[i].z))
      return false;
  for (u32 i = 0; i < indices.size(); ++i)
    if (indices[i] != piece.indices[i]) return false;
  return true;
}

// Every instance on every tile `cut` holds, against the reference: a piece that is the reference's
// cut word for word, or no piece where the reference cuts nothing, or (an instance not cut) the
// whole proxy `whole` holds on that tile. Returns the cut pieces compared.
u32 compare_cuts(const renderer::SceneData& scene, const ProxySource& copy,
                 const SceneCollision& cut, const SceneCollision& whole) {
  u32 compared = 0;
  Vector<Vec3> vertices;
  Vector<u32> indices;
  for (u32 t = 0; t < cut.held_tiles(); ++t) {
    HeldTile ta;
    REQUIRE(cut.held_tile(t, ta));
    u32 w = 0;
    HeldTile tb;
    for (; w < whole.held_tiles(); ++w)
      if (whole.held_tile(w, tb) && tb.coord.x == ta.coord.x && tb.coord.z == ta.coord.z) break;
    REQUIRE(w < whole.held_tiles());
    for (u32 i = 0; i < scene.instances.size(); ++i) {
      reference_cut(scene, copy, i, ta, cut.stats().own_reach_m, vertices, indices);
      HeldPiece pa;
      const bool has = piece_of(cut, t, i, pa);
      HeldPiece pb;
      bool ok = false;
      if (has && same_piece(pa, vertices, indices)) {
        ok = true;
        ++compared;
      } else if (!has) {
        ok = indices.empty();
      } else if (piece_of(whole, w, i, pb)) {
        ok = pb.vertices.size() == pa.vertices.size() && pb.indices.size() == pa.indices.size() &&
             std::equal(pa.indices.begin(), pa.indices.end(), pb.indices.begin());
      }
      CHECK_MESSAGE(ok, "instance " << i << " on tile (" << ta.coord.x << ", " << ta.coord.z
                                    << "): " << (has ? pa.indices.size() / 3 : 0)
                                    << " triangles held, the cut " << indices.size() / 3);
    }
  }
  return compared;
}

}  // namespace

// **A tile's cut is the triangles W272's cut kept, word for word** (W289). The cut reads only the
// clusters that can reach its tile, and keeps what W272's cut over every cluster of the copy kept:
// the same vertices, bit for bit, the same indices, in the same order, and no piece where it kept
// nothing. **And since W286 by both rules** — a triangle no larger than `k_own_reach_m` its
// centre's tile's alone, and every tile keeping what reaches it — each against the test's own
// reading (`reference_cut`). On the sheet as laid, turned and stretched, 30 km wide, two
// kilometres across (its tree a level deeper), and tipped and mirrored (pitched about x, turned
// about y, its x axis negative: the query's terms a turn about y alone leaves at zero), round the
// block, on tiles of the sheet 400 m off it, at a corner of the sheet and on the middle of an edge
// (where the tree's root box ends); and on the block's facades cut to their tiles too
// (`clip_tiles` 1: every facade reaching more than one tile), meshes with walls, reveals and sills
// at eight scales.
TEST_CASE("scene_collision: a tile's cut is the triangles W272's cut kept, word for word") {
  struct Laid {
    facade_fixture::Sheet sheet;
    bool tipped = false;
  };
  Laid laid[5];
  laid[1].sheet = turned_sheet();
  laid[2].sheet.stretch = Vec3{30.0f, 1.0f, 30.0f};
  laid[3].sheet.size = 2000.0f;
  laid[4].tipped = true;
  const Quat tip =
      quat_from_axis_angle(Vec3::unit_x(), 0.3f) * quat_from_axis_angle(Vec3::unit_y(), 0.35f);
  const Vec3 tip_scale{-1.25f, 1.0f, 0.8f};
  u32 compared = 0;
  for (const Laid& l : laid) {
    const facade_fixture::Sheet& sheet = l.sheet;
    renderer::SceneData scene;
    city(scene, sheet);
    Quat rotation = quat_from_axis_angle(Vec3::unit_y(), sheet.turn);
    Vec3 scale = sheet.stretch;
    if (l.tipped) {
      std::string error;
      renderer::SceneInstance i;
      i.mesh = scene.parts.size() - 1;
      i.transform.position = facade_fixture::k_block_middle;
      i.transform.rotation = tip;
      i.transform.scale = tip_scale;
      gfx::InstanceDesc desc;
      REQUIRE_MESSAGE(
          renderer::make_instance(scene, i, scene.instances.back().first_pair, desc, &error),
          error);
      scene.instances.back() = desc;
      rotation = tip;
      scale = tip_scale;
    }
    // A corner of the sheet and the middle of an edge, 20 m in, where the sheet lies.
    const f32 in = 0.5f * sheet.size - 20.0f;
    const auto on_sheet = [&](Vec3 local) {
      return middle() +
             DVec3{rotate(rotation, Vec3{local.x * scale.x, local.y * scale.y, local.z * scale.z})};
    };
    const WorldPos places[4] = {middle(), WorldPos{348.0, 0.0, -252.0},
                                on_sheet(Vec3{in, 0.0f, -in}), on_sheet(Vec3{0.0f, 0.0f, in})};
    ProxySource copy;
    copy.build(scene, Config{}.mesh_error_m);
    // Both rules (W286): a triangle its centre's tile's alone, the default, and every tile keeping
    // what reaches it (`own_reach_m` 0), each on the sheet's cuts and on the facades' (`clip` 1).
    for (const u32 round : {0u, 1u, 2u, 3u}) {
      const u32 clip = (round & 1u) != 0u ? 1u : k_clip_tiles;
      const f32 own = (round & 2u) != 0u ? 0.0f : k_own_reach_m;
      std::string error;
      CollisionView cut;
      CollisionView whole;
      REQUIRE_MESSAGE(
          cut.create(scene, nullptr, with_clip(clip, own), 1.5f, &error, nullptr, &copy), error);
      CHECK(cut.collision().stats().own_reach_m == own);
      REQUIRE_MESSAGE(whole.create(scene, nullptr, with_clip(0), 1.5f, &error, nullptr, &copy),
                      error);
      for (const WorldPos at : places) {
        cut.update(at);
        whole.update(at);
        const u32 n = compare_cuts(scene, copy, cut.collision(), whole.collision());
        CHECK(n > 0);
        compared += n;
      }
    }
  }
  MESSAGE(compared << " cut pieces held to W272's cut and W286's rule over it");
}
