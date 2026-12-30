#pragma once

// What the bounce cache's cases share (gi_cache_tests.cpp, gi_cache_grain_tests.cpp,
// gi_cache_fill_tests.cpp; docs/subsystems/renderer.md, "Indirect light: the world-space cache"):
// a glTF writer and the meshes it writes, a tunable set for a scope, the device, the scene with its
// renderer and reference, and the box with one opening. Three files and not one because a file is
// what a part of the suite is dealt, and on a night when the driver compiled its pipelines again
// the one file was past a part's work (T476; docs/ci/parts-and-the-line.md, "The bounce cache's
// file, split (T476)"). What one file alone uses stays in that file.

#include "test_device.h"

#include <core/base/types.h>
#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/gfx/device.h>
#include <domain/gfx/visibility_resolve.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/reference.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>

#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

namespace engine::gi_cache_test {

using namespace engine::renderer;

inline constexpr u32 k_width = 128;
inline constexpr u32 k_height = 128;

inline void put_u32(std::vector<u8>& out, u32 v) {
  for (u32 i = 0; i < 4; ++i)
    out.push_back(static_cast<u8>((v >> (8 * i)) & 0xffu));
}

inline void put_f32(std::vector<u8>& out, f32 v) {
  u32 bits = 0;
  std::memcpy(&bits, &v, 4);
  put_u32(out, bits);
}

inline std::string n(u64 v) { return std::to_string(v); }
inline std::string f(f32 v) { return std::to_string(static_cast<double>(v)); }

struct MeshBuilder {
  std::vector<Vec3> positions;
  std::vector<Vec3> normals;
  std::vector<u32> indices;

