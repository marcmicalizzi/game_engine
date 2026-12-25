// What the cut of a wide mesh left owed (W286; docs/subsystems/scene_collision.md, "A triangle has
// one tile"): the seam between two tiles' cuts of one mesh. No device and no window: a welded
// sheet 400 m across, alone in its scene, held by a ring of 32 m tiles round a walker.
//
// The sheet (`plate_mesh`) is a grid of 10 m squares sharing their corners, each corner at one of
// four heights up to 30 cm by a hash of its place: a surface a walker crosses as ground (a facet
// tilts 3 % at most) with no two squares in one plane, cut within a millimetre so the proxy is its
// own triangles (`k_plate_error_m`). Its middle stands at (1040, 1040), so the tiles' edges at
// x = 1056 and z = 1056 cross its squares 6 m from their west and south sides.

#include <core/math/math.h>
#include <domain/geometry/cluster_lod.h>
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
#include <array>
#include <bit>
#include <cmath>
#include <facade_fixture.h>
#include <span>
#include <string>

using namespace engine;
using namespace engine::scene_collision;

namespace {

// A welded sheet: `size` across in squares of `cell`, its middle at the mesh's origin, the corner
// (i, j) at height `rise * x` plus a third of `bump` times a hash of (i, j) from 0 to 3.
struct Plate {
  f32 size = 400.0f;
  f32 cell = 10.0f;
  f32 rise = 0.0f;
  f32 bump = 0.3f;
};

u32 plate_squares(const Plate& p) { return static_cast<u32>(p.size / p.cell + 0.5f); }

f32 plate_corner_y(const Plate& p, u32 i, u32 j) {
  const f32 half = 0.5f * static_cast<f32>(plate_squares(p)) * p.cell;
  const f32 x = static_cast<f32>(i) * p.cell - half;
  // Four heights by a hash of the corner, so no line of corners is level and no strip of the
  // sheet is a plane (a chessboard of two heights is corrugated iron: level along one diagonal,
  // and thinned along it at no error).
  const u32 h = ((i * 73856093u) ^ (j * 19349663u)) >> 3;
  return p.rise * x + p.bump * static_cast<f32>(h & 3u) * (1.0f / 3.0f);
}

void plate_mesh(const Plate& p, Vector<Vec3>& positions, Vector<u32>& indices) {
  const u32 n = plate_squares(p);
  const f32 half = 0.5f * static_cast<f32>(n) * p.cell;
  for (u32 j = 0; j <= n; ++j)
    for (u32 i = 0; i <= n; ++i)
      positions.push_back(Vec3{static_cast<f32>(i) * p.cell - half, plate_corner_y(p, i, j),
                               static_cast<f32>(j) * p.cell - half});
  const auto at = [n](u32 i, u32 j) { return j * (n + 1) + i; };
  for (u32 j = 0; j < n; ++j) {
    for (u32 i = 0; i < n; ++i) {
      // Counter-clockwise seen from above: (b - a) x (c - a) is up, the side a walker stands on.
      const u32 a = at(i, j), b = at(i, j + 1), c = at(i + 1, j + 1), d = at(i + 1, j);
      for (const u32 v : {a, b, d, b, c, d})
        indices.push_back(v);
    }
  }
}

// The sheet's own height over the mesh-frame point (x, z): the triangle of its square the point is
// over, the square split along the diagonal between its two corners of one colour's other, as
// `plate_mesh` splits it.
f64 plate_height(const Plate& p, f64 x, f64 z) {
  const u32 n = plate_squares(p);
  const f64 cell = static_cast<f64>(p.cell);
  const f64 half = 0.5 * static_cast<f64>(n) * cell;
  const f64 gx = (x + half) / cell;
  const f64 gz = (z + half) / cell;
  const u32 i = static_cast<u32>(std::clamp(std::floor(gx), 0.0, static_cast<f64>(n - 1)));
  const u32 j = static_cast<u32>(std::clamp(std::floor(gz), 0.0, static_cast<f64>(n - 1)));
  const f64 u = gx - static_cast<f64>(i);
  const f64 v = gz - static_cast<f64>(j);
  const f64 ya = static_cast<f64>(plate_corner_y(p, i, j));
  const f64 yb = static_cast<f64>(plate_corner_y(p, i, j + 1));
  const f64 yc = static_cast<f64>(plate_corner_y(p, i + 1, j + 1));
  const f64 yd = static_cast<f64>(plate_corner_y(p, i + 1, j));
  return u + v <= 1.0 ? ya + u * (yd - ya) + v * (yb - ya)
                      : yc + (1.0 - u) * (yb - yc) + (1.0 - v) * (yd - yc);
}

// Where the sheet's one instance stands: its middle, a turn about +y and a scale an axis (an odd
// number of negative axes mirrors it).
struct Placing {
  Vec3 at{1040.0f, 0.0f, 1040.0f};
  f32 turn = 0.0f;
  Vec3 stretch{1.0f, 1.0f, 1.0f};
};

void plate_scene(const Plate& plate, const Placing& placing, renderer::SceneData& scene) {
  Vector<Vec3> positions;
  Vector<u32> indices;
  plate_mesh(plate, positions, indices);
  std::string error;
  Vector<geometry::ClusterLodMesh> lods;
  geometry::ClusterLodMesh lod;
  REQUIRE_MESSAGE(
      geometry::build_cluster_lod(std::span<const Vec3>(positions.data(), positions.size()),
                                  std::span<const u32>(indices.data(), indices.size()),
                                  geometry::ClusterLodOptions{}, lod, &error),
      error);
  lods.push_back(std::move(lod));
  REQUIRE_MESSAGE(geometry::merge_cluster_meshes(
                      std::span<const geometry::ClusterLodMesh>(lods.data(), lods.size()),
                      scene.lod, scene.parts, &error),
                  error);
  scene.mesh_fit.resize(scene.parts.size(), Mat4::identity());
  scene.terrain_mesh = ~0u;
  renderer::SceneInstance i;
  i.mesh = 0;
  i.transform.position = placing.at;
  i.transform.rotation = quat_from_axis_angle(Vec3::unit_y(), placing.turn);
  i.transform.scale = placing.stretch;
  gfx::InstanceDesc desc;
  REQUIRE_MESSAGE(renderer::make_instance(scene, i, 0, desc, &error), error);
  scene.instances.push_back(desc);
  scene.pair_count = scene.parts[0].cluster_count;
}

u32 plate_triangles(const Plate& p) { return 2 * plate_squares(p) * plate_squares(p); }

world::RingParams seam_ring(f32 tile_size, u32 budget) {
  world::RingParams p;
  p.tile_size = tile_size;
  p.ring_count = 1;
  for (f32& r : p.radius)
    r = 0.0f;
  p.radius[0] = 1.5f;
  p.max_activations = budget;
  p.max_deactivations = 2 * budget;
  return p;
}

physics::WorldOptions seam_physics() {
  physics::WorldOptions o;
  o.max_bodies = 1024;
  o.max_body_pairs = 4096;
  o.max_contact_constraints = 4096;
  return o;
}

// How the sheet is held: cut to each 32 m tile (the default); cut by the rule before W286, every
// tile keeping every triangle that reaches it or its skirt (`own_reach_m` 0); whole in every 32 m
// tile it reaches (`clip_tiles` 0); or whole in one body (a tile 2,048 m across, which the sheet
// stands inside, so no second body holds any of it: what one surface gives the walker when it is
// held once).
enum class Hold { cut, reach, whole, one_body };

// **The proxy is the sheet's own triangles**: the cases ask for a proxy within a millimetre of the
// mesh, under the error of its DAG's first level (4 mm on this sheet: a thousandth of a percent of
// its size, which the build gives a collapse that moves nothing), so every cut keeps every 10 m
// triangle. At the default 5 cm the same sheet's proxy is a quarter of them, tens of metres long.
constexpr f32 k_plate_error_m = 0.001f;

Config hold_config(Hold hold, f32 mesh_error_m = k_plate_error_m) {
  Config c;
  c.mesh_error_m = mesh_error_m;
  if (hold == Hold::reach) c.own_reach_m = 0.0f;
  if (hold == Hold::whole || hold == Hold::one_body) c.clip_tiles = 0;
  if (hold == Hold::one_body) c.tile_size = 2048.0f;
  return c;
}

struct Leg {
  Vec3 move{};
  u32 ticks = 0;
};

struct SeamWalk {
  Vector<u64> hashes;     // the character's chain after every step
  Vector<WorldPos> path;  // its feet after every step
  Vector<u32> contacts;   // `CharacterBody::contact_count` after every step
  Vector<u8> grounded;    // 1 where it stood on ground it can stand on
  u32 capped = 0;         // steps whose collection reached the backend's cap
  Stats stats;
};

// A walker dropped at `start` on the sheet, the ring filled at once, then a step a tick with the
// ring's update before it, as engine-view's walk and W272's `walk_city`: 240 Hz, 5 m/s.
SeamWalk seam_walk(const renderer::SceneData& scene, Hold hold, WorldPos start,
                   std::span<const Leg> legs) {
  const Config config = hold_config(hold);
  physics::World physics;
  REQUIRE(physics.init(seam_physics()) == physics::Status::Ok);
  SceneCollision collision;
  std::string error;
  REQUIRE_MESSAGE(collision.create(physics, scene, nullptr, config, &error), error);
  world::World world(seam_ring(config.tile_size, 2));
  world.add_consumer(collision.consumer());
  sim::ObserverSet observers;
  observers.add(start, 1.0f);
  world.update(observers, 0, true);
  physics::CharacterBody body;
  physics::CharacterConfig c;
  c.step_hz = 240;
  c.walk_speed = 5.0f;
  REQUIRE(body.create(physics, c, start) == physics::Status::Ok);
  SeamWalk out;
  u64 tick = 0;
  for (const Leg& leg : legs) {
    physics::CharacterInput input;
    input.move = leg.move;
    for (u32 k = 0; k < leg.ticks; ++k) {
      ++tick;
      observers.clear();
      observers.add(body.feet(), 1.0f);
      world.update(observers, tick, false);
      (void)collision.follow(body);
      REQUIRE(body.step(input) == physics::Status::Ok);
      out.hashes.push_back(body.hash());
      out.path.push_back(body.feet());
      out.contacts.push_back(body.contact_count());
      out.grounded.push_back(body.state().ground == physics::Ground::OnGround ? u8{1} : u8{0});
      out.capped += body.contacts_capped() ? 1u : 0u;
    }
  }
  out.stats = collision.stats();
  return out;
}

struct ContactSum {
  u64 sum = 0;
  u32 most = 0;
  u32 over = 0;   // steps with more contacts than the one body's walk had at that step
  u32 under = 0;  // and with fewer
};

ContactSum contact_sum(const SeamWalk& walk, const SeamWalk& one) {
  ContactSum s;
  for (u32 k = 0; k < walk.contacts.size(); ++k) {
    s.sum += walk.contacts[k];
    s.most = std::max(s.most, walk.contacts[k]);
    s.over += walk.contacts[k] > one.contacts[k] ? 1u : 0u;
    s.under += walk.contacts[k] < one.contacts[k] ? 1u : 0u;
  }
  return s;
}

f64 most_apart(const SeamWalk& a, const SeamWalk& b) {
  f64 apart = 0.0;
  for (u32 k = 0; k < a.path.size() && k < b.path.size(); ++k) {
    const DVec3 d = a.path[k] - b.path[k];
    apart = std::max(apart, std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z));
  }
  return apart;
}

