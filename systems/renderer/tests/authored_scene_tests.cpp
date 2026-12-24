// A streamed world's own instances (renderer.md, "Authored instances per tile"; authored.md): the
// reader hands the file's rigid instances to the `authored` generator with a distance form of each
// mesh per ring, keeps what deforms or reaches farther than a tile in the prefix, and every tile
// the generator answers in the innermost ring is the whole read's instances on it, field for field.
// And the pair accounting's sentence. No device: everything here is the load and the CPU's
// placement.
//
// Compiled with the flora capability (the trees) and the authored one (the generator), as a host
// links them; without either there is nothing to stream and the cases are not compiled.
#include <core/json/json.h>
#include <core/schema/json_reflect.h>
#include <domain/scene_gen/scene_gen.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <fstream>
#include <schemas/scene.h>
#include <string>

using namespace engine;
using namespace engine::renderer;

#if ENGINE_RENDERER_TESTS_FLORA

namespace {

bool write_text(const std::string& path, const std::string& text) {
  std::ofstream f(path, std::ios::binary);
  f << text;
  return f.good();
}

// A small broadleaf with its card levels and a small spruce with none, so a debug build solves both
// in a moment; sixty of each scattered over 160 m, a giant oak that reaches past a tile, and an oak
// with an animation block.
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

std::string scene_text(bool world) {
  std::string text =
      R"({"format":"engine.scene.v1","name":"authored-test",)"
      R"("terrain":{"size":65,"extent":256,"seed":7,"dune_height":0.2,"dune_wavelength":40,)"
      R"("generator":"Waves"},)"
      R"("meshes":[{"name":"oak","path":"oak.flora.json"},{"name":"spruce","path":"spruce.flora.json"}],)"
      R"("instances":[{"mesh":0,"translation":[3,0,4],"ground":true,)"
      // W206: the first oak collides by a declared box, which a streamed read carries to its tile.
      R"("collision":{"shape":"Box","half_extents":[0.5,4,0.5],"center":[0,4,0]},)"
      // R261: and is tinted, which its placement carries in every ring.
      R"("tint":[1,0.5,0.25]},)"
      R"({"mesh":0,"name":"giant","translation":[40,0,-30],"ground":true,"scale":[6,6,6]},)"
      R"({"mesh":0,"name":"walker","translation":[-20,0,10],"ground":true,"animation":{}}],)"
      R"("scatters":[{"mesh":0,"center":[0,0,0],"radius_min":5,"radius_max":80,"count":60,"seed":11,)"
      R"("scale_min":0.8,"scale_max":1.2},)"
      R"({"mesh":1,"center":[0,0,0],"radius_min":5,"radius_max":80,"count":60,"seed":12}])";
  if (world) {
    text += R"(,"world":{"tile_size":32,"rings":[{"radius":1.5},{"radius":4},{"radius":9}]})";
  }
  return text + "}";
}

struct Loaded {
  SceneDesc desc;
  SceneData data;
};

bool load(const test::TempDir& tmp, bool world, Loaded& out, std::string& error) {
  const std::string path = tmp.file(world ? "streamed.json" : "whole.json");
  if (!write_text(path, scene_text(world))) return false;
  if (!read_scene_file(path, out.desc, error)) return false;
  out.desc.ddc = tmp.file("ddc");
  out.desc.cache = true;
  return load_scene(out.desc, out.data, error);
}

bool generator_present() {
  return scene_gen::GeneratorRegistry::global().find_placement("authored") != nullptr;
}

}  // namespace

#endif

TEST_CASE("authored scene: the pair accounting names its numbers") {
  PairAccount a;
  a.instances = 16675;
  a.prefix_pairs = 27'000'000;
  a.slot_pairs = 400'000;
  a.tail_floor = 0;
  std::string error;
  CHECK_FALSE(pairs_fit(a, &error));
  CHECK(error.find("16675 loaded instances hold 27000000 pairs") != std::string::npos);
  CHECK(error.find("the terrain rings' slots 400000") != std::string::npos);
  CHECK(error.find("27400000 of the 16777216 the visibility id names") != std::string::npos);
  CHECK(error.find("--world") != std::string::npos);
  a.prefix_pairs = 1'000'000;
  a.tail_floor = 50'000;
  CHECK(pairs_fit(a, &error));
  a.limit = 1'399'999;
  a.named = "the ray tracing chain's geometry indices name over the views";
  CHECK_FALSE(pairs_fit(a, &error));
  CHECK(error.find("one tile of its streamed instances 50000") != std::string::npos);
  CHECK(error.find("of the 1399999 the ray tracing chain's") != std::string::npos);
}

