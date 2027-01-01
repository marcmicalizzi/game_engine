// Scenes, camera paths and flythroughs (docs/plan/09-testing-profiling.md §9.4,
// docs/subsystems/renderer.md "Scenes, camera paths and flythroughs"). The cases in the first half
// need no device: the camera path's arithmetic, the terrain's height function, the scene file's
// grammar — its oldest spelling, placements on the ground, scatters, fits, content hashes and the
// overlay — and the percentiles a run is summarized by. The second half flies a small scene built
// here (a terrain with a ridge, cubes hidden behind it, a path that rises over it) and holds the
// two properties the corpus leans on: the same path gives the same visible pairs frame by frame,
// and occlusion culling changes no pixel anywhere on it while it does cull the hidden cubes.
#include "test_device.h"

#include <core/base/macros.h>
#include <core/json/json.h>
#include <core/json/json_value.h>
#include <core/math/math.h>
#include <core/memory/memory.h>
#include <core/platform/thread.h>
#include <core/schema/json_reflect.h>
#include <core/schema/type_info.h>
#include <core/time/time.h>
#include <domain/assets/gltf.h>
#include <domain/geometry/cluster.h>
#include <domain/geometry/cluster_lod.h>
#include <domain/gfx/cluster_cull.h>
#include <domain/gfx/device.h>
#include <domain/gfx/path_trace.h>
#include <domain/gfx/visibility_resolve.h>
#include <domain/scene_gen/scene_gen.h>
#include <domain/texture/texture_build.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/camera_path.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/caster_volume.h>
#include <systems/renderer/flythrough.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/lighting.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/terrain.h>
#include <systems/renderer/terrain_materials.h>
#include <systems/renderer/view_set.h>

#include <doctest/doctest.h>
#include <test_clocks.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <span>
#include <string>
#include <thread>
#include <vector>

using namespace engine;
using namespace engine::renderer;

namespace {

void put_u32(std::vector<u8>& out, u32 v) {
  for (u32 i = 0; i < 4; ++i)
    out.push_back(static_cast<u8>((v >> (8 * i)) & 0xffu));
}

void put_f32(std::vector<u8>& out, f32 v) {
  u32 bits = 0;
  std::memcpy(&bits, &v, 4);
  put_u32(out, bits);
}

std::string n(u32 v) { return std::to_string(v); }

// A unit cube as a GLB with normals, one material and 12 triangles wound counter-clockwise seen
// from outside: the renderer tests' fixture, minus the morph target.
bool write_cube_glb(const std::string& path, bool tangent = false) {
  const Vec3 normals[6] = {Vec3{1, 0, 0},  Vec3{-1, 0, 0}, Vec3{0, 1, 0},
                           Vec3{0, -1, 0}, Vec3{0, 0, 1},  Vec3{0, 0, -1}};
  const Vec3 tangents[6] = {Vec3{0, 1, 0}, Vec3{0, 1, 0}, Vec3{0, 0, 1},
                            Vec3{0, 0, 1}, Vec3{1, 0, 0}, Vec3{1, 0, 0}};
  std::vector<u8> bin;
  for (u32 f = 0; f < 6; ++f) {
    const Vec3 nrm = normals[f];
    const Vec3 t = tangents[f];
    const Vec3 b = cross(nrm, t);
    const Vec3 corners[4] = {nrm * 0.5f - t * 0.5f - b * 0.5f, nrm * 0.5f + t * 0.5f - b * 0.5f,
                             nrm * 0.5f + t * 0.5f + b * 0.5f, nrm * 0.5f - t * 0.5f + b * 0.5f};
    for (const Vec3& c : corners) {
      put_f32(bin, c.x);
      put_f32(bin, c.y);
      put_f32(bin, c.z);
    }
  }
  const u32 normal_offset = static_cast<u32>(bin.size());
  for (u32 f = 0; f < 6; ++f) {
    for (u32 c = 0; c < 4; ++c) {
      put_f32(bin, normals[f].x);
      put_f32(bin, normals[f].y);
      put_f32(bin, normals[f].z);
    }
  }
  const u32 index_offset = static_cast<u32>(bin.size());
  for (u32 f = 0; f < 6; ++f) {
    const u32 base = f * 4;
    const u32 tris[6] = {base, base + 1, base + 2, base, base + 2, base + 3};
    for (const u32 i : tris)
      put_u32(bin, i);
  }
  const u32 index_bytes = static_cast<u32>(bin.size()) - index_offset;
  // With `tangent`, the file states a TANGENT stream (VEC4, the face's tangent and +1), which G2
  // reads: its cache key takes G2's tag and its bytes' hash does not.
  const u32 tangent_offset = static_cast<u32>(bin.size());
  if (tangent) {
    for (u32 f = 0; f < 6; ++f) {
      for (u32 c = 0; c < 4; ++c) {
        put_f32(bin, tangents[f].x);
        put_f32(bin, tangents[f].y);
        put_f32(bin, tangents[f].z);
        put_f32(bin, 1.0f);
      }
    }
  }
  const std::string tangent_attribute = tangent ? ",\"TANGENT\":3" : "";
  const std::string tangent_accessor =
      tangent ? ",{\"bufferView\":3,\"componentType\":5126,\"count\":24,\"type\":\"VEC4\"}" : "";
  const std::string tangent_view =
      tangent ? ",{\"buffer\":0,\"byteOffset\":" + n(tangent_offset) +
                    ",\"byteLength\":" + n(static_cast<u32>(bin.size()) - tangent_offset) + "}"
              : "";
  std::string json =
      "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],"
      "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"NORMAL\":1" +
      tangent_attribute +
      "},"
      "\"indices\":2,\"material\":0}]}],"
      "\"materials\":[{\"pbrMetallicRoughness\":{\"baseColorFactor\":[0.8,0.5,0.2,1],"
      "\"metallicFactor\":0,\"roughnessFactor\":0.6}}],"
      "\"accessors\":["
      "{\"bufferView\":0,\"componentType\":5126,\"count\":24,\"type\":\"VEC3\","
      "\"min\":[-0.5,-0.5,-0.5],\"max\":[0.5,0.5,0.5]},"
      "{\"bufferView\":1,\"componentType\":5126,\"count\":24,\"type\":\"VEC3\"},"
      "{\"bufferView\":2,\"componentType\":5125,\"count\":36,\"type\":\"SCALAR\"}" +
      tangent_accessor +
      "],"
      "\"bufferViews\":["
      "{\"buffer\":0,\"byteOffset\":0,\"byteLength\":" +
      n(normal_offset) + "},{\"buffer\":0,\"byteOffset\":" + n(normal_offset) +
      ",\"byteLength\":" + n(index_offset - normal_offset) +
      "},{\"buffer\":0,\"byteOffset\":" + n(index_offset) + ",\"byteLength\":" + n(index_bytes) +
      "}" + tangent_view + "],\"buffers\":[{\"byteLength\":" + n(static_cast<u32>(bin.size())) +
      "}]}";
  while (json.size() % 4 != 0)
    json += ' ';
  std::vector<u8> glb;
  put_u32(glb, 0x46546c67u);  // "glTF"
  put_u32(glb, 2u);
  put_u32(glb, static_cast<u32>(12 + 8 + json.size() + 8 + bin.size()));
  put_u32(glb, static_cast<u32>(json.size()));
  put_u32(glb, 0x4e4f534au);  // "JSON"
  glb.insert(glb.end(), json.begin(), json.end());
  put_u32(glb, static_cast<u32>(bin.size()));
  put_u32(glb, 0x004e4942u);  // "BIN\0"
  glb.insert(glb.end(), bin.begin(), bin.end());
  std::ofstream f(path, std::ios::binary);
  if (!f.is_open()) return false;
  f.write(reinterpret_cast<const char*>(glb.data()), static_cast<std::streamsize>(glb.size()));
  return f.good();
}

// Two flat grids of 24 x 24 quads side by side, x < 0 and x > 0, as two primitives with a
// material each: a mesh with a real DAG (nine or ten leaves a primitive, and the levels above
// them) whose every cluster's material can be told from where its vertices are.
bool write_two_material_glb(const std::string& path) {
  constexpr u32 k_quads = 24;
  constexpr u32 k_side = k_quads + 1;
  constexpr u32 k_vertices = k_side * k_side;
  constexpr u32 k_indices = k_quads * k_quads * 6;
  std::vector<u8> bin;
  u32 position_offset[2] = {};
  u32 normal_offset[2] = {};
  u32 index_offset[2] = {};
  for (u32 p = 0; p < 2; ++p) {
    const f32 x0 = p == 0 ? -2.05f : 0.05f;
    position_offset[p] = static_cast<u32>(bin.size());
    for (u32 z = 0; z < k_side; ++z) {
      for (u32 x = 0; x < k_side; ++x) {
        put_f32(bin, x0 + 2.0f * static_cast<f32>(x) / k_quads);
        put_f32(bin, 0.0f);
        put_f32(bin, -1.0f + 2.0f * static_cast<f32>(z) / k_quads);
      }
    }
    normal_offset[p] = static_cast<u32>(bin.size());
    for (u32 v = 0; v < k_vertices; ++v) {
      put_f32(bin, 0.0f);
      put_f32(bin, 1.0f);
      put_f32(bin, 0.0f);
    }
    index_offset[p] = static_cast<u32>(bin.size());
    for (u32 z = 0; z < k_quads; ++z) {
      for (u32 x = 0; x < k_quads; ++x) {
        const u32 a = z * k_side + x;
        for (const u32 i : {a, a + k_side, a + 1, a + 1, a + k_side, a + k_side + 1})
          put_u32(bin, i);
      }
    }
  }
  const u32 position_bytes = k_vertices * 12;
  const u32 index_bytes = k_indices * 4;
  std::string views;
  std::string accessors;
  for (u32 p = 0; p < 2; ++p) {
    const f32 x0 = p == 0 ? -2.05f : 0.05f;
    if (p != 0) {
      views += ",";
      accessors += ",";
    }
    views += "{\"buffer\":0,\"byteOffset\":" + n(position_offset[p]) +
             ",\"byteLength\":" + n(position_bytes) +
             "},{\"buffer\":0,\"byteOffset\":" + n(normal_offset[p]) +
             ",\"byteLength\":" + n(position_bytes) +
             "},{\"buffer\":0,\"byteOffset\":" + n(index_offset[p]) +
             ",\"byteLength\":" + n(index_bytes) + "}";
    accessors += "{\"bufferView\":" + n(p * 3) +
                 ",\"componentType\":5126,\"count\":" + n(k_vertices) +
                 ",\"type\":\"VEC3\",\"min\":[" + std::to_string(x0) + ",0,-1],\"max\":[" +
                 std::to_string(x0 + 2.0f) + ",0,1]},{\"bufferView\":" + n(p * 3 + 1) +
                 ",\"componentType\":5126,\"count\":" + n(k_vertices) +
                 ",\"type\":\"VEC3\"},{\"bufferView\":" + n(p * 3 + 2) +
                 ",\"componentType\":5125,\"count\":" + n(k_indices) + ",\"type\":\"SCALAR\"}";
  }
  std::string json =
      "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],"
      "\"meshes\":[{\"primitives\":["
      "{\"attributes\":{\"POSITION\":0,\"NORMAL\":1},\"indices\":2,\"material\":0},"
      "{\"attributes\":{\"POSITION\":3,\"NORMAL\":4},\"indices\":5,\"material\":1}]}],"
      "\"materials\":[{\"pbrMetallicRoughness\":{\"baseColorFactor\":[0.8,0.5,0.2,1]}},"
      "{\"pbrMetallicRoughness\":{\"baseColorFactor\":[0.2,0.5,0.8,1]}}],"
      "\"accessors\":[" +
      accessors + "],\"bufferViews\":[" + views +
      "],\"buffers\":[{\"byteLength\":" + n(static_cast<u32>(bin.size())) + "}]}";
  while (json.size() % 4 != 0)
    json += ' ';
  std::vector<u8> glb;
  put_u32(glb, 0x46546c67u);  // "glTF"
  put_u32(glb, 2u);
  put_u32(glb, static_cast<u32>(12 + 8 + json.size() + 8 + bin.size()));
  put_u32(glb, static_cast<u32>(json.size()));
  put_u32(glb, 0x4e4f534au);  // "JSON"
  glb.insert(glb.end(), json.begin(), json.end());
  put_u32(glb, static_cast<u32>(bin.size()));
  put_u32(glb, 0x004e4942u);  // "BIN\0"
  glb.insert(glb.end(), bin.begin(), bin.end());
  std::ofstream f(path, std::ios::binary);
  if (!f.is_open()) return false;
  f.write(reinterpret_cast<const char*>(glb.data()), static_cast<std::streamsize>(glb.size()));
  return f.good();
}

bool write_text(const std::string& path, const std::string& text) {
  std::ofstream f(path, std::ios::binary);
  f << text;
  return f.good();
}

std::string slashes(const std::filesystem::path& p) {
  std::string s = p.string();
  for (char& c : s) {
    if (c == '\\') c = '/';
  }
  return s;
}

bool near(f32 a, f32 b, f32 eps = 1e-4f) { return std::fabs(a - b) <= eps; }
bool near(const Vec3& a, const Vec3& b, f32 eps = 1e-4f) {
  return near(a.x, b.x, eps) && near(a.y, b.y, eps) && near(a.z, b.z, eps);
}
// A camera's position is a world position (ADR-0053); the paths here are by the origin.
bool near(const WorldPos& a, const Vec3& b, f32 eps = 1e-4f) {
  return near(relative(a, WorldPos::origin()), b, eps);
}
bool near(const WorldPos& a, const WorldPos& b, f64 eps = 1e-4) { return length(a - b) <= eps; }

// The small world the GPU cases fly over: a 64 m terrain with an 8 m ridge across it at z = 0,
// three cubes (fitted to 3 m) standing on the ground 8 m behind it, and a camera that holds low
// behind the ridge for a quarter of a second and then rises over it. From the low eye the cubes
// sit 4 degrees up and the ridge 25, so they are hidden; from the high one they are in view.
constexpr const char* k_scene_json = R"({
  "format": "engine.scene.v1",
  "name": "ridge-and-cubes",
  "meshes": [{"name": "cube", "path": "cube.glb", "fit": {"height": 3}}],
  "instances": [
    {"mesh": 0, "translation": [-6, 0, -8], "ground": true},
    {"mesh": 0, "translation": [0, 0, -8], "ground": true, "yaw_deg": 30},
    {"mesh": 0, "translation": [6, 0, -8], "ground": true}
  ],
  "terrain": {
    "size": 65, "extent": 32, "seed": 3, "dune_height": 0.3, "dune_wavelength": 8,
    "ridges": [{"from": [-30, 0], "to": [30, 0], "height": 8, "width": 6, "roughness": 0.1}]
  }
})";

constexpr const char* k_path_json = R"({
  "format": "engine.camera-path.v1",
  "name": "over-the-ridge",
  "interpolation": "Smooth",
  "fps": 24,
  "keys": [
    {"time": 0, "position": [0, 1.5, 14], "ground": true, "target": [0, 2, -8]},
    {"time": 0.25, "position": [0, 1.5, 14], "ground": true, "target": [0, 2, -8]},
    {"time": 1.0, "position": [0, 14, 7], "target": [0, 1, -8]}
  ],
  "markers": [{"frame": 3, "name": "hidden"}, {"frame": 24, "name": "in view"}]
})";

struct World {
  test::TempDir tmp{"engine_renderer_flythrough"};
  std::string scene_file;
  SceneDesc desc;
  std::string error;

  bool write() {
    const std::filesystem::path dir = tmp.native();
    scene_file = slashes(dir / "scene.json");
    if (!write_cube_glb(slashes(dir / "cube.glb")) || !write_text(scene_file, k_scene_json)) {
      error = "cannot write the fixture";
      return false;
    }
    if (!read_scene_file(scene_file, desc, error)) return false;
    desc.ddc = slashes(dir / "ddc");
    return true;
  }
};

struct Gpu {
  gfx::Device device;
  std::string why;
  bool ok = false;
  Gpu() {
    std::string error;
    if (!device.create(renderer_test::device_options(), &error)) {
      why = "no Vulkan device: " + error;
      return;
    }
    if (!device.features().buffer_int64_atomics) {
      why = std::string(device.adapter().name) + " has no 64-bit buffer atomics";
      return;
    }
    ok = true;
  }
};

struct Rig {
  SceneData data;
  ResolvedSettings resolved;
  GpuScene scene;
  SceneRenderer renderer;
  std::string error;

  bool build(const gfx::Device& device, const SceneDesc& desc, const RenderSettings& settings,
             u32 width, u32 height, u8 frame_priority = 0) {
    if (!load_scene(desc, data, error)) return false;
    resolve_settings(settings, device.features(), &data, resolved);
    if (check_availability(resolved, device.features()) != RenderAvailability::Ok) {
      error = "unavailable";
      return false;
    }
    if (!scene.create(device, data, resolved, &error)) return false;
    SceneRenderer::Desc rd;
    rd.width = width;
    rd.height = height;
    rd.frame_priority = frame_priority;
    return renderer.create(device, scene, resolved, rd, &error);
  }
};

// The path flown the way a benchmark flies it — frames kept in flight, `Stats::last` read after
// every `begin_frame()`, and the frames in flight drained at the end — returning each frame's
// visible pairs in path order. `frames_seen` is the frame index of each record in arrival order.
bool fly(Rig& rig, const CameraPath& path, Vector<u32>& pairs, Vector<u64>& frames_seen,
         std::string& error) {
  const u32 frames = path.frame_count();
  pairs.assign(frames, ~u32{0});
  frames_seen.clear();
  rig.renderer.reset_stats();
  u64 folded = rig.renderer.stats().folded;
  constexpr u32 k_drain = 2;  // SceneRenderer::Desc::frames_in_flight
  for (u32 i = 0; i < frames + k_drain; ++i) {
    rig.renderer.begin_frame();
    const Stats& stats = rig.renderer.stats();
    if (stats.folded != folded) {
      folded = stats.folded;
      if (stats.last.submission < frames) {
        pairs[static_cast<u32>(stats.last.submission)] = stats.last.visible_pairs();
        frames_seen.push_back(stats.last.frame);
      }
    }
    FrameDesc frame;
    const u32 f = i < frames ? i : frames - 1;
    frame.camera = camera_path_frame(path, f, frames);
    frame.frame_index = f;
    if (rig.renderer.submit_frame(frame, &error) == 0) return false;
  }
  rig.renderer.wait_idle();
  return true;
}

}  // namespace

TEST_CASE("camera path: keys are hit exactly, and linear and smooth differ only between them") {
  const char* text = R"({"name":"p","interpolation":"Linear","fps":10,"znear":0.25,
    "keys":[{"time":0,"position":[0,0,0],"target":[0,0,-10],"fov_deg":50},
            {"time":1,"position":[10,0,0],"target":[10,0,-10],"fov_deg":70},
            {"time":3,"position":[10,0,20],"rotation":[0,0,0,1],"fov_deg":70}],
    "markers":[{"frame":30,"name":"end"}]})";
  CameraPath path;
  std::string error;
  REQUIRE_MESSAGE(parse_camera_path(text, nullptr, path, error), error);
  CHECK(path.frame_count() == 31);
  CHECK(path.duration() == doctest::Approx(3.0));
  CHECK(path.znear == doctest::Approx(0.25f));
  CHECK(path.hash != 0);
  // An orientation key becomes a point 100 m ahead of it, down -z.
  CHECK(near(path.keys[2].target, Vec3{10, 0, -80}));
  const Camera half = sample_camera_path(path, 0.5);
  CHECK(near(half.position, Vec3{5, 0, 0}));
  CHECK(near(half.fov_y, radians(60.0f)));
  // Frame f of the native count is time f / fps.
  CHECK(near(camera_path_frame(path, 5, path.frame_count()).position, Vec3{5, 0, 0}));
  CHECK(near(camera_path_frame(path, 30, path.frame_count()).position, Vec3{10, 0, 20}));

  CameraPath smooth;
  std::string smooth_text = text;
  smooth_text.replace(smooth_text.find("Linear"), 6, "Smooth");
  REQUIRE_MESSAGE(parse_camera_path(smooth_text, nullptr, smooth, error), error);
  for (const CameraPathKey& key : smooth.keys) {
    const Camera at = sample_camera_path(smooth, key.time);
    CHECK(near(at.position, key.position));
    CHECK(near(at.target, key.target));
  }
  // Between the keys the cubic leaves the straight line, because it has to arrive at the second
  // key already turning towards the third.
  CHECK(std::fabs(sample_camera_path(smooth, 0.5).position.z) > 0.01);
  // Past either end the camera holds.
  CHECK(near(sample_camera_path(smooth, -1.0).position, Vec3{0, 0, 0}));
  CHECK(near(sample_camera_path(smooth, 9.0).position, Vec3{10, 0, 20}));

  // What is refused, each with a sentence.
  CHECK_FALSE(parse_camera_path(R"({"keys":[]})", nullptr, path, error));
  CHECK_FALSE(
      parse_camera_path(R"({"keys":[{"time":1,"position":[0,0,0]},{"time":1,"position":[1,0,0]}]})",
                        nullptr, path, error));
  CHECK(error.find("increase") != std::string::npos);
  CHECK_FALSE(parse_camera_path(R"({"keys":[{"time":0,"position":[0,0,0],"ground":true}]})",
                                nullptr, path, error));
  CHECK(error.find("terrain") != std::string::npos);
  CHECK_FALSE(parse_camera_path(
      R"({"keys":[{"time":0,"position":[0,0,0]}],"markers":[{"frame":5,"name":"late"}]})", nullptr,
      path, error));
  CHECK_FALSE(parse_camera_path(R"({"keys":[{"time":0,"position":[0,0,0],"bogus":1}]})", nullptr,
                                path, error));
}

