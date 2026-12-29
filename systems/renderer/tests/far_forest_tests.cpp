// The far forest (renderer.md, "The far forest"; ADR-0059; roadmap R111): a streamed world's own
// trees past what the ring's tail draws, merged per world tile into prefix meshes of their coarsest
// forms. On the CPU: the tile key is the world's, the hand-off draws exactly the tiles the tail
// does not, and a streamed load builds one far tile per occupied tile whose cache entries are the
// same bytes at any job count and are read back by a second load. On a GPU: a camera outside the
// ring sees the trees past it, a tile the tail draws is never drawn by the far forest too, and a
// parked far tile draws nothing.
//
// The load half needs the flora capability (the trees) and the authored generator, as
// authored_scene_tests.cpp does; without them only the hand-off's cases run, and the blocks' of a
// scene that leaves instances out (R538), which need the authored generator alone.
#include "far_forest_blocks.h"
#include "shadow_fixture.h"

#include <core/json/json.h>
#include <domain/geometry/cluster_lod.h>
#include <domain/gfx/cluster_cull.h>
#include <domain/gfx/device.h>
#include <domain/gfx/visibility_resolve.h>
#include <domain/scene_gen/scene_gen.h>
#include <foundation/io/vfs.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/far_forest.h>
#include <systems/renderer/far_forest_handoff.h>
#include <systems/renderer/flora_motion.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/pair_account.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <string>

using namespace engine;
using namespace engine::renderer;

TEST_CASE("far forest: a far tile's key is the world's tile key") {
  // `world::tile_key` (systems/world/tile_ring.h), spelled out: each coordinate's sign bit flipped,
  // x in the high word. The tail's blocks are named by it.
  CHECK(far_tile_key(0, 0) == 0x8000000080000000ull);
  CHECK(far_tile_key(-1, 2) == 0x7FFFFFFF80000002ull);
  CHECK(far_tile_key(3, -4) == 0x800000037FFFFFFCull);
  CHECK(far_tile_key(-1, 0) < far_tile_key(0, 0));
}

TEST_CASE("far forest: the hand-off draws every tile the tail does not, and only those") {
  FarForestData data;
  data.tile_size = 32.0f;
  for (i32 x = 0; x < 3; ++x) {
    FarForestTile tile;
    tile.x = x;
    tile.z = -1;
    tile.key = far_tile_key(x, -1);
    tile.mesh = 10 + static_cast<u32>(x);
    tile.instance = 5 + static_cast<u32>(x);
    tile.corner = WorldPos{32.0 * x, 0.0, -32.0};
    data.tiles.push_back(tile);
  }
  FarForestHandOff handoff;
  handoff.reset(&data);
  REQUIRE(handoff.active());
  CHECK(handoff.drawn_count() == 3);
  // The tail holds tile 0 with instances, tile 1 with none (a tile the world holds with nothing on
  // it), and a tile with no far trees: only tile 0 is the tail's.
  const DynamicBlock blocks[] = {{far_tile_key(0, -1), 0, 4, 2},
                                 {far_tile_key(1, -1), 4, 0, 2},
                                 {far_tile_key(7, 7), 4, 3, 1}};
  REQUIRE(handoff.hand_over(std::span<const DynamicBlock>(blocks, 3)) == 1);
  CHECK(handoff.indices()[0] == 5);
  CHECK(handoff.placements()[0].mesh == 10);
  CHECK(handoff.placements()[0].origin.y == k_far_park_depth_m);
  CHECK(handoff.placements()[0].origin.x == 0.0);
  handoff.commit();
  CHECK(handoff.drawn_count() == 2);
  CHECK_FALSE(handoff.drawn(0));
  CHECK(handoff.drawn(1));
  // The same tail again moves nothing; a tail without it puts tile 0 back at its corner.
  CHECK(handoff.hand_over(std::span<const DynamicBlock>(blocks, 3)) == 0);
  REQUIRE(handoff.hand_over(std::span<const DynamicBlock>(blocks + 1, 2)) == 1);
  CHECK(handoff.placements()[0].origin.y == 0.0);
  CHECK(handoff.placements()[0].origin.z == -32.0);
  // A refused move is not committed: the drawn state stays the old one.
  CHECK_FALSE(handoff.drawn(0));
  handoff.commit();
  CHECK(handoff.drawn(0));
  CHECK(handoff.drawn_count() == 3);
  // An empty forest is no hand-off at all.
  FarForestData empty;
  FarForestHandOff none;
  none.reset(&empty);
  CHECK_FALSE(none.active());
  CHECK(none.hand_over(std::span<const DynamicBlock>(blocks, 3)) == 0);
}

TEST_CASE("far forest: a stand light's bits are untraced and no cascade, and off is none") {
  // R412 (renderer.md, "How it casts"): `untraced` is the water surface's bits (S107), never the
  // rest-pose bit, which with untraced would make the tile a field kind to the cull and the resolve.
  CHECK(far_stand_policy(FarStandLight::Off) == 0u);
  const u32 untraced = far_stand_policy(FarStandLight::Untraced);
  CHECK(untraced == (gfx::k_instance_untraced | (1u << gfx::k_instance_cascade_shift)));
  CHECK((untraced & gfx::k_instance_shadow_rest) == 0u);
  CHECK((untraced & gfx::k_instance_uniform_scale) == 0u);
  // "The 0 nearest": every cascade's cull block names c + 1 >= 1, so a field of 1 keeps it out of
  // all (cluster_cull.slang, the caster policy's test).
  const u32 nearest = (untraced & gfx::k_instance_cascade_mask) >> gfx::k_instance_cascade_shift;
  CHECK(nearest == 1u);
  CHECK(far_stand_policy(FarStandLight::Statistics) == untraced);
  // A far tile's mesh is found by the tiles' own run of meshes, never by a name or a search.
  FarForestData far;
  CHECK_FALSE(far_forest_mesh(far, 0));
  for (u32 k = 0; k < 3; ++k) {
    FarForestTile tile;
    tile.mesh = 7 + k;
    tile.instance = 40 + k;
    far.tiles.push_back(tile);
  }
  CHECK_FALSE(far_forest_mesh(far, 6));
  CHECK(far_forest_mesh(far, 7));
  CHECK(far_forest_mesh(far, 9));
  CHECK_FALSE(far_forest_mesh(far, 10));
  CHECK_FALSE(far_forest_mesh(far, 0xFFFFFFFFu));
  far.tiles[1].mesh = 99;  // a run with a gap is not trusted past it
  CHECK_FALSE(far_forest_mesh(far, 8));
}

#if ENGINE_RENDERER_TESTS_FLORA

namespace {

bool write_text(const std::string& path, const std::string& text) {
  std::ofstream f(path, std::ios::binary);
  f << text;
  return f.good();
}

// authored_scene_tests.cpp's trees: a small broadleaf with its card levels and its star, and a
// spruce with a decimated chain only; sixty of each over 160 m, tiles of 32 m in three rings.
constexpr const char* k_oak =
    R"({"species":"broadleaf","broadleaf":{"seed":3,"height_m":8,"trunk_radius_m":0.25,)"
    R"("triangle_budget":8000,"card_bake_px":16,"impostor_px":32}})";
// The spruce bakes no chain (`card_bake_px` and `impostor_px` 0): since G120 a conifer bakes one by
// default, which costs a fresh debug cook ten seconds, and this spruce is the decimated-top case.
constexpr const char* k_spruce =
    R"({"species":"conifer","conifer":{"seed":5,"height_m":6,"trunk_radius_m":0.1,)"
    R"("whorls":6,"branches_per_whorl":4,"crown_radius_m":1.5,"triangle_budget":8000,)"
    R"("card_bake_px":0,"impostor_px":0}})";  // no chain (G120): the decimated top, cooked in a
                                              // second
constexpr const char* k_scene =
    R"({"format":"engine.scene.v1","name":"far-forest-test",)"
    R"("terrain":{"size":65,"extent":256,"seed":7,"dune_height":0.2,"dune_wavelength":40,)"
    R"("generator":"Waves"},)"
    R"("meshes":[{"name":"oak","path":"oak.flora.json"},{"name":"spruce","path":"spruce.flora.json"}],)"
    R"("scatters":[{"mesh":0,"center":[0,0,0],"radius_min":5,"radius_max":80,"count":60,"seed":11,)"
    R"("scale_min":0.8,"scale_max":1.2},)"
    R"({"mesh":1,"center":[0,0,0],"radius_min":5,"radius_max":80,"count":60,"seed":12}],)"
    R"("world":{"tile_size":32,"rings":[{"radius":1.5},{"radius":4},{"radius":9}]}})";

bool generator_present() {
  return scene_gen::GeneratorRegistry::global().find_placement("authored") != nullptr;
}

bool prepare(const test::TempDir& tmp) {
  return write_text(tmp.file("oak.flora.json"), k_oak) &&
         write_text(tmp.file("spruce.flora.json"), k_spruce) &&
         write_text(tmp.file("scene.json"), k_scene);
}

bool load(const test::TempDir& tmp, const std::string& ddc, bool far_forest, u32 jobs,
          SceneDesc& desc, SceneData& data, std::string& error) {
  if (!read_scene_file(tmp.file("scene.json"), desc, error)) return false;
  desc.ddc = ddc;
  desc.cache = true;
  desc.load_jobs = jobs;
  desc.authored.far_forest = far_forest;
  return load_scene(desc, data, error);
}

// Every far tile entry under `ddc`, by name, with its bytes.
void entries(const std::string& ddc, Vector<std::pair<std::string, std::string>>& out) {
  out.clear();
  Vector<io::DirEntry> list;
  if (io::list_directory(io::join_path(ddc, "far_forest"), list) != io::Status::Ok) return;
  for (const io::DirEntry& e : list) {
    std::string bytes;
    REQUIRE(io::read_file(io::join_path(io::join_path(ddc, "far_forest"), e.name), bytes) ==
            io::Status::Ok);
    out.push_back({e.name, std::move(bytes)});
  }
  std::sort(out.begin(), out.end());
}

// A tunable set from text for a scope and put back after it (untraced_tests.cpp's): the stand
// light is read at the load, so the other cases in the binary see the default again.
struct ScopedTunable {
  tunables::Tunable* tunable = nullptr;
  std::string previous;
  ScopedTunable(const char* name, const std::string& value) {
    tunable = tunables::find(name);
    REQUIRE(tunable != nullptr);
    tunable->append_value(previous);
    REQUIRE(tunable->set_from_text(value));
  }
  ~ScopedTunable() {
    if (tunable != nullptr) (void)tunable->set_from_text(previous);
  }
  ScopedTunable(const ScopedTunable&) = delete;
  ScopedTunable& operator=(const ScopedTunable&) = delete;
};

// A streamed load with the far forest on, under `renderer.far_forest.stand_light=<light>`.
bool load_lit(const test::TempDir& tmp, const char* light, SceneDesc& desc, SceneData& data,
              std::string& error) {
  const ScopedTunable stand("renderer.far_forest.stand_light", std::string(light));
  return load(tmp, tmp.file("ddc"), true, 2, desc, data, error);
}

}  // namespace

