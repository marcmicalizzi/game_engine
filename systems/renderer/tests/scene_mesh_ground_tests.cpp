// A mesh a scene marks as its ground (T410; renderer.md, "A mesh that is ground"; schema
// `Mesh.ground`). The scene files and the glTF meshes are written at test time, with a flat terrain
// and a tree of this test's own, so every case runs in every configuration and none opens a
// device: what stands on the ground stands on the higher of the marked meshes and the terrain; an
// absolute instance is checked against the highest surface at or under a metre over it, so one
// under a deck is not buried; a mesh modelled in a terrain's hole is the ground there; a tree is
// seated on the mesh below the deck over it; a mesh is ground as it is drawn, with its fit, its
// scale and, from a container, its finest level; and what cannot be ground is refused by name, a
// mesh with a content class before its file is opened.
#include <core/math/world.h>
#include <domain/geometry/cluster_file.h>
#include <domain/mesh_ground/mesh_ground.h>
#include <domain/scene_gen/exclusion.h>
#include <domain/scene_gen/scene_gen.h>
#include <domain/scene_gen/seat.h>
#include <foundation/content_class/content_class.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/terrain.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <fstream>
#include <string>
#include <utility>

using namespace engine;
using namespace engine::renderer;

namespace {

bool write_text(const std::string& path, const std::string& text) {
  std::ofstream f(path, std::ios::binary);
  f << text;
  return f.good();
}

// A flat terrain at the entry's dune height.
struct Plane {
  f32 level = 0.0f;
};
f32 plane_height(const void* state, f32, f32) noexcept {
  return static_cast<const Plane*>(state)->level;
}
void plane_destroy(void* state) noexcept { delete static_cast<Plane*>(state); }
constexpr scene_gen::GroundOps k_plane_ops{.destroy = &plane_destroy, .height = &plane_height};
bool plane_make(const scene::Terrain& entry, const scene_gen::Context&,
                scene_gen::GroundProvider& out, std::string*) {
  out = scene_gen::GroundProvider(&k_plane_ops, new Plane{entry.dune_height});
  return true;
}
constexpr scene_gen::GroundProviderDesc k_plane{.name = "mesh-ground-test-plane",
                                                .make = &plane_make};
const scene_gen::Registrar k_plane_registrar{k_plane};

// The same tilted, a metre and a half up a metre along x and a tenth along z: a height that is not
// a whole number of anything, and a bank steep enough to lower a tree whose rim reads down it.
f32 bank_height(const void* state, f32 x, f32 z) noexcept {
  return static_cast<const Plane*>(state)->level + 1.5f * x + 0.1f * z;
}
constexpr scene_gen::GroundOps k_bank_ops{.destroy = &plane_destroy, .height = &bank_height};
bool bank_make(const scene::Terrain& entry, const scene_gen::Context&,
               scene_gen::GroundProvider& out, std::string*) {
  out = scene_gen::GroundProvider(&k_bank_ops, new Plane{entry.dune_height});
  return true;
}
constexpr scene_gen::GroundProviderDesc k_bank{.name = "mesh-ground-test-bank", .make = &bank_make};
const scene_gen::Registrar k_bank_registrar{k_bank};

// The terrain at 3 m, its holes given (empty: none).
std::string terrain(const std::string& holes = std::string(),
                    const std::string& provider = "mesh-ground-test-plane") {
  return R"(,"terrain":{"size":17,"extent":20,"dune_height":3,)" +
         (holes.empty() ? std::string() : "\"holes\":[" + holes + "],") + R"("provider":")" +
         provider + "\"}";
}

// Triangles written as a glTF, every normal up.
struct Shape {
  Vector<Vec3> positions;
  Vector<u32> indices;
};
void quad(Shape& s, f32 x0, f32 z0, f32 x1, f32 z1, f32 y) {
  const u32 base = s.positions.size();
  s.positions.push_back(Vec3{x0, y, z0});
  s.positions.push_back(Vec3{x0, y, z1});
  s.positions.push_back(Vec3{x1, y, z1});
  s.positions.push_back(Vec3{x1, y, z0});
  for (const u32 i : {0u, 1u, 2u, 0u, 2u, 3u})
    s.indices.push_back(base + i);
}
// A square of `n` by `n` quads a quarter of a metre wide, climbing a quarter of a metre a metre.
Shape ramp(u32 n) {
  Shape s;
  for (u32 j = 0; j <= n; ++j) {
    for (u32 i = 0; i <= n; ++i) {
      const f32 x = 0.25f * static_cast<f32>(i);
      s.positions.push_back(Vec3{x, 0.25f * x, 0.25f * static_cast<f32>(j)});
    }
  }
  for (u32 j = 0; j < n; ++j) {
    for (u32 i = 0; i < n; ++i) {
      const u32 a = j * (n + 1) + i;
      const u32 b = a + n + 1;
      for (const u32 k : {a, b, b + 1, a, b + 1, a + 1})
        s.indices.push_back(k);
    }
  }
  return s;
}