TEST_CASE("terrain: the height is a function of the fields, and the hash names them") {
  TerrainDesc desc;
  desc.enabled = true;
  desc.size = 33;
  desc.extent = 100.0f;
  desc.seed = 7;
  desc.dune_height = 2.0f;
  desc.ridges.push_back(TerrainRidge{Vec2{-50, 0}, Vec2{50, 0}, 30.0f, 20.0f, 0.0f});
  desc.basins.push_back(TerrainBasin{Vec2{0, 60}, 25.0f, 6.0f});
  // Deterministic, and the features are where the fields put them: the ridge's crest stands at
  // its height over the (damped) dunes, the basin's floor at its depth under them.
  CHECK(terrain_height(desc, 3.0f, 4.0f) == terrain_height(desc, 3.0f, 4.0f));
  CHECK(terrain_height(desc, 0.0f, 0.0f) > 25.0f);
  CHECK(terrain_height(desc, 0.0f, 0.0f) < 36.0f);
  CHECK(terrain_height(desc, 0.0f, 60.0f) < -4.0f);
  CHECK(std::fabs(terrain_height(desc, 80.0f, -80.0f)) < 3.0f);  // dunes alone
  CHECK(terrain_material(desc, 0.0f, 0.0f) == 1u);               // rock
  CHECK(terrain_material(desc, 0.0f, 60.0f) == 3u);              // the basin's floor
  CHECK(terrain_material(desc, 80.0f, -80.0f) == 0u);            // sand
  // The dunes are dunes: over a few wavelengths away from every feature the ground moves by a
  // good part of `dune_height`, and it is not one plane.
  f32 lo = 1e30f;
  f32 hi = -1e30f;
  for (u32 i = 0; i < 200; ++i) {
    const f32 h = terrain_height(desc, -100.0f + static_cast<f32>(i), -90.0f);
    lo = std::min(lo, h);
    hi = std::max(hi, h);
  }
  MESSAGE("dune relief over 200 m: " << lo << " .. " << hi);
  CHECK(hi - lo > 0.5f * desc.dune_height);
  const u64 hash = terrain_hash(desc);
  TerrainDesc other = desc;
  other.seed = 8;
  CHECK(terrain_hash(other) != hash);
  other = desc;
  other.ridges[0].height = 31.0f;
  CHECK(terrain_hash(other) != hash);
  CHECK(terrain_hash(desc) == hash);

  Vector<Vec3> positions;
  Vector<u32> indices;
  Vector<Vec2> uvs;
  std::string error;
  REQUIRE(build_terrain_mesh(desc, positions, indices, uvs, &error));
  CHECK(positions.size() == 33u * 33u);
  CHECK(indices.size() == 32u * 32u * 6u);
  CHECK(near(positions[0], Vec3{-100, terrain_height(desc, -100, -100), -100}));
  // Counter-clockwise seen from +y: the first triangle's normal points up.
  const Vec3 a = positions[indices[0]];
  const Vec3 b = positions[indices[1]];
  const Vec3 c = positions[indices[2]];
  CHECK(cross(b - a, c - a).y > 0.0f);
  desc.size = 1;
  CHECK_FALSE(build_terrain_mesh(desc, positions, indices, uvs, &error));
}

TEST_CASE("terrain: a sampler's heights are the direct function's and the mesh's, bit for bit") {
  // The scene read, the ruins it assembles and a camera path ask the ground through one
  // `TerrainSampler` rather than `terrain_height`, which draws the dune field on every call; a
  // height that moved by one ulp would move a building's base centimetre and every hash pinned on
  // it, so the two are compared as bits over a grid that crosses a ridge, a basin and plain dunes,
  // and against the mesh's own vertices.
  TerrainDesc desc;
  desc.enabled = true;
  desc.size = 65;
  desc.extent = 120.0f;
  desc.seed = 23;
  desc.dune_height = 8.0f;
  desc.dune_wavelength = 110.0f;
  desc.ridges.push_back(TerrainRidge{Vec2{-100, 20}, Vec2{90, -30}, 55.0f, 40.0f, 0.2f});
  desc.basins.push_back(TerrainBasin{Vec2{30, 60}, 45.0f, 9.0f});
  const TerrainSampler sampler(desc);
  u32 differing = 0;
  for (i32 zi = -60; zi <= 60; ++zi) {
    for (i32 xi = -60; xi <= 60; ++xi) {
      const f32 x = static_cast<f32>(xi) * 2.1f + 0.37f;
      const f32 z = static_cast<f32>(zi) * 1.9f - 0.61f;
      differing +=
          std::bit_cast<u32>(sampler.height(x, z)) != std::bit_cast<u32>(terrain_height(desc, x, z))
              ? 1u
              : 0u;
      differing += std::bit_cast<u32>(sampler.ridge_weight(x, z)) !=
                           std::bit_cast<u32>(terrain_ridge_weight(desc, x, z))
                       ? 1u
                       : 0u;
      differing += std::bit_cast<u32>(sampler.basin_weight(x, z)) !=
                           std::bit_cast<u32>(terrain_basin_weight(desc, x, z))
                       ? 1u
                       : 0u;
    }
  }
  CHECK(differing == 0u);
  Vector<Vec3> positions;
  Vector<u32> indices;
  Vector<Vec2> uvs;
  std::string error;
  REQUIRE(build_terrain_mesh(desc, positions, indices, uvs, &error));
  u32 off_mesh = 0;
  for (const Vec3& p : positions)
    off_mesh += std::bit_cast<u32>(sampler.height(p.x, p.z)) != std::bit_cast<u32>(p.y) ? 1u : 0u;
  CHECK(off_mesh == 0u);
}

TEST_CASE("terrain: the ground's maps are its surface, blended across each feature's edge") {
  // The terrain's colour is a function of the point, baked into two maps over its UVs, and no
  // longer a material voted per cluster (terrain.h, `terrain_surface`;
  // docs/experiments/second-interactive-session-2026-09-25.md): well inside a feature the surface
  // is that material's own values, across a feature's edge it changes over a band rather than at
  // a line, and every texel of the maps is the surface at the texel's centre.
  TerrainDesc desc;
  desc.enabled = true;
  desc.size = 33;
  desc.extent = 100.0f;
  desc.seed = 7;
  desc.dune_height = 2.0f;
  desc.ridges.push_back(TerrainRidge{Vec2{-50, 0}, Vec2{50, 0}, 30.0f, 20.0f, 0.0f});
  desc.basins.push_back(TerrainBasin{Vec2{0, 60}, 25.0f, 6.0f});
  const TerrainSampler field(desc);
  const TerrainSurface rock = terrain_surface(field, 0.0f, 0.0f);
  const TerrainSurface floor = terrain_surface(field, 0.0f, 60.0f);
  const TerrainSurface sand = terrain_surface(field, 80.0f, -80.0f);
  CHECK(near(rock.albedo, Vec3{0.47f, 0.39f, 0.32f}));
  CHECK(rock.roughness == doctest::Approx(0.78f));
  CHECK(near(floor.albedo, Vec3{0.36f, 0.40f, 0.22f}));
  CHECK(floor.roughness == doctest::Approx(0.85f));
  CHECK(near(sand.albedo, Vec3{0.84f, 0.69f, 0.47f}));
  CHECK(sand.roughness == doctest::Approx(0.92f));
  // From the ridge's crest out to the plain in 5 cm steps: the colour goes all the way from rock
  // to sand, and no step moves it by more than a small part of that.
  f32 largest_step = 0.0f;
  TerrainSurface previous = terrain_surface(field, 0.0f, 0.0f);
  for (u32 i = 1; i <= 400; ++i) {
    const TerrainSurface s = terrain_surface(field, 0.0f, -0.05f * static_cast<f32>(i));
    largest_step = std::max(largest_step, std::fabs(s.albedo.x - previous.albedo.x));
    previous = s;
  }
  CHECK(near(previous.albedo, sand.albedo, 1e-3f));
  MESSAGE("largest step of the red channel over 5 cm across the ridge's edge: " << largest_step);
  // Of a change of 0.37, which a border would make in one step. The band is 1.4 m wide on this
  // 20 m ridge and the smoothstep's steepest slope 1.5 times the band's mean, so about 0.02.
  CHECK(largest_step < 0.05f);

  const u32 side = terrain_map_side(desc);
  CHECK(side == 32u);
  Vector<u8> base_color;
  Vector<u8> metallic_roughness;
  bake_terrain_maps(desc, side, base_color, metallic_roughness);
  REQUIRE(base_color.size() == side * side * 4);
  REQUIRE(metallic_roughness.size() == side * side * 4);
  u32 wrong = 0;
  for (u32 row = 0; row < side; ++row) {
    for (u32 col = 0; col < side; ++col) {
      const f32 x = -desc.extent + 2.0f * desc.extent * (static_cast<f32>(col) + 0.5f) / side;
      const f32 z = -desc.extent + 2.0f * desc.extent * (static_cast<f32>(row) + 0.5f) / side;
      const TerrainSurface s = terrain_surface(field, x, z);
      const u32 o = (row * side + col) * 4;
      wrong += base_color[o] != texture::linear_to_srgb8(s.albedo.x) ? 1u : 0u;
      wrong += base_color[o + 2] != texture::linear_to_srgb8(s.albedo.z) ? 1u : 0u;
      wrong += base_color[o + 3] != 255 ? 1u : 0u;
      wrong += metallic_roughness[o] != 255 ? 1u : 0u;
      wrong += metallic_roughness[o + 1] != static_cast<u8>(s.roughness * 255.0f + 0.5f) ? 1u : 0u;
      wrong += metallic_roughness[o + 2] != 0 ? 1u : 0u;
    }
  }
  CHECK(wrong == 0u);
}

TEST_CASE(
    "scene file: the oldest spelling reads as it did; the new one grounds, scatters and fits") {
  const test::TempDir tmp("engine_renderer_scene_file");
  const std::filesystem::path dir = tmp.native();
  REQUIRE(write_cube_glb(slashes(dir / "cube.glb")));

  // The spelling engine-view's own tests have always written.
  const std::string old_file = slashes(dir / "old.json");
  REQUIRE(
      write_text(old_file,
                 R"({"meshes":[{"path":"cube.glb"}],"instances":[{"mesh":0,"translation":[-1,0,0]},
      {"mesh":0,"translation":[1,0,0],"rotation":[0,0,0,1],"scale":[1,2,1],
       "animation":{"phase":0.25}}]})"));
  SceneDesc old_desc;
  std::string error;
  REQUIRE_MESSAGE(read_scene_file(old_file, old_desc, error), error);
  REQUIRE(old_desc.meshes.size() == 1);
  CHECK(old_desc.meshes[0] == slashes(dir / "cube.glb"));
  REQUIRE(old_desc.instances.size() == 2);
  CHECK(near(old_desc.instances[1].transform.scale, Vec3{1, 2, 1}));
  CHECK(old_desc.instances[1].animation.play);
  CHECK(old_desc.instances[1].animation.phase == doctest::Approx(0.25f));
  CHECK(old_desc.instances[1].animation.lod_bias == 1.0f);  // A44: absent, the rule alone
  CHECK_FALSE(old_desc.instances[0].animation.play);

  // A44: the animation tier's bias is read, and refused outside [0, 64] with its instance named.
  const std::string biased = slashes(dir / "biased.json");
  REQUIRE(write_text(biased, R"({"meshes":[{"path":"cube.glb"}],"instances":[
      {"mesh":0,"animation":{"lod_bias":4}},{"mesh":0,"animation":{"lod_bias":0}}]})"));
  SceneDesc biased_desc;
  REQUIRE_MESSAGE(read_scene_file(biased, biased_desc, error), error);
  CHECK(biased_desc.instances[0].animation.lod_bias == 4.0f);
  CHECK(biased_desc.instances[1].animation.lod_bias == 0.0f);
  const std::string wild = slashes(dir / "wild.json");
  REQUIRE(write_text(wild, R"({"meshes":[{"path":"cube.glb"}],"instances":[
      {"mesh":0,"animation":{"lod_bias":65}}]})"));
  SceneDesc wild_desc;
  CHECK_FALSE(read_scene_file(wild, wild_desc, error));
  CHECK(error.find("lod_bias") != std::string::npos);
  CHECK(error.find("instance 0") != std::string::npos);
  CHECK_FALSE(old_desc.terrain.enabled);
  CHECK(old_desc.file_hash != 0);
  CHECK(old_desc.camera_path.empty());  // a scene that names no path: the orbit

  // A typo is an error with the field's path, not a placement that quietly floats.
  const std::string typo = slashes(dir / "typo.json");
  REQUIRE(write_text(typo, R"({"meshes":[{"path":"cube.glb"}],"instances":[{"grund":true}]})"));
  SceneDesc refused;
  CHECK_FALSE(read_scene_file(typo, refused, error));
  CHECK(error.find("grund") != std::string::npos);

  // The cube's own bytes, which the scene may name and the load then insists on; the cache's key
  // beside them is what the load records it was built from.
  u64 cube_hash = 0;
  u64 cube_key = 0;
  REQUIRE(assets::source_mesh_hash(slashes(dir / "cube.glb"), cube_key, cube_hash, &error));
  const std::string scene_file = slashes(dir / "scene.json");
  REQUIRE(write_text(scene_file, std::string(R"({"format":"engine.scene.v1","name":"t",
      "meshes":[{"name":"cube","path":"cube.glb","hash":")") +
                                     hash_hex(cube_hash) + R"(","fit":{"height":4}},
                {"name":"stand-in","path":"cube.glb","overlay":"00000000000000aa","fit":{"extent":2,"ground":false}}],
      "instances":[{"mesh":0,"translation":[10,1,-10],"ground":true,"yaw_deg":90},
                   {"mesh":1,"translation":[0,5,0]}],
      "scatters":[{"mesh":0,"center":[20,0,20],"radius_min":2,"radius_max":6,"count":5,"seed":9,
                   "scale_min":0.5,"scale_max":1.5}],
      "camera_path":"paths/over.json",
      "terrain":{"size":17,"extent":40,"seed":2,"ridges":[{"from":[-5,0],"to":[5,0],"height":6,"width":10}]}})"));
  SceneDesc desc;
  REQUIRE_MESSAGE(read_scene_file(scene_file, desc, error), error);
  CHECK(desc.name == "t");
  // The scene's own camera path, resolved against the scene file like a mesh path.
  CHECK(desc.camera_path == slashes(dir / "paths" / "over.json"));
  REQUIRE(desc.meshes.size() == 3);  // two files and the terrain, last
  CHECK(desc.meshes[2].empty());
  REQUIRE(desc.mesh_info.size() == 3);
  CHECK(desc.mesh_info[0].hash == cube_hash);
  CHECK(std::string(desc.mesh_info[1].origin) == "scene");
  CHECK(std::string(desc.mesh_info[2].origin) == "terrain");
  REQUIRE(desc.instances.size() == 2 + 5 + 1);
  const SceneInstance& grounded = desc.instances[0];
  // The file's translation is a `worldpos` (Instance version 3): it is the instance's f64 origin,
  // whole, and the float32 offset stays zero.
  CHECK(grounded.transform.position == Vec3{});
  CHECK(grounded.origin.x == 10.0);
  CHECK(grounded.origin.z == -10.0);
  CHECK(near(static_cast<f32>(grounded.origin.y),
             1.0f + terrain_height(desc.terrain, 10.0f, -10.0f)));
  CHECK(near(rotate(grounded.transform.rotation, Vec3{1, 0, 0}), Vec3{0, 0, -1}));
  for (u32 k = 2; k < 7; ++k) {
    // A scatter's centre is a `worldpos` (Scatter version 2): each instance's place is the centre
    // plus its float32 offset, added in f64, in `origin`, and the float32 offset stays zero.
    const WorldPos p = desc.instances[k].origin;
    CHECK(desc.instances[k].transform.position == Vec3{});
    const f64 r = std::sqrt((p.x - 20.0) * (p.x - 20.0) + (p.z - 20.0) * (p.z - 20.0));
    CHECK(r >= 2.0 - 1e-3);
    CHECK(r <= 6.0 + 1e-3);
    // On the ground at its whole millimetre, as a file's grounded instance is.
    const f32 x_mm = static_cast<f32>(static_cast<f64>(scene_gen::nearest_mm(p.x)) / 1000.0);
    const f32 z_mm = static_cast<f32>(static_cast<f64>(scene_gen::nearest_mm(p.z)) / 1000.0);
    CHECK(near(static_cast<f32>(p.y), terrain_height(desc.terrain, x_mm, z_mm)));
    CHECK(desc.instances[k].transform.scale.x >= 0.5f);
    CHECK(desc.instances[k].transform.scale.x <= 1.5f);
  }
  // Version 1's centre, two float32s, is refused with the field's path rather than read as
  // something else: a scatter's centre is three numbers now.
  const std::string old_scatter = slashes(dir / "old-scatter.json");
  REQUIRE(write_text(old_scatter, R"({"meshes":[{"path":"cube.glb"}],
      "scatters":[{"mesh":0,"center":[20,20],"radius_max":6,"count":5,"ground":false}]})"));
  SceneDesc refused_scatter;
  CHECK_FALSE(read_scene_file(old_scatter, refused_scatter, error));
  CHECK(error.find("center") != std::string::npos);
  CHECK(desc.instances[7].mesh == 2);
  // A second read places the scatter in exactly the same places.
  SceneDesc again;
  REQUIRE(read_scene_file(scene_file, again, error));
  for (u32 k = 0; k < desc.instances.size(); ++k) {
    CHECK(desc.instances[k].transform.position == again.instances[k].transform.position);
    CHECK(desc.instances[k].origin == again.instances[k].origin);
  }

  // Loading it fits both cubes: 4 m tall standing on its point, and 2 m wide centred on its own.
  desc.ddc = slashes(dir / "ddc");
  SceneData data;
  REQUIRE_MESSAGE(load_scene(desc, data, error), error);
  CHECK(data.sources[0].source_hash == cube_key);
  CHECK(data.sources[2].source_hash == terrain_hash(desc.terrain));
  CHECK(data.terrain.enabled);
  const gfx::InstanceDesc& tall = data.instances[0];
  CHECK(tall.scale_max == doctest::Approx(4.0f));
  // The instance's matrix with its translation from the world's origin (ADR-0053).
  const Vec3 base =
      transform_point(gfx::instance_matrix(tall, WorldEye{}), Vec3{0.0f, -0.5f, 0.0f});
  CHECK(near(base, relative(grounded.origin, WorldPos::origin()), 1e-3f));
  const gfx::InstanceDesc& wide = data.instances[1];
  CHECK(wide.scale_max == doctest::Approx(2.0f));
  CHECK(near(transform_point(gfx::instance_matrix(wide, WorldEye{}), Vec3{0, 0, 0}), Vec3{0, 5, 0},
             1e-3f));

  // A hash the bytes do not have is refused, naming both.
  SceneDesc wrong = desc;
  wrong.mesh_info[0].hash = cube_hash ^ 1u;
  SceneData refused_data;
  CHECK_FALSE(load_scene(wrong, refused_data, error));
  CHECK(error.find(hash_hex(cube_hash)) != std::string::npos);

  // The overlay: a manifest naming the stand-in's overlay hash puts that file in its place, and
  // the load then insists on the manifest's hash — which this file does not have, so it fails,
  // and the file that does is accepted.
  const std::string manifest = slashes(dir / "overlay.json");
  REQUIRE(write_text(manifest, R"({"format":"engine.scene-overlay.v1","entries":[
      {"hash":"00000000000000aa","path":"landmark.glb","name":"landmark"}]})"));
  REQUIRE(write_cube_glb(slashes(dir / "landmark.glb")));
  SceneFileOptions options;
  options.overlay = manifest;
  SceneDesc overlaid;
  REQUIRE_MESSAGE(read_scene_file(scene_file, options, overlaid, error), error);
  CHECK(std::string(overlaid.mesh_info[1].origin) == "overlay");
  CHECK(overlaid.meshes[1] == slashes(dir / "landmark.glb"));
  overlaid.ddc = slashes(dir / "ddc");
  SceneData overlaid_data;
  CHECK_FALSE(load_scene(overlaid, overlaid_data, error));
  CHECK(error.find("00000000000000aa") != std::string::npos);
  REQUIRE(write_text(manifest, std::string(R"({"entries":[{"hash":")") + hash_hex(cube_hash) +
                                   R"(","path":"landmark.glb"}]})"));
  SceneDesc by_hash;
  REQUIRE(read_scene_file(scene_file, options, by_hash, error));
  CHECK(std::string(by_hash.mesh_info[1].origin) == "scene");  // its overlay hash is not listed
  CHECK(parse_hash_hex(hash_hex(cube_hash), cube_hash));
  u64 bad = 0;
  CHECK_FALSE(parse_hash_hex("xyz", bad));
  CHECK_FALSE(parse_hash_hex("00000000000000AA", bad));
}