TEST_CASE("pair accounting: settings and layout share prefix slots and reserved tail") {
  SceneData data;
  data.dynamic = true;
  data.pair_count = 1000;
  data.tail_floor_pairs = 129;
  data.parts.resize(3);
  data.parts[0].cluster_count = 100;
  data.parts[1].cluster_count = 600;
  data.parts[2].cluster_count = 300;
  data.instances.resize(3);
  for (u32 i = 0; i != 3; ++i)
    data.instances[i].mesh = i;
  data.instances[1].flags = gfx::k_instance_untraced;
  data.instances[2].flags = gfx::k_instance_static_rt;
  ResolvedSettings layout_settings;
  PairAccount account = account_pairs(data, layout_settings);
  // Four terrain rings, each reserving both active and replacement slots.
  for (const u32 slots : {8u, 16u, 32u, 64u})
    account.slot_pairs += u64{slots} * 2 * 4;
  CHECK(account.slot_pairs == 960);
  CHECK(account.tail_floor == 144);
  CHECK(account.minimum_pairs() == 2104);
  CHECK(account.frame_pairs(false) == 1204);
  // On the ray path the untraced instance's 600 pairs are drawn entries the chain builds and
  // names (R110); the static form's 300 are still built once.
  CHECK(account.frame_pairs(true) == 1804);
  gfx::DeviceFeatures features;
  features.mesh_shader = features.buffer_int64_atomics = true;
  features.acceleration_structure = features.cluster_acceleration_structure = features.ray_query =
      true;
  features.cluster_max_geometry_index = 1203;
  RenderSettings settings;
  settings.shadows = ShadowMode::RayTraced;
  ResolvedSettings resolved;
  resolve_settings(settings, features, &data, resolved, &account);
  CHECK(resolved.casters);  // counting the untraced/static 900 pairs would have disabled them
  CHECK(resolved.pairs.minimum_pairs() == account.minimum_pairs());
  TileLayout layout;
  layout.reset(3, static_cast<u32>(resolved.pairs.fixed_pairs()));
  const TileLayout::Request tile{1, 0, 1, data.tail_floor_pairs, false};
  Vector<SlotWrite> writes;
  TileLayoutChange change;
  std::string error;
  REQUIRE(layout.apply(std::span(&tile, 1), 25, false, 2104, writes, change, &error));
  CHECK(layout.pair_end() == account.minimum_pairs());
  CHECK_FALSE(change.tight);
  features.cluster_max_geometry_index = 1202;
  resolve_settings(settings, features, &data, resolved, &account);
  CHECK_FALSE(resolved.casters);
  CHECK(resolved.shadows);
  CHECK(resolved.caster_index_fallback);
  CHECK(pairs_fit(resolved.pairs, &error));
  // R110: the ray path names the untraced pairs too, so the bound that held the casters on a
  // rasterized picture (1,203) is past them on a traced one; 1,803 holds them again.
  features.cluster_max_geometry_index = 1203;
  settings.raster = RasterMode::RayTrace;
  resolve_settings(settings, features, &data, resolved, &account);
  CHECK(resolved.ray_path);
  CHECK_FALSE(resolved.casters);
  CHECK(resolved.caster_index_fallback);
  features.cluster_max_geometry_index = 1803;
  resolve_settings(settings, features, &data, resolved, &account);
  CHECK(resolved.casters);
  CHECK_FALSE(resolved.caster_index_fallback);
  // An untraced static form is built once on either path: it never counts.
  data.instances[2].flags = gfx::k_instance_static_rt | gfx::k_instance_untraced;
  const PairAccount both = account_pairs(data, layout_settings);
  CHECK(both.untraced_pairs == 900);
  CHECK(both.untraced_static_pairs == 300);
  CHECK(both.static_pairs == 0);
  CHECK(both.minimum_pairs() == 1144);  // the prefix and the tile floor, no rings here
  CHECK(both.frame_pairs(false) == 244);
  CHECK(both.frame_pairs(true) == 844);
  data.instances[2].flags = gfx::k_instance_static_rt;
  settings.raster = RasterMode::Hardware;
  account.limit = account.fixed_pairs();
  CHECK(pairs_fit(account, &error));  // no room for a tile: the consumer withholds it
  --account.limit;
  CHECK_FALSE(pairs_fit(account, &error));  // only the immutable prefix refuses
}

#if ENGINE_RENDERER_TESTS_FLORA