void put(std::string& out, const void* data, usize size) {
  out.append(static_cast<const char*>(data), size);
}
std::string vec(Vec3 v) {
  return "[" + std::to_string(v.x) + "," + std::to_string(v.y) + "," + std::to_string(v.z) + "]";
}

// `name`.gltf and `name`.bin. `morph`: one target, whose deltas are the normals, a metre up.
// `image`: a file it names as an image, empty for none.
void write_gltf(const test::TempDir& tmp, const std::string& name, const Shape& shape,
                bool morph = false, const std::string& image = std::string()) {
  std::string bin;
  Vec3 lo{1e30f, 1e30f, 1e30f};
  Vec3 hi{-1e30f, -1e30f, -1e30f};
  for (const Vec3 p : shape.positions) {
    const f32 xyz[3] = {p.x, p.y, p.z};
    put(bin, xyz, sizeof(xyz));
    lo = Vec3{std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
    hi = Vec3{std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
  }
  for (u32 v = 0; v < shape.positions.size(); ++v) {
    const f32 up[3] = {0.0f, 1.0f, 0.0f};
    put(bin, up, sizeof(up));
  }
  for (const u32 i : shape.indices)
    put(bin, &i, sizeof(i));
  const std::string vertices = std::to_string(shape.positions.size());
  const std::string span = std::to_string(shape.positions.size() * 12);
  const std::string json =
      R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],)"
      R"("meshes":[{"primitives":[{"attributes":{"POSITION":0,"NORMAL":1},"indices":2)" +
      std::string(morph ? R"(,"targets":[{"POSITION":1}])" : "") + "}]" +
      std::string(morph ? R"(,"weights":[0])" : "") + "}]," +
      R"("accessors":[{"bufferView":0,"componentType":5126,"count":)" + vertices +
      R"(,"type":"VEC3","min":)" + vec(lo) + R"(,"max":)" + vec(hi) +
      R"(},{"bufferView":1,"componentType":5126,"count":)" + vertices +
      R"(,"type":"VEC3","min":[0,1,0],"max":[0,1,0]},)" +
      R"({"bufferView":2,"componentType":5125,"count":)" + std::to_string(shape.indices.size()) +
      R"(,"type":"SCALAR"}],"bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":)" + span +
      R"(},{"buffer":0,"byteOffset":)" + span + R"(,"byteLength":)" + span +
      R"(},{"buffer":0,"byteOffset":)" + std::to_string(shape.positions.size() * 24) +
      R"(,"byteLength":)" + std::to_string(shape.indices.size() * 4) +
      R"(}],"buffers":[{"uri":")" + name + R"(.bin","byteLength":)" + std::to_string(bin.size()) +
      "}]" + (image.empty() ? std::string() : R"(,"images":[{"uri":")" + image + "\"}]") + "}";
  REQUIRE(write_text(tmp.file(name + ".bin"), bin));
  REQUIRE(write_text(tmp.file(name + ".gltf"), json));
}

// A flat square of half-width `r` at height 0, written as `name`.
void write_flat(const test::TempDir& tmp, const std::string& name, f32 r) {
  Shape s;
  quad(s, -r, -r, r, r, 0.0f);
  write_gltf(tmp, name, s);
}

bool read(const test::TempDir& tmp, const std::string& meshes, const std::string& rest,
          SceneDesc& desc, std::string& error) {
  const std::string path = tmp.file("scene.json");
  REQUIRE(write_text(path, R"({"format":"engine.scene.v1","name":"ground","meshes":[)" + meshes +
                               "]" + rest + "}"));
  error.clear();
  return read_scene_file(path, desc, error);
}

// The marker is never opened by a read, so no file of its own is written.
constexpr const char* k_marker = R"({"name":"marker","path":"marker.glb"})";

f64 near_m(f64 y) { return static_cast<f64>(scene_gen::nearest_mm(y)) / 1000.0; }

}  // namespace