// A scene pins a mesh's bytes; the importer's tags are the cache key's. A file that states a
// tangent (a G2 reading) has a key that differs from its bytes' hash, and the scene that pins the
// bytes loads it, while one that pins anything else, the key included, is refused naming both.
// Before the split the pin was compared with the key, and the desert overlook stopped loading.
TEST_CASE("scene file: a pin names the bytes, not the importer's key") {
  const test::TempDir tmp("engine_renderer_scene_pin");
  const std::filesystem::path dir = tmp.native();
  REQUIRE(write_cube_glb(slashes(dir / "tangent.glb"), true));
  std::string error;
  u64 key = 0;
  u64 bytes = 0;
  REQUIRE_MESSAGE(assets::source_mesh_hash(slashes(dir / "tangent.glb"), key, bytes, &error),
                  error);
  REQUIRE(key != bytes);  // the file states a tangent, so its key carries G2's tag
  for (const bool pin_bytes : {true, false}) {
    CAPTURE(pin_bytes);
    const u64 pin = pin_bytes ? bytes : key;
    const std::string scene_file = slashes(dir / "scene.json");
    REQUIRE(write_text(scene_file, std::string(R"({"format":"engine.scene.v1","name":"pin",
        "meshes":[{"name":"cube","path":"tangent.glb","hash":")") +
                                       hash_hex(pin) + R"("}],
        "instances":[{"mesh":0,"translation":[0,0,0]}]})"));
    SceneDesc desc;
    REQUIRE_MESSAGE(read_scene_file(scene_file, desc, error), error);
    REQUIRE(!desc.mesh_info.empty());
    CHECK(desc.mesh_info[0].hash == pin);
    desc.ddc = slashes(dir / "ddc");
    SceneData data;
    if (pin_bytes) {
      REQUIRE_MESSAGE(load_scene(desc, data, error), error);
      REQUIRE(!data.sources.empty());
      CHECK(data.sources[0].source_hash == key);  // the cache still keys on the tagged value
    } else {
      CHECK_FALSE(load_scene(desc, data, error));
      CHECK(error.find(hash_hex(bytes)) != std::string::npos);
      CHECK(error.find(hash_hex(key)) != std::string::npos);
    }
  }
}

TEST_CASE("flythrough: percentiles and the per-frame summary") {
  const f64 values[] = {5, 1, 4, 2, 3};
  const scene::Percentiles p = percentiles(std::span<const f64>(values, 5));
  CHECK(p.median == doctest::Approx(3.0));
  CHECK(p.max == doctest::Approx(5.0));
  CHECK(p.mean == doctest::Approx(3.0));
  CHECK(p.p95 == doctest::Approx(4.8));
  CHECK(percentiles({}).median == 0.0);

  CameraPath path;
  std::string error;
  REQUIRE(parse_camera_path(R"({"fps":2,"keys":[{"time":0,"position":[0,0,0]},
      {"time":1,"position":[1,0,0]}],"markers":[{"frame":2,"name":"end"}]})",
                            nullptr, path, error));
  REQUIRE(path.frame_count() == 3);
  // Three frames, three repeats; frame 1's second repeat is an outlier the median ignores, and
  // frame 2's third repeat drew a different cut, which is what `deterministic` exists to say.
  Vector<scene::FrameRecord> records;
  for (u32 r = 0; r < 3; ++r) {
    for (u32 f = 0; f < 3; ++f) {
      scene::FrameRecord record;
      record.repeat = r;
      record.frame = f;
      record.gpu_ms = scene::PassMs{};
      record.gpu_ms->total = 1.0 + f + (f == 1 && r == 1 ? 100.0 : 0.0);
      record.visible_pairs = 10 + f + (f == 2 && r == 2 ? 1u : 0u);
      record.uploads = 1;
      // The CPU's and the wall's milliseconds summarize like a pass does; ticks add up.
      record.cpu_ms = 0.5 * (f + 1);
      record.frame_ms = 16.0 + (f == 0 && r == 0 ? 50.0 : 0.0);
      record.ticks = 4;
      // The frame loop's allocations: frame 0 of the first repeat allocated (a list reaching its
      // size), frame 1 of the second made a buffer, and nothing after.
      record.allocations = f == 0 && r == 0 ? 3u : 0u;
      record.buffers = f == 1 && r == 1 ? 1u : 0u;
      records.push_back(record);
    }
  }
  scene::FlythroughSummary summary;
  summarize_frames(std::span<const scene::FrameRecord>(records.data(), records.size()), 3, 3, path,
                   summary);
  REQUIRE(summary.gpu_ms.has_value());
  CHECK(summary.gpu_ms->total.median == doctest::Approx(2.0));
  CHECK(summary.gpu_ms->total.max == doctest::Approx(3.0));
  CHECK_FALSE(summary.deterministic);
  CHECK(summary.mismatched_frames == 1);
  CHECK(summary.uploads == 9);
  CHECK(summary.cpu_ms.median == doctest::Approx(1.0));
  CHECK(summary.cpu_ms.max == doctest::Approx(1.5));
  CHECK(summary.frame_ms.max == doctest::Approx(16.0));  // one slow repeat is not the median
  CHECK(summary.ticks == 36);
  // Totals over every record, the records with any, and the last path frame that had any: where
  // steady state began.
  CHECK(summary.frame_loop.allocations == 3);
  CHECK(summary.frame_loop.buffers == 1);
  CHECK(summary.frame_loop.allocating_frames == 1);
  CHECK(summary.frame_loop.buffer_frames == 1);
  CHECK(summary.frame_loop.last_frame == 1);
  REQUIRE(summary.markers.size() == 1);
  CHECK(summary.markers[0].frame == 2);
  CHECK(summary.markers[0].total_ms == doctest::Approx(3.0));
  // A resampled run puts the marker on the frame that shares its time.
  CHECK(marker_frame(path, 2, 5) == 4);
  CHECK(marker_frame(path, 1, 5) == 2);
}

// **Every pass bucket a frame records has its percentiles in the summary** (T78; apps.md,
// "Flythroughs"). The walk is over `scene::PassMs`'s own descriptor, so a bucket added to the frame
// record and not to the summary fails here by name. Until T78 the summary was a hand-written list
// of 14 of the record's 29 buckets, and the GI, the frame passes, the half-rate sun and R130's
// chain zones had no median, p95 or p99 in any summary.
TEST_CASE("flythrough: the summary carries a median, p95 and p99 for every pass bucket") {
  const schema::TypeInfo& buckets = schema::type_of<scene::PassMs>();
  REQUIRE(buckets.fields.size() >= 29);
  // Three frames, one repeat; bucket k reads (k + 1) (f + 1) ms on frame f, so every bucket has a
  // median of its own and none is zero.
  Vector<scene::FrameRecord> records;
  for (u32 f = 0; f < 3; ++f) {
    scene::FrameRecord record;
    record.frame = f;
    record.gpu_ms = scene::PassMs{};
    for (u32 k = 0; k < buckets.fields.size(); ++k) {
      const schema::FieldInfo& field = buckets.fields[k];
      REQUIRE(field.type.kind == schema::Kind::F64);
      f64 value = static_cast<f64>(k + 1) * static_cast<f64>(f + 1);
      std::memcpy(reinterpret_cast<u8*>(&*record.gpu_ms) + field.offset, &value, sizeof(value));
    }
    records.push_back(record);
  }
  CameraPath path;
  scene::FlythroughSummary summary;
  summarize_frames(std::span<const scene::FrameRecord>(records.data(), records.size()), 3, 1, path,
                   summary);
  // What a reader of the summary file sees: `gpu_ms.<bucket>.median` and the rest.
  const JsonValue json = schema::to_json(summary);
  const JsonValue* gpu = json.find("gpu_ms");
  REQUIRE(gpu != nullptr);
  for (u32 k = 0; k < buckets.fields.size(); ++k) {
    const std::string name = buckets.fields[k].name;  // a string, so a message prints the name
    const JsonValue* bucket = gpu->find(name);
    CHECK_MESSAGE(bucket != nullptr, "the summary's gpu_ms has no " << name);
    if (bucket == nullptr) continue;
    for (const char* stat_name : {"median", "p95", "p99"}) {
      const std::string stat = stat_name;
      const JsonValue* v = bucket->find(stat);
      f64 got = 0.0;
      CHECK_MESSAGE((v != nullptr && v->get_f64(got)), "gpu_ms." << name << " has no " << stat);
      const f64 median = 2.0 * static_cast<f64>(k + 1);
      if (stat == "median")
        CHECK_MESSAGE(got == doctest::Approx(median), "gpu_ms." << name << ".median");
      else
        CHECK_MESSAGE(got >= median, "gpu_ms." << name << "." << stat << " below its median");
    }
  }
}

// **One pass list** (T85; renderer.md, "The pass list"): `FrameStats`, `Stats`, the fold and the
// frame record all take their buckets from `ENGINE_RENDERER_PASS_BUCKETS`, so a bucket the list
// has and the record's schema lacks does not compile. This holds the other direction: every field
// of `scene::PassMs` is in the list, and `frame_record` carries each frame bucket into the field of
// its name. Fails by name for a field added to the schema and not to the list (it stays zero).
TEST_CASE("flythrough: every pass bucket of the record comes from the one pass list") {
  const schema::TypeInfo& buckets = schema::type_of<scene::PassMs>();
  CHECK(buckets.fields.size() == k_pass_bucket_count);
  FrameStats stats;
  stats.reconstruction.internal_width = stats.reconstruction.output_width = 640;
  stats.reconstruction.internal_height = stats.reconstruction.output_height = 360;
  f64 next = 1.0;
#define ENGINE_RENDERER_PASS_SET(name, top) \
  stats.gpu_##name = next;                  \
  next += 1.0;
  ENGINE_RENDERER_PASS_BUCKETS(ENGINE_RENDERER_PASS_SET)
#undef ENGINE_RENDERER_PASS_SET
  const scene::FrameRecord record = frame_record(stats, 0, 0, 0.0);
  REQUIRE(record.gpu_ms.has_value());
  Vector<f64> seen;
  for (const schema::FieldInfo& field : buckets.fields) {
    const std::string name = field.name;
    REQUIRE(field.type.kind == schema::Kind::F64);
    f64 value = 0.0;
    std::memcpy(&value, reinterpret_cast<const u8*>(&*record.gpu_ms) + field.offset, sizeof(value));
    CHECK_MESSAGE(value > 0.0, "gpu_ms." << name << " is in no entry of the pass list");
    for (const f64 other : seen)
      CHECK_MESSAGE(other != value, "gpu_ms." << name << " repeats another bucket's value");
    seen.push_back(value);
  }
}

// T70: the record names the resolve's stop stage and the sun ray's rule its frame drew under (and
// R316's run-time word, the terms the resolve took out), so an
// analysis of a sweep never derives them from a frame number; both survive the JSON line.
TEST_CASE("flythrough: the record carries the resolve's stop stage and the sun ray's rule") {
  FrameStats stats;
  stats.reconstruction.internal_width = stats.reconstruction.output_width = 640;
  stats.reconstruction.internal_height = stats.reconstruction.output_height = 360;
  stats.resolve_stop = 5;
  stats.sun_ray_rule = 3;
  stats.resolve_sweep = 32768;  // R316's word: the bounce's read out
  const scene::FrameRecord record = frame_record(stats, 0, 0, 0.0);
  CHECK(record.resolve_stop == 5);
  CHECK(record.sun_ray_rule == 3);
  CHECK(record.resolve_sweep == 32768);
  const std::string text = write_json(schema::to_json(record), JsonWriteOptions{.pretty = false});
  CHECK(text.find("\"resolve_stop\":5") != std::string::npos);
  CHECK(text.find("\"sun_ray_rule\":3") != std::string::npos);
  CHECK(text.find("\"resolve_sweep\":32768") != std::string::npos);
  const scene::FrameRecord plain = frame_record(FrameStats{}, 0, 1, 0.0);
  CHECK(plain.resolve_stop == 0);
  CHECK(plain.sun_ray_rule == 0);
  CHECK(plain.resolve_sweep == 0);
}

// **The measurement rule** (ADR-0064; renderer.md, "Sampling over time: the measurement rule"): a
// frame's times are a cost only when nothing reconstructed it and it was drawn at the output's
// size. Held where the record and the summary are made, so both hosts' lines carry it: a native
// frame's record has `gpu_ms` and the block; a frame with a provider, or drawn at another size,
// has `gpu_ms` null and its times under `reconstructed`; and one such record in a run leaves the
// summary with no `gpu_ms` and no marker time. Fails without the rule: the first check of the
// second block (the record's `gpu_ms` would hold the reconstructed frame's times).
TEST_CASE("flythrough: a frame's times are a cost only when it is a native measurement") {
  FrameStats stats;
  stats.gpu_total = 4.0;
  stats.gpu_motion = 0.25;
  stats.reconstruction.internal_width = stats.reconstruction.output_width = 3840;
  stats.reconstruction.internal_height = stats.reconstruction.output_height = 2160;
  // Native, the inputs on: still a cost (the motion pass is in it), and the block says so.
  stats.reconstruction.inputs = true;
  const scene::FrameRecord native = frame_record(stats, 0, 0, 0.0);
  REQUIRE(native.gpu_ms.has_value());
  CHECK_FALSE(native.reconstructed.has_value());
  CHECK(native.gpu_ms->total == doctest::Approx(4.0));
  CHECK(native.gpu_ms->motion == doctest::Approx(0.25));
  CHECK(native.reconstruction.provider == "off");
  CHECK(native.reconstruction.mode == "native");
  CHECK(native.reconstruction.inputs);
  CHECK(native.reconstruction.internal_width == 3840);
  CHECK(native.reconstruction.output_height == 2160);
  CHECK(record_pass_ms(native) == &*native.gpu_ms);

  // A provider on: no `gpu_ms`, the times under `reconstructed`, and the JSON a tool reads has a
  // null where the cost was.
  stats.reconstruction.provider = ReconstructionProvider::Engine;
  const scene::FrameRecord accumulated = frame_record(stats, 0, 1, 0.0);
  CHECK_FALSE(accumulated.gpu_ms.has_value());
  REQUIRE(accumulated.reconstructed.has_value());
  CHECK(accumulated.reconstructed->gpu_ms.total == doctest::Approx(4.0));
  CHECK(accumulated.reconstruction.provider == "engine");
  const JsonValue line = schema::to_json(accumulated);
  const JsonValue* cost = line.find("gpu_ms");
  CHECK((cost == nullptr || cost->is_null()));
  const JsonValue* labelled = line.find("reconstructed");
  REQUIRE(labelled != nullptr);
  CHECK(labelled->find("gpu_ms") != nullptr);

  // No provider, but drawn below the output's size: not a cost either.
  stats.reconstruction.provider = ReconstructionProvider::Off;
  stats.reconstruction.internal_width = 2560;
  stats.reconstruction.internal_height = 1440;
  const scene::FrameRecord scaled = frame_record(stats, 0, 2, 0.0);
  CHECK_FALSE(scaled.gpu_ms.has_value());
  CHECK(scaled.reconstructed.has_value());
  CHECK(scaled.reconstruction.mode == "ratio");

  // A run of native frames summarizes as a cost; one record that was not and the summary has
  // none, carries that record's block, and its marker's time is zero.
  CameraPath path;
  std::string error;
  REQUIRE(parse_camera_path(R"({"fps":2,"keys":[{"time":0,"position":[0,0,0]},
      {"time":1,"position":[1,0,0]}],"markers":[{"frame":1,"name":"mid"}]})",
                            nullptr, path, error));
  Vector<scene::FrameRecord> records;
  records.push_back(native);
  scene::FrameRecord second = native;
  second.frame = 1;
  records.push_back(second);
  scene::FlythroughSummary summary;
  summarize_frames(std::span<const scene::FrameRecord>(records.data(), records.size()), 2, 1, path,
                   summary);
  REQUIRE(summary.gpu_ms.has_value());
  CHECK_FALSE(summary.reconstructed.has_value());
  CHECK(summary.gpu_ms->total.median == doctest::Approx(4.0));
  CHECK(summary.gpu_ms->motion.median == doctest::Approx(0.25));
  CHECK(summary.reconstruction.provider == "off");
  REQUIRE(summary.markers.size() == 1);
  CHECK(summary.markers[0].total_ms == doctest::Approx(4.0));

  records[1] = accumulated;
  summarize_frames(std::span<const scene::FrameRecord>(records.data(), records.size()), 2, 1, path,
                   summary);
  CHECK_FALSE(summary.gpu_ms.has_value());
  REQUIRE(summary.reconstructed.has_value());
  CHECK(summary.reconstructed->gpu_ms.total.median == doctest::Approx(4.0));
  CHECK(summary.reconstruction.provider == "engine");
  REQUIRE(summary.markers.size() == 1);
  CHECK(summary.markers[0].total_ms == 0.0);
}

// What a host records for the benchmark inside its hook is left out of the frame-loop count, once
// however the scopes nest, and nothing outside a scope is (renderer.md, "The frame loop allocates
// nothing").
TEST_CASE("flythrough: a host's bookkeeping is left out of the frame-loop count") {
  const u64 before = FlightBookkeeping::allocations_left_out();
  const u64 buffers_before = FlightBookkeeping::buffers_left_out();
  {
    const FlightBookkeeping outer;
    void* a = mem::allocate(16, 8);
    {
      const FlightBookkeeping inner;
      void* b = mem::allocate(16, 8);
      mem::deallocate(b, 16, 8);
    }
    mem::deallocate(a, 16, 8);
  }
  CHECK(FlightBookkeeping::allocations_left_out() == before + 2);
  CHECK(FlightBookkeeping::buffers_left_out() == buffers_before);
  void* outside = mem::allocate(16, 8);
  mem::deallocate(outside, 16, 8);
  CHECK(FlightBookkeeping::allocations_left_out() == before + 2);
}

TEST_CASE("flythrough: a terrain comes back from its cache entry as the terrain it was built as") {
  World world;
  REQUIRE_MESSAGE(world.write(), world.error);
  SceneData first;
  REQUIRE_MESSAGE(load_scene(world.desc, first, world.error), world.error);
  const u32 terrain = first.parts.size() - 1;
  CHECK(std::string(first.sources[terrain].cache) == "miss");
  CHECK_FALSE(first.sources[terrain].container.empty());
  SceneData second;
  REQUIRE_MESSAGE(load_scene(world.desc, second, world.error), world.error);
  CHECK(std::string(second.sources[terrain].cache) == "hit");
  REQUIRE(first.cluster_count() == second.cluster_count());
  REQUIRE(first.lod.mesh.vertices.size() == second.lod.mesh.vertices.size());
  CHECK(std::memcmp(first.lod.mesh.vertices.data(), second.lod.mesh.vertices.data(),
                    first.lod.mesh.vertices.size() * sizeof(Vec3)) == 0);
  CHECK(first.sources[terrain].part_of_cluster == second.sources[terrain].part_of_cluster);
  // One material over the two baked maps, the images carried in the entry with their texture
  // records, so a hit samples the same maps the miss built.
  const SourceMesh& hit = second.sources[terrain];
  REQUIRE(hit.data.materials.size() == 1);
  CHECK(hit.data.materials[0].base_color_image == 0);
  CHECK(hit.data.materials[0].metallic_roughness_image == 1);
  REQUIRE(hit.data.images.size() == 2);
  // Both loads release the embedded bytes once their textures are built (W51-3), so the maps are
  // compared as an upload reads them, back through the container (`source_image_bytes`), and must
  // not be empty: two released vectors compared equal and proved nothing.
  for (u32 image = 0; image < 2; ++image) {
    CAPTURE(image);
    Vector<u8> miss_storage;
    Vector<u8> hit_storage;
    std::string why;
    const std::span<const u8> miss_bytes =
        source_image_bytes(first.sources[terrain], image, miss_storage, &why);
    const std::span<const u8> hit_bytes = source_image_bytes(hit, image, hit_storage, &why);
    CAPTURE(why);
    REQUIRE_FALSE(miss_bytes.empty());
    REQUIRE(miss_bytes.size() == hit_bytes.size());
    CHECK(std::memcmp(miss_bytes.data(), hit_bytes.data(), miss_bytes.size()) == 0);
  }
  CHECK(hit.textures.size() == 2);
  // The ground under the hemisphere ambient is what the terrain draws by its share — this one's
  // sand and the ridge's rock across it (R185) — from a miss and from a hit, and the frame's
  // lighting hands it to the resolve and the reference alike.
  const Vec3 drawn = terrain_surface_mean_albedo(first.terrain);
  CHECK(near(first.ground_albedo, drawn));
  CHECK(near(second.ground_albedo, drawn));
  CHECK(drawn.x < terrain_sand_albedo().x);  // the rock is darker than the sand
  FrameLighting lighting;
  frame_lighting(second, 0, LightingOptions{}, lighting);
  CHECK(near(lighting.ground.xyz(), drawn));
}

TEST_CASE("lighting: the ground is what the terrain draws, or a neutral grey without a terrain") {
  // The sand is `terrain_surface`'s own colour away from every feature, not a second spelling,
  // and a ground with no ridge or basin is that sand to the bit (R185: no sand scene moves).
  TerrainDesc desc;
  desc.enabled = true;
  desc.size = 33;
  desc.extent = 100.0f;
  desc.seed = 7;
  const TerrainSampler field(desc);
  CHECK(near(terrain_sand_albedo(), terrain_surface(field, 80.0f, -80.0f).albedo));
  const Vec3 sand = terrain_sand_albedo();
  const Vec3 bare = terrain_surface_mean_albedo(desc);
  CHECK((bare.x == sand.x && bare.y == sand.y && bare.z == sand.z));
  CHECK(near(terrain_ground_albedo(desc, nullptr), sand));
  // A scene with no terrain keeps the neutral default, and the frame carries it with w unused.
  const SceneData plain;
  FrameLighting lighting;
  frame_lighting(plain, 0, LightingOptions{false, false}, lighting);
  const f32 grey = gfx::k_neutral_ground_albedo;
  CHECK(near(lighting.ground.xyz(), Vec3{grey, grey, grey}));
  CHECK(lighting.ground.w == 0.0f);
  // And it is what a resolve block and a path-trace block start from, so a caller that fills
  // neither — every `domain/gfx` test — draws the same ground the renderer's default scene does.
  CHECK(gfx::ResolveParams{}.ground.x == grey);
  CHECK(gfx::PathTraceParams{}.ground.z == grey);
}

