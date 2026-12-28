// What a tile draws while the mesh room refuses its meshes (W449; docs/subsystems/world.md, "A tile
// the room refuses draws what it can"), over a placement generator of the test's own: a tile that
// puts posts of a mesh the load made beside a rock only it names (the rock and its build are
// tests/support/tile_mesh_fixture.h's), and a sink that is the renderer's half — a room that holds
// a number of meshes, whatever their clusters, and the blocks of the last hand-over.
//
// What the cases hold: a refused tile draws its posts, in the build's order, and not its rock, and
// so does a tile that gives its rock up to a nearer one, in the commit that takes it, and one whose
// wait for its rock begins inside the outermost ring, after a jump or because that ring puts
// nothing on it, where one that begins at the outermost is handed once, whole; none hands a new
// version while nothing changes; a ring change meanwhile draws the new ring's forms, built again or
// rewritten in place; when the room grows the tail is the one a room never full holds, and no tile
// goes dark on the way; a room never full hands what it handed; the figures and the warning say
// where the refused tiles are; and the far forest's hand-off parks their far tiles.
#include <core/json/json.h>
#include <core/log/log.h>
#include <systems/renderer/far_forest.h>
#include <systems/renderer/far_forest_handoff.h>
#include <systems/renderer/scene.h>
#include <systems/world/placement_tiles.h>
#include <systems/world/scene_consumers.h>
#include <systems/world/world.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <initializer_list>
#include <string>
#include <tile_mesh_fixture.h>

using namespace engine;
using namespace engine::world;

namespace {

constexpr u32 k_post = 0;           // the load's mesh the posts name
constexpr u32 k_post_outer = 1;     // the form the load made of it for the second ring
constexpr u32 k_post_clusters = 3;  // and what each costs in pairs
constexpr u32 k_post_outer_clusters = 1;
constexpr u32 k_rock_slot = 7;  // where the room's mesh slots start, past the load's

// ---- the tiles: `posts` placements of the load's mesh, the tile's own rock (two placements of it)
// after the first of them when `rock`, and one representation for every ring unless `by_ring`. With
// `inner`, all of it in the innermost ring alone and nothing in any other.
struct PostTiles {
  test::TileRocks rocks;
  u32 posts = 2;
  bool rock = true;
  bool by_ring = false;
  bool inner = false;
};

bool posts_open(const JsonValue& params, const scene_gen::Context&, void** state, std::string*) {
  auto* p = new PostTiles;
  p->rocks.reach = 8;
  p->rocks.n = 10;
  i64 n = 0;
  if (const JsonValue* v = params.find("posts"); v != nullptr && v->get_i64(n))
    p->posts = static_cast<u32>(n);
  if (const JsonValue* v = params.find("rock"); v != nullptr) (void)v->get_bool(p->rock);
  if (const JsonValue* v = params.find("by_ring"); v != nullptr) (void)v->get_bool(p->by_ring);
  if (const JsonValue* v = params.find("inner"); v != nullptr) (void)v->get_bool(p->inner);
  *state = p;
  return true;
}
void posts_close(void* state) noexcept { delete static_cast<PostTiles*>(state); }
bool posts_occupies(const void* state, scene_gen::TileCoord t) noexcept {
  return static_cast<const PostTiles*>(state)->rocks.holds(t);
}
u8 posts_representation(const void* state, const scene_gen::Context& context) noexcept {
  const PostTiles& p = *static_cast<const PostTiles*>(state);
  return (p.by_ring || p.inner) && context.ring != scene_gen::k_no_ring ? context.ring : u8{0};
}
bool posts_tile(void* state, scene_gen::TileCoord t, const scene_gen::Context& context,
                scene_gen::Placements& out, std::string*) {
  const PostTiles& p = *static_cast<const PostTiles*>(state);
  if (!p.rocks.holds(t)) return true;
  if (p.inner && context.ring != scene_gen::k_no_ring && context.ring != 0) return true;
  const f64 size = static_cast<f64>(context.tile_size);
  const auto stand_rock = [&] {
    out.meshes.push_back(p.rocks.mesh(t));
    p.rocks.place(t, 1, context, out);  // the one resident mesh, then the tile's own; one thing
  };
  for (u32 k = 0; k < p.posts; ++k) {
    scene_gen::Placement post;
    post.mesh = k_post;
    // Where the rock's entry stands its posts, and a metre and a half along where the other's does.
    const f64 along = 0.125 + 0.25 * static_cast<f64>(k) + (p.rock ? 0.0 : 0.046875);
    post.position = WorldPos{(static_cast<f64>(t.x) + along) * size, 0.0,
                             (static_cast<f64>(t.z) + 0.125) * size};
    post.scale = Vec3{1.0f, 1.0f + 0.25f * static_cast<f32>(k), 1.0f};
    post.id = k + 1;
    out.instances.push_back(post);
    if (k == 0 && p.rock) stand_rock();
  }
  if (p.posts == 0 && p.rock) stand_rock();
  if (!p.rock) out.things += 1;
  return true;
}
// A whole read is not what these cases ask; the registry wants one.
bool posts_expand(void*, const scene_gen::Context&, scene_gen::Placements&, std::string*) {
  return true;
}

constexpr scene_gen::PlacementGeneratorDesc k_post_tiles{.name = "test-post-tiles",
                                                         .open = &posts_open,
                                                         .close = &posts_close,
                                                         .expand = &posts_expand,
                                                         .tile = &posts_tile,
                                                         .occupies = &posts_occupies,
                                                         .representation = &posts_representation,
                                                         .tile_meshes = true};

// The scene a reader would leave for the ring: the post and its outer ring's form resident, the
// table that says so, and an entry for each of `params`.
renderer::SceneData scene_of(const test::TempDir& tmp, std::initializer_list<const char*> params) {
  test::register_tile_rocks();
  (void)scene_gen::GeneratorRegistry::global().add(k_post_tiles);
  renderer::SceneData scene;
  scene.parts.resize(2);
  scene.parts[k_post].cluster_count = k_post_clusters;
  scene.parts[k_post_outer].cluster_count = k_post_outer_clusters;
  scene.ring_forms.rings = 2;
  scene.ring_forms.meshes.resize(2);
  renderer::MeshRingForms& forms = scene.ring_forms.meshes[k_post];
  forms.active = true;
  forms.ring[0].mesh = k_post;
  forms.ring[1].mesh = k_post_outer;
  forms.ring[1].max_scale = 1000.0f;
  forms.ring[1].kind = renderer::RingFormKind::cut;
  for (const char* text : params) {
    renderer::StreamedPlacements entry;
    entry.generator = "test-post-tiles";
    REQUIRE(parse_json(text, entry.params).ok);
    entry.where = "placements " + std::to_string(scene.streamed.size());
    entry.meshes.push_back(k_post);
    entry.tile_meshes = true;
    scene.streamed.push_back(std::move(entry));
  }
  scene.tile_meshes = true;
  scene.world.tile_size = 32.0f;
  scene.dynamic = true;
  scene.pair_count = 0;
  scene.mesh_options.ddc = tmp.file("ddc");
  scene.mesh_options.cache = true;
  return scene;
}

// Two posts with the rock between them, and a third post of an entry that hands no mesh: five
// placements a tile, three of them the load's.
constexpr const char* k_with_rock = R"({"posts":2,"rock":true})";
constexpr const char* k_posts_alone = R"({"posts":1,"rock":false})";
constexpr u32 k_whole_tile = 5;
constexpr u32 k_posts_a_tile = 3;
constexpr u32 k_rocks_a_tile = 2;

// ---- the renderer's half ------------------------------------------------------------------------
struct Host {
  struct Held {
    u32 mesh = 0;
    std::string path;
    u32 clusters = 0;
  };
  struct Block {
    u64 key = 0;
    u64 version = 0;
    u8 ring = 0;
    Vector<renderer::SceneInstance> instances;
  };
  u32 most = ~0u;  // the rocks the room holds
  Vector<Held> held;
  Vector<Block> blocks;  // the last hand-over's
  u32 violations = 0;    // an instance of a mesh neither the load's nor admitted

