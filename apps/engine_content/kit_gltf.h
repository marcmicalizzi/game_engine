#pragma once

// What the written kits share (static_kit_commands.cpp, town_kit_commands.cpp): a small vector, an
// integer-hash noise, a picture, a mesh of material parts, and the writer that puts one down as
// plain glTF 2.0 (`.gltf` + `.bin`, PNGs beside it by name) with nothing a generator adds.
//
// **The same bytes everywhere.** Products, sums, `floor` and correctly rounded square roots, in
// doubles, narrowed once: no C library call whose answer a toolchain chooses. A kit that keeps to
// these is the same files on every machine, as the content build's own output is.

#include <core/base/types.h>

#include <cmath>
#include <string>
#include <vector>

namespace engine::content::kit {

struct V3 {
  f64 x = 0.0;
  f64 y = 0.0;
  f64 z = 0.0;
};

inline V3 operator+(V3 a, V3 b) { return V3{a.x + b.x, a.y + b.y, a.z + b.z}; }
inline V3 operator-(V3 a, V3 b) { return V3{a.x - b.x, a.y - b.y, a.z - b.z}; }
inline V3 operator*(V3 a, f64 s) { return V3{a.x * s, a.y * s, a.z * s}; }
inline f64 dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V3 cross(V3 a, V3 b) {
  return V3{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
inline V3 unit(V3 a) {
  const f64 len = std::sqrt(dot(a, a));
  return len > 0.0 ? a * (1.0 / len) : V3{0.0, 1.0, 0.0};
}

// The mix is lowbias32's (Chris Wellons, hash-prospector, The Unlicense): the credit is at
// `hex_hash` in domain/gfx/shaders/hex_lattice.slang.
// engine-credit: hash-prospector
inline u32 hash3(u32 x, u32 y, u32 seed) {
  u32 h = x * 0x8da6b343u ^ y * 0xd8163841u ^ seed * 0xcb1ab31fu;
  h ^= h >> 16;
  h *= 0x7feb352du;
  h ^= h >> 15;
  h *= 0x846ca68bu;
  h ^= h >> 16;
  return h;
}

inline f64 unit_hash(u32 x, u32 y, u32 seed) {
  return static_cast<f64>(hash3(x, y, seed) >> 8) * (1.0 / 16777216.0);
}

inline f64 smooth(f64 t) { return t * t * (3.0 - 2.0 * t); }
inline f64 clamp01(f64 v) { return v < 0.0 ? 0.0 : (v > 1.0 ? 1.0 : v); }

// Value noise of period `period` lattice cells over [0, 1), so a texture tiles.
f64 noise2(f64 u, f64 v, u32 period, u32 seed);

struct Image {
  u32 width = 0;
  u32 height = 0;
  std::vector<u8> rgba;
  void resize(u32 w, u32 h);
  void put(u32 x, u32 y, f64 r, f64 g, f64 b, f64 a);  // each in [0, 1], rounded to 8 bits
};

struct Primitive {
  std::vector<f32> positions;  // xyz
  std::vector<f32> normals;    // xyz
  std::vector<f32> uvs;        // uv
  std::vector<u32> indices;
  u32 material = 0;

  u32 vertex(V3 p, V3 n, f64 u, f64 v);
  V3 at(u32 i) const;
  void triangle(u32 a, u32 b, u32 c);
  // Two triangles a b c, a c d, wound counter-clockwise seen from the side `facing` points to.
  void quad(u32 a, u32 b, u32 c, u32 d, V3 facing);
  u32 triangles() const { return static_cast<u32>(indices.size() / 3); }
};

struct Material {
  std::string name;
  std::string image;    // PNG beside the file; empty: the factor alone
  std::string normal;   // the same, a tangent-space normal picture
  std::string surface;  // the same, occlusion, roughness and metalness in red, green and blue
  f64 color[4] = {1.0, 1.0, 1.0, 1.0};
  f64 roughness = 0.9;
  bool masked = false;
  bool clamp = false;  // a card: its UVs are [0, 1] and must not wrap
};

struct Mesh {
  std::vector<Primitive> primitives;
  std::vector<Material> materials;
  u32 triangles() const;
};

// `<dir>/<stem>.gltf` and `<dir>/<stem>.bin`, a glTF primitive a part, `command` in the asset's
// generator field. `hash`, when given, is folded over both files' bytes (`hash_bytes`, seeded by
// what it holds), so a kit written in one order has one number.
bool write_mesh(const std::string& dir, const std::string& stem, const char* command,
                const Mesh& mesh, std::string& error, u64* hash = nullptr);

bool write_image(const std::string& dir, const char* name, const Image& picture,
                 std::string& error);

}  // namespace engine::content::kit
