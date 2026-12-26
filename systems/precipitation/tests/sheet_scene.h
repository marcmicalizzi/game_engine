#pragma once

// The scene the rain's cases stand in: a wall, and a roof over the way to it or none. One loader,
// so that the case with no device (rain_model_tests.cpp) asks the map about the very roof the case
// on a GPU looks under (rain_gpu_tests.cpp).

#include <core/base/types.h>
#include <core/math/math.h>
#include <systems/renderer/scene.h>

#include <test_temp_dir.h>

#include <cmath>
#include <fstream>
#include <string>
#include <vector>

namespace engine::precipitation::sheet_scene {

inline void put(std::vector<u8>& out, const void* bytes, usize n) {
  const u8* b = static_cast<const u8*>(bytes);
  out.insert(out.end(), b, b + n);
}
inline void put_u32(std::vector<u8>& out, u32 v) { put(out, &v, 4); }

// One flat rectangle of a black, rough material as a GLB: `a`, and the two sides from it. Its front
// faces cross(u, v).
inline bool write_sheet(const std::string& path, Vec3 a, Vec3 u, Vec3 v) {
  const Vec3 corners[4] = {a, a + u, a + u + v, a + v};
  const Vec3 normal = normalize(cross(u, v));
  std::vector<u8> bin;
  Vec3 lo = a;
  Vec3 hi = a;
  for (const Vec3& p : corners) {
    put(bin, &p, 12);
    lo = Vec3{std::fmin(lo.x, p.x), std::fmin(lo.y, p.y), std::fmin(lo.z, p.z)};
    hi = Vec3{std::fmax(hi.x, p.x), std::fmax(hi.y, p.y), std::fmax(hi.z, p.z)};
  }
  for (u32 i = 0; i < 4; ++i)
    put(bin, &normal, 12);
  for (const u32 i : {0u, 1u, 2u, 0u, 2u, 3u})
    put_u32(bin, i);
  const auto vec = [](Vec3 p) {
    const auto n = [](f32 x) { return std::to_string(static_cast<f64>(x)); };
    return "[" + n(p.x) + "," + n(p.y) + "," + n(p.z) + "]";
  };
  std::string json =
      "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,"
      "\"NORMAL\":1},\"indices\":2,\"material\":0}]}],\"materials\":[{\"doubleSided\":true,"
      "\"pbrMetallicRoughness\":{\"baseColorFactor\":[0,0,0,1],\"metallicFactor\":0,"
      "\"roughnessFactor\":1}}],\"accessors\":[{\"bufferView\":0,\"componentType\":5126,"
      "\"count\":4,\"type\":\"VEC3\",\"min\":" +
      vec(lo) + ",\"max\":" + vec(hi) +
      "},{\"bufferView\":1,\"componentType\":5126,\"count\":4,\"type\":\"VEC3\"},"
      "{\"bufferView\":2,\"componentType\":5125,\"count\":6,\"type\":\"SCALAR\"}],"
      "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":48},"
      "{\"buffer\":0,\"byteOffset\":48,\"byteLength\":48},"
      "{\"buffer\":0,\"byteOffset\":96,\"byteLength\":24}],\"buffers\":[{\"byteLength\":120}]}";
  while (json.size() % 4 != 0)
    json += ' ';
  std::vector<u8> glb;
  put_u32(glb, 0x46546c67u);  // "glTF"
  put_u32(glb, 2u);
  put_u32(glb, static_cast<u32>(12 + 8 + json.size() + 8 + bin.size()));
  put_u32(glb, static_cast<u32>(json.size()));
  put_u32(glb, 0x4e4f534au);  // "JSON"
  put(glb, json.data(), json.size());
  put_u32(glb, static_cast<u32>(bin.size()));
  put_u32(glb, 0x004e4942u);  // "BIN\0"
  put(glb, bin.data(), bin.size());
  std::ofstream file(path, std::ios::binary);
  if (!file.is_open()) return false;
  file.write(reinterpret_cast<const char*>(glb.data()), static_cast<std::streamsize>(glb.size()));
  return file.good();
}

// A black wall 6 m ahead of an eye at the origin's x and z, 40 m by 20, and with `roof` a sheet at
// 3 m over the whole way to it: x from -20 to 20 and z from -7 to 5. False, with a sentence, when a
// sheet was not written, not loaded or not placed.
inline bool load(const test::TempDir& tmp, bool roof, renderer::SceneData& data,
                 std::string& error) {
  renderer::SceneDesc desc;
  desc.cache = false;
  desc.meshes.push_back(tmp.file("wall.glb"));
  if (!write_sheet(tmp.file("wall.glb"), Vec3{-20.0f, 0.0f, -6.0f}, Vec3{40.0f, 0.0f, 0.0f},
                   Vec3{0.0f, 20.0f, 0.0f})) {
    error = "the wall was not written";
    return false;
  }
  if (roof) {
    desc.meshes.push_back(tmp.file("roof.glb"));
    if (!write_sheet(tmp.file("roof.glb"), Vec3{-20.0f, 3.0f, -7.0f}, Vec3{40.0f, 0.0f, 0.0f},
                     Vec3{0.0f, 0.0f, 12.0f})) {
      error = "the roof was not written";
      return false;
    }
    // Both by name: a description that places nothing has its first mesh placed and no other.
    desc.instances.push_back(renderer::SceneInstance{0, Transform3::identity()});
    desc.instances.push_back(renderer::SceneInstance{1, Transform3::identity()});
  }
  if (!renderer::load_scene(desc, data, error)) return false;
  if (data.instances.size() != desc.meshes.size()) {
    error = "a sheet was not placed: " + std::to_string(desc.meshes.size()) + " meshes and " +
            std::to_string(data.instances.size()) + " instances";
    return false;
  }
  return true;
}

}  // namespace engine::precipitation::sheet_scene