  const Held* find(u32 mesh) const {
    for (const Held& h : held)
      if (h.mesh == mesh) return &h;
    return nullptr;
  }
  const Block* block(TileCoord tile) const {
    for (const Block& b : blocks)
      if (b.key == tile_key(tile)) return &b;
    return nullptr;
  }
  u64 version(TileCoord tile) const {
    const Block* b = block(tile);
    return b != nullptr ? b->version : 0u;
  }
  static bool fits(void* context, u32, u32, u64, u64) {
    const auto* self = static_cast<const Host*>(context);
    return self->held.size() < self->most;
  }
  static bool admit(void* context, u32 mesh, const renderer::PlacementMeshData& data,
                    std::string*) {
    Held h;
    h.mesh = mesh;
    h.path = data.source.path;
    h.clusters = static_cast<u32>(data.lod.mesh.clusters.size());
    static_cast<Host*>(context)->held.push_back(h);
    return true;
  }
  static void retire(void* context, u32 mesh) {
    auto* self = static_cast<Host*>(context);
    for (u32 k = 0; k < self->held.size(); ++k) {
      if (self->held[k].mesh != mesh) continue;
      self->held.erase(self->held.begin() + k);
      return;
    }
    ++self->violations;
  }
  static bool runs(void* context, std::span<const PlacementTiles::TileRange> ranges, std::string*) {
    auto* self = static_cast<Host*>(context);
    self->blocks.clear();
    for (const PlacementTiles::TileRange& range : ranges) {
      Block b;
      b.key = range.key;
      b.version = range.version;
      b.ring = range.ring;
      for (u32 k = 0; k < range.count; ++k) {
        const renderer::SceneInstance& instance = range.instances[k];
        if (instance.mesh > k_post_outer && self->find(instance.mesh) == nullptr)
          ++self->violations;
        b.instances.push_back(instance);
      }
      self->blocks.push_back(std::move(b));
    }
    return true;
  }
  TileMeshSink sink() {
    return TileMeshSink{this,    &Host::fits, &Host::admit, &Host::retire,
                        nullptr, nullptr,     nullptr,      nullptr};
  }
  // An instance as what it is: which rock a slot holds depends on the order the tiles came in.
  std::string said(const renderer::SceneInstance& instance) const {
    std::string name = "load " + std::to_string(instance.mesh);
    if (instance.mesh > k_post_outer) {
      const Held* rock = find(instance.mesh);
      name = rock != nullptr ? rock->path : std::string("not admitted");
    }
    return name + " " + std::to_string(instance.origin.x) + " " +
           std::to_string(instance.origin.z) + " " + std::to_string(instance.transform.scale.y);
  }
  Vector<std::string> said(const Block& block) const {
    Vector<std::string> out;
    for (const renderer::SceneInstance& instance : block.instances)
      out.push_back(said(instance));
    return out;
  }
};

u32 rocks_in(const Host::Block& block) {
  u32 n = 0;
  for (const renderer::SceneInstance& instance : block.instances)
    n += instance.mesh > k_post_outer ? 1u : 0u;
  return n;
}

RingParams one_ring() {
  RingParams p;
  p.ring_count = 1;
  p.radius[0] = 1.5f;  // the nine tiles round the observer's
  p.max_activations = 0;
  p.max_deactivations = 0;
  return p;
}
RingParams two_rings() {
  RingParams p = one_ring();
  p.ring_count = 2;
  p.radius[0] = 0.6f;  // the observer's tile alone
  p.radius[1] = 2.2f;
  return p;
}

sim::ObserverSet at(f64 tile_x, f64 tile_z) {
  sim::ObserverSet set;
  set.add(WorldPos{(tile_x + 0.5) * 32.0, 0.0, (tile_z + 0.5) * 32.0}, 1.0f);
  return set;
}

// A world over the scene with a room of `most` rocks and no linger, one update at a time.
struct Stage {
  Host host;
  PlacementTiles placements;
  World world;
  u64 tick = 0;