TEST_CASE(
    "far forest: a streamed load builds a far tile per occupied tile, the same bytes at any "
    "job count, read back by the next load") {
  if (!generator_present()) {
    MESSAGE("no authored generator in this build");
    return;
  }
  const test::TempDir tmp("renderer_far_forest");
  REQUIRE(tmp.ok());
  REQUIRE(prepare(tmp));
  std::string error;
  SceneDesc off_desc;
  SceneData off;
  REQUIRE_MESSAGE(load(tmp, tmp.file("ddc_off"), false, 1, off_desc, off, error), error);
  CHECK(off.far_forest.empty());
  SceneDesc one_desc;
  SceneData one;
  REQUIRE_MESSAGE(load(tmp, tmp.file("ddc_one"), true, 1, one_desc, one, error), error);
  SceneDesc many_desc;
  SceneData many;
  REQUIRE_MESSAGE(load(tmp, tmp.file("ddc_many"), true, 6, many_desc, many, error), error);

  const FarForestData& far = one.far_forest;
  const FarForestStats& stats = far.stats;
  MESSAGE("far forest: " << stats.tiles << " tiles, " << stats.trees << " trees, "
                         << stats.triangles << " triangles, " << stats.clusters << " clusters, "
                         << stats.skipped_small << " small, " << stats.skipped_heavy << " heavy");
  // Every streamed tree of 4 m or more is in it (the scatter's oaks are 6.4–9.6 m, the spruces 6
  // m), one far tile per world tile that holds one, each a mesh after every other and an instance
  // after the prefix, standing at its tile's corner.
  CHECK(stats.trees + stats.skipped_small + stats.skipped_heavy + stats.skipped_textures ==
        one.authored.streamed);
  CHECK(stats.trees > 0);
  REQUIRE(stats.tiles == far.tiles.size());
  CHECK(stats.tiles > 4);
  CHECK(one.parts.size() == off.parts.size() + stats.tiles);
  CHECK(one.instances.size() == off.instances.size() + stats.tiles);
  CHECK(one.pair_count == off.pair_count + stats.clusters);
  u64 clusters = 0;
  u32 crossed = 0;
  for (u32 t = 0; t < far.tiles.size(); ++t) {
    const FarForestTile& tile = far.tiles[t];
    CAPTURE(t);
    if (t > 0) CHECK(far.tiles[t - 1].key < tile.key);
    CHECK(tile.key == far_tile_key(tile.x, tile.z));
    REQUIRE(tile.instance < one.instances.size());
    CHECK(one.instances[tile.instance].mesh == tile.mesh);
    CHECK(one.instances[tile.instance].cell.x == static_cast<i32>(std::floor(tile.x * 0.5)));
    CHECK(one.sources[tile.mesh].species.empty());  // no species: rigid, the trees' casting
    CHECK(tile.foot_spread >= 0.0f);                // W158-2: the feet's spread, measured
    CHECK(tile.foot_spread < 64.0f);
    const geometry::ClusterMeshPart& part = one.parts[tile.mesh];
    clusters += part.cluster_count;
    bool cross = false;
    for (u32 c = part.first_cluster; c < part.first_cluster + part.cluster_count; ++c) {
      // Two-sided planes: no cone may cull a face that is seen from behind.
      CHECK(one.lod.mesh.clusters[c].cone == geometry::k_cone_none);
      cross = cross || one.lod.lod[c].level > 0;
    }
    crossed += cross ? 1u : 0u;
    CHECK(one.sources[tile.mesh].part_of_cluster.size() == part.cluster_count);
  }
  CHECK(clusters == stats.clusters);
  // The oaks' stars are crossed past their measured error; every tile with an oak has the level.
  CHECK(crossed > 0);
  CHECK(stats.cache_misses == stats.tiles);

  // The entries are the same bytes whatever the job count: a tile is one job's, in a fixed order.
  Vector<std::pair<std::string, std::string>> a;
  Vector<std::pair<std::string, std::string>> b;
  entries(tmp.file("ddc_one"), a);
  entries(tmp.file("ddc_many"), b);
  REQUIRE(a.size() == stats.tiles);
  REQUIRE(b.size() == a.size());
  for (u32 i = 0; i < a.size(); ++i) {
    CAPTURE(a[i].first);
    CHECK(a[i].first == b[i].first);
    CHECK(a[i].second == b[i].second);
  }
  CHECK(many.far_forest.stats.clusters == stats.clusters);

  // A second load reads every tile back and draws the same scene.
  SceneDesc again_desc;
  SceneData again;
  REQUIRE_MESSAGE(load(tmp, tmp.file("ddc_one"), true, 3, again_desc, again, error), error);
  CHECK(again.far_forest.stats.cache_hits == stats.tiles);
  CHECK(again.far_forest.stats.cache_misses == 0);
  CHECK(again.pair_count == one.pair_count);
  REQUIRE(again.lod.mesh.vertices.size() == one.lod.mesh.vertices.size());
  CHECK(std::equal(
      again.lod.mesh.vertices.begin(), again.lod.mesh.vertices.end(), one.lod.mesh.vertices.begin(),
      [](const Vec3& p, const Vec3& q) { return p.x == q.x && p.y == q.y && p.z == q.z; }));
}

TEST_CASE("far forest: a tinted instance keeps its tint in its far tile, and no other tile moves") {
  // R261 (renderer.md, "An instance's tint"): the tile's part for it is a material whose factor is
  // the product, and only the tile it stands on has another key.
  if (!generator_present()) {
    MESSAGE("no authored generator in this build");
    return;
  }
  const test::TempDir tmp("renderer_far_tint");
  REQUIRE(tmp.ok());
  REQUIRE(prepare(tmp));
  std::string error;
  SceneDesc plain_desc;
  SceneData plain;
  REQUIRE_MESSAGE(load(tmp, tmp.file("ddc"), true, 1, plain_desc, plain, error), error);
  const FarForestData& was = plain.far_forest;
  REQUIRE(was.tiles.size() > 4);

  SceneDesc desc;
  REQUIRE_MESSAGE(read_scene_file(tmp.file("scene.json"), desc, error), error);
  desc.ddc = tmp.file("ddc");
  desc.cache = true;
  desc.load_jobs = 1;
  desc.authored.far_forest = true;
  REQUIRE(desc.authored_count > 0);
  const SceneInstance& oak = desc.instances[desc.authored_first];
  REQUIRE(oak.mesh == 0);
  const u32 code = gfx::pack_instance_tint(Vec3{1.0f, 0.5f, 0.25f});
  desc.tints.push_back(InstanceTint{desc.authored_first, code});
  const Vec3 factor = gfx::unpack_instance_tint(code);
  const u64 home = far_tile_key(
      static_cast<i32>(std::floor((oak.origin.x + static_cast<f64>(oak.transform.position.x)) /
                                  32.0)),
      static_cast<i32>(std::floor((oak.origin.z + static_cast<f64>(oak.transform.position.z)) /
                                  32.0)));
  SceneData tinted;
  REQUIRE_MESSAGE(load_scene(desc, tinted, error), error);
  const FarForestData& now = tinted.far_forest;
  REQUIRE(now.tiles.size() == was.tiles.size());
  CHECK(now.stats.trees == was.stats.trees);
  CHECK(now.stats.triangles == was.stats.triangles);
  // Every other tile is read back from what the untinted load wrote.
  CHECK(now.stats.cache_misses == 1);
  CHECK(now.stats.cache_hits == was.stats.tiles - 1);

  const auto same = [](const Vec4& a, const Vec4& b, const Vec3& f) {
    return a.x == b.x * f.x && a.y == b.y * f.y && a.z == b.z * f.z && a.w == b.w;
  };
  u32 homes = 0;
  for (u32 t = 0; t < now.tiles.size(); ++t) {
    CAPTURE(t);
    REQUIRE(now.tiles[t].key == was.tiles[t].key);
    const Vector<assets::Material>& before = plain.sources[was.tiles[t].mesh].data.materials;
    const Vector<assets::Material>& after = tinted.sources[now.tiles[t].mesh].data.materials;
    u32 coloured = 0;
    for (const assets::Material& m : after) {
      bool kept = false;
      bool product = false;
      for (const assets::Material& b : before) {
        kept = kept || same(m.base_color, b.base_color, Vec3{1.0f, 1.0f, 1.0f});
        product = product || same(m.base_color, b.base_color, factor);
      }
      CHECK((kept || product));
      coloured += !kept && product ? 1u : 0u;
    }
    const bool own = now.tiles[t].key == home;
    homes += own ? 1u : 0u;
    CHECK((coloured > 0) == own);
    if (!own) CHECK(after.size() == before.size());
  }
  CHECK(homes == 1);

  // What colours cost the far tiles: a part is a colour's, so a colour a tree cuts a tile into more
  // clusters, and one colour over every tree cuts it as none does.
  const auto clusters_of = [&](bool one_colour) {
    SceneDesc all;
    REQUIRE_MESSAGE(read_scene_file(tmp.file("scene.json"), all, error), error);
    all.ddc = tmp.file("ddc");
    all.cache = true;
    all.load_jobs = 1;
    all.authored.far_forest = true;
    for (u32 i = 0; i < all.authored_count; ++i) {
      const u32 own = ((i % 255u + 1u) << 16) | (((i / 255u) & 0xffu) << 24);
      all.tints.push_back(InstanceTint{all.authored_first + i, one_colour ? code : own});
    }
    SceneData data;
    REQUIRE_MESSAGE(load_scene(all, data, error), error);
    CHECK(data.far_forest.stats.trees == was.stats.trees);
    return data.far_forest.stats.clusters;
  };
  const u64 one = clusters_of(true);
  const u64 each = clusters_of(false);
  MESSAGE("far tiles: " << was.stats.tiles << " of " << was.stats.trees << " trees, "
                        << was.stats.clusters << " clusters with no tint, " << one
                        << " with one colour, " << each << " with a colour a tree");
  CHECK(one == was.stats.clusters);
  CHECK(each > one);
}