TEST_CASE("authored scene: a streamed world's own instances become the generator's entry") {
  if (!generator_present()) {
    MESSAGE("no authored generator in this build");
    return;
  }
  const test::TempDir tmp("renderer_authored_scene");
  REQUIRE(tmp.ok());
  REQUIRE(write_text(tmp.file("oak.flora.json"), k_oak));
  REQUIRE(write_text(tmp.file("spruce.flora.json"), k_spruce));
  std::string error;
  Loaded whole;
  REQUIRE_MESSAGE(load(tmp, false, whole, error), error);
  Loaded streamed;
  REQUIRE_MESSAGE(load(tmp, true, streamed, error), error);

  // Read whole, nothing moves: every instance is the prefix's, no form, nothing streamed.
  CHECK(whole.desc.authored_count == 123);
  CHECK(whole.data.streamed.empty());
  CHECK(whole.data.authored.streamed == 0);
  CHECK(whole.data.parts.size() == 3);  // the two trees and the terrain
  CHECK(whole.data.instances.size() == 124);
  CHECK_FALSE(whole.data.dynamic);
  // The first oak's declared box (W206): one collider, named by the read's instance and by the
  // loaded one; every other instance collides by its mesh.
  REQUIRE(whole.desc.colliders.size() == 1);
  CHECK(whole.desc.colliders[0].shape == PropShape::box);
  CHECK(whole.desc.colliders[0].half_extents.y == 4.0f);
  CHECK(whole.desc.instances[whole.desc.authored_first].collider == 1);
  REQUIRE(whole.data.colliders.size() == 1);
  REQUIRE(whole.data.instance_colliders.size() > whole.desc.authored_first);
  u32 declared = 0;
  for (const u16 c : whole.data.instance_colliders)
    declared += c != 0 ? 1u : 0u;
  CHECK(declared == 1);
  CHECK(whole.data.instance_colliders[whole.desc.authored_first] == 1);

  // The 32 m tile leaves margin for the three-plane foliage bounds; the sixfold giant still
  // exceeds it. Streamed: the giant and the walker (an animation block) stay in
  // the prefix with the terrain; the rest are the entry's, last among the streamed entries.
  const AuthoredStats& stats = streamed.data.authored;
  CHECK(stats.streamed == 121);
  CHECK(stats.kept_reach == 1);
  CHECK(stats.kept_deformed == 1);
  CHECK(streamed.data.instances.size() == 3);
  CHECK(streamed.data.dynamic);
  REQUIRE(streamed.data.streamed.size() == 1);
  const StreamedPlacements& entry = streamed.data.streamed.back();
  CHECK(entry.generator == "authored");
  u32 bounded_instances = 0;
  for (const StreamedPlacements::TileInstances& bound : entry.tile_instances) {
    CHECK(bound.count > 0);
    bounded_instances += bound.count;
  }
  CHECK(bounded_instances == stats.streamed);
  // The oak has card levels and the spruce a decimated chain: both get smaller forms past the first
  // ring, each placed as its source is and on its source's grid.
  CHECK(stats.forms >= 2);
  REQUIRE(streamed.data.form_source.size() == streamed.data.parts.size());
  u32 forms = 0;
  for (u32 m = 0; m < streamed.data.parts.size(); ++m) {
    const u32 src = streamed.data.form_source[m];
    if (src == m) continue;
    ++forms;
    CAPTURE(m);
    CHECK(streamed.data.parts[m].cluster_count < streamed.data.parts[src].cluster_count);
    CHECK(streamed.data.parts[m].quant_scale == streamed.data.parts[src].quant_scale);
    CHECK(streamed.data.parts[m].quant_origin.y == streamed.data.parts[src].quant_origin.y);
    for (u32 k = 0; k < 4; ++k) {
      const Vec4 a = streamed.data.mesh_fit[m].c[k];
      const Vec4 b = streamed.data.mesh_fit[src].c[k];
      CHECK((a.x == b.x && a.y == b.y && a.z == b.z && a.w == b.w));
    }
  }
  CHECK(forms == stats.forms);
  // **A form carries only the parts its vertices use** (R95): every form's table is pruned to the
  // parts its motion records name and their ancestors, renumbered with parents first, its
  // structural ids its own, and each part's source id kept for the phase.
  MESSAGE("the forms' motion parts: " << stats.form_parts_before << " before the pruning, "
                                      << stats.form_parts_after << " after");
  CHECK(stats.form_parts_after < stats.form_parts_before);
  for (u32 m = 0; m < streamed.data.parts.size(); ++m) {
    const u32 src = streamed.data.form_source[m];
    const SourceMesh& form = streamed.data.sources[m];
    if (src == m || !form.has_motion()) continue;
    CAPTURE(m);
    const u32 n = form.motion_parts.size();
    MESSAGE("form " << m << ": " << streamed.data.sources[src].motion_parts.size() << " parts -> "
                    << n);
    CHECK(n <= streamed.data.sources[src].motion_parts.size());
    REQUIRE(form.motion_part_ids.size() == n);
    Vector<u8> used(n, u8{0});
    for (const geometry::ClusterFileMotionVertex& v : form.motion_vertices) {
      REQUIRE(v.part < n);
      used[v.part] = 1;
    }
    for (u32 p = 0; p < n; ++p) {
      const geometry::ClusterFileMotionPart& part = form.motion_parts[p];
      const geometry::ClusterFileMotionPart& was =
          streamed.data.sources[src].motion_parts[form.motion_part_ids[p]];
      CHECK((part.pivot.x == was.pivot.x && part.pivot.y == was.pivot.y &&
             part.pivot.z == was.pivot.z && part.length == was.length));
      if (part.parent != geometry::k_motion_no_parent) {
        CHECK(part.parent < p);
        used[part.parent] = 1;
      }
      if (form.structural_parts.size() == n) CHECK(form.structural_parts[p].part == p);
    }
    for (u32 p = 0; p < n; ++p)
      CHECK(used[p] == 1);  // a kept part is named by a vertex or is an ancestor of one
  }
  CHECK(streamed.data.tail_floor_pairs > 0);
  CHECK(streamed.data.tail_floor_pairs <= stats.whole_pairs);

  // Every tile the generator answers in the innermost ring is the whole read's instances on it:
  // the same mesh, the same place in f64, the same turn and scale, in the order of their ids —
  // which are their places in the file's own list, plus one.
  const scene_gen::PlacementGeneratorDesc* g =
      scene_gen::GeneratorRegistry::global().find_placement("authored");
  scene_gen::Context context;
  context.tile_size = 32.0f;
  void* state = nullptr;
  REQUIRE_MESSAGE(g->open(entry.params, context, &state, &error), error);
  scene::AuthoredSet set;
  schema::ReadContext ctx;
  REQUIRE(schema::from_json(set, entry.params, ctx));
  u32 matched = 0;
  u32 boxed = 0;  // placements carrying the first oak's declared box to their tile (W206)
  CHECK(streamed.data.colliders.size() == 1);
  // The first oak's tint (R261): the scene's flag either way, the loaded record's word read whole,
  // and streamed, one entry by its place in the whole read, which its placement's id gives in every
  // ring (scene_order_tests.cpp in systems/world has the key the world's consumer makes of it).
  u32 tinted = 0;
  CHECK(whole.data.tinted);
  CHECK(streamed.data.tinted);
  const u32 code = gfx::pack_instance_tint(Vec3{1.0f, 0.5f, 0.25f});
  CHECK(gfx::instance_tint_code(whole.data.instances[whole.desc.authored_first]) == code);
  CHECK(whole.data.tail_tints.empty());
  REQUIRE(streamed.data.tail_tints.size() == 1);
  CHECK(streamed.data.tail_tints[0].instance == whole.desc.authored_first);
  CHECK(streamed.data.tail_tints[0].tint == code);
  for (const gfx::InstanceDesc& kept : streamed.data.instances)
    CHECK(gfx::instance_tint_code(kept) == 0u);
  const std::span<const InstanceTint> tail(streamed.data.tail_tints.data(),
                                           streamed.data.tail_tints.size());
  for (i32 z = -6; z <= 6; ++z) {
    for (i32 x = -6; x <= 6; ++x) {
      scene_gen::Placements tile;
      context.ring = 0;
      REQUIRE(g->tile(state, scene_gen::TileCoord{x, z}, context, tile, &error));
      for (const scene_gen::Placement& p : tile.instances) {
        REQUIRE(p.id >= 1);
        const SceneInstance& w = whole.desc.instances[whole.desc.authored_first + p.id - 1];
        CHECK(entry.meshes[p.mesh] == w.mesh);
        CHECK(p.position.x == w.origin.x);
        CHECK(p.position.y == w.origin.y);
        CHECK(p.position.z == w.origin.z);
        CHECK(p.rotation.w == w.transform.rotation.w);
        CHECK(p.scale.x == w.transform.scale.x);
        CHECK(p.collider == w.collider);
        boxed += p.collider != 0 ? 1u : 0u;
        const u32 found = instance_tint_of(tail, entry.motion_key_base + p.id - 1);
        CHECK(found == (p.id == 1 ? code : 0u));
        tinted += found != 0 ? 1u : 0u;
        ++matched;
      }
      // Farther rings draw the forms, and the ring past the last the last one's.
      scene_gen::Placements outer;
      context.ring = 2;
      REQUIRE(g->tile(state, scene_gen::TileCoord{x, z}, context, outer, &error));
      REQUIRE(outer.instances.size() == tile.instances.size());
      for (u32 i = 0; i < outer.instances.size(); ++i) {
        const u32 drawn = entry.meshes[outer.instances[i].mesh];
        CHECK(streamed.data.form_source[drawn] == entry.meshes[tile.instances[i].mesh]);
        CHECK(outer.instances[i].id == tile.instances[i].id);
      }
    }
  }
  g->close(state);
  CHECK(matched == 121);
  CHECK(boxed == 1);
  CHECK(tinted == 1);
  u32 set_boxed = 0;
  for (const scene::AuthoredInstance& a : set.instances)
    set_boxed += a.collision == 1 ? 1u : 0u;
  CHECK(set_boxed == 1);

  // A reload names everything the same: the entry's set, byte for byte.
  Loaded again;
  REQUIRE_MESSAGE(load(tmp, true, again, error), error);
  REQUIRE(again.data.streamed.size() == 1);
  CHECK(write_json(again.data.streamed[0].params) == write_json(entry.params));
  CHECK(again.data.parts.size() == streamed.data.parts.size());

  // `--world-instances whole`: the same streamed world keeps its instances in the prefix.
  SceneDesc kept;
  SceneFileOptions options;
  options.world_instances = false;
  REQUIRE(read_scene_file(tmp.file("streamed.json"), options, kept, error));
  kept.ddc = tmp.file("ddc");
  SceneData kept_data;
  REQUIRE_MESSAGE(load_scene(kept, kept_data, error), error);
  CHECK(kept_data.authored.streamed == 0);
  CHECK(kept_data.instances.size() == 124);
  // A scene read whole has no map: the whole read's index is the loaded one.
  CHECK(kept_data.loaded_of_read.empty());
  CHECK(loaded_instance(kept_data, 17) == 17);
  CHECK(loaded_instance(kept_data, 124) == k_not_loaded);
  CHECK(read_instance(kept_data, 17) == 17);
  CHECK(read_instance_count(kept_data) == 124);
}