u32 states_differing(const SeamWalk& a, const SeamWalk& b) {
  u32 differ = 0;
  for (u32 k = 0; k < a.hashes.size() && k < b.hashes.size(); ++k)
    differ += a.hashes[k] == b.hashes[k] ? 0u : 1u;
  return differ;
}

// A held triangle by what it is: its three corners' bits in the mesh's frame at the instance's
// scale, which are the same floats in every tile's cut of it (W272).
using TriangleKey = std::array<u32, 9>;

void held_triangles(const SceneCollision& collision, Vector<TriangleKey>& out) {
  out.clear();
  for (u32 t = 0; t < collision.held_tiles(); ++t) {
    HeldTile tile;
    REQUIRE(collision.held_tile(t, tile));
    for (u32 p = 0; p < tile.pieces; ++p) {
      HeldPiece piece;
      REQUIRE(collision.held_piece(t, p, piece));
      for (u32 i = 0; i + 2 < piece.indices.size(); i += 3) {
        TriangleKey key{};
        for (u32 k = 0; k < 3; ++k) {
          const Vec3 v = piece.vertices[piece.indices[i + k]];
          key[3 * k] = std::bit_cast<u32>(v.x);
          key[3 * k + 1] = std::bit_cast<u32>(v.y);
          key[3 * k + 2] = std::bit_cast<u32>(v.z);
        }
        out.push_back(key);
      }
    }
  }
}

// The triangles held, and how many of them are a second or later copy of one held already.
struct HeldCount {
  u32 held = 0;
  u32 copies = 0;
};

HeldCount held_count(const SceneCollision& collision) {
  Vector<TriangleKey> keys;
  held_triangles(collision, keys);
  std::sort(keys.begin(), keys.end());
  HeldCount n;
  n.held = keys.size();
  for (u32 k = 1; k < keys.size(); ++k)
    n.copies += keys[k] == keys[k - 1] ? 1u : 0u;
  return n;
}

}  // namespace