TEST_CASE(
    "far forest: renderer.far_forest.stand_light gives the far tiles their bits at the load, and "
    "nothing else") {
  // R412 (renderer.md, "How it casts"). The setting is read once at the load
  // (`far_forest_tunables`) and carried in `FarForestData::stand_light`; `mesh_caster_policy` is the
  // one place a far tile's mesh takes bits, read by both the GPU scene's per-mesh policy
  // (`GpuScene::create`) and the pair accounting, so the two agree by construction.
  if (!generator_present()) {
    MESSAGE("no authored generator in this build");
    return;
  }
  const test::TempDir tmp("renderer_far_stand");
  REQUIRE(tmp.ok());
  REQUIRE(prepare(tmp));
  std::string error;
  SceneDesc off_desc;
  SceneData off;
  REQUIRE_MESSAGE(load_lit(tmp, "off", off_desc, off, error), error);
  SceneDesc lit_desc;
  SceneData lit;
  REQUIRE_MESSAGE(load_lit(tmp, "untraced", lit_desc, lit, error), error);
  REQUIRE(!off.far_forest.empty());
  REQUIRE(off.far_forest.tiles.size() == lit.far_forest.tiles.size());
  CHECK(off.far_forest.stand_light == FarStandLight::Off);
  CHECK(lit.far_forest.stand_light == FarStandLight::Untraced);
  // The meshes are the same: the setting is a policy, never part of a tile's bytes or key (the
  // second load read every tile the first wrote).
  CHECK(lit.far_forest.stats.cache_hits == off.far_forest.stats.tiles);
  CHECK(lit.pair_count == off.pair_count);
  REQUIRE(lit.parts.size() == off.parts.size());
  u32 far_meshes = 0;
  u64 far_pairs = 0;
  for (u32 m = 0; m < off.parts.size(); ++m) {
    CAPTURE(m);
    const bool far = far_forest_mesh(off.far_forest, m);
    CHECK(far == far_forest_mesh(lit.far_forest, m));
    // Off is main's: no far tile takes a bit (it has no species), and no other mesh moves.
    if (far) {
      CHECK(mesh_caster_policy(off, m) == 0u);
      CHECK(mesh_caster_policy(lit, m) == far_stand_policy(FarStandLight::Untraced));
      ++far_meshes;
      far_pairs += off.parts[m].cluster_count;
    } else {
      CHECK(mesh_caster_policy(lit, m) == mesh_caster_policy(off, m));
    }
  }
  CHECK(far_meshes == off.far_forest.stats.tiles);
  CHECK(far_pairs == off.far_forest.stats.clusters);
  // Every far tile's own instance is of its mesh, so the per-mesh policy reaches exactly the tiles.
  for (const FarForestTile& tile : lit.far_forest.tiles) {
    REQUIRE(tile.instance < lit.instances.size());
    CHECK(lit.instances[tile.instance].mesh == tile.mesh);
  }
  // The pair accounting counts the tiles' pairs as untraced under the arm, and only then.
  ResolvedSettings resolved;
  const PairAccount a_off = account_pairs(off, resolved, nullptr);
  const PairAccount a_lit = account_pairs(lit, resolved, nullptr);
  CHECK(a_lit.untraced_pairs == a_off.untraced_pairs + far_pairs);
  CHECK(a_lit.static_pairs == a_off.static_pairs);
  CHECK(a_lit.prefix_pairs == a_off.prefix_pairs);
  // `statistics` is refused by name at the read, never taken as `untraced`.
  SceneDesc stats_desc;
  SceneData stats;
  CHECK_FALSE(load_lit(tmp, "statistics", stats_desc, stats, error));
  CHECK(error.find("renderer.far_forest.stand_light") != std::string::npos);
  CHECK(error.find("statistics") != std::string::npos);
}

// Hostile (T194, fuzzing-design.md's fourth list): a far tile's cache entry ends with a part index
// a cluster, and the hit's check counted the parts used as `p + 1`, which wrapped to 0 for an
// index of 0xFFFFFFFF, so the entry was taken as a hit naming a part past the tile's. Before the
// mend the second load below counted every tile a hit; now each such entry is a miss and rebuilt.
TEST_CASE("far forest hostile: a cached tile naming a part past its tile's is rebuilt") {
  if (!generator_present()) {
    MESSAGE("no authored generator in this build");
    return;
  }
  const test::TempDir tmp("renderer_far_forest");
  REQUIRE(tmp.ok());
  REQUIRE(prepare(tmp));
  std::string error;
  SceneDesc desc;
  SceneData first;
  REQUIRE_MESSAGE(load(tmp, tmp.file("ddc"), true, 2, desc, first, error), error);
  const u32 tiles = first.far_forest.stats.tiles;
  REQUIRE(tiles > 0);
  Vector<std::pair<std::string, std::string>> cached;
  entries(tmp.file("ddc"), cached);
  REQUIRE(cached.size() == tiles);
  for (const auto& [name, bytes] : cached) {
    std::string edited = bytes;
    const u32 wrap = 0xFFFF'FFFFu;
    std::memcpy(edited.data() + edited.size() - sizeof(wrap), &wrap, sizeof(wrap));
    REQUIRE(io::write_file(io::join_path(io::join_path(tmp.file("ddc"), "far_forest"), name),
                           edited) == io::Status::Ok);
  }
  SceneDesc again_desc;
  SceneData again;
  REQUIRE_MESSAGE(load(tmp, tmp.file("ddc"), true, 2, again_desc, again, error), error);
  CHECK(again.far_forest.stats.cache_hits == 0);
  CHECK(again.far_forest.stats.cache_misses == tiles);
  CHECK(again.pair_count == first.pair_count);
}

// Hostile (T198, fuzzing-design.md's fifth list): a far tile's cache entry's cluster ranges were
// not checked against its streams, the class T187 mended for `.clusters` files, so a first
// cluster whose vertices start at 0xFFFFFF00 was taken as a hit and its offset became an index
// and a device address 4 x 10^9 vertices past the stream (never drawn here). Before the mend the
// second load below counted every tile a hit; now each such entry is a miss and rebuilt.
TEST_CASE("far forest hostile: a cached tile whose cluster leaves its streams is rebuilt") {
  if (!generator_present()) {
    MESSAGE("no authored generator in this build");
    return;
  }
  const test::TempDir tmp("renderer_far_forest");
  REQUIRE(tmp.ok());
  REQUIRE(prepare(tmp));
  std::string error;
  SceneDesc desc;
  SceneData first;
  REQUIRE_MESSAGE(load(tmp, tmp.file("ddc"), true, 2, desc, first, error), error);
  const u32 tiles = first.far_forest.stats.tiles;
  REQUIRE(tiles > 0);
  Vector<std::pair<std::string, std::string>> cached;
  entries(tmp.file("ddc"), cached);
  REQUIRE(cached.size() == tiles);
  // The header (magic, version, key: 16 bytes), the clusters' count, then the first cluster,
  // whose `vertex_offset` is its first word.
  constexpr usize k_first_vertex_offset = 16 + sizeof(u32);
  for (const auto& [name, bytes] : cached) {
    std::string edited = bytes;
    u32 count = 0;
    std::memcpy(&count, edited.data() + 16, sizeof(count));
    REQUIRE(count > 0);
    const u32 past = 0xFFFF'FF00u;
    std::memcpy(edited.data() + k_first_vertex_offset, &past, sizeof(past));
    REQUIRE(io::write_file(io::join_path(io::join_path(tmp.file("ddc"), "far_forest"), name),
                           edited) == io::Status::Ok);
  }
  SceneDesc again_desc;
  SceneData again;
  REQUIRE_MESSAGE(load(tmp, tmp.file("ddc"), true, 2, again_desc, again, error), error);
  CHECK(again.far_forest.stats.cache_hits == 0);
  CHECK(again.far_forest.stats.cache_misses == tiles);
  CHECK(again.pair_count == first.pair_count);
}