TEST_CASE("scene: every cluster keeps its own material through the scene's merge") {
  // `merge_cluster_meshes` puts each mesh's leaves first, and a mesh that arrives in pages — every
  // glTF and container that goes through the cache — arrives leaves last, so the merge reorders
  // it. Until 2026-09-24 the per-cluster material map was not reordered with it and clusters drew
  // with other clusters' materials: patches of rock on the dunes and of metal on the
  // FlightHelmet's leather, changing whenever the LOD cut moved
  // (docs/experiments/first-interactive-session-2026-09-24.md). The fixture is a glTF of two
  // primitives side by side, so every cluster's material is known from where its vertices are,
  // and it is checked on both a cache miss and a hit. (The terrain was this test's fixture until
  // 2026-09-25, when its four per-cluster materials became one material over baked maps.)
  World world;
  REQUIRE_MESSAGE(world.write(), world.error);
  const std::string two = slashes(world.tmp.native() / "two.glb");
  REQUIRE(write_two_material_glb(two));
  SceneDesc desc;
  desc.ddc = world.desc.ddc;
  desc.meshes.push_back(slashes(world.tmp.native() / "cube.glb"));
  desc.meshes.push_back(two);
  desc.instances.push_back(SceneInstance{0, Transform3{}});
  desc.instances.push_back(SceneInstance{1, Transform3{}});
  for (u32 pass = 0; pass < 2; ++pass) {
    SceneData data;
    REQUIRE_MESSAGE(load_scene(desc, data, world.error), world.error);
    REQUIRE(data.parts.size() == 2);  // the cube and the two grids: the merge runs
    const geometry::ClusterMeshPart& part = data.parts[1];
    const SourceMesh& source = data.sources[1];
    CAPTURE(std::string(source.cache));
    CHECK(std::string(source.cache) == (pass == 0 ? "miss" : "hit"));
    REQUIRE(source.part_of_cluster.size() == part.cluster_count);
    REQUIRE(source.part_material.size() == 2);
    // The merge did reorder it: its run starts with its leaves, and the container's does not.
    CHECK(data.lod.lod[part.first_cluster].level == 0);
    u32 wrong = 0;
    u32 second = 0;
    u32 above_leaves = 0;
    for (u32 i = 0; i < part.cluster_count; ++i) {
      const geometry::ClusterDesc& c = data.lod.mesh.clusters[part.first_cluster + i];
      f32 x = 0.0f;
      for (u32 v = 0; v < c.vertex_count; ++v)
        x += data.lod.mesh.vertices[c.vertex_offset + v].x;
      const i32 expected = x > 0.0f ? 1 : 0;
      wrong += source.part_material[source.part_of_cluster[i]] != expected ? 1u : 0u;
      second += expected == 1 ? 1u : 0u;
      above_leaves += data.lod.lod[part.first_cluster + i].level > 0 ? 1u : 0u;
    }
    MESSAGE("clusters: " << part.cluster_count << ", second material " << second
                         << ", above the leaves " << above_leaves << ", wrong " << wrong);
    // Both materials and more than one level, or the check would prove nothing.
    CHECK(second > 0);
    CHECK(second < part.cluster_count);
    CHECK(above_leaves > 0);
    CHECK(wrong == 0);
  }
}

TEST_CASE("flythrough: the same path draws the same pairs, frame by frame, and says which frame") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  World world;
  REQUIRE_MESSAGE(world.write(), world.error);
  RenderSettings settings;
  settings.shadows = ShadowMode::Off;  // occlusion culling on, which is what makes pairs history-
                                       // dependent and so the case worth asserting
  CameraPath path;
  Rig first;
  REQUIRE_MESSAGE(first.build(gpu.device, world.desc, settings, 160, 96), first.error);
  REQUIRE(first.resolved.occlusion);
  REQUIRE_MESSAGE(parse_camera_path(k_path_json, &first.data.terrain, path, world.error),
                  world.error);
  REQUIRE(path.frame_count() == 25);
  Vector<u32> a;
  Vector<u64> seen;
  REQUIRE_MESSAGE(fly(first, path, a, seen, world.error), world.error);
  // Every frame came back, in order, carrying its own frame index.
  REQUIRE(seen.size() == path.frame_count());
  for (u32 f = 0; f < seen.size(); ++f)
    CHECK(seen[f] == f);
  for (const u32 pairs : a)
    CHECK(pairs != ~u32{0});
  // A second rig, built from scratch, flies the same path to the same pairs.
  Rig second;
  REQUIRE_MESSAGE(second.build(gpu.device, world.desc, settings, 160, 96), second.error);
  Vector<u32> b;
  REQUIRE_MESSAGE(fly(second, path, b, seen, world.error), world.error);
  u32 differing = 0;
  for (u32 f = 0; f < a.size(); ++f)
    differing += a[f] != b[f] ? 1u : 0u;
  MESSAGE("visible pairs at frame 0 / 12 / 24: " << a[0] << " / " << a[12] << " / " << a[24]);
  CHECK(differing == 0);
  // And the same rig flown again draws them again, once the history of the first flight is gone:
  // the pairs of a frame are a function of the path, not of what the renderer drew before it.
  Vector<u32> c;
  REQUIRE_MESSAGE(fly(first, path, c, seen, world.error), world.error);
  u32 again = 0;
  for (u32 f = 3; f < a.size(); ++f)  // the first frames still see the last flight's history
    again += a[f] != c[f] ? 1u : 0u;
  CHECK(again == 0);
}

// **With sampling over time's inputs on, every repeat of a flight draws the same pairs** (ADR-0064;
// renderer.md, "Sampling over time: the inputs"): a repeat's first path frame starts the history
// again, so frame f of every repeat is drawn at the same sub-pixel phase, whose offset the cull's
// frustum and Hi-Z tests take. Until R154 leg 1b a repeat's frame was drawn at whatever phase the
// renderer's count had reached, and the grove and the overlook at 4K came back with
// `deterministic: false`; reset at the warm-up's start instead, they still did, because
// engine-view's warm-up runs for at least two seconds and so for another number of frames each
// repeat. The warm-up here is timed too.
TEST_CASE("flythrough: with the inputs on, every repeat draws the same pairs") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  tunables::Tunable* inputs = tunables::find("renderer.reconstruction.inputs");
  REQUIRE(inputs != nullptr);
  std::string previous;
  inputs->append_value(previous);
  REQUIRE(inputs->set_from_text("true"));
  struct Restore {
    tunables::Tunable* tunable;
    const std::string& value;
    ~Restore() { (void)tunable->set_from_text(value); }
  } restore{inputs, previous};
  World world;
  REQUIRE_MESSAGE(world.write(), world.error);
  RenderSettings settings;
  settings.shadows = ShadowMode::Off;  // occlusion on: pairs depend on the history's Hi-Z
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, world.desc, settings, 160, 96), rig.error);
  REQUIRE(rig.resolved.reconstruction_inputs);
  CameraPath path;
  REQUIRE_MESSAGE(parse_camera_path(k_path_json, &rig.data.terrain, path, world.error),
                  world.error);
  FlightOptions options;
  options.frames = 12;
  options.repeats = 3;
  options.warmup = 3;
  options.warmup_seconds = 0.05;  // as engine-view's two seconds: a count the clock decides
  options.frames_in_flight = 2;
  Flight flight;
  std::string error;
  REQUIRE_MESSAGE(fly_camera_path(rig.renderer, path, options, flight, &error), error);
  REQUIRE(flight.records.size() == 36);
  scene::FlythroughSummary summary;
  summarize_frames(
      std::span<const scene::FrameRecord>(flight.records.data(), flight.records.size()), 12, 3,
      path, summary);
  CHECK(summary.reconstruction.inputs);
  CHECK(summary.mismatched_frames == 0);
  CHECK(summary.deterministic);
}

// **A flight says when its measured frames were flown** (T257; bench.md, "The card's watts beside a
// flight"): one wall-clock window per repeat, in order, none overlapping, each inside the flight's
// own call, with the timed warm-up between two repeats outside both. A sampler beside the run
// (tools/lib/BoardPower.psm1) reduces over these windows, so the load, the warm-up and the drain
// never reach the watts a summary carries. The windows are placed by one wall reading and the
// monotonic clock, which is why the warm-up's quarter second is a lower bound the test can hold.
//
// **The system clock may step during the case, and that is not the engine's fault** (T504: a run
// failed when the clock was set back 1.8 s inside it). The case's own readings before and after the
// call are other wall readings than the flight's one, so each has the steady clock on both sides of
// it (test_clocks.h), which tells a step from a thread put aside. Where the clocks agree, the
// windows lie between the two wall readings. After a step they need not, and the case holds them to
// what one step allows. The flight's one reading was taken in its opening, between the reading
// before the call and the flight's first hook call, which reads the clocks again. With one step in
// the opening at most, it was taken by the clock as one of those two read it, and the windows,
// which steady time places after it, lie whole in the call by that clock.
// The order, the gap, that no window ends before it starts, and that the windows from the first
// one's start are no longer than the call without its first warm-up, need no wall clock and are
// held always. What an engine that is wrong turns red:
//  - windows not placed on the wall clock at all (`on_wall` without its wall reading): red always;
//  - windows that take in the warm-up: red always, by the gap; where the first alone does, by the
//    length, unless what the call does before it and after the last window is itself 250 ms long;
//  - a wall reading per window in place of the one: green with no step, as it always was; with one,
//    red only where the step falls so that it breaks the order, the gap, the length or a bound.
TEST_CASE("flythrough: every repeat's measured frames carry their wall-clock window") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  World world;
  REQUIRE_MESSAGE(world.write(), world.error);
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, world.desc, RenderSettings{}, 160, 96), rig.error);
  CameraPath path;
  REQUIRE_MESSAGE(parse_camera_path(k_path_json, &rig.data.terrain, path, world.error),
                  world.error);
  FlightOptions options;
  options.frames = 6;
  options.repeats = 3;
  options.warmup = 1;
  options.warmup_seconds = 0.25;
  options.frames_in_flight = 2;
  // The flight takes its one wall reading before its first submission, and the hook is called at
  // the top of every submission, so the hook's first call closes the opening that reading lies in.
  // It reads the clocks on that call, returns true on every call and touches nothing else, so what
  // the flight draws and how its windows are placed are what they are without it.
  struct Opening {
    test::ClockReading clocks;
    bool read = false;
    static bool turn(void* context, const FlightStep&, std::string*) {
      Opening& self = *static_cast<Opening*>(context);
      if (self.read) return true;
      self.clocks = test::read_clocks();
      self.read = true;
      return true;
    }
  };
  Opening opening;
  options.before_frame = &Opening::turn;
  options.before_frame_context = &opening;
  Flight flight;
  std::string error;
  const test::ClockReading before = test::read_clocks();
  REQUIRE_MESSAGE(fly_camera_path(rig.renderer, path, options, flight, &error), error);
  const test::ClockReading after = test::read_clocks();
  REQUIRE(opening.read);
  REQUIRE(flight.windows.size() == 3);
  // Each part of the call and the whole of it: a step back in one part and forward in the other
  // cancels over the whole, and a small one can be lost in the rounding of a part.
  const i64 opening_step_ms = test::clock_step_ms(before, opening.clocks);
  const i64 later_step_ms = test::clock_step_ms(opening.clocks, after);
  const i64 whole_step_ms = test::clock_step_ms(before, after);
  const bool stepped = opening_step_ms != 0 || later_step_ms != 0 || whole_step_ms != 0;
  for (u32 r = 0; r < 3; ++r) {
    const scene::MeasuredWindow& w = flight.windows[r];
    CHECK(w.repeat == r);
    CHECK(w.start_unix_ms <= w.end_unix_ms);
    if (r > 0) CHECK(w.start_unix_ms - flight.windows[r - 1].end_unix_ms >= 249);
    // One wall reading placed both ends, so it cancels and the steady clock alone is left. The
    // first repeat's warm-up lies in the call and before the first window: the flight submits until
    // the steady clock has moved by `warmup_seconds`, 250 ms, and only then reads the start. So the
    // real length is at most the call's less 250 ms, and the two ends' rounding (the difference of
    // two rounded-down times is under a millisecond over the real one) and the span's make it 249.
    CHECK(w.end_unix_ms - flight.windows[0].start_unix_ms <=
          test::inner_span_ms(before, after) - 249);
    if (stepped) continue;  // the place on the wall clock is judged below
    // The one wall reading is taken inside the call, so a window cannot start a millisecond (the
    // wall clock's own rounding) before the call began or end after it returned.
    CHECK(w.start_unix_ms >= before.wall_ms - 1);
    CHECK(w.end_unix_ms <= after.wall_ms + 1);
  }
  if (!stepped) return;
  // The clock stepped, so the wall readings are not all of one clock. One reading placed every
  // window, so all of them lie in the call by the clock that reading was taken by. That is the
  // clock as the case read it before the call (the step came after the flight's reading), or as the
  // hook read it (the step came before). Each has the bounds above, with the end of the call that
  // clock was not read at worked out from the reading it was, by the outer steady span; the
  // millisecond is that sum's rounding (test_clocks.h). Where the step came after the opening the
  // two are one interval, to the opening's own spread and rounding.
  const i64 start = flight.windows[0].start_unix_ms;
  const i64 end = flight.windows[2].end_unix_ms;
  const i64 first_from = before.wall_ms - 1;
  const i64 first_to = before.wall_ms + test::outer_span_ms(before, after) + 1;
  const i64 hook_from = opening.clocks.wall_ms - test::outer_span_ms(before, opening.clocks) - 1;
  const i64 hook_to = opening.clocks.wall_ms + test::outer_span_ms(opening.clocks, after) + 1;
  MESSAGE("the system clock stepped against the steady clock by at least "
          << opening_step_ms << " ms before the flight's first frame, " << later_step_ms
          << " ms after it and " << whole_step_ms
          << " ms over the whole call: the windows are held to the call by the clock before the "
             "step or after it, whichever the flight read");
  const bool by_the_first = start >= first_from && end <= first_to;
  const bool by_the_hook = start >= hook_from && end <= hook_to;
  CHECK_MESSAGE((by_the_first || by_the_hook),
                "the windows run from " << start << " to " << end << ", and the call from "
                                        << first_from << " to " << first_to << " or from "
                                        << hook_from << " to " << hook_to);
}

// **The thread's own facts do not wait for the card's** (R228, record version 30): whether the slot
// wait stopped and the frame's stops for the whole device are the CPU's, so a frame whose GPU span
// did not come back (a device without timestamps, a span lost) still carries them. Under FrameGpu,
// where they were first put, such a frame read as "did not stop" and "no stop".
TEST_CASE("flythrough: a record with no GPU span still says whether its thread stopped") {
  FrameStats stats;
  stats.gpu.valid = false;
  stats.cpu.wait_blocked = true;
  stats.cpu.device_waits = 3;
  const scene::FrameRecord record = frame_record(stats, 0, 0, 0.0);
  CHECK_FALSE(record.gpu_frame.has_value());
  CHECK(record.wait_blocked);
  CHECK(record.device_waits == 3u);
}

namespace {

// `renderer.frame.zones` for one case, put back after it (R285). The renderer reads it once, when
// it is made, so a case sets it before building its rig.
struct ZonesTunable {
  tunables::Tunable* tunable = nullptr;
  std::string previous;
  explicit ZonesTunable(const char* value) {
    tunable = tunables::find("renderer.frame.zones");
    REQUIRE(tunable != nullptr);
    tunable->append_value(previous);
    REQUIRE(tunable->set_from_text(value));
  }
  ~ZonesTunable() {
    if (tunable != nullptr) (void)tunable->set_from_text(previous);
  }
};

}  // namespace

namespace {

// A timer zone as `gfx::GpuTimer` gives it (R289): the milliseconds are the whole nanoseconds over
// a million, as the timer's own are the same product before rounding.
gfx::GpuTimer::Zone timer_zone(const char* name, u64 start_ns, u64 ns) {
  gfx::GpuTimer::Zone zone;
  zone.name = name;
  zone.start_ns = start_ns;
  zone.ns = ns;
  zone.start_ms = static_cast<f64>(start_ns) / 1.0e6;
  zone.ms = static_cast<f64>(ns) / 1.0e6;
  return zone;
}

// The record as its file's line, read back through the schema as a reader of the file would.
scene::FrameRecord through_json(const scene::FrameRecord& record) {
  const std::string text = write_json(schema::to_json(record), JsonWriteOptions{.pretty = false});
  JsonValue json;
  REQUIRE(parse_json(text, json).ok);
  scene::FrameRecord back;
  schema::ReadContext ctx;
  REQUIRE(schema::from_json(back, json, ctx));
  REQUIRE(ctx.ok());
  return back;
}

// The zones' starts from the frame's first mark, rebuilt as a reader rebuilds them from the gaps
// (`scene::FrameZones`, R289): the rule written out here a second time, apart from the writer's.
Vector<u32> zone_starts(const scene::FrameZones& zones) {
  REQUIRE(zones.gap_ns.size() == zones.name.size());
  REQUIRE(zones.ns.size() == zones.name.size());
  Vector<u32> starts;
  u32 end = 0;
  for (u32 k = 0; k < zones.gap_ns.size(); ++k) {
    const u32 start = end + static_cast<u32>(zones.gap_ns[k]);
    starts.push_back(start);
    end = start + zones.ns[k];
  }
  return starts;
}

}  // namespace