TEST_CASE(
    "authored scene: an actor the host names is kept in the prefix, and the whole read's index "
    "maps to the loaded one") {
  // renderer.md, "An actor is never streamed" and "The whole read's index" (roadmap W78). The
  // first oak and a scattered spruce are rigid and small, so the file's order streams both; named
  // in `keep`, both stay in the prefix beside the giant, the walker and the terrain, and the map
  // takes every instance of the whole read to its loaded place or to none.
  if (!generator_present()) {
    MESSAGE("no authored generator in this build");
    return;
  }
  const test::TempDir tmp("renderer_authored_keep");
  REQUIRE(tmp.ok());
  REQUIRE(write_text(tmp.file("oak.flora.json"), k_oak));
  REQUIRE(write_text(tmp.file("spruce.flora.json"), k_spruce));
  REQUIRE(write_text(tmp.file("streamed.json"), scene_text(true)));
  std::string error;
  SceneDesc desc;
  REQUIRE_MESSAGE(read_scene_file(tmp.file("streamed.json"), desc, error), error);
  desc.ddc = tmp.file("ddc");
  desc.cache = true;
  const u32 first = desc.authored_first;
  const u32 oak = first + 0;
  const u32 spruce = first + 3 + 60 + 7;  // the spruce scatter's eighth
  REQUIRE(desc.instances[spruce].mesh == 1);
  desc.authored.keep.push_back(spruce);  // in any order
  desc.authored.keep.push_back(oak);
  desc.authored.keep.push_back(9999);  // past the whole read: nothing
  SceneData data;
  REQUIRE_MESSAGE(load_scene(desc, data, error), error);

  const AuthoredStats& stats = data.authored;
  CHECK(stats.kept_actors == 2);
  CHECK(stats.kept_reach == 1);
  CHECK(stats.kept_deformed == 1);
  CHECK(stats.streamed == 119);
  REQUIRE(data.instances.size() == 5);
  REQUIRE(data.loaded_of_read.size() == desc.instances.size());
  CHECK(read_instance_count(data) == desc.instances.size());

  // Every kept instance of the whole read maps to its loaded place and back, in the file's order;
  // every streamed one to none.
  u32 kept = 0;
  u32 previous = 0;
  for (u32 r = 0; r < desc.instances.size(); ++r) {
    const u32 loaded = loaded_instance(data, r);
    if (loaded == k_not_loaded) continue;
    CAPTURE(r);
    REQUIRE(loaded < data.instances.size());
    CHECK(read_instance(data, loaded) == r);
    CHECK(data.instances[loaded].mesh == desc.instances[r].mesh);
    if (kept > 0) CHECK(loaded == previous + 1);
    previous = loaded;
    ++kept;
  }
  CHECK(kept == 5);
  CHECK(loaded_instance(data, oak) == 0);        // first in the file, first in the prefix
  CHECK(loaded_instance(data, first + 1) == 1);  // the giant
  CHECK(loaded_instance(data, first + 2) == 2);  // the walker
  CHECK(loaded_instance(data, spruce) == 3);
  CHECK(loaded_instance(data, first + 4) == k_not_loaded);  // a scattered oak, streamed
  CHECK(loaded_instance(data, 9999) == k_not_loaded);
  CHECK(read_instance(data, 99) == 99);  // past the table: itself
}

