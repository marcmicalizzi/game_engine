// The author's tangents of a scene of several meshes, of a tile's mesh and of a streamed scene
// (roadmap R204; renderer.md, "An imported asset's own vertex streams"; tangent_runs.h).
//
// **The asset is one whose file and whose UVs disagree**: a curved patch whose `TANGENT` states the
// other handedness, w = -1 where its UVs run as w = +1. An asset the two agree on shows nothing
// here, since the derived frame is then the author's to the facet
// (imported_streams_tests.cpp, "an asset draws one relief whether its tangents reach the scene or
// not"). glTF's bitangent is cross(N, T) * w, so the stated frame draws the map's green the other
// way up, and what it must draw is known without a reference renderer: the same patch with no
// tangents and its map's green turned over. Each route draws both in the same scene, so the bounds,
// the lights and the clusters are the same and only the frame differs.
#include "test_device.h"

#include <core/jobs/job_system.h>
#include <core/math/math.h>
#include <domain/geometry/cluster.h>
#include <domain/gfx/device.h>
#include <domain/gfx/tangent_runs.h>
#include <domain/gfx/visibility_resolve.h>
#include <foundation/image/png.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/page_source.h>
#include <systems/renderer/reference.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_pipeline_list.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/tangent_runs.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <span>
#include <string>
#include <vector>

using namespace engine;
using namespace engine::renderer;