// **A surface on a seam is met once** (W286, item 1; docs: "A triangle has one tile"). The walker
// keeps a contact for every triangle of every body in its reach, so a triangle held by two tiles'
// compounds is two contacts of one surface, and four where four tiles meet. Until W286 a tile's cut
// held every triangle that reaches the tile or its metre of skirt, so each of the sheet's 10 m
// triangles round a seam was in two to four compounds: walked across a tile's edge and along one
// over the corner where four tiles meet, the walker's contacts a step were up to four times what
// the same sheet in one body gives. Now a triangle no larger than `k_own_reach_m` is its centre's
// tile's alone, and the count is the one body's at every step.
//
// What makes it fail: a tile's cut keeping a triangle another tile's cut keeps (the copies counted
// over the nine tiles, and the contacts over the walks), or a triangle no tile keeps (the held
// triangles of the nine fewer than the whole proxy's that reach them; the walk off the ground).
TEST_CASE("scene_collision: a surface on a seam between two cuts is met once") {
  const Plate plate;
  renderer::SceneData scene;
  plate_scene(plate, Placing{}, scene);

  // The nine tiles round the corner: every triangle held once.
  std::string error;
  CollisionView cut;
  CollisionView whole;
  REQUIRE_MESSAGE(cut.create(scene, nullptr, hold_config(Hold::cut), 1.5f, &error), error);
  REQUIRE_MESSAGE(whole.create(scene, nullptr, hold_config(Hold::whole), 1.5f, &error), error);
  const WorldPos middle{1040.0, 0.0, 1040.0};
  cut.update(middle);
  whole.update(middle);
  REQUIRE(cut.collision().held_tiles() == 9);
  REQUIRE(whole.collision().held_tiles() == 9);
  const HeldCount held = held_count(cut.collision());
  const HeldCount held_whole = held_count(whole.collision());
  // The whole proxy keeps every triangle of the sheet (`k_plate_error_m`).
  CHECK(held_whole.held == 9 * plate_triangles(plate));
  MESSAGE("the nine tiles' cuts hold " << held.held << " triangles, " << held.copies
                                       << " of them a copy of one another tile holds");
  CHECK(held.copies == 0);
  // The nine tiles are 96 m square and the sheet's squares 10 m, the tiles' west and south edges
  // 4 m past a square's: the squares whose two triangles' centres stand in the 96 m are nine or
  // ten a side, and a triangle's centre is a third or two thirds of the way across its square.
  CHECK(held.held >= 2 * 9 * 9);
  CHECK(held.held <= 2 * 10 * 10);

  // Across the edge x = 1056 (east, then back west), and along it over the corner where four tiles
  // meet (north to south is +z here, then back): 5 m/s, a tick a 48th of a metre.
  const Leg across[] = {
      {Vec3{}, 60}, {Vec3{1.0f, 0.0f, 0.0f}, 1200}, {Vec3{-1.0f, 0.0f, 0.0f}, 1200}};
  const Leg along[] = {
      {Vec3{}, 60}, {Vec3{0.0f, 0.0f, 1.0f}, 1200}, {Vec3{0.0f, 0.0f, -1.0f}, 1200}};
  const WorldPos across_start{1044.0, 0.4, 1047.0};
  const WorldPos along_start{1056.0, 0.4, 1044.0};
  struct Case {
    const char* name;
    WorldPos start;
    std::span<const Leg> legs;
  };
  const Case cases[] = {{"across the edge", across_start, across},
                        {"along the edge", along_start, along}};
  for (const Case& c : cases) {
    const SeamWalk one = seam_walk(scene, Hold::one_body, c.start, c.legs);
    const SeamWalk a = seam_walk(scene, Hold::cut, c.start, c.legs);
    const SeamWalk again = seam_walk(scene, Hold::cut, c.start, c.legs);
    const SeamWalk w = seam_walk(scene, Hold::whole, c.start, c.legs);
    const SeamWalk r = seam_walk(scene, Hold::reach, c.start, c.legs);
    REQUIRE(a.contacts.size() == one.contacts.size());
    const ContactSum s_one = contact_sum(one, one);
    const ContactSum s_cut = contact_sum(a, one);
    const ContactSum s_whole = contact_sum(w, one);
    const ContactSum s_reach = contact_sum(r, one);
    u32 off_ground = 0;
    u32 off_ground_one = 0;
    for (u32 k = 60; k < a.grounded.size(); ++k) {
      off_ground += a.grounded[k] != 0 ? 0u : 1u;
      off_ground_one += one.grounded[k] != 0 ? 0u : 1u;
    }
    MESSAGE(std::string(c.name) << ", " << a.contacts.size() << " steps: contacts in one body "
                                << s_one.sum << " (most a step " << s_one.most
                                << "); cut to its tiles " << s_cut.sum << " (most " << s_cut.most
                                << ", " << s_cut.over << " steps over the one body's, "
                                << s_cut.under << " under); by the rule before W286 " << s_reach.sum
                                << " (most " << s_reach.most << ", " << s_reach.over
                                << " steps over); whole in every tile " << s_whole.sum << " (most "
                                << s_whole.most << ", " << s_whole.over
                                << " steps over); the cut's feet at most "
                                << most_apart(a, one) * 1000.0 << " mm from the one body's and "
                                << most_apart(a, w) * 1000.0 << " mm from the whole's and "
                                << most_apart(a, r) * 1000.0 << " mm from the rule before's; "
                                << off_ground << " steps off the ground (the one body's "
                                << off_ground_one << "); capped " << a.capped << "; run again, "
                                << states_differing(a, again) << " states differ");
    // One surface, one contact a triangle in reach: the cut's count is the one body's at every
    // step.
    CHECK(s_cut.over == 0);
    CHECK(s_cut.under == 0);
    CHECK(s_cut.sum == s_one.sum);
    // The rule before W286 meets the surface more than once on these walks (so the counts above
    // are a test of the rule, not of the walk), and the whole proxy in every tile is still met
    // once a tile that holds it (a mesh that is not cut: docs, "A triangle has one tile", what is
    // left).
    CHECK(s_reach.over > 0);
    CHECK(s_reach.sum > s_one.sum);
    CHECK(s_whole.sum > s_reach.sum);
    CHECK(off_ground == off_ground_one);
    CHECK(a.capped == 0);
    CHECK(states_differing(a, again) == 0);
    // The same walk as on the sheet held once, and as on it whole: within W272's millimetre.
    CHECK(most_apart(a, one) < 0.001);
    CHECK(most_apart(a, w) < 0.001);
    CHECK(most_apart(a, r) < 0.001);
    CHECK(a.stats.clip_builds == a.stats.activated);
  }
}

namespace {

// What the held tiles hold of the sheet, read in the world: the triangles (as `held_triangles`
// names them, corners in the proxy's order), how many face down (the normal of the corners as
// wound, turned into the world, with y below zero), and how many have their centre inside the
// square the held tiles cover.
struct HeldWorld {
  Vector<TriangleKey> keys;
  u32 facing_down = 0;
  u32 centred = 0;
};

HeldWorld held_world(const SceneCollision& collision, bool first_tile_only) {
  HeldWorld out;
  f64 x0 = 1e300, x1 = -1e300, z0 = 1e300, z1 = -1e300;
  for (u32 t = 0; t < collision.held_tiles(); ++t) {
    HeldTile tile;
    REQUIRE(collision.held_tile(t, tile));
    x0 = std::min(x0, tile.corner.x);
    x1 = std::max(x1, tile.corner.x + 32.0);
    z0 = std::min(z0, tile.corner.z);
    z1 = std::max(z1, tile.corner.z + 32.0);
  }
  for (u32 t = 0; t < collision.held_tiles(); ++t) {
    HeldTile tile;
    REQUIRE(collision.held_tile(t, tile));
    for (u32 p = 0; p < tile.pieces; ++p) {
      HeldPiece piece;
      REQUIRE(collision.held_piece(t, p, piece));
      for (u32 i = 0; i + 2 < piece.indices.size(); i += 3) {
        TriangleKey key{};
        Vec3 v[3];
        for (u32 k = 0; k < 3; ++k) {
          v[k] = piece.vertices[piece.indices[i + k]];
          key[3 * k] = std::bit_cast<u32>(v[k].x);
          key[3 * k + 1] = std::bit_cast<u32>(v[k].y);
          key[3 * k + 2] = std::bit_cast<u32>(v[k].z);
        }
        const Vec3 normal = rotate(piece.rotation, cross(v[1] - v[0], v[2] - v[0]));
        out.facing_down += normal.y > 0.0f ? 0u : 1u;
        const Vec3 centre = (v[0] + v[1] + v[2]) * (1.0f / 3.0f);
        const WorldPos at =
            tile.corner + DVec3{piece.offset} + DVec3{rotate(piece.rotation, centre)};
        const bool in = at.x >= x0 && at.x < x1 && at.z >= z0 && at.z < z1;
        out.centred += in ? 1u : 0u;
        if (in || !first_tile_only) out.keys.push_back(key);
      }
    }
    if (first_tile_only) break;
  }
  std::sort(out.keys.begin(), out.keys.end());
  return out;
}

}  // namespace