#endif

// **An instance's declared body is read, and a box that is not one refused** (W206; `Instance`
// version 5): `None`s share one entry of the scene's table, a box is one of its own, a `Mesh` is
// none declared, and a half extent of zero refuses the read naming the instance. Read only; no
// mesh is loaded.
TEST_CASE("scene file: an instance's collision is read, and a box that is not one refused") {
  const test::TempDir tmp("renderer_instance_collision");
  REQUIRE(tmp.ok());
  const auto scene = [](const char* third) {
    return std::string(R"({"format":"engine.scene.v1","name":"collision-read",)"
                       R"("meshes":[{"name":"a","path":"a.glb"}],"instances":[)"
                       R"({"mesh":0,"translation":[0,0,0],"collision":{"shape":"None"}},)"
                       R"({"mesh":0,"translation":[4,0,0],"collision":{"shape":"None"}},)") +
           third +
           R"(,{"mesh":0,"translation":[12,0,0],"collision":{"shape":"Mesh"}},)"
           R"({"mesh":0,"translation":[16,0,0]}]})";
  };
  const std::string good = tmp.file("good.json");
  {
    std::ofstream f(good, std::ios::binary);
    f << scene(R"({"mesh":0,"translation":[8,0,0],"yaw_deg":30,)"
               R"("collision":{"shape":"Box","half_extents":[2,3,4],"center":[0,3,1]}})");
  }
  SceneDesc desc;
  std::string error;
  REQUIRE_MESSAGE(read_scene_file(good, desc, error), error);
  REQUIRE(desc.instances.size() == 5);
  REQUIRE(desc.colliders.size() == 2);  // one None for both, and the box
  CHECK(desc.colliders[0].shape == PropShape::none);
  CHECK(desc.colliders[1].shape == PropShape::box);
  CHECK(desc.colliders[1].half_extents.z == 4.0f);
  CHECK(desc.colliders[1].center.y == 3.0f);
  CHECK(desc.instances[0].collider == 1);
  CHECK(desc.instances[1].collider == 1);
  CHECK(desc.instances[2].collider == 2);
  CHECK(desc.instances[3].collider == 0);  // `Mesh`: as if none were declared
  CHECK(desc.instances[4].collider == 0);

  const std::string bad = tmp.file("bad.json");
  {
    std::ofstream f(bad, std::ios::binary);
    f << scene(R"({"mesh":0,"translation":[8,0,0],)"
               R"("collision":{"shape":"Box","half_extents":[2,0,4],"center":[0,0,0]}})");
  }
  SceneDesc refused;
  CHECK_FALSE(read_scene_file(bad, refused, error));
  MESSAGE(error);
  CHECK(error.find("instance 2: collision: a box's half_extents must each be above zero") !=
        std::string::npos);
}

