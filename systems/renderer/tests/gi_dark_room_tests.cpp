// **What lights a sealed room, term by term: a report, and no verdict** (roadmap R576;
// docs/subsystems/renderer.md, "Indirect light: the world-space cache").
//
// A closed room with no light source should be black. This file does not hold that: it prints what
// the picture reads today and what each term's absence takes out of it, so that every source of
// the light is named before anything is designed. **The device case asserts nothing about black**,
// and a green says only that its premises held and its lines were printed.
//
//   1. **The premises, with no device.** The room is a hollow box: an inner shell facing in and an
//      outer one facing out. Each shell's every edge is shared by exactly two triangles that walk
//      it in opposite directions, so neither has an opening; the shells enclose the volumes they
//      were drawn with; the wall between them is thicker than one and a half of the coarsest cell
//      the cache's read can reach from this eye; and the scene loads as that one mesh, placed
//      once, with no lamp and no fire. The device case asks for the same room by the same
//      function, so it cannot fly another.
//   2. **The report.** At noon under a clear sky, at the bounce off, `sky`, `bounce`, and `bounce`
//      with the guide and the memory: the picture as set, then with one setting changed at a time. **Not
//      flown**, though other cases of the cache fly them: the guide alone and the memory alone
//      under `bounce`, the guide under `sky`, and `renderer.gi.spread`. They change where a cell's
//      rays go, how long it remembers and how its levels are weighed, not which lights reach the
//      room, and each more form of the bounce would be two more renderers and 604 frames. The
//      cache's other settings that those cases vary (`confident`, `show_level`, `face_blend`,
//      `shell_m`, `shell_rays`, `preroll`) stand at their defaults.
//
// How each term is taken out, with the settings the engine has:
//   - **the bounce**: `renderer.gi.mode off`, which is the first mode's run. It does not remove
//     light: with no cache the resolve takes the open sky's harmonics whole. Beside it, the
//     bounce's read alone out of the resolve while the cache fills as ever
//     (`renderer.resolve.sweep=-3`, R316), which puts the same harmonics back. Both lines are
//     therefore the bounce's light less the open sky's ambient, and neither is what it brings.
//   - **the hit fallback**: `renderer.gi.hit_fallback=false`, a renderer of its own, since it is
//     read at load. **Not alone**: the same setting has a hit read two levels of the cache in
//     place of four, so its line is both. Only a bounce's hit asks it; the other modes print that.
//   - **a pixel's lean on the open sky** where its cells hold few samples (`scene_ambient`): **no
//     setting takes it out**, so the case prints that, and it stands inside what is left.
//   - **the air** between the eye and the wall: **no setting takes it out alone**. The case draws
//     the radiance as it stands before the air (`renderer.resolve.stop_after=light_shadows`, R115),
//     which leaves the exposure out as well, and puts the exposure back by arithmetic, the air's
//     own transmittance over the room taken as one. The stopped frame is stored in 8 bits before
//     it is multiplied, so a code of it is about two codes at a clear noon's exposure. A mean over
//     the picture is usually finer than that; in an evenly lit room every pixel may round the same
//     way, and then the mean may be about a code out.
//   - **the sky's terms together** (`renderer.resolve.sweep=-8`, R316): the sun, the harmonics, the
//     air and the exposure out at once and the stand-in's light in their place. A different light,
//     not a share of this one: printed for completeness and never to be subtracted.
//   - **the sun**: not taken out, looked for. The shadow view counts the pixels its ray reaches.
//
// The settings pinned for every run: `renderer.gi.cache_mib=1024` and
// `renderer.gi.young_rays=false`, so that neither a full cache nor the order the rays are claimed
// in stands behind a difference; and no dither. The cache's samples may still differ from run to
// run, so two runs' means may differ a little.

#include "test_device.h"

#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/gfx/device.h>
#include <domain/gfx/gi_cache.h>
#include <domain/gfx/sky.h>
#include <domain/gfx/visibility_resolve.h>
#include <domain/scene_gen/scene_gen.h>
#include <domain/scene_gen/sky.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <utility>
#include <vector>

using namespace engine;
using namespace engine::renderer;