// **A cut mesh turned, stretched unevenly and mirrored** (W286, item 2; docs: "A triangle has one
// tile"). The 400 m sheet placed with a turn of 30 degrees, a
// stretch of 0.8 by 0.6 and its x axis negative — a mirror, which reverses every triangle's
// winding — and the same with a stretch of 1.5 by 0.75, whose triangles (15 by 7.5 m) are past
// `k_own_reach_m` and so are kept by every tile they reach. For each: the nine tiles' cuts hold
// exactly the whole proxy's triangles whose centre stands in the nine tiles (every one once under
// the reach, none missing past it), **wound as the whole proxy winds them** (the cut puts a
// mirror's winding back, as the whole proxy's cut does: the same corners in the same order, every
// face up), and a walk over three tile edges meets the same surface as the sheet whole in every
// tile: the feet within W272's millimetre at every step, and the cut walk the same states twice.
//
// What makes it fail: a cut that reads the mirror's sign, the turn or the stretch differently
// from the whole proxy's (a triangle facing down, a key the whole proxy has not, a count off), a
// tile's test made in a frame the placement was not carried into (a triangle missing or twice),
// or a seam the walker's feet leave the whole's walk at.
TEST_CASE(
    "scene_collision: a cut mesh turned, stretched unevenly and mirrored walks as it does whole") {
  struct Laid {
    const char* name;
    Vec3 stretch;
    bool owned;  // its triangles are within `k_own_reach_m`
  };
  const Laid laid[] = {{"0.8 by 0.6, mirrored", Vec3{-0.8f, 1.0f, 0.6f}, true},
                       {"1.5 by 0.75, mirrored", Vec3{-1.5f, 1.0f, 0.75f}, false}};
  for (const Laid& l : laid) {
    const Plate plate;
    Placing placing;
    placing.turn = 0.5235988f;
    placing.stretch = l.stretch;
    renderer::SceneData scene;
    plate_scene(plate, placing, scene);

    std::string error;
    CollisionView cut;
    CollisionView whole;
    REQUIRE_MESSAGE(cut.create(scene, nullptr, hold_config(Hold::cut), 1.5f, &error), error);
    REQUIRE_MESSAGE(whole.create(scene, nullptr, hold_config(Hold::whole), 1.5f, &error), error);
    CHECK(cut.collision().stats().clipped_instances == 1);
    CHECK(whole.collision().stats().clipped_instances == 0);
    CHECK(whole.collision().stats().refused_instances == 0);
    const WorldPos middle{1040.0, 0.0, 1040.0};
    cut.update(middle);
    whole.update(middle);
    REQUIRE(cut.collision().held_tiles() == 9);
    REQUIRE(whole.collision().held_tiles() == 9);
    const HeldWorld got = held_world(cut.collision(), false);
    const HeldWorld want = held_world(whole.collision(), true);
    u32 copies = 0;
    Vector<TriangleKey> distinct;
    for (u32 k = 0; k < got.keys.size(); ++k) {
      if (k > 0 && got.keys[k] == got.keys[k - 1])
        ++copies;
      else
        distinct.push_back(got.keys[k]);
    }
    // Every key the cuts hold is one of the whole proxy's, corners in its order.
    Vector<TriangleKey> whole_keys;
    {
      HeldTile tile;
      REQUIRE(whole.collision().held_tile(0, tile));
      for (u32 p = 0; p < tile.pieces; ++p) {
        HeldPiece piece;
        REQUIRE(whole.collision().held_piece(0, p, piece));
        CHECK(piece.indices.size() / 3 == plate_triangles(plate));
        for (u32 i = 0; i + 2 < piece.indices.size(); i += 3) {
          TriangleKey key{};
          for (u32 k = 0; k < 3; ++k) {
            const Vec3 v = piece.vertices[piece.indices[i + k]];
            key[3 * k] = std::bit_cast<u32>(v.x);
            key[3 * k + 1] = std::bit_cast<u32>(v.y);
            key[3 * k + 2] = std::bit_cast<u32>(v.z);
          }
          whole_keys.push_back(key);
        }
      }
      std::sort(whole_keys.begin(), whole_keys.end());
    }
    u32 unknown = 0;
    for (const TriangleKey& key : distinct)
      unknown += std::binary_search(whole_keys.begin(), whole_keys.end(), key) ? 0u : 1u;
    // And every triangle of the whole proxy whose centre stands in the nine tiles is held.
    u32 missing = 0;
    for (const TriangleKey& key : want.keys)
      missing += std::binary_search(distinct.begin(), distinct.end(), key) ? 0u : 1u;
    MESSAGE(std::string(l.name) << ": the nine tiles' cuts hold " << got.keys.size()
                                << " triangles, " << copies << " a copy of another tile's, "
                                << got.facing_down << " facing down, " << unknown
                                << " not the whole proxy's; of the whole proxy's "
                                << want.keys.size() << " with their centre in the nine tiles, "
                                << missing << " missing (" << want.facing_down
                                << " of the whole proxy's face down)");
    CHECK(got.facing_down == 0);
    CHECK(want.facing_down == 0);
    CHECK(unknown == 0);
    CHECK(missing == 0);
    CHECK(want.keys.size() > 100);
    if (l.owned) {
      CHECK(copies == 0);
      CHECK(distinct.size() == want.keys.size());
    } else {
      CHECK(copies > 0);  // past the reach: every tile a triangle reaches keeps it
      CHECK(distinct.size() >= want.keys.size());
    }

    // East over an edge, south over another, then back north-west over a corner's tile.
    const Leg legs[] = {{Vec3{}, 60},
                        {Vec3{1.0f, 0.0f, 0.0f}, 1500},
                        {Vec3{0.0f, 0.0f, 1.0f}, 1500},
                        {Vec3{-0.7071068f, 0.0f, -0.7071068f}, 1500}};
    const WorldPos start{1044.0, 0.7, 1047.0};
    const SeamWalk a = seam_walk(scene, Hold::cut, start, legs);
    const SeamWalk again = seam_walk(scene, Hold::cut, start, legs);
    const SeamWalk w = seam_walk(scene, Hold::whole, start, legs);
    const SeamWalk one = seam_walk(scene, Hold::one_body, start, legs);
    const ContactSum s_cut = contact_sum(a, one);
    u32 off_ground = 0;
    u32 off_ground_whole = 0;
    for (u32 k = 60; k < a.grounded.size(); ++k) {
      off_ground += a.grounded[k] != 0 ? 0u : 1u;
      off_ground_whole += w.grounded[k] != 0 ? 0u : 1u;
    }
    const WorldPos end = a.path[a.path.size() - 1];
    MESSAGE(
        std::string(l.name) << ": " << a.path.size() << " steps, " << a.stats.activated
                            << " tiles activated; the cut's feet at most "
                            << most_apart(a, w) * 1000.0 << " mm from the whole's and "
                            << most_apart(a, one) * 1000.0 << " mm from the one body's; contacts "
                            << s_cut.sum << " against the one body's " << contact_sum(one, one).sum
                            << " (" << s_cut.over << " steps over, " << s_cut.under << " under); "
                            << off_ground << " steps off the ground (whole " << off_ground_whole
                            << "); it ends at (" << end.x << ", " << end.y << ", " << end.z
                            << "); run again, " << states_differing(a, again) << " states differ");
    CHECK(most_apart(a, w) < 0.001);
    CHECK(most_apart(a, one) < 0.001);
    CHECK(states_differing(a, again) == 0);
    CHECK(off_ground == off_ground_whole);
    CHECK(a.stats.activated == w.stats.activated);
    CHECK(a.stats.activated > 9);  // the walk crossed tiles' edges
    CHECK(a.stats.clip_builds == a.stats.activated);
    CHECK(end.y > -0.05);
    CHECK(end.y < 0.45);  // on the sheet, whose corners stand up to 0.3 m
    if (l.owned) {
      CHECK(s_cut.over == 0);
      CHECK(s_cut.under == 0);
    }
  }
}

