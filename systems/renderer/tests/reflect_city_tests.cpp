// A city's reflections along a walk (roadmap R264; docs/experiments/reflection-reach.md, "A city of
// real facades"; the Toronto proof of concept's gap G-T71: "the reflected buildings keep loading in
// and changing as the walker approaches"). R257's fixture is boxes of one cluster and its city five
// flat meshes placed 2,025 times; this one is a street of **unique** buildings with relief — every
// building its own mesh, its facades bays of windows set back in reveals with a mullion, the glass
// a material of its own as an exporter writes a part — so a coarse level keeps clusters at a
// distance, the resident cluster cache holds a cluster per building and not per mesh shape, and
// what a frame wants of the cache and the chain grows as a walker approaches, as on Toronto's
// streets. A glass front closes the street; the walk goes towards it and round a pool in a square
// beside the street.
//
// What is counted: the chain's and the cache's words frame by frame along the walk, drawn in flight
// as a window draws them (both of the walk's log lines, "the cluster structure cache had no room
// for a frame's misses" and "the ray tracing chain dropped instances' structures", with their
// counts), and, at each stop, the front's mirror rays against the whole scene on the CPU — every
// building is a box its mesh fills (the reveals are pockets inside it), so a ray that enters a box
// meets the building — as reflect_reach_tests.cpp counts the fixture's.
//
// Two cities, one code: the **standing** one every suite runs (nine buildings on the reflected side
// of the street, coarse bays, six stops eight frames apart, no walk round the pool: about two
// minutes in msvc-debug), which holds the case's three properties by counts; and, with
// ENGINE_REFLECT_CITY_FULL set, the **full** one the page's tables were measured on (59 buildings,
// 680,902 triangles, 40 stops and the pool: about 13 minutes in msvc-debug), for a measurement by
// hand.
#include "test_device.h"

#include <domain/gfx/device.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/rt_capacity.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>

using namespace engine;
using namespace engine::renderer;