namespace {

constexpr u32 k_width = 320;
constexpr u32 k_height = 180;
// The frames the picture is read at: one and five seconds at sixty a second. Two marks say whether
// a mode's light is still falling; a longer hold would say where it ends, which naming the sources
// does not need. With the cache off nothing gathers, so that mode is read once, as soon as the
// exposure of a finished frame has come back.
//
// The frames flown, by arithmetic: a run as set ends four frames past its last mark, one a term, so
// 12 with the bounce off, 304 for `sky`, and 304 and the 300 of the run without the hit fallback
// for each of the two forms of `bounce`: 12 + 304 + 2 x (304 + 300) = 1,524, by six renderers.
constexpr u32 k_marks = 2;
constexpr u64 k_mark_frames[k_marks] = {60, 300};
constexpr u64 k_off_frames = 8;

// The room, metres: 6 by 3 by 8 inside, the walls, floor and roof 0.75 thick. Every number and
// every quarter of a side is exact in a float, so shared corners are the same bits.
constexpr Vec3 k_inner_lo{-3.0f, 0.0f, -4.0f};
constexpr Vec3 k_inner_hi{3.0f, 3.0f, 4.0f};
constexpr f32 k_wall_m = 0.75f;
constexpr u32 k_cuts = 4;  // each side of each face in four, so the shells have clusters to cull
constexpr f32 k_cell_scale = 0.004f;  // `renderer.gi.cell_scale`'s default, which the case requires

void put_u32(std::vector<u8>& out, u32 v) {
  for (u32 i = 0; i < 4; ++i)
    out.push_back(static_cast<u8>((v >> (8 * i)) & 0xffu));
}

void put_f32(std::vector<u8>& out, f32 v) { put_u32(out, std::bit_cast<u32>(v)); }

std::string text_of(u64 v) { return std::to_string(v); }
std::string text_of(f32 v) { return std::to_string(static_cast<double>(v)); }

struct RoomMesh {
  std::vector<Vec3> positions;
  std::vector<Vec3> normals;
  std::vector<u32> indices;
  u32 inner_indices = 0;  // the inner shell's, first; the outer shell's follow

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