TEST_CASE("mesh ground: what stands on the ground stands on the higher of a mesh and the terrain") {
  const test::TempDir tmp("renderer_mesh_ground");
  REQUIRE(tmp.ok());
  write_flat(tmp, "street", 10.0f);
  REQUIRE(scene_gen::GeneratorRegistry::global().find_ground("mesh-ground-test-plane") != nullptr);
  // The street a metre over the terrain at x 0 and two metres under it at x 100.
  const std::string placed =
      R"(,"instances":[{"mesh":0,"translation":[0,4,0]},{"mesh":0,"translation":[100,1,0]},)"
      R"({"mesh":1,"translation":[1,0.5,1],"ground":true},)"
      R"({"mesh":1,"translation":[100,0,0],"ground":true},)"
      R"({"mesh":1,"translation":[50,0.25,0],"ground":true}],)"
      R"("scatters":[{"mesh":1,"name":"on","radius_max":3,"count":40,"seed":7,"y":0.25},)"
      R"({"mesh":1,"name":"off","center":[50,0,0],"radius_max":3,"count":40,"seed":7}],)"
      R"("fires":[{"name":"f","position":[2,0.5,2],"ground":true}],)"
      R"("lamps":[{"name":"l","position":[3,5,3],"color":[1,1,1],"ground":true},)"
      R"({"name":"m","position":[50,5,0],"color":[1,1,1],"ground":true}])";
  const std::string rest = placed + terrain();
  const std::string marker = std::string(",") + k_marker;
  SceneDesc desc;
  std::string error;
  REQUIRE_MESSAGE(read(tmp, R"({"name":"street","path":"street.gltf","ground":true})" + marker,
                       rest, desc, error),
                  error);
  const TerrainSampler sampler(desc.terrain);
  REQUIRE(sampler.ok());
  REQUIRE(sampler.height(0.0f, 0.0f) == 3.0f);
  REQUIRE(desc.instances.size() >= 85u);
  CHECK(desc.mesh_info[0].ground);
  CHECK_FALSE(desc.mesh_info[1].ground);
  CHECK(desc.marked_ground.triangles() == 4u);
  CHECK(desc.instances[0].origin.y == 4.0);  // the ground itself is not moved
  CHECK(desc.instances[1].origin.y == 1.0);
  CHECK(near_m(desc.instances[2].origin.y) == doctest::Approx(4.5));
  CHECK(desc.instances[3].origin.y == 3.0);  // the terrain is over the street here
  CHECK(desc.instances[4].origin.y == 3.25);
  for (u32 k = 0; k < 40; ++k) {
    CAPTURE(k);
    CHECK(near_m(desc.instances[5 + k].origin.y) == doctest::Approx(4.25));
    CHECK(desc.instances[45 + k].origin.y == 3.0);
  }
  REQUIRE(desc.fires.size() == 1u);
  REQUIRE(desc.lamps.size() == 2u);
  CHECK(near_m(desc.fires[0].position.y) == doctest::Approx(4.5));
  CHECK(near_m(desc.lamps[0].position.y) == doctest::Approx(9.0));
  CHECK(desc.lamps[1].position.y == 8.0);

  // The same file with no mark: every one on the terrain, and no ground kept.
  SceneDesc plain;
  REQUIRE_MESSAGE(
      read(tmp, R"({"name":"street","path":"street.gltf"})" + marker, rest, plain, error), error);
  CHECK(plain.marked_ground.empty());
  REQUIRE(plain.instances.size() == desc.instances.size());
  CHECK(plain.instances[2].origin.y == 3.5);
  CHECK(plain.instances[5].origin.y == 3.25);
  CHECK(plain.fires[0].position.y == 3.5);
  CHECK(plain.lamps[0].position.y == 8.0);

  // On a bank, where the terrain holds a thing up in the marked scene its height is the unmarked
  // scene's to the bit: the instances and the scatter 50 m and more from the first street, the
  // second street far under the bank there, and the second lamp.
  const std::string bank = placed + terrain(std::string(), "mesh-ground-test-bank");
  SceneDesc sloped;
  REQUIRE_MESSAGE(read(tmp, R"({"name":"street","path":"street.gltf","ground":true})" + marker,
                       bank, sloped, error),
                  error);
  SceneDesc sloped_plain;
  REQUIRE_MESSAGE(
      read(tmp, R"({"name":"street","path":"street.gltf"})" + marker, bank, sloped_plain, error),
      error);
  REQUIRE(sloped.marked_ground.triangles() == 4u);
  REQUIRE(sloped.instances.size() == sloped_plain.instances.size());
  REQUIRE(sloped.instances[3].origin.y > 100.0);
  REQUIRE(sloped.instances[45].origin.y != sloped.instances[46].origin.y);
  CHECK(sloped.instances[3].origin.y == sloped_plain.instances[3].origin.y);
  CHECK(sloped.instances[4].origin.y == sloped_plain.instances[4].origin.y);
  for (u32 k = 0; k < 40; ++k) {
    CAPTURE(k);
    CHECK(sloped.instances[45 + k].origin.y == sloped_plain.instances[45 + k].origin.y);
  }
  CHECK(sloped.lamps[1].position.y == sloped_plain.lamps[1].position.y);
}

