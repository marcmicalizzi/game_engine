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
#include <systems/scene_collision/scene_collision.h>
#include <systems/world/world.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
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
[[maybe_unused]] f64 plate_height(const Plate& p, f64 x, f64 z) {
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
