// The caster policy a scene's mesh says itself (roadmap T151; docs/subsystems/renderer.md, "A
// mesh's own caster policy"): `engine.scene.Mesh.caster_policy`, read by the one scene grammar,
// carried by `SceneMeshInfo::caster_policy` and laid field by field over the species' policy by
// `mesh_casters`. Every case but the last needs no device: the flags a mesh's instances take, and
// the pairs the frame's structures are sized and admitted by, are the CPU's. The last holds that a
// flag bit written by a scene does on the card what the same bit written by a species does.
#include "shadow_fixture.h"

#include <domain/geometry/flora_species.h>
#include <domain/gfx/cluster_cull.h>
#include <domain/gfx/visibility_resolve.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/pair_account.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <cstring>
#include <fstream>
#include <initializer_list>
#include <string>
#include <vector>

using namespace engine;
using namespace engine::renderer;

namespace {

// The bits of "the `n` nearest cascades" (cluster_cull.h, bits 2 to 4).
constexpr u32 nearest(u32 n) { return (n + 1u) << gfx::k_instance_cascade_shift; }

// The bits a catalogue row asks for, written out here rather than asked of the code under test.
u32 bits_of(const geometry::FloraCasterPolicy& row) {
  return (row.traced ? 0u : gfx::k_instance_untraced) |
         (row.rest_pose ? gfx::k_instance_shadow_rest : 0u) |
         (row.cascades == geometry::k_flora_all_cascades ? 0u : nearest(row.cascades));
}

// `renderer.flora.caster_policy` off for a scope: the other cases of the binary see it as it was.
struct SpeciesPolicyOff {
  tunables::Tunable* tunable = tunables::find("renderer.flora.caster_policy");
  std::string previous;
  SpeciesPolicyOff() {
    REQUIRE(tunable != nullptr);
    tunable->append_value(previous);
    REQUIRE(tunable->set_from_text("false"));
  }
  ~SpeciesPolicyOff() { (void)tunable->set_from_text(previous); }
};

bool write_bytes(const std::string& path, const void* data, usize size) {
  std::ofstream f(path, std::ios::binary);
  f.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
  return f.good();
}

bool write_text(const std::string& path, const std::string& text) {
  return write_bytes(path, text.data(), text.size());
}

// One triangle as a glTF and its buffer: an imported mesh with nothing of a generator in it.
bool write_triangle(const test::TempDir& tmp) {
  const f32 positions[9] = {0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f};
  if (!write_bytes(tmp.file("triangle.bin"), positions, sizeof(positions))) return false;
  return write_text(
      tmp.file("triangle.gltf"),
      R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],)"
      R"("meshes":[{"primitives":[{"attributes":{"POSITION":0}}]}],)"
      R"("accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3",)"
      R"("min":[0,0,0],"max":[1,1,0]}],)"
      R"("bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36}],)"
      R"("buffers":[{"uri":"triangle.bin","byteLength":36}]})");
}

// A scene of the triangle once a word: `words[i]` is what mesh i says beside its path, "" for a
// mesh that says nothing, and mesh i has i + 1 instances so that no two meshes' pairs are equal.
std::string scene_of(const std::vector<std::string>& words) {
  std::string meshes;
  std::string instances;
  for (usize i = 0; i < words.size(); ++i) {
    meshes += std::string(i == 0 ? "" : ",") + R"({"name":"m)" + std::to_string(i) +
              R"(","path":"triangle.gltf")" + (words[i].empty() ? "" : "," + words[i]) + "}";
    for (usize k = 0; k <= i; ++k) {
      instances += std::string(instances.empty() ? "" : ",") + R"({"mesh":)" + std::to_string(i) +
                   R"(,"translation":[)" + std::to_string(2 * i) + ",0," + std::to_string(2 * k) +
                   "]}";
    }
  }
  return R"({"name":"casters","meshes":[)" + meshes + R"(],"instances":[)" + instances + "]}";
}

bool load(const test::TempDir& tmp, const std::vector<std::string>& words, SceneData& data,
          std::string& error) {
  const std::string path = tmp.file("scene.json");
  if (!write_text(path, scene_of(words))) return false;
  SceneDesc desc;
  if (!read_scene_file(path, desc, error)) return false;
  desc.cache = false;  // nothing written outside the test's scratch directory
  return load_scene(desc, data, error);
}

}  // namespace