namespace {

constexpr u32 k_size = 128;

// The switch for one scene's life, put back at the end of the scope.
struct ScopedSwitch {
  tunables::Tunable* tunable = nullptr;
  std::string previous;
  explicit ScopedSwitch(bool on) {
    tunable = tunables::find("renderer.material.scene_tangents");
    REQUIRE(tunable != nullptr);
    tunable->append_value(previous);
    REQUIRE(tunable->set_from_text(on ? "true" : "false"));
  }
  ~ScopedSwitch() {
    if (tunable != nullptr) (void)tunable->set_from_text(previous);
  }
};

// ---- the asset --------------------------------------------------------------------------------

struct PatchFile {
  bool tangents = true;
  f32 w = -1.0f;   // the handedness its tangents state; its UVs say +1
  u8 green = 191;  // the map's lean along the bitangent; 64 is the same lean the other way
};

void put_f32(std::vector<u8>& out, f32 v) {
  u32 bits = 0;
  std::memcpy(&bits, &v, 4);
  for (u32 i = 0; i < 4; ++i)
    out.push_back(static_cast<u8>((bits >> (8 * i)) & 0xffu));
}

bool write_file(const std::filesystem::path& path, const void* data, usize size) {
  std::ofstream f(path, std::ios::binary);
  f.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
  return f.good();
}

// A quarter of a cylinder of radius 1.5 about the y axis bulging towards +z, UV (0, 0) at its top
// left as glTF's origin puts an image on it, T = d/dtheta. Returns the glTF's path.
std::string write_patch(const std::filesystem::path& dir, const PatchFile& patch) {
  std::filesystem::create_directories(dir);
  constexpr u32 k_columns = 9;
  constexpr u32 k_rows = 3;
  constexpr u32 k_vertices = k_columns * k_rows;
  constexpr f32 k_radius = 1.5f;
  std::vector<f32> positions;
  std::vector<f32> normals;
  std::vector<f32> uvs;
  std::vector<f32> tangents;
  for (u32 j = 0; j < k_rows; ++j) {
    for (u32 i = 0; i < k_columns; ++i) {
      const f32 u = static_cast<f32>(i) / static_cast<f32>(k_columns - 1);
      const f32 v = static_cast<f32>(j) / static_cast<f32>(k_rows - 1);
      const f32 theta = radians(-45.0f + 90.0f * u);
      const f32 s = std::sin(theta);
      const f32 c = std::cos(theta);
      positions.insert(positions.end(), {k_radius * s, 1.0f - 2.0f * v, k_radius * c - k_radius});
      normals.insert(normals.end(), {s, 0.0f, c});
      uvs.insert(uvs.end(), {u, v});
      tangents.insert(tangents.end(), {c, 0.0f, -s, patch.w});
    }
  }
  std::vector<u32> indices;
  for (u32 j = 0; j + 1 < k_rows; ++j) {
    for (u32 i = 0; i + 1 < k_columns; ++i) {
      const u32 a = j * k_columns + i;
      const u32 d = a + k_columns;
      indices.insert(indices.end(), {a, d, d + 1, a, d + 1, a + 1});
    }
  }
  std::vector<u8> bin;
  for (const std::vector<f32>* stream : {&positions, &normals, &uvs, &tangents}) {
    for (const f32 v : *stream)
      put_f32(bin, v);
  }
  const usize indices_at = bin.size();
  for (const u32 i : indices) {
    bin.push_back(static_cast<u8>(i & 0xffu));
    bin.push_back(static_cast<u8>((i >> 8) & 0xffu));
  }
  if (!write_file(dir / "patch.bin", bin.data(), bin.size())) return {};
  std::vector<u8> rgba(4 * 4 * 4);
  for (usize i = 0; i < 16; ++i) {
    rgba[i * 4 + 0] = 170;
    rgba[i * 4 + 1] = patch.green;
    rgba[i * 4 + 2] = 218;
    rgba[i * 4 + 3] = 255;
  }
  Vector<u8> png;
  if (!image::encode_png(4, 4, 4, std::span<const u8>(rgba.data(), rgba.size()), png)) return {};
  if (!write_file(dir / "normal.png", png.data(), png.size())) return {};

  const std::string n = std::to_string(k_vertices);
  const auto view = [](usize at, usize bytes) {
    return "{\"buffer\":0,\"byteOffset\":" + std::to_string(at) +
           ",\"byteLength\":" + std::to_string(bytes) + "}";
  };
  const auto accessor = [](u32 index, u32 component, const std::string& count, const char* type) {
    return "{\"bufferView\":" + std::to_string(index) +
           ",\"componentType\":" + std::to_string(component) + ",\"count\":" + count +
           ",\"type\":\"" + type + "\"";
  };
  std::string json =
      "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,"
      "\"NORMAL\":1,\"TEXCOORD_0\":2";
  if (patch.tangents) json += ",\"TANGENT\":3";
  json +=
      "},\"indices\":4,\"material\":0}]}],"
      "\"materials\":[{\"pbrMetallicRoughness\":{\"baseColorFactor\":[0.8,0.6,0.3,1],"
      "\"metallicFactor\":0,\"roughnessFactor\":0.6},\"normalTexture\":{\"index\":0}}],"
      "\"samplers\":[{\"magFilter\":9728,\"minFilter\":9728}],"
      "\"textures\":[{\"source\":0,\"sampler\":0}],\"images\":[{\"uri\":\"normal.png\"}],"
      "\"accessors\":[";
  json += accessor(0, 5126, n, "VEC3");
  json += ",\"min\":[-1.0607,-1,-0.4394],\"max\":[1.0607,1,0]},";
  json += accessor(1, 5126, n, "VEC3") + "},";
  json += accessor(2, 5126, n, "VEC2") + "},";
  json += accessor(3, 5126, n, "VEC4") + "},";
  json += accessor(4, 5123, std::to_string(indices.size()), "SCALAR") + "}],\"bufferViews\":[";
  json += view(0, k_vertices * 12) + "," + view(k_vertices * 12, k_vertices * 12) + ",";
  json += view(k_vertices * 24, k_vertices * 8) + "," + view(k_vertices * 32, k_vertices * 16);
  json += "," + view(indices_at, indices.size() * 2);
  json += "],\"buffers\":[{\"uri\":\"patch.bin\",\"byteLength\":" + std::to_string(bin.size()) +
          "}]}";
  if (!write_file(dir / "patch.gltf", json.data(), json.size())) return {};
  return (dir / "patch.gltf").string();
}

// ---- the routes -------------------------------------------------------------------------------

enum class Route {
  alone,      // one mesh read whole: its imported stream reaches the device whatever the switch
  beside,     // one of two meshes read whole: the merge drops the stream
  paged,      // streamed, its pages copied out of host memory
  container,  // streamed, its pages read from the built container
  tile,       // admitted into the mesh room after the load, as a tile's mesh is
};

constexpr Route k_routes[] = {Route::alone, Route::beside, Route::paged, Route::container,
                              Route::tile};

const char* name_of(Route route) {
  switch (route) {
    case Route::alone:
      return "alone";
    case Route::beside:
      return "beside another mesh";
    case Route::paged:
      return "streamed from host memory";
    case Route::container:
      return "streamed from its container";
    case Route::tile:
      return "a tile's mesh";
  }
  return "";
}

const char* name_of(RasterMode mode) {
  return mode == RasterMode::Vertex ? "vertex" : mode == RasterMode::Hardware ? "mesh" : "ray";
}

SceneInstance instance_at(u32 mesh, f32 x) {
  SceneInstance instance;
  instance.mesh = mesh;
  instance.transform.position = Vec3{x, 0.0f, 0.0f};
  return instance;
}

// What a scene is made of: the patch it draws, and two with no tangents that stand out of the
// picture (the second only so that a tile's scene is a merged one).
struct Files {
  std::string drawn;
  std::string plain;
  std::string other;
  std::string ddc;
};

struct RouteRig {
  std::unique_ptr<jobs::JobSystem> workers;  // the page source's readers, gone after it
  SceneData data;
  ResolvedSettings resolved;
  GpuScene scene;
  FilePageSource source;
  SceneRenderer renderer;
  Vector<SceneInstance> tail;
  Vector<DynamicBlock> blocks;
  std::string error;