  Stage(const renderer::SceneData& scene, const RingParams& rings, u32 most, u32 admissions = 2)
      : world(rings) {
    host.most = most;
    PlacementTilesConfig config;
    config.ring_count = rings.ring_count;
    std::string error;
    REQUIRE_MESSAGE(placements.create(scene, config, &error), error);
    TileMeshConfig room;
    room.first_mesh = k_rock_slot;
    room.slots = 64;
    room.clusters = 1u << 20;
    room.max_clusters = 4096;
    room.cluster_bytes = 3000;
    room.linger = 0;
    room.admissions = admissions;
    placements.set_meshes(room, host.sink());
    placements.set_run_sink(&Host::runs, &host);
    add_scene_consumers(world, nullptr, &placements);
  }
  void step(const sim::ObserverSet& observers, u32 budget = 0) {
    placements.begin_update(budget);
    world.update(observers, tick++);
    (void)placements.end_update();
  }
  const PlacementTilesStats& stats() const { return placements.stats(); }
};

// The nine tiles round (x, 0).
template <class F>
void each_of_nine(i32 x, F&& f) {
  for (i32 dz = -1; dz <= 1; ++dz)
    for (i32 dx = -1; dx <= 1; ++dx)
      f(TileCoord{x + dx, dz});
}

void same_text(const Vector<std::string>& a, const Vector<std::string>& b) {
  REQUIRE(a.size() == b.size());
  for (u32 k = 0; k < a.size(); ++k)
    CHECK(a[k] == b[k]);
}

}  // namespace

TEST_CASE("refused tiles: a tile the room refuses draws the load's placements and no other") {
  const test::TempDir tmp{"engine_world_refused_tiles"};
  const renderer::SceneData scene = scene_of(tmp, {k_with_rock, k_posts_alone});
  Stage all(scene, one_ring(), 64);  // a room that takes every rock: what each tile is, whole
  all.step(at(0, 0));
  REQUIRE(all.host.held.size() == 9u);
  REQUIRE(all.stats().mesh_waiting == 0u);

  Stage s(scene, one_ring(), 3);
  s.step(at(0, 0));
  // The premise: the room is full of the nearest tiles' rocks, and it refused the other six.
  REQUIRE(s.host.held.size() == 3u);
  REQUIRE(s.stats().mesh_starved == 6u);

  // The two a frame's record carries: what the six draw all the same, 6 x 3 = 18 posts, and what
  // they leave out, 6 x 2 = 12 rocks, which are the 6 x 5 = 30 placements they have. Were the call
  // of `draw_resident` in `admit_meshes` not made, nothing of the six would be drawn, and the two
  // would say so: 0 and 30. Asked before the tiles, whose walk ends at the first that draws
  // nothing.
  CHECK(s.stats().mesh_starved_drawn == 6u * k_posts_a_tile);
  CHECK(s.stats().mesh_starved_left_out == 6u * k_rocks_a_tile);
  CHECK(s.stats().mesh_starved_drawn + s.stats().mesh_starved_left_out == 6u * k_whole_tile);

  u32 whole = 0;
  u32 parts = 0;
  each_of_nine(0, [&](TileCoord t) {
    INFO("tile " << t.x << " " << t.z);
    const Host::Block* reference = all.host.block(t);
    const Host::Block* drawn = s.host.block(t);
    REQUIRE(reference != nullptr);
    REQUIRE(reference->instances.size() == k_whole_tile);
    REQUIRE(rocks_in(*reference) == k_rocks_a_tile);  // the rock's placements stand among the posts
    REQUIRE(reference->instances[1].mesh > k_post_outer);
    REQUIRE(drawn != nullptr);
    if (rocks_in(*drawn) != 0u) {
      ++whole;
      same_text(s.host.said(*drawn), all.host.said(*reference));
      return;
    }
    ++parts;
    Vector<std::string> posts;
    for (const renderer::SceneInstance& instance : reference->instances)
      if (instance.mesh <= k_post_outer) posts.push_back(all.host.said(instance));
    REQUIRE(posts.size() == k_posts_a_tile);
    same_text(s.host.said(*drawn), posts);
  });
  CHECK(whole == 3u);
  CHECK(parts == 6u);

  // The figures: every tile draws, six are refused, and what they leave out is their rocks'
  // placements. The nearest is one of the four beside the observer's, two of which got in.
  const PlacementTilesStats& stats = s.stats();
  CHECK(stats.ring_tiles[0] == 9u);
  CHECK(stats.ring_instances[0] == 3u * k_whole_tile + 6u * k_posts_a_tile);
  CHECK(stats.ring_mesh_starved[0] == 6u);
  CHECK(stats.ring_mesh_left_out[0] == 6u * k_rocks_a_tile);
  CHECK(all.stats().mesh_starved_drawn == 0u);  // a room that refuses none
  CHECK(all.stats().mesh_starved_left_out == 0u);
  CHECK(stats.ring_mesh_early[0] == 0u);  // refused, not only waiting
  CHECK(stats.mesh_starved_ring == 0u);
  CHECK(static_cast<f64>(stats.mesh_starved_m) == doctest::Approx(32.0));
  // Their pairs are what they draw, and so are their things: the entry that hands no mesh has one.
  u32 rock_pairs = 0;
  for (const Host::Held& h : s.host.held)
    rock_pairs += k_rocks_a_tile * h.clusters;
  CHECK(stats.ring_pairs[0] == 9u * k_posts_a_tile * k_post_clusters + rock_pairs);
  CHECK(stats.buildings == 3u * 2u + 6u * 1u);
  CHECK(s.host.violations == 0u);

  // And standing there, whole updates or budgeted ones, nothing is handed anew.
  Vector<u64> versions;
  each_of_nine(0, [&](TileCoord t) { versions.push_back(s.host.version(t)); });
  for (u32 k = 0; k < 8; ++k)
    s.step(at(0, 0), k < 4 ? 0u : 4u);
  REQUIRE(s.stats().mesh_starved == 6u);  // still refused
  u32 n = 0;
  each_of_nine(0, [&](TileCoord t) {
    INFO("tile " << t.x << " " << t.z);
    CHECK(s.host.version(t) == versions[n++]);
  });
  CHECK(s.host.violations == 0u);
}