  // A quad whose front faces `normal`: the corners are put in the order that makes it so.
  void quad(Vec3 a, Vec3 b, Vec3 c, Vec3 d, Vec3 normal) {
    if (dot(cross(b - a, c - a), normal) < 0.0f) std::swap(b, d);
    const u32 base = static_cast<u32>(positions.size());
    for (const Vec3& p : {a, b, c, d}) {
      positions.push_back(p);
      normals.push_back(normal);
    }
    for (const u32 i : {0u, 1u, 2u, 0u, 2u, 3u})
      indices.push_back(base + i);
  }
};

// A GLB of one primitive and one material, u32 indices, no UVs needed by the material but given.
inline bool write_glb(const std::string& path, const MeshBuilder& m, Vec3 base_color, f32 roughness,
                      bool masked = false, bool two_sided = false) {
  std::vector<u8> bin;
  for (const Vec3& p : m.positions) {
    put_f32(bin, p.x);
    put_f32(bin, p.y);
    put_f32(bin, p.z);
  }
  const u32 normal_offset = static_cast<u32>(bin.size());
  for (const Vec3& v : m.normals) {
    put_f32(bin, v.x);
    put_f32(bin, v.y);
    put_f32(bin, v.z);
  }
  const u32 uv_offset = static_cast<u32>(bin.size());
  for (const Vec3& p : m.positions) {
    put_f32(bin, p.x + p.z);
    put_f32(bin, p.y);
  }
  const u32 index_offset = static_cast<u32>(bin.size());
  for (const u32 i : m.indices)
    put_u32(bin, i);
  const u32 index_bytes = static_cast<u32>(bin.size()) - index_offset;
  Vec3 lo = m.positions[0];
  Vec3 hi = m.positions[0];
  for (const Vec3& p : m.positions) {
    lo = Vec3{std::fmin(lo.x, p.x), std::fmin(lo.y, p.y), std::fmin(lo.z, p.z)};
    hi = Vec3{std::fmax(hi.x, p.x), std::fmax(hi.y, p.y), std::fmax(hi.z, p.z)};
  }
  const u64 count = m.positions.size();
  std::string json =
      "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],"
      "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"NORMAL\":1,"
      "\"TEXCOORD_0\":2},\"indices\":3,\"material\":0}]}],"
      "\"materials\":[{\"pbrMetallicRoughness\":{\"baseColorFactor\":[" +
      f(base_color.x) + "," + f(base_color.y) + "," + f(base_color.z) +
      ",1],\"metallicFactor\":0,\"roughnessFactor\":" + f(roughness) + "}" +
      // An alpha-tested material whose alpha is one: nothing is cut, and the mesh is foliage to
      // whatever asks (the crowns' priors, stage 7).
      (masked ? ",\"alphaMode\":\"MASK\",\"alphaCutoff\":0.5" : "") +
      // A leaf card is seen from both sides.
      (two_sided ? ",\"doubleSided\":true" : "") +
      "}],"
      "\"accessors\":["
      "{\"bufferView\":0,\"componentType\":5126,\"count\":" +
      n(count) + ",\"type\":\"VEC3\",\"min\":[" + f(lo.x) + "," + f(lo.y) + "," + f(lo.z) +
      "],\"max\":[" + f(hi.x) + "," + f(hi.y) + "," + f(hi.z) +
      "]},"
      "{\"bufferView\":1,\"componentType\":5126,\"count\":" +
      n(count) +
      ",\"type\":\"VEC3\"},"
      "{\"bufferView\":2,\"componentType\":5126,\"count\":" +
      n(count) +
      ",\"type\":\"VEC2\"},"
      "{\"bufferView\":3,\"componentType\":5125,\"count\":" +
      n(m.indices.size()) +
      ",\"type\":\"SCALAR\"}],"
      "\"bufferViews\":["
      "{\"buffer\":0,\"byteOffset\":0,\"byteLength\":" +
      n(normal_offset) + "},{\"buffer\":0,\"byteOffset\":" + n(normal_offset) +
      ",\"byteLength\":" + n(uv_offset - normal_offset) +
      "},{\"buffer\":0,\"byteOffset\":" + n(uv_offset) +
      ",\"byteLength\":" + n(index_offset - uv_offset) +
      "},{\"buffer\":0,\"byteOffset\":" + n(index_offset) + ",\"byteLength\":" + n(index_bytes) +
      "}],\"buffers\":[{\"byteLength\":" + n(bin.size()) + "}]}";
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
  std::ofstream file(path, std::ios::binary);
  if (!file.is_open()) return false;
  file.write(reinterpret_cast<const char*>(glb.data()), static_cast<std::streamsize>(glb.size()));
  return file.good();
}

// A 4 m box seen from inside — every wall faces in — with a 1.6 m square opening in its +x wall,
// split into a grid of quads so it has clusters to cull.
inline bool write_box(const std::string& path) {
  MeshBuilder m;
  const f32 h = 2.0f;
  const f32 o = 0.8f;
  // Floor, ceiling and four walls as 4 x 4 grids; the +x wall leaves out its opening.
  const u32 cells = 4;
  const f32 step = 2.0f * h / static_cast<f32>(cells);
  for (u32 i = 0; i < cells; ++i) {
    for (u32 j = 0; j < cells; ++j) {
      const f32 a0 = -h + step * static_cast<f32>(i);
      const f32 a1 = a0 + step;
      const f32 b0 = -h + step * static_cast<f32>(j);
      const f32 b1 = b0 + step;
      m.quad(Vec3{a0, -h, b0}, Vec3{a1, -h, b0}, Vec3{a1, -h, b1}, Vec3{a0, -h, b1}, Vec3{0, 1, 0});
      m.quad(Vec3{a0, h, b0}, Vec3{a1, h, b0}, Vec3{a1, h, b1}, Vec3{a0, h, b1}, Vec3{0, -1, 0});
      m.quad(Vec3{-h, a0, b0}, Vec3{-h, a1, b0}, Vec3{-h, a1, b1}, Vec3{-h, a0, b1}, Vec3{1, 0, 0});
      m.quad(Vec3{a0, b0, -h}, Vec3{a1, b0, -h}, Vec3{a1, b1, -h}, Vec3{a0, b1, -h}, Vec3{0, 0, 1});
      m.quad(Vec3{a0, b0, h}, Vec3{a1, b0, h}, Vec3{a1, b1, h}, Vec3{a0, b1, h}, Vec3{0, 0, -1});
    }
  }
  // The +x wall round its opening: below, above, and the two sides between them.
  const Vec3 nx{-1, 0, 0};
  m.quad(Vec3{h, -h, -h}, Vec3{h, -o, -h}, Vec3{h, -o, h}, Vec3{h, -h, h}, nx);
  m.quad(Vec3{h, o, -h}, Vec3{h, h, -h}, Vec3{h, h, h}, Vec3{h, o, h}, nx);
  m.quad(Vec3{h, -o, -h}, Vec3{h, o, -h}, Vec3{h, o, -o}, Vec3{h, -o, -o}, nx);
  m.quad(Vec3{h, -o, o}, Vec3{h, o, o}, Vec3{h, o, h}, Vec3{h, -o, h}, nx);
  return write_glb(path, m, Vec3{0.7f, 0.7f, 0.7f}, 0.9f);
}

// A unit sphere, 24 x 16 (or as asked), outward.
inline bool write_sphere(const std::string& path, u32 seg = 24, u32 rings = 16) {
  MeshBuilder m;
  for (u32 r = 0; r <= rings; ++r) {
    const f32 v = static_cast<f32>(r) / static_cast<f32>(rings);
    const f32 phi = v * 3.14159265f;
    for (u32 s = 0; s <= seg; ++s) {
      const f32 theta = static_cast<f32>(s) / static_cast<f32>(seg) * 6.2831853f;
      const Vec3 p{std::sin(phi) * std::cos(theta), std::cos(phi), std::sin(phi) * std::sin(theta)};
      m.positions.push_back(p);
      m.normals.push_back(p);
    }
  }
  for (u32 r = 0; r < rings; ++r) {
    for (u32 s = 0; s < seg; ++s) {
      const u32 a = r * (seg + 1) + s;
      const u32 b = a + seg + 1;
      // Counter-clockwise seen from outside.
      for (const u32 i : {a, a + 1, b, a + 1, b + 1, b})
        m.indices.push_back(i);
    }
  }
  return write_glb(path, m, Vec3{0.8f, 0.5f, 0.3f}, 0.7f);
}

// A unit cube, outward.
inline bool write_cube(const std::string& path) {
  MeshBuilder m;
  const f32 h = 0.5f;
  m.quad(Vec3{h, -h, -h}, Vec3{h, h, -h}, Vec3{h, h, h}, Vec3{h, -h, h}, Vec3{1, 0, 0});
  m.quad(Vec3{-h, -h, -h}, Vec3{-h, h, -h}, Vec3{-h, h, h}, Vec3{-h, -h, h}, Vec3{-1, 0, 0});
  m.quad(Vec3{-h, h, -h}, Vec3{h, h, -h}, Vec3{h, h, h}, Vec3{-h, h, h}, Vec3{0, 1, 0});
  m.quad(Vec3{-h, -h, -h}, Vec3{h, -h, -h}, Vec3{h, -h, h}, Vec3{-h, -h, h}, Vec3{0, -1, 0});
  m.quad(Vec3{-h, -h, h}, Vec3{h, -h, h}, Vec3{h, h, h}, Vec3{-h, h, h}, Vec3{0, 0, 1});
  m.quad(Vec3{-h, -h, -h}, Vec3{h, -h, -h}, Vec3{h, h, -h}, Vec3{-h, h, -h}, Vec3{0, 0, -1});
  return write_glb(path, m, Vec3{0.6f, 0.6f, 0.6f}, 0.8f);
}

inline std::string slashes(const std::filesystem::path& p) {
  std::string s = p.string();
  for (char& c : s) {
    if (c == '\\') c = '/';
  }
  return s;
}

// A tunable set for the length of a scope: `renderer.gi.*` is read when a renderer is made.
struct ScopedTunable {
  tunables::Tunable* tunable = nullptr;
  std::string previous;
  ScopedTunable(const char* name, const char* value) {
    tunable = tunables::find(name);
    REQUIRE_MESSAGE(tunable != nullptr, name);
    tunable->append_value(previous);
    REQUIRE(tunable->set_from_text(value));
  }
  ~ScopedTunable() {
    if (tunable != nullptr) (void)tunable->set_from_text(previous);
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
    if (!device.features().cluster_acceleration_structure || !device.features().ray_query) {
      why = unavailable_reason(RenderAvailability::NoAccelerationStructures, device);
      return;
    }
    ok = true;
  }
};

// The scene, the settings, the GPU scene, the renderer and, when asked, the reference, with the
// shadows traced (the cache traces their query).
struct Rig {
  SceneData data;
  ResolvedSettings resolved;
  GpuScene scene;
  SceneRenderer renderer;
  ReferenceRenderer reference;
  std::string error;
  u32 width = k_width;  // the stand of trees (stage 6) is drawn larger
  u32 height = k_height;
  std::string shader_manifest;  // R224: a measurement module in the drawn one's place
  ViewLayout layout = ViewLayout::Single;  // R564: a list of hits a view