// **A box turns, and an instance's body is several boxes** (W220; `PropCollision` version 2). A
// box written as a scene writes one today reads with no turn and as one box (`parts` 1, the
// identity to the bit, so it collides as it did); a yaw and the same turn written as a rotation
// read to the same turn; `more_boxes` puts the body's further boxes in the table after its first,
// which counts them, and the next instance's body follows them. Refused, naming the instance and
// the box: a further box that is not one, `more_boxes` on a `Mesh`, a rotation of zero, and a
// prop that lists more than one box. Read only; no mesh is loaded.
TEST_CASE("scene file: a declared box turns, and an instance's body is several boxes") {
  const test::TempDir tmp("renderer_turned_boxes");
  REQUIRE(tmp.ok());
  const auto write = [&](const char* name, const std::string& instances, const char* props = "") {
    const std::string path = tmp.file(name);
    std::ofstream f(path, std::ios::binary);
    f << R"({"format":"engine.scene.v1","name":"turned-read","meshes":[{"name":"a","path":"a.glb"}],)"
      << props << R"("instances":[)" << instances << "]}";
    return path;
  };
  const std::string good = write(
      "good.json",
      R"({"mesh":0,"translation":[0,0,0],)"
      R"("collision":{"shape":"Box","half_extents":[2,3,4],"center":[0,3,1]}},)"
      R"({"mesh":0,"translation":[40,0,0],)"
      R"("collision":{"shape":"Box","half_extents":[12,6,5],"center":[0,6,0],"yaw_deg":16}},)"
      R"({"mesh":0,"translation":[40,0,40],"collision":{"shape":"Box","half_extents":[12,6,5],)"
      R"("center":[0,6,0],"rotation":[0,0.13917311,0,0.99026807]}},)"
      R"({"mesh":0,"translation":[-40,0,-10],"collision":{"shape":"Box","half_extents":[10,6,4],)"
      R"("center":[10,6,4],"more_boxes":[{"half_extents":[4,6,6],"center":[4,6,14]},)"
      R"({"half_extents":[1,1,1],"center":[0,0,0],"yaw_deg":45}]}},)"
      R"({"mesh":0,"translation":[80,0,0],)"
      R"("collision":{"shape":"Box","half_extents":[1,1,1],"center":[0,1,0]}})");
  SceneDesc desc;
  std::string error;
  REQUIRE_MESSAGE(read_scene_file(good, desc, error), error);
  REQUIRE(desc.instances.size() == 5);
  REQUIRE(desc.colliders.size() == 7);
  // Today's box: no turn, one box.
  CHECK(desc.colliders[0].turn == Quat::identity());
  CHECK(desc.colliders[0].parts == 1);
  CHECK(desc.colliders[0].half_extents == Vec3{2.0f, 3.0f, 4.0f});
  // A yaw and the same turn as a rotation.
  const Quat by_yaw = desc.colliders[1].turn;
  const Quat by_rotation = desc.colliders[2].turn;
  MESSAGE("16 degrees by yaw: (" << by_yaw.x << ", " << by_yaw.y << ", " << by_yaw.z << ", "
                                 << by_yaw.w << ")");
  CHECK(by_yaw.x == 0.0f);
  CHECK(by_yaw.z == 0.0f);
  CHECK(by_yaw.y == doctest::Approx(0.13917311f).epsilon(1e-6));
  CHECK(by_yaw.w == doctest::Approx(0.99026807f).epsilon(1e-6));
  CHECK(std::fabs(by_rotation.y - by_yaw.y) < 1e-6f);
  CHECK(std::fabs(by_rotation.w - by_yaw.w) < 1e-6f);
  CHECK(desc.colliders[1].parts == 1);
  CHECK(desc.colliders[2].parts == 1);
  // The L: three boxes in a run, the first counting them; the next body after them.
  CHECK(desc.instances[0].collider == 1);
  CHECK(desc.instances[1].collider == 2);
  CHECK(desc.instances[2].collider == 3);
  CHECK(desc.instances[3].collider == 4);
  CHECK(desc.instances[4].collider == 7);
  CHECK(desc.colliders[3].parts == 3);
  CHECK(desc.colliders[3].turn == Quat::identity());
  CHECK(desc.colliders[4].parts == 0);
  CHECK(desc.colliders[4].shape == PropShape::box);
  CHECK(desc.colliders[4].center == Vec3{4.0f, 6.0f, 14.0f});
  CHECK(desc.colliders[5].parts == 0);
  CHECK(desc.colliders[5].turn.y == doctest::Approx(0.38268343f).epsilon(1e-6));
  CHECK(desc.colliders[6].parts == 1);

  const struct {
    const char* name;
    std::string instances;
    const char* props;
    const char* says;
  } refused[] = {
      {"bad-more.json",
       R"({"mesh":0,"translation":[0,0,0],"collision":{"shape":"Box","half_extents":[1,1,1],)"
       R"("center":[0,0,0],"more_boxes":[{"half_extents":[1,1,1]},{"half_extents":[1,-1,1]}]}})",
       "", "instance 0: collision: more_boxes 1: a box's half_extents must each be above zero"},
      {"mesh-more.json",
       R"({"mesh":0,"translation":[0,0,0],)"
       R"("collision":{"shape":"Mesh","more_boxes":[{"half_extents":[1,1,1]}]}})",
       "", "instance 0: collision: more_boxes belongs to a Box"},
      {"zero-rotation.json",
       R"({"mesh":0,"translation":[0,0,0],"collision":{"shape":"Box","half_extents":[1,1,1],)"
       R"("rotation":[0,0,0,0]}})",
       "", "instance 0: collision: a box's half_extents must each be above zero, its rotation"},
      {"prop-more.json", R"({"mesh":0,"translation":[0,0,0]})",
       R"("props":[{"name":"crate","mesh":"crate.glb","collision":{"shape":"Box",)"
       R"("half_extents":[1,1,1],"more_boxes":[{"half_extents":[1,1,1]}]}}],)",
       "a prop's body is one box"},
      // W270: a `None` has no box to add to, as a `Mesh` has none.
      {"none-more.json",
       R"({"mesh":0,"translation":[0,0,0]},{"mesh":0,"translation":[4,0,0],)"
       R"("collision":{"shape":"None","more_boxes":[{"half_extents":[1,1,1]}]}})",
       "", "instance 1: collision: more_boxes belongs to a Box"},
  };
  for (const auto& r : refused) {
    CAPTURE(r.name);
    SceneDesc out;
    CHECK_FALSE(read_scene_file(write(r.name, r.instances, r.props), out, error));
    MESSAGE(error);
    CHECK(error.find(r.says) != std::string::npos);
  }
}