  RouteRig() = default;
  RouteRig(const RouteRig&) = delete;
  RouteRig& operator=(const RouteRig&) = delete;
  ~RouteRig() {
    renderer.destroy();
    source.destroy();
    scene.destroy();
  }

  // False with `error` the device's reason when it has no such path.
  bool build(const gfx::Device& device, Route route, const Files& files, RasterMode mode,
             bool traced_shadows = false) {
    const bool stream = route == Route::paged || route == Route::container;
    SceneDesc desc;
    desc.ddc = files.ddc;
    desc.cache = true;
    desc.stream = stream;
    if (route == Route::tile) {
      desc.meshes.push_back(files.plain);
      desc.meshes.push_back(files.other);
      desc.instances.push_back(instance_at(0, 50.0f));
      desc.instances.push_back(instance_at(1, 60.0f));
    } else {
      desc.meshes.push_back(files.drawn);
      desc.instances.push_back(instance_at(0, 0.0f));
      if (route == Route::beside) {
        desc.meshes.push_back(files.plain);
        desc.instances.push_back(instance_at(1, 50.0f));
      }
    }
    if (route == Route::container) {
      // The load that builds the container, so the one below finds it.
      SceneData first;
      REQUIRE_MESSAGE(load_scene(desc, first, error), error);
    }
    REQUIRE_MESSAGE(load_scene(desc, data, error), error);
    if (route == Route::tile) {  // what the reader sets for a world that hands meshes with tiles
      data.dynamic = true;
      data.tile_meshes = true;
    }
    RenderSettings settings;
    settings.raster = mode;
    settings.shadows = traced_shadows ? ShadowMode::RayTraced : ShadowMode::Off;
    settings.stream = stream;
    resolve_settings(settings, device.features(), &data, resolved);
    const RenderAvailability availability = check_availability(resolved, device.features());
    if (availability != RenderAvailability::Ok) {
      error = unavailable_reason(availability, device);
      return false;
    }
    const bool as_asked = mode == RasterMode::Vertex     ? resolved.vertex_path
                          : mode == RasterMode::RayTrace ? resolved.ray_path
                                                         : !resolved.vertex_path &&
                                                               !resolved.ray_path;
    if (!as_asked) {
      error = "the device resolves this path to another";
      return false;
    }
    REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
    SceneRenderer::Desc rd;
    rd.width = k_size;
    rd.height = k_size;
    if (route == Route::container) {
      jobs::JobSystemConfig config;
      config.performance_workers = 2;
      config.efficiency_workers = 2;
      config.pin_threads = false;
      workers = std::make_unique<jobs::JobSystem>(config);
      REQUIRE_MESSAGE(attach_page_source(data, scene, *workers, source, &error), error);
      rd.page_source = &source;
    }
    REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), error);
    if (route == Route::tile) {
      admit(files.drawn);
      hand_over(true);
    }
    return true;
  }

  // The glTF at `path` built as a tile's mesh and admitted into the room's first slot.
  void admit(const std::string& path) {
    REQUIRE(scene.mesh_room().slots > 0);
    PlacementMeshOptions options = data.mesh_options;
    options.textures = true;
    scene_gen::PlacementMesh mesh;
    mesh.path = path;
    mesh.name = "patch";
    PlacementMeshData built;
    REQUIRE_MESSAGE(load_placement_mesh(mesh, options, built, error), error);
    REQUIRE_MESSAGE(built.textures_why.empty(), built.textures_why);
    REQUIRE(built.textures.size() == 1);  // its normal map, without which no frame is read
    for (const PlacementTexture& texture : built.textures)
      REQUIRE_MESSAGE(renderer.acquire_texture(texture, &error) == GpuScene::TextureAdmit::held,
                      error);
    REQUIRE_MESSAGE(renderer.admit_mesh(scene.mesh_room().first_mesh, built, &error), error);
    for (const PlacementTexture& texture : built.textures)
      renderer.release_texture(texture.key);
  }

  void hand_over(bool present) {
    tail.clear();
    blocks.clear();
    if (present) {
      tail.push_back(instance_at(scene.mesh_room().first_mesh, 0.0f));
      DynamicBlock block;
      block.key = 1;
      block.first = 0;
      block.count = 1;
      blocks.push_back(block);
    }
    REQUIRE_MESSAGE(renderer.set_dynamic_instances(
                        std::span<const SceneInstance>(tail.data(), tail.size()),
                        std::span<const DynamicBlock>(blocks.data(), blocks.size()), &error),
                    error);
  }

  Camera camera() const {
    Camera out;
    out.position = absolute(WorldPos::origin(), Vec3{0.0f, 0.0f, 3.0f});
    out.target = absolute(WorldPos::origin(), Vec3{0.0f, 0.0f, 0.0f});
    return out;
  }

  CapturedFrame shot() {
    FrameDesc frame;
    frame.camera = camera();
    if (scene.streamed()) {  // until nothing is queued, staged or on its way, four frames in a row
      u32 quiet = 0;
      for (u32 f = 0; f < 256 && quiet < 4; ++f) {
        frame.frame_index = f;
        REQUIRE_MESSAGE(renderer.render_offscreen(frame, &error), error);
        const StreamStats& stream = renderer.streamer().stats();
        const bool still = stream.pending == 0 && !renderer.streamer().has_uploads() &&
                           stream.loads_in_flight == 0;
        quiet = still ? quiet + 1 : 0;
      }
      CHECK(quiet >= 4);
      frame.frame_index = 256;
    }
    CaptureChannels channels;
    channels.color = true;
    channels.ids = true;
    CapturedFrame out;
    REQUIRE_MESSAGE(renderer.capture(frame, channels, out, &error), error);
    return out;
  }
};