  bool build(const gfx::Device& device, const SceneDesc& desc, bool with_reference,
             gfx::ResolveMode view_mode = gfx::ResolveMode::Shaded) {
    RenderSettings settings;
    settings.shadows = ShadowMode::RayTraced;
    settings.lights = false;
    settings.view_mode = static_cast<u32>(view_mode);
    settings.views = layout;
    if (!load_scene(desc, data, error)) return false;
    resolve_settings(settings, device.features(), &data, resolved);
    const RenderAvailability availability = check_availability(resolved, device.features());
    if (availability != RenderAvailability::Ok) {
      error = unavailable_reason(availability, device);
      return false;
    }
    if (with_reference && !reference_available(resolved, device, &error)) return false;
    if (!scene.create(device, data, resolved, &error)) return false;
    SceneRenderer::Desc rd;
    rd.accumulation_budget = renderer_test::unstated_budget();
    rd.width = width;
    rd.height = height;
    rd.shader_manifest = shader_manifest;
    rd.views.layout = resolved.settings.views;
    if (!renderer.create(device, scene, resolved, rd, &error)) return false;
    return !with_reference || reference.create(device, scene, renderer, {}, &error);
  }
};

struct Fixture {
  std::string name;
  SceneDesc desc;
  Camera camera;
};

inline Fixture box_fixture(const std::filesystem::path& dir) {
  const std::string box = slashes(dir / "box.glb");
  const std::string sphere = slashes(dir / "sphere.glb");
  REQUIRE(write_box(box));
  REQUIRE(write_sphere(sphere));
  Fixture out;
  out.name = "a closed box with one opening and a sphere inside";
  out.desc.meshes.push_back(box);
  out.desc.meshes.push_back(sphere);
  out.desc.ddc = slashes(dir / "ddc");
  out.desc.instances.push_back(SceneInstance{0, Transform3{}});
  SceneInstance ball;
  ball.mesh = 1;
  ball.transform.position = Vec3{0.2f, -1.2f, 0.3f};
  ball.transform.scale = Vec3{0.8f, 0.8f, 0.8f};
  out.desc.instances.push_back(ball);
  out.camera.position = WorldPos{-1.7, 0.6, 1.5};
  out.camera.target = WorldPos{1.0, -0.8, -0.6};
  out.camera.znear = 0.05f;
  return out;
}

}  // namespace engine::gi_cache_test