namespace {

// How a walk follows the sheet: over the steps after the first `skip`, the feet's height over the
// sheet's own surface under them (least and most), the most that stand-off changes in one step,
// the least and most a step advances along the leg's direction as a share of the walk's 5 m/s,
// and the steps not on ground it can stand on.
struct Follow {
  f64 least = 1e300;
  f64 most = -1e300;
  f64 step = 0.0;
  f64 slowest = 1e300;
  f64 fastest = -1e300;
  u32 off_ground = 0;
};

Follow follow_plate(const Plate& plate, const Placing& placing, const SeamWalk& walk,
                    std::span<const Leg> legs, u32 skip) {
  Follow f;
  const f64 nominal = 5.0 / 240.0;
  u32 k = 0;
  f64 before = 0.0;
  for (const Leg& leg : legs) {
    for (u32 n = 0; n < leg.ticks; ++n, ++k) {
      const WorldPos at = walk.path[k];
      const f64 over = at.y - plate_height(plate, at.x - static_cast<f64>(placing.at.x),
                                           at.z - static_cast<f64>(placing.at.z));
      if (k >= skip) {
        f.least = std::min(f.least, over);
        f.most = std::max(f.most, over);
        f.step = std::max(f.step, std::fabs(over - before));
        f.off_ground += walk.grounded[k] != 0 ? 0u : 1u;
        // Not a leg's first steps: the walker takes a few to turn round.
        if (n >= 24 && (leg.move.x != 0.0f || leg.move.z != 0.0f)) {
          const DVec3 d = at - walk.path[k - 1];
          const f64 along =
              (d.x * static_cast<f64>(leg.move.x) + d.z * static_cast<f64>(leg.move.z)) / nominal;
          f.slowest = std::min(f.slowest, along);
          f.fastest = std::max(f.fastest, along);
        }
      }
      before = over;
    }
  }
  return f;
}

}  // namespace

// **A sloped sheet welded across a cut's open edge** (W286, item 3; docs: "A triangle has one
// tile"). The sheet rising 20 cm a metre to the east (11.3 degrees, under the walker's 40), its
// squares sharing their corners, so the proxy's weld joins every triangle to its neighbours — and
// each tile's cut ends in an open edge where the neighbours are another tile's. Walked up across
// the tile edge x = 1056 and back down, and along it over the corner where four tiles meet and
// back: **the walker's height follows the slope** — the feet between 5 and 9 mm over the sheet's
// own surface under them at every step (the capsule's round bottom on a slope; 6.3 to 7.7
// measured), **that stand-off changing by less than a millimetre in any step** (0.69 mm at most,
// where a step of the walk is 2 cm of ground and 4 mm of climb, so a seam it caught on, climbed
// or dropped through would show as a step of centimetres) — and it never stalls: every step
// advances between 0.9 and 1.01 of the walk's 5 m/s along its heading. The same bounds hold for
// the sheet held once, and the cut's feet are within W272's millimetre of it at every step.
// (Held once the stand-off's largest change in a step is 0.24 mm across the edge and 0.004 mm
// along it; the cut's 0.69 mm is the walker passing from one tile's body to the next, the same
// by the rule before W286: under the bound, and not explained here.)
//
// What makes it fail: an open edge the capsule meets as an edge (a contact whose normal leans
// against the heading: a stall, or a hop), a triangle under the seam that no held tile keeps (the
// feet sink, the stand-off negative, steps off the ground), or one kept twice at different floats.
TEST_CASE(
    "scene_collision: a sloped sheet welded across a cut's open edge is walked as one slope") {
  Plate plate;
  plate.rise = 0.2f;
  const Placing placing;
  renderer::SceneData scene;
  plate_scene(plate, placing, scene);
  const auto on_plate = [&](f64 x, f64 z) {
    return WorldPos{x, plate_height(plate, x - 1040.0, z - 1040.0) + 0.3, z};
  };
  const Leg across[] = {
      {Vec3{}, 60}, {Vec3{1.0f, 0.0f, 0.0f}, 1200}, {Vec3{-1.0f, 0.0f, 0.0f}, 1200}};
  const Leg along[] = {
      {Vec3{}, 60}, {Vec3{0.0f, 0.0f, 1.0f}, 1200}, {Vec3{0.0f, 0.0f, -1.0f}, 1200}};
  struct Case {
    const char* name;
    WorldPos start;
    std::span<const Leg> legs;
  };
  const Case cases[] = {{"up across the edge and down", on_plate(1044.0, 1047.0), across},
                        {"along the edge and back", on_plate(1056.0, 1044.0), along}};
  for (const Case& c : cases) {
    const SeamWalk a = seam_walk(scene, Hold::cut, c.start, c.legs);
    const SeamWalk again = seam_walk(scene, Hold::cut, c.start, c.legs);
    const SeamWalk one = seam_walk(scene, Hold::one_body, c.start, c.legs);
    const SeamWalk r = seam_walk(scene, Hold::reach, c.start, c.legs);
    const Follow f = follow_plate(plate, placing, a, c.legs, 60);
    const Follow f_one = follow_plate(plate, placing, one, c.legs, 60);
    const Follow f_reach = follow_plate(plate, placing, r, c.legs, 60);
    const ContactSum s = contact_sum(a, one);
    const auto line = [](const Follow& w) {
      return std::to_string(w.least * 1000.0) + " to " + std::to_string(w.most * 1000.0) +
             " mm over the sheet, a step's change at most " + std::to_string(w.step * 1000.0) +
             " mm, a step's advance " + std::to_string(w.slowest) + " to " +
             std::to_string(w.fastest) + " of the walk's, " + std::to_string(w.off_ground) +
             " steps off the ground";
    };
    MESSAGE(std::string(c.name) << ": cut " << line(f) << "; held once " << line(f_one)
                                << "; by the rule before W286 " << line(f_reach)
                                << "; the cut's feet at most " << most_apart(a, one) * 1000.0
                                << " mm from the one body's and " << most_apart(a, r) * 1000.0
                                << " mm from the rule before's; contacts " << s.sum << " ("
                                << s.over << " steps over the one body's, " << s.under
                                << " under); run again, " << states_differing(a, again)
                                << " states differ");
    for (const Follow* w : {&f, &f_one}) {
      CHECK(w->least > 0.005);
      CHECK(w->most < 0.009);
      CHECK(w->step < 0.001);
      CHECK(w->slowest > 0.9);
      CHECK(w->fastest < 1.01);
      CHECK(w->off_ground == 0);
    }
    CHECK(most_apart(a, one) < 0.001);
    CHECK(states_differing(a, again) == 0);
    CHECK(s.over == 0);
    CHECK(s.under == 0);
    CHECK(a.stats.clip_builds == a.stats.activated);
  }
}