TEST_CASE("renderer: a mesh that says nothing of its casters keeps its species' flags") {
  // What the rule was before a scene could speak, written out: the catalogue's row and nothing
  // else. A mesh with no species has no bit, and so has a species with a rigid tree's defaults.
  const SceneMeshInfo silent{};
  const ResolvedSettings resolved{};
  const geometry::FloraCasterPolicy none = mesh_casters(nullptr, nullptr);
  CHECK(none.traced);
  CHECK(none.cascades == geometry::k_flora_all_cascades);
  CHECK_FALSE(none.rest_pose);
  u32 untraced_species = 0;
  for (const geometry::FloraSpeciesInfo& species : geometry::k_flora_species) {
    CAPTURE(std::string(species.name));
    for (const SceneMeshInfo* info : {static_cast<const SceneMeshInfo*>(nullptr), &silent}) {
      const geometry::FloraCasterPolicy got = mesh_casters(info, &species);
      CHECK(got.traced == species.casters.traced);
      CHECK(got.cascades == species.casters.cascades);
      CHECK(got.rest_pose == species.casters.rest_pose);
    }
    SceneData data;
    data.parts.resize(1);
    data.sources.resize(1);
    data.sources[0].species = std::string(species.name);
    // One instance of seven clusters, so the account the structures are sized by has pairs to lose.
    data.parts[0].cluster_count = 7;
    data.pair_count = 7;
    data.instances.push_back(gfx::InstanceDesc{});
    const u32 without_info = mesh_caster_policy(data, 0);
    const PairAccount account = account_pairs(data, resolved);
    data.mesh_info.resize(1);
    CHECK(mesh_caster_policy(data, 0) == without_info);
    CHECK(account_pairs(data, resolved) == account);
    CHECK(without_info == bits_of(species.casters));
    CHECK(account.untraced_pairs == (species.casters.traced ? 0u : 7u));
    untraced_species += species.casters.traced ? 0u : 1u;
  }
  CHECK(untraced_species > 0);
  SceneData plain;
  plain.parts.resize(1);
  plain.sources.resize(1);
  plain.mesh_info.resize(1);
  CHECK(mesh_caster_policy(plain, 0) == 0u);
}

TEST_CASE("renderer: a scene's caster policy is laid over the species' field by field") {
  const geometry::FloraSpeciesInfo* sward = geometry::flora_species_info("sward");
  REQUIRE(sward != nullptr);
  SceneMeshInfo info;
  // One field said, two kept.
  info.caster_policy.untraced = false;
  geometry::FloraCasterPolicy got = mesh_casters(&info, sward);
  CHECK(got.traced);
  CHECK(got.cascades == 1);
  CHECK(got.rest_pose);
  info.caster_policy = {};
  info.caster_policy.rest_pose = false;
  got = mesh_casters(&info, sward);
  CHECK_FALSE(got.traced);
  CHECK(got.cascades == 1);
  CHECK_FALSE(got.rest_pose);
  info.caster_policy = {};
  info.caster_policy.cascades = 0u;
  got = mesh_casters(&info, sward);
  CHECK(got.cascades == 0);
  CHECK_FALSE(got.traced);
  // Every cascade there is, is "every cascade": the word a mesh with no policy has, so no bit.
  info.caster_policy = {};
  info.caster_policy.cascades = gfx::k_max_shadow_cascades;
  CHECK(mesh_casters(&info, sward).cascades == geometry::k_flora_all_cascades);
  // On a mesh that names no species the fields left out are a rigid tree's.
  info.caster_policy = {};
  info.caster_policy.untraced = true;
  SceneData data;
  data.parts.resize(1);
  data.sources.resize(1);
  data.mesh_info.push_back(info);
  CHECK(mesh_caster_policy(data, 0) == gfx::k_instance_untraced);
  data.mesh_info[0].caster_policy.cascades = 2u;
  CHECK(mesh_caster_policy(data, 0) == (gfx::k_instance_untraced | nearest(2u)));
  // The species' switch, off, silences the species' row and not the scene's word.
  data.sources[0].species = "sward";
  CHECK(mesh_caster_policy(data, 0) ==
        (gfx::k_instance_untraced | gfx::k_instance_shadow_rest | nearest(2u)));
  const SpeciesPolicyOff off;
  CHECK(mesh_caster_policy(data, 0) == (gfx::k_instance_untraced | nearest(2u)));
  data.mesh_info[0].caster_policy = {};
  CHECK(mesh_caster_policy(data, 0) == 0u);
}

