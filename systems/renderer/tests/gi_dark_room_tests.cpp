// **What lights a sealed room, term by term: a report and one verdict** (roadmap R576;
// docs/subsystems/renderer.md, "A sealed room, reported term by term").
//
// A closed room with no light source should be black. Today's picture is not, and this file does
// not hold that it is: it prints what the picture reads and what each term's absence takes out of
// it, so that every source of the light is named before anything is designed. **One thing is
// asserted**: with the bounce off and every term out the room is black, so the list of terms is
// whole for that picture. If it is not black there is another source, and that is the finding.
//
//   1. **The premises, with no device.** The room is a hollow box: an inner shell facing in and an
//      outer one facing out. Each shell's every edge is shared by exactly two triangles that walk
//      it in opposite directions, so neither has an opening; the shells enclose the volumes they
//      were drawn with; the wall between them is thicker than one and a half of the coarsest cell
//      the cache's read can reach from this eye; and the scene loads as that one mesh, placed
//      once, with no lamp and no fire. The device case asks for the same room by the same
//      function, so it cannot fly another.
//   2. **The mask, with no device.** The tunable's default and range, and which pipelines are given
//      the constant and which are not; and the shaders' own bits against the header's.
//   3. **The report.** At noon under a clear sky, at the bounce off, at `sky` and at `bounce`: the
//      picture as set, then with each term out alone, then with all four out.
//      **Not flown**: `bounce` with the guide and the memory (both off by default), and what other
//      cases of the cache vary (`renderer.gi.spread`, `confident`, `show_level`, `face_blend`, the
//      shell). They change where a cell's rays go, how long it remembers and how its levels are
//      weighed, not which lights reach the room.
//
// The terms and their bits (`renderer.debug.dark_room_terms`, a diagnosis's tool; a specialization
// constant, so each mask is a renderer of its own):
//   - 1, **the air's in-scatter** between the eye and the wall.
//   - 2, **a pixel's lean on the open sky** where its cells hold few samples (`scene_ambient`), and
//     with it what `renderer.gi.far_lift` leans, which is 0 by default and starts past any room.
//   - 4, **the hit fallback's share of the sky**, with the hit's ladder of four levels kept.
//   - 8, **the open sky's ambient**, which the resolve takes whole where no cache is read.
//
// **Which bits do nothing where**, by reading the shaders. With the bounce off, 2 and 4: the
// ambient returns before any cell is read, and no ray of the bounce is traced. Under `sky`, 4 and
// 8: a ray brings the sky or nothing and asks nothing at its hit, and the cache is read. Under
// `bounce`, 8: the cache is read. Such a bit is flown with the bounce off, where a flight is eight
// frames and its line of no change is a check on the others, and not flown under a cache.
//
// **What the assertion proves, then**: with the bounce off, the open sky's ambient and the air's
// in-scatter are all the light there is in the box, the sun's and any other term's being none. It
// says nothing of the cache. **It is read at a dark room's exposure**, EV100 6.5 (`k_dark_ev100`),
// and not at the noon sky's, which shows about 446 times less of the same light: at noon's a source
// that a room's own exposure draws at up to about 24 codes would still read 1 and pass, and a list
// with such a source missing is not whole. The same picture at noon's is printed beside it.
// Nothing but light can turn it red: the dither is off, and the encode takes no light to code 0.
//
// **Under `sky` and `bounce`** what is left with all four out is the light the cells themselves
// hold, less the weight they lack. In a sealed room they should hold none: every ray stops on a
// wall, no wall shines, and nothing else is left to light one. So stored light here is itself a
// finding, a ray that got out or a source not named. It is reported and not asserted.
//
// Beside the bits, two lines by other means, as checks:
//   - `renderer.gi.hit_fallback=false` with `renderer.gi.hit_two_levels=true` under `bounce`: the
//     fallback out **and** the hit's ladder cut from four levels to two, so what it takes past bit
//     4's line is the shorter ladder's. One setting did both until R591; the first alone is bit 4
//     by a setting.
//   - the air by arithmetic: the frame stopped before it (`renderer.resolve.stop_after`, R115)
//     leaves the exposure out as well, which is put back here, the air's own transmittance over the
//     room taken as one. The stopped frame is stored in 8 bits before it is multiplied, so a code
//     of it is about two codes at a clear noon's exposure, and in an evenly lit room every pixel
//     may round the same way. It should agree with bit 1's line to about a code.
// And the sun is looked for: the shadow view counts the pixels its ray reaches.
//
// The settings pinned for every run: `renderer.gi.cache_mib=1024` and
// `renderer.gi.young_rays=false`, so that neither a full cache nor the order the rays are claimed
// in stands behind a difference; and no dither. The cache's samples may still differ from run to
// run, so two runs' means may differ a little, and the bits' shares need not add up to all four's.