// **A rotation too short to say a turn is refused, not read as none** (W270). [0, 1e-7, 0, 1e-7] is
// a quarter turn about +y written a ten-millionth of its length: 1.4e-7 long, under the 1e-6
// (`k_epsilon`) at which `normalize` gives up and answers the identity, so until W270 the box read
// as unturned with no message. Refused for an instance's first box, a further box and a prop's,
// each named. The same turn at [0, 2e-6, 0, 2e-6] is 2.8e-6 long and reads as the quarter turn it
// is: y and w both the square root of a half.
TEST_CASE("scene file: a box's rotation too short to be a turn is refused by name") {
  const test::TempDir tmp("renderer_short_rotation");
  REQUIRE(tmp.ok());
  const auto write = [&](const char* name, const std::string& instances, const char* props = "") {
    const std::string path = tmp.file(name);
    std::ofstream f(path, std::ios::binary);
    f << R"({"format":"engine.scene.v1","name":"short-turn","meshes":[{"name":"a","path":"a.glb"}],)"
      << props << R"("instances":[)" << instances << "]}";
    return path;
  };
  std::string error;
  SceneDesc kept;
  REQUIRE_MESSAGE(
      read_scene_file(write("kept.json",
                            R"({"mesh":0,"translation":[0,0,0],"collision":{"shape":"Box",)"
                            R"("half_extents":[2,1,1],"rotation":[0,2e-6,0,2e-6]}})"),
                      kept, error),
      error);
  REQUIRE(kept.colliders.size() == 1);
  CHECK(kept.colliders[0].turn.x == 0.0f);
  CHECK(kept.colliders[0].turn.y == doctest::Approx(0.70710678).epsilon(1e-6));
  CHECK(kept.colliders[0].turn.z == 0.0f);
  CHECK(kept.colliders[0].turn.w == doctest::Approx(0.70710678).epsilon(1e-6));

  const struct {
    const char* name;
    const char* instances;
    const char* props;
    const char* says;
  } refused[] = {
      {"first-box.json",
       R"({"mesh":0,"translation":[0,0,0]},{"mesh":0,"translation":[4,0,0],"collision":)"
       R"({"shape":"Box","half_extents":[2,1,1],"rotation":[0,1e-7,0,1e-7]}})",
       "", "instance 1: collision: a box's half_extents must each be above zero, its rotation"},
      {"further-box.json",
       R"({"mesh":0,"translation":[0,0,0],"collision":{"shape":"Box","half_extents":[2,1,1],)"
       R"("more_boxes":[{"half_extents":[1,1,1]},)"
       R"({"half_extents":[2,1,1],"rotation":[0,1e-7,0,1e-7]}]}})",
       "",
       "instance 0: collision: more_boxes 1: a box's half_extents must each be above zero, its "
       "rotation"},
      {"prop.json", R"({"mesh":0,"translation":[0,0,0]})",
       R"("props":[{"name":"crate","mesh":"crate.glb","collision":{"shape":"Box",)"
       R"("half_extents":[2,1,1],"rotation":[0,1e-7,0,1e-7]}}],)",
       "props 0 (\"crate\"): collision: a box's half_extents must each be above zero, its "
       "rotation"},
  };
  for (const auto& r : refused) {
    CAPTURE(std::string(r.name));
    SceneDesc out;
    error.clear();
    CHECK_FALSE(read_scene_file(write(r.name, r.instances, r.props), out, error));
    MESSAGE(error);
    CHECK(error.find(r.says) != std::string::npos);
  }
}