TEST_CASE("refused tiles: a tile that gives its meshes up keeps the load's placements") {
  const test::TempDir tmp{"engine_world_refused_yield"};
  const renderer::SceneData scene = scene_of(tmp, {k_with_rock, k_posts_alone});
  Stage s(scene, one_ring(), 3);
  s.step(at(0, 0));
  s.step(at(0, 0));
  REQUIRE(s.host.held.size() == 3u);
  Vector<u64> had_rocks;
  for (const Host::Block& b : s.host.blocks)
    if (rocks_in(b) != 0u) had_rocks.push_back(b.key);
  REQUIRE(had_rocks.size() == 3u);
  const u64 yielded = s.stats().mesh_yielded;

  // A tile east: the tiles nearer now take the room from the farthest that has it. In that very
  // commit the tile that gave its rock up draws its posts, where it drew nothing until it was built
  // again and let in.
  s.step(at(1, 0));
  REQUIRE(s.stats().mesh_yielded > yielded);
  struct Gave {
    TileCoord tile;
    u64 version = 0;
  };
  Vector<Gave> gave;
  for (const u64 key : had_rocks) {
    const TileCoord t = tile_of_key(key);
    if (t.x < 0) continue;  // the ring let it go
    const Host::Block* b = s.host.block(t);
    REQUIRE(b != nullptr);
    if (rocks_in(*b) != 0u) continue;
    CHECK(b->instances.size() == k_posts_a_tile);
    gave.push_back(Gave{t, b->version});
  }
  REQUIRE(gave.size() != 0u);  // the premise: some tile still held is one the yield took
  CHECK(s.stats().ring_tiles[0] == 9u);
  CHECK(s.host.violations == 0u);

  // Built again and refused in its turn, it draws the same posts: nothing new is handed.
  const u64 built = s.stats().tiles_built;
  for (u32 k = 0; k < 4; ++k)
    s.step(at(1, 0));
  REQUIRE(s.stats().tiles_built > built);
  REQUIRE(s.stats().mesh_starved == 6u);
  for (const Gave& g : gave) {
    INFO("tile " << g.tile.x << " " << g.tile.z);
    const Host::Block* b = s.host.block(g.tile);
    REQUIRE(b != nullptr);
    REQUIRE(rocks_in(*b) == 0u);
    CHECK(b->instances.size() == k_posts_a_tile);
    CHECK(b->version == g.version);
  }
  CHECK(s.host.violations == 0u);
}

TEST_CASE("refused tiles: a ring change while the room refuses a tile draws the new ring's forms") {
  for (const bool by_ring : {false, true}) {
    CAPTURE(by_ring);
    const test::TempDir tmp{"engine_world_refused_rings"};
    const renderer::SceneData scene =
        by_ring ? scene_of(tmp, {R"({"posts":2,"rock":true,"by_ring":true})"})
                : scene_of(tmp, {k_with_rock});
    Stage s(scene, two_rings(), 0);  // a room with no place for any rock
    s.step(at(0, 0));
    s.step(at(0, 0));
    REQUIRE(s.host.held.empty());
    REQUIRE(s.stats().mesh_starved > 1u);
    REQUIRE(s.stats().mesh_starved == s.stats().mesh_waiting);
    const TileCoord left{0, 0};
    const TileCoord reached{1, 0};
    const auto draws = [&](TileCoord t, u32 mesh) {
      const Host::Block* b = s.host.block(t);
      REQUIRE(b != nullptr);
      REQUIRE(b->instances.size() == 2u);
      CHECK(b->instances[0].mesh == mesh);
      CHECK(b->instances[1].mesh == mesh);
    };
    draws(left, k_post);
    draws(reached, k_post_outer);
    const u64 left_version = s.host.version(left);
    const u64 reached_version = s.host.version(reached);
    const u64 built = s.stats().tiles_built;
    const u64 reformed = s.stats().reformed;
    const u32 refused_before = s.stats().mesh_starved;

    s.step(at(1, 0));
    // The premise: the two tiles changed ring by the path this pass is for, and are refused still.
    REQUIRE(s.stats().mesh_starved >= refused_before);
    REQUIRE(s.stats().mesh_starved == s.stats().mesh_waiting);
    REQUIRE(s.host.held.empty());
    if (by_ring) {
      REQUIRE(s.stats().reformed == reformed);
      REQUIRE(s.stats().tiles_built > built + 1u);
    } else {
      REQUIRE(s.stats().reformed >= reformed + 2u);
    }
    draws(left, k_post_outer);
    draws(reached, k_post);
    CHECK(s.host.version(left) != left_version);
    CHECK(s.host.version(reached) != reached_version);
    // Then it stands: the forms are the ring's, and nothing is handed again.
    const u64 left_now = s.host.version(left);
    const u64 reached_now = s.host.version(reached);
    for (u32 k = 0; k < 4; ++k)
      s.step(at(1, 0));
    CHECK(s.host.version(left) == left_now);
    CHECK(s.host.version(reached) == reached_now);
    CHECK(s.host.violations == 0u);
  }
}