TEST_CASE("mesh ground: an absolute instance is checked against the surface under it") {
  const test::TempDir tmp("renderer_mesh_ground_off");
  REQUIRE(tmp.ok());
  write_flat(tmp, "street", 20.0f);
  write_flat(tmp, "deck", 10.0f);
  const auto meshes = [](bool marked) {
    const std::string mark = marked ? R"(,"ground":true)" : "";
    return R"({"name":"street","path":"street.gltf")" + mark +
           R"(},{"name":"deck","path":"deck.gltf")" + mark + "}," + k_marker;
  };
  // A street at 0 and a deck at 6 m over its middle. 2 under the deck and 3 on it stand on their
  // surfaces; 4 floats three metres over the street; 5 is four metres under the street, beside the
  // deck; 6 is over nothing.
  const std::string rest =
      R"(,"instances":[{"mesh":0},{"mesh":1,"translation":[0,6,0]},)"
      R"({"mesh":2,"translation":[0,0.5,0]},{"mesh":2,"translation":[1,6.25,0]},)"
      R"({"mesh":2,"translation":[2,3,0]},{"mesh":2,"translation":[15,-4,0]},)"
      R"({"mesh":2,"translation":[50,9,0]}])";
  SceneDesc desc;
  std::string error;
  REQUIRE_MESSAGE(read(tmp, meshes(true), rest, desc, error), error);
  CHECK(desc.marked_ground.triangles() == 4u);
  CHECK(desc.instances_floating == 1u);
  CHECK(desc.floating_first == 4u);
  CHECK(desc.floating_max_m == doctest::Approx(3.0));
  CHECK(desc.instances_buried == 1u);
  CHECK(desc.buried_first == 5u);
  CHECK(desc.buried_max_m == doctest::Approx(4.0));
  // Unmarked and with no terrain there is no ground to be off.
  SceneDesc plain;
  REQUIRE_MESSAGE(read(tmp, meshes(false), rest, plain, error), error);
  CHECK(plain.instances_floating == 0u);
  CHECK(plain.instances_buried == 0u);
  // Under a terrain at 3 m: the street's own instance is found on the street, 3 m under the
  // terrain, where the terrain alone calls it buried. The last stands on the terrain, and is
  // measured against it and not against the street three and a half metres down.
  const std::string sunk = R"(,"instances":[{"mesh":0},{"mesh":2,"translation":[0,0.5,0]},)"
                           R"({"mesh":2,"translation":[1,3.5,0]}])" +
                           terrain();
  SceneDesc both;
  REQUIRE_MESSAGE(read(tmp, meshes(true), sunk, both, error), error);
  CHECK(both.instances_buried == 0u);
  CHECK(both.instances_floating == 0u);
  SceneDesc alone;
  REQUIRE_MESSAGE(read(tmp, meshes(false), sunk, alone, error), error);
  CHECK(alone.instances_buried == 2u);
}