struct Comparison {
  u32 both = 0;   // pixels both frames cover
  int worst = 0;  // their largest channel difference, of 255
  u32 apart = 0;  // of those, the pixels more than 8 codes apart
};

Comparison compare(const CapturedFrame& a, const CapturedFrame& b) {
  REQUIRE(a.width == b.width);
  REQUIRE(a.height == b.height);
  Comparison c;
  for (u32 p = 0; p < a.width * a.height; ++p) {
    if (a.ids[p * k_id_words] == k_no_id || b.ids[p * k_id_words] == k_no_id) continue;
    ++c.both;
    int d = 0;
    for (u32 ch = 0; ch < 3; ++ch)
      d = std::max(d, std::abs(int{a.color[p * 4 + ch]} - int{b.color[p * 4 + ch]}));
    c.worst = std::max(c.worst, d);
    if (d > 8) ++c.apart;
  }
  return c;
}

// The three files a case draws with, and the two patches it compares: `stated` is the asset, and
// `expected` the one whose derived frame is what the asset's statement means.
struct Patches {
  std::string stated;
  std::string expected;
  std::string plain;
  std::string other;
  explicit Patches(const std::filesystem::path& root) {
    stated = write_patch(root / "stated", {true, -1.0f, 191});
    expected = write_patch(root / "expected", {false, 1.0f, 64});
    plain = write_patch(root / "plain", {false, 1.0f, 191});
    other = write_patch(root / "other", {false, 1.0f, 128});
    REQUIRE_FALSE(stated.empty());
    REQUIRE_FALSE(expected.empty());
    REQUIRE_FALSE(plain.empty());
    REQUIRE_FALSE(other.empty());
  }
  Files files(bool draw_stated, const std::string& ddc) const {
    return Files{draw_stated ? stated : expected, plain, other, ddc};
  }
};