  // The six faces of a box, facing out for `outward` 1 and in for -1.
  void box(Vec3 lo, Vec3 hi, f32 outward) {
    const f32 from[3] = {lo.x, lo.y, lo.z};
    const f32 to[3] = {hi.x, hi.y, hi.z};
    const auto cut = [&](u32 axis, u32 i) {
      return from[axis] +
             (to[axis] - from[axis]) * static_cast<f32>(i) / static_cast<f32>(k_cuts);
    };
    for (u32 axis = 0; axis < 3; ++axis) {
      const u32 u = (axis + 1) % 3;
      const u32 v = (axis + 2) % 3;
      for (u32 side = 0; side < 2; ++side) {
        const auto corner = [&](u32 i, u32 j) {
          f32 at[3] = {0.0f, 0.0f, 0.0f};
          at[axis] = side == 0 ? from[axis] : to[axis];
          at[u] = cut(u, i);
          at[v] = cut(v, j);
          return Vec3{at[0], at[1], at[2]};
        };
        f32 facing[3] = {0.0f, 0.0f, 0.0f};
        facing[axis] = side == 0 ? -outward : outward;
        const Vec3 normal{facing[0], facing[1], facing[2]};
        for (u32 i = 0; i < k_cuts; ++i) {
          for (u32 j = 0; j < k_cuts; ++j)
            quad(corner(i, j), corner(i + 1, j), corner(i + 1, j + 1), corner(i, j + 1), normal);
        }
      }
    }
  }
};

RoomMesh room_mesh() {
  const Vec3 wall{k_wall_m, k_wall_m, k_wall_m};
  RoomMesh m;
  m.box(k_inner_lo, k_inner_hi, -1.0f);
  m.inner_indices = static_cast<u32>(m.indices.size());
  m.box(k_inner_lo - wall, k_inner_hi + wall, 1.0f);
  return m;
}

// A GLB of one primitive and one white, rough material, u32 indices.
bool write_glb(const std::string& path, const RoomMesh& m) {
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
  const std::string count = text_of(u64{m.positions.size()});
  std::string json =
      "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],"
      "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"NORMAL\":1,"
      "\"TEXCOORD_0\":2},\"indices\":3,\"material\":0}]}],"
      "\"materials\":[{\"pbrMetallicRoughness\":{\"baseColorFactor\":[0.8,0.8,0.8,1],"
      "\"metallicFactor\":0,\"roughnessFactor\":0.9}}],"
      "\"accessors\":["
      "{\"bufferView\":0,\"componentType\":5126,\"count\":" +
      count + ",\"type\":\"VEC3\",\"min\":[" + text_of(lo.x) + "," + text_of(lo.y) + "," +
      text_of(lo.z) + "],\"max\":[" + text_of(hi.x) + "," + text_of(hi.y) + "," + text_of(hi.z) +
      "]},"
      "{\"bufferView\":1,\"componentType\":5126,\"count\":" +
      count +
      ",\"type\":\"VEC3\"},"
      "{\"bufferView\":2,\"componentType\":5126,\"count\":" +
      count +
      ",\"type\":\"VEC2\"},"
      "{\"bufferView\":3,\"componentType\":5125,\"count\":" +
      text_of(u64{m.indices.size()}) +
      ",\"type\":\"SCALAR\"}],"
      "\"bufferViews\":["
      "{\"buffer\":0,\"byteOffset\":0,\"byteLength\":" +
      text_of(u64{normal_offset}) + "},{\"buffer\":0,\"byteOffset\":" +
      text_of(u64{normal_offset}) + ",\"byteLength\":" + text_of(u64{uv_offset - normal_offset}) +
      "},{\"buffer\":0,\"byteOffset\":" + text_of(u64{uv_offset}) +
      ",\"byteLength\":" + text_of(u64{index_offset - uv_offset}) +
      "},{\"buffer\":0,\"byteOffset\":" + text_of(u64{index_offset}) +
      ",\"byteLength\":" + text_of(u64{index_bytes}) +
      "}],\"buffers\":[{\"byteLength\":" + text_of(u64{bin.size()}) + "}]}";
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

std::string slashes(const std::filesystem::path& p) {
  std::string s = p.string();
  for (char& c : s) {
    if (c == '\\') c = '/';
  }
  return s;
}

// One shell of the mesh, measured from its triangles and not from what it was asked to be.
struct ShellMeasure {
  u32 edges = 0;
  u32 open = 0;      // edges not shared by exactly two triangles walking them opposite ways
  f64 volume = 0.0;  // signed: positive where the faces look out, negative where they look in
  Vec3 lo;
  Vec3 hi;
};

ShellMeasure measure(const RoomMesh& m, u32 first, u32 count) {
  // Corners are one where their positions are the same bits: a crack a float wide is an opening.
  std::map<std::array<u32, 3>, u32> corners;
  std::map<std::pair<u32, u32>, std::array<u32, 2>> walked;
  const auto bits = [](f32 v) { return std::bit_cast<u32>(v == 0.0f ? 0.0f : v); };
  ShellMeasure out;
  out.lo = m.positions[m.indices[first]];
  out.hi = out.lo;
  f64 six = 0.0;
  for (u32 t = first; t < first + count; t += 3) {
    u32 id[3] = {0, 0, 0};
    f64 p[3][3] = {};
    for (u32 k = 0; k < 3; ++k) {
      const Vec3 at = m.positions[m.indices[t + k]];
      const std::array<u32, 3> key{bits(at.x), bits(at.y), bits(at.z)};
      const u32 next_id = static_cast<u32>(corners.size());
      id[k] = corners.try_emplace(key, next_id).first->second;
      p[k][0] = static_cast<f64>(at.x);
      p[k][1] = static_cast<f64>(at.y);
      p[k][2] = static_cast<f64>(at.z);
      out.lo = Vec3{std::fmin(out.lo.x, at.x), std::fmin(out.lo.y, at.y),
                    std::fmin(out.lo.z, at.z)};
      out.hi = Vec3{std::fmax(out.hi.x, at.x), std::fmax(out.hi.y, at.y),
                    std::fmax(out.hi.z, at.z)};
    }
    six += p[0][0] * (p[1][1] * p[2][2] - p[1][2] * p[2][1]) +
           p[0][1] * (p[1][2] * p[2][0] - p[1][0] * p[2][2]) +
           p[0][2] * (p[1][0] * p[2][1] - p[1][1] * p[2][0]);
    for (u32 k = 0; k < 3; ++k) {
      const u32 a = id[k];
      const u32 b = id[(k + 1) % 3];
      ++walked[std::make_pair(std::min(a, b), std::max(a, b))][a < b ? 0 : 1];
    }
  }
  out.edges = static_cast<u32>(walked.size());
  for (const auto& edge : walked) {
    if (edge.second[0] != 1 || edge.second[1] != 1) ++out.open;
  }
  out.volume = six / 6.0;
  return out;
}

struct Room {
  SceneDesc desc;
  Camera camera;
};

// **The room, and its premises held.** Both cases get it here, so the device case flies no room
// that was not measured closed. No device is touched.
Room sealed_room(const std::filesystem::path& dir) {
  Room room;
  room.camera.position = WorldPos{-2.0, 1.6, 3.0};
  room.camera.target = WorldPos{2.0, 1.0, -3.5};
  room.camera.znear = 0.05f;

  const RoomMesh mesh = room_mesh();
  const u32 indices = static_cast<u32>(mesh.indices.size());
  const ShellMeasure inner = measure(mesh, 0, mesh.inner_indices);
  const ShellMeasure outer = measure(mesh, mesh.inner_indices, indices - mesh.inner_indices);
  // Closed: a triangle has three edges and each is shared by two, so half as many again as there
  // are triangles, and none open.
  REQUIRE(inner.open == 0);
  REQUIRE(outer.open == 0);
  REQUIRE(inner.edges == mesh.inner_indices / 2);
  REQUIRE(outer.edges == (indices - mesh.inner_indices) / 2);
  REQUIRE(inner.volume == doctest::Approx(-(6.0 * 3.0 * 8.0)));
  REQUIRE(outer.volume == doctest::Approx(7.5 * 4.5 * 9.5));
  // The thinnest of the six walls.
  const f32 wall = std::min({inner.lo.x - outer.lo.x, inner.lo.y - outer.lo.y,
                             inner.lo.z - outer.lo.z, outer.hi.x - inner.hi.x,
                             outer.hi.y - inner.hi.y, outer.hi.z - inner.hi.z});
  // The coarsest cell the read's ladder reaches at the farthest inner corner. A read takes the
  // cells round its point, whose far sides are a cell and a half away at most.
  const WorldPos eye = room.camera.position;
  f64 farthest = 0.0;
  for (const Vec3& p : mesh.positions) {
    const DVec3 to{static_cast<f64>(p.x) - eye.x, static_cast<f64>(p.y) - eye.y,
                   static_cast<f64>(p.z) - eye.z};
    farthest = std::max(farthest, length(to));  // the outer corners too: farther, so no smaller
  }
  const u32 level = std::min(
      gfx::gi_level(static_cast<f32>(farthest), k_cell_scale) + gfx::k_gi_ladder - 1u,
      gfx::k_gi_levels - 1u);
  const f64 cell_m = static_cast<f64>(gfx::gi_cell_mm(level)) / 1000.0;
  REQUIRE(static_cast<f64>(wall) >= 1.5 * cell_m);
  // The eye is inside, clear of the walls by more than the near plane.
  const f64 clear = std::min({eye.x - static_cast<f64>(inner.lo.x),
                              eye.y - static_cast<f64>(inner.lo.y),
                              eye.z - static_cast<f64>(inner.lo.z),
                              static_cast<f64>(inner.hi.x) - eye.x,
                              static_cast<f64>(inner.hi.y) - eye.y,
                              static_cast<f64>(inner.hi.z) - eye.z});
  REQUIRE(clear > 0.5);

  const std::string path = slashes(dir / "room.glb");
  REQUIRE(write_glb(path, mesh));
  room.desc.meshes.push_back(path);
  room.desc.ddc = slashes(dir / "ddc");
  room.desc.instances.push_back(SceneInstance{0, Transform3{}});
  // A clear summer noon: the sun and the sky are outside, and there is no moon.
  scene::Sky sky;
  sky.latitude_deg = 40.0f;
  sky.day_of_year = 172.0f;
  sky.turbidity = 2.5f;
  sky.moon = false;
  sky.exposure = scene::SkyExposure::Auto;  // metered from the light outside, never the picture
  room.desc.sky = sky;
  REQUIRE(scene_gen::GeneratorRegistry::global().find_sky("earth") != nullptr);

  // What the loader makes of it: the one mesh, placed once, and nothing that shines.
  SceneData data;
  std::string error;
  REQUIRE_MESSAGE(load_scene(room.desc, data, error), error);
  REQUIRE(data.parts.size() == 1);
  REQUIRE(data.instances.size() == 1);
  REQUIRE(data.lamps.empty());
  REQUIRE(data.fires.empty());
  MESSAGE("dark room: " << indices / 3 << " triangles, inner shell " << inner.edges
                        << " edges and outer " << outer.edges << ", none open; the thinnest wall "
                        << static_cast<double>(wall) << " m over a coarsest cell of " << cell_m
                        << " m; one mesh placed once, no lamp, no fire");
  return room;
}

// The display's shoulder (sky.slang's `sky_tone1`) at the engine's own knee.
f64 shoulder(f64 x) {
  const f64 s = static_cast<f64>(gfx::k_sky_shoulder);
  return x <= s ? x : s + (1.0 - s) * (1.0 - std::exp(-(x - s) / (1.0 - s)));
}

// What a code of light is as a share of the display's white, and back.
f64 light_of(f64 code) { return std::pow(code / 255.0, 2.2); }
f64 code_of(f64 light) { return 255.0 * std::pow(light, 1.0 / 2.2); }

// A code of the frame stopped before the air is radiance through the transfer curve alone. The
// frame's exposure, the shoulder and the curve again make it the code the picture would show if the
// air were not there: the exposure put back by arithmetic.
f64 without_air(f64 stopped, f64 exposure) {
  return code_of(shoulder(light_of(stopped) * exposure));
}

struct Reading {
  f64 mean = 0.0;   // codes, over every pixel's red, green and blue
  f64 light = 0.0;  // the same pixels' light, a share of white, before the transfer curve
  f64 worst = 0.0;  // the brightest channel of any pixel, in codes
  u32 x = 0;
  u32 y = 0;
};

// Three values a pixel, the picture's width a row.
Reading read_codes(const std::vector<f64>& rgb) {
  Reading out;
  for (usize i = 0; i < rgb.size(); ++i) {
    out.mean += rgb[i];
    out.light += light_of(rgb[i]);
    if (rgb[i] > out.worst) {
      const u32 pixel = static_cast<u32>(i / 3);
      out.worst = rgb[i];
      out.x = pixel % k_width;
      out.y = pixel / k_width;
    }
  }
  const f64 count = static_cast<f64>(rgb.size());
  out.mean /= count;
  out.light /= count;
  return out;
}

std::vector<f64> codes_of(const CapturedFrame& shot) {
  std::vector<f64> rgb;
  rgb.reserve(usize{k_width} * k_height * 3);
  for (usize p = 0; p < usize{k_width} * k_height; ++p) {
    for (usize c = 0; c < 3; ++c)
      rgb.push_back(static_cast<f64>(shot.color[p * 4 + c]));
  }
  return rgb;
}

// A tunable set for the length of a scope.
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
  ScopedTunable(const ScopedTunable&) = delete;
  ScopedTunable& operator=(const ScopedTunable&) = delete;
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

struct Rig {
  SceneData data;
  ResolvedSettings resolved;
  GpuScene scene;
  SceneRenderer renderer;
  std::string error;
  u64 flown = 0;  // frames drawn, and the next one's index

  bool build(const gfx::Device& device, const SceneDesc& desc) {
    RenderSettings settings;
    settings.shadows = ShadowMode::RayTraced;
    settings.lights = false;  // the stand-in's orbiting lights: the scene has no lamp of its own
    settings.dither = false;
    if (!load_scene(desc, data, error)) return false;
    resolve_settings(settings, device.features(), &data, resolved);
    const RenderAvailability availability = check_availability(resolved, device.features());
    if (availability != RenderAvailability::Ok) {
      error = unavailable_reason(availability, device);
      return false;
    }
    if (!scene.create(device, data, resolved, &error)) return false;
    SceneRenderer::Desc rd;
    rd.accumulation_budget = renderer_test::unstated_budget();
    rd.width = k_width;
    rd.height = k_height;
    return renderer.create(device, scene, resolved, rd, &error);
  }

  FrameDesc next_frame(const Camera& camera) const {
    FrameDesc frame;
    frame.camera = camera;
    frame.frame_index = flown;
    frame.sky_time_s = 12.0 * 3600.0;  // noon, held
    return frame;
  }

  // Draws until the next frame is the `count`th.
  void hold(const Camera& camera, u64 count) {
    while (flown + 1 < count) {
      REQUIRE_MESSAGE(renderer.render_offscreen(next_frame(camera), &error), error);
      ++flown;
    }
  }

  // The next frame, read back. Every pixel of it is wall, or the room is not closed.
  CapturedFrame shoot(const Camera& camera, gfx::ResolveMode view = gfx::ResolveMode::Shaded) {
    FrameDesc frame = next_frame(camera);
    frame.view_mode = static_cast<u32>(view);
    CaptureChannels channels;
    channels.depth = true;  // what counts the covered pixels
    CapturedFrame shot;
    REQUIRE_MESSAGE(renderer.capture(frame, channels, shot, &error), error);
    ++flown;
    REQUIRE(shot.width == k_width);
    REQUIRE(shot.height == k_height);
    REQUIRE(shot.color.size() == usize{k_width} * k_height * 4);
    REQUIRE(shot.covered == k_width * k_height);
    return shot;
  }
};

// One renderer's readings at one mark: the picture as set, and the terms the resolve can leave out
// of a frame at run time, each on a frame of its own straight after it.
struct Terms {
  Reading as_set;
  Reading air_out;
  Reading read_out;
  Reading sky_out;
  u64 frames = 0;     // flown up to and with `as_set`'s
  u32 rolled = 0;     // channels of `air_out` past the shoulder's knee, where the roll-off bends
  u32 saturated = 0;  // channels of the stopped frame at 255: their radiance is not known
  u32 sunlit = 0;     // pixels the sun's ray reaches
  f64 exposure = 0.0;
  f64 ev100 = 0.0;
};

Terms take_terms(Rig& rig, const Camera& camera) {
  Terms out;
  REQUIRE(resolve_stop_word(rig.flown) == 0u);  // neither the stop nor a term: the picture
  out.as_set = read_codes(codes_of(rig.shoot(camera)));
  out.frames = rig.flown;
  const SkyStats& sky = rig.renderer.stats().sky;
  REQUIRE(sky.active);
  REQUIRE(sky.sun_elevation_deg > 45.0f);
  REQUIRE(sky.exposure > 0.0f);
  out.exposure = static_cast<f64>(sky.exposure);
  out.ev100 = static_cast<f64>(sky.ev100);
  {
    const ScopedTunable stop("renderer.resolve.stop_after", "light_shadows");
    REQUIRE(resolve_stop_tunable(rig.flown) == static_cast<u32>(gfx::ResolveStop::LightShadows));
    std::vector<f64> rgb = codes_of(rig.shoot(camera));
    for (f64& code : rgb) {
      if (code >= 255.0) ++out.saturated;
      if (light_of(code) * out.exposure > static_cast<f64>(gfx::k_sky_shoulder)) ++out.rolled;
      code = without_air(code, out.exposure);
    }
    out.air_out = read_codes(rgb);
  }
  {
    const ScopedTunable sweep("renderer.resolve.sweep", "-3");
    REQUIRE(resolve_sweep_word(rig.flown) == gfx::k_resolve_diagnose_bounce);
    out.read_out = read_codes(codes_of(rig.shoot(camera)));
  }
  {
    const ScopedTunable sweep("renderer.resolve.sweep", "-8");
    REQUIRE(resolve_sweep_word(rig.flown) == gfx::k_resolve_diagnose_sky);
    out.sky_out = read_codes(codes_of(rig.shoot(camera)));
  }
  REQUIRE(resolve_stop_word(rig.flown) == 0u);
  // The shadow view: 255 where the sun's ray reaches, 0 where it is blocked, 128 where the wall
  // faces away from it and none is asked.
  const CapturedFrame shade = rig.shoot(camera, gfx::ResolveMode::Shadow);
  for (usize p = 0; p < usize{k_width} * k_height; ++p) {
    if (shade.color[p * 4] > 192) ++out.sunlit;
  }
  return out;
}

std::string reading_text(const char* what, const Reading& r) {
  char line[256];
  std::snprintf(line, sizeof(line),
                "\n  %-48s mean %6.2f codes, light %.5f of white, worst %5.1f at (%u, %u)", what,
                r.mean, r.light, r.worst, r.x, r.y);
  return line;
}

// A term's line: what the picture reads without it, and what its absence takes from the picture as
// set. A negative figure is a term whose absence adds light.
std::string absence_text(const char* what, const Reading& without, const Reading& as_set) {
  const f64 share =
      as_set.light > 0.0 ? 100.0 * (as_set.light - without.light) / as_set.light : 0.0;
  char line[128];
  std::snprintf(line, sizeof(line), "; its absence takes %.2f codes, %.1f %% of the light",
                as_set.mean - without.mean, share);
  return reading_text(what, without) + line;
}

struct ModeRow {
  const char* name;
  const char* mode;    // `renderer.gi.mode`
  const char* guided;  // `renderer.gi.guide` and `renderer.gi.memory`
  GiMode resolved;
};

constexpr ModeRow k_modes[] = {{"off", "off", "false", GiMode::Off},
                               {"sky", "sky", "false", GiMode::Sky},
                               {"bounce", "bounce", "false", GiMode::Bounce},
                               {"bounce with guide and memory", "bounce", "true", GiMode::Bounce}};

// Every switch the run was asked for, read back from what the renderer was made with.
void require_as_asked(const Rig& rig, const ModeRow& row, bool hit_fallback) {
  const bool guided = std::strcmp(row.guided, "true") == 0;
  REQUIRE(rig.renderer.sky().active());
  REQUIRE(rig.resolved.gi_mode == row.resolved);
  REQUIRE(rig.resolved.gi_guide == guided);
  REQUIRE(rig.resolved.gi_memory == guided);
  REQUIRE_FALSE(rig.resolved.gi_spread);
  REQUIRE(rig.resolved.gi_hit_fallback == hit_fallback);
  REQUIRE(rig.resolved.gi_cache_bytes == (u64{1024} << 20));
  REQUIRE_FALSE(rig.resolved.gi_young_rays);
  REQUIRE(rig.resolved.gi_cell_scale == k_cell_scale);
  REQUIRE((rig.renderer.resolve_diagnose() & gfx::k_resolve_diagnose_sweep) != 0u);
}

}  // namespace

// The premises on their own, so a machine with no card still says whether the room is closed; and
// the arithmetic that puts the exposure back.
TEST_CASE("gi dark room: the sealed room has no opening and nothing in it shines") {
  const test::TempDir tmp("renderer_dark_room_premise");
  const Room room = sealed_room(tmp.native());
  CHECK(room.desc.instances.size() == 1);

  // At an exposure of one a stopped code is the picture's own below the shoulder's knee (code 202),
  // and at four it is the code of four times the light.
  for (u32 code = 0; code <= 200; ++code) {
    const f64 c = static_cast<f64>(code);
    CHECK(without_air(c, 1.0) == doctest::Approx(c));
  }
  CHECK(without_air(50.0, 4.0) == doctest::Approx(50.0 * std::pow(4.0, 1.0 / 2.2)));
  CHECK(without_air(255.0, 100.0) <= 255.0);
}

// **It reports and it decides nothing.** Its REQUIREs are its premises: the closed room, the scene
// loaded, the captures' size and cover, the sun up, each switch read back as set. No number it
// prints is held to anything, black least of all: today's picture is not black, by what R576 says.
// Its lines are the product, so whoever runs it keeps them whole.
TEST_CASE("gi dark room: a report of what lights a sealed room by term that decides nothing") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("dark room: skipped and nothing reported: " << gpu.why);
    return;
  }
  const test::TempDir tmp("renderer_dark_room_report");
  const Room room = sealed_room(tmp.native());
  const ScopedTunable cache("renderer.gi.cache_mib", "1024");
  const ScopedTunable young("renderer.gi.young_rays", "false");
  // The resolve's measurement form, its word 0 on every frame but the ones that ask for a term:
  // that word draws the bytes the plain form draws (shadow_caster_tests.cpp holds it, R316).
  const ScopedTunable form("renderer.resolve.sweep", "1000000");

  MESSAGE(
      "dark room, how to read it: every line is the whole picture's mean, its light as a share of "
      "white and its brightest channel, drawn with one setting changed, and what that takes. "
      "Compare terms by their share of the light, not by codes, which the display's curve bends. A "
      "negative share is a term whose absence lets more light in. The two lines with the bounce "
      "off, or its read out, are the bounce's light LESS the open sky's ambient, which comes back "
      "whole in its place: neither says what the bounce brings. The line with the air out does, "
      "where the sun reaches no pixel: what is left there is the indirect light alone. The hit "
      "fallback's setting takes out two things at once, the fallback's light and the two coarsest "
      "of the four levels a hit reads, so its share is not the fallback's alone; it is part of "
      "that indirect light. A pixel's own lean on the open sky, where its cells hold few samples, "
      "could not be separated: no setting takes it out, and it stands inside what is left. The air "
      "could not be separated by a setting either: none takes it out alone, so its line is "
      "arithmetic on a frame stopped before it. Black is 0.00 codes. Nothing here is asserted, and "
      << k_width << "x" << k_height << " is no measure of another resolution's cache");

  Reading bounce_off;  // the first mode's picture: what every other mode reads with the bounce off
  for (const ModeRow& row : k_modes) {
    const ScopedTunable mode("renderer.gi.mode", row.mode);
    const ScopedTunable guide("renderer.gi.guide", row.guided);
    const ScopedTunable memory("renderer.gi.memory", row.guided);
    const bool off = row.resolved == GiMode::Off;
    const bool bounces = row.resolved == GiMode::Bounce;
    const u32 marks = off ? 1u : k_marks;

    Terms terms[k_marks];
    {
      const ScopedTunable fallback("renderer.gi.hit_fallback", "true");
      Rig rig;
      REQUIRE_MESSAGE(rig.build(gpu.device, room.desc), rig.error);
      require_as_asked(rig, row, true);
      for (u32 i = 0; i < marks; ++i) {
        rig.hold(room.camera, off ? k_off_frames : k_mark_frames[i]);
        terms[i] = take_terms(rig, room.camera);
      }
    }
    Reading fallback_out[k_marks];
    if (bounces) {
      const ScopedTunable fallback("renderer.gi.hit_fallback", "false");
      Rig rig;
      REQUIRE_MESSAGE(rig.build(gpu.device, room.desc), rig.error);
      require_as_asked(rig, row, false);
      for (u32 i = 0; i < marks; ++i) {
        rig.hold(room.camera, k_mark_frames[i]);
        fallback_out[i] = read_codes(codes_of(rig.shoot(room.camera)));
      }
    }
    if (off) bounce_off = terms[0].as_set;

    for (u32 i = 0; i < marks; ++i) {
      const Terms& t = terms[i];
      std::string report = std::string("dark room, bounce mode ") + row.name + ", " +
                           text_of(t.frames) + " frames flown, exposure " +
                           std::to_string(t.exposure) + " (EV100 " + std::to_string(t.ev100) + ")";
      report += reading_text("every term on", t.as_set);
      if (off) {
        report += "\n  the bounce off: this is that run, the open sky's harmonics whole";
      } else {
        report += absence_text("the bounce off, the open sky's ambient back", bounce_off, t.as_set);
      }
      if (bounces) {
        report += absence_text("the hit fallback off, a hit's ladder cut to two", fallback_out[i],
                               t.as_set);
      } else {
        report += "\n  the hit fallback off: not run, only a bounce's hit asks it";
      }
      if (!off) {
        report += "\n  a pixel's lean on the open sky where its cells hold few samples: could not "
                  "be separated, no setting takes it out";
      }
      report += absence_text("the air out (by arithmetic, no switch)", t.air_out, t.as_set);
      report += "\n    of its channels " + text_of(u64{t.rolled}) + " are past the shoulder and " +
                text_of(u64{t.saturated}) + " saturated before the exposure (their share is not to "
                "be read)";
      report += absence_text("the bounce's read out (sweep term 3)", t.read_out, t.as_set);
      report += reading_text("the sky's terms out (sweep term 8)", t.sky_out);
      report += "; the stand-in's light in their place, not a share";
      report += "\n  the sun's ray reaches " + text_of(u64{t.sunlit}) + " of " +
                text_of(u64{k_width} * k_height) + " pixels";
      MESSAGE(report);
    }
  }
}