// **Every zone, when it began** (R285; since FrameGpu version 4, R289, frame-waits-on-the-card.md
// §17): the record carries the frame's first mark on the host's clock and the timer's zones in the
// order they were recorded, each as an index into its file's table of names with its start from
// that mark (since version 5 the gap from the end of the zone before it) and its length in the
// timer's own whole nanoseconds — read back from the record's JSON equal to the timer's values to
// the nanosecond, a start past a signed 32-bit integer's range among them. Two zones of one name
// stay two, under one index.
TEST_CASE("flythrough: a record carries each zone's start from the frame's first mark") {
  const gfx::GpuTimer::Zone zones[] = {
      timer_zone("cull", 500'000, 250'001), timer_zone("trace", 1'000'003, 1'500'007),
      timer_zone("resolve", 2'500'011, 9'000'013), timer_zone("trace", 2'147'483'659, 499'999)};
  FrameStats stats;
  stats.gpu.valid = true;
  stats.gpu.span_ms = 2'200.0;
  stats.gpu.first_ns = 7'000'000'123;
  stats.gpu.zones = zones;
  const scene::FrameRecord record = through_json(frame_record(stats, 0, 0, 0.0));
  REQUIRE(record.gpu_frame.has_value());
  CHECK(record.gpu_frame->first_ns == 7'000'000'123);
  REQUIRE(record.gpu_frame->zones_ns.has_value());
  const scene::FrameZones& z = *record.gpu_frame->zones_ns;
  // A record given no file's table names its zones itself: every name it uses, once, in order.
  REQUIRE(z.added.size() == 3u);
  CHECK(z.added[0] == "cull");
  CHECK(z.added[1] == "trace");
  CHECK(z.added[2] == "resolve");
  REQUIRE(z.name.size() == 4u);
  const Vector<u32> starts = zone_starts(z);
  REQUIRE(starts.size() == 4u);
  CHECK(z.dropped == 0u);
  const u8 expected_index[] = {0, 1, 2, 1};
  for (u32 k = 0; k < 4; ++k) {
    CAPTURE(k);
    CHECK(z.name[k] == expected_index[k]);
    CHECK(z.added[z.name[k]] == zones[k].name);
    CHECK(u64{starts[k]} == zones[k].start_ns);
    CHECK(u64{z.ns[k]} == zones[k].ns);
  }
  // A frame whose span did not come back has no gpu_frame, and so no zones.
  stats.gpu.valid = false;
  CHECK_FALSE(frame_record(stats, 0, 0, 0.0).gpu_frame.has_value());
}

// **The starts as gaps, exact for every shape a frame's zones take** (R289, FrameGpu version 5;
// `scene::FrameZones`): zones end to end, two whose stamps rounded a nanosecond into each other,
// zones nested in another (R406: each listed after the one round it, the first with a gap back over
// the holder's length, one carrying the holder's own two stamps, one two deep), the zone after the
// holder, a gap past a signed 32-bit integer, a zone that ends past a `u32`, and a zone left out
// between two that are carried. Every start comes back from the record's line to the nanosecond.
TEST_CASE("flythrough: a zone's start is rebuilt exactly from the gaps, nested zones included") {
  constexpr u64 k_past = u64{std::numeric_limits<u32>::max()} + 1;
  const gfx::GpuTimer::Zone zones[] = {
      timer_zone("cull", 3, 1'000'001),             // a first zone after the first mark
      timer_zone("trace", 1'000'003, 2'000'009),    // a nanosecond before the one before it ends
      timer_zone("resolve", 3'000'012, 5'000'000),  // at the end of the one before it
      timer_zone("resolve sky", 3'000'012, 5'000'000),  // the holder's own two stamps
      timer_zone("tiles", 3'000'500, 1'000),            // two deep
      timer_zone("resolve rigid", 6'000'000, 1'999'999),
      timer_zone("accumulate", 8'000'101, 499'999),  // after the holder
      timer_zone("lost", k_past, 7),                 // left out: the next gap is from accumulate
      timer_zone("copy", 9'000'000, 11),
      timer_zone("late", 4'000'000'001, 200'000'000),     // the gap past an i32
      timer_zone("last", 4'294'967'295, 4'294'967'295)};  // the largest of each: the end wraps
  FrameStats stats;
  stats.gpu.valid = true;
  stats.gpu.span_ms = 8'600.0;
  stats.gpu.zones = zones;
  const scene::FrameRecord record = through_json(frame_record(stats, 0, 0, 0.0));
  REQUIRE(record.gpu_frame.has_value());
  REQUIRE(record.gpu_frame->zones_ns.has_value());
  const scene::FrameZones& z = *record.gpu_frame->zones_ns;
  CHECK(z.dropped == 1u);
  const Vector<u32> starts = zone_starts(z);
  REQUIRE(starts.size() == std::size(zones) - 1);
  u32 carried = 0;
  for (const gfx::GpuTimer::Zone& zone : zones) {
    if (zone.start_ns >= k_past) continue;
    CAPTURE(carried);
    CHECK(z.added[z.name[carried]] == zone.name);
    CHECK(u64{starts[carried]} == zone.start_ns);
    CHECK(u64{z.ns[carried]} == zone.ns);
    ++carried;
  }
  // The gaps themselves, so the form the readers in tools/ sum is the one written.
  CHECK(z.gap_ns[0] == 3);
  CHECK(z.gap_ns[1] == -1);
  CHECK(z.gap_ns[2] == 0);
  CHECK(z.gap_ns[3] == -5'000'000);
  CHECK(z.gap_ns[4] == -4'999'512);
  CHECK(z.gap_ns[7] == 499'900);
}

// **The names once a file** (R289): a flight's records share one table, and each lists the names it
// is the first of the file to use, in the order they join it — so a frame with a zone no earlier
// frame had (a table update, a frame step) adds that name and no other, a frame with nothing new
// adds none, and a reader building the table from the records in their order names every zone of
// every record as the timer did. The two records below are read back from their lines.
TEST_CASE("flythrough: a file's records name each zone once, a new zone where it first appears") {
  const gfx::GpuTimer::Zone first[] = {timer_zone("cull", 0, 100), timer_zone("trace", 200, 300)};
  const gfx::GpuTimer::Zone second[] = {
      timer_zone("cull", 0, 110), timer_zone("table copy", 150, 20), timer_zone("trace", 210, 290)};
  const gfx::GpuTimer::Zone third[] = {timer_zone("trace", 0, 280), timer_zone("cull", 300, 90)};
  ZoneNames table;
  FrameStats stats;
  stats.gpu.valid = true;
  stats.gpu.span_ms = 1.0;
  stats.gpu.zones = first;
  const scene::FrameRecord a = through_json(frame_record(stats, 0, 0, 0.0, &table));
  stats.gpu.zones = second;
  const scene::FrameRecord b = through_json(frame_record(stats, 0, 1, 0.0, &table));
  stats.gpu.zones = third;
  const scene::FrameRecord c = through_json(frame_record(stats, 0, 2, 0.0, &table));
  REQUIRE(a.gpu_frame.has_value());
  REQUIRE(b.gpu_frame.has_value());
  REQUIRE(c.gpu_frame.has_value());
  REQUIRE(a.gpu_frame->zones_ns.has_value());
  REQUIRE(b.gpu_frame->zones_ns.has_value());
  REQUIRE(c.gpu_frame->zones_ns.has_value());
  CHECK(a.gpu_frame->zones_ns->added.size() == 2u);
  REQUIRE(b.gpu_frame->zones_ns->added.size() == 1u);
  CHECK(b.gpu_frame->zones_ns->added[0] == "table copy");
  CHECK(c.gpu_frame->zones_ns->added.empty());
  CHECK(table.size() == 3u);
  // The reader's side: the table from the records in their order, then every zone by its index.
  Vector<std::string> names;
  const scene::FrameRecord* records[] = {&a, &b, &c};
  const std::span<const gfx::GpuTimer::Zone> frames[] = {first, second, third};
  for (u32 r = 0; r < 3; ++r) {
    CAPTURE(r);
    const scene::FrameZones& z = *records[r]->gpu_frame->zones_ns;
    for (const std::string& n : z.added)
      names.push_back(n);
    REQUIRE(z.name.size() == frames[r].size());
    const Vector<u32> starts = zone_starts(z);
    for (u32 k = 0; k < z.name.size(); ++k) {
      CAPTURE(k);
      REQUIRE(u32{z.name[k]} < names.size());
      CHECK(names[z.name[k]] == frames[r][k].name);
      CHECK(u64{starts[k]} == frames[r][k].start_ns);
      CHECK(u64{z.ns[k]} == frames[r][k].ns);
    }
  }
}

// **A zone the record cannot carry is counted, never wrapped** (R289): a start or a length past a
// `u32` of nanoseconds (4.29 s), and a name past the table's 256, leave that zone out of the record
// and add one to `dropped`; the zones beside it are carried as they were, and the left-out zone's
// name does not join the table.
TEST_CASE("flythrough: a zone past the record's range is counted in dropped, not wrapped") {
  constexpr u64 k_past = u64{std::numeric_limits<u32>::max()} + 1;
  const gfx::GpuTimer::Zone zones[] = {timer_zone("cull", 0, 100), timer_zone("late", k_past, 10),
                                       timer_zone("long", 100, k_past),
                                       timer_zone("trace", u64{4'294'967'290}, 5)};
  FrameStats stats;
  stats.gpu.valid = true;
  stats.gpu.span_ms = 5'000.0;
  stats.gpu.zones = zones;
  ZoneNames table;
  const scene::FrameRecord record = frame_record(stats, 0, 0, 0.0, &table);
  REQUIRE(record.gpu_frame.has_value());
  REQUIRE(record.gpu_frame->zones_ns.has_value());
  const scene::FrameZones& z = *record.gpu_frame->zones_ns;
  CHECK(z.dropped == 2u);
  REQUIRE(z.name.size() == 2u);
  REQUIRE(z.added.size() == 2u);
  CHECK(z.added[0] == "cull");
  CHECK(z.added[1] == "trace");
  CHECK(zone_starts(z)[1] == 4'294'967'290u);  // the largest start a u32 holds less five, exact
  CHECK(table.size() == 2u);
  // A table full at 256 names takes no 257th: that zone is dropped, the known names still carried.
  std::string spelled[k_max_zone_names];
  gfx::GpuTimer::Zone many[k_max_zone_names + 1];
  for (u32 i = 0; i < k_max_zone_names; ++i) {
    spelled[i] = "zone " + std::to_string(i);
    many[i] = timer_zone(spelled[i].c_str(), u64{i} * 10, 5);
  }
  many[k_max_zone_names] = timer_zone("one too many", 9'000, 5);
  ZoneNames full;
  stats.gpu.zones = many;
  const scene::FrameRecord crowded = frame_record(stats, 0, 0, 0.0, &full);
  REQUIRE(crowded.gpu_frame->zones_ns.has_value());
  CHECK(crowded.gpu_frame->zones_ns->dropped == 1u);
  CHECK(crowded.gpu_frame->zones_ns->name.size() == k_max_zone_names);
  CHECK(u32{crowded.gpu_frame->zones_ns->name.back()} == 255u);
  CHECK(full.size() == k_max_zone_names);
}

// **What the zones cost the frame's thread, counted, and the record's bytes** (R285, R289;
// bench.md, "The read by starts"): a frame the renderer publishes no zones for
// (`renderer.frame.zones` off) builds nothing for them in its record, so the GPU block allocates
// exactly what a record without one does; a frame of sixty zones, the forest's count, builds three
// lists (and, the first time a file meets them, its names), so a flight's steady record allocates
// three more than one with no zones, where version 3's built a vector and a string a zone. The
// counter sees the engine's own allocations; the names are `std::string`, outside it. And the
// line's bytes, printed for the page: the same sixty zones as versions 3 and 4 wrote them, and as
// version 5 does, **under a kilobyte in a steady record** (the figure
// frame-waits-on-the-card.md §17 set for the zones to ride every record; version 4 was 44 bytes
// over it), and twenty of them, a light scene's count.
TEST_CASE("flythrough: a record allocates nothing for zones it was not given") {
  const char* const names[] = {"cull",      "cull instances", "resolve classify", "trace",
                               "gi sample", "gi fold",        "accumulate",       "resolve.1"};
  // Sixty zones laid over a forest-sized 18 ms frame: every start from 0 to 17.7 ms, the lengths
  // from 20 microseconds to 5 ms, odd nanoseconds so no number prints short.
  gfx::GpuTimer::Zone zones[60];
  for (u32 z = 0; z < 60; ++z) {
    const u64 start = u64{z} * 295'013 + 7;
    const u64 length = z % 10 == 0 ? 4'987'651 : 20'011 + u64{z} * 3'001;
    zones[z] = timer_zone(names[z % 8], start, length);
  }
  FrameStats stats;
  stats.gpu.valid = false;
  (void)frame_record(stats, 0, 0, 0.0);  // whatever a first call settles, before any count
  u64 before = mem::allocations_on_thread();
  (void)frame_record(stats, 0, 0, 0.0);
  const u64 no_block = mem::allocations_on_thread() - before;
  stats.gpu.valid = true;
  stats.gpu.span_ms = 18.0;
  stats.gpu.first_ns = 1'000'000;
  before = mem::allocations_on_thread();
  const scene::FrameRecord off = frame_record(stats, 0, 0, 0.0);
  const u64 block_no_zones = mem::allocations_on_thread() - before;
  REQUIRE(off.gpu_frame.has_value());
  CHECK_FALSE(off.gpu_frame->zones_ns.has_value());
  CHECK(off.gpu_frame->first_ns == 1'000'000);
  stats.gpu.zones = zones;
  ZoneNames table;
  before = mem::allocations_on_thread();
  const scene::FrameRecord first = frame_record(stats, 0, 0, 0.0, &table);
  const u64 block_first = mem::allocations_on_thread() - before;
  before = mem::allocations_on_thread();
  const scene::FrameRecord steady = frame_record(stats, 0, 1, 0.0, &table);
  const u64 block_steady = mem::allocations_on_thread() - before;
  REQUIRE(steady.gpu_frame.has_value());
  REQUIRE(steady.gpu_frame->zones_ns.has_value());
  CHECK(steady.gpu_frame->zones_ns->name.size() == 60u);
  CHECK(steady.gpu_frame->zones_ns->added.empty());
  // The bytes: the record with no zones, version 3's form of the sixty (a JSON list built here by
  // hand, `{"name", "start_ms", "ms"}` a zone, as `frame_record` wrote it until R289 removed the
  // field), version 4's (the starts whole, by hand too), the file's first record and a steady one
  // of version 5, and a steady one of twenty zones.
  JsonValue old_form = schema::to_json(off);
  JsonValue old_zones = JsonValue::array();
  for (const gfx::GpuTimer::Zone& zone : zones) {
    JsonValue z = JsonValue::object();
    z.set("name", JsonValue(zone.name));
    z.set("start_ms", JsonValue(zone.start_ms));
    z.set("ms", JsonValue(zone.ms));
    old_zones.push_back(std::move(z));
  }
  old_form["gpu_frame"].set("zones", std::move(old_zones));
  JsonValue whole_form = schema::to_json(steady);
  JsonValue whole_starts = JsonValue::array();
  for (const gfx::GpuTimer::Zone& zone : zones)
    whole_starts.push_back(JsonValue(zone.start_ns));
  // `gap_ns` is two letters shorter than `start_ns`: the name is put back in the count below.
  whole_form["gpu_frame"]["zones_ns"].set("gap_ns", std::move(whole_starts));
  stats.gpu.zones = std::span<const gfx::GpuTimer::Zone>(zones, 20);
  const scene::FrameRecord twenty = frame_record(stats, 0, 2, 0.0, &table);
  const auto bytes = [](const scene::FrameRecord& r) {
    return write_json(schema::to_json(r), JsonWriteOptions{.pretty = false}).size();
  };
  const usize bytes_off = bytes(off);
  const usize bytes_old = write_json(old_form, JsonWriteOptions{.pretty = false}).size();
  const usize bytes_whole = write_json(whole_form, JsonWriteOptions{.pretty = false}).size() + 2;
  const usize bytes_first = bytes(first);
  const usize bytes_steady = bytes(steady);
  const usize bytes_twenty = bytes(twenty);
  MESSAGE("frame_record allocations: " << no_block << " with no GPU block, " << block_no_zones
                                       << " with one and no zones, " << block_first
                                       << " with sixty zones the file's first time, "
                                       << block_steady << " with sixty zones after");
  MESSAGE("record bytes: " << bytes_off << " with no zones; sixty zones add "
                           << bytes_old - bytes_off << " as version 3 wrote them, "
                           << bytes_whole - bytes_off << " as version 4 did, "
                           << bytes_first - bytes_off << " in a file's first version 5 record, "
                           << bytes_steady - bytes_off << " in a steady one; twenty zones add "
                           << bytes_twenty - bytes_off);
  CHECK(block_no_zones == no_block);
  CHECK(block_steady == block_no_zones + 3);  // the three lists, and no name
  CHECK(block_first >= block_steady);
  CHECK(bytes_steady < bytes_first);
  CHECK(bytes_steady - bytes_off < (bytes_old - bytes_off) / 2);
  CHECK(bytes_steady < bytes_whole);
  CHECK(bytes_steady - bytes_off < 1024u);
  CHECK(bytes_twenty - bytes_off < 1024u / 2);
}

// **Every millisecond of a frame is named** (R130, roadmap T71 part 3; apps.md, "The frame record's
// sections"): on a flight, each record's sections partition its own interval — host, slot wait,
// begin, fold, submission, tail — and sum to the wall time, which is the next record's `frame_ms`.
// A host's turn that sleeps lands in `host_ms`, not in a remainder. Before R130 the record's
// fields summed to a fraction of the frame on the owner's hitches and named none of the rest.
TEST_CASE("flythrough: a frame's sections sum to its wall time, and a slow host turn is named") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  World world;
  REQUIRE_MESSAGE(world.write(), world.error);
  // The zones are published only by a renderer made with `renderer.frame.zones` on (R285).
  const ZonesTunable zones_on("true");
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, world.desc, RenderSettings{}, 160, 96), rig.error);
  CameraPath path;
  REQUIRE_MESSAGE(parse_camera_path(k_path_json, &rig.data.terrain, path, world.error),
                  world.error);
  FlightOptions options;
  options.frames = 12;
  options.warmup = 2;
  options.frames_in_flight = 2;
  options.measure_world = true;
  // Frame 5's host turn sleeps 30 ms: it must come back as that frame's `host_ms`. Frame 8's keeps
  // the thread away for a quarter of a second (R228). Each sleep is judged as the clock saw it, and
  // what follows frame 8's against the card's own record of frame 7, never against a bound on how
  // fast the host or a shared card ran (T293).
  struct Sleeper {
    f64 slept_ms[12] = {};  // each recorded frame's sleep, as long as it really was
    static bool turn(void* context, const FlightStep& step, std::string*) {
      const u32 ms = !step.recorded ? 0u : step.frame == 5 ? 30u : step.frame == 8 ? 250u : 0u;
      if (ms == 0 || step.frame >= 12) return true;
      const auto from = std::chrono::steady_clock::now();
      std::this_thread::sleep_for(std::chrono::milliseconds(ms));
      static_cast<Sleeper*>(context)->slept_ms[step.frame] =
          std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - from).count();
      return true;
    }
  };
  Sleeper sleeper;
  options.before_frame = &Sleeper::turn;
  options.before_frame_context = &sleeper;
  Flight flight;
  std::string error;
  REQUIRE_MESSAGE(fly_camera_path(rig.renderer, path, options, flight, &error), error);
  REQUIRE(flight.records.size() == 12);
  for (u32 i = 0; i < flight.records.size(); ++i) {
    const scene::FrameRecord& r = flight.records[i];
    CAPTURE(i);
    REQUIRE(r.sections.has_value());
    const scene::FrameSections& s = *r.sections;
    const f64 sum = s.host_ms + s.slot_wait_ms + s.begin_ms + s.fold_ms + s.acquire_ms +
                    s.ticks_ms + s.submit_ms + s.after_ms + s.present_ms + s.tail_ms;
    CHECK(s.wall_ms > 0.0);
    CHECK(std::abs(sum - s.wall_ms) < 0.01);  // the parts partition the frame
    CHECK(std::abs(s.other_ms) < 0.01);
    CHECK(s.resize_ms <= s.begin_ms + 1e-9);
    // The interval is the record's own frame time (version 25, W155; until then the next
    // record's), measured by the same clock.
    CHECK(std::abs(r.frame_ms - s.wall_ms) < 0.01);
    // Beside the parts (version 2, W155): the thread's own CPU and the rest of the wall time.
    CHECK(s.thread_cpu_ms >= 0.0);
    CHECK(s.off_cpu_ms >= 0.0);
    CHECK(s.off_cpu_ms <= s.wall_ms + 1e-9);
  }
  // Every frame's host section holds its own turn's sleep, and frame 5's interval holds frame 5's:
  // the sleep is the frame's own, not the next one's. (A bound on frame 4's host turn held it under
  // 30 ms, which a host descheduled for that long can break; frame 5 holding its own sleep is the
  // attribution.)
  for (u32 i = 0; i < flight.records.size(); ++i) {
    CAPTURE(i);
    CHECK(flight.records[i].sections->host_ms >= sleeper.slept_ms[i] - 0.01);
  }
  CHECK(sleeper.slept_ms[5] >= 30.0);
  CHECK(flight.records[5].frame_ms >= sleeper.slept_ms[5] - 0.01);
  // **The frame on the GPU's own clock** (W155): every frame's two marks came back; the span holds
  // every zone, so it is never under their sum; and where the clock is calibrated the frame's slot
  // wait is split into three parts that sum to it. Counted, not timed.
  u32 spans = 0;
  u32 split = 0;
  u32 calibrated = 0;
  Vector<std::string> table;  // the flight's zone names, from its records in order (R289)
  for (const scene::FrameRecord& r : flight.records) {
    CAPTURE(r.frame);
    if (!r.gpu_frame.has_value()) continue;
    const scene::FrameGpu& g = *r.gpu_frame;
    ++spans;
    REQUIRE(r.gpu_ms.has_value());
    CHECK(g.span_ms + 1e-3 >= r.gpu_ms->total);
    CHECK(g.untimed_ms >= 0.0);
    CHECK(std::abs(g.untimed_ms - std::max(0.0, g.span_ms - r.gpu_ms->total)) < 1e-9);
    // R285 (since FrameGpu version 4 in whole nanoseconds, R289): every zone the timer named, in
    // recording order, each beginning inside the span, at or after the end of the zone before it
    // (the timer writes each mark after every earlier command), and ending inside the span; their
    // lengths are the buckets' total, each rounded to the nanosecond once. Every name index is in
    // the table the flight's records built so far, in their order.
    REQUIRE(g.zones_ns.has_value());
    const scene::FrameZones& zn = *g.zones_ns;
    for (const std::string& n : zn.added) {
      CHECK(std::find(table.begin(), table.end(), n) == table.end());  // a name joins once
      table.push_back(n);
    }
    REQUIRE_FALSE(zn.name.empty());
    const Vector<u32> starts = zone_starts(zn);  // from the gaps (FrameGpu version 5)
    REQUIRE(starts.size() == zn.name.size());
    CHECK(zn.dropped == 0u);
    const f64 span_ns = g.span_ms * 1.0e6;
    u64 sum_ns = 0;
    for (u32 z = 0; z < zn.name.size(); ++z) {
      CAPTURE(z);
      CHECK(u32{zn.name[z]} < table.size());
      CHECK(static_cast<f64>(starts[z]) + static_cast<f64>(zn.ns[z]) <= span_ns + 1.0e3);
      if (z > 0) CHECK(u64{starts[z]} + 1'000 >= u64{starts[z - 1]} + zn.ns[z - 1]);
      sum_ns += zn.ns[z];
    }
    // The last zone ends past the first's start: the starts are read, not left at zero.
    CHECK(starts.back() > starts.front());
    CHECK(std::abs(static_cast<f64>(sum_ns) / 1.0e6 - r.gpu_ms->total) <
          1.0e-6 * static_cast<f64>(zn.name.size() + 1));
    if (g.calibrated) {
      ++calibrated;
      CHECK(g.first_ns != 0);
      CHECK(g.queued_ms >= 0.0);
      CHECK(g.elsewhere_ms >= 0.0);
      CHECK(g.elsewhere_ms <= g.queued_ms + 1e-9);
      // R228: the card between two frames, and of it what waited for the submission.
      CHECK(g.idle_ms >= 0.0);
      CHECK(g.starved_ms >= 0.0);
    }
    if (g.wait_split) {
      ++split;
      CHECK(g.wait_gpu_ms >= 0.0);
      CHECK(g.wait_before_ms >= -1e-9);
      CHECK(g.wait_late_ms >= 0.0);
      CHECK(std::abs(g.wait_gpu_ms + g.wait_before_ms + g.wait_late_ms - r.cpu.wait) < 1e-6);
    }
  }
  MESSAGE("gpu_frame: " << spans << " spans, " << calibrated << " calibrated, " << split
                        << " waits split, of " << flight.records.size());
  CHECK(spans == flight.records.size());
  CHECK(split == calibrated);
  // R228, the thread's own facts (record version 30), judged by the records and not by a clock: no
  // frame of a steady flight stops for the whole device. Frame 8 began its measured sleep after
  // frame 7 was submitted, and the card was done with frame 7 by its queueing and its span after
  // that submission (frame 7's own record), so by at least `lead` before frame 8 began: the card
  // waited for the thread at least that long (`starved_ms`), and with a lead of more than a
  // millisecond frame 6's slot, which frame 8 waits for, had completed, so the wait did not stop.
  // A card its own record shows held past the sleep (another process's work) leaves no such lead,
  // and only then is the wait not judged (T293: the bounds were 125 ms of starving and a quarter second for frame 6, which
  // such a card can break). A device that does not calibrate its clock is judged as before, and
  // there the check is a bound on the card's speed that nothing parks: it assumes the card is done
  // with frame 6 inside frame 8's 250 ms sleep (T293 lists it among the cases left).
  for (const scene::FrameRecord& r : flight.records) {
    CAPTURE(r.frame);
    CHECK(r.device_waits == 0u);
  }
  const scene::FrameRecord& slept = flight.records[8];
  const scene::FrameRecord& before = flight.records[7];
  CHECK(sleeper.slept_ms[8] >= 250.0);
  CHECK(slept.sections->host_ms >= sleeper.slept_ms[8] - 0.01);
  if (slept.gpu_frame.has_value() && slept.gpu_frame->calibrated && before.gpu_frame.has_value() &&
      before.gpu_frame->calibrated) {
    const f64 lead = sleeper.slept_ms[8] - before.gpu_frame->queued_ms - before.gpu_frame->span_ms;
    MESSAGE("frame 8: slept " << sleeper.slept_ms[8] << " ms, the card done with frame 7 at least "
                              << lead << " ms before it began; starved "
                              << slept.gpu_frame->starved_ms << " ms, wait "
                              << std::string(slept.wait_blocked ? "stopped" : "did not stop"));
    CHECK(slept.gpu_frame->starved_ms >= lead - 0.5);
    if (lead > 1.0)
      CHECK_FALSE(slept.wait_blocked);
    else
      MESSAGE("the card was busy past frame 8's sleep: its wait is not judged");
  } else {
    // A bound on the card's speed, with no clock to judge it by (above).
    MESSAGE("frames 7 and 8 not calibrated on this device: starved_ms is not checked");
    CHECK_FALSE(slept.wait_blocked);
  }
}

// **The zones are opt-in** (R285; bench.md, "The read by starts"): a renderer made with
// `renderer.frame.zones` at its default, off, publishes no zones, so every record of a flight has
// its GPU block (the span came back) and no zone in it, and its first mark is still there where the
// clock is calibrated. The other side, on, is the case above.
TEST_CASE("flythrough: a flight's records carry no zones unless renderer.frame.zones is on") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  World world;
  REQUIRE_MESSAGE(world.write(), world.error);
  const ZonesTunable zones_off("false");
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, world.desc, RenderSettings{}, 160, 96), rig.error);
  CameraPath path;
  REQUIRE_MESSAGE(parse_camera_path(k_path_json, &rig.data.terrain, path, world.error),
                  world.error);
  FlightOptions options;
  options.frames = 6;
  options.warmup = 2;
  options.frames_in_flight = 2;
  Flight flight;
  std::string error;
  REQUIRE_MESSAGE(fly_camera_path(rig.renderer, path, options, flight, &error), error);
  REQUIRE(flight.records.size() == 6);
  u32 spans = 0;
  for (const scene::FrameRecord& r : flight.records) {
    CAPTURE(r.frame);
    if (!r.gpu_frame.has_value()) continue;
    ++spans;
    CHECK_FALSE(r.gpu_frame->zones_ns.has_value());
    if (r.gpu_frame->calibrated) CHECK(r.gpu_frame->first_ns != 0);
  }
  CHECK(spans == flight.records.size());
}

// **The frame thread's priority is the host's** (R228; renderer.md, "What a slot wait was"): a
// renderer made with the default leaves the thread that begins its frames as it found it; one made
// with `frame_priority` 2 raises it to the highest (Windows: elsewhere an unprivileged thread
// cannot be raised), and puts back what it found when it goes. Before the mend every renderer
// raised its caller's thread and nothing put it back, so every later case of the executable ran
// at the highest priority.
TEST_CASE("flythrough: the frame thread's priority is the host's, and the renderer puts it back") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  World world;
  REQUIRE_MESSAGE(world.write(), world.error);
  // On a thread of its own, which starts at the OS's default: the executable's main thread is
  // whatever the cases before this one left it, which is the fault this case is about.
  std::thread frames([&] {
    const platform::ThreadPriority found = platform::current_thread_priority();
    for (const u8 asked : {u8{0}, u8{2}}) {
      CAPTURE(int(asked));
      {
        Rig rig;
        CameraPath path;
        FlightOptions options;
        options.frames = 3;
        options.warmup = 1;
        Flight flight;
        std::string error;
        const bool flown = rig.build(gpu.device, world.desc, RenderSettings{}, 64, 48, asked) &&
                           parse_camera_path(k_path_json, &rig.data.terrain, path, error) &&
                           fly_camera_path(rig.renderer, path, options, flight, &error);
        CHECK_MESSAGE(flown, rig.error << error);
        if (!flown) return;
#if ENGINE_PLATFORM_WINDOWS
        CHECK(platform::current_thread_priority() ==
              (asked == 2 ? platform::ThreadPriority::High : found));
#endif
      }
      CHECK(platform::current_thread_priority() == found);  // the renderer is gone, and its raise
    }
  });
  frames.join();
}

// **What owns no pixel** (R417; coverage_census.h). Under the ray path nothing hidden is dropped
// from the drawn run, so at the path's frame 3, where the eye holds behind the ridge, the cubes
// are drawn and own no pixel: every cube entry's instance is unseen, some other instance (the
// ground) is seen, and each frame's classes sum, caster flag by caster flag, to what the chain's
// census counts of the same frame (`VisibleCensus::chain`, kinds 0 to 7).
TEST_CASE("flythrough: the coverage census counts the cubes behind the ridge unseen under rt") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  World world;
  REQUIRE_MESSAGE(world.write(), world.error);
  RenderSettings settings;
  settings.raster = RasterMode::RayTrace;
  settings.shadows = ShadowMode::Off;
  constexpr u32 k_width = 170;
  constexpr u32 k_height = 98;
  Rig rig;
  if (!rig.build(gpu.device, world.desc, settings, k_width, k_height)) {
    const bool unavailable = rig.error == "unavailable";
    if (unavailable) {
      MESSAGE("the ray path is unavailable on " << gpu.device.adapter().name);
      return;
    }
    FAIL(rig.error);
  }
  CameraPath path;
  REQUIRE_MESSAGE(parse_camera_path(k_path_json, &rig.data.terrain, path, world.error),
                  world.error);
  VisibleCensus census;
  REQUIRE_MESSAGE(census.create(gpu.device, rig.scene, &world.error), world.error);
  CaptureChannels channels;
  channels.color = false;
  channels.ids = true;
  // The coverage tally's entries of one caster flag over the chain's kinds, as the chain counts.
  const auto covered = [](const CoverageTally& t, u32 caster) {
    u64 n = 0;
    for (u32 v = 0; v < k_coverage_classes; ++v)
      for (u32 r = 0; r < k_coverage_ranks; ++r)
        for (u32 k = 0; k < VisibleCensus::k_chain_kinds; ++k)
          n += t.cells[CoverageTally::cell(caster, v, r, k)].entries;
    return n;
  };
  const u32 frames = path.frame_count();
  REQUIRE(frames > 3);
  for (u32 f = 0; f <= 3; ++f) {
    CAPTURE(f);
    FrameDesc frame;
    frame.camera = camera_path_frame(path, f, frames);
    frame.frame_index = f;
    CapturedFrame shot;
    REQUIRE_MESSAGE(rig.renderer.capture(frame, channels, shot, &world.error), world.error);
    REQUIRE(shot.ids.size() == static_cast<usize>(k_width) * k_height * k_id_words);
    Vector<u32> levels;
    Vector<u32> meshes;
    REQUIRE_MESSAGE(census.count(rig.data, rig.scene, rig.renderer.stats(), levels, meshes,
                                 &world.error),
                    world.error);
    const u64 drawn_before = covered(census.coverage(), 0);
    const u64 casters_before = covered(census.coverage(), 1);
    const std::span<const u32> ids(shot.ids.data(), shot.ids.size());
    REQUIRE_MESSAGE(
        census.count_coverage(rig.data, rig.scene, rig.renderer.stats(), ids, &world.error),
        world.error);
    u64 chain_drawn = 0;
    u64 chain_casters = 0;
    for (u32 r = 0; r < VisibleCensus::k_chain_ranks; ++r) {
      for (u32 k = 0; k < VisibleCensus::k_chain_kinds; ++k) {
        chain_drawn += census.chain()[r * VisibleCensus::k_chain_kinds + k];
        chain_casters +=
            census.chain()[(VisibleCensus::k_chain_ranks + r) * VisibleCensus::k_chain_kinds + k];
      }
    }
    CHECK(covered(census.coverage(), 0) - drawn_before == chain_drawn);
    CHECK(covered(census.coverage(), 1) - casters_before == chain_casters);
  }
  Vector<u64> pairs;
  REQUIRE_MESSAGE(census.pairs(rig.scene, rig.renderer.stats(), pairs, &world.error), world.error);
  u32 cube_entries = 0;
  u32 cube_entries_seen = 0;
  bool other_seen = false;
  for (const u64 pair : pairs) {
    const u32 instance = static_cast<u32>(pair >> 32);
    const bool seen = census.coverage_instance_seen(instance);
    if (rig.scene.instance_mesh(instance) == 0) {
      ++cube_entries;
      cube_entries_seen += seen ? 1u : 0u;
    } else if (seen) {
      other_seen = true;
    }
  }
  MESSAGE("cube entries drawn at frame 3: " << cube_entries << ", of them seen: "
                                            << cube_entries_seen);
  CHECK(cube_entries > 0);  // the premise: the ray path keeps the hidden cubes in its drawn run
  CHECK(cube_entries_seen == 0);
  CHECK(other_seen);
  const CoverageCell unseen = census.coverage().total(0, k_coverage_instance_unseen);
  CHECK(unseen.entries >= cube_entries);
  CHECK(census.coverage().frames == 4);
  CHECK(census.coverage().frames_compared == 3);
}

namespace {

// One tunable for one case, put back after it.
struct HeldTunable {
  tunables::Tunable* tunable = nullptr;
  std::string previous;
  HeldTunable(const char* name, const char* value) {
    tunable = tunables::find(name);
    REQUIRE(tunable != nullptr);
    tunable->append_value(previous);
    REQUIRE(tunable->set_from_text(value));
  }
  ~HeldTunable() {
    if (tunable != nullptr) (void)tunable->set_from_text(previous);
  }
};

// What the cull pass keeps of a camera's frame, by its own tests (cluster_cull.slang: the cut, the
// frustum, the sun's caster volume, the cone) on the CPU, and so on every machine. A copy for a
// rigid scene with no coverage, at the default cone and caster settings, and for nothing else: it
// tests every rigid instance of uniform scale by its cone, knows no deformation's padding, terrain
// level, cross-fade, foliage threshold or Hi-Z, and reads neither the cone's switch nor the
// casters'. The cone is the pass's own reading of it (`cone_test`), with the axis normalized, and
// not `geometry::cluster_backfacing`'s, which takes the packed axis at the length it has.
struct KeptOnCpu {
  Vector<u64> drawn;    // `instance << 32 | cluster`, in order, as VisibleCensus::pairs gives them
  Vector<u64> casters;  // the same, of the pairs kept only as casters
  u32 caster_only = 0;  // clusters some pair keeps as a caster and no pair draws
  // The cone's test against the same cosine in doubles, over every pair's cone (a mesh's cones once
  // an instance); how many of them the packed axis alone would answer otherwise; and the nearest a
  // pair the frustum and the cut let through comes to its cone's edge.
  u32 cones = 0;
  f64 cone_error = 0.0;
  u32 packed_apart = 0;
  f64 cone_nearest = 2.0;
};

// The cull pass's cone test (cluster_cull.slang, `backfacing` and what it is handed), operation for
// operation: the apex and the axis moved into the frame's space, whose origin is the camera, and
// the axis normalized there. The stored axis is up to 0.7 % off unit length, so the packed reading
// and this one part near a cone's edge.
struct ConeTest {
  bool usable = false;  // the cluster has a cone, and the camera is not on its apex
  f32 cosine = 0.0f;
  f32 cutoff = 1.0f;
  bool backfacing() const { return usable && cosine >= cutoff; }
};

ConeTest cone_test(const geometry::ClusterDesc& desc, const Mat4& to_frame) {
  const geometry::NormalCone cone = geometry::decode_cone(desc.cone);
  ConeTest out;
  out.cutoff = cone.cutoff;
  if (cone.cutoff >= 1.0f) return out;
  const Vec3 to_apex = transform_point(to_frame, desc.cone_apex);
  const Vec3 axis = normalize(transform_direction(to_frame, cone.axis));
  const f32 distance = length(to_apex);
  if (distance <= 1e-12f) return out;
  out.usable = true;
  out.cosine = dot(to_apex * (1.0f / distance), axis);
  return out;
}

// The cosine `cone_test` compares, in doubles and from the packed bytes: the angle at the camera
// between the apex and the axis, which has no length to forget.
f64 cone_cosine_exact(const geometry::ClusterDesc& desc, const Mat4& to_frame) {
  const f32 apex[3] = {desc.cone_apex.x, desc.cone_apex.y, desc.cone_apex.z};
  f64 along = 0.0;
  f64 apex_squared = 0.0;
  f64 axis_squared = 0.0;
  for (u32 r = 0; r < 3; ++r) {
    f64 to_apex = static_cast<f64>(to_frame.at(r, 3));
    f64 axis = 0.0;
    for (u32 c = 0; c < 3; ++c) {
      const f64 m = static_cast<f64>(to_frame.at(r, c));
      to_apex += m * static_cast<f64>(apex[c]);
      axis += m * static_cast<f64>(static_cast<i8>((desc.cone >> (8 * c)) & 0xffu));
    }
    along += to_apex * axis;
    apex_squared += to_apex * to_apex;
    axis_squared += axis * axis;
  }
  return along / std::sqrt(apex_squared * axis_squared);
}

// The first pair of `a` that `b` does not hold, by name; empty when `b` holds them all. `b` sorted.
std::string first_missing(const Vector<u64>& a, const Vector<u64>& b) {
  for (const u64 pair : a) {
    if (!std::binary_search(b.begin(), b.end(), pair))
      return "instance " + n(static_cast<u32>(pair >> 32)) + ", cluster " +
             n(static_cast<u32>(pair));
  }
  return {};
}

// The sun's volume alone: the stand-in point lights' volumes, which the frame has beside it, only
// add casters.
KeptOnCpu kept_on_cpu(const SceneData& data, const Camera& camera, const RenderSettings& settings,
                      u32 width, u32 height) {
  ViewSet views;
  std::string error;
  REQUIRE_MESSAGE(views.build(ViewSetDesc{}, width, height, &error), error);
  views.update(camera);
  const Mat4& view_proj = views[0].view_proj;  // the frame's space: the eye at the origin
  const Frustum frustum = frustum_from_view_proj(view_proj);
  const CasterBounds bounds{relative(data.center, camera.position), data.radius};
  CasterVolume volume;
  REQUIRE(fit_directional_caster_volume(view_proj, lighting_options(settings).sun,
                                        settings.shadow_distance, bounds, volume));
  geometry::LodView cut;
  cut.znear = camera.znear;
  cut.proj_scale = views[0].proj_scale;
  cut.threshold_px = settings.lod_px;
  constexpr u8 k_drawn = 1;
  constexpr u8 k_caster = 2;
  Vector<u8> kept;
  kept.assign(data.lod.mesh.clusters.size(), u8{0});
  KeptOnCpu out;
  for (u32 i = 0; i < data.instances.size(); ++i) {
    const gfx::InstanceDesc& instance = data.instances[i];
    const Mat4 to_frame = gfx::instance_matrix(instance, frame_eye(camera));
    const Vec3 eye_in_mesh = transform_point(inverse(to_frame), Vec3{});
    const bool uniform = (instance.flags & gfx::k_instance_uniform_scale) != 0;
    const auto moved = [&](const Vec4& sphere) {
      return Vec4{transform_point(to_frame, sphere.xyz()), sphere.w * instance.scale_max};
    };
    const geometry::ClusterMeshPart& part = data.parts[instance.mesh];
    for (u32 k = 0; k < part.cluster_count; ++k) {
      const u32 c = part.first_cluster + k;
      const geometry::ClusterDesc& desc = data.lod.mesh.clusters[c];
      const ConeTest cone = uniform ? cone_test(desc, to_frame) : ConeTest{};
      if (cone.usable) {
        ++out.cones;
        const f64 exact = cone_cosine_exact(desc, to_frame);
        out.cone_error = std::max(out.cone_error, std::fabs(static_cast<f64>(cone.cosine) - exact));
        const bool packed = geometry::cluster_backfacing(desc, eye_in_mesh);
        out.packed_apart += packed != cone.backfacing() ? 1u : 0u;
      }
      geometry::ClusterLodDesc lod = data.lod.lod[c];
      lod.own = moved(lod.own);
      lod.parent = moved(lod.parent);
      lod.own_error *= instance.scale_max;
      if (lod.parent_error < geometry::k_lod_terminal_error) lod.parent_error *= instance.scale_max;
      if (!geometry::lod_selects(lod, cut)) continue;
      const Vec3 center = transform_point(to_frame, desc.center);
      const f32 radius = desc.radius * instance.scale_max;
      const bool inside = frustum_contains_sphere(frustum, center, radius);
      if (!inside && !caster_volume_contains_sphere(volume, center, radius)) continue;
      if (inside && cone.usable) {
        out.cone_nearest =
            std::min(out.cone_nearest, std::fabs(static_cast<f64>(cone.cosine - cone.cutoff)));
      }
      const bool caster = !inside || cone.backfacing();
      kept[c] = static_cast<u8>(kept[c] | (caster ? k_caster : k_drawn));
      (caster ? out.casters : out.drawn).push_back(u64{i} << 32 | c);
    }
  }
  for (const u8 bits : kept)
    out.caster_only += bits == k_caster ? 1u : 0u;
  return out;
}

}  // namespace

// **What a frame reaches, against the frame's own counts** (W430; reach_census.h). Rasterized with
// traced shadows and no occlusion culling: the lists hold what the statistics say, the camera's
// rays hit what was drawn and never what is only a caster, and the sun's stop on something.
TEST_CASE("flythrough: the reach census counts the frame's runs and its rays' hits") {
  constexpr u32 k_width = 170;
  constexpr u32 k_height = 98;
  World world;
  REQUIRE_MESSAGE(world.write(), world.error);
  RenderSettings settings;
  settings.shadows = ShadowMode::RayTraced;
  settings.occlusion = false;
  // The witness, on the CPU and so with no device too: the frame below draws clusters and keeps
  // others only as casters. Without both, what the case says of casters holds as 0 == 0.
  KeptOnCpu expected;
  {
    SceneData data;
    REQUIRE_MESSAGE(load_scene(world.desc, data, world.error), world.error);
    CameraPath flown;
    REQUIRE_MESSAGE(parse_camera_path(k_path_json, &data.terrain, flown, world.error), world.error);
    const u32 last = flown.frame_count() - 1;
    expected =
        kept_on_cpu(data, camera_path_frame(flown, last, last + 1), settings, k_width, k_height);
    MESSAGE("on the CPU: " << expected.drawn.size() << " pairs drawn, " << expected.casters.size()
                           << " kept as casters, " << expected.caster_only
                           << " clusters casters alone");
    MESSAGE("cones: " << expected.cones << " tested, at most " << expected.cone_error
                      << " from the cosine in doubles, " << expected.packed_apart
                      << " answered otherwise by the packed axis; the nearest pair to its edge "
                      << expected.cone_nearest);
    REQUIRE(expected.drawn.size() > 0);
    REQUIRE(expected.caster_only > 0);
    // The copy's cone is the cull pass's: the cosine of the axis' direction, whatever its length.
    REQUIRE(expected.cones > 0);
    CHECK(expected.cone_error < 1e-5);
    // And no pair the frame tests stands so near its cone's edge that rounding could settle it one
    // way here and the other on a card.
    CHECK(expected.cone_nearest > 1e-5);
  }
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  Rig rig;
  if (!rig.build(gpu.device, world.desc, settings, k_width, k_height)) {
    const bool unavailable = rig.error == "unavailable";
    if (unavailable) {
      MESSAGE("traced shadows are unavailable on " << gpu.device.adapter().name);
      return;
    }
    FAIL(rig.error);
  }
  // The device traces shadows and the renderer was built to trace them, so the census's rays have
  // structures to ask: refusing them here is a fault and never a poorer device, which left above.
  std::string why;
  const bool reach_rays_available = ReachRays::available(rig.renderer.settings(), gpu.device, &why);
  REQUIRE_MESSAGE(reach_rays_available, why);
  CameraPath path;
  REQUIRE_MESSAGE(parse_camera_path(k_path_json, &rig.data.terrain, path, world.error),
                  world.error);
  VisibleCensus census;
  REQUIRE_MESSAGE(census.create(gpu.device, rig.scene, &world.error), world.error);
  CHECK(reach_summary(census.reach(), 1).is_null());
  CaptureChannels channels;
  channels.color = false;
  channels.ids = true;
  const u32 frames = path.frame_count();
  REQUIRE(frames > 0);
  FrameDesc frame;
  frame.camera = camera_path_frame(path, frames - 1, frames);  // over the ridge, the cubes in view
  CapturedFrame shot;
  REQUIRE_MESSAGE(rig.renderer.capture(frame, channels, shot, &world.error), world.error);
  // With the tunable at its default the call succeeds and counts nothing.
  REQUIRE_MESSAGE(census.count_reach(rig.scene, rig.renderer, frame, &world.error), world.error);
  CHECK(census.reach().frames() == 0);
  const HeldTunable counted("renderer.rt.census_reach", "true");
  REQUIRE_MESSAGE(census.count_reach(rig.scene, rig.renderer, frame, &world.error), world.error);
  const Stats& stats = rig.renderer.stats();
  const ReachFrame& one = census.reach().last();
  CHECK(one.rays);
  CHECK(one.drawn_entries == stats.visible_pairs());
  REQUIRE(stats.shadow_casters > 0);  // the premise: the frame kept casters to count
  CHECK(one.caster_entries == stats.shadow_casters);
  // The witness against the card: the picture's pairs are the same, and the card's casters are at
  // least the CPU's, which has the sun's volume alone where the frame has the point lights' too.
  // The counts, and then the pairs, so that a red names the first one the two sides disagree on.
  CHECK(expected.drawn.size() == stats.visible_pairs());
  CHECK(expected.casters.size() <= stats.shadow_casters);
  Vector<u64> drawn;
  Vector<u64> casters;
  REQUIRE_MESSAGE(census.pairs(rig.scene, stats, drawn, &world.error), world.error);
  REQUIRE_MESSAGE(census.pairs(rig.scene, stats, casters, &world.error, true), world.error);
  const std::string cpu_only = first_missing(expected.drawn, drawn);
  const std::string card_only = first_missing(drawn, expected.drawn);
  const std::string caster_lost = first_missing(expected.casters, casters);
  CHECK_MESSAGE(cpu_only.empty(), "drawn on the CPU and not by the card: " << cpu_only);
  CHECK_MESSAGE(card_only.empty(), "drawn by the card and not on the CPU: " << card_only);
  CHECK_MESSAGE(caster_lost.empty(), "a caster on the CPU and not on the card: " << caster_lost);
  CHECK(one.cascade_entries == 0);
  const auto clusters = [&one](ReachClass c) {
    return one.reach.clusters[static_cast<u32>(c)].count;
  };
  CHECK(clusters(ReachClass::drawn) > 0);
  CHECK(clusters(ReachClass::hit_camera) > 0);
  CHECK(clusters(ReachClass::hit_shadow) > 0);
  CHECK(clusters(ReachClass::hit_bounce) > 0);
  u32 caster_only = 0;
  u32 camera_on_casters = 0;
  for (const u8 bits : census.reach().walk_clusters()) {  // one frame: the walk is the frame
    if (!reach_in_class(bits, ReachClass::caster_only)) continue;
    ++caster_only;
    if ((bits & k_reach_ray_camera) != 0) ++camera_on_casters;
  }
  MESSAGE("reach: " << stats.shadow_casters << " pairs kept as casters, " << caster_only
                    << " clusters casters alone, " << camera_on_casters
                    << " of them hit by the camera's rays");
  REQUIRE(caster_only > 0);  // the premise: with none, the next line holds of nothing
  CHECK(camera_on_casters == 0);
  // The tables are the scene's, and a second frame keeps the count.
  CHECK(census.reach().tables().mesh_of_cluster.size() == rig.data.lod.lod.size());
  REQUIRE_MESSAGE(rig.renderer.capture(frame, channels, shot, &world.error), world.error);
  REQUIRE_MESSAGE(census.count_reach(rig.scene, rig.renderer, frame, &world.error), world.error);
  CHECK(census.reach().frames() == 2);
  CHECK(census.reach().last().drawn_entries == rig.renderer.stats().visible_pairs());
}

// The low setting: cascaded maps and no acceleration structures. The cascades' runs are counted,
// and every class that needs a ray is null rather than none.
TEST_CASE("flythrough: the reach census counts the cascades' runs and claims no ray") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  World world;
  REQUIRE_MESSAGE(world.write(), world.error);
  RenderSettings settings;
  settings.shadows = ShadowMode::Cascaded;
  Rig rig;
  if (!rig.build(gpu.device, world.desc, settings, 170, 98)) {
    const bool unavailable = rig.error == "unavailable";
    if (unavailable) {
      MESSAGE("the cascades are unavailable on " << gpu.device.adapter().name);
      return;
    }
    FAIL(rig.error);
  }
  CameraPath path;
  REQUIRE_MESSAGE(parse_camera_path(k_path_json, &rig.data.terrain, path, world.error),
                  world.error);
  VisibleCensus census;
  REQUIRE_MESSAGE(census.create(gpu.device, rig.scene, &world.error), world.error);
  CaptureChannels channels;
  channels.color = false;
  channels.ids = true;
  const u32 frames = path.frame_count();
  REQUIRE(frames > 0);
  FrameDesc frame;
  frame.camera = camera_path_frame(path, frames - 1, frames);
  CapturedFrame shot;
  REQUIRE_MESSAGE(rig.renderer.capture(frame, channels, shot, &world.error), world.error);
  const HeldTunable counted("renderer.rt.census_reach", "true");
  REQUIRE_MESSAGE(census.count_reach(rig.scene, rig.renderer, frame, &world.error), world.error);
  const Stats& stats = rig.renderer.stats();
  const ReachFrame& one = census.reach().last();
  CHECK_FALSE(one.rays);
  CHECK(one.drawn_entries == stats.visible_pairs());
  CHECK(stats.shadow_pairs > 0);
  CHECK(one.cascade_entries == stats.shadow_pairs);
  const JsonValue block = reach_summary(census.reach(), 1);
  const JsonValue* walk = block.find("walk");
  REQUIRE(walk != nullptr);
  const JsonValue* hit = walk->find("hit");
  const JsonValue* casters = walk->find("caster_only");
  REQUIRE(hit != nullptr);
  REQUIRE(casters != nullptr);
  CHECK(hit->is_null());
  CHECK_FALSE(casters->is_null());
}

TEST_CASE("flythrough: occlusion culling changes no pixel on the path, and culls what is hidden") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  World world;
  REQUIRE_MESSAGE(world.write(), world.error);
  RenderSettings on;
  on.shadows = ShadowMode::Off;
  RenderSettings off = on;
  off.occlusion = false;
  constexpr u32 k_width = 170;  // a multiple of neither the 32-pixel tile nor anything else
  constexpr u32 k_height = 98;
  Rig with;
  Rig without;
  REQUIRE_MESSAGE(with.build(gpu.device, world.desc, on, k_width, k_height), with.error);
  REQUIRE_MESSAGE(without.build(gpu.device, world.desc, off, k_width, k_height), without.error);
  REQUIRE(with.resolved.occlusion);
  REQUIRE_FALSE(without.resolved.occlusion);
  CameraPath path;
  REQUIRE_MESSAGE(parse_camera_path(k_path_json, &with.data.terrain, path, world.error),
                  world.error);
  VisibleCensus census_with;
  VisibleCensus census_without;
  REQUIRE_MESSAGE(census_with.create(gpu.device, with.scene, &world.error), world.error);
  REQUIRE_MESSAGE(census_without.create(gpu.device, without.scene, &world.error), world.error);
  CaptureChannels channels;
  channels.ids = true;
  const u32 frames = path.frame_count();
  u32 frames_differing = 0;
  u64 surface = 0;
  u64 colour = 0;
  u32 hidden_with = 0;
  u32 hidden_without = 0;
  u32 cubes_last = 0;
  for (u32 f = 0; f < frames; ++f) {
    FrameDesc frame;
    frame.camera = camera_path_frame(path, f, frames);
    frame.frame_index = f;
    CapturedFrame a;
    CapturedFrame b;
    REQUIRE_MESSAGE(with.renderer.capture(frame, channels, a, &world.error), world.error);
    REQUIRE_MESSAGE(without.renderer.capture(frame, channels, b, &world.error), world.error);
    Vector<u32> levels;
    Vector<u32> meshes_with;
    Vector<u32> meshes_without;
    REQUIRE_MESSAGE(census_with.count(with.data, with.scene, with.renderer.stats(), levels,
                                      meshes_with, &world.error),
                    world.error);
    REQUIRE_MESSAGE(census_without.count(without.data, without.scene, without.renderer.stats(),
                                         levels, meshes_without, &world.error),
                    world.error);
    // Frames 3 to 6: the eye holds behind the ridge and the history has settled.
    if (f >= 3 && f <= 6) {
      hidden_with += meshes_with[0];
      hidden_without += meshes_without[0];
    }
    if (f + 1 == frames) cubes_last = meshes_with[0];
    u64 frame_surface = 0;
    u64 frame_colour = 0;
    for (u32 p = 0; p < k_width * k_height; ++p) {
      for (u32 c = 0; c < 4; ++c)
        frame_colour += a.color[p * 4 + c] != b.color[p * 4 + c] ? 1u : 0u;
      for (u32 w = 0; w < 2; ++w)
        frame_surface += a.ids[p * k_id_words + w] != b.ids[p * k_id_words + w] ? 1u : 0u;
    }
    frames_differing += frame_surface + frame_colour > 0 ? 1u : 0u;
    surface += frame_surface;
    colour += frame_colour;
  }
  MESSAGE(frames << " frames: " << frames_differing << " differ (" << surface << " surface, "
                 << colour << " colour); cube pairs while hidden " << hidden_with << " with, "
                 << hidden_without << " without; in view at the end " << cubes_last);
  CHECK(frames_differing == 0);
  CHECK(surface == 0);
  CHECK(colour == 0);
  // The case is only worth something if the cubes really are behind the ridge and really come
  // into view: culled while hidden, drawn without occlusion culling, and drawn at the end.
  CHECK(hidden_with < hidden_without);
  CHECK(cubes_last > 0);
}

