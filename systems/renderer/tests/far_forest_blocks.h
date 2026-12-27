#pragma once

// The far forest's blocks, shared by its tests without a device (far_forest_fit_tests.cpp) and its
// device cases (far_forest_tests.cpp): closed blocks whose coarser levels state the error the case
// chooses, and the streamed scene of them that leaves instances out for their content class (R538).
//
// Three of the scene's blocks are streamed: one that passes at the hand-off, on world tile (0, 0),
// and two that fail there, on (0, 0) and (1, 0), so with `renderer.far_forest.unfit_as_ring_form`
// on the far forest is one tile and two stand-ins. The classified ones come second and, of two,
// last in the file. No capability is needed but the `authored` generator, which every streamed load
// goes through.

#include <core/containers/vector.h>
#include <core/math/math.h>
#include <domain/geometry/cluster_file.h>
#include <domain/geometry/cluster_lod.h>
#include <domain/scene_gen/scene_gen.h>
#include <foundation/content_class/content_class.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/admission.h>
#include <systems/renderer/scene.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <cmath>
#include <fstream>
#include <span>
#include <string>

namespace engine::renderer::far_blocks {

// A coarser level of a block: its quads a side, and how far off the block it says it stands.
struct BlockLevel {
  u32 quads = 1;
  f32 error_m = 0.0f;
};

// A closed block 4 m square and 6 m tall, its faces lightly swelled between their edges: 16 quads a
// side at the finest, then `levels`, each coarser and farther off than the one before.
inline void make_block(std::span<const BlockLevel> levels, geometry::ClusterLodMesh& out) {
  constexpr u32 fine = 16;
  struct Face {
    Vec3 corner;
    Vec3 u;
    Vec3 v;
  };
  const Face faces[6] = {
      {{2.0f, 0.0f, 2.0f}, {0.0f, 0.0f, -4.0f}, {0.0f, 6.0f, 0.0f}},
      {{-2.0f, 0.0f, -2.0f}, {0.0f, 0.0f, 4.0f}, {0.0f, 6.0f, 0.0f}},
      {{-2.0f, 0.0f, 2.0f}, {4.0f, 0.0f, 0.0f}, {0.0f, 6.0f, 0.0f}},
      {{2.0f, 0.0f, -2.0f}, {-4.0f, 0.0f, 0.0f}, {0.0f, 6.0f, 0.0f}},
      {{-2.0f, 6.0f, 2.0f}, {4.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -4.0f}},
      {{-2.0f, 0.0f, -2.0f}, {4.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 4.0f}},
  };
  constexpr f32 k_half_turn = 3.14159265f;
  Vector<Vec3> positions;
  Vector<Vec3> normals;
  Vector<Vec2> uvs;
  Vector<u32> finest;
  Vector<Vector<u32>> coarser(static_cast<u32>(levels.size()));
  const u32 row = fine + 1;
  for (const Face& face : faces) {
    const u32 base = positions.size();
    const Vec3 out_of = normalize(cross(face.u, face.v));
    for (u32 j = 0; j < row; ++j)
      for (u32 i = 0; i < row; ++i) {
        const f32 s = static_cast<f32>(i) / static_cast<f32>(fine);
        const f32 t = static_cast<f32>(j) / static_cast<f32>(fine);
        const f32 swell = 0.03f * std::sin(k_half_turn * s) * std::sin(k_half_turn * t);
        positions.push_back(face.corner + face.u * s + face.v * t + out_of * swell);
        normals.push_back(out_of);
        uvs.push_back(Vec2{s, t});
      }
    const auto quads = [&](u32 step, Vector<u32>& indices) {
      for (u32 j = 0; j < fine; j += step)
        for (u32 i = 0; i < fine; i += step) {
          const u32 a = base + j * row + i;
          const u32 b = a + step;
          const u32 c = a + step * row;
          const u32 d = c + step;
          for (const u32 index : {a, b, c, b, d, c})
            indices.push_back(index);
        }
    };
    quads(1, finest);
    for (u32 k = 0; k < coarser.size(); ++k)
      quads(fine / levels[k].quads, coarser[k]);
  }
  geometry::AttributeSource attributes;
  attributes.normals = std::span<const Vec3>(normals.data(), normals.size());
  attributes.uvs = std::span<const Vec2>(uvs.data(), uvs.size());
  Vector<geometry::ClusterLodLevel> stated(coarser.size());
  for (u32 k = 0; k < coarser.size(); ++k) {
    stated[k].indices = std::span<const u32>(coarser[k].data(), coarser[k].size());
    stated[k].error = levels[k].error_m;
  }
  std::string error;
  REQUIRE_MESSAGE(geometry::build_cluster_lod_levels(
                      std::span<const Vec3>(positions.data(), positions.size()),
                      std::span<const u32>(finest.data(), finest.size()),
                      std::span<const geometry::ClusterLodLevel>(stated.data(), stated.size()),
                      geometry::ClusterLodOptions{}, out, &error, attributes),
                  error);
}
// The same with one coarser level.
inline void make_block(u32 quads, f32 error_m, geometry::ClusterLodMesh& out) {
  const BlockLevel level{quads, error_m};
  make_block(std::span<const BlockLevel>(&level, 1), out);
}

// A tunable set from text for a scope and put back after it: the setting is read at the load.
struct ScopedSetting {
  tunables::Tunable* tunable = nullptr;
  std::string previous;
  ScopedSetting(const char* name, const std::string& value) {
    tunable = tunables::find(name);
    REQUIRE_MESSAGE(tunable != nullptr, name);
    tunable->append_value(previous);
    REQUIRE(tunable->set_from_text(value));
  }
  ~ScopedSetting() {
    if (tunable != nullptr) (void)tunable->set_from_text(previous);
  }
  ScopedSetting(const ScopedSetting&) = delete;
  ScopedSetting& operator=(const ScopedSetting&) = delete;
};

// `record` is the container's section 54, its content classes (empty: unclassified).
inline void write_block(const test::TempDir& tmp, const char* name,
                        const geometry::ClusterLodMesh& dag, const Vector<u8>& record = {}) {
  geometry::ClusterFileData file;
  file.mesh = dag;
  file.materials.push_back(geometry::ClusterFileMaterial{});
  file.cluster_material.assign(dag.mesh.clusters.size(), 0u);
  file.content_classes = record;
  std::string error;
  REQUIRE_MESSAGE(geometry::write_cluster_file(tmp.file(name), file, &error), error);
}

// Section 54 for a made-up game category at its top. The compiled-in policy, which a load runs
// unless its host says otherwise, caps a game's category at `none` and omits what is over it.
inline Vector<u8> omitted_record() {
  content_class::Categories table;
  std::string error;
  REQUIRE_MESSAGE(
      table.add_json(R"({"categories":[{"name":"fixture_glow","levels":["none","bright"]}]})",
                     error),
      error);
  const i32 category = table.find("fixture_glow");
  REQUIRE(category >= 0);
  content_class::ContentClasses classes;
  classes.levels[static_cast<u32>(category)] = 1;
  Vector<u8> record;
  content_class::encode_classes(table, classes, nullptr, record);
  REQUIRE_FALSE(record.empty());
  return record;
}

inline bool authored_generator_present() {
  return scene_gen::GeneratorRegistry::global().find_placement("authored") != nullptr;
}

// The three meshes `load_omitted_scene`'s file names.
inline void write_omitted_blocks(const test::TempDir& tmp) {
  geometry::ClusterLodMesh passing;
  geometry::ClusterLodMesh failing;
  make_block(1, 0.15f, passing);
  make_block(1, 3.0f, failing);
  write_block(tmp, "passing.clusters", passing);
  write_block(tmp, "failing.clusters", failing);
  write_block(tmp, "classified.clusters", passing, omitted_record());
}

// Writes the scene with `omitted` classified instances, one or two, and loads it with the far
// forest on. The setting is the caller's.
inline void load_omitted_scene(const test::TempDir& tmp, u32 omitted, SceneData& out) {
  const char* name = omitted == 1u ? "one.json" : "two.json";
  {
    std::ofstream file(tmp.file(name), std::ios::binary);
    file << R"({"format":"engine.scene.v1","name":"far-omitted",)"
            R"("terrain":{"size":17,"extent":40,"seed":3,"dune_height":0.0},)"
            R"("meshes":[{"name":"passing","path":"passing.clusters"},)"
            R"({"name":"failing","path":"failing.clusters"},)"
            R"({"name":"classified","path":"classified.clusters"}],)"
            R"("instances":[{"mesh":0,"translation":[10,0,10]},)"
            R"({"mesh":2,"translation":[-20,0,-20]},)"
            R"({"mesh":1,"translation":[20,0,20]},)"
            R"({"mesh":1,"translation":[50,0,10],"tint":[1,0.5,0.25]})";
    if (omitted == 2u) file << R"(,{"mesh":2,"translation":[-20,0,20]})";
    file << R"(],"world":{"tile_size":32,)"
            R"("rings":[{"radius":1.5},{"radius":4},{"radius":9}]}})";
    REQUIRE(file.good());
  }
  SceneDesc desc;
  std::string error;
  REQUIRE_MESSAGE(read_scene_file(tmp.file(name), desc, error), error);
  desc.cache = false;
  desc.load_jobs = 1;
  desc.authored.far_forest = true;
  desc.authored.proj_scale = k_default_form_proj_scale;
  REQUIRE_MESSAGE(load_scene(desc, out, error), error);
}

// How many instances of `omitted_record`'s category the load left out.
inline u32 left_out_of(const SceneData& scene) {
  u32 left_out = 0;
  for (const SubstitutedCount& r : scene.load.substituted)
    if (r.category == "fixture_glow") left_out += r.omitted;
  return left_out;
}

}  // namespace engine::renderer::far_blocks
