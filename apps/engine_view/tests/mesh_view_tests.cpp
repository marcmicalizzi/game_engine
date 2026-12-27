// End to end: engine-view renders a glTF file, the container the derived-data cache made of it
// on the run before, and a container engine-content wrote — and the three have to be the **same
// picture, byte for byte**, which is the assertion this file exists for. The fixture is a unit
// cube written as a GLB at test time (two primitives with two materials, one of them textured
// with a 4x4 checker PNG in the BIN chunk), so nothing binary lives in the tree, and every run
// gets its own `--ddc` directory so the cache in the repository is neither read nor written here.
// Without a display or device the app exits 3 and the test records the skip.
#include "view_process.h"

#include <core/json/json.h>
#include <core/math/math.h>
#include <foundation/image/decode.h>
#include <foundation/image/png.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace engine;

namespace {

struct Run {
  i32 exit_code = -1;
  std::string output;
};

Run run_app(const std::string& app, const std::vector<std::string>& args) {
  Run run;
  run.exit_code = view_test::run_program(app, args, run.output);
  return run;
}

// The built executable, or the bundle's copy of it (tests/support/test_paths.h).
const std::string& view_exe() {
  static const std::string path = test::app_path(ENGINE_APP_PATH);
  return path;
}

Run view(std::vector<std::string> args) { return run_app(view_exe(), args); }

// The JSON summary is the last line of a run; these read it.
struct Summary {
  JsonValue value;
  u64 number(const char* key) const {
    u64 out = 0;
    const JsonValue* found = value.find(key);
    return found != nullptr && found->get_u64(out) ? out : ~u64{0};
  }
  std::string text(const char* key) const {
    const JsonValue* found = value.find(key);
    return found != nullptr ? std::string(found->as_string()) : std::string();
  }
};

bool parse_summary(const Run& run, Summary& out) {
  if (run.output.size() < 2) return false;
  const usize line_start = run.output.find_last_of('\n', run.output.size() - 2);
  const std::string last = run.output.substr(line_start == std::string::npos ? 0 : line_start + 1);
  return parse_json(last, out.value).ok;
}

void put_u32(std::vector<u8>& out, u32 v) {
  for (u32 i = 0; i < 4; ++i)
    out.push_back(static_cast<u8>((v >> (8 * i)) & 0xffu));
}

void put_u16(std::vector<u8>& out, u16 v) {
  out.push_back(static_cast<u8>(v & 0xffu));
  out.push_back(static_cast<u8>(v >> 8));
}

void put_f32(std::vector<u8>& out, f32 v) {
  u32 bits = 0;
  std::memcpy(&bits, &v, 4);
  put_u32(out, bits);
}

void pad4(std::vector<u8>& out, u8 fill) {
  while (out.size() % 4 != 0)
    out.push_back(fill);
}

std::string n(u32 v) { return std::to_string(v); }

// A unit cube as a GLB: 24 vertices with normals and UVs, two primitives of six triangles
// (a textured white material and a plain red one), and a 4x4 checker PNG in the BIN chunk.
bool write_cube_glb(const std::string& path) {
  const Vec3 normals[6] = {Vec3{1, 0, 0},  Vec3{-1, 0, 0}, Vec3{0, 1, 0},
                           Vec3{0, -1, 0}, Vec3{0, 0, 1},  Vec3{0, 0, -1}};
  const Vec3 tangents[6] = {Vec3{0, 1, 0}, Vec3{0, 1, 0}, Vec3{0, 0, 1},
                            Vec3{0, 0, 1}, Vec3{1, 0, 0}, Vec3{1, 0, 0}};
  std::vector<u8> bin;
  for (u32 f = 0; f < 6; ++f) {  // positions: corners wound counter-clockwise from outside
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
  const u32 uv_offset = static_cast<u32>(bin.size());
  for (u32 f = 0; f < 6; ++f) {
    const f32 uvs[8] = {0, 0, 1, 0, 1, 1, 0, 1};
    for (const f32 v : uvs)
      put_f32(bin, v);
  }
  const u32 index_offset = static_cast<u32>(bin.size());
  for (u32 f = 0; f < 6; ++f) {
    const u16 base = static_cast<u16>(f * 4);
    const u16 tris[6] = {base, static_cast<u16>(base + 1), static_cast<u16>(base + 2),
                         base, static_cast<u16>(base + 2), static_cast<u16>(base + 3)};
    for (const u16 i : tris)
      put_u16(bin, i);
  }
  const u32 index_bytes = static_cast<u32>(bin.size()) - index_offset;
  pad4(bin, 0);
  const u32 png_offset = static_cast<u32>(bin.size());
  Vector<u8> pixels(4 * 4 * 4);
  for (u32 y = 0; y < 4; ++y) {
    for (u32 x = 0; x < 4; ++x) {
      const bool a = ((x + y) & 1) == 0;
      u8* p = &pixels[(y * 4 + x) * 4];
      p[0] = a ? 40 : 240;
      p[1] = a ? 90 : 220;
      p[2] = a ? 230 : 40;
      p[3] = 255;
    }
  }
  Vector<u8> png;
  if (!image::encode_png(4, 4, 4, std::span<const u8>(pixels.data(), pixels.size()), png))
    return false;
  bin.insert(bin.end(), png.begin(), png.end());
  const u32 png_bytes = png.size();
  pad4(bin, 0);

  std::string json =
      "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],"
      "\"meshes\":[{\"primitives\":["
      "{\"attributes\":{\"POSITION\":0,\"NORMAL\":1,\"TEXCOORD_0\":2},\"indices\":3,"
      "\"material\":0},"
      "{\"attributes\":{\"POSITION\":0,\"NORMAL\":1,\"TEXCOORD_0\":2},\"indices\":4,"
      "\"material\":1}]}],"
      "\"materials\":[{\"pbrMetallicRoughness\":{\"baseColorFactor\":[1,1,1,1],"
      "\"baseColorTexture\":{\"index\":0},\"metallicFactor\":0,\"roughnessFactor\":0.8}},"
      "{\"pbrMetallicRoughness\":{\"baseColorFactor\":[0.9,0.15,0.1,1],\"metallicFactor\":0,"
      "\"roughnessFactor\":0.5}}],"
      "\"textures\":[{\"source\":0}],"
      "\"images\":[{\"bufferView\":4,\"mimeType\":\"image/png\"}],"
      "\"accessors\":["
      "{\"bufferView\":0,\"componentType\":5126,\"count\":24,\"type\":\"VEC3\","
      "\"min\":[-0.5,-0.5,-0.5],\"max\":[0.5,0.5,0.5]},"
      "{\"bufferView\":1,\"componentType\":5126,\"count\":24,\"type\":\"VEC3\"},"
      "{\"bufferView\":2,\"componentType\":5126,\"count\":24,\"type\":\"VEC2\"},"
      "{\"bufferView\":3,\"componentType\":5123,\"count\":18,\"type\":\"SCALAR\"},"
      "{\"bufferView\":3,\"byteOffset\":36,\"componentType\":5123,\"count\":18,"
      "\"type\":\"SCALAR\"}],"
      "\"bufferViews\":["
      "{\"buffer\":0,\"byteOffset\":0,\"byteLength\":" +
      n(normal_offset) + "},{\"buffer\":0,\"byteOffset\":" + n(normal_offset) +
      ",\"byteLength\":" + n(uv_offset - normal_offset) +
      "},{\"buffer\":0,\"byteOffset\":" + n(uv_offset) +
      ",\"byteLength\":" + n(index_offset - uv_offset) +
      "},{\"buffer\":0,\"byteOffset\":" + n(index_offset) + ",\"byteLength\":" + n(index_bytes) +
      "},{\"buffer\":0,\"byteOffset\":" + n(png_offset) + ",\"byteLength\":" + n(png_bytes) +
      "}],\"buffers\":[{\"byteLength\":" + n(static_cast<u32>(bin.size())) + "}]}";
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

// A cube with one **morph target and no skin**, which is the shape every Khronos morph sample has:
// the target ("push") moves the +x face's four corners out by half a unit along x, the mesh's own
// `weights` default it to 0.5, and one clip ("pulse") animates that weight from 0 to 1 over one
// second. Plain material, no texture: nothing here is about shading.
bool write_morph_cube_glb(const std::string& path) {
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
    const u16 base = static_cast<u16>(f * 4);
    const u16 tris[6] = {base, static_cast<u16>(base + 1), static_cast<u16>(base + 2),
                         base, static_cast<u16>(base + 2), static_cast<u16>(base + 3)};
    for (const u16 i : tris)
      put_u16(bin, i);
  }
  const u32 index_bytes = static_cast<u32>(bin.size()) - index_offset;
  pad4(bin, 0);
  const u32 target_offset = static_cast<u32>(bin.size());
  for (u32 f = 0; f < 6; ++f) {
    for (u32 c = 0; c < 4; ++c) {
      put_f32(bin, f == 0 ? 0.5f : 0.0f);
      put_f32(bin, 0.0f);
      put_f32(bin, 0.0f);
    }
  }
  const u32 times_offset = static_cast<u32>(bin.size());
  put_f32(bin, 0.0f);
  put_f32(bin, 1.0f);
  const u32 values_offset = static_cast<u32>(bin.size());
  put_f32(bin, 0.0f);
  put_f32(bin, 1.0f);
  const u32 end = static_cast<u32>(bin.size());

  std::string json =
      "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],"
      "\"meshes\":[{\"name\":\"box\",\"primitives\":[{\"attributes\":{\"POSITION\":0,"
      "\"NORMAL\":1},\"indices\":2,\"material\":0,\"targets\":[{\"POSITION\":3}]}],"
      "\"weights\":[0.5],\"extras\":{\"targetNames\":[\"push\"]}}],"
      "\"materials\":[{\"pbrMetallicRoughness\":{\"baseColorFactor\":[0.8,0.5,0.2,1],"
      "\"metallicFactor\":0,\"roughnessFactor\":0.6}}],"
      "\"animations\":[{\"name\":\"pulse\",\"samplers\":[{\"input\":4,\"output\":5,"
      "\"interpolation\":\"LINEAR\"}],\"channels\":[{\"sampler\":0,"
      "\"target\":{\"node\":0,\"path\":\"weights\"}}]}],"
      "\"accessors\":["
      "{\"bufferView\":0,\"componentType\":5126,\"count\":24,\"type\":\"VEC3\","
      "\"min\":[-0.5,-0.5,-0.5],\"max\":[0.5,0.5,0.5]},"
      "{\"bufferView\":1,\"componentType\":5126,\"count\":24,\"type\":\"VEC3\"},"
      "{\"bufferView\":2,\"componentType\":5123,\"count\":36,\"type\":\"SCALAR\"},"
      "{\"bufferView\":3,\"componentType\":5126,\"count\":24,\"type\":\"VEC3\"},"
      "{\"bufferView\":4,\"componentType\":5126,\"count\":2,\"type\":\"SCALAR\","
      "\"min\":[0],\"max\":[1]},"
      "{\"bufferView\":5,\"componentType\":5126,\"count\":2,\"type\":\"SCALAR\"}],"
      "\"bufferViews\":["
      "{\"buffer\":0,\"byteOffset\":0,\"byteLength\":" +
      n(normal_offset) + "},{\"buffer\":0,\"byteOffset\":" + n(normal_offset) +
      ",\"byteLength\":" + n(index_offset - normal_offset) +
      "},{\"buffer\":0,\"byteOffset\":" + n(index_offset) + ",\"byteLength\":" + n(index_bytes) +
      "},{\"buffer\":0,\"byteOffset\":" + n(target_offset) +
      ",\"byteLength\":" + n(times_offset - target_offset) +
      "},{\"buffer\":0,\"byteOffset\":" + n(times_offset) +
      ",\"byteLength\":" + n(values_offset - times_offset) +
      "},{\"buffer\":0,\"byteOffset\":" + n(values_offset) +
      ",\"byteLength\":" + n(end - values_offset) + "}],\"buffers\":[{\"byteLength\":" + n(end) +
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

std::string file_text(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

// A two-bone skinned, animated GLB: a flat bar of three rows standing along +y, bound root to
// tip by height, with one clip that turns the tip joint a quarter turn about +z over one second.
//
// It is written here rather than shared with `systems/animation`'s fixture of the same shape,
// because a module does not reach into another module's tests directory — that header says so
// itself. What this one is for is different anyway: `--animate` end to end, so it needs a mesh
// the renderer will actually draw and a clip whose phase is visible in a capture, not a rig whose
// keyframe values are hand-checkable.
//
// With `morphs`, the bar is also morphed (roadmap P52's creator): two targets named through
// `extras.targetNames`, **girth** — the middle row 0.3 m out to each side at weight 1 — and
// **bend**, the top row 0.4 m and the middle 0.1 m toward +x, so one asset is skinned and morphed.
bool write_skinned_glb(const std::string& path, bool morphs = false) {
  std::vector<u8> bin;
  const Vec3 positions[6] = {{-0.5f, 0.0f, 0.0f}, {0.5f, 0.0f, 0.0f},  {-0.5f, 1.0f, 0.0f},
                             {0.5f, 1.0f, 0.0f},  {-0.5f, 2.0f, 0.0f}, {0.5f, 2.0f, 0.0f}};
  const f32 weights[6][2] = {{1.0f, 0.0f}, {1.0f, 0.0f}, {0.5f, 0.5f},
                             {0.5f, 0.5f}, {0.0f, 1.0f}, {0.0f, 1.0f}};
  for (const Vec3& p : positions) {
    put_f32(bin, p.x);
    put_f32(bin, p.y);
    put_f32(bin, p.z);
  }
  const u32 joints_offset = static_cast<u32>(bin.size());
  for (u32 v = 0; v < 6; ++v) {  // JOINTS_0 as four unsigned bytes
    bin.push_back(0);
    bin.push_back(1);
    bin.push_back(0);
    bin.push_back(0);
  }
  const u32 weights_offset = static_cast<u32>(bin.size());
  for (const auto& w : weights) {
    put_f32(bin, w[0]);
    put_f32(bin, w[1]);
    put_f32(bin, 0.0f);
    put_f32(bin, 0.0f);
  }
  const u32 index_offset = static_cast<u32>(bin.size());
  const u16 indices[12] = {0, 1, 2, 2, 1, 3, 2, 3, 4, 4, 3, 5};
  for (const u16 i : indices)
    put_u16(bin, i);
  const u32 index_bytes = static_cast<u32>(bin.size()) - index_offset;
  pad4(bin, 0);
  // Inverse binds: the root's is the identity, the tip's undoes its height.
  const u32 inverse_bind_offset = static_cast<u32>(bin.size());
  for (u32 j = 0; j < 2; ++j) {
    const f32 m[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, j == 0 ? 0.0f : -1.0f, 0, 1};
    for (const f32 v : m)
      put_f32(bin, v);
  }
  const u32 times_offset = static_cast<u32>(bin.size());
  put_f32(bin, 0.0f);
  put_f32(bin, 1.0f);
  const u32 rotations_offset = static_cast<u32>(bin.size());
  const f32 half = 0.70710678f;  // a quarter turn about +z
  const f32 keys[8] = {0, 0, 0, 1, 0, 0, half, half};
  for (const f32 v : keys)
    put_f32(bin, v);
  const u32 girth_offset = static_cast<u32>(bin.size());
  const Vec3 girth[6] = {{}, {}, {-0.3f, 0.0f, 0.0f}, {0.3f, 0.0f, 0.0f}, {}, {}};
  const Vec3 bend[6] = {
      {}, {}, {0.1f, 0.0f, 0.0f}, {0.1f, 0.0f, 0.0f}, {0.4f, 0.0f, 0.0f}, {0.4f, 0.0f, 0.0f}};
  if (morphs) {
    for (const Vec3* target : {girth, bend}) {
      for (u32 v = 0; v < 6; ++v) {
        put_f32(bin, target[v].x);
        put_f32(bin, target[v].y);
        put_f32(bin, target[v].z);
      }
    }
  }
  const std::string targets =
      morphs ? std::string(",\"targets\":[{\"POSITION\":7},{\"POSITION\":8}]") : std::string();
  const std::string names =
      morphs ? std::string(",\"extras\":{\"targetNames\":[\"girth\",\"bend\"]}") : std::string();
  const std::string target_accessors =
      morphs ? std::string(
                   ",{\"bufferView\":7,\"componentType\":5126,\"count\":6,\"type\":\"VEC3\","
                   "\"min\":[-0.3,0,0],\"max\":[0.3,0,0]},"
                   "{\"bufferView\":8,\"componentType\":5126,\"count\":6,\"type\":\"VEC3\","
                   "\"min\":[0,0,0],\"max\":[0.4,0,0]}")
             : std::string();
  const std::string target_views =
      morphs ? ",{\"buffer\":0,\"byteOffset\":" + n(girth_offset) +
                   ",\"byteLength\":72},{\"buffer\":0,\"byteOffset\":" + n(girth_offset + 72) +
                   ",\"byteLength\":72}"
             : std::string();

  const std::string json =
      "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0,1]}],"
      "\"nodes\":[{\"mesh\":0,\"skin\":0},{\"name\":\"joint_root\",\"children\":[2]},"
      "{\"name\":\"joint_tip\",\"translation\":[0,1,0]}],"
      "\"skins\":[{\"name\":\"bar_skin\",\"joints\":[1,2],\"inverseBindMatrices\":4}],"
      "\"animations\":[{\"name\":\"bend\",\"samplers\":[{\"input\":5,\"output\":6,"
      "\"interpolation\":\"LINEAR\"}],\"channels\":[{\"sampler\":0,"
      "\"target\":{\"node\":2,\"path\":\"rotation\"}}]}],"
      "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"JOINTS_0\":1,"
      "\"WEIGHTS_0\":2},\"indices\":3,\"material\":0" +
      targets + "}]" + names +
      "}],"
      "\"materials\":[{\"pbrMetallicRoughness\":{\"baseColorFactor\":[0.7,0.7,0.8,1],"
      "\"metallicFactor\":0,\"roughnessFactor\":0.5},\"doubleSided\":true}],"
      "\"accessors\":["
      "{\"bufferView\":0,\"componentType\":5126,\"count\":6,\"type\":\"VEC3\","
      "\"min\":[-0.5,0,0],\"max\":[0.5,2,0]},"
      "{\"bufferView\":1,\"componentType\":5121,\"count\":6,\"type\":\"VEC4\"},"
      "{\"bufferView\":2,\"componentType\":5126,\"count\":6,\"type\":\"VEC4\"},"
      "{\"bufferView\":3,\"componentType\":5123,\"count\":12,\"type\":\"SCALAR\"},"
      "{\"bufferView\":4,\"componentType\":5126,\"count\":2,\"type\":\"MAT4\"},"
      "{\"bufferView\":5,\"componentType\":5126,\"count\":2,\"type\":\"SCALAR\","
      "\"min\":[0],\"max\":[1]},"
      "{\"bufferView\":6,\"componentType\":5126,\"count\":2,\"type\":\"VEC4\"}" +
      target_accessors +
      "],"
      "\"bufferViews\":["
      "{\"buffer\":0,\"byteOffset\":0,\"byteLength\":" +
      n(joints_offset) + "},{\"buffer\":0,\"byteOffset\":" + n(joints_offset) +
      ",\"byteLength\":" + n(weights_offset - joints_offset) +
      "},{\"buffer\":0,\"byteOffset\":" + n(weights_offset) +
      ",\"byteLength\":" + n(index_offset - weights_offset) +
      "},{\"buffer\":0,\"byteOffset\":" + n(index_offset) + ",\"byteLength\":" + n(index_bytes) +
      "},{\"buffer\":0,\"byteOffset\":" + n(inverse_bind_offset) +
      ",\"byteLength\":128},{\"buffer\":0,\"byteOffset\":" + n(times_offset) +
      ",\"byteLength\":8},{\"buffer\":0,\"byteOffset\":" + n(rotations_offset) +
      ",\"byteLength\":32}" + target_views +
      "],"
      "\"buffers\":[{\"byteLength\":" +
      n(static_cast<u32>(bin.size())) + "}]}";
  std::vector<u8> chunk(json.begin(), json.end());
  pad4(chunk, ' ');
  std::vector<u8> glb;
  put_u32(glb, 0x46546c67u);  // "glTF"
  put_u32(glb, 2u);
  put_u32(glb, static_cast<u32>(12 + 8 + chunk.size() + 8 + bin.size()));
  put_u32(glb, static_cast<u32>(chunk.size()));
  put_u32(glb, 0x4e4f534au);  // "JSON"
  glb.insert(glb.end(), chunk.begin(), chunk.end());
  put_u32(glb, static_cast<u32>(bin.size()));
  put_u32(glb, 0x004e4942u);  // "BIN\0"
  glb.insert(glb.end(), bin.begin(), bin.end());
  std::ofstream f(path, std::ios::binary);
  if (!f.is_open()) return false;
  f.write(reinterpret_cast<const char*>(glb.data()), static_cast<std::streamsize>(glb.size()));
  return f.good();
}

std::string slashes(const std::filesystem::path& p) {
  std::string s = p.string();
  for (char& c : s) {
    if (c == '\\') c = '/';
  }
  return s;
}

std::string read_bytes(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

// engine-content is built into the same directory as engine-view, and writes the container the
// viewer reads; the test drives the real pair rather than reimplementing either.
std::string content_app() {
  const std::filesystem::path app(view_exe());
  return slashes(app.parent_path() / ("engine-content" + app.extension().string()));
}

}  // namespace

// The skinned bar, for the game's actor cases (game_actors_view_tests.cpp).
namespace engine::view_test {
bool write_skinned_bar_glb(const std::string& path) { return write_skinned_glb(path); }
// The same bar, also morphed: `girth` and `bend` (the creator's cases, roadmap P52).
bool write_morphed_bar_glb(const std::string& path) { return write_skinned_glb(path, true); }
}  // namespace engine::view_test

TEST_CASE("engine-view: renders a glTF mesh with one cluster DAG per material") {
  const test::TempDir tmp("engine_view_mesh");
  const std::filesystem::path dir = tmp.native();
  const std::string mesh = slashes(dir / "cube.glb");
  const std::string ddc = slashes(dir / "ddc");
  const std::string capture = slashes(dir / "mesh.png");
  REQUIRE(write_cube_glb(mesh));
  // The arguments every run below shares, so that the pictures and the cuts are comparable.
  const std::vector<std::string> common = {"--width",  "320",   "--height",   "240",
                                           "--frames", "6",     "--no-vsync", "--orbit",
                                           "20",       "--ddc", ddc};
  auto with = [&](std::vector<std::string> extra) {
    std::vector<std::string> args = common;
    args.insert(args.end(), extra.begin(), extra.end());
    return args;
  };

  const Run run = view(with({"--mesh", mesh, "--capture", capture}));
  if (run.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << run.output);
    return;
  }
  REQUIRE_MESSAGE(run.exit_code == 0, run.output);
  Summary summary;
  REQUIRE_MESSAGE(parse_summary(run, summary), run.output);
  auto number = [&](const char* key) { return summary.number(key); };
  CHECK(number("mesh_primitives") == 2);
  CHECK(number("triangles") == 12);
  CHECK(number("leaf_clusters") == 2);   // six triangles per material fit one cluster each
  CHECK(number("visible_hw_last") > 0);  // the cube drew
  CHECK(number("visible_hw_last") <= 2);
  CHECK(summary.text("mesh_cache") == "miss");  // the cache directory was empty
  CHECK(std::filesystem::exists(capture));
  CHECK(std::filesystem::file_size(capture) > 1000);

  // The build went into the derived-data cache, so the same command again reads the container
  // instead of importing and clustering the glTF, and draws exactly what the first run drew.
  const std::string hit_capture = slashes(dir / "mesh_hit.png");
  const Run hit = view(with({"--mesh", mesh, "--capture", hit_capture}));
  REQUIRE_MESSAGE(hit.exit_code == 0, hit.output);
  Summary hit_summary;
  REQUIRE_MESSAGE(parse_summary(hit, hit_summary), hit.output);
  CHECK(hit_summary.text("mesh_cache") == "hit");
  CHECK(hit_summary.number("clusters") == number("clusters"));
  CHECK(hit_summary.number("leaf_clusters") == number("leaf_clusters"));
  CHECK(hit_summary.number("triangles") == number("triangles"));
  CHECK(hit_summary.number("visible_hw_last") == number("visible_hw_last"));
  // A container does not record how many primitives were merged into it.
  CHECK(hit_summary.number("mesh_primitives") == 0);

  // --no-cache neither reads the entry that is now there nor writes one.
  const std::string uncached_capture = slashes(dir / "mesh_nocache.png");
  const Run uncached = view(with({"--no-cache", "--mesh", mesh, "--capture", uncached_capture}));
  REQUIRE_MESSAGE(uncached.exit_code == 0, uncached.output);
  Summary uncached_summary;
  REQUIRE_MESSAGE(parse_summary(uncached, uncached_summary), uncached.output);
  CHECK(uncached_summary.text("mesh_cache") == "none");
  CHECK(uncached_summary.number("mesh_primitives") == 2);
  CHECK(uncached_summary.number("visible_hw_last") == number("visible_hw_last"));

  // The same mesh through engine-content: `build` writes a container beside the fixture and
  // `--mesh` loads it, with the same cut as the glTF the container was built from.
  const std::string container = slashes(dir / "cube.clusters");
  const Run built = run_app(content_app(), {"build", mesh, container});
  REQUIRE_MESSAGE(built.exit_code == 0, built.output);
  REQUIRE(std::filesystem::exists(container));
  const std::string container_capture = slashes(dir / "mesh_container.png");
  const Run from_file = view(with({"--mesh", container, "--capture", container_capture}));
  REQUIRE_MESSAGE(from_file.exit_code == 0, from_file.output);
  Summary file_summary;
  REQUIRE_MESSAGE(parse_summary(from_file, file_summary), from_file.output);
  CHECK(file_summary.text("mesh_cache") == "file");
  CHECK(file_summary.number("clusters") == number("clusters"));
  CHECK(file_summary.number("triangles") == number("triangles"));
  CHECK(file_summary.number("visible_hw_last") == number("visible_hw_last"));

  // **The picture, not only the cut.** The cube's texture is a PNG inside the GLB's BIN chunk,
  // which a container has to carry or the same mesh draws untextured from the cache and textured
  // from the source — reproducibly, and invisibly to a test that compares cluster counts. So all
  // four loads are compared as bytes: the glTF built in memory (the first run, a cache miss), the
  // container the cache made of it, the same glTF with the cache switched off, and the container
  // `engine-content build` wrote. One picture, four ways of getting to it.
  const std::string miss_png = read_bytes(capture);
  CHECK(miss_png.size() > 1000);
  CHECK(read_bytes(hit_capture) == miss_png);
  CHECK(read_bytes(uncached_capture) == miss_png);
  CHECK(read_bytes(container_capture) == miss_png);

  // The same mesh through ray queries against cluster acceleration structures built every frame
  // from the cull output; exit 3 where the GPU has no cluster acceleration structures.
  const Run rt = view(with({"--mesh", mesh, "--raster", "rt"}));
  if (rt.exit_code == 3) {
    MESSAGE("--raster rt unavailable here: " << rt.output);
  } else {
    REQUIRE_MESSAGE(rt.exit_code == 0, rt.output);
    const usize rt_start = rt.output.find_last_of('\n', rt.output.size() - 2);
    const std::string rt_last = rt.output.substr(rt_start == std::string::npos ? 0 : rt_start + 1);
    CHECK(rt_last.find("\"raster\":\"rt\"") != std::string::npos);
    JsonValue rt_summary;
    REQUIRE_MESSAGE(parse_json(rt_last, rt_summary).ok, rt_last);
    u64 visible = 0;
    const JsonValue* rt_visible = rt_summary.find("visible_hw_last");
    REQUIRE(rt_visible != nullptr);
    CHECK(rt_visible->get_u64(visible));
    CHECK(visible > 0);  // the cube's clusters went through the cull, the builds, and the trace
  }

  // A scene: the same cube nine times through `--grid-instances`, and through a `--scene` file
  // that names it twice. Every instance of a mesh adds that mesh's cluster count to the pair
  // count, which is what the cull pass covers, and the summary reports all three numbers.
  const Run grid = view(with({"--mesh", mesh, "--grid-instances", "3"}));
  REQUIRE_MESSAGE(grid.exit_code == 0, grid.output);
  Summary grid_summary;
  REQUIRE_MESSAGE(parse_summary(grid, grid_summary), grid.output);
  CHECK(grid_summary.number("meshes") == 1);
  CHECK(grid_summary.number("instances") == 9);
  CHECK(grid_summary.number("clusters") == number("clusters"));
  CHECK(grid_summary.number("pairs") == number("clusters") * 9);
  CHECK(grid_summary.number("visible_pairs_last") > number("visible_hw_last"));
  CHECK(grid_summary.number("visible_pairs_last") <= number("clusters") * 9);

  const std::string scene_path = slashes(dir / "scene.json");
  {
    std::ofstream out(scene_path);
    out << "{\"meshes\":[{\"path\":\"cube.glb\"}],\"instances\":["
        << "{\"mesh\":0,\"translation\":[-1,0,0]},"
        << "{\"mesh\":0,\"translation\":[1,0,0],\"rotation\":[0,0,0,1],\"scale\":[1,2,1]}]}";
  }
  const Run scene = view(with({"--scene", scene_path}));
  REQUIRE_MESSAGE(scene.exit_code == 0, scene.output);
  Summary scene_summary;
  REQUIRE_MESSAGE(parse_summary(scene, scene_summary), scene.output);
  CHECK(scene_summary.number("meshes") == 1);
  CHECK(scene_summary.number("instances") == 2);
  CHECK(scene_summary.number("pairs") == number("clusters") * 2);
  REQUIRE(view_test::is_number(scene_summary.value.find("visible_pairs_last")));
  CHECK(scene_summary.number("visible_pairs_last") > 0);
  // A scene file that is not one, and a scene plus a mesh, are refused.
  const std::string broken_scene = slashes(dir / "broken.json");
  {
    std::ofstream out(broken_scene);
    out << "{\"instances\":[]}";
  }
  CHECK(view(with({"--scene", broken_scene})).exit_code == 1);
  CHECK(view({"--scene", scene_path, "--mesh", mesh}).exit_code == 2);

  // A file that does not exist fails cleanly (exit 1) once the window and device are up, as
  // does a container that is not one.
  const Run missing = view({"--frames", "1", "--ddc", ddc, "--mesh", slashes(dir / "missing.glb")});
  CHECK(missing.exit_code == 1);
  CHECK(missing.output.find("mesh") != std::string::npos);
  const std::string not_a_container = slashes(dir / "broken.clusters");
  {
    std::ofstream(not_a_container, std::ios::binary) << "not a cluster file at all";
  }
  const Run broken = view({"--frames", "1", "--ddc", ddc, "--mesh", not_a_container});
  CHECK(broken.exit_code == 1);
}

// Three regressions the Khronos morph samples found, end to end through the app, because each one
// lived in a different module and only the whole path showed them:
//
//   1. A single morphed glTF did not load — `load_scene` left the one part's channel run at zero
//      and the GPU scene sized the deformed-vertex pool for no vertices (systems/renderer).
//   2. The asset's own default weights were ignored unless `--morph-animate` was given, so a mesh
//      authored half-morphed (MorphPrimitivesTest) drew unmorphed.
//   3. `--morph-animate` on a mesh with no skin played nothing: the clip library refused a file
//      with no skin and skipped a weights-only animation (systems/animation), and engine-view only
//      loaded clips for `--animate`, which refuses a mesh with no skin.
TEST_CASE("engine-view: a morph-only glTF draws at its default weights and plays its weight clip") {
  const test::TempDir tmp("engine_view_morph");
  const std::filesystem::path dir = tmp.native();
  const std::string mesh = slashes(dir / "box.glb");
  const std::string ddc = slashes(dir / "ddc");
  REQUIRE(write_morph_cube_glb(mesh));
  const std::vector<std::string> common = {"--width", "240",        "--height", "180", "--frames",
                                           "6",       "--no-vsync", "--orbit",  "6",   "--ddc",
                                           ddc,       "--mesh",     mesh};
  auto with = [&](std::vector<std::string> extra) {
    std::vector<std::string> args = common;
    args.insert(args.end(), extra.begin(), extra.end());
    return args;
  };

  const std::string defaults = slashes(dir / "defaults.png");
  const Run at_default = view(with({"--capture", defaults}));
  if (at_default.exit_code == 3) {
    MESSAGE("engine-view unavailable here (exit 3), skipping the morph case");
    return;
  }
  REQUIRE_MESSAGE(at_default.exit_code == 0, at_default.output);  // (1): it loads at all
  Summary summary;
  REQUIRE(parse_summary(at_default, summary));
  CHECK(summary.number("morph_channels") == 1);
  CHECK(summary.number("morph_cached_instances") == 1);

  // (2): no flag draws the asset's 0.5, which is the picture `--morph push=0.5` draws and not the
  // one `--morph push=0` draws.
  const std::string half = slashes(dir / "half.png");
  const std::string none = slashes(dir / "none.png");
  REQUIRE(view(with({"--morph", "push=0.5", "--capture", half})).exit_code == 0);
  REQUIRE(view(with({"--morph", "push=0", "--capture", none})).exit_code == 0);
  CHECK(file_text(defaults) == file_text(half));
  CHECK(file_text(defaults) != file_text(none));
  // Zero (above) and a negative weight are weights: glTF allows both, and `--morph` refused them
  // as "not a number" until this case existed. A word is still refused.
  const std::string inward = slashes(dir / "inward.png");
  REQUIRE(view(with({"--morph", "push=-0.5", "--capture", inward})).exit_code == 0);
  CHECK(file_text(inward) != file_text(none));
  CHECK(view(with({"--morph", "push=lots"})).exit_code != 0);

  // (3): the weight clip plays with no skin anywhere. Two frame counts are two weights, so two
  // pictures; the same frame count twice is the same picture, because the pose weights are
  // sampled on the frame counter and not on a clock.
  const std::string early = slashes(dir / "early.png");
  const Run animated = view(with({"--morph-animate", "--capture", early}));
  if (animated.exit_code == 2) {
    // A build without the animation capability refuses the flag and says which switch.
    CHECK(animated.output.find("animation capability") != std::string::npos);
    return;
  }
  REQUIRE_MESSAGE(animated.exit_code == 0, animated.output);
  Summary animated_summary;
  REQUIRE(parse_summary(animated, animated_summary));
  CHECK(animated_summary.text("morph_clip") == "box/pulse");
  const std::string again = slashes(dir / "again.png");
  REQUIRE(view(with({"--morph-animate", "pulse", "--capture", again})).exit_code == 0);
  CHECK(file_text(early) == file_text(again));
  std::vector<std::string> later_args = with({"--morph-animate", "--capture"});
  const std::string later = slashes(dir / "later.png");
  later_args.push_back(later);
  later_args[5] = "40";  // --frames 40: two thirds of the way through the clip, not a tenth
  REQUIRE(view(later_args).exit_code == 0);
  CHECK(file_text(early) != file_text(later));
  // A clip the file does not have is an error, not a silent fall back to the first one.
  CHECK(view(with({"--morph-animate", "nope"})).exit_code != 0);
}

TEST_CASE("engine-view: --animate plays a skinned glTF, deterministically") {
  const test::TempDir tmp("engine_view_animate");
  const std::filesystem::path dir = tmp.native();
  const std::string mesh = slashes(dir / "bar.glb");
  const std::string cube = slashes(dir / "cube.glb");
  const std::string ddc = slashes(dir / "ddc");
  REQUIRE(write_skinned_glb(mesh));
  REQUIRE(write_cube_glb(cube));
  const std::vector<std::string> common = {"--width",  "320",   "--height",   "240",
                                           "--frames", "8",     "--no-vsync", "--orbit",
                                           "20",       "--ddc", ddc};
  auto with = [&](std::vector<std::string> extra) {
    std::vector<std::string> args = common;
    args.insert(args.end(), extra.begin(), extra.end());
    return args;
  };

  // The flag needs a mesh whatever the build: the heightfield has no skin, and saying so is a
  // usage error rather than a picture of a character standing still.
  CHECK(view({"--animate"}).exit_code == 2);
  CHECK(view({"--anim-speed"}).exit_code == 2);
  CHECK(view({"--anim-speed", "nonsense", "--mesh", mesh}).exit_code == 2);

  const std::string first = slashes(dir / "anim_a.png");
  const Run run = view(with({"--mesh", mesh, "--animate", "--capture", first}));
  if (run.exit_code == 2) {
    // A build without the animation capability (ENGINE_WITH_ANIMATION=OFF, ENGINE_WITH_ECS=OFF,
    // or a minimal preset) refuses the flag and says which switch. That is the removal proof, and
    // it is checked here rather than assumed.
    MESSAGE("--animate refused, which is what a build without the capability does: "
            << run.output.substr(0, 200));
    CHECK(run.output.find("animation capability") != std::string::npos);
    return;
  }
  if (run.exit_code == 3) {
    MESSAGE("engine-view unavailable here (exit 3), skipping --animate");
    return;
  }
  REQUIRE_MESSAGE(run.exit_code == 0, run.output);
  Summary summary;
  REQUIRE(parse_summary(run, summary));
  CHECK(summary.number("skinned_instances") == 1);
  CHECK(summary.number("joints") == 2);
  CHECK(summary.text("clip") == "bar/bend");
  REQUIRE(view_test::is_number(summary.value.find("deform_pool_bytes")));
  REQUIRE(view_test::is_number(summary.value.find("visible_pairs_last")));
  CHECK(summary.number("deform_pool_bytes") > 0);
  CHECK(summary.number("visible_pairs_last") > 0);

  // The same run again is the same picture: `SimWorld::step` reads no clock, so `--frames N`
  // advances the world exactly N steps whatever the machine was doing between them.
  const std::string again = slashes(dir / "anim_b.png");
  const Run repeat = view(with({"--mesh", mesh, "--animate", "--capture", again}));
  REQUIRE_MESSAGE(repeat.exit_code == 0, repeat.output);
  std::ifstream a(first, std::ios::binary);
  std::ifstream b(again, std::ios::binary);
  const std::string bytes_a((std::istreambuf_iterator<char>(a)), std::istreambuf_iterator<char>());
  const std::string bytes_b((std::istreambuf_iterator<char>(b)), std::istreambuf_iterator<char>());
  CHECK(bytes_a.size() > 8);
  CHECK(bytes_a == bytes_b);

  // A different phase is a different picture, which is what says the playhead reaches the pool.
  const std::string fast = slashes(dir / "anim_fast.png");
  const Run sped =
      view(with({"--mesh", mesh, "--animate", "--anim-speed", "4", "--capture", fast}));
  REQUIRE_MESSAGE(sped.exit_code == 0, sped.output);
  std::ifstream c(fast, std::ios::binary);
  const std::string bytes_c((std::istreambuf_iterator<char>(c)), std::istreambuf_iterator<char>());
  CHECK(bytes_c != bytes_a);

  // A crowd: every copy is skinned, every copy has a pool block and a run of the matrix span.
  const Run crowd = view(with({"--mesh", mesh, "--animate", "--grid-instances", "3"}));
  REQUIRE_MESSAGE(crowd.exit_code == 0, crowd.output);
  Summary crowd_summary;
  REQUIRE(parse_summary(crowd, crowd_summary));
  CHECK(crowd_summary.number("skinned_instances") == 9);
  CHECK(crowd_summary.number("joints") == 18);  // nine instances of a two-joint rig, one arena

  // A scene file says it per instance: the block is optional, so an instance without one stays
  // rigid and gets no pool block at all. The renderer carries the block and never reads it — only
  // this app resolves the clip name — which is why it can live in a scene file without the
  // renderer knowing what a clip is.
  const std::string scene_path = slashes(dir / "scene.json");
  {
    std::ofstream out(scene_path);
    out << "{\"meshes\":[{\"path\":\"" << mesh << "\"}],\"instances\":["
        << "{\"mesh\":0,\"translation\":[0,0,0],\"animation\":{\"clip\":\"bend\",\"speed\":1}},"
        << "{\"mesh\":0,\"translation\":[3,0,0],\"animation\":{\"phase\":0.25}},"
        << "{\"mesh\":0,\"translation\":[-3,0,0]}]}";
  }
  const Run scene = view(with({"--scene", scene_path}));
  REQUIRE_MESSAGE(scene.exit_code == 0, scene.output);
  Summary scene_summary;
  REQUIRE(parse_summary(scene, scene_summary));
  CHECK(scene_summary.number("instances") == 3);
  CHECK(scene_summary.number("skinned_instances") == 2);
  CHECK(scene_summary.number("joints") == 4);

  // A clip the file does not have is named as an error rather than quietly playing another one,
  // and a mesh with no skin cannot be animated at all.
  CHECK(view(with({"--mesh", mesh, "--animate", "sprint"})).exit_code == 1);
  CHECK(view(with({"--mesh", cube, "--animate"})).exit_code == 1);

  // ---- the camera-driven tiers ----------------------------------------------------------------
  //
  // `--anim-lod` is on by default, so the run at the top of this case already went through
  // `sim::TierAssignment` — and it is still byte-identical to its repeat, which is the property
  // that matters most: the tier is a function of the camera and the camera is a function of the
  // frame index, so a capture stays reproducible with the LOD driving it.
  CHECK(view({"--anim-lod"}).exit_code == 2);
  CHECK(view(with({"--mesh", mesh, "--animate", "--anim-lod", "sometimes"})).exit_code == 2);
  CHECK(view(with({"--mesh", mesh, "--animate", "--anim-lod-scale", "-1"})).exit_code == 2);

  // The histogram is in the summary, it sums to the animated population, and the scale moves it:
  // a huge scale puts everything in the finest band, a tiny one in the coarsest. The bar's own
  // scale makes the default land somewhere between, which is why the two ends are what is checked.
  const Run fine = view(with({"--mesh", mesh, "--animate", "--grid-instances", "3", "--anim-lod",
                              "on", "--anim-lod-scale", "100000"}));
  REQUIRE_MESSAGE(fine.exit_code == 0, fine.output);
  MESSAGE("summary at scale 100000: " << fine.output.substr(0, 40) << " ...");
  CHECK(fine.output.find("\"tiers\":[9,0,0,0]") != std::string::npos);

  const Run coarse = view(with({"--mesh", mesh, "--animate", "--grid-instances", "3", "--anim-lod",
                                "on", "--anim-lod-scale", "0.0001"}));
  REQUIRE_MESSAGE(coarse.exit_code == 0, coarse.output);
  CHECK(coarse.output.find("\"tiers\":[0,0,0,9]") != std::string::npos);
  CHECK(coarse.output.find("\"demotions\":9") != std::string::npos);

  // `--anim-lod off` is what every build before this one did: everything at LOD0, and no tier
  // assignment at all. It is kept as a flag rather than removed because it is the baseline every
  // measurement of the policy is against.
  const Run flat =
      view(with({"--mesh", mesh, "--animate", "--grid-instances", "3", "--anim-lod", "off"}));
  REQUIRE_MESSAGE(flat.exit_code == 0, flat.output);
  CHECK(flat.output.find("\"on\":false") != std::string::npos);
  CHECK(flat.output.find("\"tiers\":[9,0,0,0]") != std::string::npos);

  // A capture with the LOD on, twice: the same bytes. A tier decided from the frame's own camera
  // is deterministic; one decided from what the last frame drew would not be.
  const std::string lod_a = slashes(dir / "anim_lod_a.png");
  const std::string lod_b = slashes(dir / "anim_lod_b.png");
  const std::vector<std::string> lod_args{"--mesh", mesh,         "--animate", "--grid-instances",
                                          "3",      "--anim-lod", "on",        "--anim-lod-scale",
                                          "0.5"};
  auto lod_run = [&](const std::string& out) {
    std::vector<std::string> args = lod_args;
    args.push_back("--capture");
    args.push_back(out);
    return view(with(args));
  };
  REQUIRE_MESSAGE(lod_run(lod_a).exit_code == 0, "the first LOD capture failed");
  REQUIRE_MESSAGE(lod_run(lod_b).exit_code == 0, "the second LOD capture failed");
  std::ifstream la(lod_a, std::ios::binary);
  std::ifstream lb(lod_b, std::ios::binary);
  const std::string lod_bytes_a((std::istreambuf_iterator<char>(la)),
                                std::istreambuf_iterator<char>());
  const std::string lod_bytes_b((std::istreambuf_iterator<char>(lb)),
                                std::istreambuf_iterator<char>());
  CHECK(lod_bytes_a.size() > 8);
  CHECK(lod_bytes_a == lod_bytes_b);
}

// ---- animation in a mixed scene, and on the simulation clock (roadmap S87) --------------------
//
// The test game's scene: rigid meshes first, a skinned character after them, a generated palm and
// generated water beside it. Before S87 every piece of that failed somewhere: the clip loader read
// `instances[0]` to decide whether the scene animated, opened every mesh as glTF (and failed on the
// palm's `.flora.json`, the water's `.glb` and any rigid shoreline), the scene merge kept no skin
// stream behind a rigid first mesh, and the offscreen path ran no clips at all.

namespace {

[[maybe_unused]] std::string content_file(const char* relative) {
  return test::data_path(std::string(ENGINE_SOURCE_DIR "/") + relative, relative);
}

// The animation block of a summary: `animation` in an offscreen one (FlythroughSummary), `anim` in
// a window's line.
[[maybe_unused]] const JsonValue* animation_block(const Summary& summary) {
  const JsonValue* block = summary.value.find("animation");
  if (block == nullptr || !block->is_object()) block = summary.value.find("anim");
  return block != nullptr && block->is_object() ? block : nullptr;
}

[[maybe_unused]] std::string block_text(const JsonValue* block, const char* key) {
  const JsonValue* found = block != nullptr ? block->find(key) : nullptr;
  return found != nullptr ? std::string(found->as_string()) : std::string();
}

[[maybe_unused]] u64 block_number(const JsonValue* block, const char* key) {
  u64 out = ~u64{0};
  const JsonValue* found = block != nullptr ? block->find(key) : nullptr;
  if (found != nullptr) (void)found->get_u64(out);
  return out;
}

// A rigid cube first, the skinned bar second (with or without its block), a palm when this build
// has the flora generator, and a pool of water when it has the water capability.
void write_mixed_scene(const std::string& path, const std::string& cube, const std::string& bar,
                       const std::string& block0, const std::string& block1,
                       const std::string& block2) {
  std::ofstream out(path);
  out << "{\"meshes\":[{\"path\":\"" << cube << "\"},{\"path\":\"" << bar << "\"}";
#if ENGINE_VIEW_TESTS_FLORA
  out << ",{\"path\":\"" << content_file("content/flora/date-palm-tall.flora.json") << "\"}";
#endif
  out << "],\"instances\":[{\"mesh\":0,\"translation\":[-2,0,0]" << block0 << "},"
      << "{\"mesh\":1,\"translation\":[0,0,0]" << block1 << "}";
#if ENGINE_VIEW_TESTS_FLORA
  out << ",{\"mesh\":2,\"translation\":[3,0,0],\"scale\":[0.3,0.3,0.3]" << block2 << "}";
#else
  (void)block2;
#endif
  out << "]";
#if ENGINE_VIEW_WATER
  out << ",\"water\":[{\"name\":\"pool\",\"level_m\":0.05,"
      << "\"shape\":{\"circle\":{\"center\":[0,0,0],\"radius_m\":4}}}]";
#endif
  out << "}";
}

}  // namespace

TEST_CASE(
    "engine-view: a mixed scene animates its skinned instance offscreen, on the frame clock") {
  const test::TempDir tmp("engine_view_mixed_anim");
  const std::filesystem::path dir = tmp.native();
  const std::string cube = slashes(dir / "cube.glb");
  const std::string bar = slashes(dir / "bar.glb");
  const std::string ddc = slashes(dir / "ddc");
  REQUIRE(write_cube_glb(cube));
  REQUIRE(write_skinned_glb(bar));
  const std::string posed = slashes(dir / "posed.json");
  const std::string rest = slashes(dir / "rest.json");
  write_mixed_scene(posed, cube, bar, "", ",\"animation\":{\"clip\":\"bend\"}", "");
  write_mixed_scene(rest, cube, bar, "", "", "");
  // The finest band for everything, so the bar is skinned at every distance the orbit takes it to:
  // what is checked here is that it animates at all, not where the tiers fall.
  auto run = [&](const std::string& scene, const char* frames, const std::string& capture) {
    std::vector<std::string> args = {"--scene", scene,     "--offscreen", "--frames",
                                     frames,    "--width", "320",         "--height",
                                     "240",     "--ddc",   ddc,           "--anim-lod-scale",
                                     "100000"};
    if (!capture.empty()) {
      args.push_back("--capture");
      args.push_back(capture);
    }
    return view(args);
  };
  const std::string posed_png = slashes(dir / "posed.png");
  const Run a = run(posed, "30", posed_png);
  if (a.exit_code == 3) {
    MESSAGE("engine-view unavailable here (exit 3), skipping");
    return;
  }
  REQUIRE_MESSAGE(a.exit_code == 0, a.output);
#if ENGINE_VIEW_ANIMATION
  Summary sa;
  REQUIRE(parse_summary(a, sa));
  const JsonValue* anim = animation_block(sa);
  REQUIRE_MESSAGE(anim != nullptr, a.output.substr(0, 400));
  CHECK(block_number(anim, "instances") == 1);
  CHECK(block_text(anim, "clock") == "frames");
  CHECK(block_number(anim, "steps") == 30);
  const JsonValue* animated = anim->find("animated");
  REQUIRE(animated != nullptr);
  REQUIRE(animated->size() == 1);
  const JsonValue& bar_entry = (*animated)[0];
  CHECK(block_number(&bar_entry, "instance") == 1);  // the second instance; the first is rigid
  CHECK(block_text(&bar_entry, "clip") == "bar/bend");
  CHECK(block_number(&bar_entry, "tier") == 0);
  const std::string pose_30 = block_text(&bar_entry, "pose_hash");
  CHECK(pose_30.size() == 16);

  // The same run is the same hashes, and fewer frames are fewer steps and another pose: the world
  // steps once a frame offscreen as it does in a window.
  const Run again = run(posed, "30", "");
  REQUIRE_MESSAGE(again.exit_code == 0, again.output);
  Summary s_again;
  REQUIRE(parse_summary(again, s_again));
  REQUIRE_FALSE(block_text(anim, "hash").empty());
  CHECK(block_text(animation_block(s_again), "hash") == block_text(anim, "hash"));
  const Run early = run(posed, "5", "");
  REQUIRE_MESSAGE(early.exit_code == 0, early.output);
  Summary s_early;
  REQUIRE(parse_summary(early, s_early));
  const JsonValue* early_anim = animation_block(s_early);
  REQUIRE(early_anim != nullptr);
  CHECK(block_number(early_anim, "steps") == 5);
  const JsonValue* early_list = early_anim->find("animated");
  REQUIRE(early_list != nullptr);
  REQUIRE(early_list->size() == 1);
  CHECK(block_text(&(*early_list)[0], "pose_hash") != pose_30);
  CHECK(block_text(&(*early_list)[0], "playhead_hash") != block_text(&bar_entry, "playhead_hash"));

  // **Posed, not at rest**: the same scene with no block draws the bar in its bind pose, rigid,
  // and the two pictures differ.
  const std::string rest_png = slashes(dir / "rest.png");
  const Run b = run(rest, "30", rest_png);
  REQUIRE_MESSAGE(b.exit_code == 0, b.output);
  Summary sb;
  REQUIRE(parse_summary(b, sb));
  CHECK(animation_block(sb) == nullptr);  // nothing animates: no block in the summary
  CHECK(read_bytes(posed_png) != read_bytes(rest_png));
#endif
}

TEST_CASE("engine-view: an animation block on a mesh with no skin is refused by name") {
#if ENGINE_VIEW_ANIMATION
  const test::TempDir tmp("engine_view_anim_refusal");
  const std::filesystem::path dir = tmp.native();
  const std::string cube = slashes(dir / "cube.glb");
  const std::string bar = slashes(dir / "bar.glb");
  REQUIRE(write_cube_glb(cube));
  REQUIRE(write_skinned_glb(bar));
  const std::string ddc = slashes(dir / "ddc");
  auto run = [&](const std::string& scene) {
    return view({"--scene", scene, "--offscreen", "--frames", "2", "--width", "64", "--height",
                 "64", "--ddc", ddc});
  };
  // On the rigid cube: a sentence naming the instance and the mesh.
  const std::string on_cube = slashes(dir / "on_cube.json");
  write_mixed_scene(on_cube, cube, bar, ",\"animation\":{\"clip\":\"bend\"}", "", "");
  const Run cube_run = run(on_cube);
  if (cube_run.exit_code == 3) return;
  CHECK(cube_run.exit_code == 1);
  CHECK_MESSAGE(cube_run.output.find("instance 0 has an \"animation\" block") != std::string::npos,
                cube_run.output);
  CHECK(cube_run.output.find("cube.glb") != std::string::npos);
  CHECK(cube_run.output.find("no skin") != std::string::npos);
#if ENGINE_VIEW_TESTS_FLORA
  // On the generated palm: it is never opened as a clip source, and the sentence says why.
  const std::string on_palm = slashes(dir / "on_palm.json");
  write_mixed_scene(on_palm, cube, bar, "", "", ",\"animation\":{}");
  const Run palm_run = run(on_palm);
  CHECK(palm_run.exit_code == 1);
  CHECK_MESSAGE(palm_run.output.find("instance 2 has an \"animation\" block") != std::string::npos,
                palm_run.output);
  CHECK(palm_run.output.find("made by a mesh generator") != std::string::npos);
#endif
  // A clip the character does not have is named, with the instance.
  const std::string no_clip = slashes(dir / "no_clip.json");
  write_mixed_scene(no_clip, cube, bar, "", ",\"animation\":{\"clip\":\"sprint\"}", "");
  const Run clip_run = run(no_clip);
  CHECK(clip_run.exit_code == 1);
  CHECK(clip_run.output.find("instance 1: no clip named 'sprint'") != std::string::npos);
#endif
}

// **Ticks, not frames.** The fixture's session injected into a window (on this test's own desktop;
// view_process.h) lands its 480 ticks on whatever frames the window happened to draw; the replay
// of its recording offscreen lands them four to a frame. The world steps on the tick in both —
// 480 ticks at 240 Hz are 120 steps of 1/60 s — so the two end on the same clip, playhead and pose
// hashes for every animated instance, which is what a game's test of its characters pins.
TEST_CASE("engine-view: an offscreen replay animates exactly as the window it was recorded in") {
#if ENGINE_VIEW_ANIMATION
  const std::string log = content_file("content/input-logs/sessions/fly-synthetic.jsonl");
  if (!test::path_exists(log)) {
    MESSAGE("the session fixture is not in this bundle");
    return;
  }
  const test::TempDir tmp("engine_view_anim_replay");
  const std::filesystem::path dir = tmp.native();
  const std::string cube = slashes(dir / "cube.glb");
  const std::string bar = slashes(dir / "bar.glb");
  REQUIRE(write_cube_glb(cube));
  REQUIRE(write_skinned_glb(bar));
  const std::string scene = slashes(dir / "scene.json");
  write_mixed_scene(scene, cube, bar, "", ",\"animation\":{\"clip\":\"bend\",\"speed\":1.5}", "");
  const std::string ddc = slashes(dir / "ddc");
  const std::string recorded = slashes(dir / "recorded.jsonl");
  // The tiers are decided from each tick's camera in both runs; the finest band keeps them where
  // the window manager's idea of the client area could not move them (a frustum of another aspect
  // is another decision), so this checks the clock and only the clock.
  const Run live = view({"--interactive", "--inject-input", log, "--record-input", recorded,
                         "--scene", scene, "--width", "256", "--height", "160", "--no-vsync",
                         "--ddc", ddc, "--anim-lod-scale", "100000"});
  if (live.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << live.output.substr(0, 300));
    return;
  }
  REQUIRE_MESSAGE(live.exit_code == 0, live.output);
  Summary live_summary;
  REQUIRE_MESSAGE(parse_summary(live, live_summary), live.output);
  const JsonValue* live_anim = animation_block(live_summary);
  REQUIRE_MESSAGE(live_anim != nullptr, live.output.substr(0, 600));
  CHECK(block_text(live_anim, "clock") == "ticks");
  CHECK(block_number(live_anim, "clock_hz") == 240);
  CHECK(block_number(live_anim, "clock_ticks") == 480);
  CHECK(block_number(live_anim, "steps") == 120);

  const Run replay = view({"--replay-input", recorded, "--offscreen", "--scene", scene, "--width",
                           "256", "--height", "160", "--ddc", ddc, "--anim-lod-scale", "100000"});
  REQUIRE_MESSAGE(replay.exit_code == 0, replay.output);
  Summary replay_summary;
  REQUIRE_MESSAGE(parse_summary(replay, replay_summary), replay.output);
  const JsonValue* replay_anim = animation_block(replay_summary);
  REQUIRE_MESSAGE(replay_anim != nullptr, replay.output.substr(0, 600));
  CHECK(block_text(replay_anim, "clock") == "ticks");
  CHECK(block_number(replay_anim, "steps") == 120);
  // Every instance's three hashes, and the hash over them all.
  const JsonValue* live_list = live_anim->find("animated");
  const JsonValue* replay_list = replay_anim->find("animated");
  REQUIRE(live_list != nullptr);
  REQUIRE(replay_list != nullptr);
  CHECK(live_list->size() == 1);
  CHECK(write_json(*replay_list) == write_json(*live_list));
  REQUIRE_FALSE(block_text(live_anim, "hash").empty());
  CHECK(block_text(replay_anim, "hash") == block_text(live_anim, "hash"));
  MESSAGE("window and replay: " << block_text(live_anim, "hash") << " "
                                << block_text(replay_anim, "hash"));
#endif
}

TEST_CASE("engine-view: two ivy vines sway in wind and are rigid in calm without warnings") {
#if ENGINE_VIEW_TESTS_COVER
  const test::TempDir tmp("ivy_motion");
  REQUIRE(tmp.ok());
  const std::string host = tmp.file("host.glb");
  REQUIRE(write_cube_glb(host));
  const std::string camera = tmp.file("camera.json");
  {
    std::ofstream out(camera);
    out << R"({"fps":60,"keys":[{"time":0,"position":[0,0.5,3],"target":[0,0.3,0]},)"
           R"({"time":1,"position":[0,0.5,3],"target":[0,0.3,0]}]})";
  }
  for (u32 variant = 0; variant < 2; ++variant) {
    CAPTURE(variant);
    const std::string recipe = tmp.file("ivy-" + n(variant) + ".vine.json");
    {
      std::ofstream out(recipe);
      // A smooth host leaves free, weighted tips. The species and contract are the cover solver's.
      out << R"({"species":"ivy","host":"host.glb","site":{"ground_y_m":-1},"vine":{)"
          << R"("seed":)" << (variant == 0 ? 3 : 7)
          << R"(,"seeds":4,"anchors":[[0,0.5,0.5]],"hold_roughness":1,)"
             R"("max_length_m":2,"max_free_m":1,"leaf_length_m":0.1,"stem_radius_m":0.008}})";
    }
    auto shot = [&](const std::string& label, const char* tunable, image::Image& pixels) {
      const std::string capture = tmp.file(n(variant) + label + ".png");
      const Run run = view({"--offscreen",   "--mesh",      recipe,  "--camera-path",
                            camera,          "--width",     "320",   "--height",
                            "320",           "--frames",    "2",     "--lod",
                            ".01",           "--raster",    "hw",    "--shadows",
                            "off",           "--time-rate", "0",     "--ddc",
                            tmp.file("ddc"), "--tunable",   tunable, "--capture",
                            capture});
      if (run.exit_code == 3) {
        MESSAGE("ivy capture unavailable: " << run.output);
        return false;
      }
      REQUIRE_MESSAGE(run.exit_code == 0, run.output);
      CHECK(run.output.find("drawn rigid") == std::string::npos);
      std::string error;
      REQUIRE_MESSAGE(image::read_image(capture, pixels, 4, &error) == io::Status::Ok, error);
      return true;
    };
    image::Image rigid, calm, wind;
    if (!shot("rigid", "renderer.flora.motion=false", rigid)) return;
    REQUIRE(shot("calm", "renderer.flora.motion=true,renderer.flora.wind_strength=0", calm));
    REQUIRE(shot("wind", "renderer.flora.motion=true,renderer.flora.wind_strength=2", wind));
    REQUIRE(rigid.pixels.size() == calm.pixels.size());
    REQUIRE(wind.pixels.size() == calm.pixels.size());
    u32 calm_changed = 0, wind_changed = 0, worst = 0;
    for (u32 p = 0; p < calm.pixels.size(); p += 4) {
      bool off = false, moved = false;
      for (u32 c = 0; c < 4; ++c) {
        const u32 a = calm.pixels[p + c], b = rigid.pixels[p + c];
        const u32 d = a > b ? a - b : b - a;
        worst = std::max(worst, d);
        off |= d != 0;
        moved |= calm.pixels[p + c] != wind.pixels[p + c];
      }
      calm_changed += off ? 1u : 0u;
      wind_changed += moved ? 1u : 0u;
    }
    MESSAGE("ivy " << variant << ": calm " << calm_changed << " pixels, worst " << worst
                   << "/255; wind " << wind_changed << " of 102400 pixels changed");
    CHECK(calm_changed <= 4);
    CHECK(worst <= 1);
    CHECK(wind_changed > 10);
  }
#else
  MESSAGE("cover capability is off; no ivy generator in this build");
#endif
}