namespace {

// The owner's terrain of the second session (fly-ashlar-100.json: seed 23, 8 m dunes, three
// ridges and the basin at the oasis) cropped to 1.28 km at 5 m a cell, which keeps the basin,
// the near ridge and the ground every marker looked at while building in a second, and the six
// cameras he pressed the marker key at, read from the recording's trajectory (tick 11,413 to
// 14,899; position, yaw and pitch in the fly camera's conventions, apps.md).
constexpr const char* k_basin_scene_json = R"({
  "format": "engine.scene.v1",
  "name": "basin-crop",
  "terrain": {
    "size": 257, "extent": 640, "seed": 23, "dune_height": 8, "dune_wavelength": 110,
    "ridges": [
      {"from": [-2200, 420], "to": [-100, 330], "height": 75, "width": 150, "roughness": 0.18},
      {"from": [100, 330], "to": [2200, 460], "height": 70, "width": 150, "roughness": 0.18},
      {"from": [-700, -260], "to": [520, -340], "height": 55, "width": 110, "roughness": 0.2}],
    "basins": [{"center": [0, 60], "radius": 200, "depth": 9}]
  }
})";

struct MarkerCamera {
  Vec3 position;
  f32 yaw;
  f32 pitch;
};

constexpr MarkerCamera k_owner_markers[6] = {
    {{-209.26375f, 26.024311f, -9.5677338f}, -1.8348248f, -0.18861327f},
    {{-162.20723f, 16.719624f, 3.1532950f}, -1.8348248f, -0.18861327f},
    {{-180.93501f, 20.422749f, -1.9094846f}, -1.8348248f, -0.18861327f},
    {{-161.49605f, 16.578999f, 3.3455529f}, -1.8348248f, -0.18861327f},
    {{-45.882092f, 9.8684425f, 37.036621f}, -1.8392248f, -0.036813259f},
    {{-29.020290f, 9.2243690f, 41.674911f}, -1.8392248f, -0.036813259f},
};