TEST_CASE("renderer: a scene file's caster policy reaches an imported mesh's flags and pairs") {
  const test::TempDir tmp("renderer_mesh_casters");
  REQUIRE(tmp.ok());
  REQUIRE(write_triangle(tmp));
  std::string error;
  // The scene with no word anywhere, and the same scene with an empty one: one answer, which is
  // that no pair leaves the structures.
  SceneData silent;
  REQUIRE_MESSAGE(load(tmp, {"", "", "", ""}, silent, error), error);
  SceneData empty;
  REQUIRE_MESSAGE(
      load(tmp, {R"("caster_policy":{})", "", R"("caster_policy":null)", ""}, empty, error), error);
  SceneData asked;
  REQUIRE_MESSAGE(load(tmp,
                       {"", R"("caster_policy":{"untraced":true})",
                        R"("caster_policy":{"cascades":1,"rest_pose":true})",
                        R"("caster_policy":{"untraced":true,"cascades":0})"},
                       asked, error),
                  error);
  REQUIRE(silent.parts.size() == 4);
  REQUIRE(empty.parts.size() == 4);
  REQUIRE(asked.parts.size() == 4);
  for (u32 m = 0; m < 4; ++m) {
    CAPTURE(m);
    CHECK(mesh_caster_policy(silent, m) == 0u);
    CHECK(mesh_caster_policy(empty, m) == 0u);
  }
  CHECK(mesh_caster_policy(asked, 0) == 0u);
  CHECK(mesh_caster_policy(asked, 1) == gfx::k_instance_untraced);
  CHECK(mesh_caster_policy(asked, 2) == (gfx::k_instance_shadow_rest | nearest(1u)));
  CHECK(mesh_caster_policy(asked, 3) == (gfx::k_instance_untraced | nearest(0u)));

  // The account the chain's structures are sized and admitted by (`resolve_settings`).
  const ResolvedSettings resolved{};
  const PairAccount none = account_pairs(silent, resolved);
  CHECK(account_pairs(empty, resolved) == none);
  CHECK(none.untraced_pairs == 0);
  CHECK(none.frame_pairs(false) == none.frame_pairs(true));
  const PairAccount some = account_pairs(asked, resolved);
  const u64 kept_out =
      u64{asked.parts[1].cluster_count} * 2 + u64{asked.parts[3].cluster_count} * 4;
  CHECK(kept_out > 0);
  CHECK(some.untraced_pairs == kept_out);
  CHECK(some.prefix_pairs == none.prefix_pairs);  // drawn as before: only the structures lose them
  CHECK(some.frame_pairs(false) == none.frame_pairs(false) - kept_out);
  CHECK(some.frame_pairs(true) == none.frame_pairs(true));  // the camera's rays draw them (R110)

  // Refused by name: more cascades than there are, a field nobody declared, and the block on a
  // prop, which has none: a word that would do nothing is never read in silence.
  SceneData refused;
  error.clear();
  CHECK_FALSE(load(tmp, {R"("caster_policy":{"cascades":5})"}, refused, error));
  CHECK(error.find("mesh 0: caster_policy.cascades must be 0 (none) to 4") != std::string::npos);
  error.clear();
  CHECK_FALSE(load(tmp, {R"("caster_policy":{"traced":false})"}, refused, error));
  CHECK(error.find("unknown field") != std::string::npos);
  REQUIRE(write_text(tmp.file("prop.json"),
                     R"({"name":"casters","meshes":[{"name":"m","path":"triangle.gltf"}],)"
                     R"("instances":[{"mesh":0}],"props":[{"name":"p","mesh":"triangle.gltf",)"
                     R"("caster_policy":{"untraced":true}}]})"));
  error.clear();
  SceneDesc prop;
  CHECK_FALSE(read_scene_file(tmp.file("prop.json"), prop, error));
  CHECK(error.find("unknown field") != std::string::npos);
}