#include "test_device.h"

#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/gfx/dark_room.h>
#include <domain/gfx/device.h>
#include <domain/gfx/gi_cache.h>
#include <domain/gfx/sky.h>
#include <domain/gfx/visibility_resolve.h>
#include <domain/scene_gen/scene_gen.h>
#include <domain/scene_gen/sky.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/dark_room.h>
#include <systems/renderer/early_pipelines.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_pipeline_descs.h>
#include <systems/renderer/scene_pipeline_list.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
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
// The frames flown, by arithmetic. A run as set ends two frames past its last mark (the frame
// stopped before the air, the shadow view); one with all four terms out ends one past it (the same
// picture at the dark exposure); every other run ends on it.
//   the bounce off: 8 + 2, five masks of 8, and 1                     51, by 6 renderers
//   `sky`: 300 + 2, three masks of 300, and 1                      1,203, by 4
//   `bounce`: 300 + 2, four masks of 300, 1, the setting's 300     1,803, by 6
// 3,057 frames in all, by sixteen renderers made one after another.
constexpr u32 k_marks = 2;
constexpr u64 k_mark_frames[k_marks] = {60, 300};
constexpr u64 k_off_frames = 8;

// **The exposure the one assertion is read at**, fixed, EV100. It is the one at which light in a
// closed box by day was first reported (roadmap R332: a station underground drew white at 6.5 under
// the afternoon's sky), and the one docs/experiments/closed-room-at-noon.md finds right for such a
// room: it is within a stop of a platform's 150 lux. The exposure of R576's own trial is not known.
constexpr f32 k_dark_ev100 = 6.5f;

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
  u32 open_edges = ~0u;  // of both shells, measured: 0 is a sealed box
};