geometry::ClusterLodMesh mesh_of(std::initializer_list<u32> tangents, u32 vertices) {
  geometry::ClusterLodMesh out;
  out.mesh.vertices.resize(vertices);
  if (tangents.size() != 0) {
    out.mesh.extra.resize(vertices);
    u32 v = 0;
    for (const u32 word : tangents)
      out.mesh.extra[v++].tangent = word;
  }
  return out;
}

}  // namespace

TEST_CASE("scene tangents: the words kept are the carrying meshes', in the merged order") {
  // Three meshes: one with no imported stream, one that states tangents, and one whose stream has
  // only colours and a second UV set, which carries none.
  Vector<geometry::ClusterLodMesh> meshes;
  meshes.push_back(mesh_of({}, 5));
  meshes.push_back(mesh_of({11, 0, 13}, 3));
  meshes.push_back(mesh_of({0, 0}, 2));
  Vector<geometry::ClusterMeshPart> parts(3);
  parts[1].first_vertex = 5;
  parts[2].first_vertex = 8;
  const std::span<const geometry::ClusterLodMesh> all(meshes.data(), meshes.size());
  const std::span<const geometry::ClusterMeshPart> places(parts.data(), parts.size());

  SceneTangents kept;
  collect_scene_tangents(all, places, kept);
  REQUIRE(kept.runs.size() == 3);
  CHECK(kept.runs[0].vertex_count == 0);
  CHECK(kept.runs[1].first_vertex == 5);
  CHECK(kept.runs[1].vertex_count == 3);
  CHECK(kept.runs[1].first_word == 0);
  CHECK(kept.runs[2].vertex_count == 0);
  REQUIRE(kept.words.size() == 3);  // no mesh pays for another's
  CHECK(kept.words[0] == 11);
  CHECK(kept.words[1] == 0);
  CHECK(kept.words[2] == 13);

  // A page's range: inside the run, and inside a mesh that carries none.
  u32 out[3] = {7, 7, 7};
  copy_tangent_words(kept, 6, 2, out);
  CHECK(out[0] == 0);
  CHECK(out[1] == 13);
  CHECK(out[2] == 7);
  copy_tangent_words(kept, 1, 3, out);
  CHECK(out[0] == 0);
  CHECK(out[1] == 0);
  CHECK(out[2] == 0);

  Vector<u32> words;
  take_tangent_words(meshes[1].mesh, words);
  REQUIRE(words.size() == 3);
  CHECK(words[2] == 13);
  take_tangent_words(meshes[2].mesh, words);
  CHECK(words.empty());

  // Given back, the runs stay (they say what the scene was made with) and a copy says "none".
  CHECK(release_tangent_words(kept) >= 3 * sizeof(u32));
  CHECK(kept.words.empty());
  CHECK(kept.runs.size() == 3);
  out[0] = out[1] = 7;
  copy_tangent_words(kept, 5, 2, out);
  CHECK(out[0] == 0);
  CHECK(out[1] == 0);

  // A scene none of whose meshes carries one keeps nothing at all.
  collect_scene_tangents(all.subspan(0, 1), places.subspan(0, 1), kept);
  CHECK(kept.runs.empty());
  CHECK(kept.words.empty());
}