// The fly camera's orientation (yaw about +y, pitch about the right axis, forward -z at zero) as
// the renderer's position-and-target camera.
Camera marker_camera(const MarkerCamera& m) {
  Camera camera;
  camera.position = absolute(WorldPos::origin(), m.position);
  const Vec3 forward{-std::sin(m.yaw) * std::cos(m.pitch), std::sin(m.pitch),
                     -std::cos(m.yaw) * std::cos(m.pitch)};
  camera.target = absolute(WorldPos::origin(), m.position + forward * 100.0f);
  camera.znear = 0.05f;
  return camera;
}

}  // namespace

TEST_CASE("terrain: the ground's colour does not move when the LOD cut does") {
  // The second owner session (docs/experiments/second-interactive-session-2026-09-25.md): "green
  // and grey ground textures shift on different position thresholds". The terrain drew each
  // cluster with the material most of its vertices were, and a coarser cluster votes over a
  // larger patch, so the borders of the ridge's rock and the basin's green floor moved by whole
  // clusters whenever the cut changed. Its colour is now a map over its UVs, which every level
  // interpolates from the same source vertices, so a cut change may move the ground's colour
  // only as far as it moves the ground: the cluster LOD's declared error, a few pixels.
  //
  // At each of the owner's marker cameras the unlit albedo is drawn twice, from the cut of a
  // 1-pixel error threshold and of a 3-pixel one, and compared pixel by pixel where both frames
  // show the terrain. The cut must really change (else the case proves nothing), and the colour
  // may move by more than 8 of 255 only where the cut's own error moves the surface across a
  // blend — a sliver of the picture, against the patches the per-cluster materials gave.
  //
  // Measured on 2026-09-25 (RTX 5090): the cut changes under 8.7% of the terrain's pixels over
  // the six cameras. With the per-cluster vote put back, the colour moved on 1.32% of them —
  // 15% of the pixels whose cluster changed, 2.3% of the worst camera's terrain; with the maps,
  // on 0.013% — 0.15% of those whose cluster changed, 0.037% of the worst camera's. The bounds
  // sit a decade from each side.
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const test::TempDir tmp("engine_renderer_terrain_colour");
  const std::string scene_file = slashes(tmp.native() / "scene.json");
  REQUIRE(write_text(scene_file, k_basin_scene_json));
  SceneDesc desc;
  std::string error;
  REQUIRE_MESSAGE(read_scene_file(scene_file, desc, error), error);
  desc.ddc = slashes(tmp.native() / "ddc");
  RenderSettings settings;
  settings.shadows = ShadowMode::Off;
  constexpr u32 k_width = 480;
  constexpr u32 k_height = 270;
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, desc, settings, k_width, k_height), rig.error);
  CaptureChannels channels;
  channels.ids = true;
  constexpr u32 k_empty = 0xFFFFFFFFu;
  u64 terrain_pixels = 0;
  u64 cut_changed = 0;
  u64 colour_moved = 0;
  f64 worst_marker = 0.0;
  for (u32 m = 0; m < 6; ++m) {
    CapturedFrame shot[2];
    const f32 thresholds[2] = {1.0f, 3.0f};
    for (u32 t = 0; t < 2; ++t) {
      FrameDesc frame;
      frame.camera = marker_camera(k_owner_markers[m]);
      frame.frame_index = 0;
      frame.view_mode = static_cast<u32>(gfx::ResolveMode::Albedo);
      frame.lod_px = thresholds[t];
      REQUIRE_MESSAGE(rig.renderer.capture(frame, channels, shot[t], &error), error);
    }
    u64 covered = 0;
    u64 changed = 0;
    u64 moved = 0;
    for (u32 p = 0; p < k_width * k_height; ++p) {
      if (shot[0].ids[p * k_id_words] == k_empty || shot[1].ids[p * k_id_words] == k_empty)
        continue;
      ++covered;
      changed += shot[0].ids[p * k_id_words + 1] != shot[1].ids[p * k_id_words + 1] ? 1u : 0u;
      i32 largest = 0;
      for (u32 c = 0; c < 3; ++c) {
        largest = std::max(largest, std::abs(static_cast<i32>(shot[0].color[p * 4 + c]) -
                                             static_cast<i32>(shot[1].color[p * 4 + c])));
      }
      moved += largest > 8 ? 1u : 0u;
    }
    MESSAGE("marker " << m + 1 << ": " << covered << " terrain pixels, the cluster changed under "
                      << changed << ", the colour moved by more than 8 on " << moved);
    terrain_pixels += covered;
    cut_changed += changed;
    colour_moved += moved;
    if (covered > 0)
      worst_marker = std::max(worst_marker, static_cast<f64>(moved) / static_cast<f64>(covered));
  }
  REQUIRE(terrain_pixels > 0);
  const f64 changed_share = static_cast<f64>(cut_changed) / static_cast<f64>(terrain_pixels);
  const f64 moved_share = static_cast<f64>(colour_moved) / static_cast<f64>(terrain_pixels);
  MESSAGE("all six: the cut changed under " << changed_share * 100.0 << "% of the terrain, the "
                                            << "colour moved on " << moved_share * 100.0
                                            << "% (worst marker " << worst_marker * 100.0 << "%)");
  CHECK(changed_share > 0.04);  // the two thresholds really are two cuts
  CHECK(static_cast<f64>(colour_moved) / static_cast<f64>(cut_changed) < 0.015);
  CHECK(worst_marker < 0.002);
}

// T137: a long frame names the span that took it, from the record of the frame whose interval it
// is. The numbers are the forest walk's (batch 64's preflight): frame 188's record held its own
// 542 ms as the ground's offscreen wait, and frame 189's `frame_ms` — the interval before it —
// was what a reader took for 189's own.
TEST_CASE("flythrough: a slow frame is named by the span that took it") {
  const auto record = [](u32 frame, f64 wall, f64 host, f64 submit) {
    scene::FrameRecord r;
    r.frame = frame;
    scene::FrameSections s;
    s.wall_ms = wall;
    s.host_ms = host;
    s.submit_ms = submit;
    s.slot_wait_ms = wall - host - submit;
    r.sections = s;
    r.world = scene::FrameWorld{};
    return r;
  };
  Vector<scene::FrameRecord> records;
  // The load's frame: left out of every count.
  records.push_back(record(0, 4046.0, 4000.0, 40.0));
  // An ordinary frame: the GPU's.
  records.push_back(record(1, 14.4, 0.5, 2.0));
  // The offscreen wait for the ground's rebuild.
  scene::FrameRecord waited = record(188, 542.07, 538.74, 3.13);
  waited.world->ground_ms = 537.92;
  waited.world->update_ms = 0.8;
  scene::FrameTerrain terrain;
  terrain.host_ms = 537.92;
  terrain.wait_ms = 533.0;
  terrain.rebuild_ms = 532.64;
  waited.terrain = terrain;
  records.push_back(waited);
  // The instance table written whole.
  scene::FrameRecord written = record(189, 75.29, 56.63, 18.56);
  written.world->update_ms = 56.6;
  written.world->handover_ms = 52.71;
  written.world->write_ms = 51.69;
  written.world->tiles_ms = 2.65;
  written.cpu.tables = 15.85;
  records.push_back(written);
  // The tables staged again for the next set.
  scene::FrameRecord staged = record(196, 44.9, 2.3, 33.5);
  staged.cpu.tables = 30.4;
  staged.cpu.passes = 2.2;
  records.push_back(staged);
  // A host's turn spread over its parts: no part holds half of it, so the turn is the answer.
  scene::FrameRecord spread = record(300, 60.0, 58.0, 1.0);
  spread.world->update_ms = 20.0;
  spread.world->ground_ms = 19.0;
  spread.world->props_ms = 19.0;
  records.push_back(spread);

  CHECK(slowest_span(records[1]).span == "slot_wait");
  const scene::SlowFrame w = slowest_span(waited);
  CHECK(w.span == "host.ground.wait");
  CHECK(w.span_ms == doctest::Approx(533.0));
  CHECK(w.wall_ms == doctest::Approx(542.07));
  CHECK(slowest_span(written).span == "host.update.handover.write");
  CHECK(slowest_span(staged).span == "submit.tables");
  CHECK(slowest_span(spread).span == "host");
  // `FrameWorld` version 2 (W155): the update by who spent it, then the placements' parts; and a
  // slot wait by what the GPU was doing, from `FrameGpu`'s split.
  scene::FrameRecord meshes = record(400, 70.0, 66.0, 2.0);
  meshes.world->update_ms = 65.0;
  meshes.world->ring_ms = 0.2;
  meshes.world->placements_ms = 64.0;
  meshes.world->meshes_ms = 50.0;
  meshes.world->due_ms = 10.0;
  meshes.world->tiles_ms = 9.0;
  CHECK(slowest_span(meshes).span == "host.update.placements.meshes");
  meshes.world->drawn_ms = 40.0;
  meshes.world->placements_ms = 24.0;
  CHECK(slowest_span(meshes).span == "host.update.drawn");
  scene::FrameRecord late = record(401, 60.0, 0.5, 2.0);
  late.sections->slot_wait_ms = 55.0;
  scene::FrameGpu gpu;
  gpu.wait_split = true;
  gpu.wait_gpu_ms = 12.0;
  gpu.wait_before_ms = 40.0;
  gpu.wait_late_ms = 3.0;
  late.gpu_frame = gpu;
  CHECK(slowest_span(late).span == "slot_wait.before");
  late.gpu_frame->wait_split = false;
  CHECK(slowest_span(late).span == "slot_wait");

  scene::FlythroughSummary summary;
  summarize_slow(std::span<const scene::FrameRecord>(records.data(), records.size()),
                 k_slow_frame_ms, summary);
  REQUIRE(summary.slow.has_value());
  CHECK(summary.slow->limit_ms == k_slow_frame_ms);
  CHECK(summary.slow->over_33 == 4);
  CHECK(summary.slow->over_50 == 3);
  CHECK(summary.slow->over_100 == 1);
  CHECK(summary.slow->ground_waits == 1);
  CHECK(summary.slow->wall_ms.max == doctest::Approx(542.07));
  REQUIRE(summary.slow->worst.size() == 3);
  CHECK(summary.slow->worst[0].frame == 188);
  CHECK(summary.slow->worst[1].frame == 189);
  CHECK(summary.slow->worst[2].frame == 300);
  // A run whose records carry no sections has no such block.
  for (scene::FrameRecord& r : records)
    r.sections.reset();
  summarize_slow(std::span<const scene::FrameRecord>(records.data(), records.size()),
                 k_slow_frame_ms, summary);
  CHECK_FALSE(summary.slow.has_value());
}

