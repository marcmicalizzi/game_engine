// **How an instance collides** (W206; docs/subsystems/scene_collision.md, "How an instance
// collides"): a scene's instance says what a prop says (`engine.scene.Instance.collision`, version
// 5) — its mesh's proxy, a declared box, or no body — read whole and streamed alike. The Toronto
// proof of concept's gap G-T37 asked for it: a building's outline as a box, so its facade's reveals
// and sills are never cut, built or met. No device; the facades are facade_fixture.h's, small.
//
// The facades stand in a row along x, 12 m apart from x = 6, their faces toward +z at z = 6, each
// at scale 0.9, their sills 0.12 m proud of the face. The box every case declares is a metre in
// front of the face in the instance's frame — z from 0 to 1, 3 m tall and 2 m wide — so at its
// scale it stands from z = 6 to 6.9, past every sill: a walker going -z is stopped at 6.9 by the
// box and before 6.5 by the mesh, and the two are told apart by where it stops.

#include <core/jobs/job_system.h>
#include <domain/physics/character.h>
#include <domain/physics/physics.h>
#include <domain/scene_gen/scene_gen.h>
#include <systems/renderer/scene.h>
#include <systems/scene_collision/scene_collision.h>
#include <systems/world/world.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <chrono>
#include <cmath>
#include <facade_fixture.h>
#include <fstream>
#include <string>
#include <thread>

using namespace engine;
using namespace engine::scene_collision;