namespace {

constexpr u32 k_w = 320;
constexpr u32 k_h = 180;

// The tail the world would hand over for a camera whose ring holds `held` tiles: each tile's
// innermost placements from the `authored` generator, a block per tile by its key.
bool make_tail(const SceneData& data, std::span<const std::pair<i32, i32>> held,
               Vector<SceneInstance>& tail, Vector<DynamicBlock>& blocks, std::string& error) {
  tail.clear();
  blocks.clear();
  const StreamedPlacements& entry = data.streamed.back();
  const scene_gen::PlacementGeneratorDesc* g =
      scene_gen::GeneratorRegistry::global().find_placement("authored");
  scene_gen::Context context;
  context.tile_size = data.world.tile_size;
  context.ring = 0;
  void* state = nullptr;
  if (!g->open(entry.params, context, &state, &error)) return false;
  for (const auto& [x, z] : held) {
    scene_gen::Placements tile;
    if (!g->tile(state, scene_gen::TileCoord{x, z}, context, tile, &error)) {
      g->close(state);
      return false;
    }
    DynamicBlock block{far_tile_key(x, z), static_cast<u32>(tail.size()),
                       static_cast<u32>(tile.instances.size()), 0};
    for (const scene_gen::Placement& p : tile.instances) {
      SceneInstance instance;
      instance.mesh = entry.meshes[p.mesh];
      instance.transform = p.turn();
      instance.origin = p.position;
      tail.push_back(instance);
    }
    if (block.count > 0) blocks.push_back(block);
  }
  g->close(state);
  return true;
}

struct FarView {
  CapturedFrame frame;
  u32 far_pixels = 0;   // pixels of a far tile's instance
  u32 tree_pixels = 0;  // pixels of any tree: the tail's or the far forest's
  u32 far_in_held = 0;  // far pixels whose tile the tail holds: must be none
  u32 drawn_tiles = 0;  // the hand-off's drawn count after this tail
  u32 held_far = 0;     // far tiles the tail's blocks name: the ones the hand-off parks
};

// The far tiles a tail's blocks name, each once: what a hand-off of those blocks parks.
u32 far_tiles_named(const SceneData& data, std::span<const DynamicBlock> blocks) {
  u32 named = 0;
  for (const FarForestTile& tile : data.far_forest.tiles) {
    for (const DynamicBlock& block : blocks) {
      if (block.count == 0 || block.key != tile.key) continue;
      ++named;
      break;
    }
  }
  return named;
}

// `posed`, when given, is the frame to draw (R412's view and camera).
FarView draw(const gfx::Device& device, SceneRenderer& renderer, const SceneData& data,
             std::span<const std::pair<i32, i32>> held, const FrameDesc* posed = nullptr) {
  FarView out;
  std::string error;
  Vector<SceneInstance> tail;
  Vector<DynamicBlock> blocks;
  REQUIRE_MESSAGE(make_tail(data, held, tail, blocks, error), error);
  REQUIRE_MESSAGE(renderer.set_dynamic_instances(
                      std::span<const SceneInstance>(tail.data(), tail.size()),
                      std::span<const DynamicBlock>(blocks.data(), blocks.size()), &error),
                  error);
  out.held_far =
      far_tiles_named(data, std::span<const DynamicBlock>(blocks.data(), blocks.size()));
  out.drawn_tiles = renderer.far_forest().drawn_count();
  (void)device;
  FrameDesc frame;
  frame.camera.position = WorldPos{10.0, 45.0, -230.0};
  frame.camera.target = WorldPos{0.0, 4.0, 0.0};
  if (posed != nullptr) frame = *posed;
  CaptureChannels channels;
  channels.ids = true;
  REQUIRE_MESSAGE(renderer.capture(frame, channels, out.frame, &error), error);
  REQUIRE_MESSAGE(renderer.capture(frame, channels, out.frame, &error), error);
  const u32 prefix = data.instances.size();
  for (u32 px = 0; px < k_w * k_h; ++px) {
    const u32 instance = out.frame.ids[u64{px} * k_id_words];
    if (instance == ~0u) continue;  // nothing
    bool far = false;
    for (const FarForestTile& tile : data.far_forest.tiles) {
      if (tile.instance != instance) continue;
      far = true;
      for (const DynamicBlock& block : blocks)
        out.far_in_held += block.key == tile.key ? 1u : 0u;
    }
    out.far_pixels += far ? 1u : 0u;
    out.tree_pixels += far || instance >= prefix ? 1u : 0u;  // the terrain is in the prefix
  }
  return out;
}

}  // namespace

TEST_CASE(
    "far forest: past the ring the trees are drawn, and a tile the tail draws is not drawn "
    "twice") {
  if (!generator_present()) {
    MESSAGE("no authored generator in this build");
    return;
  }
  shadow_fixture::Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const test::TempDir tmp("renderer_far_forest_gpu");
  REQUIRE(tmp.ok());
  REQUIRE(prepare(tmp));
  std::string error;
  // The ring holds the four tiles round the origin; the far forest is every other.
  const std::pair<i32, i32> centre[] = {{-1, -1}, {0, -1}, {-1, 0}, {0, 0}};
  Vector<std::pair<i32, i32>> all;
  for (i32 z = -4; z <= 3; ++z)
    for (i32 x = -4; x <= 3; ++x)
      all.push_back({x, z});

  FarView with_far;
  FarView without_far;
  FarView everything_held;
  FarView nothing_held;
  for (const bool far_forest : {true, false}) {
    SceneDesc desc;
    SceneData data;
    REQUIRE_MESSAGE(load(tmp, tmp.file("ddc"), far_forest, 2, desc, data, error), error);
    RenderSettings settings;
    settings.raster = RasterMode::Hardware;
    settings.shadows = ShadowMode::Off;
    ResolvedSettings resolved;
    resolve_settings(settings, gpu.device.features(), &data, resolved);
    if (check_availability(resolved, gpu.device.features()) != RenderAvailability::Ok) {
      MESSAGE("the hardware raster path is unavailable here");
      return;
    }
    GpuScene scene;
    REQUIRE_MESSAGE(scene.create(gpu.device, data, resolved, &error), error);
    SceneRenderer renderer;
    SceneRenderer::Desc rdesc;
    rdesc.width = k_w;
    rdesc.height = k_h;
    REQUIRE_MESSAGE(renderer.create(gpu.device, scene, resolved, rdesc, &error), error);
    if (far_forest) {
      REQUIRE(!data.far_forest.empty());
      with_far = draw(gpu.device, renderer, data, centre);
      everything_held = draw(gpu.device, renderer, data,
                             std::span<const std::pair<i32, i32>>(all.data(), all.size()));
      nothing_held = draw(gpu.device, renderer, data, {});
    } else {
      without_far = draw(gpu.device, renderer, data, centre);
    }
    renderer.destroy();
    scene.destroy();
  }
  MESSAGE("far pixels " << with_far.far_pixels << ", trees " << with_far.tree_pixels
                        << " with the far forest and " << without_far.tree_pixels
                        << " without; all held: " << everything_held.far_pixels
                        << " far pixels; none held: " << nothing_held.far_pixels);
  // Past the ring the trees are drawn where nothing was.
  CHECK(with_far.far_pixels > 200);
  CHECK(without_far.far_pixels == 0);
  CHECK(with_far.tree_pixels > without_far.tree_pixels);
  // Never twice: no far pixel belongs to a tile the tail draws, and with every tile held none.
  CHECK(with_far.far_in_held == 0);
  CHECK(everything_held.far_pixels == 0);
  // And with no tile held the far forest draws the four as well.
  CHECK(nothing_held.far_pixels > with_far.far_pixels);
}