// W248: the frames that waited for the ground, counted and summed whatever their length, the
// first frame (the load's) included, so a replay that waited says so beside its frame times. The
// numbers are the forest replay's shape: a load that waited, short waits and a half-second one.
TEST_CASE("flythrough: the frames that waited for the ground are counted and summed") {
  const auto record = [](u32 frame, f64 wait_ms) {
    scene::FrameRecord r;
    r.frame = frame;
    scene::FrameTerrain terrain;
    terrain.wait_ms = wait_ms;
    r.terrain = terrain;
    return r;
  };
  Vector<scene::FrameRecord> records;
  records.push_back(record(0, 9500.0));  // the load's frame
  records.push_back(record(1, 0.0));
  records.push_back(record(2, 0.4));  // under the threshold: a frame did not stand still for it
  records.push_back(record(3, 19.0));
  records.push_back(record(4, 562.0));
  records.push_back(record(5, 0.0));
  scene::FlythroughSummary summary;
  summarize_ground_waits(std::span<const scene::FrameRecord>(records.data(), records.size()),
                         k_ground_wait_frame_ms, summary);
  REQUIRE(summary.ground_waits.has_value());
  const scene::FlythroughGroundWaits& w = *summary.ground_waits;
  CHECK(w.threshold_ms == k_ground_wait_frame_ms);
  CHECK(w.frames == 3);
  CHECK(w.sum_ms == doctest::Approx(9500.0 + 19.0 + 562.0));
  CHECK(w.max_ms == doctest::Approx(9500.0));
  CHECK(w.first_ms == doctest::Approx(9500.0));
  CHECK(w.steps.empty());  // the host says how it stepped its ground, not the records
  // A run that waited for nothing has the block, at zero: it carried a ground and never stood.
  for (scene::FrameRecord& r : records)
    r.terrain->wait_ms = 0.0;
  summarize_ground_waits(std::span<const scene::FrameRecord>(records.data(), records.size()),
                         k_ground_wait_frame_ms, summary);
  REQUIRE(summary.ground_waits.has_value());
  CHECK(summary.ground_waits->frames == 0);
  CHECK(summary.ground_waits->sum_ms == 0.0);
  // A run with no ground in its records has no block.
  for (scene::FrameRecord& r : records)
    r.terrain.reset();
  summarize_ground_waits(std::span<const scene::FrameRecord>(records.data(), records.size()),
                         k_ground_wait_frame_ms, summary);
  CHECK_FALSE(summary.ground_waits.has_value());
}

// W449: the tiles the mesh room refused, summed up from the records' `world`: a walk's shape, whose
// refusals come, worsen, and end before the path does. Every count has its own worst frame here, so
// a swapped pair of lines in `summarize_refused` reads another frame's number. Fails without the
// call in `summarize_frames` (the last block), and with the first-frame rule turned round (frame 3
// ties frame 2's tiles).
TEST_CASE("flythrough: the tiles the mesh room refused are counted with their worst frames") {
  const auto record = [](u32 frame, u32 tiles, u32 drawn, u32 left_out) {
    scene::FrameRecord r;
    r.frame = frame;
    scene::FrameWorld w;
    w.refused_tiles = tiles;
    w.refused_drawn = drawn;
    w.refused_left_out = left_out;
    r.world = w;
    return r;
  };
  Vector<scene::FrameRecord> records;
  records.push_back(record(0, 0, 0, 0));
  records.push_back(record(1, 2, 90, 0));  // refused, and what they drew before is whole
  records.push_back(record(2, 6, 18, 12));
  records.push_back(record(3, 6, 10, 20));
  records.push_back(record(4, 1, 3, 2));
  records.push_back(record(5, 0, 0, 0));
  const auto view = [&records] {
    return std::span<const scene::FrameRecord>(records.data(), records.size());
  };
  scene::FlythroughSummary summary;
  summarize_refused(view(), summary);
  REQUIRE(summary.refused.has_value());
  const scene::FlythroughRefused& r = *summary.refused;
  CHECK(r.records == 6);
  CHECK(r.tile_frames == 4);
  CHECK(r.left_out_frames == 3);
  CHECK(r.worst_tiles == 6);
  CHECK(r.worst_tiles_frame == 2);
  CHECK(r.worst_drawn == 90);
  CHECK(r.worst_drawn_frame == 1);
  CHECK(r.worst_left_out == 20);
  CHECK(r.worst_left_out_frame == 3);
  CHECK(r.last_left_out_frame == 4);
  // A run that refused nothing has the block, at zero and with no last frame.
  for (scene::FrameRecord& each : records)
    each.world = scene::FrameWorld{};
  summarize_refused(view(), summary);
  REQUIRE(summary.refused.has_value());
  CHECK(summary.refused->records == 6);
  CHECK(summary.refused->tile_frames == 0);
  CHECK(summary.refused->worst_left_out == 0);
  CHECK(summary.refused->last_left_out_frame == -1);
  // A run whose records carry no `world` has none.
  for (scene::FrameRecord& each : records)
    each.world.reset();
  summarize_refused(view(), summary);
  CHECK_FALSE(summary.refused.has_value());
  // And the whole summary makes it.
  records[2].world = scene::FrameWorld{};
  records[2].world->refused_tiles = 5;
  scene::FlythroughSummary whole;
  summarize_frames(view(), 6, 1, CameraPath{}, whole);
  REQUIRE(whole.refused.has_value());
  CHECK(whole.refused->records == 1);
  CHECK(whole.refused->worst_tiles == 5);
  CHECK(whole.refused->worst_tiles_frame == 2);
}

// W449, two repeats of a path of two frames, three tiles of five placements refused. In frame 0
// they draw nothing and leave out 3 x 5 = 15; in frame 1 of the first repeat they draw the load's
// 3 x 3 = 9 and leave out 3 x 2 = 6; in the second repeat's the room has taken them. So a frame
// counts once a repeat (3 records of the 4 refused, 3 left out), a worst both repeats have is the
// first one's, and the last frame is the last record's in the order flown, 0 and not the higher 1.
TEST_CASE("flythrough: the tiles the mesh room refused are counted over every repeat") {
  struct Flown {
    u32 repeat, frame, tiles, drawn, left_out;
  };
  Vector<scene::FrameRecord> records;
  for (const Flown& f :
       {Flown{0, 0, 3, 0, 15}, Flown{0, 1, 3, 9, 6}, Flown{1, 0, 3, 0, 15}, Flown{1, 1, 0, 0, 0}}) {
    scene::FrameRecord r;
    r.repeat = f.repeat;
    r.frame = f.frame;
    r.world = scene::FrameWorld{};
    r.world->refused_tiles = f.tiles;
    r.world->refused_drawn = f.drawn;
    r.world->refused_left_out = f.left_out;
    records.push_back(std::move(r));
  }
  scene::FlythroughSummary summary;
  summarize_refused(std::span<const scene::FrameRecord>(records.data(), records.size()), summary);
  REQUIRE(summary.refused.has_value());
  const scene::FlythroughRefused& r = *summary.refused;
  CHECK(r.records == 4);
  CHECK(r.tile_frames == 3);
  CHECK(r.left_out_frames == 3);
  CHECK(r.worst_tiles == 3);
  CHECK(r.worst_tiles_frame == 0);
  CHECK(r.worst_drawn == 9);
  CHECK(r.worst_drawn_frame == 1);
  CHECK(r.worst_left_out == 15);
  CHECK(r.worst_left_out_frame == 0);
  CHECK(r.last_left_out_frame == 0);
}

// **What the cluster cache could not hold rides the record** (R444, record version 33;
// renderer.md, "An overflow is built in the frame's own set"): a frame's overflow and its unbuilt
// misses reach its record and the record's JSON, each under its own name, and a record written
// before them reads both as 0 through the step the schema declares additive. Fails without
// `frame_record`'s two lines (the first two checks), with the two swapped (the values differ), and
// with version 33 left out of `@additive` (the older record is refused for want of a migration).
TEST_CASE("flythrough: the record carries the cluster cache's overflow and unbuilt misses") {
  FrameStats stats;
  stats.rt_cache_built = 11;
  stats.rt_cache_overflow = 640;
  stats.rt_cache_unbuilt = 25;
  const scene::FrameRecord record = frame_record(stats, 0, 0, 0.0);
  CHECK(record.rt_cache_overflow == 640);
  CHECK(record.rt_cache_unbuilt == 25);
  const scene::FrameRecord back = through_json(record);
  CHECK(back.rt_cache_built == 11);
  CHECK(back.rt_cache_overflow == 640);
  CHECK(back.rt_cache_unbuilt == 25);
  // The same line as a version 32 writer left it: without the two members.
  JsonValue older = schema::to_json(record);
  REQUIRE(older.as_object().erase(std::string("rt_cache_overflow")) == 1);
  REQUIRE(older.as_object().erase(std::string("rt_cache_unbuilt")) == 1);
  scene::FrameRecord read;
  schema::ReadContext ctx;
  REQUIRE(schema::from_json_versioned(read, older, 32, ctx));
  REQUIRE(ctx.ok());
  CHECK(read.rt_cache_built == 11);
  CHECK(read.rt_cache_overflow == 0);
  CHECK(read.rt_cache_unbuilt == 0);
}

// **The bounce's counts ride the record** (R327, record version 32, summary version 26;
// frame-waits-on-the-card.md, "The bounce's counts in the record"): a frame's `FrameStats::gi`
// reaches its record and the record's JSON whole, a frame that ran no bounce has none (null, not a
// block of zeros), and the summary takes each frame's median across its repeats, null with no
// record carrying them.
TEST_CASE("flythrough: the record and the summary carry the bounce's counts, none without it") {
  FrameStats stats;
  stats.gi.cache_frame = 41;
  stats.gi.rays = 1000;
  stats.gi.samples = 900;
  stats.gi.young = 70;
  stats.gi.dropped = 3;
  stats.gi.cells = 5000;
  stats.gi.evicted = 2;
  stats.gi.guided = 400;
  stats.gi.followed = 9;
  const scene::FrameRecord record = frame_record(stats, 0, 0, 0.0);
  REQUIRE(record.gi.has_value());
  CHECK(record.gi->cache_frame == 41);
  CHECK(record.gi->rays == 1000);
  CHECK(record.gi->guided == 400);
  CHECK(record.gi->followed == 9);
  const std::string text = write_json(schema::to_json(record), JsonWriteOptions{.pretty = false});
  CHECK(text.find("\"cache_frame\":41") != std::string::npos);
  CHECK(text.find("\"guided\":400") != std::string::npos);
  const scene::FrameRecord plain = frame_record(FrameStats{}, 0, 1, 0.0);
  CHECK_FALSE(plain.gi.has_value());
  // Three frames, three repeats; frame f's counts are f + 1 times the first's.
  Vector<scene::FrameRecord> records;
  for (u32 f = 0; f < 3; ++f) {
    for (u32 r = 0; r < 3; ++r) {
      scene::FrameRecord one = frame_record(stats, r, f, 0.0);
      one.gi->rays = (f + 1) * (1000 + r);  // repeat 1 is each frame's median
      records.push_back(one);
    }
  }
  CameraPath path;
  scene::FlythroughSummary summary;
  summarize_frames(std::span<const scene::FrameRecord>(records.data(), records.size()), 3, 3, path,
                   summary);
  REQUIRE(summary.gi.has_value());
  CHECK(summary.gi->records == 9);
  CHECK(summary.gi->rays.median == doctest::Approx(2002.0));
  CHECK(summary.gi->rays.max == doctest::Approx(3003.0));
  CHECK(summary.gi->cells.median == doctest::Approx(5000.0));
  for (scene::FrameRecord& r : records)
    r.gi.reset();
  summarize_frames(std::span<const scene::FrameRecord>(records.data(), records.size()), 3, 3, path,
                   summary);
  CHECK_FALSE(summary.gi.has_value());
}

// **The rays the bounce's hits asked the sky by ride the record** (R586, record version 34): with
// the bounce's counts, under a name of their own, and 0 on a frame that ran none, whatever the
// count held. A record written before them reads 0 through the step the schema declares additive.
// Fails without `frame_record`'s line, and with version 34 left out of `@additive`.
TEST_CASE("flythrough: the record carries the rays the bounce's hits asked the sky by") {
  FrameStats stats;
  stats.gi.sky_rays = 321;
  CHECK(frame_record(stats, 0, 0, 0.0).gi_sky_rays == 0);  // no bounce, so nobody's count
  stats.gi.cache_frame = 41;
  stats.gi.rays = 1000;
  const scene::FrameRecord record = frame_record(stats, 0, 0, 0.0);
  CHECK(record.gi_sky_rays == 321);
  const scene::FrameRecord back = through_json(record);
  CHECK(back.gi_sky_rays == 321);
  REQUIRE(back.gi.has_value());
  CHECK(back.gi->rays == 1000);
  // The same line as a version 33 writer left it.
  JsonValue older = schema::to_json(record);
  REQUIRE(older.as_object().erase(std::string("gi_sky_rays")) == 1);
  scene::FrameRecord read;
  schema::ReadContext ctx;
  REQUIRE(schema::from_json_versioned(read, older, 33, ctx));
  REQUIRE(ctx.ok());
  CHECK(read.gi_sky_rays == 0);
  REQUIRE(read.gi.has_value());
  CHECK(read.gi->rays == 1000);
}

// **A flight's records carry the frame's own counts, and nothing with the bounce off** (R327): with
// the bounce on, every record of a frame that traced it carries counts of that frame, the cache's
// frame count moving on at every record and rays traced; with it off no record carries any and
// nothing was read back. Where the device cannot trace (the bounce traces the shadow rays' query)
// the flight with it asked for runs none and its records carry none either: the count says which.
TEST_CASE("flythrough: a flight's records carry the bounce's counts, and none with it off") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  World world;
  REQUIRE_MESSAGE(world.write(), world.error);
  for (const char* mode : {"off", "bounce"}) {
    CAPTURE(mode);
    const HeldTunable held("renderer.gi.mode", mode);
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, world.desc, RenderSettings{}, 160, 96), rig.error);
    CameraPath path;
    REQUIRE_MESSAGE(parse_camera_path(k_path_json, &rig.data.terrain, path, world.error),
                    world.error);
    FlightOptions options;
    options.frames = 6;
    options.warmup = 2;
    options.frames_in_flight = 2;
    Flight flight;
    std::string error;
    REQUIRE_MESSAGE(fly_camera_path(rig.renderer, path, options, flight, &error), error);
    REQUIRE(flight.records.size() == 6);
    // A frame ran the bounce when its `gi sample` zone was timed: its record, and only its, carries
    // counts.
    u32 sampled = 0;
    u32 carried = 0;
    u32 last_frame = 0;
    for (const scene::FrameRecord& r : flight.records) {
      CAPTURE(r.frame);
      const scene::PassMs* ms = record_pass_ms(r);
      const bool ran = ms != nullptr && ms->gi_trace > 0.0;
      sampled += ran ? 1u : 0u;
      CHECK(r.gi.has_value() == ran);
      if (!r.gi.has_value()) continue;
      ++carried;
      CHECK(r.gi->rays > 0);
      CHECK(r.gi->samples > 0);
      // One step a frame, more where the eye jumped (the pre-roll): never the same frame twice.
      CHECK(r.gi->cache_frame > last_frame);
      last_frame = r.gi->cache_frame;
    }
    const bool bounce = rig.resolved.gi_mode == GiMode::Bounce;
    MESSAGE("renderer.gi.mode=" << std::string(mode) << ": the bounce resolved " << bounce
                                << ", records that sampled " << sampled << " and carried "
                                << carried << " of " << flight.records.size());
    CHECK(carried == (bounce ? flight.records.size() : 0u));
    if (!bounce) CHECK(rig.renderer.stats().gi.rays == 0);
  }
}

// **A frame that ran no cache pass while the cache exists carries none, and folds none** (R327's
// two guards: `submit_recorded` keeps a slot's cache frame only when the frame moved the cache's
// count, and `fold_gi` folds nothing for a slot that kept none). The flight case above cannot see
// them: with the mode off there is no cache, and with the bounce every frame runs it. Here the
// cache exists and frame B is drawn in the normals view, which runs no cache pass. Frames A, B, C,
// D are each drawn blocking with two frames in flight, so after each the frame just drawn is
// folded into `Stats::gi` (`render_offscreen`'s collect) and `Stats::last` is the frame two before
// it, read when its slot came around: after C it is A, after D it is B. So: after B, `Stats::gi`
// still holds A's words (not B's slot's stale block); after C, A's record words are A's own fold;
// after D, B's record has no counts. Skips where the device cannot trace (the bounce traces the
// shadow rays' query).
TEST_CASE("flythrough: a frame that ran no bounce while the cache exists carries and folds none") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  if (!gpu.device.features().ray_query) {
    MESSAGE(gpu.device.adapter().name << " has no ray queries: the bounce does not resolve");
    return;
  }
  World world;
  REQUIRE_MESSAGE(world.write(), world.error);
  const HeldTunable held("renderer.gi.mode", "bounce");
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, world.desc, RenderSettings{}, 160, 96), rig.error);
  REQUIRE(rig.resolved.gi_mode == GiMode::Bounce);
  CameraPath path;
  REQUIRE_MESSAGE(parse_camera_path(k_path_json, &rig.data.terrain, path, world.error),
                  world.error);
  const Stats& stats = rig.renderer.stats();
  std::string error;
  // Each frame is one submission (no redraw), so the slots alternate A, B, C, D = 0, 1, 0, 1.
  const auto draw = [&](u64 index, gfx::ResolveMode mode) {
    FrameDesc frame;
    frame.camera = camera_path_frame(path, 0, path.frame_count());
    frame.frame_index = index;
    frame.view_mode = static_cast<u32>(mode);
    const u64 before = stats.frames;
    REQUIRE_MESSAGE(rig.renderer.render_offscreen(frame, &error), error);
    REQUIRE(stats.frames == before + 1);
  };
  draw(0, gfx::ResolveMode::Shaded);  // A
  const GiStats a = stats.gi;
  REQUIRE(a.rays > 0);
  REQUIRE(a.samples > 0);
  draw(1, gfx::ResolveMode::Normals);  // B: no cache pass
  // `fold_gi`'s guard: B's slot kept no cache frame, so its block (never written by a cache pass)
  // is not folded over A's words.
  CHECK(stats.gi.rays == a.rays);
  CHECK(stats.gi.samples == a.samples);
  CHECK(stats.gi.young == a.young);
  CHECK(stats.gi.cells == a.cells);
  CHECK(stats.gi.guided == a.guided);
  draw(2, gfx::ResolveMode::Shaded);  // C: its begin_frame collected A
  REQUIRE(stats.last.frame == 0);
  const FrameGiCounts counted = stats.last.gi;
  CHECK(counted.cache_frame != 0);
  // A counted frame's record words are the renderer's own fold of that same frame.
  CHECK(counted.rays == a.rays);
  CHECK(counted.samples == a.samples);
  CHECK(counted.young == a.young);
  CHECK(counted.dropped == a.dropped);
  CHECK(counted.cells == a.cells);
  CHECK(counted.young_cells == a.young_cells);
  CHECK(counted.evicted == a.evicted);
  CHECK(counted.expired == a.expired);
  CHECK(counted.shell == a.shell);
  CHECK(counted.shell_hits == a.shell_hits);
  CHECK(counted.shell_near == a.shell_near);
  CHECK(counted.shell_kept == a.shell_kept);
  CHECK(counted.let_go == a.let_go);
  CHECK(counted.followed == a.followed);
  CHECK(counted.guided == a.guided);
  REQUIRE(frame_record(stats.last, 0, 0, 0.0).gi.has_value());
  draw(3, gfx::ResolveMode::Shaded);  // D: its begin_frame collected B
  REQUIRE(stats.last.frame == 1);
  // `submit_recorded`'s guard: B did not move the cache's count, so its slot kept none.
  CHECK(stats.last.gi.cache_frame == 0);
  CHECK_FALSE(frame_record(stats.last, 0, 1, 0.0).gi.has_value());
  MESSAGE("A's cache frame " << counted.cache_frame << ", rays " << a.rays << ", samples "
                             << a.samples << ", cells " << a.cells);
}