TEST_CASE("mesh ground: a mesh in a hole of the terrain is the ground there") {
  const test::TempDir tmp("renderer_mesh_ground_hole");
  REQUIRE(tmp.ok());
  write_flat(tmp, "cellar", 2.0f);
  const std::string rest =
      R"(,"instances":[{"mesh":0,"translation":[0,1,0]},)"
      R"({"mesh":1,"translation":[0,0,0],"ground":true},)"
      R"({"mesh":1,"translation":[3,0,0],"ground":true}])";
  const std::string meshes =
      std::string(R"({"name":"cellar","path":"cellar.gltf","ground":true},)") + k_marker;
  SceneDesc desc;
  std::string error;
  REQUIRE_MESSAGE(
      read(tmp, meshes, rest + terrain(R"({"name":"cellar","radius_m":4})"), desc, error), error);
  REQUIRE(desc.terrain.exclusion.hole_count() == 1u);
  CHECK(near_m(desc.instances[1].origin.y) == doctest::Approx(1.0));
  CHECK(desc.instances[2].origin.y == 3.0);  // in the hole and off the mesh: as it was
  // With no hole the terrain covers the cellar.
  SceneDesc covered;
  REQUIRE_MESSAGE(read(tmp, meshes, rest + terrain(), covered, error), error);
  CHECK(covered.instances[1].origin.y == 3.0);

  // Seating leaves the hole out where nothing is modelled in it. On the bank, whose lower side is
  // the hole's: a tree 0.3 m outside, its rim of 0.4 m past the edge, where the bank would be 0.6 m
  // down and lower it, and on what is left of its rim is under half a metre down and does not; one
  // in the hole beside the cellar, which nothing seats; and one in the cellar.
  SceneDesc bank;
  REQUIRE_MESSAGE(read(tmp, meshes,
                       R"(,"instances":[{"mesh":0,"translation":[0,1,0]}])" +
                           terrain(R"({"name":"cellar","radius_m":4})", "mesh-ground-test-bank"),
                       bank, error),
                  error);
  const TerrainSampler sampler(bank.terrain);
  REQUIRE(sampler.ok());
  REQUIRE(near_m(static_cast<f64>(sampler.height(4.3f, 0.0f))) == doctest::Approx(9.45));
  Vector<SourceMesh> sources(2);
  sources[1].seat = geometry::ClusterFileSeat{0.4f, 0.02f, -0.55f};
  Vector<SceneInstance> trees;
  for (const WorldPos at :
       {WorldPos{4.3, 9.45, 0.0}, WorldPos{3.0, 7.5, 0.0}, WorldPos{0.0, 1.0, 0.0}}) {
    SceneInstance tree{1, Transform3::identity()};
    tree.origin = at;
    tree.grounded = true;
    trees.push_back(tree);
  }
  const Vector<SceneInstance> before = trees;
  const auto seat = [&](Vector<SceneInstance>& of, const mesh_ground::MeshGround* marked) {
    SceneLoadReport report;
    seat_scene_instances(bank.terrain, {of.data(), of.size()}, {sources.data(), sources.size()},
                         {bank.mesh_info.data(), bank.mesh_info.size()}, report, nullptr, marked);
    return report;
  };
  Vector<SceneInstance> on_terrain = before;
  const SceneLoadReport unmarked = seat(on_terrain, nullptr);
  REQUIRE(unmarked.seated == 1u);  // the one outside the hole
  REQUIRE(unmarked.lowered == 0u);
  const SceneLoadReport marked = seat(trees, &bank.marked_ground);
  CHECK(marked.seated == 2u);  // and the one in the cellar
  CHECK(marked.lowered == 0u);
  for (u32 i = 0; i < 3; ++i) {
    CAPTURE(i);
    CHECK(trees[i].origin == before[i].origin);
  }
  // With no hole the bank goes on under the rim, and the tree outside is lowered: the fixture
  // would tell.
  bank.terrain.exclusion = scene_gen::Exclusion{};
  Vector<SceneInstance> no_hole;
  no_hole.push_back(before[0]);
  CHECK(seat(no_hole, &bank.marked_ground).lowered == 1u);
}

TEST_CASE("mesh ground: a mesh is ground as it is drawn with its fit and its instance's scale") {
  const test::TempDir tmp("renderer_mesh_ground_fit");
  REQUIRE(tmp.ok());
  // A step: a base two metres wide at y 7 and half of it a metre higher. Fitted to 5 m tall with
  // its bottom centre at the origin it is five times the size, its base at 0 and its top at 5.
  Shape step;
  quad(step, -1.0f, -1.0f, 1.0f, 1.0f, 7.0f);
  quad(step, 0.0f, -1.0f, 1.0f, 1.0f, 8.0f);
  write_gltf(tmp, "step", step);
  // Twice as wide along x: the top is x 0 to 10, the base alone x -10 to 0.
  const std::string rest =
      R"(,"instances":[{"mesh":0,"translation":[0,10,0],"scale":[2,1,1]},)"
      R"({"mesh":1,"translation":[8,0,0],"ground":true},)"
      R"({"mesh":1,"translation":[-8,0,0],"ground":true}])";
  const std::string meshes =
      std::string(R"({"name":"step","path":"step.gltf","ground":true,"fit":{"height":5}},)") +
      k_marker;
  SceneDesc desc;
  std::string error;
  REQUIRE_MESSAGE(read(tmp, meshes, rest, desc, error), error);
  CHECK(near_m(desc.instances[1].origin.y) == doctest::Approx(15.0));
  CHECK(near_m(desc.instances[2].origin.y) == doctest::Approx(10.0));
}

TEST_CASE("mesh ground: a container's ground is its finest level") {
  const test::TempDir tmp("renderer_mesh_ground_clusters");
  REQUIRE(tmp.ok());
  const Shape shape = ramp(48);
  write_gltf(tmp, "ramp", shape);
  std::string error;
  {
    SceneDesc one;
    one.meshes.push_back(tmp.file("ramp.gltf"));
    one.cache = false;
    SceneData made;
    REQUIRE_MESSAGE(load_scene(one, made, error), error);
    geometry::ClusterFileData file;
    file.mesh = std::move(made.lod);
    u32 finest = 0;
    u32 all = 0;
    for (u32 c = 0; c < file.mesh.mesh.clusters.size(); ++c) {
      const u32 triangles = file.mesh.mesh.clusters[c].triangle_count;
      all += triangles;
      if (file.mesh.lod[c].level == 0) finest += triangles;
    }
    REQUIRE(finest == shape.indices.size() / 3);
    REQUIRE(all > finest);  // else no coarser level is there to be left out
    REQUIRE_MESSAGE(geometry::write_cluster_file(tmp.file("ramp.clusters"), file, &error), error);
  }
  for (const char* file : {"ramp.gltf", "ramp.clusters"}) {
    CAPTURE(file);
    SceneDesc desc;
    REQUIRE_MESSAGE(read(tmp,
                         std::string(R"({"name":"ramp","ground":true,"path":")") + file + "\"}," +
                             k_marker,
                         R"(,"instances":[{"mesh":0},{"mesh":1,"translation":[6,0,3],)"
                         R"("ground":true}])",
                         desc, error),
                    error);
    CHECK(desc.marked_ground.triangles() == shape.indices.size() / 3);
    CHECK(near_m(desc.instances[1].origin.y) == doctest::Approx(1.5));
  }
}