namespace {

// R412's pictures: one load under a stand light, drawn under `raster` with traced shadows in the
// shadow view (black where the sun's ray is blocked, white where it arrives, grey facing away),
// the ring holding `held`, from above the forest's edge so the ground between the trees shows.
struct StandView {
  bool available = true;
  std::string why;
  FarView view;
  Vector<u32> tile_flags;     // each far tile's instance flags after the hand-offs below
  Vector<u32> far_instances;  // each far tile's instance
  u32 prefix = 0;             // the load's instances: the terrain and the far tiles
  // Per pixel of the picture: 1 where it is terrain whose triangle's centroid lies over a held
  // tile, by the id's cluster and triangle words and the instance's cell and 3x4 on the CPU.
  Vector<u8> near_pixel;
};

StandView draw_stand(const gfx::Device& device, const test::TempDir& tmp, const char* light,
                     RasterMode raster, std::span<const std::pair<i32, i32>> held) {
  StandView out;
  std::string error;
  SceneDesc desc;
  SceneData data;
  REQUIRE_MESSAGE(load_lit(tmp, light, desc, data, error), error);
  REQUIRE(!data.far_forest.empty());
  RenderSettings settings;
  settings.raster = raster;
  settings.shadows = ShadowMode::RayTraced;
  ResolvedSettings resolved;
  resolve_settings(settings, device.features(), &data, resolved);
  const RenderAvailability availability = check_availability(resolved, device.features());
  if (availability != RenderAvailability::Ok) {
    out.available = false;
    out.why = unavailable_reason(availability, device);
    return out;
  }
  GpuScene scene;
  REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
  SceneRenderer renderer;
  SceneRenderer::Desc rdesc;
  rdesc.width = k_w;
  rdesc.height = k_h;
  REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rdesc, &error), error);
  // Every far tile parked and put back once before the picture: the hand-off's moves must keep the
  // policy (`place_instances` keeps every bit but the uniform scale's).
  Vector<std::pair<i32, i32>> all;
  for (const FarForestTile& tile : data.far_forest.tiles)
    all.push_back({tile.x, tile.z});
  Vector<SceneInstance> tail;
  Vector<DynamicBlock> blocks;
  REQUIRE_MESSAGE(make_tail(data, std::span<const std::pair<i32, i32>>(all.data(), all.size()),
                            tail, blocks, error),
                  error);
  REQUIRE_MESSAGE(renderer.set_dynamic_instances(
                      std::span<const SceneInstance>(tail.data(), tail.size()),
                      std::span<const DynamicBlock>(blocks.data(), blocks.size()), &error),
                  error);
  // The first hand-off took: the tiles it named are parked (a refused one only logs a warning).
  const u32 tiles = data.far_forest.tiles.size();
  const u32 parked =
      far_tiles_named(data, std::span<const DynamicBlock>(blocks.data(), blocks.size()));
  REQUIRE(parked > 0);
  REQUIRE(renderer.far_forest().drawn_count() == tiles - parked);
  // `draw` hands over `held`, which puts every tile the tail does not hold back at its corner.
  FrameDesc frame;
  frame.camera.position = WorldPos{0.0, 160.0, -160.0};
  frame.camera.target = WorldPos{0.0, 0.0, 0.0};
  frame.view_mode = static_cast<u32>(gfx::ResolveMode::Shadow);
  out.view = draw(device, renderer, data, held, &frame);
  // And the second: every tile back but the held ones the tail names.
  REQUIRE(out.view.held_far > 0);
  REQUIRE(out.view.drawn_tiles == tiles - out.view.held_far);
  for (const FarForestTile& tile : data.far_forest.tiles) {
    out.tile_flags.push_back(scene.instance_flags(tile.instance));
    out.far_instances.push_back(tile.instance);
  }
  out.prefix = data.instances.size();
  // The ground over the held tiles, by pixel: a terrain pixel's triangle (the id's cluster word,
  // the scene's cluster index, and its triangle word, motion_tests.cpp's reading) has its
  // centroid over a held tile, placed by the instance's cell and 3x4 like any instance; the
  // prefix's instances that are not a far tile are the terrain alone in this scene. A quad is 4 m
  // here, so the split is to a triangle, not to a cluster as large as a tile.
  const f64 tile_m = static_cast<f64>(data.world.tile_size);
  const geometry::ClusterMesh& merged = data.lod.mesh;
  out.near_pixel.assign(k_w * k_h, u8{0});
  for (u32 px = 0; px < k_w * k_h; ++px) {
    const u32* id = &out.view.frame.ids[u64{px} * k_id_words];
    if (id[0] >= data.instances.size()) continue;  // nothing, or the tail
    bool far_tile = false;
    for (const u32 f : out.far_instances)
      far_tile = far_tile || f == id[0];
    if (far_tile) continue;
    const gfx::InstanceDesc& placed = data.instances[id[0]];
    if (placed.mesh >= data.parts.size()) continue;
    const geometry::ClusterMeshPart& part = data.parts[placed.mesh];
    if (id[1] < part.first_cluster || id[1] - part.first_cluster >= part.cluster_count) continue;
    const geometry::ClusterDesc& cluster = merged.clusters[id[1]];
    if (id[2] >= cluster.triangle_count) continue;
    const u32 packed = merged.triangles[cluster.triangle_offset + id[2]];
    f64 m[3] = {0.0, 0.0, 0.0};
    bool inside = true;
    for (u32 k = 0; k < 3; ++k) {
      const u32 v = cluster.vertex_offset + geometry::ClusterMesh::unpack(packed, k);
      if (v >= merged.vertices.size()) {
        inside = false;
        break;
      }
      m[0] += static_cast<f64>(merged.vertices[v].x) / 3.0;
      m[1] += static_cast<f64>(merged.vertices[v].y) / 3.0;
      m[2] += static_cast<f64>(merged.vertices[v].z) / 3.0;
    }
    if (!inside) continue;
    const Vec4& rx = placed.rows[0];
    const Vec4& rz = placed.rows[2];
    const f64 x = static_cast<f64>(placed.cell.x) * k_world_cell_m +
                  static_cast<f64>(rx.x) * m[0] + static_cast<f64>(rx.y) * m[1] +
                  static_cast<f64>(rx.z) * m[2] + static_cast<f64>(rx.w);
    const f64 z = static_cast<f64>(placed.cell.z) * k_world_cell_m +
                  static_cast<f64>(rz.x) * m[0] + static_cast<f64>(rz.y) * m[1] +
                  static_cast<f64>(rz.z) * m[2] + static_cast<f64>(rz.w);
    const i32 tx = static_cast<i32>(std::floor(x / tile_m));
    const i32 tz = static_cast<i32>(std::floor(z / tile_m));
    for (const auto& [hx, hz] : held) {
      if (hx == tx && hz == tz) out.near_pixel[px] = 1;
    }
  }
  renderer.destroy();
  scene.destroy();
  return out;
}

// Terrain pixels: neither nothing, nor a far tile, nor the tail (the terrain is the prefix's one
// other instance in this scene).
bool terrain_pixel(const StandView& v, u32 px) {
  const u32 instance = v.view.frame.ids[u64{px} * k_id_words];
  if (instance == ~0u || instance >= v.prefix) return false;
  for (const u32 f : v.far_instances) {
    if (f == instance) return false;
  }
  return true;
}

}  // namespace

TEST_CASE(
    "far forest: under stand_light=untraced a far tile casts no traced shadow and is drawn as "
    "before") {
  // R412 part 1 (renderer.md, "How it casts"). Under `off` the far tiles are rigid casters, so under
  // traced shadows their trees darken ground; under `untraced` no light's ray meets them: no ground
  // pixel is darker than under `off`, some are lifted, and the ids are the same word for word, since
  // nothing drawn moves. Both arms are one load's scene (the same prefix, the same slots).
  if (!generator_present()) {
    MESSAGE("no authored generator in this build");
    return;
  }
  shadow_fixture::Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const test::TempDir tmp("renderer_far_stand_gpu");
  REQUIRE(tmp.ok());
  REQUIRE(prepare(tmp));
  const std::pair<i32, i32> centre[] = {{-1, -1}, {0, -1}, {-1, 0}, {0, 0}};
  const StandView off = draw_stand(gpu.device, tmp, "off", RasterMode::Hardware, centre);
  if (!off.available) {
    MESSAGE("traced shadows on the hardware raster are unavailable here: " << off.why);
    return;
  }
  const StandView lit = draw_stand(gpu.device, tmp, "untraced", RasterMode::Hardware, centre);
  REQUIRE(lit.available);
  // The policy survived the load and two hand-offs: every tile's instance, under each arm.
  const u32 policy_bits = gfx::k_instance_cascade_mask | gfx::k_instance_untraced |
                          gfx::k_instance_shadow_rest;
  REQUIRE(off.tile_flags.size() == lit.tile_flags.size());
  for (u32 t = 0; t < off.tile_flags.size(); ++t) {
    CAPTURE(t);
    CHECK((off.tile_flags[t] & policy_bits) == 0u);
    CHECK((lit.tile_flags[t] & policy_bits) == far_stand_policy(FarStandLight::Untraced));
  }
  // The same scene drawn: the ids, word for word.
  REQUIRE(off.view.frame.ids.size() == lit.view.frame.ids.size());
  u32 id_differences = 0;
  for (u32 w = 0; w < off.view.frame.ids.size(); ++w)
    id_differences += off.view.frame.ids[w] != lit.view.frame.ids[w] ? 1u : 0u;
  CHECK(id_differences == 0);
  CHECK(off.view.far_pixels > 200);
  CHECK(off.view.far_in_held == 0);
  // The ground: lifted where a far tree's traced shadow was, never darkened. The terrain is the
  // load's one other prefix instance; a far tile's own pixels and the tail's are left out.
  REQUIRE(off.prefix == lit.prefix);
  u32 ground = 0;
  u32 dark_off = 0;
  u32 dark_lit = 0;
  u32 lifted = 0;
  u32 darkened = 0;
  // Near ground: terrain pixels whose triangle lies over a held tile, which the tail draws; a far
  // tile's shadow there is the row's case, a far stand darkening the ring. The premise first: the
  // picture has such ground (the ids are both arms', so `off`'s marks serve both).
  REQUIRE(off.near_pixel.size() == u64{k_w} * k_h);
  u32 near_ground = 0;
  for (u32 px = 0; px < k_w * k_h; ++px)
    near_ground += off.near_pixel[px] != 0 && terrain_pixel(off, px) ? 1u : 0u;
  REQUIRE_MESSAGE(near_ground > 0, "premise: no terrain triangle over the held tiles is in view");
  u32 dark_off_near = 0;
  u32 lifted_near = 0;
  u32 darkened_near = 0;
  for (u32 px = 0; px < k_w * k_h; ++px) {
    if (!terrain_pixel(off, px)) continue;
    ++ground;
    const u8 a = off.view.frame.color[u64{px} * 4];
    const u8 b = lit.view.frame.color[u64{px} * 4];
    dark_off += a == 0 ? 1u : 0u;
    dark_lit += b == 0 ? 1u : 0u;
    lifted += a == 0 && b != 0 ? 1u : 0u;
    darkened += a != 0 && b == 0 ? 1u : 0u;
    if (off.near_pixel[px] == 0) continue;
    dark_off_near += a == 0 ? 1u : 0u;
    lifted_near += a == 0 && b != 0 ? 1u : 0u;
    darkened_near += a != 0 && b == 0 ? 1u : 0u;
  }
  MESSAGE("ground pixels " << ground << ": shadowed " << dark_off << " under off, " << dark_lit
                           << " under untraced; lifted " << lifted << ", darkened " << darkened
                           << "; over the held tiles " << near_ground << ", shadowed under off "
                           << dark_off_near << ", lifted " << lifted_near << ", darkened "
                           << darkened_near);
  CHECK(ground > 1000);
  CHECK(lifted > 0);      // a far tree's traced shadow was there under off
  CHECK(darkened == 0);   // and taking casters away never adds a shadow
  CHECK(dark_lit < dark_off);
  CHECK(darkened_near == 0);
  // The premise of the near claim: some shadow on the ring's ground under off (a far tree's or a
  // held tile's own). Without it the scatter put no shadow there, and the claim cannot be read.
  REQUIRE_MESSAGE(dark_off_near > 0, "premise: no shadow on the held tiles' ground under off");
  CHECK(lifted_near > 0);  // a far tile's shadow on the ring's ground under off, gone untraced
}