namespace {

// Every held tile's pieces as their bits — where each piece stands, its turn, its vertices and its
// indices — by tile.
struct TileBits {
  i32 x = 0;
  i32 z = 0;
  Vector<u32> words;
};

Vector<TileBits> held_bits(const SceneCollision& collision) {
  Vector<TileBits> out;
  for (u32 t = 0; t < collision.held_tiles(); ++t) {
    HeldTile tile;
    REQUIRE(collision.held_tile(t, tile));
    TileBits bits;
    bits.x = tile.coord.x;
    bits.z = tile.coord.z;
    bits.words.push_back(tile.pieces);
    for (u32 p = 0; p < tile.pieces; ++p) {
      HeldPiece piece;
      REQUIRE(collision.held_piece(t, p, piece));
      for (const f32 f : {piece.offset.x, piece.offset.y, piece.offset.z, piece.rotation.x,
                          piece.rotation.y, piece.rotation.z, piece.rotation.w})
        bits.words.push_back(std::bit_cast<u32>(f));
      bits.words.push_back(static_cast<u32>(piece.vertices.size()));
      for (const Vec3 v : piece.vertices)
        for (const f32 f : {v.x, v.y, v.z})
          bits.words.push_back(std::bit_cast<u32>(f));
      for (const u32 i : piece.indices)
        bits.words.push_back(i);
    }
    out.push_back(std::move(bits));
  }
  return out;
}

// The same tiles holding the same bits, in whatever order the consumer holds them (the order they
// were taken in, which a release and a build change).
bool same_tiles(const Vector<TileBits>& a, const Vector<TileBits>& b) {
  if (a.size() != b.size()) return false;
  for (const TileBits& ta : a) {
    bool found = false;
    for (const TileBits& tb : b)
      found = found || (ta.x == tb.x && ta.z == tb.z && ta.words == tb.words);
    if (!found) return false;
  }
  return true;
}

// What a release must give back and a build take again: the counts and bytes the consumer and the
// backend hold now.
struct Resident {
  u32 tiles = 0;
  u32 bodies = 0;
  u32 placements = 0;
  u32 proxies = 0;
  u32 proxy_triangles = 0;
  u32 clip_proxies = 0;
  u32 clip_triangles = 0;
  u64 proxy_bytes = 0;
  u64 compound_bytes = 0;
  u32 world_bodies = 0;
  bool operator==(const Resident&) const = default;
};

Resident resident(const SceneCollision& collision, const physics::World& physics) {
  const Stats s = collision.stats();
  Resident r;
  r.tiles = s.tiles;
  r.bodies = s.bodies;
  r.placements = s.placements;
  r.proxies = s.proxies;
  r.proxy_triangles = s.proxy_triangles;
  r.clip_proxies = s.clip_proxies;
  r.clip_triangles = s.clip_triangles;
  r.proxy_bytes = s.proxy_bytes;
  r.compound_bytes = s.compound_bytes;
  r.world_bodies = physics.body_count();
  return r;
}

}  // namespace

// **A tile released and built again within one frame** (W286, item 4; docs: "A triangle has one
// tile"). A tile's cut of a wide mesh is kept by the tiles that hold it and let go with the last
// (`clip_proxy_for`, `release_tile_proxies`), so a ring that lets a tile go and takes it again
// between two steps of the walker — a teleport out and back, a ring made anew — frees the cut's
// shape and builds it again while the walker's last contacts still name the freed body. Here the
// ring round a walker standing on a tile's edge (four tiles held) is moved away and back with no
// step between, sixty times: a tile to the east (the two western tiles let go and built again,
// the two under the walker's east side kept), and two kilometres off (all four). After every round:
// **the result is the first build's** — every held tile's pieces the same bits, place, turn,
// vertices and indices; **the reservation is not leaked** — the cuts resident, their triangles, the
// proxies' and compounds' bytes, the pieces and the bodies, the consumer's and the physics world's,
// are what they were, and the cuts built over the rounds are exactly the tiles taken again; and
// **nothing reads the released tile's shapes** — the walker, whose contacts were with the bodies
// let go, steps on and stays where it stood to the micron, on the ground, with the contacts it had,
// and a ray down beside it lands on the sheet at the height it did.
//
// What makes it fail: a cut's reference kept by a tile that let it go (the residents grow), a cut
// freed while a tile still names it (the pieces differ, or the walker falls), a build that reads
// the cut it replaced, or a walker stepped against a body that is gone. The second and the last
// are a read of freed memory, which this case shows only where it changes an answer: the
// sanitizer preset is where it would show as itself.
TEST_CASE("scene_collision: a tile released and built again within one frame is the first build") {
  const Plate plate;
  renderer::SceneData scene;
  plate_scene(plate, Placing{}, scene);
  Config config = hold_config(Hold::cut);
  config.keep_shapes = true;
  physics::World physics;
  REQUIRE(physics.init(seam_physics()) == physics::Status::Ok);
  SceneCollision collision;
  std::string error;
  REQUIRE_MESSAGE(collision.create(physics, scene, nullptr, config, &error), error);
  // No budget, so a ring change is whole at once, and no band a tile is kept through past the
  // radius, so the ring moved a tile east lets the two western tiles go.
  world::RingParams ring = seam_ring(config.tile_size, 0);
  ring.hysteresis = 0.0f;
  world::World world(ring);
  world.add_consumer(collision.consumer());
  // On the tile edge x = 1056, 2 m from the corner where four tiles meet: its capsule over two
  // tiles' cuts.
  const WorldPos home{1056.0, plate_height(plate, 16.0, 14.0) + 0.3, 1054.0};
  const WorldPos east{home.x + 32.0, home.y, home.z};
  const WorldPos distant{home.x + 2048.0, home.y, home.z};
  sim::ObserverSet at;
  const auto ring_round = [&](WorldPos p, u64 tick) {
    at.clear();
    at.add(p, 1.0f);
    world.update(at, tick, true);
  };
  ring_round(home, 0);
  physics::CharacterBody body;
  physics::CharacterConfig c;
  c.step_hz = 240;
  c.walk_speed = 5.0f;
  REQUIRE(body.create(physics, c, home) == physics::Status::Ok);
  u64 tick = 0;
  const auto stand = [&](u32 steps) {
    for (u32 k = 0; k < steps; ++k) {
      ++tick;
      ring_round(body.feet(), tick);
      (void)collision.follow(body);
      REQUIRE(body.step(physics::CharacterInput{}) == physics::Status::Ok);
    }
  };
  const auto ground_under = [&](f64 dx) {
    physics::RayHit hit;
    const WorldPos from{home.x + dx, home.y + 5.0, home.z};
    REQUIRE(physics.cast_ray(from, Vec3{0.0f, -10.0f, 0.0f}, hit));
    return hit.position.y;
  };
  stand(120);
  REQUIRE(body.state().ground == physics::Ground::OnGround);
  const Vector<TileBits> first = held_bits(collision);
  u32 first_triangles = 0;
  for (const TileBits& t : first)
    first_triangles += t.words[0];
  const Resident held = resident(collision, physics);
  const WorldPos stood = body.feet();
  const u32 contacts = body.contact_count();
  const f64 west_y = ground_under(-0.5);
  const f64 east_y = ground_under(0.5);
  // On an edge the ring of 1.5 tiles holds the four tiles round the corner beside it (the next
  // row's middles are 48.7 m off).
  REQUIRE(held.tiles == 4);
  REQUIRE(first.size() == 4);
  CHECK(first_triangles == 4);  // a piece a tile: the sheet's cut
  CHECK(held.clip_proxies == 4);
  CHECK(contacts >= 1);
  const u64 built = collision.stats().clip_builds;
  const u64 activated = collision.stats().activated;

  u32 differing = 0;
  u32 leaked = 0;
  u32 off_ground = 0;
  u32 contacts_differ = 0;
  f64 moved = 0.0;
  f64 ray_moved = 0.0;
  u64 built_away_east = 0;
  for (u32 round = 0; round < 60; ++round) {
    const bool all = (round % 2) != 0;
    // Away and back with no step of the walker between: one frame's two ring changes.
    const u64 built_before = collision.stats().clip_builds;
    ring_round(all ? distant : east, tick);
    const Stats away = collision.stats();
    if (all) {
      CHECK(away.clip_proxies == 0);
      CHECK(away.clip_triangles == 0);
    } else {
      // A tile east the ring holds four tiles again: the two it shares, their cuts kept, and two
      // new ones, their cuts built.
      CHECK(away.clip_proxies == 4);
      built_away_east += away.clip_builds - built_before;
    }
    ring_round(home, tick);
    differing += same_tiles(held_bits(collision), first) ? 0u : 1u;
    leaked += resident(collision, physics) == held ? 0u : 1u;
    stand(4);
    off_ground += body.state().ground == physics::Ground::OnGround ? 0u : 1u;
    contacts_differ += body.contact_count() == contacts ? 0u : 1u;
    const DVec3 d = body.feet() - stood;
    moved = std::max(moved, std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z));
    ray_moved = std::max(ray_moved, std::fabs(ground_under(-0.5) - west_y));
    ray_moved = std::max(ray_moved, std::fabs(ground_under(0.5) - east_y));
  }
  const Stats after = collision.stats();
  MESSAGE("sixty rounds away and back in a frame: "
          << after.clip_builds - built << " cuts built again over " << after.activated - activated
          << " tiles taken (" << built_away_east << " of the cuts for the ring a tile east); "
          << differing << " rounds held other pieces, " << leaked
          << " left other counts or bytes resident (" << held.clip_proxies << " cuts of "
          << held.clip_triangles << " triangles, " << held.proxy_bytes << " proxy bytes, "
          << held.compound_bytes << " compound bytes, " << held.world_bodies
          << " bodies); the walker moved at most " << moved * 1.0e6 << " um, " << off_ground
          << " rounds off the ground, " << contacts_differ << " with other contacts than its "
          << contacts << "; a ray's ground moved at most " << ray_moved * 1.0e6 << " um");
  CHECK(differing == 0);
  CHECK(leaked == 0);
  // A round east: two tiles taken there and their cuts built, two let go at home and built again.
  // A round far off: four tiles taken there, where no sheet is, and the four at home built again.
  CHECK(built_away_east == 30 * 2);
  CHECK(after.clip_builds - built == 30 * 4 + 30 * 4);
  CHECK(after.activated - activated == 30 * 4 + 30 * 8);
  CHECK(off_ground == 0);
  CHECK(contacts_differ == 0);
  CHECK(moved < 1.0e-6);
  CHECK(ray_moved == 0.0);
}