TEST_CASE("mesh ground: a file that places nothing has its marked mesh at the origin as ground") {
  const test::TempDir tmp("renderer_mesh_ground_unplaced");
  REQUIRE(tmp.ok());
  write_flat(tmp, "street", 10.0f);
  SceneDesc desc;
  std::string error;
  REQUIRE_MESSAGE(
      read(tmp, R"({"name":"street","path":"street.gltf","ground":true})", "", desc, error),
      error);
  REQUIRE(desc.instances.size() == 1u);
  f64 y = -1.0;
  REQUIRE(desc.marked_ground.height(5000, 5000, y));
  CHECK(y == 0.0);
}

TEST_CASE("mesh ground: what cannot be ground is refused by the mesh's name") {
  const test::TempDir tmp("renderer_mesh_ground_refused");
  REQUIRE(tmp.ok());
  write_flat(tmp, "street", 10.0f);
  Shape bend;
  quad(bend, -1.0f, -1.0f, 1.0f, 1.0f, 0.0f);
  write_gltf(tmp, "bend", bend, true);
  const std::string street = R"({"name":"street","path":"street.gltf","ground":true})";
  const auto placed = [](const char* instances) {
    return R"(,"instances":[)" + std::string(instances) + "]";
  };
  struct Refusal {
    std::string meshes;
    std::string rest;
    const char* says;
    const char* names;
  };
  const Refusal refusals[] = {
      // Nothing marked, and no terrain: as it always was.
      {k_marker, placed(R"({"mesh":0,"ground":true})"),
       "instance 0 stands on a terrain the scene has not", ""},
      // The ground cannot stand on itself.
      {street, placed(R"({"mesh":0,"ground":true})"),
       "instance 0 stands on a terrain the scene has not", ""},
      {street + "," + k_marker,
       placed(R"({"mesh":0},{"mesh":1,"translation":[500,0,0],"ground":true})"),
       "no mesh marked as ground is under it", "instance 1"},
      {street + "," + k_marker,
       placed(R"({"mesh":0})") + R"(,"scatters":[{"mesh":1,"center":[500,0,0],"count":3}])",
       "no mesh marked as ground is under it", "scatter 0"},
      {R"({"name":"hill","path":"hill.mesh-ground-test.json","ground":true})",
       placed(R"({"mesh":0})"), "a generator makes it", "\"hill\""},
      {R"({"name":"gone","path":"gone.gltf","ground":true})", placed(R"({"mesh":0})"),
       "marked as ground", "\"gone\""},
      {R"({"name":"bend","path":"bend.gltf","ground":true})", placed(R"({"mesh":0})"), "it bends",
       "\"bend\""},
      // Three pieces of one ground, the third 400 km from the others: past the 131,072 m a ground
      // reaches from its middle.
      {street + R"(,{"name":"far","path":"street.gltf","ground":true})",
       placed(R"({"mesh":0},{"mesh":0,"translation":[20,0,0]},)"
              R"({"mesh":1,"translation":[400000,0,0]})"),
       "marked as ground", "\"far\""},
  };
  for (const Refusal& r : refusals) {
    CAPTURE(r.meshes);
    CAPTURE(r.rest);
    SceneDesc desc;
    std::string error;
    CHECK_FALSE(read(tmp, r.meshes, r.rest, desc, error));
    CAPTURE(error);
    CHECK(error.find(r.says) != std::string::npos);
    CHECK(error.find(r.names) != std::string::npos);
  }
}