TEST_CASE("far forest: under stand_light=untraced the ray path's camera rays still meet the tiles") {
  // R110's contract for an untraced instance, held for the far tiles (R412): on the ray path the
  // structures are the picture, and `k_cluster_records_untraced_drawn` keeps the tiles' drawn
  // entries in the chain, so the ids are the `off` arm's word for word and the far trees are there.
  if (!generator_present()) {
    MESSAGE("no authored generator in this build");
    return;
  }
  shadow_fixture::Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const test::TempDir tmp("renderer_far_stand_rt");
  REQUIRE(tmp.ok());
  REQUIRE(prepare(tmp));
  const std::pair<i32, i32> centre[] = {{-1, -1}, {0, -1}, {-1, 0}, {0, 0}};
  const StandView off = draw_stand(gpu.device, tmp, "off", RasterMode::RayTrace, centre);
  if (!off.available) {
    MESSAGE("the ray path is unavailable here: " << off.why);
    return;
  }
  const StandView lit = draw_stand(gpu.device, tmp, "untraced", RasterMode::RayTrace, centre);
  REQUIRE(lit.available);
  // This arm's own tiles are untraced, as the hardware case checks of its arm.
  const u32 policy_bits = gfx::k_instance_cascade_mask | gfx::k_instance_untraced |
                          gfx::k_instance_shadow_rest;
  REQUIRE(off.tile_flags.size() == lit.tile_flags.size());
  for (u32 t = 0; t < lit.tile_flags.size(); ++t) {
    CAPTURE(t);
    CHECK((off.tile_flags[t] & policy_bits) == 0u);
    CHECK((lit.tile_flags[t] & policy_bits) == far_stand_policy(FarStandLight::Untraced));
  }
  MESSAGE("ray path far pixels: " << off.view.far_pixels << " under off, " << lit.view.far_pixels
                                  << " under untraced");
  CHECK(lit.view.far_pixels > 200);
  CHECK(lit.view.far_pixels == off.view.far_pixels);
  CHECK(lit.view.far_in_held == 0);
  REQUIRE(off.view.frame.ids.size() == lit.view.frame.ids.size());
  u32 id_differences = 0;
  for (u32 w = 0; w < off.view.frame.ids.size(); ++w)
    id_differences += off.view.frame.ids[w] != lit.view.frame.ids[w] ? 1u : 0u;
  CHECK(id_differences == 0);
}

#endif

using namespace engine::renderer::far_blocks;

namespace {

// R538's pictures: far_forest_blocks.h's scene with its stand-ins on, a tile and two stand-ins past
// one instance left out for its class and past two, from above and beside its three blocks.
constexpr u32 k_omitted_w = 320;
constexpr u32 k_omitted_h = 180;

Camera omitted_camera() {
  Camera camera;
  camera.position = WorldPos{28.0, 45.0, -60.0};
  camera.target = WorldPos{28.0, 2.0, 14.0};
  return camera;
}

// The settings under which what is drawn of an instance in view can be counted on the CPU: every
// stated error is acceptable, so the cut of each mesh is its roots, and nothing but the frustum
// takes a cluster out.
RenderSettings counted_settings() {
  RenderSettings settings;
  settings.raster = RasterMode::Hardware;
  settings.shadows = ShadowMode::Off;
  settings.occlusion = false;
  settings.cone = false;
  settings.lod_px = 1.0e6f;
  return settings;
}

// A far tile or a stand-in as the load recorded it. Where it stands and what it draws come from the
// record's mesh and placement, never through the index the cases are about.
struct FarRecord {
  u64 key = 0;
  u32 instance = 0;
  u32 mesh = 0;
  u32 roots = 0;
  gfx::InstanceDesc placed{};
};

bool is_root(const SceneData& data, u32 cluster) {
  return data.lod.lod[cluster].parent_error >= geometry::k_lod_terminal_error;
}

FarRecord far_record(const SceneData& data, u64 key, u32 instance, const SceneInstance& stands) {
  FarRecord out;
  out.key = key;
  out.instance = instance;
  out.mesh = stands.mesh;
  REQUIRE(out.mesh < data.parts.size());
  REQUIRE(out.mesh < data.mesh_fit.size());
  const geometry::ClusterMeshPart& part = data.parts[out.mesh];
  for (u32 c = part.first_cluster; c < part.first_cluster + part.cluster_count; ++c)
    out.roots += is_root(data, c) ? 1u : 0u;
  place_scene_instance(out.placed, stands, data.mesh_fit[out.mesh]);
  return out;
}

// Whether the centre of every root of `far` is inside `camera`'s frustum, so that no root of it can
// be culled.
bool roots_in_view(const SceneData& data, const FarRecord& far, const Camera& camera) {
  const auto from_eye = [&camera](f64 x, f64 y, f64 z) {
    return Vec3{static_cast<f32>(x - camera.position.x), static_cast<f32>(y - camera.position.y),
                static_cast<f32>(z - camera.position.z)};
  };
  const Vec3 ahead = normalize(from_eye(camera.target.x, camera.target.y, camera.target.z));
  const Vec3 right = normalize(cross(ahead, Vec3::unit_y()));
  const Vec3 above = cross(right, ahead);
  const f32 half_h = std::tan(0.5f * camera.fov_y);
  const f32 half_w = half_h * static_cast<f32>(k_omitted_w) / static_cast<f32>(k_omitted_h);
  const geometry::ClusterMeshPart& part = data.parts[far.mesh];
  for (u32 c = part.first_cluster; c < part.first_cluster + part.cluster_count; ++c) {
    if (!is_root(data, c)) continue;
    const Vec3 m = data.lod.mesh.clusters[c].center;
    const auto along = [&m](const Vec4& row) {
      return static_cast<f64>(row.x * m.x + row.y * m.y + row.z * m.z + row.w);
    };
    const Vec3i& cell = far.placed.cell;
    const Vec3 p = from_eye(static_cast<f64>(cell.x) * k_world_cell_m + along(far.placed.rows[0]),
                            static_cast<f64>(cell.y) * k_world_cell_m + along(far.placed.rows[1]),
                            static_cast<f64>(cell.z) * k_world_cell_m + along(far.placed.rows[2]));
    const f32 depth = dot(p, ahead);
    if (depth <= camera.znear || std::fabs(dot(p, right)) >= half_w * depth ||
        std::fabs(dot(p, above)) >= half_h * depth) {
      return false;
    }
  }
  return true;
}

// What the pictures rest on, each by name, and the far records: the tile's, then the stand-ins'.
void require_omitted_scene(const SceneData& data, u32 omitted, Vector<FarRecord>& far) {
  far.clear();
  REQUIRE_MESSAGE(left_out_of(data) == omitted, "the classified instances were left out");
  REQUIRE_MESSAGE(data.authored.kept_actors == omitted, "and stood in the prefix");
  REQUIRE_MESSAGE(data.far_forest.tiles.size() == 1u, "one far tile");
  REQUIRE_MESSAGE(data.far_forest.stand_ins.size() == 2u, "and two stand-ins");
  REQUIRE_MESSAGE(data.far_forest.stand_in_tiles.size() == 2u, "on two world tiles");
  const FarForestTile& tile = data.far_forest.tiles[0];
  REQUIRE_MESSAGE(data.far_forest.stand_in_tiles[0].key == tile.key, "the first the far tile's");
  far.push_back(far_record(data, tile.key, tile.instance, far_tile_placement(tile, true)));
  for (const FarStandInTile& run : data.far_forest.stand_in_tiles) {
    REQUIRE_MESSAGE(run.count == 1u, "a stand-in each");
    const FarStandIn& stand = data.far_forest.stand_ins[run.first];
    far.push_back(far_record(data, run.key, stand.instance, far_stand_in_placement(stand, true)));
  }
  for (const FarRecord& f : far) {
    CAPTURE(f.mesh);
    REQUIRE_MESSAGE(f.roots > 0u, "each has roots to count");
    REQUIRE_MESSAGE(roots_in_view(data, f, omitted_camera()), "and every one of them is in view");
  }
}

struct OmittedView {
  CapturedFrame frame;
  u32 drawn = 0;  // the frame's visible pairs
};

void draw_omitted(SceneRenderer& renderer, OmittedView& out) {
  std::string error;
  FrameDesc frame;
  frame.camera = omitted_camera();
  CaptureChannels channels;
  channels.color = false;
  channels.ids = true;
  REQUIRE_MESSAGE(renderer.capture(frame, channels, out.frame, &error), error);
  REQUIRE(out.frame.ids.size() == k_omitted_w * k_omitted_h * k_id_words);
  out.drawn = renderer.stats().visible_pairs();
}

// Hands over a tail that holds the world tiles `keys`, one block's instance on each, far behind the
// eye: the frame draws nothing of the tail, so what its count loses is what the hand-off took out.
void hold_tiles(SceneRenderer& renderer, std::span<const u64> keys) {
  Vector<SceneInstance> tail;
  Vector<DynamicBlock> blocks;
  for (const u64 key : keys) {
    DynamicBlock block;
    block.key = key;
    block.first = tail.size();
    block.count = 1;
    blocks.push_back(block);
    SceneInstance behind;
    behind.origin = WorldPos{28.0, 0.0, -400.0 - 10.0 * static_cast<f64>(block.first)};
    tail.push_back(behind);
  }
  std::string error;
  REQUIRE_MESSAGE(renderer.set_dynamic_instances(
                      std::span<const SceneInstance>(tail.data(), tail.size()),
                      std::span<const DynamicBlock>(blocks.data(), blocks.size()), &error),
                  error);
}

// The pixels of the instance `far` names, and those of them that show a cluster of another mesh.
struct FarPixels {
  u32 own = 0;
  u32 foreign = 0;
};
FarPixels pixels_of(const SceneData& data, const FarRecord& far, const CapturedFrame& frame) {
  const geometry::ClusterMeshPart& part = data.parts[far.mesh];
  FarPixels out;
  for (u32 px = 0; px < k_omitted_w * k_omitted_h; ++px) {
    if (frame.ids[px * k_id_words] != far.instance) continue;
    const u32 cluster = frame.ids[px * k_id_words + 1];
    const bool mine =
        cluster >= part.first_cluster && cluster - part.first_cluster < part.cluster_count;
    out.own += mine ? 1u : 0u;
    out.foreign += mine ? 0u : 1u;
  }
  return out;
}

}  // namespace