TEST_CASE("scene tangents: the switch is off, and a pipeline's word off it is the one it was") {
  CHECK_FALSE(scene_tangents_tunable());
  ScenePipelineFacts facts;
  const ResolvePipelineChoice off = resolve_pipeline_choice(facts, false, 0);
  facts.scene_tangents = true;
  const ResolvePipelineChoice on = resolve_pipeline_choice(facts, false, 0);
  CHECK(std::string(off.module) == on.module);
  for (u32 i = 0; i < off.specialization.count; ++i)
    CHECK(off.specialization.ids[i] != gfx::k_spec_scene_tangent_runs);
  // On, the one constant more, after the ones it had.
  REQUIRE(on.specialization.count == off.specialization.count + 1);
  for (u32 i = 0; i < off.specialization.count; ++i) {
    CHECK(on.specialization.ids[i] == off.specialization.ids[i]);
    CHECK(on.specialization.values[i] == off.specialization.values[i]);
  }
  CHECK(on.specialization.ids[off.specialization.count] == gfx::k_spec_scene_tangent_runs);
  CHECK(on.specialization.values[off.specialization.count] == 1);
  // It is one more on the fullest word too: the traced water module's, with every fact that sets a
  // constant (the first four by being false).
  ScenePipelineFacts full;
  full.foliage = false;
  full.light_cap = false;
  full.specular = false;
  full.projection = false;
  full.water = true;
  full.reflect = true;
  full.transmit = true;
  full.wet_reach = true;
  const u32 before =
      resolve_pipeline_choice(full, true, gfx::k_resolve_diagnose_webs).specialization.count;
  full.scene_tangents = true;
  const ResolvePipelineChoice most =
      resolve_pipeline_choice(full, true, gfx::k_resolve_diagnose_webs);
  CHECK(most.specialization.count == before + 1);
  CHECK(most.specialization.count <= gfx::k_max_specialization);
}

// **Off, an asset that carries tangents is laid out as it was**: no run, no word, no head, the
// room's cluster and the page at the sizes the formulas gave before the switch. On, the same scenes
// hold what the page says they hold.
TEST_CASE("scene tangents: off, the device holds what it held; on, a word a vertex more") {
  const test::TempDir tmp("scene_tangents_layout");
  const Patches patches{std::filesystem::path(tmp.native())};
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("device unavailable: " << error);
    return;
  }
  const Files files = patches.files(true, tmp.file("ddc"));
  for (const bool on : {false, true}) {
    const ScopedSwitch scoped(on);
    for (const Route route : k_routes) {
      INFO(name_of(route) << (on ? ", on" : ", off"));
      RouteRig rig;
      if (!rig.build(device, route, files, RasterMode::Vertex)) {
        MESSAGE("the vertex path is not here: " << rig.error);
        break;
      }
      const TangentLayout& layout = rig.scene.tangent_layout();
      CHECK(layout.on == on);
      const u32 imported = route == Route::alone ? rig.data.lod.mesh.vertices.size() : 0u;
      CHECK(rig.scene.extra_vertices == imported);
      const bool runs = on && route != Route::alone;
      CHECK((layout.runs_at != 0) == runs);
      CHECK((layout.words_at != 0) == runs);
      CHECK((layout.room_at != 0) == (on && route == Route::tile));
      if (on) {
        REQUIRE(rig.scene.extra.address != 0);
        CHECK(rig.scene.imported_streams() == rig.scene.extra.address + gfx::k_tangent_head_bytes);
      } else {
        CHECK(rig.scene.imported_streams() == rig.scene.extra.address);
        CHECK((rig.scene.extra.address != 0) == (route == Route::alone));
        CHECK(rig.data.tangents.runs.empty());
        CHECK(rig.data.tangents.words.empty());
      }
      if (route == Route::beside && !on) {
        CHECK(rig.scene.attributes.size ==
              u64{rig.data.lod.mesh.vertices.size()} * sizeof(geometry::VertexAttributes));
      }
      if (route == Route::tile) {
        const geometry::ClusterLodOptions& lod = rig.data.mesh_options.lod;
        const u64 before =
            sizeof(geometry::ClusterDesc) + sizeof(geometry::ClusterLodDesc) + sizeof(u32) +
            u64{lod.max_vertices} * (6 + sizeof(geometry::VertexAttributes)) +
            u64{lod.max_triangles} * sizeof(u32);
        CHECK(rig.scene.mesh_room().cluster_bytes ==
              before + (on ? u64{lod.max_vertices} * sizeof(u32) : 0u));
      }
      if (rig.scene.streamed()) {
        for (u32 page = 0; page < rig.scene.page_count(); ++page) {
          const GpuScene::PageStage stage = rig.scene.page_stage_layout(page);
          const geometry::ClusterPageDesc& desc = rig.data.pages.pages[page];
          const u64 before =
              (stage.triangles + u64{desc.triangle_count} * sizeof(u32) + 15) & ~u64{15};
          if (on) {
            CHECK(stage.tangents == before);
            CHECK(stage.total ==
                  ((before + u64{desc.vertex_count} * sizeof(u32) + 15) & ~u64{15}));
          } else {
            CHECK(stage.tangents == 0);
            CHECK(stage.total == before);
          }
        }
      }
    }
  }
  device.destroy();
}