TEST_CASE("mesh ground: a marked mesh with a content class is refused before its file is opened") {
  const test::TempDir tmp("renderer_mesh_ground_classes");
  REQUIRE(tmp.ok());
  const char* const why = "only a mesh with no content class can be ground";
  const auto refused = [&](const std::string& mesh, const std::string& rest, const char* name) {
    CAPTURE(mesh);
    SceneDesc desc;
    std::string error;
    CHECK_FALSE(read(tmp, mesh, rest, desc, error));
    CAPTURE(error);
    CHECK(error.find(why) != std::string::npos);
    CHECK(error.find(name) != std::string::npos);
    CHECK(error.find("marked as ground") != std::string::npos);
    CHECK(desc.marked_ground.empty());
  };
  const std::string once = R"(,"instances":[{"mesh":0}])";
  const std::string raised =
      R"(,"instances":[{"mesh":0},{"mesh":0,"translation":[20,0,0],)"
      R"("content_classes":{"levels":{"violence":"mild"}}}])";

  // A sidecar's class, a sidecar that cannot be read, and a raise. None of the three glTF files
  // exists: opened, each would be refused as a file that cannot be read.
  REQUIRE(write_text(tmp.file("masked.provenance.json"),
                     R"({"content_classes":{"violence":"mild"}})"));
  refused(R"({"name":"masked","path":"masked.gltf","ground":true})", once, "\"masked\"");
  REQUIRE(write_text(tmp.file("garbled.provenance.json"), R"({"content_classes":[1,2]})"));
  refused(R"({"name":"garbled","path":"garbled.gltf","ground":true})", once, "\"garbled\"");
  refused(R"({"name":"raised","path":"raised.gltf","ground":true})", raised, "\"raised\"");

  // A container's own section 54, with no sidecar beside it.
  std::string error;
  {
    SceneDesc grid;
    grid.meshes.push_back("");
    grid.heightfield_grid = 9;
    grid.cache = false;
    SceneData made;
    REQUIRE_MESSAGE(load_scene(grid, made, error), error);
    geometry::ClusterFileData file;
    file.mesh = std::move(made.lod);
    content_class::Categories categories;
    content_class::ContentClasses classes;
    const auto violence = categories.find("violence");
    REQUIRE(violence >= 0);
    classes.levels[static_cast<u32>(violence)] = 1;
    content_class::encode_classes(categories, classes, nullptr, file.content_classes);
    REQUIRE_FALSE(file.content_classes.empty());
    REQUIRE_MESSAGE(geometry::write_cluster_file(tmp.file("held.clusters"), file, &error), error);
  }
  refused(R"({"name":"held","path":"held.clusters","ground":true})", once, "\"held\"");

  // A mesh with no class is ground as before, with a sidecar that declares none beside it and a
  // raised instance of another mesh in the scene; and a classified mesh that is not marked is read
  // past, its file as absent as it was.
  write_flat(tmp, "street", 10.0f);
  REQUIRE(write_text(tmp.file("street.provenance.json"), R"({"stage":"mesh"})"));
  SceneDesc desc;
  REQUIRE_MESSAGE(
      read(tmp,
           R"({"name":"street","path":"street.gltf","ground":true},)"
           R"({"name":"masked","path":"masked.gltf"})",
           R"(,"instances":[{"mesh":0,"translation":[0,2,0]},{"mesh":1,"translation":[1,0,1],)"
           R"("ground":true,"content_classes":{"levels":{"violence":"mild"}}}])",
           desc, error),
      error);
  CHECK(desc.marked_ground.triangles() == 2u);
  CHECK(near_m(desc.instances[1].origin.y) == doctest::Approx(2.0));
}

TEST_CASE("mesh ground: a marked mesh whose only class is an image's is refused by name") {
  const test::TempDir tmp("renderer_mesh_ground_image_class");
  REQUIRE(tmp.ok());
  std::string error;
  Shape flat;
  quad(flat, -10.0f, -10.0f, 10.0f, 10.0f, 0.0f);
  write_gltf(tmp, "street", flat, false, "paint.png");
  {
    SceneDesc grid;
    grid.meshes.push_back("");
    grid.heightfield_grid = 9;
    grid.cache = false;
    SceneData made;
    REQUIRE_MESSAGE(load_scene(grid, made, error), error);
    geometry::ClusterFileData file;
    file.mesh = std::move(made.lod);
    file.image_paths.push_back("paint.png");
    REQUIRE_MESSAGE(geometry::write_cluster_file(tmp.file("yard.clusters"), file, &error), error);
  }
  const std::string once = R"(,"instances":[{"mesh":0}])";
  const std::string street = R"({"name":"street","path":"street.gltf","ground":true})";
  const std::string yard = R"({"name":"yard","path":"yard.clusters","ground":true})";
  // Each is ground while nothing beside the image declares a class. No read here opens the image,
  // so none is written.
  for (const std::string& mesh : {street, yard}) {
    CAPTURE(mesh);
    SceneDesc desc;
    REQUIRE_MESSAGE(read(tmp, mesh, once, desc, error), error);
    CHECK_FALSE(desc.marked_ground.empty());
  }
  // A class, and then a sidecar that cannot be read.
  for (const char* sidecar :
       {R"({"content_classes":{"violence":"mild"}})", R"({"content_classes":[1,2]})"}) {
    CAPTURE(sidecar);
    REQUIRE(write_text(tmp.file("paint.provenance.json"), sidecar));
    for (const std::string& mesh : {street, yard}) {
      CAPTURE(mesh);
      SceneDesc desc;
      CHECK_FALSE(read(tmp, mesh, once, desc, error));
      CAPTURE(error);
      const std::string name = mesh == street ? "\"street\"" : "\"yard\"";
      CHECK(error.find(name + ", marked as ground") != std::string::npos);
      CHECK(error.find("its image \"paint.png\" declares a content class") != std::string::npos);
      CHECK(error.find("only a mesh with no content class can be ground") != std::string::npos);
      CHECK(desc.marked_ground.empty());
    }
  }
}