// **The room, and its premises held.** Two cases get it here, so the device case flies no room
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
  room.open_edges = inner.open + outer.open;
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
  for (u32 p = 0; p < k_width * k_height; ++p) {
    for (u32 c = 0; c < 3; ++c)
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
  ExposureRequest exposure;  // the next frames': as made, the scene's own rule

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
    frame.exposure = exposure;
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

// The premises a flight's light rests on: the sun is up outside, and the picture is exposed.
void require_lit_outside(const Rig& rig) {
  const SkyStats& sky = rig.renderer.stats().sky;
  REQUIRE(sky.active);
  REQUIRE(sky.sun_elevation_deg > 45.0f);
  REQUIRE(sky.exposure > 0.0f);
}

// The renderer with no term out, at one mark: the picture as set and, each on a frame of its own
// straight after it, the picture stopped before the air and the sun's reach.
struct Terms {
  Reading as_set;
  Reading air_out;    // by arithmetic (`without_air`)
  u64 frames = 0;     // flown up to and with `as_set`'s
  u32 rolled = 0;     // channels of `air_out` past the shoulder's knee, where the roll-off bends
  u32 saturated = 0;  // channels of the stopped frame at 255: their radiance is not known
  u32 sunlit = 0;     // pixels the sun's ray reaches
  f64 exposure = 0.0;
  f64 ev100 = 0.0;
};

Terms take_terms(Rig& rig, const Camera& camera) {
  Terms out;
  REQUIRE(resolve_stop_word(rig.flown) == 0u);  // no stage left out: the picture
  out.as_set = read_codes(codes_of(rig.shoot(camera)));
  out.frames = rig.flown;
  require_lit_outside(rig);
  const SkyStats& sky = rig.renderer.stats().sky;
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
  REQUIRE(resolve_stop_word(rig.flown) == 0u);
  // The shadow view: 255 where the sun's ray reaches, 0 where it is blocked, 128 where the wall
  // faces away from it and none is asked.
  const CapturedFrame shade = rig.shoot(camera, gfx::ResolveMode::Shadow);
  for (u32 p = 0; p < k_width * k_height; ++p) {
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

f64 share_of(f64 light, const Reading& as_set) {
  return as_set.light > 0.0 ? 100.0 * light / as_set.light : 0.0;
}

// A term's line: what the picture reads without it, and what its absence takes from the picture as
// set. A negative figure is a term whose absence adds light.
std::string absence_text(const char* what, const Reading& without, const Reading& as_set) {
  char line[128];
  std::snprintf(line, sizeof(line), "; its absence takes %.2f codes, %.1f %% of the light",
                as_set.mean - without.mean, share_of(as_set.light - without.light, as_set));
  return reading_text(what, without) + line;
}

// The masks flown: each term out alone, then all four.
struct MaskRow {
  u32 mask;
  const char* what;
};
constexpr u32 k_masks = 5;
constexpr MaskRow k_mask_rows[k_masks] = {
    {gfx::k_dark_room_air, "bit 1, the air's in-scatter out"},
    {gfx::k_dark_room_lean, "bit 2, the pixel's lean on the open sky out"},
    {gfx::k_dark_room_fallback, "bit 4, the hit fallback out, its ladder kept"},
    {gfx::k_dark_room_ambient, "bit 8, the open sky's ambient out"},
    {gfx::k_dark_room_all, "15, all four out"}};
constexpr u32 k_all_row = k_masks - 1u;

struct ModeRow {
  const char* name;  // and `renderer.gi.mode`
  GiMode resolved;
  u32 idle;  // the bits that gate nothing there, by the reading at the head of this file
};
constexpr ModeRow k_modes[] = {
    {"off", GiMode::Off, gfx::k_dark_room_lean | gfx::k_dark_room_fallback},
    {"sky", GiMode::Sky, gfx::k_dark_room_fallback | gfx::k_dark_room_ambient},
    {"bounce", GiMode::Bounce, gfx::k_dark_room_ambient}};

bool gates(const ModeRow& row, u32 mask) { return (mask & ~row.idle) != 0u; }
bool flown(const ModeRow& row, u32 mask) { return row.resolved == GiMode::Off || gates(row, mask); }
u32 marks_of(const ModeRow& row) { return row.resolved == GiMode::Off ? 1u : k_marks; }
u64 mark_frame(const ModeRow& row, u32 mark) {
  return row.resolved == GiMode::Off ? k_off_frames : k_mark_frames[mark];
}

// Every switch the run was asked for, read back from what the renderer was made with.
void require_as_asked(const Rig& rig, const ModeRow& row, bool hit_fallback, u32 mask) {
  REQUIRE(rig.renderer.sky().active());
  REQUIRE(rig.resolved.gi_mode == row.resolved);
  REQUIRE_FALSE(rig.resolved.gi_guide);
  REQUIRE_FALSE(rig.resolved.gi_memory);
  REQUIRE_FALSE(rig.resolved.gi_spread);
  REQUIRE(rig.resolved.gi_hit_fallback == hit_fallback);
  REQUIRE(rig.resolved.gi_hit_two_levels == !hit_fallback);  // R591: `fly` moves the two together
  REQUIRE(rig.resolved.gi_cache_bytes == (u64{1024} << 20));
  REQUIRE_FALSE(rig.resolved.gi_young_rays);
  REQUIRE(rig.resolved.gi_cell_scale == k_cell_scale);
  REQUIRE(dark_room_terms_tunable() == mask);
}

// One renderer made with `mask`, flown from its first frame and read at each mark. The mask is a
// specialization constant, so it is set before the renderer is made and held while it draws.
struct Flight {
  Reading at[k_marks];
  Reading at_dark[k_marks];  // the frame after, at `k_dark_ev100`: only with all four terms out
  u32 terms = 0;             // the mask as the tunable read it back
  GiMode mode = GiMode::Bounce;
};

Flight fly(const gfx::Device& device, const Room& room, const ModeRow& row, u32 mask,
           bool hit_fallback) {
  const std::string value = text_of(u64{mask});
  const ScopedTunable terms("renderer.debug.dark_room_terms", value.c_str());
  const ScopedTunable fallback("renderer.gi.hit_fallback", hit_fallback ? "true" : "false");
  const ScopedTunable two_levels("renderer.gi.hit_two_levels", hit_fallback ? "false" : "true");
  Rig rig;
  REQUIRE_MESSAGE(rig.build(device, room.desc), rig.error);
  require_as_asked(rig, row, hit_fallback, mask);
  Flight out;
  out.terms = dark_room_terms_tunable();
  out.mode = rig.resolved.gi_mode;
  for (u32 i = 0; i < marks_of(row); ++i) {
    rig.hold(room.camera, mark_frame(row, i));
    REQUIRE(resolve_stop_word(rig.flown) == 0u);
    out.at[i] = read_codes(codes_of(rig.shoot(room.camera)));
    require_lit_outside(rig);
    if (mask != gfx::k_dark_room_all) continue;
    // The exposure multiplies the finished light and nothing the cache keeps, so the frames after
    // are the ones they would have been.
    rig.exposure.fixed = true;
    rig.exposure.ev100 = k_dark_ev100;
    out.at_dark[i] = read_codes(codes_of(rig.shoot(room.camera)));
    REQUIRE(rig.renderer.stats().sky.ev100 == k_dark_ev100);  // that frame's, read back
    rig.exposure = ExposureRequest{};
  }
  return out;
}

// What the settings resolve to on a device that traces: for the case that needs no device.
ResolvedSettings resolved_traced() {
  gfx::DeviceFeatures features;
  features.mesh_shader = true;
  features.buffer_int64_atomics = true;
  features.ray_query = true;
  features.acceleration_structure = true;
  features.cluster_acceleration_structure = true;
  RenderSettings asked;
  asked.shadows = ShadowMode::RayTraced;
  ResolvedSettings out;
  resolve_settings(asked, features, nullptr, out);
  return out;
}

bool same_constants(const gfx::Specialization& a, const gfx::Specialization& b) {
  if (a.count != b.count) return false;
  for (u32 i = 0; i < a.count; ++i) {
    if (a.ids[i] != b.ids[i] || a.values[i] != b.values[i]) return false;
  }
  return true;
}

u32 times_given(const gfx::Specialization& spec, u32 id) {
  u32 times = 0;
  for (u32 i = 0; i < spec.count; ++i)
    times += spec.ids[i] == id ? 1u : 0u;
  return times;
}

// How many lines of `path` hold `text`, and the last of them.
u32 lines_holding(const std::string& path, const std::string& text, std::string& last) {
  std::ifstream in(path);
  std::string line;
  u32 found = 0;
  while (std::getline(in, line)) {
    if (line.find(text) == std::string::npos) continue;
    ++found;
    last = line;
  }
  return found;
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

// The mask is given to the resolve, to the bounce's sample and to the water's reflection pass,
// whose constants are the resolve's own choice though no bit acts there, and to no other pipeline;
// at its default none is given it. The resolve by pixel class takes it too
// (`dark_room_specialize`, beside every other switch of the choice), which a case with no renderer
// cannot reach.
TEST_CASE("gi dark room: the mask is off by default and is given where the light is shaded") {
  CHECK(dark_room_terms_tunable() == 0u);  // the default
  CHECK((gfx::k_dark_room_air | gfx::k_dark_room_lean | gfx::k_dark_room_fallback |
         gfx::k_dark_room_ambient) == gfx::k_dark_room_all);
  CHECK(gfx::k_dark_room_air + gfx::k_dark_room_lean + gfx::k_dark_room_fallback +
            gfx::k_dark_room_ambient ==
        gfx::k_dark_room_all);  // no two share a bit
  CHECK_FALSE(tunables::apply_overrides("renderer.debug.dark_room_terms=16"));  // no fifth term
  CHECK_FALSE(tunables::apply_overrides("renderer.debug.dark_room_terms=-1"));
  CHECK(dark_room_terms_tunable() == 0u);

  const ScopedTunable mode("renderer.gi.mode", "bounce");
  const ResolvedSettings resolved = resolved_traced();
  REQUIRE(resolved.shadows);
  REQUIRE(resolved.gi_mode == GiMode::Bounce);
  const ScenePipelineOptions options{};
  // Dry and wet, each with the bounce in one pass and in two (R564, `renderer.gi.split`), whose
  // second pass lights the hits: bit 4 acts there and not in the pass that traces.
  for (const u32 form : {0u, 1u, 2u, 3u}) {
    const bool wet = (form & 1u) != 0u;
    const bool split = (form & 2u) != 0u;
    CAPTURE(wet);
    CAPTURE(split);
    ResolvedSettings asked = resolved;
    asked.gi_split = split;
    ScenePipelineFacts facts;
    facts.water = wet;
    facts.terrain = wet;
    facts.water_reflect_pass = wet;  // so that pass's pipeline is described too
    const Vector<ScenePipelineDesc> without =
        describe_scene_pipelines(facts, asked, options, gfx::Format::R8G8B8A8Unorm);
    for (const MaskRow& row : k_mask_rows) {
      CAPTURE(row.mask);
      const std::string value = text_of(u64{row.mask});
      const ScopedTunable terms("renderer.debug.dark_room_terms", value.c_str());
      CHECK(dark_room_terms_tunable() == row.mask);
      const Vector<ScenePipelineDesc> with =
          describe_scene_pipelines(facts, asked, options, gfx::Format::R8G8B8A8Unorm);
      REQUIRE(with.size() == without.size());  // no pipeline is made that was not
      u32 given = 0;
      for (u32 i = 0; i < with.size(); ++i) {
        const gfx::Specialization& now = with[i].specialization;
        const gfx::Specialization& was = without[i].specialization;
        REQUIRE(with[i].slot == without[i].slot);
        CHECK(std::string(with[i].module) == without[i].module);
        CHECK(times_given(was, gfx::k_spec_dark_room_terms) == 0u);  // 0 is not given at all
        CHECK(dark_room_terms_of(was) == 0u);
        const bool lit = with[i].slot == ScenePipelineSlot::resolve ||
                         with[i].slot == ScenePipelineSlot::gi_sample ||
                         with[i].slot == ScenePipelineSlot::gi_shade ||
                         with[i].slot == ScenePipelineSlot::water_reflect;
        if (!lit) {
          CHECK(same_constants(now, was));
          continue;
        }
        ++given;
        // The constants it had, in their places, and the mask behind them.
        gfx::Specialization expected = was;
        expected.set(gfx::k_spec_dark_room_terms, row.mask);
        CHECK(same_constants(now, expected));
        CHECK(dark_room_terms_of(now) == row.mask);
      }
      CHECK(given == 2u + (wet ? 1u : 0u) + (split ? 1u : 0u));
    }
  }

  // The early compile's pipeline is handed over by this key, which tells one mask from another.
  ResolveKey plain;
  ResolveKey masked;
  CHECK(plain == masked);
  masked.dark_room = gfx::k_dark_room_all;
  CHECK_FALSE(plain == masked);
}

// Reads the source tree, so a packaged run without one says so and passes nothing.
TEST_CASE("gi dark room: the shaders' bits are the header's and each is asked where its term is") {
  const std::string dir =
      test::data_path(ENGINE_SOURCE_DIR "/domain/gfx/shaders", "domain/gfx/shaders");
  const std::string material = dir + "/material.slang";
  if (!test::path_exists(material)) {
    MESSAGE("dark room: no shader sources here (" << material << "): nothing to read");
    return;
  }
  std::string line;
  const std::string id_text = "[vk::constant_id(";
  REQUIRE(lines_holding(material, "const uint k_dark_room_terms = 0u;", line) == 1u);
  const usize id_at = line.find(id_text);
  REQUIRE(id_at != std::string::npos);
  CHECK(std::stoul(line.substr(id_at + id_text.size())) == gfx::k_spec_dark_room_terms);

  // Every file of the directory, and the lines of them all that hold a text.
  const auto lines_anywhere = [&](const std::string& text) {
    u32 found = 0;
    std::string last;
    for (const auto& entry : std::filesystem::directory_iterator(dir)) {
      if (entry.path().extension() == ".slang")
        found += lines_holding(entry.path().string(), text, last);
    }
    return found;
  };

  // Where each bit is asked and how often: a test in a function written out many times costs every
  // module its text that many times, so the two in `scene_ambient_of` stand behind its compile-time
  // argument (`kOwn`, material.slang), which one call gives 1. This reads lines and not meaning: a
  // test turned round, or moved within its file, passes here and is the report's to find.
  const struct {
    const char* name;
    u32 value;
    const char* file;
    const char* behind;
    u32 times;
  } k_bits[] = {
      {"k_dark_room_air", gfx::k_dark_room_air, "visibility_resolve.slang", "", 1u},
      {"k_dark_room_lean", gfx::k_dark_room_lean, "material.slang", "kOwn != 0 && ", 2u},
      {"k_dark_room_fallback", gfx::k_dark_room_fallback, "gi_update.slang", "", 1u},
      {"k_dark_room_ambient", gfx::k_dark_room_ambient, "material.slang", "kOwn != 0 && ", 1u}};
  CHECK(lines_anywhere("scene_ambient_of<1>(") == 1u);
  CHECK(lines_holding(dir + "/visibility_resolve.slang", "scene_ambient_of<1>(", line) == 1u);
  for (const auto& bit : k_bits) {
    INFO(std::string(bit.name));
    const std::string declared = std::string("static const uint ") + bit.name + " = ";
    REQUIRE(lines_holding(material, declared, line) == 1u);
    CHECK(std::stoul(line.substr(line.find(declared) + declared.size())) == bit.value);
    const std::string asked = std::string("dark_room_out(") + bit.name + ")";
    CHECK(lines_holding(dir + "/" + bit.file, bit.behind + asked, line) == bit.times);
    CHECK(lines_anywhere(asked) == bit.times);
  }
}

// **A report, and one verdict at the bounce off.** Its REQUIREs are its premises: the closed room,
// the scene loaded, the captures' size and cover, the sun up, each switch and each exposure read
// back as set. The one brightness held is the box's with the bounce off and every term out, at the
// dark exposure; no other line is held to anything, since today's picture is not black, by what
// R576 says. The lines are the product, so whoever runs it keeps them whole.
TEST_CASE("gi dark room: what lights a sealed room by term and that it is black with all out") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("dark room: skipped and nothing reported: " << gpu.why);
    return;
  }
  const test::TempDir tmp("renderer_dark_room_report");
  const Room room = sealed_room(tmp.native());
  const ScopedTunable cache("renderer.gi.cache_mib", "1024");
  const ScopedTunable young("renderer.gi.young_rays", "false");

  MESSAGE(
      "dark room, how to read it: every line is the whole picture's mean, its light as a share of "
      "white and its brightest channel, drawn with one term out, and what that takes from the "
      "picture as set. Compare terms by their share of the light, not by codes, which the "
      "display's curve bends. The terms are the bits of renderer.debug.dark_room_terms: 1 the "
      "air's in-scatter, 2 a pixel's lean on the open sky where its cells hold few samples, 4 the "
      "hit fallback's share of the sky with the hit's ladder kept at four levels, 8 the open sky's "
      "ambient, which the picture takes whole with the bounce off. The bits' shares need not add "
      "up to all four's: a hit's light is gathered again by the cells it feeds, and two runs' "
      "samples differ. With all four out the picture is read a second time at a dark room's "
      "exposure, EV100 "
      << static_cast<double>(k_dark_ev100)
      << ", where a source too faint for noon's shows. With a cache and all four out what is left "
         "is the light its cells hold, and a sealed room's should hold none: every ray stops on a "
         "wall that nothing lights. Light on that line is a finding, a ray that got out or a "
         "source not named, and it is reported and not asserted. Two lines are by other means: the "
         "setting renderer.gi.hit_fallback off with renderer.gi.hit_two_levels on, which cuts a "
         "hit's ladder to two levels, so what it takes past bit 4 is the ladder's; and the air by "
         "arithmetic on a frame stopped before it, which should read as bit 1 does. Black is 0.00 "
         "codes. One number is asserted: "
         "the box with the bounce off and all four out, at the dark room's exposure. "
      << k_width << "x" << k_height << " is no measure of another resolution's cache");

  for (const ModeRow& row : k_modes) {
    const ScopedTunable mode("renderer.gi.mode", row.name);
    const u32 marks = marks_of(row);
    const bool bounces = row.resolved == GiMode::Bounce;

    Terms terms[k_marks];
    {
      const ScopedTunable none("renderer.debug.dark_room_terms", "0");
      const ScopedTunable fallback("renderer.gi.hit_fallback", "true");
      Rig rig;
      REQUIRE_MESSAGE(rig.build(gpu.device, room.desc), rig.error);
      require_as_asked(rig, row, true, 0u);
      for (u32 i = 0; i < marks; ++i) {
        rig.hold(room.camera, mark_frame(row, i));
        terms[i] = take_terms(rig, room.camera);
      }
    }
    Flight out[k_masks];
    for (u32 m = 0; m < k_masks; ++m) {
      if (flown(row, k_mask_rows[m].mask))
        out[m] = fly(gpu.device, room, row, k_mask_rows[m].mask, true);
    }
    Flight setting;
    if (bounces) setting = fly(gpu.device, room, row, 0u, false);

    for (u32 i = 0; i < marks; ++i) {
      const Terms& t = terms[i];
      std::string report = std::string("dark room, bounce mode ") + row.name + ", " +
                           text_of(t.frames) + " frames flown, exposure " +
                           std::to_string(t.exposure) + " (EV100 " + std::to_string(t.ev100) + ")";
      report += reading_text("every term on", t.as_set);
      f64 alone = 0.0;  // the light each bit takes alone, summed
      for (u32 m = 0; m < k_masks; ++m) {
        const MaskRow& mask = k_mask_rows[m];
        if (!flown(row, mask.mask)) {
          report += std::string("\n  ") + mask.what + ": gates nothing in this mode, not flown";
          continue;
        }
        report += absence_text(mask.what, out[m].at[i], t.as_set);
        if (!gates(row, mask.mask)) report += " (it gates nothing here: a check)";
        if (m != k_all_row) alone += t.as_set.light - out[m].at[i].light;
      }
      report += reading_text("15 again, at the dark room's exposure", out[k_all_row].at_dark[i]);
      report += row.resolved == GiMode::Off ? "; asserted: black within one code"
                                            : "; the cells' light: any here is a finding";
      char line[160];
      std::snprintf(line, sizeof(line),
                    "\n  the bits alone add up to %.1f %% of the light, all four take %.1f %%",
                    share_of(alone, t.as_set),
                    share_of(t.as_set.light - out[k_all_row].at[i].light, t.as_set));
      report += line;
      if (bounces) {
        report += absence_text("hit_fallback off and hit_two_levels on", setting.at[i], t.as_set);
      }
      report += absence_text("the air out by arithmetic", t.air_out, t.as_set);
      std::snprintf(line, sizeof(line), "; %.2f codes over bit 1's line",
                    t.air_out.mean - out[0].at[i].mean);
      report += line;
      report += "\n    of its channels " + text_of(u64{t.rolled}) + " are past the shoulder and " +
                text_of(u64{t.saturated}) +
                " saturated before the exposure (their share is not to be read)";
      report += "\n  the sun's ray reaches " + text_of(u64{t.sunlit}) + " of " +
                text_of(u64{k_width} * k_height) + " pixels";
      MESSAGE(report);
    }

    if (row.resolved != GiMode::Off) continue;
    // **The one thing held.** With the bounce off and all four terms out the sealed box is black
    // within one code, read as: no colour channel of any pixel of the capture is over 1 of 255.
    // Bits 2 and 4 gate nothing here, so it says that the open sky's ambient and the air's
    // in-scatter are all the light this picture has. Red is a source nobody has named, and where
    // its brightest pixel stands is where to look. "Black within one code" names no exposure: the
    // strict one is taken, `k_dark_ev100`, and that constant is all there is to change.
    const Flight& every_out = out[k_all_row];
    REQUIRE(every_out.terms == gfx::k_dark_room_all);  // the mask read back 15
    REQUIRE(every_out.mode == GiMode::Off);            // the bounce is off
    REQUIRE(room.open_edges == 0u);                    // the box is sealed
    const Reading& dark = every_out.at_dark[0];
    CHECK_MESSAGE(dark.worst <= 1.0, "another source: the brightest channel reads "
                                         << dark.worst << " of 255 at (" << dark.x << ", " << dark.y
                                         << ") at EV100 " << static_cast<double>(k_dark_ev100)
                                         << ", and " << every_out.at[0].worst << " at noon's");
  }
}