TEST_CASE("refused tiles: when the room grows the tail is the one a room never full holds") {
  const test::TempDir tmp{"engine_world_refused_grows"};
  const renderer::SceneData scene = scene_of(tmp, {k_with_rock, k_posts_alone});
  Stage all(scene, one_ring(), 64);
  all.step(at(0, 0));
  REQUIRE(all.host.held.size() == 9u);

  for (const u32 budget : {0u, 4u}) {
    CAPTURE(budget);
    Stage s(scene, one_ring(), 3, 1);  // one rock a budgeted commit
    s.step(at(0, 0));
    s.step(at(0, 0));
    REQUIRE(s.host.held.size() == 3u);
    REQUIRE(s.stats().mesh_starved == 6u);
    s.host.most = 64;
    u32 only_waiting = 0;  // commits with a tile that waits and none the room refuses
    for (u32 k = 0; k < 64 && s.host.held.size() < 9u; ++k) {
      s.step(at(0, 0), budget);
      only_waiting += s.stats().mesh_waiting != 0u && s.stats().mesh_starved == 0u ? 1u : 0u;
      // Each was refused before, so each that only waits now draws its posts and is counted.
      CHECK(s.stats().ring_mesh_early[0] == s.stats().mesh_waiting - s.stats().mesh_starved);
      // On the way every tile draws its posts, or all of it: none goes dark while its rock comes.
      each_of_nine(0, [&](TileCoord t) {
        INFO("tile " << t.x << " " << t.z << " after " << k);
        const Host::Block* b = s.host.block(t);
        REQUIRE(b != nullptr);
        CHECK(b->instances.size() == (rocks_in(*b) != 0u ? k_whole_tile : k_posts_a_tile));
      });
    }
    REQUIRE(s.host.held.size() == 9u);
    // The premise of the budgeted pass: the room had stopped refusing tiles that were not yet in.
    if (budget != 0u) REQUIRE(only_waiting != 0u);
    s.step(at(0, 0));
    REQUIRE(s.stats().mesh_waiting == 0u);
    REQUIRE(s.host.blocks.size() == all.host.blocks.size());
    for (u32 k = 0; k < s.host.blocks.size(); ++k) {
      CHECK(s.host.blocks[k].key == all.host.blocks[k].key);
      CHECK(s.host.blocks[k].ring == all.host.blocks[k].ring);
      same_text(s.host.said(s.host.blocks[k]), all.host.said(all.host.blocks[k]));
    }
    CHECK(s.stats().pairs == all.stats().pairs);
    CHECK(s.stats().buildings == all.stats().buildings);
    CHECK(s.stats().ring_mesh_starved[0] == 0u);
    CHECK(s.stats().ring_mesh_left_out[0] == 0u);
    CHECK(s.stats().mesh_starved_ring == k_inactive);
    CHECK(s.stats().mesh_starved_m < 0.0f);
    CHECK(s.host.violations == 0u);
  }
}

// A tile whose rock is only on its way, and which came in at the outermost ring (here the one
// ring), draws nothing until it is in, as it always has, and is then handed once: a version a
// build, which is what the consumer gave before a refused tile drew anything.
TEST_CASE("refused tiles: a room that is never full hands each tile once, whole") {
  const test::TempDir tmp{"engine_world_refused_never"};
  const renderer::SceneData scene = scene_of(tmp, {k_with_rock, k_posts_alone});
  Stage s(scene, one_ring(), 64, 1);  // one rock a budgeted commit: the others wait, unrefused
  u32 waited = 0;
  const auto handed_whole = [&] {
    for (const Host::Block& b : s.host.blocks) {
      CHECK(b.instances.size() == k_whole_tile);
      CHECK(rocks_in(b) == k_rocks_a_tile);
    }
    // A tile that waits with nothing to draw is no drawn tile of no instances.
    CHECK(s.stats().ring_tiles[0] == s.host.blocks.size());
    CHECK(s.stats().ring_mesh_starved[0] == 0u);
    CHECK(s.stats().ring_mesh_left_out[0] == 0u);
    CHECK(s.stats().ring_mesh_early[0] == 0u);  // nor is one handed on early
    waited += s.stats().mesh_waiting != 0u ? 1u : 0u;
  };
  for (u32 k = 0; k < 32 && s.host.blocks.size() < 9u; ++k) {
    s.step(at(0, 0), 16);
    handed_whole();
  }
  REQUIRE(waited != 0u);
  REQUIRE(s.host.blocks.size() == 9u);
  for (const f64 x : {0.0, 1.0, 1.0, 2.0, 2.0}) {
    s.step(at(x, 0));
    handed_whole();
  }
  REQUIRE(s.stats().mesh_starved_peak == 0u);
  REQUIRE(s.stats().mesh_waiting == 0u);
  REQUIRE(s.stats().reformed == 0u);
  u64 newest = 0;
  for (const Host::Block& b : s.host.blocks)
    newest = b.version > newest ? b.version : newest;
  REQUIRE(s.stats().tiles_built == 9u + 3u + 3u);  // the fill, and three tiles a step east
  CHECK(newest == s.stats().tiles_built);
  CHECK(s.host.violations == 0u);
}