namespace {

constexpr u32 k_width = 480;
constexpr u32 k_height = 270;
constexpr f64 k_pi = 3.14159265358979323846;
constexpr f64 k_morning_s = 10.0 * 3600.0;
constexpr f64 k_fov_y = 60.0 * k_pi / 180.0;
constexpr f64 k_pitch_deg = 10.0;
// A quarter of the default threshold at 480 x 270 is the cut 3840 x 2160 draws at about two pixels
// (the threshold is in pixels; 4K is eight times as wide): finer than the default, so the frame's
// clusters are nearer what a 4K walk asks of the cache and the chain.
constexpr f32 k_lod_px = 0.25f;

struct V3 {
  f64 x, y, z;
};
V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
V3 operator*(V3 a, f64 k) { return {a.x * k, a.y * k, a.z * k}; }
f64 dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
V3 cross(V3 a, V3 b) {
  return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
V3 normalized(V3 a) { return a * (1.0 / std::sqrt(dot(a, a))); }

struct Box {
  f64 c[3];
  f64 s[3];
};

f64 hit_box(const Box& b, V3 o, V3 d) {
  const f64 origin[3] = {o.x, o.y, o.z};
  const f64 dir[3] = {d.x, d.y, d.z};
  f64 t0 = 0.0;
  f64 t1 = 1e30;
  for (u32 a = 0; a < 3; ++a) {
    const f64 lo = b.c[a] - 0.5 * b.s[a];
    const f64 hi = b.c[a] + 0.5 * b.s[a];
    if (std::fabs(dir[a]) < 1e-300) {
      if (origin[a] < lo || origin[a] > hi) return -1.0;
      continue;
    }
    f64 ta = (lo - origin[a]) / dir[a];
    f64 tb = (hi - origin[a]) / dir[a];
    if (ta > tb) {
      const f64 t = ta;
      ta = tb;
      tb = t;
    }
    if (ta > t0) t0 = ta;
    if (tb < t1) t1 = tb;
    if (t0 > t1) return -1.0;
  }
  return t0;
}

// ---- the city --------------------------------------------------------------------------------

// The instances, in the scene file's order: the pavement, the glass front, then the buildings.
constexpr i32 k_front = 1;
constexpr i32 k_pool_instance = 2;
constexpr i32 k_first_building = 3;
constexpr i32 k_sky = -1;
constexpr i32 k_not_front = -2;
constexpr i32 k_edge = -3;
// The street runs along x into the front, whose face is the plane x = 10 (the fixture's glass,
// content/test-scenes/glass-reach/glass.gltf, a unit cube scaled 0.3 x 30 x 180 about x = 10.15).
// The pool takes one block's place.
constexpr f64 k_column_step = 42.0;
constexpr f64 k_row_step = 45.0;
constexpr f64 k_pool[3] = {-114.0, 0.0, 30.0};
constexpr f64 k_pool_radius = 12.0;

// lowbias32 (Chris Wellons, hash-prospector, The Unlicense): the credit is at `hex_hash` in
// domain/gfx/shaders/hex_lattice.slang.
// engine-credit: hash-prospector
u32 mix(u32 h) {
  h ^= h >> 16;
  h *= 0x7feb352du;
  h ^= h >> 15;
  h *= 0x846ca68bu;
  h ^= h >> 16;
  return h;
}
f32 unit(u32 seed, u32 salt) {
  return static_cast<f32>(mix(seed * 0x9e3779b9u + salt) >> 8) / static_cast<f32>(1u << 24);
}

// What the city is and how it is walked (the standing city, or the full one by the environment).
struct Shape {
  bool full = false;
  u32 sides = 1;    // side 0 is +z, the side the front's mirror rays reach from the street
  u32 rows = 2;     // blocks deep
  u32 columns = 5;  // blocks along the street
  f32 bay_m = 7.0f;
  f32 storey_m = 6.0f;
  u32 approach_stops = 6;
  u32 frames_between = 8;  // 0: as many as the walking pace takes between two stops
  bool pool_walk = false;
  u32 min_buildings = 8;
  u64 min_triangles = 8u * 2500u;
};
Shape city_shape() {
  Shape s;
  if (test::detail::environment("ENGINE_REFLECT_CITY_FULL").empty()) return s;
  s.full = true;
  s.sides = 2;
  s.rows = 3;
  s.columns = 10;
  s.bay_m = 3.5f;
  s.storey_m = 4.0f;
  s.approach_stops = 40;
  s.frames_between = 0;
  s.pool_walk = true;
  s.min_buildings = 50;
  s.min_triangles = 50u * 8000u;
  return s;
}

struct Building {
  f32 w, h, d;  // its size along x, y and z, metres; its base at y = 0, centred on its place
  f32 recess;   // how far its windows stand back from the face
  f64 at[3];    // its place
  u32 seed;
};

struct Mesh {
  Vector<f32> pos, nrm, uv;
  Vector<u32> frame;  // the facade's frame, reveals, mullions and roof: concrete
  Vector<u32> glass;  // the window panes
};

// One quad, wound counter-clockwise seen from the side `out` points to, into `idx`.
void push_quad(Mesh& m, Vector<u32>& idx, const f32 (&p)[4][3], const f32 (&out)[3]) {
  const u32 base = static_cast<u32>(m.pos.size() / 3);
  const f32 e1[3] = {p[1][0] - p[0][0], p[1][1] - p[0][1], p[1][2] - p[0][2]};
  const f32 e2[3] = {p[2][0] - p[0][0], p[2][1] - p[0][1], p[2][2] - p[0][2]};
  const f32 n[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2],
                    e1[0] * e2[1] - e1[1] * e2[0]};
  const bool flip = n[0] * out[0] + n[1] * out[1] + n[2] * out[2] < 0.0f;
  const f32 corner_uv[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
  for (u32 k = 0; k < 4; ++k) {
    for (u32 a = 0; a < 3; ++a) {
      m.pos.push_back(p[k][a]);
      m.nrm.push_back(out[a]);
    }
    m.uv.push_back(corner_uv[k][0]);
    m.uv.push_back(corner_uv[k][1]);
  }
  const u32 order[2][6] = {{0, 1, 2, 0, 2, 3}, {0, 2, 1, 0, 3, 2}};
  for (const u32 v : order[flip ? 1 : 0])
    idx.push_back(base + v);
}

// A face of the building: `axis` 0 (x) or 2 (z), `sign` its side. A point of it is (u along the
// face, v up, depth into the building from its face).
struct Face {
  u32 axis;
  f32 sign;
  f32 half_axis;
  f32 half_u;
  u32 u_axis;
  void point(f32 u, f32 v, f32 depth, f32 (&out)[3]) const {
    out[axis] = sign * (half_axis - depth);
    out[u_axis] = u - half_u;
    out[1] = v;
  }
  void quad(Mesh& m, Vector<u32>& idx, f32 u0, f32 v0, f32 u1, f32 v1, f32 depth) const {
    f32 p[4][3];
    point(u0, v0, depth, p[0]);
    point(u1, v0, depth, p[1]);
    point(u1, v1, depth, p[2]);
    point(u0, v1, depth, p[3]);
    f32 out[3] = {0, 0, 0};
    out[axis] = sign;
    push_quad(m, idx, p, out);
  }
  // A reveal or a mullion's side: the strip at u (or at v, `across_v`) from depth d0 to d1, facing
  // `dir` along u (or v).
  void side_u(Mesh& m, f32 u, f32 v0, f32 v1, f32 d0, f32 d1, f32 dir) const {
    f32 p[4][3];
    point(u, v0, d0, p[0]);
    point(u, v0, d1, p[1]);
    point(u, v1, d1, p[2]);
    point(u, v1, d0, p[3]);
    f32 out[3] = {0, 0, 0};
    out[u_axis] = dir;
    push_quad(m, m.frame, p, out);
  }
  void side_v(Mesh& m, f32 v, f32 u0, f32 u1, f32 d0, f32 d1, f32 dir) const {
    f32 p[4][3];
    point(u0, v, d0, p[0]);
    point(u1, v, d0, p[1]);
    point(u1, v, d1, p[2]);
    point(u0, v, d1, p[3]);
    const f32 out[3] = {0.0f, dir, 0.0f};
    push_quad(m, m.frame, p, out);
  }
};

// The building's facades: bays about `bay_m` wide and floors about `storey_m` tall (the full city's
// 3.5 and 4 m, the standing one's 7 and 6 m), each bay a frame on the face round a window set back
// by `recess` in its reveals, with a mullion down the middle standing 0.1 m proud of the glass; and
// a flat roof. 26 triangles a bay: a 28 x 60 x 24 m building is about 11,000 in the full city and
// about 3,900 in the standing one. Everything is inside the box the faces bound.
Mesh building_mesh(const Building& b, f32 bay_m, f32 storey_m) {
  Mesh m;
  const f32 size[3] = {b.w, b.h, b.d};
  for (u32 f = 0; f < 4; ++f) {
    Face face;
    face.axis = (f / 2) == 0 ? 0u : 2u;
    face.sign = (f % 2) == 0 ? 1.0f : -1.0f;
    face.u_axis = face.axis == 0 ? 2u : 0u;
    face.half_axis = 0.5f * size[face.axis];
    face.half_u = 0.5f * size[face.u_axis];
    const f32 width = size[face.u_axis];
    const u32 bays = std::max(1u, static_cast<u32>(std::lround(width / bay_m)));
    const u32 floors = std::max(1u, static_cast<u32>(std::lround(b.h / storey_m)));
    const f32 bay = width / static_cast<f32>(bays);
    const f32 storey = b.h / static_cast<f32>(floors);
    constexpr f32 k_side = 0.35f;  // the frame's width beside a window
    constexpr f32 k_sill = 0.55f;  // and below and above it
    constexpr f32 k_mullion = 0.04f;
    constexpr f32 k_proud = 0.1f;
    const f32 r = b.recess;
    for (u32 j = 0; j < floors; ++j) {
      const f32 v0 = storey * static_cast<f32>(j);
      const f32 v1 = v0 + storey;
      const f32 va = v0 + k_sill;
      const f32 vb = v1 - k_sill;
      for (u32 i = 0; i < bays; ++i) {
        const f32 u0 = bay * static_cast<f32>(i);
        const f32 u1 = u0 + bay;
        const f32 ua = u0 + k_side;
        const f32 ub = u1 - k_side;
        const f32 um = 0.5f * (ua + ub);
        // The frame on the face.
        face.quad(m, m.frame, u0, v0, u1, va, 0.0f);
        face.quad(m, m.frame, u0, vb, u1, v1, 0.0f);
        face.quad(m, m.frame, u0, va, ua, vb, 0.0f);
        face.quad(m, m.frame, ub, va, u1, vb, 0.0f);
        // The reveals, facing into the opening.
        face.side_u(m, ua, va, vb, 0.0f, r, 1.0f);
        face.side_u(m, ub, va, vb, 0.0f, r, -1.0f);
        face.side_v(m, va, ua, ub, 0.0f, r, 1.0f);
        face.side_v(m, vb, ua, ub, 0.0f, r, -1.0f);
        // Two panes either side of the mullion, and the mullion's face and sides.
        face.quad(m, m.glass, ua, va, um - k_mullion, vb, r);
        face.quad(m, m.glass, um + k_mullion, va, ub, vb, r);
        face.quad(m, m.frame, um - k_mullion, va, um + k_mullion, vb, r - k_proud);
        face.side_u(m, um - k_mullion, va, vb, r - k_proud, r, -1.0f);
        face.side_u(m, um + k_mullion, va, vb, r - k_proud, r, 1.0f);
      }
    }
  }
  const f32 hx = 0.5f * b.w;
  const f32 hz = 0.5f * b.d;
  const f32 roof[4][3] = {{-hx, b.h, -hz}, {hx, b.h, -hz}, {hx, b.h, hz}, {-hx, b.h, hz}};
  const f32 up[3] = {0.0f, 1.0f, 0.0f};
  push_quad(m, m.frame, roof, up);
  return m;
}

// The building as text glTF beside its .bin, as an exporter writes a part: one mesh of two
// primitives, a material each — the frame's concrete (rough) and the glass (0.06) — sharing the
// vertex arrays.
bool write_building(const test::TempDir& tmp, const std::string& stem, const Mesh& m) {
  f32 lo[3] = {1e30f, 1e30f, 1e30f};
  f32 hi[3] = {-1e30f, -1e30f, -1e30f};
  for (u32 i = 0; i + 2 < static_cast<u32>(m.pos.size()); i += 3) {
    for (u32 a = 0; a < 3; ++a) {
      lo[a] = std::min(lo[a], m.pos[i + a]);
      hi[a] = std::max(hi[a], m.pos[i + a]);
    }
  }
  const u64 pos_bytes = m.pos.size() * 4;
  const u64 nrm_bytes = m.nrm.size() * 4;
  const u64 uv_bytes = m.uv.size() * 4;
  const u64 frame_bytes = m.frame.size() * 4;
  const u64 glass_bytes = m.glass.size() * 4;
  {
    std::ofstream bin(tmp.file(stem + ".bin"), std::ios::binary);
    bin.write(reinterpret_cast<const char*>(m.pos.data()), static_cast<std::streamsize>(pos_bytes));
    bin.write(reinterpret_cast<const char*>(m.nrm.data()), static_cast<std::streamsize>(nrm_bytes));
    bin.write(reinterpret_cast<const char*>(m.uv.data()), static_cast<std::streamsize>(uv_bytes));
    bin.write(reinterpret_cast<const char*>(m.frame.data()),
              static_cast<std::streamsize>(frame_bytes));
    bin.write(reinterpret_cast<const char*>(m.glass.data()),
              static_cast<std::streamsize>(glass_bytes));
    if (!bin) return false;
  }
  const u32 verts = static_cast<u32>(m.pos.size() / 3);
  const u64 offsets[5] = {0, pos_bytes, pos_bytes + nrm_bytes, pos_bytes + nrm_bytes + uv_bytes,
                          pos_bytes + nrm_bytes + uv_bytes + frame_bytes};
  const u64 lengths[5] = {pos_bytes, nrm_bytes, uv_bytes, frame_bytes, glass_bytes};
  std::string g =
      "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],\"meshes\":[{\"primitives\":["
      "{\"attributes\":{\"POSITION\":0,\"NORMAL\":1,\"TEXCOORD_0\":2},\"indices\":3,"
      "\"material\":0},"
      "{\"attributes\":{\"POSITION\":0,\"NORMAL\":1,\"TEXCOORD_0\":2},\"indices\":4,"
      "\"material\":1}]}],"
      "\"materials\":[{\"name\":\"precast concrete\",\"pbrMetallicRoughness\":"
      "{\"baseColorFactor\":[0.46,0.44,0.41,1],\"metallicFactor\":0,\"roughnessFactor\":0.75}},"
      "{\"name\":\"window glass\",\"pbrMetallicRoughness\":"
      "{\"baseColorFactor\":[0.04,0.05,0.06,1],\"metallicFactor\":0,\"roughnessFactor\":0.06}}],";
  g += "\"buffers\":[{\"uri\":\"" + stem +
       ".bin\",\"byteLength\":" + std::to_string(offsets[4] + glass_bytes) + "}],\"bufferViews\":[";
  for (u32 v = 0; v < 5; ++v) {
    g += std::string(v == 0 ? "" : ",") +
         "{\"buffer\":0,\"byteOffset\":" + std::to_string(offsets[v]) +
         ",\"byteLength\":" + std::to_string(lengths[v]) + "}";
  }
  g += "],\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":" +
       std::to_string(verts) + ",\"type\":\"VEC3\",\"min\":[" + std::to_string(lo[0]) + "," +
       std::to_string(lo[1]) + "," + std::to_string(lo[2]) + "],\"max\":[" + std::to_string(hi[0]) +
       "," + std::to_string(hi[1]) + "," + std::to_string(hi[2]) + "]},";
  g += "{\"bufferView\":1,\"componentType\":5126,\"count\":" + std::to_string(verts) +
       ",\"type\":\"VEC3\"},{\"bufferView\":2,\"componentType\":5126,\"count\":" +
       std::to_string(verts) + ",\"type\":\"VEC2\"},";
  g += "{\"bufferView\":3,\"componentType\":5125,\"count\":" + std::to_string(m.frame.size()) +
       ",\"type\":\"SCALAR\"},{\"bufferView\":4,\"componentType\":5125,\"count\":" +
       std::to_string(m.glass.size()) + ",\"type\":\"SCALAR\"}]}";
  std::ofstream out(tmp.file(stem + ".gltf"), std::ios::binary);
  out << g;
  return static_cast<bool>(out);
}

std::string fixture_url(const char* name) {
  std::string p =
      test::data_path(ENGINE_SOURCE_DIR "/content/test-scenes/glass-reach/" + std::string(name),
                      "content/test-scenes/glass-reach/" + std::string(name));
  for (char& ch : p) {
    if (ch == '\\') ch = '/';
  }
  return p;
}

struct City {
  Vector<Building> buildings;
  Vector<Box> boxes;  // the instances', in the scene's order
  u64 triangles = 0;
  std::string scene;
};

// The street of unique buildings, the front and the pool, written into `tmp`.
bool write_city(const test::TempDir& tmp, const Shape& shape, City& city) {
  city.buildings.clear();
  city.boxes.clear();
  for (u32 side = 0; side < shape.sides; ++side) {
    for (u32 r = 0; r < shape.rows; ++r) {
      for (u32 i = 0; i < shape.columns; ++i) {
        const f64 x = -30.0 - k_column_step * i;
        const f64 z = (side == 0 ? 1.0 : -1.0) * (30.0 + k_row_step * r);
        if (std::fabs(x - k_pool[0]) < 1.0 && std::fabs(z - k_pool[2]) < 1.0) continue;
        Building b;
        b.seed = side * 1000u + r * 100u + i;
        b.w = 22.0f + 12.0f * unit(b.seed, 1);
        b.d = 18.0f + 12.0f * unit(b.seed, 2);
        b.h = 24.0f + 72.0f * unit(b.seed, 3);
        b.recess = 0.25f + 0.15f * unit(b.seed, 4);
        b.at[0] = x;
        b.at[1] = 0.0;
        b.at[2] = z;
        city.buildings.push_back(b);
      }
    }
  }
  city.boxes.push_back(Box{{-150.0, -0.1, 0.0}, {700.0, 0.2, 500.0}});  // the pavement
  city.boxes.push_back(Box{{10.15, 15.0, 30.0}, {0.3, 30.0, 180.0}});   // the front
  city.boxes.push_back(Box{{k_pool[0], 0.05, k_pool[2]},                // the pool
                           {2.0 * k_pool_radius, 0.1, 2.0 * k_pool_radius}});
  std::string s =
      "{\"format\":\"engine.scene.v1\",\"name\":\"reflect city\",\"sky\":"
      "{\"latitude_deg\":43.65,\"day_of_year\":140,\"turbidity\":2.5},\"meshes\":["
      "{\"name\":\"pavement\",\"path\":\"" +
      fixture_url("pavement.gltf") + "\"},{\"name\":\"glass\",\"path\":\"" +
      fixture_url("glass.gltf") + "\"}";
  for (u32 k = 0; k < static_cast<u32>(city.buildings.size()); ++k) {
    const Building& b = city.buildings[k];
    const Mesh m = building_mesh(b, shape.bay_m, shape.storey_m);
    city.triangles += (m.frame.size() + m.glass.size()) / 3;
    const std::string stem = "building-" + std::to_string(k);
    if (!write_building(tmp, stem, m)) return false;
    s += ",{\"name\":\"" + stem + "\",\"path\":\"" + stem + ".gltf\"}";
    const f64 w = static_cast<f64>(b.w);
    const f64 h = static_cast<f64>(b.h);
    const f64 d = static_cast<f64>(b.d);
    city.boxes.push_back(Box{{b.at[0], 0.5 * h, b.at[2]}, {w, h, d}});
  }
  // The pool: still water's surface as the renderer's own tests can draw it, a smooth plate of the
  // front's glass (roughness 0.06) a hand's depth above the square. The water capability is not
  // linked into this module's tests (a scene naming "water" stops at load here); what a pool's
  // pixels trace is the same mirror ray a pane's does.
  s += "],\"instances\":["
       "{\"mesh\":0,\"translation\":[-150,-0.1,0],\"scale\":[700,0.2,500]},"
       "{\"mesh\":1,\"translation\":[10.15,15,30],\"scale\":[0.3,30,180]},"
       "{\"mesh\":1,\"translation\":[" +
       std::to_string(k_pool[0]) + ",0.05," + std::to_string(k_pool[2]) + "],\"scale\":[" +
       std::to_string(2.0 * k_pool_radius) + ",0.1," + std::to_string(2.0 * k_pool_radius) + "]}";
  for (u32 k = 0; k < static_cast<u32>(city.buildings.size()); ++k) {
    const Building& b = city.buildings[k];
    s += ",{\"mesh\":" + std::to_string(k + 2) + ",\"translation\":[" + std::to_string(b.at[0]) +
         ",0," + std::to_string(b.at[2]) + "]}";
  }
  s += "]}";
  if (static_cast<i32>(city.boxes.size()) !=
          k_first_building + static_cast<i32>(city.buildings.size()) ||
      k_pool_instance + 1 != k_first_building) {
    return false;
  }
  city.scene = tmp.file("city.json");
  std::ofstream out(city.scene, std::ios::binary);
  out << s;
  return static_cast<bool>(out);
}

// ---- the camera and the CPU's answer ---------------------------------------------------------

struct Pose {
  V3 eye;
  f64 heading_deg;  // from +x towards +z
};
struct Basis {
  V3 f, s, u;
  f64 tx, ty;
};
V3 heading_dir(f64 deg) {
  const f64 h = deg * k_pi / 180.0;
  const f64 p = k_pitch_deg * k_pi / 180.0;
  return {std::cos(p) * std::cos(h), std::sin(p), std::cos(p) * std::sin(h)};
}
Basis basis_at(const Pose& pose) {
  Basis b;
  b.f = normalized(heading_dir(pose.heading_deg));
  b.s = normalized(cross(b.f, V3{0, 1, 0}));
  b.u = cross(b.s, b.f);
  b.ty = std::tan(k_fov_y * 0.5);
  b.tx = b.ty * static_cast<f64>(k_width) / static_cast<f64>(k_height);
  return b;
}
Camera camera_at(const Pose& pose) {
  const V3 d = heading_dir(pose.heading_deg);
  Camera c;
  c.position = WorldPos(pose.eye.x, pose.eye.y, pose.eye.z);
  c.target = WorldPos(pose.eye.x + 10.0 * d.x, pose.eye.y + 10.0 * d.y, pose.eye.z + 10.0 * d.z);
  c.fov_y = static_cast<f32>(k_fov_y);
  return c;
}
V3 pixel_ray(const Basis& b, f64 px, f64 py) {
  const f64 nx = 2.0 * px / k_width - 1.0;
  const f64 ny = 1.0 - 2.0 * py / k_height;
  return normalized(b.f + b.s * (nx * b.tx) + b.u * (ny * b.ty));
}

i32 nearest_box(const Vector<Box>& boxes, V3 o, V3 d, i32 skip, f64* t_out) {
  i32 best = k_sky;
  f64 best_t = 1e30;
  for (i32 i = 0; i < static_cast<i32>(boxes.size()); ++i) {
    if (i == skip) continue;
    const f64 t = hit_box(boxes[i], o, d);
    if (t > 0.0 && t < best_t) {
      best_t = t;
      best = i;
    }
  }
  if (t_out != nullptr) *t_out = best_t;
  return best;
}
// The box the front's mirror ray meets at a point of the image, k_sky, or k_not_front.
i32 truth_at(const Vector<Box>& boxes, const Pose& pose, const Basis& b, f64 px, f64 py) {
  const V3 d = pixel_ray(b, px, py);
  f64 t = 0.0;
  if (nearest_box(boxes, pose.eye, d, -1, &t) != k_front) return k_not_front;
  const V3 p = pose.eye + d * t;
  const V3 r{-d.x, d.y, d.z};  // the front's face is the plane x = 10, its normal -x
  return nearest_box(boxes, p + r * 1e-6, r, k_front, nullptr);
}
i32 interior_truth(const Vector<Box>& boxes, const Pose& pose, const Basis& b, u32 x, u32 y) {
  const f64 cx = x + 0.5;
  const f64 cy = y + 0.5;
  const i32 c = truth_at(boxes, pose, b, cx, cy);
  constexpr f64 k_o = 0.45;
  const f64 offsets[4][2] = {{-k_o, -k_o}, {k_o, -k_o}, {-k_o, k_o}, {k_o, k_o}};
  for (const auto& o : offsets) {
    if (truth_at(boxes, pose, b, cx + o[0], cy + o[1]) != c) return k_edge;
  }
  return c;
}

// ---- the walk --------------------------------------------------------------------------------

// The approach: down the middle of the street towards the front at 5.6 m/s and 60 frames a second
// (0.093 m a frame: four times a walker's pace, so the case's frames are a quarter of a walk's),
// from 96 m out to 6 m, looking 15 degrees off the street's line; in the full city a stop every
// 2.31 m (40 stops, 25 frames apart), where the pane is counted, then round the pool, 20 m from its
// centre, facing it; in the standing city 6 stops 18 m apart with 8 frames between them (2.25 m a
// frame: the counts are taken at the stops, and the frames between keep the chain and the cache
// moving as a walk does) and no pool walk, which nothing asserted reads.
constexpr f64 k_step_m = 5.6 / 60.0;
constexpr f64 k_approach_from_x = -86.0;
constexpr f64 k_approach_to_x = 4.0;
constexpr u32 k_pool_stops = 12;
constexpr f64 k_pool_walk_radius = 20.0;

Pose approach_pose(f64 x) { return Pose{V3{x, 1.7, 0.0}, 15.0}; }
Pose pool_pose(f64 angle_deg) {
  const f64 a = angle_deg * k_pi / 180.0;
  const V3 eye{k_pool[0] + k_pool_walk_radius * std::cos(a), 1.7,
               k_pool[2] + k_pool_walk_radius * std::sin(a)};
  // Facing the pool's centre.
  const f64 heading = std::atan2(k_pool[2] - eye.z, k_pool[0] - eye.x) * 180.0 / k_pi;
  return Pose{eye, heading};
}

struct RestoreCity {
  ~RestoreCity() {
    for (const char* name :
         {"renderer.reflect.surfaces", "renderer.reflect.shell_m", "renderer.rt.cache",
          "renderer.rt.cache_slots", "renderer.rt.budget_mib", "renderer.reflect.far"}) {
      if (tunables::Tunable* t = tunables::find(name)) t->reset();
    }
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
  SceneDesc desc;
  SceneData data;
  ResolvedSettings resolved;
  GpuScene scene;
  SceneRenderer renderer;
  std::string error;
  bool traced = false;

  bool build(const gfx::Device& device, const std::string& path, const std::string& ddc,
             RenderSettings settings) {
    if (!read_scene_file(path, desc, error)) return false;
    desc.ddc = ddc;
    if (!load_scene(desc, data, error)) return false;
    resolve_settings(settings, device.features(), &data, resolved);
    if (check_availability(resolved, device.features()) != RenderAvailability::Ok) {
      error = "unavailable";
      return false;
    }
    traced = resolved.shadows;
    if (!scene.create(device, data, resolved, &error)) return false;
    SceneRenderer::Desc rd;
    rd.width = k_width;
    rd.height = k_height;
    return renderer.create(device, scene, resolved, rd, &error);
  }
  FrameDesc frame_at(const Pose& pose) const {
    FrameDesc frame;
    frame.camera = camera_at(pose);
    frame.sky_time_s = k_morning_s;
    return frame;
  }
  // One frame in flight, as a window draws it: nothing waits for it, and what it counted is folded
  // when its slot comes round.
  bool fly(const Pose& pose) {
    renderer.begin_frame();
    return renderer.submit_frame(frame_at(pose), &error) != 0;
  }
};

// The chain's and the cache's words over a run of frames in flight (the sums are RtStats', taken
// as differences; the rest the largest a frame of the run said).
struct ChainRun {
  u32 frames = 0;
  u32 drawn_max = 0;  // the largest cut a frame drew (its visible pairs, every view)
  u32 wanted_max = 0, built_min = ~0u, capacity_max = 0, limit = 0;
  u32 references_wanted_max = 0, misses_max = 0, occupied_max = 0, casters_max = 0;
  u64 overflow_frames = 0, dropped = 0, dropped_casters = 0;
  u64 cache_overflow = 0, cache_unbuilt = 0, cache_unbuilt_frames = 0, evictions = 0;
  u64 cache_built = 0;
};
struct ChainMark {
  u64 overflow_frames, dropped, dropped_casters, cache_overflow, cache_unbuilt,
      cache_unbuilt_frames, evictions, cache_built;
};
ChainMark mark(const RtStats& rt) {
  return ChainMark{rt.overflow_frames, rt.dropped_instances, rt.dropped_caster_instances,
                   rt.cache_overflow,  rt.cache_unbuilt,     rt.cache_unbuilt_frames,
                   rt.cache_evictions, rt.cache_built_total};
}
void fold(ChainRun& run, const Stats& st) {
  const RtStats& rt = st.rt;
  ++run.frames;
  run.drawn_max = std::max(run.drawn_max, st.visible_pairs());
  run.wanted_max = std::max(run.wanted_max, rt.wanted);
  run.built_min = std::min(run.built_min, rt.built);
  run.capacity_max = std::max(run.capacity_max, rt.capacity);
  run.limit = rt.limit;
  run.references_wanted_max = std::max(run.references_wanted_max, rt.references_wanted);
  run.misses_max = std::max(run.misses_max, rt.cache_misses);
  run.occupied_max = std::max(run.occupied_max, rt.cache_occupied);
  run.casters_max = std::max(run.casters_max, st.shadow_casters);
}
void close(ChainRun& run, const ChainMark& from, const RtStats& rt) {
  run.overflow_frames = rt.overflow_frames - from.overflow_frames;
  run.dropped = rt.dropped_instances - from.dropped;
  run.dropped_casters = rt.dropped_caster_instances - from.dropped_casters;
  run.cache_overflow = rt.cache_overflow - from.cache_overflow;
  run.cache_unbuilt = rt.cache_unbuilt - from.cache_unbuilt;
  run.cache_unbuilt_frames = rt.cache_unbuilt_frames - from.cache_unbuilt_frames;
  run.evictions = rt.cache_evictions - from.evictions;
  run.cache_built = rt.cache_built_total - from.cache_built;
}

// The pane at one stop, by building.
struct Pane {
  u32 front = 0;
  u32 should_meet = 0;
  u32 lost = 0;
  Vector<u32> shown;  // per instance: pane pixels whose mirror ray should meet it
  Vector<u32> lost_by;
  u32 casters = 0;
  u32 shell_views = 0;
  u32 holes = 0;  // picture pixels whose eye ray meets a box and whose id is another instance's
  u32 drawn = 0;  // the stop's own frame's drawn cut (its visible pairs, every view)
};
// The box the eye's ray meets first at a pixel, where its centre and four points 0.45 px from it
// agree (k_edge where they do not, k_sky where it meets none).
i32 interior_seen(const Vector<Box>& boxes, const Pose& pose, const Basis& b, u32 x, u32 y) {
  const f64 cx = x + 0.5;
  const f64 cy = y + 0.5;
  const i32 c = nearest_box(boxes, pose.eye, pixel_ray(b, cx, cy), -1, nullptr);
  constexpr f64 k_o = 0.45;
  const f64 offsets[4][2] = {{-k_o, -k_o}, {k_o, -k_o}, {-k_o, k_o}, {k_o, k_o}};
  for (const auto& o : offsets) {
    if (nearest_box(boxes, pose.eye, pixel_ray(b, cx + o[0], cy + o[1]), -1, nullptr) != c)
      return k_edge;
  }
  return c;
}
bool count_pane(Rig& rig, const Vector<Box>& boxes, const Pose& pose, bool holes, Pane& out) {
  CapturedFrame shot;
  CaptureChannels channels;
  channels.ids = true;
  const FrameDesc frame = rig.frame_at(pose);
  if (!rig.renderer.render_offscreen(frame, &rig.error)) return false;
  if (!rig.renderer.capture(frame, channels, shot, &rig.error)) return false;
  out = Pane{};
  out.shown.assign(static_cast<u32>(boxes.size()), 0u);
  out.lost_by.assign(static_cast<u32>(boxes.size()), 0u);
  out.casters = rig.renderer.stats().shadow_casters;
  out.shell_views = rig.renderer.stats().surface_reflect_views;
  out.drawn = rig.renderer.stats().visible_pairs();
  const Basis b = basis_at(pose);
  for (u32 y = 0; y < k_height; ++y) {
    for (u32 x = 0; x < k_width; ++x) {
      const u32 p = y * k_width + x;
      if (holes) {
        // A hole in the picture: the eye's ray meets a building, the front or the ground, and
        // the ids name something else (a cluster that drew nothing this frame).
        const i32 seen = interior_seen(boxes, pose, b, x, y);
        if (seen >= 0 && shot.ids[u64{p} * k_id_words] != static_cast<u32>(seen)) ++out.holes;
      }
      if (shot.ids[u64{p} * k_id_words] != static_cast<u32>(k_front)) continue;
      const i32 truth = interior_truth(boxes, pose, b, x, y);
      if (truth == k_edge || truth == k_not_front) continue;
      ++out.front;
      const u8* a = &shot.color[u64{p} * 4];
      const bool red = a[0] == 255 && a[1] < 200;
      if (truth < 0) continue;
      ++out.should_meet;
      ++out.shown[truth];
      if (red) {
        ++out.lost;
        ++out.lost_by[truth];
      }
    }
  }
  return true;
}

// The property along the walk, building by building: once a building has been met in the pane it
// is met wherever the pane shows it, so it never leaves and comes back.
struct Property {
  u32 stops = 0;
  u64 should_meet = 0;      // pane pixels whose mirror ray should meet something
  u64 lost = 0;             // of them, met nothing
  u64 lost_after_seen = 0;  // of them, of a building the pane had already shown met
  u32 departures = 0;       // a building met at one stop and wholly lost at a later one
  u32 returns = 0;  // a building met, wholly lost, then met again: an arrival after the first
  u64 holes = 0;    // picture pixels a missing cluster left (counted where asked)
  u32 buildings_seen = 0;
  // The cache's misses that drew nothing in the stops' own frames — the waited frames whose
  // pictures are counted, with the one frame in flight whose slot the first of them folds — so a
  // zero of `holes` is taken on frames that were starved.
  u64 stop_unbuilt = 0;
  u32 stops_unbuilt = 0;  // the stops that had any
  // The stops' own frames' drawn cuts (their visible pairs, every view), the least and the most
  // (T300: the control is held to the most, which the frames in flight between the stops do not
  // move).
  u32 stop_drawn_min = ~0u;
  u32 stop_drawn_max = 0;
};
struct Tracker {
  Vector<u8> seen, gone;
  void begin(u64 n) {
    seen.assign(static_cast<u32>(n), u8{0});
    gone.assign(static_cast<u32>(n), u8{0});
  }
  void stop(const Pane& pane, Property& prop) {
    ++prop.stops;
    prop.should_meet += pane.should_meet;
    prop.holes += pane.holes;
    prop.lost += pane.lost;
    prop.stop_drawn_min = std::min(prop.stop_drawn_min, pane.drawn);
    prop.stop_drawn_max = std::max(prop.stop_drawn_max, pane.drawn);
    for (u32 i = k_first_building; i < static_cast<u32>(pane.shown.size()); ++i) {
      constexpr u32 k_min_pixels = 12;  // a building the pane shows by a handful is not counted
      if (pane.shown[i] < k_min_pixels) continue;
      const u32 met = pane.shown[i] - pane.lost_by[i];
      if (seen[i] != 0) prop.lost_after_seen += pane.lost_by[i];
      if (met == 0) {
        if (seen[i] != 0 && gone[i] == 0) {
          ++prop.departures;
          gone[i] = 1;
        }
        continue;
      }
      if (gone[i] != 0) {
        ++prop.returns;
        gone[i] = 0;
      }
      if (seen[i] == 0) ++prop.buildings_seen;
      seen[i] = 1;
    }
  }
};

struct WalkResult {
  Property approach;
  ChainRun approach_chain;
  ChainRun pool_chain;
  u32 cache_slots = 0;
  u32 cache_clusters = 0;
  u32 first_misses = 0;  // the walk's first frame: every cluster it draws is a miss
  u32 peak_wanted = 0;
  u32 budget_mib = 0;
  u32 limit = 0;
  u64 bytes_per_cluster = 0;
  u32 first_bound = 0;
  u32 last_bound = 0;
};

// The walk, stop by stop: the frames in flight between two stops, then the pane at the stop.
bool walk(Rig& rig, const City& city, const Shape& shape, bool print, bool holes, WalkResult& out) {
  out = WalkResult{};
  Tracker tracker;
  tracker.begin(city.boxes.size());
  rig.renderer.reset_stats();
  const RtStats& rt = rig.renderer.stats().rt;
  out.cache_slots = rig.scene.rt_cache_slots();
  out.cache_clusters = rt.cache_clusters;
  const f64 span = (k_approach_to_x - k_approach_from_x) / (shape.approach_stops - 1);
  const u32 frames_between = shape.frames_between != 0
                                 ? shape.frames_between
                                 : static_cast<u32>(std::lround(span / k_step_m));
  ChainMark whole = mark(rt);
  for (u32 s = 0; s < shape.approach_stops; ++s) {
    const f64 x = k_approach_from_x + span * s;
    ChainRun run;
    const ChainMark from = mark(rt);
    const u32 frames = s == 0 ? 4u : frames_between;
    for (u32 f = 0; f < frames; ++f) {
      const f64 at = s == 0 ? x : x - span + span * (f + 1) / frames;
      if (!rig.fly(approach_pose(at))) return false;
      fold(run, rig.renderer.stats());
      fold(out.approach_chain, rig.renderer.stats());
      // The walk's first frame misses every cluster it draws; it is folded a frame or two late.
      if (s == 0) out.first_misses = std::max(out.first_misses, rt.cache_misses);
    }
    close(run, from, rt);
    Pane pane;
    const u64 unbuilt_before = rt.cache_unbuilt;
    if (!count_pane(rig, city.boxes, approach_pose(x), holes, pane)) return false;
    const u64 stop_unbuilt = rt.cache_unbuilt - unbuilt_before;
    out.approach.stop_unbuilt += stop_unbuilt;
    out.approach.stops_unbuilt += stop_unbuilt > 0 ? 1u : 0u;
    tracker.stop(pane, out.approach);
    if (print) {
      MESSAGE("approach x " << x << ": pane " << pane.should_meet << " lost " << pane.lost
                            << ", casters " << pane.casters << ", shell views " << pane.shell_views
                            << " | in flight " << run.frames << " frames: wanted <= "
                            << run.wanted_max << ", built >= " << run.built_min
                            << ", capacity <= " << run.capacity_max << " of " << run.limit
                            << ", dropped " << run.dropped << " (casters " << run.dropped_casters
                            << ") in " << run.overflow_frames << " frames, references wanted <= "
                            << run.references_wanted_max << ", misses <= " << run.misses_max
                            << ", cache built " << run.cache_built << ", no slot "
                            << run.cache_overflow << ", unbuilt " << run.cache_unbuilt << " in "
                            << run.cache_unbuilt_frames << " frames, evicted " << run.evictions
                            << ", occupied <= " << run.occupied_max << " of " << out.cache_slots);
    }
  }
  close(out.approach_chain, whole, rt);
  whole = mark(rt);
  for (u32 s = 0; shape.pool_walk && s <= k_pool_stops; ++s) {
    const f64 angle = -90.0 + 360.0 * s / k_pool_stops;
    const f64 arc = 2.0 * k_pi * k_pool_walk_radius / k_pool_stops;
    const u32 frames = s == 0 ? 4u : static_cast<u32>(std::lround(arc / k_step_m));
    for (u32 f = 0; f < frames; ++f) {
      const f64 a = s == 0 ? angle : angle - 360.0 / k_pool_stops * (1.0 - (f + 1.0) / frames);
      if (!rig.fly(pool_pose(a))) return false;
      fold(out.pool_chain, rig.renderer.stats());
    }
  }
  close(out.pool_chain, whole, rt);
  rig.renderer.wait_idle();
  out.peak_wanted = rt.peak_wanted;
  out.budget_mib = rt.budget_mib;
  out.limit = rt.limit;
  out.bytes_per_cluster = rt.bytes_per_cluster;
  out.first_bound = rt.first_drop_bound;
  out.last_bound = rt.last_drop_bound;
  if (print && shape.pool_walk) {
    const ChainRun& p = out.pool_chain;
    MESSAGE("round the pool, " << p.frames << " frames in flight: wanted <= " << p.wanted_max
                               << ", capacity <= " << p.capacity_max << " of " << p.limit
                               << ", dropped " << p.dropped << " in " << p.overflow_frames
                               << " frames, misses <= " << p.misses_max << ", no slot "
                               << p.cache_overflow << ", unbuilt " << p.cache_unbuilt
                               << ", evicted " << p.evictions);
  }
  return true;
}

void report(const char* what, const WalkResult& w) {
  const Property& p = w.approach;
  const ChainRun& c = w.approach_chain;
  MESSAGE(std::string(what)
          << ": " << p.stops << " stops, " << p.buildings_seen << " buildings met; lost " << p.lost
          << " of " << p.should_meet << " pane pixels, " << p.lost_after_seen
          << " of a building already met; departures " << p.departures << ", returns " << p.returns
          << " | approach in flight " << c.frames << " frames: wanted <= " << c.wanted_max
          << " (peak " << w.peak_wanted << "), capacity <= " << c.capacity_max << " of " << w.limit
          << " (" << w.budget_mib << " MiB at " << w.bytes_per_cluster
          << " bytes a cluster), dropped instances " << c.dropped << " in " << c.overflow_frames
          << " frames (bounds "
          << std::string(w.first_bound != 0 ? rt_bound_name(w.first_bound) : "none") << ", "
          << std::string(w.last_bound != 0 ? rt_bound_name(w.last_bound) : "none") << "); cache "
          << w.cache_slots << " slots for " << w.cache_clusters
          << " clusters, first frame's misses " << w.first_misses << ", no slot "
          << c.cache_overflow << ", unbuilt " << c.cache_unbuilt << " in " << c.cache_unbuilt_frames
          << " frames, evicted " << c.evictions << "; drawn cut <= " << c.drawn_max
          << " | the stops' frames: drawn cut " << p.stop_drawn_min << " to " << p.stop_drawn_max
          << ", unbuilt " << p.stop_unbuilt << " at " << p.stops_unbuilt << " stops, picture holes "
          << p.holes);
}

struct CityMeasurement {
  bool done = false;
  bool full = false;
  std::string skipped;
  u64 triangles = 0;
  u32 buildings = 0;
  u32 union_clusters = 0;
  WalkResult device;        // the device's own budget and cache ceiling, shell 32 m
  WalkResult device_shell;  // the same at 256 m (the standing city's)
  WalkResult bound;         // the cache's slots short of the frame, shell 32 m
  WalkResult shell;         // the same, with the shell at 256 m
  WalkResult starved;       // and with the frame's own set far too small for the cache's overflow
  WalkResult control;       // no cache and the room below the drawn cut: holes must show
  u32 bound_slots = 0;
  u32 bound_budget_mib = 0;  // 0: the device's own
  u32 control_slots = 0;
};

// One load of the city's derived data and one walk over it, under `settings` and the shell's
// radius; `slots` the cache's ceiling (`renderer.rt.cache_slots`, 0 the device's own).
bool walk_city(const gfx::Device& device, const City& city, const Shape& shape,
               const std::string& ddc, RenderSettings settings, u32 slots, u32 shell_m, bool print,
               bool holes, WalkResult& out, std::string& error) {
  (void)tunables::apply_overrides("renderer.rt.cache_slots=" + std::to_string(slots));
  Rig rig;
  if (!rig.build(device, city.scene, ddc, settings)) {
    error = rig.error;
    return false;
  }
  (void)tunables::apply_overrides("renderer.reflect.surfaces=3");
  (void)tunables::apply_overrides("renderer.reflect.shell_m=" + std::to_string(shell_m));
  if (!walk(rig, city, shape, print, holes, out)) {
    error = rig.error;
    return false;
  }
  return true;
}

const CityMeasurement& measure_city() {
  static CityMeasurement m;
  if (m.done) return m;
  m.done = true;
  const Shape shape = city_shape();
  m.full = shape.full;
  Gpu gpu;
  if (!gpu.ok) {
    m.skipped = gpu.why;
    return m;
  }
  const RestoreCity restore;
  {
    // A device that cannot trace the walk, or has no resident cluster cache to be short of, says
    // so before the city is built: the full city's 680,000 triangles take minutes of cluster
    // building in a debug build (a preliminary resolve, with no scene, as settings.h allows).
    RenderSettings probe;
    probe.raster = RasterMode::RayTrace;
    probe.shadows = ShadowMode::RayTraced;
    ResolvedSettings resolved;
    resolve_settings(probe, gpu.device.features(), nullptr, resolved);
    if (check_availability(resolved, gpu.device.features()) != RenderAvailability::Ok ||
        !resolved.shadows) {
      m.skipped = "this device does not trace a reflection";
      return m;
    }
    // The cache is the cluster path's (R101): the KHR fallback has none, its slots are 0 and no
    // walk can be short of it.
    if (!gpu.device.features().cluster_acceleration_structure) {
      m.skipped = "this device has no resident cluster cache (no cluster acceleration structures)";
      return m;
    }
  }
  const test::TempDir tmp("renderer_reflect_city");
  City city;
  if (!tmp.ok() || !write_city(tmp, shape, city)) {
    m.skipped = "could not write the city";
    return m;
  }
  m.triangles = city.triangles;
  m.buildings = static_cast<u32>(city.buildings.size());
  if (!test::detail::environment("ENGINE_REFLECT_CITY_KEEP").empty()) {
    tmp.keep();  // for a flight of engine-view over the same files (docs: reflection-reach.md)
    MESSAGE("the city is kept at " << city.scene);
  }
  const std::string ddc = tmp.file("ddc");
  RenderSettings settings;
  settings.raster = RasterMode::RayTrace;
  settings.shadows = ShadowMode::RayTraced;
  settings.lod_px = k_lod_px;
  // 1. As the device has it.
  {
    Rig rig;
    if (!rig.build(gpu.device, city.scene, ddc, settings)) {
      m.skipped = rig.error == "unavailable" ? "this device does not trace" : rig.error;
      return m;
    }
    if (!rig.traced || !rig.scene.has_reflective_materials()) {
      m.skipped = "this device does not trace a reflection";
      return m;
    }
    if (rig.scene.rt_cache_slots() == 0) {
      m.skipped = "this device has no resident cluster cache (its slots are 0)";
      return m;
    }
    m.union_clusters = rig.scene.rt_union_clusters();
    (void)tunables::apply_overrides("renderer.reflect.surfaces=3");
    if (!walk(rig, city, shape, true, false, m.device)) {
      m.skipped = rig.error;
      return m;
    }
  }
  std::string error;
  const u32 drawn = m.device.approach_chain.drawn_max;
  if (shape.full) {
    // 2. Bound as the owner's walk was, as the page's tables were measured: the cache's slots 0.917
    // of the first frame's misses (Toronto's 60,074 slots for 65,478), and the chain's budget at
    // half the scene's pairs. What binds is a count against a count — distinct clusters against
    // slots, structures against a capacity — so a smaller city with smaller ceilings binds the
    // same way.
    m.bound_slots = static_cast<u32>(0.917 * m.device.first_misses);
    m.bound_budget_mib = static_cast<u32>(
        std::max<u64>(1, (u64{m.union_clusters / 2} * m.device.bytes_per_cluster) >> 20));
  } else {
    // The standing city: 1b. as the device has it at 256 m, the walk the short cache's is held
    // against; and the short cache's slots the largest cut the device's walk drew, so the drawn
    // cut alone always fits and drawn and casters together do not (at 256 m, by many times). The
    // chain's budget stays the device's, so the frame's own set has room for the overflow.
    if (!walk_city(gpu.device, city, shape, ddc, settings, 0, 256, false, false, m.device_shell,
                   error)) {
      m.skipped = error;
      return m;
    }
    m.bound_slots = std::max(1u, drawn);
  }
  RenderSettings bound = settings;
  bound.rt_budget_mib = m.bound_budget_mib;
  // 2. The short cache at 32 m, 3. at 256 m; 4. at 256 m with the frame's own set far too small
  // for the cache's overflow (1 MiB, about 160 structures): the misses nothing has room for draw
  // nothing, and the walk counts the picture's holes — a drawn cluster's miss is placed before
  // any caster's (R264), so with the slots holding the drawn cut they are the casters' (the
  // shadows and the panes), not the picture's.
  RenderSettings starved = settings;
  starved.rt_budget_mib = 1;
  if (!walk_city(gpu.device, city, shape, ddc, bound, m.bound_slots, 32, true, false, m.bound,
                 error) ||
      !walk_city(gpu.device, city, shape, ddc, bound, m.bound_slots, 256, false, false, m.shell,
                 error) ||
      !walk_city(gpu.device, city, shape, ddc, starved, m.bound_slots, 256, false, true, m.starved,
                 error)) {
    m.skipped = error;
    return m;
  }
  // 5. The control: the same 1 MiB and a drawn cut past it, so the picture must show holes. **No
  // cache** (T300): a ceiling of one slot leaves none (slot 0 is the inactive structure, and a
  // cache needs one more), so the chain keeps whole instances inside its budget, drawn clusters
  // before any caster, by keys of the instance and the eye; what it drops is a function of the
  // counts, and with the largest stop cut past the room a drawn instance is dropped. What this
  // holds: the hole counter sees a drawn instance the chain drops whole. What it no longer holds:
  // that the counter sees a drawn cluster the *cache* left unbuilt, which is how the starved walk
  // would fail; with a sixteenth of the cut's slots (14 usable) the control ran that path, and it
  // read 0 holes once in three runs and thousands in the rest. `cache_assign_main` serves drawn
  // misses before casters', from the free slots and then from the room, so the stop whose cut is
  // 246 leaves at least 246 - 14 - 164 = 68 drawn misses unbuilt in any order; why a run counted 0
  // holes there is open (roadmap T304, a control on the cache's path by counts).
  m.control_slots = 1;
  if (!walk_city(gpu.device, city, shape, ddc, starved, m.control_slots, 256, false, true,
                 m.control, error)) {
    m.skipped = error;
    return m;
  }
  return m;
}

}  // namespace

TEST_CASE("reflect city: a street of unique facades along a walk, frame by frame") {
  const CityMeasurement& m = measure_city();
  if (!m.skipped.empty()) {
    MESSAGE("skipped: " << m.skipped);
    return;
  }
  MESSAGE(std::string(m.full ? "the full city: " : "the standing city: ")
          << m.buildings << " unique buildings, " << m.triangles << " triangles, "
          << m.union_clusters << " clusters in every pair");
  report("as the device has it (shell 32 m)", m.device);
  if (!m.full) report("as the device has it, shell 256 m", m.device_shell);
  report(("bound (cache " + std::to_string(m.bound_slots) + " slots, budget " +
          (m.bound_budget_mib != 0 ? std::to_string(m.bound_budget_mib) + " MiB"
                                   : std::string("the device's")) +
          "), shell 32 m")
             .c_str(),
         m.bound);
  report("bound, shell 256 m", m.shell);
  report("starved (budget 1 MiB), shell 256 m", m.starved);
  report(("control (no cache, slot ceiling " + std::to_string(m.control_slots) +
          ", budget 1 MiB), shell 256 m")
             .c_str(),
         m.control);
  // What is true of the fixture: unique buildings with relief, met in the pane.
  CHECK(m.buildings >= (m.full ? 50u : 8u));
  CHECK(m.triangles >= (m.full ? 50u * 8000u : 8u * 2500u));
  CHECK(m.device.approach.buildings_seen > 0);
  // The short cache is short: at 256 m the first frame's drawn and caster misses pass its slots.
  CHECK(m.shell.first_misses > m.shell.cache_slots);
  if (m.full) CHECK(m.bound.first_misses > m.bound.cache_slots);
  // (i) The shell binds the pane: it loses more at 32 m than at 256 m.
  CHECK(m.bound.approach.lost > 0);
  CHECK(m.shell.approach.lost < m.bound.approach.lost);
  // (ii) A short cache moves no pixel while the frame's own set has room: the frame built what the
  // cache had no slot for, nothing drew nothing, nothing was dropped, and the pane lost exactly
  // what the whole cache's walk lost.
  CHECK(m.bound.approach_chain.cache_unbuilt == 0);
  CHECK(m.bound.approach_chain.dropped == 0);
  CHECK(m.bound.approach.lost == m.device.approach.lost);
  CHECK(m.bound.approach.should_meet == m.device.approach.should_meet);
  if (!m.full) {
    CHECK(m.shell.approach_chain.cache_overflow > 0);
    CHECK(m.shell.approach_chain.cache_unbuilt == 0);
    CHECK(m.shell.approach_chain.dropped == 0);
    CHECK(m.shell.approach.lost == m.device_shell.approach.lost);
    CHECK(m.shell.approach.should_meet == m.device_shell.approach.should_meet);
  }
  // (iii) The starved walk is starved — misses drew nothing, in the very frames whose pictures are
  // counted — and its picture has no hole: what drew nothing were casters, since a drawn miss is
  // placed first among the frame's misses (R264; before it, the glass front itself, a cached
  // instance, went missing from the traced picture in such a walk).
  CHECK(m.starved.first_misses > m.starved.cache_slots);
  CHECK(m.starved.approach_chain.cache_unbuilt > 0);
  CHECK(m.starved.approach.stop_unbuilt > 0);
  CHECK(m.starved.approach.holes == 0);
  // The control: with no cache and the drawn cut past the chain's room, the same counter sees the
  // holes a drawn instance dropped whole leaves. It is a control by counts (T300): the chain drops
  // by the counts alone, never by which miss the atomics placed first. It does not show the counter
  // sees a cluster the cache left unbuilt (T304). Its premise is the driver's bytes a cluster: the
  // 1 MiB limit falls under the largest stop cut (246) only above 4,262 bytes a cluster.
  CHECK(m.control.cache_slots == 0u);
  CHECK_MESSAGE(m.control.approach.stop_drawn_max > m.control.limit,
                "the control's premise failed: 1 MiB holds " << m.control.limit << " structures at "
                                                             << m.control.bytes_per_cluster
                                                             << " bytes a cluster");
  CHECK(m.control.approach_chain.dropped > 0);
  CHECK(m.control.approach.holes > 0);
}

TEST_CASE("reflect city: a building met in a pane stays met along the walk" * doctest::may_fail()) {
  // The open promise: along the approach, a building that stands within reach of a pane's rays is
  // in the structures on every frame once it has been, and a pane never shows the sky where it
  // stands. Today the eye's shell (32 m) binds it, not the cache (reflection-reach.md, "A city of
  // real facades"); a reach that covers the street — R260's far field, or a shell the owner raises
  // — is what lifts the may_fail. The far field, off by default, keeps it in a case of its own
  // (`reflect city: with the far field a building met in a pane stays met`, below).
  const CityMeasurement& m = measure_city();
  if (!m.skipped.empty()) {
    MESSAGE("skipped: " << m.skipped);
    return;
  }
  for (const WalkResult* w : {&m.device, &m.bound}) {
    MESSAGE(std::string(w == &m.device ? "as the device has it" : "bound")
            << ", shell 32 m: returns " << w->approach.returns << ", departures "
            << w->approach.departures << ", lost after seen " << w->approach.lost_after_seen
            << ", unbuilt " << w->approach_chain.cache_unbuilt);
    CHECK(w->approach.returns == 0);
    CHECK(w->approach.departures == 0);
    CHECK(w->approach.lost_after_seen == 0);
    CHECK(w->approach_chain.cache_unbuilt == 0);
  }
}

namespace {

// **The far field on the same city** (R260; reflection-reach.md, "The far field"): one walk as the
// device has it at today's 32 m shell with `renderer.reflect.far` on, beside the walk at 32 m and
// at 256 m without it (the standing city's three; the full city has no 256 m walk as the device
// has it, so there the 256 m column is the bound walk's).
struct FarCityMeasurement {
  bool done = false;
  bool full = false;
  std::string skipped;
  WalkResult far;            // the far field on, shell 32 m
  u32 far_meshes = 0;        // what the load built
  u32 far_clusters = 0;
  u32 far_source_clusters = 0;
  u64 far_bytes = 0;
  u64 shell_lost = 0;  // the pane's loss at 256 m without the far field
  u64 shell_should_meet = 0;
  u64 near_lost = 0;  // and at 32 m without it
};

const FarCityMeasurement& measure_far_city() {
  static FarCityMeasurement m;
  if (m.done) return m;
  m.done = true;
  const CityMeasurement& base = measure_city();
  if (!base.skipped.empty()) {
    m.skipped = base.skipped;
    return m;
  }
  m.full = base.full;
  m.near_lost = base.device.approach.lost;
  const WalkResult& shell = base.full ? base.shell : base.device_shell;
  m.shell_lost = shell.approach.lost;
  m.shell_should_meet = shell.approach.should_meet;
  Gpu gpu;
  if (!gpu.ok) {
    m.skipped = gpu.why;
    return m;
  }
  const RestoreCity restore;
  const Shape shape = city_shape();
  const test::TempDir tmp("renderer_reflect_city_far");
  City city;
  if (!tmp.ok() || !write_city(tmp, shape, city)) {
    m.skipped = "could not write the city";
    return m;
  }
  RenderSettings settings;
  settings.raster = RasterMode::RayTrace;
  settings.shadows = ShadowMode::RayTraced;
  settings.lod_px = k_lod_px;
  if (!tunables::apply_overrides("renderer.reflect.far=1")) {
    m.skipped = "no renderer.reflect.far tunable";
    return m;
  }
  Rig rig;
  if (!rig.build(gpu.device, city.scene, tmp.file("ddc"), settings)) {
    m.skipped = rig.error;
    return m;
  }
  const ReflectFar& far = rig.scene.reflect_far();
  // A device that traces with no cluster structures builds no far field (its log line says why):
  // nothing to hold, so the case skips as it does where nothing traces.
  if (!far.built()) {
    m.skipped = "this device builds no far field (no cluster structures, or nothing traced)";
    return m;
  }
  m.far_meshes = far.meshes;
  m.far_clusters = far.clusters;
  m.far_source_clusters = far.source_clusters;
  m.far_bytes = far.bytes;
  (void)tunables::apply_overrides("renderer.reflect.surfaces=3");
  if (!walk(rig, city, shape, false, false, m.far)) m.skipped = rig.error;
  return m;
}

}  // namespace

// The open promise above, kept by the far field at today's 32 m shell: a building the pane has
// shown is never lost from it again, and the pane loses no more than the 256 m shell's walk does
// without it (both 0 on the standing city).
TEST_CASE("reflect city: with the far field a building met in a pane stays met") {
  const FarCityMeasurement& m = measure_far_city();
  if (!m.skipped.empty()) {
    MESSAGE("skipped: " << m.skipped);
    return;
  }
  MESSAGE("far field: " << m.far_meshes << " meshes, " << m.far_clusters << " clusters of "
                        << m.far_source_clusters << " at the finest level, " << m.far_bytes
                        << " bytes");
  report("as the device has it, shell 32 m, the far field on", m.far);
  MESSAGE("the pane's loss: 32 m " << m.near_lost << ", 256 m " << m.shell_lost << " (of "
                                   << m.shell_should_meet << "), 32 m with the far field "
                                   << m.far.approach.lost << " (of " << m.far.approach.should_meet
                                   << ")");
  CHECK(m.far_meshes > 0);
  CHECK(m.far_clusters > 0);
  CHECK(m.far.approach.should_meet == m.shell_should_meet);
  CHECK(m.far.approach.lost <= m.shell_lost);
  CHECK(m.far.approach.returns == 0);
  CHECK(m.far.approach.departures == 0);
  CHECK(m.far.approach.lost_after_seen == 0);
}

TEST_CASE("reflect city: the city written out for a flight") {
  // With ENGINE_REFLECT_CITY_KEEP set, writes the case's city (the full one with
  // ENGINE_REFLECT_CITY_FULL set too) and keeps it, for engine-view's flights over the same files
  // (reflection-reach.md, "A city of real facades"); else nothing.
  if (test::detail::environment("ENGINE_REFLECT_CITY_KEEP").empty()) return;
  const test::TempDir tmp("renderer_reflect_city_files");
  REQUIRE(tmp.ok());
  City city;
  REQUIRE(write_city(tmp, city_shape(), city));
  tmp.keep();
  MESSAGE("the city is kept at " << city.scene << ": " << city.buildings.size() << " buildings, "
                                 << city.triangles << " triangles");
}
