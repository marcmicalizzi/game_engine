// A mesh a kilometre across under a block of facades (W272; docs/subsystems/scene_collision.md,
// "A mesh a kilometre across"; the Toronto proof of concept's gaps G-T76 and G-T37). The city's
// ground, streets and rail are each one imported mesh about a kilometre wide, binned on every 32 m
// tile it reaches; until W272 every held tile's compound held its whole proxy, which the debug draw
// walked a tile at a time (so a frame drew nothing) and a landing built whole. No device and no
// window: the scene is facade_fixture.h's block and its sheet, a twenty-fifth of a city mesh's
// density, so the cases run in seconds in a debug build; the city's density is the bench's
// (`scene_collision.landing_kilometre`).

#include <core/jobs/job_system.h>
#include <core/time/time.h>
#include <domain/physics/character.h>
#include <domain/physics/physics.h>
#include <systems/renderer/scene.h>
#include <systems/scene_collision/collision_draw.h>
#include <systems/scene_collision/scene_collision.h>
#include <systems/world/world.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <facade_fixture.h>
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
void city(renderer::SceneData& scene) {
  std::string error;
  const facade_fixture::Sheet sheet;
  REQUIRE_MESSAGE(facade_fixture::facade_scene(8, 8, true, scene, error, false, 12.0f, 8, &sheet),
                  error);
}

constexpr u32 k_sheet_triangles = 20000;

WorldPos middle() {
  return WorldPos{static_cast<f64>(facade_fixture::k_block_middle.x), 0.0,
                  static_cast<f64>(facade_fixture::k_block_middle.z)};
}

Config with_clip(u32 tiles) {
  Config c;
  c.clip_tiles = tiles;
  return c;
}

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

// A piece's triangles as their corners' bits, in the piece's order.
void corners(const HeldPiece& piece, bool only_reaching, Vector<u32>& out) {
  out.clear();
  for (u32 t = 0; t + 2 < piece.indices.size(); t += 3) {
    if (only_reaching && !reaches(piece, t)) continue;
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
// kilometre away leaves none resident, and back it builds them again.
TEST_CASE("scene_collision: a tile holds what reaches it of a mesh a kilometre across") {
  renderer::SceneData scene;
  city(scene);
  const u32 sheet = scene.instances.size() - 1;
  std::string error;
  CollisionView cut;
  CollisionView whole;
  REQUIRE_MESSAGE(cut.create(scene, nullptr, Config{}, 1.5f, &error), error);
  REQUIRE_MESSAGE(whole.create(scene, nullptr, with_clip(0), 1.5f, &error), error);
  cut.update(middle());
  whole.update(middle());
  const SceneCollision& a = cut.collision();
  const SceneCollision& b = whole.collision();
  REQUIRE(a.held_tiles() == 9);
  REQUIRE(b.held_tiles() == 9);
  u64 held = 0;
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
    corners(pa, false, got);
    corners(pb, true, want);
    CHECK(got == want);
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
        const bool in = centre.x >= 0.0f && centre.x < 32.0f && centre.z >= 0.0f && centre.z < 32.0f;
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
CityWalk walk_city(u32 clip_tiles) {
  renderer::SceneData scene;
  city(scene);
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
// at once, where the cut leaves it in the one to four bodies whose tile or skirt it reaches, and
// the solver sums different contact lists. The walk is the same walk: its feet within a millimetre
// of each other at every one of the 4,800 ticks. And the cut walk is a function of its inputs: run
// twice, every state the same.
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
  CHECK(cut.clip_triangles == 9 * 32);
  CHECK(whole.clip_builds == 0);
  // The whole sheet's proxy is not built: the cut landing's proxies are the facades' and the cuts.
  CHECK(cut.proxy_triangles + k_sheet_triangles == whole.proxy_triangles + cut.clip_triangles);
  CHECK(cut.proxy_bytes < whole.proxy_bytes);
}