// The third way to hold nothing: no refusal, but a wait that begins where the tile is near, as
// after a jump. Such a tile draws its posts while its rock is built, and is handed a second time,
// whole. The outermost ring's tiles, which begin where a far form is the right thing to draw, are
// handed once, in this jump as anywhere.
TEST_CASE("refused tiles: a wait that begins inside the outermost ring draws what the load made") {
  const test::TempDir tmp{"engine_world_refused_jump"};
  const renderer::SceneData scene = scene_of(tmp, {k_with_rock, k_posts_alone});
  RingParams rings = two_rings();
  rings.radius[0] = 1.5f;  // nine tiles inside, and the outer ring's round them
  Stage all(scene, rings, 64);  // whole updates, where no tile ever waits
  all.step(at(4, 0));
  REQUIRE(all.stats().mesh_waiting == 0u);
  REQUIRE(all.stats().mesh_starved_peak == 0u);

  Stage s(scene, rings, 64, 1);  // one rock a budgeted commit
  s.step(at(-6, 0));
  REQUIRE(s.stats().mesh_waiting == 0u);
  const u32 held = s.world.ring().active_count();
  const u64 built = s.stats().tiles_built;
  Vector<u64> inside;  // the tiles seen drawing their posts alone
  Vector<u64> whole;   // and those seen whole, each with the version it was first seen whole at
  Vector<u64> whole_version;
  const auto listed = [](const Vector<u64>& keys, u64 key) {
    for (const u64 k : keys)
      if (k == key) return true;
    return false;
  };
  u32 waited = 0;
  for (u32 k = 0; k < 256 && (k == 0 || whole.size() < held); ++k) {
    s.step(at(4, 0), 64);  // ten tiles east: none of these was held before
    waited += s.stats().mesh_waiting != 0u ? 1u : 0u;
    u32 early = 0;
    for (const Host::Block& b : s.host.blocks) {
      const TileCoord t = tile_of_key(b.key);
      INFO("tile " << t.x << " " << t.z << " after " << k);
      if (rocks_in(b) == 0u) {
        ++early;
        CHECK(b.ring == 0u);  // no outermost tile is handed before it is whole
        CHECK(b.instances.size() == k_posts_a_tile);
        CHECK_FALSE(listed(whole, b.key));
        if (!listed(inside, b.key)) inside.push_back(b.key);
        continue;
      }
      CHECK(b.instances.size() == k_whole_tile);
      if (listed(whole, b.key)) continue;
      whole.push_back(b.key);
      whole_version.push_back(b.version);
    }
    CHECK(s.stats().ring_mesh_early[0] == early);  // the figure is what is drawn in part now
    CHECK(s.stats().ring_mesh_early[1] == 0u);
    // From the first commit that has their builds, all nine draw.
    if (k == 0) {
      REQUIRE(s.stats().tiles_built == built + held);
      each_of_nine(4, [&](TileCoord t) { CHECK(s.host.block(t) != nullptr); });
    }
  }
  REQUIRE(waited != 0u);  // the premise: rocks came later than their tiles, and none was refused
  REQUIRE(s.stats().mesh_starved_peak == 0u);
  REQUIRE(whole.size() == held);
  CHECK(inside.size() >= 8u);  // the nine, but for one whose rock may come in its first commit
  CHECK(inside.size() <= 9u);
  // The same tail, each tile whole; a version a build, and one more for each tile handed early.
  s.step(at(4, 0));
  REQUIRE(s.stats().mesh_waiting == 0u);
  REQUIRE(s.host.blocks.size() == all.host.blocks.size());
  u64 newest = 0;
  for (u32 k = 0; k < s.host.blocks.size(); ++k) {
    const Host::Block& b = s.host.blocks[k];
    CHECK(b.key == all.host.blocks[k].key);
    same_text(s.host.said(b), all.host.said(all.host.blocks[k]));
    newest = b.version > newest ? b.version : newest;
    for (u32 w = 0; w < whole.size(); ++w)
      if (whole[w] == b.key) CHECK(b.version == whole_version[w]);
  }
  CHECK(newest == s.stats().tiles_built + inside.size());
  CHECK(s.host.violations == 0u);
}

// What a walker pays: every tile this walk comes to names its rock at the outermost ring and begins
// its wait there, so it is handed once and whole, and the versions over the walk are one a build,
// which is what the consumer gave before. (One the outermost ring puts nothing on begins nearer:
// the next case.) The posts have no ring forms, so a ring change makes no version.
TEST_CASE("refused tiles: a wait that begins at the outermost ring is handed once, whole") {
  const test::TempDir tmp{"engine_world_refused_walk"};
  renderer::SceneData scene = scene_of(tmp, {k_with_rock});
  scene.ring_forms.meshes[k_post].active = false;
  // Two rocks a budgeted commit: five tiles come a tile walked, four of them in one commit, so some
  // wait, and at one rock the row that is in the ring for ten steps would leave before its turn.
  Stage s(scene, two_rings(), 64, 2);
  s.step(at(0, 0));  // a whole first fill
  REQUIRE(s.stats().mesh_waiting == 0u);
  const u64 built = s.stats().tiles_built;
  const auto ring_at = [&](i32 x, i32 z) { return s.world.ring().ring_of(TileCoord{x, z}); };
  constexpr i32 k_side = 13;  // the box of tiles looked at: x from -3 to 9, z from -3 to 3
  u8 before[7][k_side] = {};
  bool seen[7][k_side] = {};  // the tiles handed at some step
  u32 waited = 0;
  u32 came = 0;
  u32 left_unseen = 0;  // the ones the ring let go before their rock was in: built, and no version
  u64 newest = 0;
  const auto handed_whole = [&] {
    for (const Host::Block& b : s.host.blocks) {
      const TileCoord t = tile_of_key(b.key);
      INFO("tile " << t.x << " " << t.z);
      REQUIRE(t.x + 3 >= 0);
      REQUIRE(t.x + 3 < k_side);
      REQUIRE(t.z + 3 >= 0);
      REQUIRE(t.z + 3 < 7);
      seen[t.z + 3][t.x + 3] = true;
      CHECK(b.instances.size() == 2u + k_rocks_a_tile);
      CHECK(rocks_in(b) == k_rocks_a_tile);
      newest = b.version > newest ? b.version : newest;
    }
  };
  handed_whole();
  for (u32 k = 1; k <= 24; ++k) {
    for (i32 z = 0; z < 7; ++z)
      for (i32 x = 0; x < k_side; ++x)
        before[z][x] = ring_at(x - 3, z - 3);
    s.step(at(0.25 * static_cast<f64>(k), 0), 64);
    // The premise: every tile the walk comes to comes in at the outermost of the two rings.
    for (i32 z = 0; z < 7; ++z) {
      for (i32 x = 0; x < k_side; ++x) {
        const u8 now = ring_at(x - 3, z - 3);
        if (before[z][x] != k_inactive && now == k_inactive) left_unseen += seen[z][x] ? 0u : 1u;
        if (before[z][x] != k_inactive || now == k_inactive) continue;
        REQUIRE(now == 1u);
        ++came;
      }
    }
    waited += s.stats().mesh_waiting != 0u ? 1u : 0u;
    CHECK(s.stats().ring_mesh_early[0] == 0u);
    CHECK(s.stats().ring_mesh_early[1] == 0u);
    handed_whole();
  }
  s.step(at(6, 0));
  handed_whole();
  // And: tiles waited on the way, none was refused, and each one that came was built once.
  REQUIRE(came != 0u);
  REQUIRE(waited != 0u);
  REQUIRE(s.stats().mesh_starved_peak == 0u);
  REQUIRE(s.stats().mesh_waiting == 0u);
  REQUIRE(s.stats().reformed == 0u);
  REQUIRE(s.stats().tiles_built == built + came);
  REQUIRE_MESSAGE(left_unseen == 0u, "every tile that came was handed before the ring let it go");
  CHECK(newest == s.stats().tiles_built);
  CHECK(s.host.violations == 0u);
}