TEST_CASE("mesh ground: a tree is seated on the marked mesh and not on the deck over it") {
  const test::TempDir tmp("renderer_mesh_ground_seat");
  REQUIRE(tmp.ok());
  // A street with a metre's step down at x 0, and a deck six metres over its far half.
  Shape street;
  quad(street, -10.0f, -10.0f, 0.0f, 40.0f, 0.0f);
  quad(street, 0.0f, -10.0f, 10.0f, 40.0f, -1.0f);
  write_gltf(tmp, "street", street);
  Shape deck;
  quad(deck, -10.0f, 20.0f, 10.0f, 40.0f, 6.0f);
  write_gltf(tmp, "deck", deck);
  // The tree: a small mesh whose container records a rim of 0.4 m and a skirt 0.55 m deep.
  std::string error;
  {
    SceneDesc grid;
    grid.meshes.push_back("");
    grid.heightfield_grid = 9;
    grid.cache = false;
    SceneData made;
    REQUIRE_MESSAGE(load_scene(grid, made, error), error);
    geometry::ClusterFileData file;
    file.mesh = std::move(made.lod);
    file.seat = geometry::ClusterFileSeat{0.4f, 0.02f, -0.55f};
    REQUIRE_MESSAGE(geometry::write_cluster_file(tmp.file("tree.clusters"), file, &error), error);
  }
  // 2: its rim over the step's edge. 3: clear of it. 4: its rim past the street's end, where there
  // is no ground at all.
  SceneDesc desc;
  REQUIRE_MESSAGE(
      read(tmp,
           R"({"name":"street","path":"street.gltf","ground":true},)"
           R"({"name":"deck","path":"deck.gltf","ground":true},)"
           R"({"name":"tree","path":"tree.clusters"})",
           R"(,"instances":[{"mesh":0},{"mesh":1},)"
           R"({"mesh":2,"translation":[-0.2,0,0],"ground":true},)"
           R"({"mesh":2,"translation":[-5,0,0],"ground":true},)"
           R"({"mesh":2,"translation":[-9.9,0,0],"ground":true}])",
           desc, error),
      error);
  SceneData data;
  desc.cache = false;
  desc.ddc = tmp.file("ddc");
  REQUIRE_MESSAGE(load_scene(desc, data, error), error);
  REQUIRE(data.sources.size() >= 3u);
  REQUIRE(data.sources[2].seat.radius_m == 0.4f);
  CHECK(data.load.seated == 3u);
  CHECK(data.load.lowered == 1u);

  // The rule on instances of this test's own: the three, and one under the deck at the step, which
  // a file's `ground: true` would have stood on the deck.
  Vector<SceneInstance> trees;
  for (u32 i = 2; i < 5; ++i)
    trees.push_back(desc.instances[i]);
  trees.push_back(desc.instances[2]);
  trees[3].origin = WorldPos{-0.2, 0.0, 30.0};
  const Vector<SceneInstance> before = trees;
  SceneLoadReport report;
  seat_scene_instances(desc.terrain, {trees.data(), trees.size()},
                       {data.sources.data(), data.sources.size()},
                       {desc.mesh_info.data(), desc.mesh_info.size()}, report, nullptr,
                       &desc.marked_ground);
  CHECK(report.seated == 4u);
  CHECK(report.lowered == 2u);
  const i64 at_the_step = -1000 + 550 - scene_gen::k_seat_margin_mm;
  CHECK(scene_gen::nearest_mm(trees[0].origin.y) == at_the_step);
  CHECK(trees[1].origin == before[1].origin);
  CHECK(trees[2].origin == before[2].origin);
  CHECK(scene_gen::nearest_mm(trees[3].origin.y) == at_the_step);
  // With neither a terrain nor a marked mesh nothing is seated.
  Vector<SceneInstance> unseated = before;
  SceneLoadReport none;
  seat_scene_instances(desc.terrain, {unseated.data(), unseated.size()},
                       {data.sources.data(), data.sources.size()},
                       {desc.mesh_info.data(), desc.mesh_info.size()}, none);
  CHECK(none.seated == 0u);
  CHECK(unseated[0].origin == before[0].origin);
}
