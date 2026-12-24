#pragma once

// A ground and an alpha-tested card over it, as a glTF written into a test's own directory: what
// the cases that ask how a ray takes a mask are drawn from (sun_region_tests.cpp, R139;
// light_reach_tests.cpp, R450).

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <foundation/image/png.h>

#include <cstring>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <vector>

namespace engine::renderer_test {

inline bool write_file(const std::string& path, const void* data, usize size) {
  std::ofstream f(path, std::ios::binary);
  f.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
  return f.good();
}

inline void put_f32(std::vector<u8>& out, f32 v) {
  u32 bits = 0;
  std::memcpy(&bits, &v, 4);
  for (u32 i = 0; i < 4; ++i)
    out.push_back(static_cast<u8>((bits >> (8 * i)) & 0xffu));
}

// The mask: 2x2-texel blocks of an 8x8 image in a checker, kept where white.
inline bool write_mask_image(const std::filesystem::path& dir) {
  constexpr u32 k_texels = 8;
  std::vector<u8> rgba(k_texels * k_texels * 4);
  for (u32 y = 0; y < k_texels; ++y) {
    for (u32 x = 0; x < k_texels; ++x) {
      const bool keep = ((x / 2 + y / 2) & 1u) == 0;
      u8* t = &rgba[(y * k_texels + x) * 4];
      t[0] = t[1] = t[2] = keep ? 255 : 0;
      t[3] = keep ? 255 : 0;
    }
  }
  Vector<u8> png;
  if (!image::encode_png(k_texels, k_texels, 4, std::span<const u8>(rgba.data(), rgba.size()), png))
    return false;
  return write_file((dir / "mask.png").string(), png.data(), png.size());
}

// A ground 6 metres across at y = 0 and the card, 2 metres square, flat 1 metre above it, its
// material `alpha_mode` ("MASK" or "OPAQUE").
inline bool write_card_scene(const std::filesystem::path& dir, const char* name,
                             const char* alpha_mode) {
  std::vector<u8> bin;
  const f32 card_positions[12] = {-1, -1, 0, 1, -1, 0, 1, 1, 0, -1, 1, 0};
  const f32 card_normals[12] = {0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1};
  const f32 card_uvs[8] = {0, 1, 1, 1, 1, 0, 0, 0};
  const f32 ground_positions[12] = {-3, 0, 3, 3, 0, 3, 3, 0, -3, -3, 0, -3};
  const f32 ground_normals[12] = {0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0};
  const f32 ground_uvs[8] = {0, 0, 0, 0, 0, 0, 0, 0};
  for (const f32 v : card_positions)
    put_f32(bin, v);  // 0
  for (const f32 v : card_normals)
    put_f32(bin, v);  // 48
  for (const f32 v : card_uvs)
    put_f32(bin, v);  // 96
  for (const f32 v : ground_positions)
    put_f32(bin, v);  // 128
  for (const f32 v : ground_normals)
    put_f32(bin, v);  // 176
  for (const f32 v : ground_uvs)
    put_f32(bin, v);                          // 224
  const u16 indices[6] = {0, 1, 2, 0, 2, 3};  // 256
  for (const u16 i : indices) {
    bin.push_back(static_cast<u8>(i & 0xff));
    bin.push_back(static_cast<u8>(i >> 8));
  }
  for (u32 i = 0; i < 4; ++i)
    bin.push_back(0);  // 268: pad to 272
  if (!write_file((dir / "scene.bin").string(), bin.data(), bin.size())) return false;
  const std::string json =
      std::string(
          "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0,1]}],"
          "\"nodes\":[{\"mesh\":0,\"translation\":[0,1,0],"
          "\"rotation\":[-0.70710678,0,0,0.70710678]},{\"mesh\":1}],"
          "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"NORMAL\":1,"
          "\"TEXCOORD_0\":2},\"indices\":6,\"material\":0}]},"
          "{\"primitives\":[{\"attributes\":{\"POSITION\":3,\"NORMAL\":4,\"TEXCOORD_0\":5},"
          "\"indices\":6,\"material\":1}]}],"
          "\"materials\":[{\"pbrMetallicRoughness\":{\"baseColorTexture\":{\"index\":0},"
          "\"metallicFactor\":0,\"roughnessFactor\":1},\"doubleSided\":true,\"alphaMode\":\"") +
      alpha_mode +
      "\",\"alphaCutoff\":0.5},"
      "{\"pbrMetallicRoughness\":{\"baseColorFactor\":[0.9,0.9,0.9,1],\"metallicFactor\":0,"
      "\"roughnessFactor\":1},\"doubleSided\":true}],"
      "\"samplers\":[{\"magFilter\":9728,\"minFilter\":9728}],"
      "\"textures\":[{\"source\":0,\"sampler\":0}],"
      "\"images\":[{\"uri\":\"mask.png\"}],"
      "\"accessors\":["
      "{\"bufferView\":0,\"componentType\":5126,\"count\":4,\"type\":\"VEC3\","
      "\"min\":[-1,-1,0],\"max\":[1,1,0]},"
      "{\"bufferView\":1,\"componentType\":5126,\"count\":4,\"type\":\"VEC3\"},"
      "{\"bufferView\":2,\"componentType\":5126,\"count\":4,\"type\":\"VEC2\"},"
      "{\"bufferView\":3,\"componentType\":5126,\"count\":4,\"type\":\"VEC3\","
      "\"min\":[-3,0,-3],\"max\":[3,0,3]},"
      "{\"bufferView\":4,\"componentType\":5126,\"count\":4,\"type\":\"VEC3\"},"
      "{\"bufferView\":5,\"componentType\":5126,\"count\":4,\"type\":\"VEC2\"},"
      "{\"bufferView\":6,\"componentType\":5123,\"count\":6,\"type\":\"SCALAR\"}],"
      "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":48},"
      "{\"buffer\":0,\"byteOffset\":48,\"byteLength\":48},"
      "{\"buffer\":0,\"byteOffset\":96,\"byteLength\":32},"
      "{\"buffer\":0,\"byteOffset\":128,\"byteLength\":48},"
      "{\"buffer\":0,\"byteOffset\":176,\"byteLength\":48},"
      "{\"buffer\":0,\"byteOffset\":224,\"byteLength\":32},"
      "{\"buffer\":0,\"byteOffset\":256,\"byteLength\":12}],"
      "\"buffers\":[{\"uri\":\"scene.bin\",\"byteLength\":272}]}";
  return write_file((dir / name).string(), json.data(), json.size());
}

}  // namespace engine::renderer_test