// **A body whose run would cross the table's 65,535 boxes is refused whole, by name** (W270): an
// instance names its body in two bytes. A lone box and then a body of 65,534 (a first box and
// 65,533 further) fill the table to its last entry and are read; one box more in the second body
// and its first box would still fit where its last would not, and the read is refused naming the
// instance. Read only: a file of about 1.7 MB each way.
TEST_CASE("scene file: a body whose boxes would cross the table's end is refused") {
  const test::TempDir tmp("renderer_box_table");
  REQUIRE(tmp.ok());
  const auto write = [&](const char* name, u32 further) {
    const std::string path = tmp.file(name);
    std::string text =
        R"({"format":"engine.scene.v1","name":"box-table","meshes":[{"name":"a","path":"a.glb"}],)"
        R"("instances":[{"mesh":0,"translation":[0,0,0],)"
        R"("collision":{"shape":"Box","half_extents":[1,1,1]}},{"mesh":0,"translation":[9,0,0],)"
        R"("collision":{"shape":"Box","half_extents":[1,1,1],"more_boxes":[)";
    for (u32 k = 0; k < further; ++k)
      text += k == 0 ? R"({"half_extents":[1,1,1]})" : R"(,{"half_extents":[1,1,1]})";
    text += "]}}]}";
    std::ofstream f(path, std::ios::binary);
    f << text;
    return path;
  };
  std::string error;
  SceneDesc full;
  REQUIRE_MESSAGE(read_scene_file(write("full.json", 65533), full, error), error);
  CHECK(full.colliders.size() == 65535);
  REQUIRE(full.instances.size() == 2);
  CHECK(full.instances[1].collider == 2);
  CHECK(full.colliders[1].parts == 65534);
  SceneDesc over;
  error.clear();
  CHECK_FALSE(read_scene_file(write("over.json", 65534), over, error));
  MESSAGE(error);
  CHECK(error.find("instances declare more than 65535 boxes (instance 1)") != std::string::npos);
}