// **What the asset states is what it draws, by whatever road it reached the scene.** Off, only the
// mesh read whole and alone is held to its file: the other four derive their frame from the UVs and
// draw the map's green the other way up, which is the engine as it was and what this case records.
// On, all five draw the author's.
TEST_CASE("scene tangents: a stated handedness is drawn by every route to the scene") {
  const test::TempDir tmp("scene_tangents_routes");
  const Patches patches{std::filesystem::path(tmp.native())};
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("device unavailable: " << error);
    return;
  }
  const std::string ddc = tmp.file("ddc");
  u32 ran = 0;
  for (const RasterMode mode : {RasterMode::Vertex, RasterMode::Hardware, RasterMode::RayTrace}) {
    for (const Route route : k_routes) {
      for (const bool on : {false, true}) {
        INFO(name_of(mode) << " path, " << name_of(route) << (on ? ", on" : ", off"));
        const ScopedSwitch scoped(on);
        CapturedFrame stated;
        CapturedFrame expected;
        {
          RouteRig rig;
          if (!rig.build(device, route, patches.files(true, ddc), mode)) {
            MESSAGE("not here: " << rig.error);
            break;
          }
          stated = rig.shot();
        }
        {
          RouteRig rig;
          REQUIRE(rig.build(device, route, patches.files(false, ddc), mode));
          expected = rig.shot();
        }
        ++ran;
        const Comparison c = compare(stated, expected);
        MESSAGE(name_of(mode) << " path, " << name_of(route) << (on ? ", on: " : ", off: ")
                              << c.both << " pixels, worst " << c.worst << " of 255, " << c.apart
                              << " more than 8 apart");
        CHECK(c.both > 3000);
        if (on || route == Route::alone) {
          // The facet's difference, bounded as imported_streams_tests.cpp bounds it for this patch.
          CHECK(c.worst <= 2);
        } else {
          CHECK(c.apart > c.both / 2);
        }
      }
    }
  }
  CHECK(ran > 0);
  device.destroy();
}