TEST_CASE("renderer: a scene's untraced mesh is on the card what an untraced species is") {
  using namespace engine::renderer::shadow_fixture;
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  constexpr u32 k_cube = 1;
  struct Drawn {
    CapturedFrame frame;
    u32 flags = 0;
    u32 untraced = 0;
    u32 wanted = 0;
    bool available = true;
  };
  enum class Says : u8 { nothing, species, scene };
  const auto draw = [&](Says says, RasterMode raster) {
    Drawn out;
    SceneData data;
    std::string error;
    REQUIRE_MESSAGE(make_scene(Caster::cube, data, error), error);
    data.mesh_info.resize(2);
    if (says == Says::species) data.sources[k_cube].species = "sward";
    if (says == Says::scene) {
      SceneMeshInfo::CasterPolicy& casters = data.mesh_info[k_cube].caster_policy;
      casters.untraced = true;
      casters.cascades = 1u;
      casters.rest_pose = true;
    }
    RenderSettings settings;
    settings.raster = raster;
    settings.shadows = ShadowMode::RayTraced;
    settings.lights = false;
    ResolvedSettings resolved;
    resolve_settings(settings, gpu.device.features(), &data, resolved);
    if (check_availability(resolved, gpu.device.features()) != RenderAvailability::Ok) {
      out.available = false;
      return out;
    }
    GpuScene scene;
    REQUIRE_MESSAGE(scene.create(gpu.device, data, resolved, &error), error);
    out.flags = scene.instance_flags(k_cube);
    out.untraced = scene.flora_stats().untraced;
    SceneRenderer renderer;
    SceneRenderer::Desc desc;
    desc.width = k_width;
    desc.height = k_height;
    REQUIRE_MESSAGE(renderer.create(gpu.device, scene, resolved, desc, &error), error);
    const Mat4 rotation = fixture_frame();
    FrameDesc frame;
    frame.camera.position = absolute(WorldPos::origin(), to_world(rotation, k_eye_local));
    frame.camera.target = absolute(WorldPos::origin(), to_world(rotation, k_target_local));
    frame.view_mode = static_cast<u32>(gfx::ResolveMode::Shadow);
    CaptureChannels channels;
    channels.color = true;
    channels.ids = true;
    // Twice: the chain's counts are read back a frame late.
    REQUIRE_MESSAGE(renderer.capture(frame, channels, out.frame, &error), error);
    REQUIRE_MESSAGE(renderer.capture(frame, channels, out.frame, &error), error);
    out.wanted = renderer.stats().rt.wanted + renderer.stats().rt.references_wanted;
    renderer.destroy();
    scene.destroy();
    return out;
  };
  for (const RasterMode raster : {RasterMode::Hardware, RasterMode::RayTrace}) {
    CAPTURE(static_cast<u32>(raster));
    const Drawn nothing = draw(Says::nothing, raster);
    if (!nothing.available) {
      MESSAGE("this path is unavailable here");
      continue;
    }
    const Drawn species = draw(Says::species, raster);
    const Drawn scene = draw(Says::scene, raster);
    CHECK(nothing.untraced == 0);
    CHECK(scene.untraced == 1);
    CHECK(scene.flags == species.flags);
    CHECK(scene.wanted == species.wanted);
    CHECK(scene.wanted < nothing.wanted);
    // The same picture as the species', and not the silent mesh's: its shadow is gone.
    REQUIRE(scene.frame.ids.size() == species.frame.ids.size());
    REQUIRE(scene.frame.color.size() == species.frame.color.size());
    REQUIRE(scene.frame.color.size() == nothing.frame.color.size());
    CHECK(std::memcmp(scene.frame.ids.data(), species.frame.ids.data(),
                      scene.frame.ids.size() * sizeof(scene.frame.ids[0])) == 0);
    CHECK(std::memcmp(scene.frame.color.data(), species.frame.color.data(),
                      scene.frame.color.size() * sizeof(scene.frame.color[0])) == 0);
    CHECK(std::memcmp(scene.frame.color.data(), nothing.frame.color.data(),
                      scene.frame.color.size() * sizeof(scene.frame.color[0])) != 0);
  }
}