// The device case's premises, with no device: what it counts is there and in its view.
TEST_CASE("far forest: past an omitted instance every far root stands in the counted view") {
  if (!authored_generator_present()) {
    MESSAGE("no authored generator in this build");
    return;
  }
  const test::TempDir tmp("renderer_far_omitted_view");
  REQUIRE(tmp.ok());
  write_omitted_blocks(tmp);
  const ScopedSetting setting("renderer.far_forest.unfit_as_ring_form", "true");
  for (const u32 omitted : {1u, 2u}) {
    CAPTURE(omitted);
    SceneData data;
    load_omitted_scene(tmp, omitted, data);
    Vector<FarRecord> far;
    require_omitted_scene(data, omitted, far);
    REQUIRE(far.size() == 3u);
    MESSAGE("roots: " << far[0].roots << " of the far tile, " << far[1].roots << " and "
                      << far[2].roots << " of the stand-ins");
    ResolvedSettings resolved;
    resolve_settings(counted_settings(), gfx::DeviceFeatures{}, &data, resolved);
    CHECK(resolved.settings.lod_px == counted_settings().lod_px);
    CHECK_FALSE(resolved.occlusion);
    CHECK_FALSE(resolved.settings.cone);
  }
}

// R538 on a card: with an index one off for each instance left out, `GpuScene::place_instances`
// refuses the hand-off whole, the far tile and the stand-ins stay drawn under the ring's own
// blocks, and the count of the frame does not fall.
TEST_CASE("far forest: past an omitted instance a hand-off takes its far instances off the frame") {
  if (!authored_generator_present()) {
    MESSAGE("no authored generator in this build");
    return;
  }
  shadow_fixture::Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const test::TempDir tmp("renderer_far_omitted_gpu");
  REQUIRE(tmp.ok());
  write_omitted_blocks(tmp);
  const ScopedSetting setting("renderer.far_forest.unfit_as_ring_form", "true");
  for (const u32 omitted : {1u, 2u}) {
    CAPTURE(omitted);
    std::string error;
    SceneData data;
    load_omitted_scene(tmp, omitted, data);
    ResolvedSettings resolved;
    resolve_settings(counted_settings(), gpu.device.features(), &data, resolved);
    const RenderAvailability availability = check_availability(resolved, gpu.device.features());
    if (availability != RenderAvailability::Ok) {
      const std::string why = unavailable_reason(availability, gpu.device);
      MESSAGE("the hardware raster path is unavailable here: " << why);
      return;
    }
    Vector<FarRecord> far;
    require_omitted_scene(data, omitted, far);
    REQUIRE(far.size() == 3u);
    GpuScene scene;
    REQUIRE_MESSAGE(scene.create(gpu.device, data, resolved, &error), error);
    SceneRenderer renderer;
    SceneRenderer::Desc rdesc;
    rdesc.width = k_omitted_w;
    rdesc.height = k_omitted_h;
    REQUIRE_MESSAGE(renderer.create(gpu.device, scene, resolved, rdesc, &error), error);
    REQUIRE_MESSAGE(renderer.far_forest().active(), "the renderer holds the far forest");

    // Nothing held: each far instance is in the picture, as clusters of its own mesh alone.
    OmittedView open;
    draw_omitted(renderer, open);
    for (const FarRecord& f : far) {
      CAPTURE(f.instance);
      const FarPixels seen = pixels_of(data, f, open.frame);
      CHECK(seen.own > 0u);
      CHECK(seen.foreign == 0u);
    }
    const u32 on_first = far[0].roots + far[1].roots;  // the far tile and the stand-in on its tile
    const u32 on_both = on_first + far[2].roots;
    REQUIRE_MESSAGE(open.drawn >= on_both, "the frame counts every far root it draws");

    // The ring takes the first world tile: its far tile and its stand-in go, the other stays.
    const u64 keys[] = {far[0].key, far[2].key};
    REQUIRE_MESSAGE(keys[0] != keys[1], "the second stand-in is on a tile of its own");
    hold_tiles(renderer, std::span<const u64>(keys, 1));
    REQUIRE_MESSAGE(renderer.far_forest().drawn_count() == 0u, "the scene took the hand-off");
    REQUIRE_MESSAGE(!renderer.far_forest().stand_ins_drawn(0), "with the tile's stand-in");
    REQUIRE_MESSAGE(renderer.far_forest().stand_ins_drawn(1), "and left the other tile's");
    OmittedView one;
    draw_omitted(renderer, one);
    CHECK(one.drawn + on_first == open.drawn);
    CHECK(pixels_of(data, far[0], one.frame).own == 0u);
    CHECK(pixels_of(data, far[1], one.frame).own == 0u);
    CHECK(pixels_of(data, far[2], one.frame).own > 0u);

    // And the second as well.
    hold_tiles(renderer, std::span<const u64>(keys, 2));
    REQUIRE_MESSAGE(!renderer.far_forest().stand_ins_drawn(1), "the scene took the second too");
    OmittedView both;
    draw_omitted(renderer, both);
    CHECK(both.drawn + on_both == open.drawn);
    for (const FarRecord& f : far) {
      CAPTURE(f.instance);
      const FarPixels seen = pixels_of(data, f, both.frame);
      CHECK(seen.own + seen.foreign == 0u);
    }

    // The ring leaves: the picture is the first one's, word for word.
    hold_tiles(renderer, std::span<const u64>());
    REQUIRE_MESSAGE(renderer.far_forest().drawn_count() == 1u, "the scene took the way back");
    OmittedView back;
    draw_omitted(renderer, back);
    CHECK(back.drawn == open.drawn);
    u32 differing = 0;
    for (u32 w = 0; w < open.frame.ids.size(); ++w)
      differing += back.frame.ids[w] != open.frame.ids[w] ? 1u : 0u;
    CHECK(differing == 0u);
    // Said last, so a log that holds it is of a case that ran whole and did not leave early.
    MESSAGE("a hand-off past " << omitted << " left out: " << open.drawn << " pairs drawn, "
                               << one.drawn << " with one tile held, " << both.drawn
                               << " with both, " << back.drawn << " given back");
    renderer.destroy();
    scene.destroy();
  }
}

#if ENGINE_RENDERER_TESTS_FLORA