// **The sphere only where it is read** (W286, item 5; docs: "The collision's own copy"). W272
// kept a sphere round every copied cluster's points in the copy's cluster record, 16 bytes of its
// 40, for the cut to one tile of a wide mesh to test before it reads a triangle; a scene none of
// whose meshes is cut paid them for nothing. The record is 24 bytes again, and a cut mesh's
// spheres are its tree's, made from the copy's points when the tree is built. Held here on the
// facade block alone (no instance cut) and with the kilometre sheet beside it (one): the copy's
// bytes are its records' sizes and nothing more, 16 bytes a copied cluster under what W272 kept;
// the block alone keeps no tree and no sphere; the sheet's tree keeps one sphere a cluster of the
// sheet's mesh and no other's, counted in `Stats::cluster_tree_bytes`; and each sphere holds every
// point of its cluster.
//
// What makes it fail: a sphere kept in the copy's record (the copy's bytes over the sum), a tree
// or its spheres built for a mesh that is not cut, a tree's spheres left out of the bytes it
// reports, or a sphere made from another cluster's points (a point outside it: the cut would pass
// over a cluster that reaches the tile, and a walker would fall through what it left out).
TEST_CASE("scene_collision: the copy keeps a cluster's sphere only for a mesh that is cut") {
  for (const bool with_sheet : {false, true}) {
    renderer::SceneData scene;
    std::string error;
    const facade_fixture::Sheet sheet;
    REQUIRE_MESSAGE(facade_fixture::facade_scene(8, 8, true, scene, error, false, 12.0f, 8,
                                                 with_sheet ? &sheet : nullptr),
                    error);
    ProxySource copy;
    copy.build(scene, Config{}.mesh_error_m);
    CollisionView view;
    REQUIRE_MESSAGE(view.create(scene, nullptr, Config{}, 1.5f, &error, nullptr, &copy), error);
    const Stats s = view.collision().stats();
    const ProxySource::Counts n = copy.counts();
    // The copy by its own accounting: its vectors hold what they need and no more.
    const u64 meshes = scene.parts.size();  // a record a mesh of the scene, copied or not
    const u64 records = meshes * sizeof(ProxySource::Mesh) +
                        u64{n.clusters} * sizeof(ProxySource::Cluster) +
                        u64{n.emptied} * sizeof(ProxySource::Emptied) +
                        u64{copy.points().size()} * (sizeof(Vec3) + sizeof(u32)) +
                        n.triangles * (sizeof(u32) + sizeof(u16));
    // W272's record was 40 bytes, and the tree kept no sphere of its own.
    const u64 copy_before = copy.bytes() + u64{n.clusters} * 16u;
    const u64 tree_before =
        s.cluster_tree_bytes - (with_sheet ? u64{n.clusters - 576u} * 16u : u64{0});
    MESSAGE(std::string(with_sheet ? "the block and the kilometre sheet: " : "the block: ")
            << "the copy " << copy.bytes() << " bytes for " << n.clusters << " clusters and "
            << n.triangles << " triangles, " << copy_before << " with W272's spheres; "
            << s.cluster_trees << " tree of " << s.cluster_tree_bytes << " bytes, " << tree_before
            << " without its spheres; together " << copy.bytes() + s.cluster_tree_bytes
            << " against " << copy_before + tree_before);
    CHECK(n.clusters == (with_sheet ? 2091u : 576u));
    CHECK(copy.bytes() == records);
    CHECK(s.cluster_trees == (with_sheet ? 1u : 0u));
    CHECK(s.clipped_instances == (with_sheet ? 1u : 0u));
    if (!with_sheet) {
      CHECK(s.cluster_tree_bytes == 0);
      continue;
    }
    // The sheet is the scene's last mesh: its tree, built as `create` builds it.
    const ProxySource::Mesh* mesh = copy.mesh(static_cast<u32>(scene.parts.size() - 1));
    REQUIRE(mesh != nullptr);
    ClusterTree tree;
    tree.build(copy, *mesh);
    CHECK(tree.bytes() == s.cluster_tree_bytes);
    const std::span<const ProxySource::Cluster> clusters = copy.clusters(*mesh);
    REQUIRE(tree.spheres().size() == clusters.size());
    CHECK(clusters.size() < n.clusters);  // the block's clusters have none
    const std::span<const Vec3> points = copy.points();
    const std::span<const u32> triangles = copy.triangles();
    u32 outside = 0;
    f32 widest = 0.0f;
    for (u32 c = 0; c < clusters.size(); ++c) {
      const ProxySource::Sphere sphere = tree.spheres()[c];
      widest = std::max(widest, sphere.radius);
      for (u32 t = 0; t < clusters[c].triangle_count; ++t) {
        const u32 packed = triangles[clusters[c].first_triangle + t];
        for (u32 k = 0; k < 3; ++k) {
          const Vec3 p = points[clusters[c].first_point + ((packed >> (8 * k)) & 0xFFu)];
          outside += length(p - sphere.center) <= sphere.radius * 1.00001f + 1.0e-5f ? 0u : 1u;
        }
      }
    }
    MESSAGE("the sheet's " << clusters.size() << " spheres, the widest " << widest
                           << " m: " << outside << " corners outside their cluster's");
    CHECK(outside == 0);
    CHECK(widest > 0.0f);
  }
}