// And where he pays one more: a tile the outermost ring puts nothing on is held by nobody there, so
// its first build that holds anything is the inner ring's, and its wait begins there on an ordinary
// walk as after a jump. It draws its posts from the commit it comes inside and is handed again,
// whole, when its rock is in; until W449 it was handed once, and its far form stood until then.
TEST_CASE("refused tiles: a tile the outermost ring puts nothing on is handed twice on a walk") {
  const test::TempDir tmp{"engine_world_refused_inner"};
  const renderer::SceneData scene = scene_of(tmp, {R"({"posts":2,"rock":true,"inner":true})"});
  RingParams rings = two_rings();
  rings.radius[0] = 1.5f;  // nine tiles inside, and the outer ring's round them
  rings.radius[1] = 3.0f;
  Stage s(scene, rings, 64, 1);  // one rock a budgeted commit
  s.step(at(0, 0));              // a whole first fill
  REQUIRE(s.stats().mesh_waiting == 0u);

  // The tiles in the outermost ring now. The premise, at every step: that ring puts nothing on
  // them, so each is a tile the consumer neither draws nor waits for.
  Vector<u64> outer;
  const auto outermost_is_bare = [&] {
    outer.clear();
    for (const u64 key : s.world.ring().active_keys()) {
      const TileCoord t = tile_of_key(key);
      if (s.world.ring().ring_of(t) != 1u) continue;
      INFO("tile " << t.x << " " << t.z);
      REQUIRE_MESSAGE(s.host.block(t) == nullptr, "the outermost ring puts nothing on the tile");
      REQUIRE_MESSAGE(s.placements.tile_instances(t).empty(),
                      "the outermost ring puts nothing on the tile");
      outer.push_back(key);
    }
    REQUIRE(outer.size() != 0u);
  };
  outermost_is_bare();

  struct Handed {
    u64 key = 0;
    u64 version = 0;  // the last one it was handed at
    u32 times = 0;    // how many it was handed at
    bool part = false;
    bool whole = false;
  };
  Vector<Handed> filled;  // the first fill's tiles
  Vector<Handed> came;    // and the ones the walk came to
  const auto entry_of = [](Vector<Handed>& list, u64 key) -> Handed* {
    for (Handed& h : list)
      if (h.key == key) return &h;
    return nullptr;
  };
  for (const Host::Block& b : s.host.blocks)
    filled.push_back(Handed{b.key, b.version, 1, false, true});
  REQUIRE(filled.size() == 9u);

  for (u32 k = 1; k <= 28; ++k) {
    // A quarter of a tile a step, 24 of them, and then standing until the last rock is in.
    s.step(at(0.25 * static_cast<f64>(k < 24u ? k : 24u), 0), 64);
    u32 parts = 0;
    for (const Host::Block& b : s.host.blocks) {
      const TileCoord t = tile_of_key(b.key);
      INFO("tile " << t.x << " " << t.z << " after " << k);
      CHECK(b.ring == 0u);
      const bool is_part = rocks_in(b) == 0u;
      parts += is_part ? 1u : 0u;
      CHECK(b.instances.size() == (is_part ? 2u : 2u + k_rocks_a_tile));
      if (const Handed* h = entry_of(filled, b.key); h != nullptr) {
        CHECK(h->version == b.version);  // nothing happened to it
        continue;
      }
      Handed* h = entry_of(came, b.key);
      if (h == nullptr) {
        bool was_outer = false;
        for (const u64 key : outer)
          was_outer = was_outer || key == b.key;
        REQUIRE_MESSAGE(was_outer, "the tile was walked to, through the outermost ring");
        came.push_back(Handed{b.key, 0, 0, false, false});
        h = &came.back();
      }
      if (h->version == b.version) continue;
      h->version = b.version;
      ++h->times;
      CHECK_FALSE(h->whole);  // whole is the last it is handed
      (is_part ? h->part : h->whole) = true;
    }
    // Every tile inside draws from the commit it came in, the ones that wait their posts.
    CHECK(s.host.blocks.size() == s.world.ring().stats().per_ring[0]);
    REQUIRE_MESSAGE(s.stats().mesh_waiting == parts, "every tile that waits is one drawn in part");
    CHECK(s.stats().ring_mesh_early[0] == parts);
    CHECK(s.stats().ring_mesh_early[1] == 0u);
    outermost_is_bare();
  }
  // Six columns of three tiles were walked to; no tile was refused and no form was rewritten.
  REQUIRE(came.size() == 18u);
  REQUIRE(s.stats().mesh_waiting == 0u);
  REQUIRE(s.stats().mesh_starved_peak == 0u);
  REQUIRE(s.stats().reformed == 0u);
  // One hand-over each, whole, and one more for each whose rock came after its tile: at least one a
  // column, where two came in one commit and the allowance is one rock.
  u32 twice = 0;
  u32 times = 0;
  for (const Handed& h : came) {
    const TileCoord t = tile_of_key(h.key);
    INFO("tile " << t.x << " " << t.z);
    CHECK(h.whole);
    CHECK(h.times == (h.part ? 2u : 1u));
    twice += h.part ? 1u : 0u;
    times += h.times;
  }
  REQUIRE_MESSAGE(twice >= 6u, "a wait began in the inner ring on a walk");
  CHECK(times == 18u + twice);
  MESSAGE("a walk of six tiles, bare at the outermost ring: " << came.size() << " tiles came, "
                                                              << twice << " handed twice, " << times
                                                              << " hand-overs");
  CHECK(s.host.violations == 0u);
}