// A slot of the mesh room is used again: the mesh that comes after one with tangents and carries
// none derives its frame, and one that carries them after that draws them.
TEST_CASE("scene tangents: a room's slot used again draws the mesh it holds now") {
  const test::TempDir tmp("scene_tangents_slot");
  const Patches patches{std::filesystem::path(tmp.native())};
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("device unavailable: " << error);
    return;
  }
  const ScopedSwitch scoped(true);
  {
    RouteRig rig;
    if (!rig.build(device, Route::tile, patches.files(true, tmp.file("ddc")),
                   RasterMode::Vertex)) {
      MESSAGE("the vertex path is not here: " << rig.error);
      return;
    }
    const CapturedFrame first = rig.shot();
    const auto replace = [&rig](const std::string& path) {
      rig.hand_over(false);
      REQUIRE_MESSAGE(rig.renderer.retire_mesh(rig.scene.mesh_room().first_mesh, &rig.error),
                      rig.error);
      rig.admit(path);
      rig.hand_over(true);
      return rig.shot();
    };
    // The plain patch has the stated one's map and no tangents: the other relief.
    const Comparison plain = compare(first, replace(patches.plain));
    CHECK(plain.both > 3000);
    CHECK(plain.apart > plain.both / 2);
    const Comparison expected = compare(first, replace(patches.expected));
    CHECK(expected.both > 3000);
    CHECK(expected.worst <= 2);
    const Comparison again = compare(first, replace(patches.stated));
    CHECK(again.both > 3000);
    CHECK(again.worst == 0);
  }
  device.destroy();
}

// R204_PIN_OWED: the reference's two bounds, in pixels more than 8 codes apart, off the MESSAGE the
// case prints: at most the first with the switch on, at least the second with it off. Each is 0 and
// fails until it is measured.
constexpr u32 k_reference_apart_on_owed = 0;   // R204_PIN_OWED
constexpr u32 k_reference_apart_off_owed = 0;  // R204_PIN_OWED

// The reference path tracer reads the same words by the same function, so a frame is judged
// against a reference that draws the author's frame too.
TEST_CASE("scene tangents: the reference draws the stated handedness of a merged scene") {
  const test::TempDir tmp("scene_tangents_reference");
  const Patches patches{std::filesystem::path(tmp.native())};
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("device unavailable: " << error);
    return;
  }
  const std::string ddc = tmp.file("ddc");
  const auto trace = [&](bool draw_stated, ReferenceFrame& out) {
    RouteRig rig;
    if (!rig.build(device, Route::beside, patches.files(draw_stated, ddc), RasterMode::Hardware,
                   true) ||
        !reference_available(rig.resolved, device, &rig.error)) {
      MESSAGE("no reference here: " << rig.error);
      return false;
    }
    ReferenceRenderer reference;
    REQUIRE_MESSAGE(reference.create(device, rig.scene, rig.renderer, {}, &rig.error), rig.error);
    ReferenceSettings settings;
    settings.spp = 32;
    settings.max_bounces = 1;
    settings.pixel_center = true;
    REQUIRE_MESSAGE(reference.render(rig.camera(), settings, out, &rig.error), rig.error);
    reference.destroy();
    return true;
  };
  for (const bool on : {false, true}) {
    INFO((on ? "on" : "off"));
    const ScopedSwitch scoped(on);
    ReferenceFrame stated;
    ReferenceFrame expected;
    if (!trace(true, stated)) break;
    REQUIRE(trace(false, expected));
    REQUIRE(stated.color.size() == expected.color.size());
    u32 apart = 0;
    for (u32 p = 0; p < stated.width * stated.height; ++p) {
      int d = 0;
      for (u32 ch = 0; ch < 3; ++ch)
        d = std::max(d, std::abs(int{stated.color[p * 4 + ch]} - int{expected.color[p * 4 + ch]}));
      if (d > 8) ++apart;
    }
    MESSAGE("the reference, switch " << (on ? "on: " : "off: ") << apart << " of "
                                     << stated.width * stated.height
                                     << " pixels more than 8 apart");
    // One seed gives both the same samples, so what is left on is the facet's, and a share of the
    // pixels rather than none because a sample's direction follows its normal. Off, the relief is
    // turned over on most of the patch.
    const u32 bound = on ? k_reference_apart_on_owed : k_reference_apart_off_owed;
    CHECK_MESSAGE(bound != 0, "R204_PIN_OWED: fill the bound from the count above");
    if (on) {
      CHECK(apart <= bound);
    } else {
      CHECK(apart >= bound);
    }
  }
  device.destroy();
}