namespace {

constexpr f64 k_face_z = 6.0;
constexpr f64 k_box_face_z = 6.0 + 0.9 * 1.0;  // the box's front at the facade's 0.9

renderer::PropCollider box_collider() {
  renderer::PropCollider c;
  c.shape = renderer::PropShape::box;
  c.half_extents = Vec3{1.0f, 1.5f, 0.5f};
  c.center = Vec3{0.0f, 1.5f, 0.5f};
  return c;
}

renderer::PropCollider none_collider() {
  renderer::PropCollider c;
  c.shape = renderer::PropShape::none;
  return c;
}

// `count` facades read whole (facade_fixture.h), each its own mesh at scale 0.9.
void facades(u32 count, renderer::SceneData& scene) {
  std::string error;
  REQUIRE_MESSAGE(facade_fixture::facade_scene(count, 1, true, scene, error, false, 12.0f, count),
                  error);
}

Config ahead_config() {
  Config c;
  c.prefetch_radius_tiles = 2.5f;
  c.ring_radius_tiles = 1.5f;
  c.prefetch_slots = 8;
  c.proxy_ahead_m = 256.0f;
  return c;
}

jobs::JobSystemConfig two_workers() {
  jobs::JobSystemConfig c;
  c.performance_workers = 2;
  c.pin_threads = false;
  return c;
}

world::RingParams ring_params() {
  world::RingParams p;
  p.tile_size = 32.0f;
  p.ring_count = 1;
  for (f32& r : p.radius)
    r = 0.0f;
  p.radius[0] = 1.5f;
  p.max_activations = 2;
  p.max_deactivations = 4;
  return p;
}

// `prefetch` at a hover until every proxy handed over is built, a minute at most.
void hover(SceneCollision& collision, WorldPos at) {
  const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(60);
  while (std::chrono::steady_clock::now() < until) {
    collision.prefetch(at);
    if (collision.proxies_ahead_pending() == 0) return;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
}

struct Walk {
  Stats stats;
  WorldPos feet{};
  Vector<u64> hashes;
};

// A walker set down at `start` on a floor and walked along `toward` for five seconds at 3 m/s,
// with the builds ahead on two workers or none; the counts read once the jobs ahead have returned.
Walk walk_from(const renderer::SceneData& scene, WorldPos start, Vec3 toward, bool ahead) {
  physics::World physics;
  physics::WorldOptions o;
  o.max_bodies = 1024;
  o.max_body_pairs = 4096;
  o.max_contact_constraints = 4096;
  REQUIRE(physics.init(o) == physics::Status::Ok);
  physics::ShapeId floor_shape;
  REQUIRE(physics.create_box(Vec3{100.0f, 0.5f, 100.0f}, floor_shape) == physics::Status::Ok);
  physics::BodyDesc floor;
  floor.shape = floor_shape;
  floor.transform.position = WorldPos{16.0, -0.5, 16.0};
  floor.motion = physics::MotionType::Static;
  floor.layer = physics::Layer::Static;
  physics::BodyId floor_body;
  REQUIRE(physics.create_body(floor, floor_body) == physics::Status::Ok);
  jobs::JobSystem workers(two_workers());
  SceneCollision collision;
  std::string error;
  REQUIRE_MESSAGE(collision.create(physics, scene, nullptr, ahead ? ahead_config() : Config{},
                                   &error, nullptr, ahead ? &workers : nullptr),
                  error);
  world::World world(ring_params());
  world.add_consumer(collision.consumer());
  if (ahead) hover(collision, start);
  sim::ObserverSet observers;
  observers.add(start, 1.0f);
  world.update(observers, 0, true);
  physics::CharacterBody body;
  physics::CharacterConfig c;
  c.step_hz = 240;
  c.walk_speed = 3.0f;
  REQUIRE(body.create(physics, c, start) == physics::Status::Ok);
  physics::CharacterInput input;
  input.move = toward;
  Walk out;
  for (u64 tick = 1; tick <= 1200; ++tick) {
    if (ahead) collision.prefetch(body.feet());
    observers.clear();
    observers.add(body.feet(), 1.0f);
    world.update(observers, tick, false);
    (void)collision.follow(body);
    REQUIRE(body.step(input) == physics::Status::Ok);
    out.hashes.push_back(body.hash());
  }
  if (ahead) hover(collision, body.feet());
  out.stats = collision.stats();
  out.feet = body.feet();
  return out;
}

// The walker set down at (x, 12) and walked toward -z.
Walk walk(const renderer::SceneData& scene, f64 x, bool ahead) {
  return walk_from(scene, WorldPos{x, 0.02, 12.0}, Vec3{0.0f, 0.0f, -1.0f}, ahead);
}

// **A streamed scene's instances** (the `authored` generator's placements carry the declared body
// as `scene_gen::Placement::collider`; authored_tests.cpp holds that it does): a generator of the
// test's own hands, on tile (0, 0), the facade at x = 6 declared a box (collider 1), at x = 18
// declared none (collider 2), and at x = 30 with none declared.
bool streamed_open(const JsonValue&, const scene_gen::Context&, void** state, std::string*) {
  *state = nullptr;
  return true;
}
void streamed_close(void*) noexcept {}
bool streamed_expand(void*, const scene_gen::Context&, scene_gen::Placements&, std::string*) {
  return true;
}
bool streamed_meshes(void*, const scene_gen::Context&, Vector<scene_gen::PlacementMesh>& out,
                     std::string*) {
  for (u32 k = 0; k < 3; ++k)
    out.push_back(scene_gen::PlacementMesh{"facade", "facade", 0, {}, 0.0f});
  return true;
}
bool streamed_tile(void*, scene_gen::TileCoord tile, const scene_gen::Context&,
                   scene_gen::Placements& out, std::string*) {
  if (tile.x != 0 || tile.z != 0) return true;
  for (u32 k = 0; k < 3; ++k) {
    scene_gen::Placement p;
    p.mesh = k;
    p.position = WorldPos{6.0 + 12.0 * k, 0.0, k_face_z};
    p.scale = Vec3{0.9f, 0.9f, 0.9f};
    p.collider = static_cast<u16>(k < 2 ? k + 1 : 0);
    p.id = k + 1;
    out.instances.push_back(p);
  }
  return true;
}
constexpr scene_gen::PlacementGeneratorDesc k_streamed{.name = "instance_collision_test",
                                                       .open = &streamed_open,
                                                       .close = &streamed_close,
                                                       .expand = &streamed_expand,
                                                       .meshes = &streamed_meshes,
                                                       .tile = &streamed_tile};
const scene_gen::Registrar k_streamed_registrar{k_streamed};

}  // namespace

// **A box instance stops a walker at its box, and its mesh is never cut** (W206). One facade read
// whole, declared a box: the walker going -z stops at the box's front less its radius, a metre
// proud of the face, and the tile's one piece is the box's twelve triangles — no proxy of the
// facade is cut or built, however many triangles it has. The same facade with nothing declared
// stops the walker at its sills, by its proxy.
TEST_CASE("scene_collision: an instance declared a box is one shape of twelve triangles") {
  renderer::SceneData plain;
  facades(1, plain);
  const u32 facade_triangles =
      facade_fixture::facade_mesh(facade_fixture::facade_for(0, true)).indices.size() / 3;
  renderer::SceneData boxed;
  facades(1, boxed);
  boxed.colliders.push_back(box_collider());
  boxed.instance_colliders.push_back(1);

  const Walk by_mesh = walk(plain, 6.0, false);
  const Walk by_box = walk(boxed, 6.0, false);
  MESSAGE("by its mesh the walker stops at z " << by_mesh.feet.z << " (" << by_mesh.stats.proxies
                                               << " proxy, " << by_mesh.stats.proxy_triangles
                                               << " triangles); by its box at z " << by_box.feet.z);
  CHECK(by_mesh.stats.proxies == 1);
  CHECK(by_mesh.stats.box_shapes == 0);
  CHECK(by_mesh.feet.z > k_face_z);
  CHECK(by_mesh.feet.z < k_box_face_z);
  // The box: one shape of twelve triangles, the facade's proxy neither cut nor built.
  CHECK(by_mesh.stats.proxy_triangles == facade_triangles);  // the cut keeps every one
  CHECK(by_box.stats.box_shapes == 1);
  CHECK(by_box.stats.box_triangles == 12);
  CHECK(by_box.stats.box_pieces == 1);
  CHECK(by_box.stats.placements == 1);
  CHECK(by_box.stats.proxies == 0);
  CHECK(by_box.stats.proxy_triangles == 0);
  CHECK(by_box.stats.proxy_cut_ns == 0);
  // Stopped at its front less the capsule's radius (0.3 m) and the backend's padding.
  CHECK(by_box.feet.z > k_box_face_z + 0.25);
  CHECK(by_box.feet.z < k_box_face_z + 0.4);
  CHECK(std::fabs(by_box.feet.x - 6.0) < 0.05);
}

// **A box a scene writes today walks the states it walked** (W220; docs: "How an instance
// collides"). The box of the case above, declared as a scene written before a box could turn or an
// instance carry several (no turn, one box): the walker's 1,200 states folded to one word, pinned
// on the tree before W220 (msvc-debug, 2026-12-02), so a box turned by nothing is the twelve
// triangles it was, to the bit. The backend is built cross-platform deterministic, so the pin holds
// on every compiler. **Walked twice** (W270): against the box built here, and against the body the
// scene reader makes of a file written in the old form (`shape`, `half_extents` and `center` and no
// other field), so a reader that read such a body to another turn, centre or count of boxes is
// caught too. Only the body is the file's: the facade it stands for is the fixture's.
TEST_CASE("scene_collision: a present-day declared box walks the states it walked") {
  constexpr u64 k_present_day_box_walk = 0x8fafb75eaf79718dull;
  const test::TempDir tmp("scene_collision_old_form");
  REQUIRE(tmp.ok());
  const std::string path = tmp.file("old-form.json");
  {
    std::ofstream f(path, std::ios::binary);
    f << R"({"format":"engine.scene.v1","name":"old-form","meshes":[{"name":"a","path":"a.glb"}],)"
         R"("instances":[{"mesh":0,"translation":[6,0,6],"scale":[0.9,0.9,0.9],)"
         R"("collision":{"shape":"Box","half_extents":[1,1.5,0.5],"center":[0,1.5,0.5]}}]})";
    REQUIRE(f.good());
  }
  renderer::SceneDesc desc;
  std::string error;
  REQUIRE_MESSAGE(renderer::read_scene_file(path, desc, error), error);
  REQUIRE(desc.instances.size() == 1);
  REQUIRE(desc.colliders.size() == 1);
  for (const bool from_file : {false, true}) {
    CAPTURE(from_file);
    renderer::SceneData boxed;
    facades(1, boxed);
    boxed.colliders.push_back(from_file ? desc.colliders[0] : box_collider());
    boxed.instance_colliders.push_back(from_file ? desc.instances[0].collider : u16{1});
    const Walk w = walk(boxed, 6.0, false);
    u64 folded = 0xcbf29ce484222325ull;
    for (const u64 state : w.hashes)
      folded = (folded ^ state) * 0x100000001b3ull;
    MESSAGE("a present-day box's walk: " << folded << " (decimal), the walker at z " << w.feet.z);
    CHECK(w.hashes.size() == 1200);
    CHECK(w.stats.box_shapes == 1);
    CHECK(w.stats.box_triangles == 12);
    CHECK(folded == k_present_day_box_walk);
  }
}

// **`None` has no body and builds none ahead** (W206). The facade declared none: no piece, no
// compound, no proxy, and the walker goes through the wall; with the builds ahead on two workers,
// none is handed over, and the instance is counted as one the builds ahead skip.
TEST_CASE("scene_collision: an instance declared none has no body and builds none ahead") {
  renderer::SceneData scene;
  facades(1, scene);
  scene.colliders.push_back(none_collider());
  scene.instance_colliders.push_back(1);
  for (const bool ahead : {false, true}) {
    CAPTURE(ahead);
    const Walk w = walk(scene, 6.0, ahead);
    MESSAGE("the walker ends at z " << w.feet.z);
    CHECK(w.stats.none_instances == 1);
    CHECK(w.stats.placements == 0);
    CHECK(w.stats.max_placements == 0);
    CHECK(w.stats.proxies == 0);
    CHECK(w.stats.box_shapes == 0);
    CHECK(w.feet.z < k_face_z - 1.0);  // through the wall it would have met
    CHECK(w.stats.proxy_ahead_submitted == 0);
    CHECK(w.stats.proxy_ahead_declared == (ahead ? 1u : 0u));
  }
}

// **The proxies built ahead skip a box and a none** (W206; W200's builds ahead). Three facades, the
// first declared a box, the second none, the third nothing: a hover hands over the third's proxy
// alone, and counts the other two as skipped; the ring's fill then builds the box's shape and no
// second proxy.
TEST_CASE("scene_collision: the proxies built ahead skip an instance that is a box or none") {
  renderer::SceneData scene;
  facades(3, scene);
  scene.colliders.push_back(box_collider());
  scene.colliders.push_back(none_collider());
  scene.instance_colliders.push_back(1);
  scene.instance_colliders.push_back(2);
  scene.instance_colliders.push_back(0);
  const Walk w = walk(scene, 30.0, true);
  MESSAGE("ahead: " << w.stats.proxy_ahead_submitted << " handed over, "
                    << w.stats.proxy_ahead_declared << " skipped; " << w.stats.proxies
                    << " proxies, " << w.stats.box_shapes << " box; the walker ends at z "
                    << w.feet.z);
  CHECK(w.stats.proxy_ahead_declared == 2);
  CHECK(w.stats.proxy_ahead_submitted == 1);
  CHECK(w.stats.proxies == 1);
  CHECK(w.stats.box_shapes == 1);
  CHECK(w.stats.none_instances == 1);
  CHECK(w.stats.box_pieces == 1);  // the box, on the one tile it reaches
  // The third, by its mesh: stopped at its sills, short of where a box would hold it.
  CHECK(w.feet.z > k_face_z);
  CHECK(w.feet.z < k_box_face_z);
}

// **The default is the base's walk** (W206). A scene whose instances declare nothing walks the
// same states with a table of declared bodies beside it that no instance names as with none at
// all, tick for tick, and builds the same proxies: the field's absence is today's bytes and bodies.
// (The suite's walks — none of which declares a body — are the rest of the proof, unchanged.)
TEST_CASE("scene_collision: instances that declare nothing walk the base's states") {
  renderer::SceneData base;
  facades(3, base);
  renderer::SceneData declared;
  facades(3, declared);
  declared.colliders.push_back(box_collider());
  declared.colliders.push_back(none_collider());
  declared.instance_colliders.resize(3, u16{0});
  for (const f64 x : {6.0, 18.0}) {
    CAPTURE(x);
    const Walk a = walk(base, x, false);
    const Walk b = walk(declared, x, false);
    REQUIRE(a.hashes.size() == b.hashes.size());
    u32 differ = 0;
    for (u32 k = 0; k < a.hashes.size(); ++k)
      differ += a.hashes[k] == b.hashes[k] ? 0u : 1u;
    CHECK(differ == 0);
    CHECK(a.stats.proxies == b.stats.proxies);
    CHECK(a.stats.proxy_triangles == b.stats.proxy_triangles);
    CHECK(b.stats.box_shapes == 0);
    CHECK(b.stats.none_instances == 0);
  }
}

// **A streamed scene's instance carries its declared body to the ring's tile** (W206). The three
// facades as one entry's placements on tile (0, 0): the box stops the walker at the box, the none
// lets it through, the third stops it at its sills; one box shape, one proxy, and the tile's
// activation counts one box piece and one placement left out.
TEST_CASE("scene_collision: a streamed instance's declared body reaches the ring's tile") {
  renderer::SceneData scene;
  facades(3, scene);
  scene.instances.clear();
  scene.pair_count = 0;
  renderer::StreamedPlacements entry;
  entry.generator = "instance_collision_test";
  entry.params = JsonValue::object();
  entry.where = "test.json: placements 0";
  for (u32 m = 0; m < 3; ++m)
    entry.meshes.push_back(m);
  scene.streamed.push_back(entry);
  scene.world.enabled = true;
  scene.dynamic = true;
  scene.colliders.push_back(box_collider());
  scene.colliders.push_back(none_collider());
  const Walk boxed = walk(scene, 6.0, false);
  const Walk through = walk(scene, 18.0, false);
  const Walk by_mesh = walk(scene, 30.0, false);
  MESSAGE("streamed: the walker ends at z " << boxed.feet.z << " (box), " << through.feet.z
                                            << " (none), " << by_mesh.feet.z << " (mesh)");
  CHECK(boxed.feet.z > k_box_face_z + 0.25);
  CHECK(boxed.feet.z < k_box_face_z + 0.4);
  CHECK(through.feet.z < k_face_z - 1.0);
  CHECK(by_mesh.feet.z > k_face_z);
  CHECK(by_mesh.feet.z < k_box_face_z);
  for (const Walk* w : {&boxed, &through, &by_mesh}) {
    CHECK(w->stats.box_pieces == 1);
    CHECK(w->stats.none_placements == 1);
    CHECK(w->stats.box_shapes == 1);
    CHECK(w->stats.box_triangles == 12);
    CHECK(w->stats.proxies == 1);
    CHECK(w->stats.placements == 2);
  }
}

// **A declared box turns about its centre** (W220; docs: "How an instance collides"). The case's
// box turned a quarter about +y in the instance's frame (`PropCollider::turn`): its 2 m by 1 m
// footprint stands 1 m by 2 m, so its front is 1.5 m from the facade's origin where the unturned
// box's was 1 m, and at the facade's 0.9 the walker going -z stops at 7.35 less nothing but its
// radius, not at the unturned box's 6.9. Still one shape of twelve triangles.
TEST_CASE("scene_collision: a declared box turns about its centre") {
  renderer::SceneData scene;
  facades(1, scene);
  renderer::PropCollider turned = box_collider();
  turned.turn = quat_from_axis_angle(Vec3{0.0f, 1.0f, 0.0f}, 0.5f * k_pi);
  scene.colliders.push_back(turned);
  scene.instance_colliders.push_back(1);
  const Walk w = walk(scene, 6.0, false);
  const f64 front = k_face_z + 0.9 * (0.5 + 1.0);
  MESSAGE("a box turned a quarter: the walker at z " << w.feet.z << ", its front at " << front);
  CHECK(w.stats.box_shapes == 1);
  CHECK(w.stats.box_triangles == 12);
  CHECK(w.feet.z > front + 0.25);
  CHECK(w.feet.z < front + 0.4);
}

// **An instance's body is several boxes, one shape** (W220). The facade declared two boxes, the
// case's and a second 2.7 m east of it and 0.9 m further out at the facade's scale: the walker at
// x = 6 stops at the first's front as before, the walker at x = 8.7 at the second's, and the body
// is one shape of 24 triangles, one piece on its tile, no proxy cut.
TEST_CASE("scene_collision: an instance's body of two boxes is one shape") {
  renderer::SceneData scene;
  facades(1, scene);
  renderer::PropCollider first = box_collider();
  first.parts = 2;
  renderer::PropCollider second = box_collider();
  second.center = Vec3{3.0f, 1.5f, 1.5f};
  second.parts = 0;
  scene.colliders.push_back(first);
  scene.colliders.push_back(second);
  scene.instance_colliders.push_back(1);
  const Walk at_first = walk(scene, 6.0, false);
  const Walk at_second = walk(scene, 6.0 + 0.9 * 3.0, false);
  const f64 second_front = k_face_z + 0.9 * 2.0;
  MESSAGE("two boxes: the walker at z " << at_first.feet.z << " and " << at_second.feet.z);
  CHECK(at_first.feet.z > k_box_face_z + 0.25);
  CHECK(at_first.feet.z < k_box_face_z + 0.4);
  CHECK(at_second.feet.z > second_front + 0.25);
  CHECK(at_second.feet.z < second_front + 0.4);
  for (const Walk* w : {&at_first, &at_second}) {
    CHECK(w->stats.box_shapes == 1);
    CHECK(w->stats.box_triangles == 24);
    CHECK(w->stats.box_pieces == 1);
    CHECK(w->stats.proxies == 0);
  }
}

// **The fixture, read as a file** (W220; content/test-scenes/turned-boxes): an L-shaped building
// declared as its two wings, and a block whose mesh is turned 16 degrees off its axes, declared a
// box turned 16 degrees by `yaw_deg` and, a second time, by `rotation`. The walker meets each where
// its outline is: the block's face 5 m from its origin along the face's normal and its end 12 m
// along its long axis (an unturned box round the mesh would hold it at 8.4 m and 13.4 m), the
// two spellings of the turn alike, and the L's inner corner at its first wing's face, where one
// box round the L would hold it 12 m out.
TEST_CASE("scene_collision: the turned-boxes fixture collides at its outlines") {
  const std::string path =
      test::data_path(ENGINE_SOURCE_DIR "/content/test-scenes/turned-boxes/scene.json",
                      "content/test-scenes/turned-boxes/scene.json");
  renderer::SceneDesc desc;
  std::string error;
  REQUIRE_MESSAGE(renderer::read_scene_file(path, desc, error), error);
  renderer::SceneData scene;
  REQUIRE_MESSAGE(renderer::load_scene(desc, scene, error), error);
  REQUIRE(scene.colliders.size() == 4);  // the L's two, and one each for the turned block
  CHECK(scene.colliders[0].parts == 2);
  CHECK(scene.colliders[1].parts == 0);
  REQUIRE(scene.instance_colliders.size() == 3);
  CHECK(scene.instance_colliders[0] == 1);
  CHECK(scene.instance_colliders[1] == 3);
  CHECK(scene.instance_colliders[2] == 4);

  const f64 angle = 16.0 * 3.14159265358979323846 / 180.0;
  const f64 nx = std::sin(angle);  // the block's face normal: +z turned 16 degrees about +y
  const f64 nz = std::cos(angle);
  const f64 ax = std::cos(angle);  // its long axis: +x turned the same
  const f64 az = -std::sin(angle);
  // The walker `out` metres from `origin` along (dx, dz), walked back toward it; the distance it
  // stops at, along that line.
  const auto stop = [&](f64 origin_x, f64 origin_z, f64 dx, f64 dz, f64 out) {
    const Walk w = walk_from(scene, WorldPos{origin_x + out * dx, 0.02, origin_z + out * dz},
                             Vec3{static_cast<f32>(-dx), 0.0f, static_cast<f32>(-dz)}, false);
    return (w.feet.x - origin_x) * dx + (w.feet.z - origin_z) * dz;
  };
  const f64 face_by_yaw = stop(40.0, 0.0, nx, nz, 15.0);
  const f64 end_by_yaw = stop(40.0, 0.0, ax, az, 20.0);
  const f64 face_by_rotation = stop(40.0, 40.0, nx, nz, 15.0);
  MESSAGE("the turned block: its face at " << face_by_yaw << " (yaw) and " << face_by_rotation
                                           << " (rotation), its end at " << end_by_yaw);
  CHECK(face_by_yaw > 5.25);
  CHECK(face_by_yaw < 5.4);
  CHECK(end_by_yaw > 12.25);
  CHECK(end_by_yaw < 12.4);
  CHECK(std::fabs(face_by_rotation - face_by_yaw) < 1e-3);

  // The L at (-40, -10): its first wing x 0 to 20 and z 0 to 8, its second x 0 to 8 and z 8 to 20.
  const Walk inner = walk_from(scene, WorldPos{-26.0, 0.02, 10.0}, Vec3{0.0f, 0.0f, -1.0f}, false);
  const Walk outer = walk_from(scene, WorldPos{-36.0, 0.02, 22.0}, Vec3{0.0f, 0.0f, -1.0f}, false);
  MESSAGE("the L: the walker in its inner corner at z " << inner.feet.z << ", at its second wing "
                                                        << outer.feet.z);
  CHECK(inner.feet.z > -2.0 + 0.25);
  CHECK(inner.feet.z < -2.0 + 0.4);
  CHECK(outer.feet.z > 10.0 + 0.25);
  CHECK(outer.feet.z < 10.0 + 0.4);
  CHECK(inner.stats.proxies == 0);  // no mesh is cut: every body here is declared
}