TEST_CASE("refused tiles: one with nothing of the load's draws nothing and is no drawn tile") {
  const test::TempDir tmp{"engine_world_refused_bare"};
  const renderer::SceneData scene = scene_of(tmp, {R"({"posts":0,"rock":true})"});
  Stage s(scene, one_ring(), 3);
  s.step(at(0, 0));
  REQUIRE(s.host.held.size() == 3u);
  REQUIRE(s.stats().mesh_starved == 6u);
  CHECK(s.host.blocks.size() == 3u);
  CHECK(s.stats().ring_tiles[0] == 3u);
  CHECK(s.stats().ring_withheld[0] == 0u);  // the pair budget's, which refused none
  CHECK(s.stats().ring_mesh_starved[0] == 6u);
  CHECK(s.stats().ring_mesh_left_out[0] == 6u * k_rocks_a_tile);
  // A tile here is its rock's two placements and no post, so the six draw 0 and leave out all
  // 6 x 2 = 12, whether or not the part of them was taken.
  CHECK(s.stats().mesh_starved_drawn == 0u);
  CHECK(s.stats().mesh_starved_left_out == 6u * k_rocks_a_tile);
  CHECK(s.host.violations == 0u);
}

TEST_CASE("refused tiles: the room's warning says where they are and what is left out") {
  const test::TempDir tmp{"engine_world_refused_said"};
  const renderer::SceneData scene = scene_of(tmp, {k_with_rock, k_posts_alone});
  struct CaptureLog {
    log::RingSink sink{512};
    CaptureLog() { log::add_sink(&sink); }
    ~CaptureLog() { log::remove_sink(&sink); }
  } capture;
  Stage s(scene, one_ring(), 3);
  s.step(at(0, 0));
  s.step(at(0, 0));
  REQUIRE(s.stats().mesh_starved == 6u);
  u32 lines = 0;
  u64 withheld = 0;
  u64 ring = 99;
  u64 left_out = 0;
  f64 metres = -1.0;
  capture.sink.for_each(0, [&](const log::RingSink::Entry& entry) {
    if (entry.message != "the mesh room withholds tiles' meshes") return;
    ++lines;
    for (const log::Field& field : entry.fields) {
      if (field.key == "withheld") withheld = field.value.u;
      if (field.key == "nearest_ring") ring = field.value.u;
      if (field.key == "left_out") left_out = field.value.u;
      if (field.key == "nearest_m") metres = field.value.f;
    }
  });
  REQUIRE(lines == 1u);  // said when a tile is newly refused, not at every commit
  CHECK(withheld == 6u);
  CHECK(ring == 0u);
  CHECK(left_out == 6u * k_rocks_a_tile);
  CHECK(metres == doctest::Approx(32.0));
}

// What the change is for: a far tile stands wherever no block of its key holds an instance, at any
// distance, so a refused tile beside the observer was drawn by the far forest.
TEST_CASE("refused tiles: the far forest's hand-off parks a refused tile's far tile") {
  const test::TempDir tmp{"engine_world_refused_far"};
  const renderer::SceneData scene = scene_of(tmp, {k_with_rock, k_posts_alone});
  Stage s(scene, one_ring(), 3);

  renderer::FarForestData forest;
  forest.tile_size = 32.0f;
  const auto stand = [&](TileCoord t) {
    renderer::FarForestTile tile;
    tile.x = t.x;
    tile.z = t.z;
    tile.key = renderer::far_tile_key(t.x, t.z);
    tile.mesh = 100u + static_cast<u32>(forest.tiles.size());
    tile.instance = static_cast<u32>(forest.tiles.size());
    tile.corner = WorldPos{32.0 * t.x, 0.0, 32.0 * t.z};
    forest.tiles.push_back(tile);
  };
  for (i32 x = -1; x <= 1; ++x)  // sorted by key, as the load leaves them
    for (i32 z = -1; z <= 1; ++z)
      stand(TileCoord{x, z});
  stand(TileCoord{5, 0});  // past the ring: the far forest's
  renderer::FarForestHandOff handoff;
  handoff.reset(&forest);
  REQUIRE(handoff.active());
  REQUIRE(handoff.drawn_count() == 10u);

  const auto hand = [&] {
    Vector<renderer::DynamicBlock> blocks;
    for (const PlacementTiles::TileRange& run : s.placements.runs()) {
      renderer::DynamicBlock block;
      block.key = run.key;
      block.first = run.first;
      block.count = run.count;
      block.ring = run.ring;
      blocks.push_back(block);
    }
    (void)handoff.hand_over(
        std::span<const renderer::DynamicBlock>(blocks.data(), blocks.size()));
    handoff.commit();
  };
  s.step(at(0, 0));
  REQUIRE(s.stats().mesh_starved == 6u);
  hand();
  CHECK(handoff.drawn_count() == 1u);
  CHECK(handoff.drawn(9));  // the one past the ring
  // And through a step east, a tile that gives its rock up included: the far forest has back the
  // three tiles the ring let go, and none of the nine it holds.
  const u64 yielded = s.stats().mesh_yielded;
  s.step(at(1, 0));
  REQUIRE(s.stats().mesh_yielded > yielded);
  hand();
  CHECK(handoff.drawn_count() == 4u);
  for (u32 k = 0; k < forest.tiles.size(); ++k) {
    INFO("tile " << forest.tiles[k].x << " " << forest.tiles[k].z);
    CHECK(handoff.drawn(k) == (forest.tiles[k].x < 0 || forest.tiles[k].x > 2));
  }
}