// **A ring too small for a triangle's one tile keeps every copy** (W286; docs: "A triangle has one
// tile", what holds the owner). The reach `create` settles on is a function of the ring it is told
// of: 8 m at the walk's 1.5 tiles, `(0.9 - 0.7071) * 32 - 1` = 5.17 m at 0.9, none at 0.5, the
// smallest `walk.collision.radius_tiles`; the view tells it its own ring. And a cast near the
// ring's rim over a cut mesh is not covered, since what it crosses may be a tile's that is not
// held: at 1.5 tiles round (1040, 1040) the ring holds x from 992 to 1088, so with a reach of 8 m
// 1070 to 1074 is covered and 1081 to 1084 is not, and by the rule before W286 both are.
//
// What makes it fail: the ring's radius untold or unread (the reach 8 m at every ring: a walker at
// half a tile's radius stands on triangles no held tile keeps), a ring not said taken for the
// walk's 1.5 tiles where the host builds ahead a tile or less, or a coverage that asks the tile
// under the cast alone (a miss there would read as a clear path).
TEST_CASE("scene_collision: a triangle's one tile is one the ring holds, or a cast says so") {
  const Plate plate;
  renderer::SceneData scene;
  plate_scene(plate, Placing{}, scene);
  const WorldPos middle{1040.0, 0.0, 1040.0};
  std::string error;
  const auto reach_at = [&](f32 radius_tiles) {
    CollisionView view;
    REQUIRE_MESSAGE(view.create(scene, nullptr, hold_config(Hold::cut), radius_tiles, &error),
                    error);
    return view.collision().stats().own_reach_m;
  };
  CHECK(reach_at(1.5f) == k_own_reach_m);
  CHECK(reach_at(1.0f) == k_own_reach_m);
  CHECK(reach_at(0.9f) == doctest::Approx(5.1726).epsilon(1.0e-3));
  CHECK(reach_at(0.5f) == 0.0f);

  // A host that says no ring is taken to have its build-ahead radius less one, never under half a
  // tile, and the walk's 1.5 only where it builds nothing ahead (`create` itself: the view always
  // says its ring). So one that builds a tile ahead or less gets the rule before W286.
  const auto unsaid_reach_at = [&](f32 ahead_tiles) {
    Config config = hold_config(Hold::cut);
    config.prefetch_radius_tiles = ahead_tiles;
    REQUIRE(config.ring_radius_tiles == 0.0f);
    physics::World physics;
    REQUIRE(physics.init(seam_physics()) == physics::Status::Ok);
    SceneCollision collision;
    REQUIRE_MESSAGE(collision.create(physics, scene, nullptr, config, &error), error);
    return collision.stats().own_reach_m;
  };
  CHECK(unsaid_reach_at(0.0f) == k_own_reach_m);
  CHECK(unsaid_reach_at(2.5f) == k_own_reach_m);
  CHECK(unsaid_reach_at(1.0f) == 0.0f);
  CHECK(unsaid_reach_at(0.5f) == 0.0f);

  for (const Hold hold : {Hold::cut, Hold::reach}) {
    CollisionView view;
    REQUIRE_MESSAGE(view.create(scene, nullptr, hold_config(hold), 1.5f, &error), error);
    view.update(middle);
    const SceneCollision& c = view.collision();
    REQUIRE(c.held_tiles() == 9);
    CHECK(c.covers_segment(WorldPos{1070.0, 5.0, 1040.0}, WorldPos{1074.0, 5.0, 1040.0}));
    CHECK(c.covers(WorldPos{1084.0, 5.0, 1040.0}));
    CHECK(c.covers_segment(WorldPos{1081.0, 5.0, 1040.0}, WorldPos{1084.0, 5.0, 1040.0}) ==
          (hold == Hold::reach));
    CHECK_FALSE(c.covers_segment(WorldPos{1084.0, 5.0, 1040.0}, WorldPos{1092.0, 5.0, 1040.0}));
  }
}

// **A ring near one tile covers the ground under its walker** (W286). A triangle over the feet has
// its centre within the reach of them, so its tile meets the disc of the reach; the square round
// that disc meets a tile more at its corner, which a ring near one tile never brings. Here the
// walker stands `in` metres inside the corner (1056, 1056) on both sides: the tile past the corner
// has its middle `(16 + in) * 1.4142` m off, past the ring, and its nearest point `in * 1.4142` m
// off, past the reach (3.57, 5.17, 8 and 8 m), while the reach itself is over `in`.
//
// What makes it fail: a coverage that asks for the square's tiles, which is false at every one of
// these for as long as the walker stands there, so a scene with no terrain is never ready.
TEST_CASE("scene_collision: a ring near one tile covers the ground under its walker") {
  const Plate plate;
  renderer::SceneData scene;
  plate_scene(plate, Placing{}, scene);
  struct Stand {
    f32 ring;
    f64 in;
  };
  for (const Stand& s :
       {Stand{0.85f, 3.4}, Stand{0.9f, 4.8}, Stand{1.0f, 7.5}, Stand{1.05f, 7.9}}) {
    CAPTURE(s.ring);
    std::string error;
    CollisionView view;
    REQUIRE_MESSAGE(view.create(scene, nullptr, hold_config(Hold::cut), s.ring, &error), error);
    const WorldPos feet{1056.0 - s.in, 0.0, 1056.0 - s.in};
    view.update(feet);
    const SceneCollision& c = view.collision();
    // The square meets the tile past the corner, and the ring does not hold it.
    REQUIRE(static_cast<f64>(c.stats().own_reach_m) > s.in);
    REQUIRE_FALSE(c.covers(WorldPos{1060.0, 0.0, 1060.0}));
    CHECK(c.covers_segment(feet, feet));
  }
}

// **A swept sphere is covered where its sides are** (W286). A sphere touches a triangle up to its
// radius beside its path, so the triangle's centre is up to the reach and the radius off it. The
// ring of 1.5 tiles round (1040, 1040) holds x to 1088, and the paths run 8 m along z, sampled
// every 4 m, so 2 m is the most between a point and a sample. At x = 1078 a ray asks to
// 1078 + sqrt(8^2 + 2^2) = 1086.2 and a sphere of 1 m to 1087.2, both held; one of 4 m asks to
// 1078 + sqrt(12^2 + 2^2) = 1090.2, and is not covered. By the rule before W286 the reach is 0 and
// a triangle is kept where it is touched: at x = 1085 a ray is covered, and a sphere of 4 m, whose
// side lies over a tile not held, is not.
//
// What makes it fail: a coverage that asks for the path's own band whatever the radius, or one
// that asks nothing beside the path at a reach of 0.
TEST_CASE("scene_collision: a swept sphere near the ring's rim is covered only if its sides are") {
  const Plate plate;
  renderer::SceneData scene;
  plate_scene(plate, Placing{}, scene);
  std::string error;
  CollisionView cut;
  CollisionView reach;
  REQUIRE_MESSAGE(cut.create(scene, nullptr, hold_config(Hold::cut), 1.5f, &error), error);
  REQUIRE_MESSAGE(reach.create(scene, nullptr, hold_config(Hold::reach), 1.5f, &error), error);
  const WorldPos middle{1040.0, 0.0, 1040.0};
  cut.update(middle);
  reach.update(middle);
  const auto along = [](const CollisionView& view, f64 x, f32 radius) {
    return view.collision().covers_segment(WorldPos{x, 5.0, 1036.0}, WorldPos{x, 5.0, 1044.0},
                                           radius);
  };
  CHECK(along(cut, 1078.0, 0.0f));
  CHECK(along(cut, 1078.0, 1.0f));
  CHECK_FALSE(along(cut, 1078.0, 4.0f));
  CHECK(along(reach, 1085.0, 0.0f));
  CHECK_FALSE(along(reach, 1085.0, 4.0f));
}