namespace {

constexpr u32 k_leaning_tiles = 3;

// Three spruces, each on a world tile of its own and its foot a metre higher than the one before,
// behind `omitted` instances left out for their class.
bool write_leaning_scene(const test::TempDir& tmp, u32 omitted) {
  std::string text = R"({"format":"engine.scene.v1","name":"far-omitted-lean",)"
                     R"("terrain":{"size":17,"extent":40,"seed":3,"dune_height":0.0},)"
                     R"("meshes":[{"name":"spruce","path":"spruce.flora.json"},)"
                     R"({"name":"classified","path":"classified.clusters"}],"instances":[)";
  for (u32 i = 0; i < omitted; ++i)
    text += R"({"mesh":1,"translation":[-20,0,)" + std::to_string(20 * i) + "]},";
  text += R"({"mesh":0,"translation":[10,1,10]},{"mesh":0,"translation":[40,2,10]},)"
          R"({"mesh":0,"translation":[70,3,10]}],)"
          R"("world":{"tile_size":32,"rings":[{"radius":1.5},{"radius":4},{"radius":9}]}})";
  return write_text(tmp.file("scene.json"), text);
}

// Force 12, as tail_budget_tests.cpp's: 34.8 m/s.
f32 storm_strength() { return static_cast<f32>(34.8 / k_flora_wind_mean_m_s); }

// What a far tile of one tree leans by at `strength`, metres a metre: its mesh's posed curve, held.
f32 lean_wanted(const SceneData& data, const FarForestTile& tile, f32 strength) {
  const u32 mesh = data.far_forest.mix[tile.mix_begin].mesh;
  const std::span<const f32> curve(data.lean_curve.data() + mesh * k_flora_lean_curve_points,
                                   k_flora_lean_curve_points);
  return std::min(flora_lean_on_curve(curve, strength), k_flora_lean_most);
}

// What the case rests on, each by name: `omitted` left out, and three far tiles of one swaying tree
// whose lean in the storm is past the dead band.
void require_leaning_scene(const SceneData& data, u32 omitted) {
  REQUIRE_MESSAGE(left_out_of(data) == omitted, "the classified instances were left out");
  REQUIRE_MESSAGE(data.authored.kept_actors == omitted, "and stood in the prefix");
  const FarForestData& far = data.far_forest;
  REQUIRE_MESSAGE(far.tiles.size() == k_leaning_tiles, "a far tile a tree");
  for (u32 t = 0; t < k_leaning_tiles; ++t) {
    CAPTURE(t);
    const FarForestTile& tile = far.tiles[t];
    REQUIRE_MESSAGE(tile.mix_count == 1u, "of one mesh");
    REQUIRE(tile.mix_begin < far.mix.size());
    const FarTileMix& share = far.mix[tile.mix_begin];
    REQUIRE_MESSAGE(share.weight == 1.0f, "which has the whole of its lean");
    REQUIRE(share.mesh < far.mesh_lean.size());
    REQUIRE_MESSAGE(far.mesh_lean[share.mesh] > 0.0f, "the tree sways");
    REQUIRE((share.mesh + 1) * k_flora_lean_curve_points <= data.lean_curve.size());
    REQUIRE_MESSAGE(tile.foot_y == static_cast<f32>(t + 1), "its foot is its own");
    REQUIRE_MESSAGE(tile.foot_spread == 0.0f, "and holds its lean by no slope");
    REQUIRE_MESSAGE(lean_wanted(data, tile, storm_strength()) > k_flora_lean_dead,
                    "the storm is past the dead band");
  }
}

}  // namespace

// The lean's premises, with no device.
TEST_CASE("far forest: past an omitted instance the far tiles have a lean to take") {
  if (!authored_generator_present()) {
    MESSAGE("no authored generator in this build");
    return;
  }
  const test::TempDir tmp("renderer_far_omitted_lean");
  REQUIRE(tmp.ok());
  REQUIRE(prepare(tmp));
  write_omitted_blocks(tmp);
  for (const u32 omitted : {1u, 2u}) {
    CAPTURE(omitted);
    REQUIRE(write_leaning_scene(tmp, omitted));
    std::string error;
    SceneDesc desc;
    SceneData data;
    REQUIRE_MESSAGE(load(tmp, tmp.file("ddc"), true, 2, desc, data, error), error);
    require_leaning_scene(data, omitted);
    MESSAGE("a far tile leans " << lean_wanted(data, data.far_forest.tiles[0], storm_strength())
                                << " m a metre at force 12");
    ResolvedSettings resolved;
    resolve_settings(counted_settings(), gfx::DeviceFeatures{}, &data, resolved);
    CHECK(resolved.flora_motion);
  }
}

// R538's other reader on a card: the lean writes the record a far tile's index names and asks
// nothing of it, so an index one off for each instance left out leans a neighbour about the wrong
// foot, leaves the first tile standing and says nothing.
TEST_CASE("far forest: past an omitted instance a storm leans each far tile's own record") {
  if (!authored_generator_present()) {
    MESSAGE("no authored generator in this build");
    return;
  }
  shadow_fixture::Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const test::TempDir tmp("renderer_far_omitted_storm");
  REQUIRE(tmp.ok());
  REQUIRE(prepare(tmp));
  write_omitted_blocks(tmp);
  for (const u32 omitted : {1u, 2u}) {
    CAPTURE(omitted);
    REQUIRE(write_leaning_scene(tmp, omitted));
    std::string error;
    SceneDesc desc;
    SceneData data;
    REQUIRE_MESSAGE(load(tmp, tmp.file("ddc"), true, 2, desc, data, error), error);
    ResolvedSettings resolved;
    resolve_settings(counted_settings(), gpu.device.features(), &data, resolved);
    const RenderAvailability availability = check_availability(resolved, gpu.device.features());
    if (availability != RenderAvailability::Ok) {
      const std::string why = unavailable_reason(availability, gpu.device);
      MESSAGE("the hardware raster path is unavailable here: " << why);
      return;
    }
    require_leaning_scene(data, omitted);
    REQUIRE_MESSAGE(resolved.flora_motion, "the trees sway");
    GpuScene scene;
    REQUIRE_MESSAGE(scene.create(gpu.device, data, resolved, &error), error);
    REQUIRE_MESSAGE(scene.flora_tail(), "and the scene poses a tail's");
    Vector<gfx::InstanceDesc> rest;
    for (u32 i = 0; i < data.instances.size(); ++i) {
      REQUIRE(scene.instance_record(i) != nullptr);
      rest.push_back(*scene.instance_record(i));
    }
    // Which far tile each record draws, by its mesh, which is the tile's own: never by the index.
    Vector<u32> tile_of(rest.size(), k_leaning_tiles);
    u32 drawing = 0;
    for (u32 i = 0; i < rest.size(); ++i) {
      for (u32 t = 0; t < k_leaning_tiles; ++t) {
        if (rest[i].mesh != data.far_forest.tiles[t].mesh) continue;
        tile_of[i] = t;
        ++drawing;
      }
    }
    REQUIRE_MESSAGE(drawing == k_leaning_tiles, "one record draws each far tile");
    REQUIRE_MESSAGE(rest.size() > k_leaning_tiles, "and the ground has one");
    u32 frame = 0;
    const auto blow = [&](f32 strength) {
      FrameFlora wind;
      wind.wind_set = true;
      wind.wind_strength = strength;
      for (u32 f = 0; f < 4; ++f) {
        scene.flora_padding_frame(wind, 0.0, gfx::WindLive{}, 0.0);
        GpuScene::TableUpdate update;
        REQUIRE_MESSAGE(scene.prepare_tables(frame++ % 2, update, &error), error);
      }
    };
    blow(storm_strength());
    CHECK(scene.flora_stats().far_tiles == k_leaning_tiles);
    CHECK(scene.flora_stats().far_writes == k_leaning_tiles);
    f32 most_lean = 0.0f;  // of the leans read back, for the log
    for (u32 i = 0; i < rest.size(); ++i) {
      CAPTURE(i);
      const gfx::InstanceDesc& was = rest[i];
      const gfx::InstanceDesc now = *scene.instance_record(i);
      if (tile_of[i] == k_leaning_tiles) {
        CHECK(std::memcmp(&now, &was, sizeof(was)) == 0);  // the ground's, at rest to the bit
        continue;
      }
      const FarForestTile& tile = data.far_forest.tiles[tile_of[i]];
      const f32 up = was.rows[1].y;
      const f32 x = (now.rows[0].y - was.rows[0].y) / up;
      const f32 z = (now.rows[2].y - was.rows[2].y) / up;
      const f32 want = lean_wanted(data, tile, storm_strength());
      most_lean = std::max(most_lean, std::sqrt(x * x + z * z));
      CHECK(std::sqrt(x * x + z * z) == doctest::Approx(want).epsilon(1e-3));
      // About its own foot: the origin moves back by the lean of the foot's height.
      CHECK(now.rows[0].w - was.rows[0].w == doctest::Approx(-x * up * tile.foot_y).epsilon(1e-3));
      CHECK(now.rows[2].w - was.rows[2].w == doctest::Approx(-z * up * tile.foot_y).epsilon(1e-3));
    }
    blow(0.0f);  // calm: every record's rows are its rest again
    for (u32 i = 0; i < rest.size(); ++i) {
      CAPTURE(i);
      const gfx::InstanceDesc now = *scene.instance_record(i);
      CHECK(std::memcmp(now.rows, rest[i].rows, sizeof(now.rows)) == 0);
    }
    CHECK_MESSAGE(scene.validate_tables(&error), error);
    // Said last, as the hand-off's case says its counts.
    MESSAGE("a storm past " << omitted << " left out: the most a far tile's record leaned is "
                            << most_lean << " m a metre");
    scene.destroy();
  }
}

#endif
