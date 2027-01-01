// **A lamp's light and the room next door** (roadmap R463; docs/subsystems/renderer.md, "R463: two
// rooms and one key"). Three rooms of grey plaster: A holds a lamp, B stands beside it behind a
// partition 0.32 m thick, C stands above it on a slab as thick. Nothing the lamp lights is seen
// from B or C, so the reference path tracer finds none of its light there, and the world-space
// cache (R69), in every mode but the one that lights its hits through walls, must show none either.
//
// What decides it is the cache's key: a cell is a cube of the world, its size and the normal's
// dominant axis. The partition's own two sides are apart by the axis; the two floors either side of
// it face the same way and are apart by 0.32 m alone. The cell grows with the distance from the
// eye, so the same rooms are laid out for three places:
//
//   - **6 m**: 2.5 cm cells, and 20 cm at the top of the ladder a young cell is read from. No read
//     reaches over 0.32 m, and the dark rooms are held dark.
//   - **70 m**: 40 cm cells. A's floor and B's are in one cell along the partition's foot.
//   - **450 m**: 3.2 m cells. A's floor is in one cell with C's, 1.92 m above it, and with B's.
//
// **The picture is held at 6 m, and in a closed room** whose every cell is wider than the partition
// while A is seen by no eye, so that A has no cell and nothing can be shared. **At 70 and 450 m the
// key says the lamp's light crosses**, which nobody has yet seen on a card: the two views are held
// here to the cells they stand at, with no device, and their pictures close R487, which mends the
// key or the read (renderer.md has the prediction).
//
// The measure is the lamp's own light: the picture with the lamp less the picture with it turned
// down a million times, everything else alike — the pipelines, the frames, the seeds — so the sky's
// and the sun's light and the cache's own noise leave the difference. That the lamp's light is in
// the cache at all is held in A, in the same two pictures: a cache that held none of it would keep
// the dark rooms dark too.
//
// The dark rooms are open to the front and not sealed, which is the fault's own condition: a cell
// is made only for a surface some eye sees, so both rooms have to be in the picture. Nothing stands
// in front of them, so what leaves a room never comes back.

#include "test_device.h"

#include <core/math/world.h>
#include <domain/gfx/device.h>
#include <domain/gfx/gi_cache.h>
#include <domain/gfx/visibility_resolve.h>
#include <foundation/io/vfs.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/fire.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/lighting.h>
#include <systems/renderer/reference.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <brdf_reference.h>
#include <cmath>
#include <cstring>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

using namespace engine;
using namespace engine::renderer;
using brdf_ref::Dvec3;

namespace {

constexpr u32 k_width = 256;
constexpr u32 k_height = 192;
constexpr u32 k_pixels = k_width * k_height;
// The guided mode's bound is held over blocks of this many pixels a side: about the largest patch
// of light, as bright as a pixel of that mode's own noise, that a room's mean alone would pass.
constexpr u32 k_block = 16;
static_assert(k_width % k_block == 0 && k_height % k_block == 0);

// A tunable set for the length of a scope (read when a renderer is made, and the hits' value each
// frame).
struct ScopedTunable {
  tunables::Tunable* tunable = nullptr;
  std::string previous;
  ScopedTunable(const char* name, const char* value) {
    tunable = tunables::find(name);
    REQUIRE_MESSAGE(tunable != nullptr, std::string(name));
    tunable->append_value(previous);
    REQUIRE(tunable->set_from_text(value));
  }
  ~ScopedTunable() {
    if (tunable != nullptr) (void)tunable->set_from_text(previous);
  }
  ScopedTunable(const ScopedTunable&) = delete;
  ScopedTunable& operator=(const ScopedTunable&) = delete;
};

// ---- the three rooms -------------------------------------------------------------------------
//
// Metres. The partition stands in x between 0.04 and 0.36, inside the 0.4 m cell [0, 0.4); the slab
// in y between 1.64 and 1.96, inside [1.6, 2.0); the floors of A and C, at 0.04 and 1.96, inside
// the 3.2 m cell [0, 3.2). Every room is a cube of 1.6 m whose front is the plane z = -0.1.

enum Room : u32 { k_shell = 0, k_room_a = 1, k_room_b = 2, k_room_c = 3, k_rooms = 4 };

constexpr f64 k_gap = 0.32;  // the partition and the slab
constexpr f64 k_front = -0.1;
constexpr f64 k_back = -1.7;

struct Quad {
  Dvec3 centre, u, v, normal;  // half-axes; drawn counter-clockwise seen from `normal`
  u32 room = k_shell;
};

// A box's faces: inward for a room, outward for the building round it; `front` is its +z face.
void add_box(std::vector<Quad>& out, u32 room, Dvec3 lo, Dvec3 hi, bool inward, bool front) {
  const Dvec3 c = (lo + hi) * 0.5;
  const Dvec3 h = (hi - lo) * 0.5;
  const f64 s = inward ? 1.0 : -1.0;
  out.push_back({{c.x, lo.y, c.z}, {h.x, 0, 0}, {0, 0, h.z}, {0, s, 0}, room});
  out.push_back({{c.x, hi.y, c.z}, {h.x, 0, 0}, {0, 0, h.z}, {0, -s, 0}, room});
  out.push_back({{lo.x, c.y, c.z}, {0, h.y, 0}, {0, 0, h.z}, {s, 0, 0}, room});
  out.push_back({{hi.x, c.y, c.z}, {0, h.y, 0}, {0, 0, h.z}, {-s, 0, 0}, room});
  out.push_back({{c.x, c.y, lo.z}, {h.x, 0, 0}, {0, h.y, 0}, {0, 0, s}, room});
  if (front) out.push_back({{c.x, c.y, hi.z}, {h.x, 0, 0}, {0, h.y, 0}, {0, 0, -s}, room});
}

// A rectangle of the front plane, facing the street.
void add_front(std::vector<Quad>& out, f64 x0, f64 x1, f64 y0, f64 y1) {
  out.push_back({{(x0 + x1) * 0.5, (y0 + y1) * 0.5, k_front},
                 {(x1 - x0) * 0.5, 0, 0},
                 {0, (y1 - y0) * 0.5, 0},
                 {0, 0, 1},
                 k_shell});
}

// The rooms and the building round them. `open`: the three rooms' fronts are open and the walls'
// edges drawn there; closed: each room has its sixth wall, and the building a front 0.3 m past it.
std::vector<Quad> three_rooms(bool open) {
  std::vector<Quad> q;
  add_box(q, k_room_a, {-1.56, 0.04, k_back}, {0.04, 1.64, k_front}, true, !open);
  add_box(q, k_room_b, {0.36, 0.04, k_back}, {1.96, 1.64, k_front}, true, !open);
  add_box(q, k_room_c, {-1.56, 1.96, k_back}, {0.04, 3.56, k_front}, true, !open);
  const f64 out_front = open ? k_front : k_front + 0.3;
  const f64 out_back = k_back - k_gap;
  add_box(q, k_shell, {-1.88, -0.28, out_back}, {2.28, 1.96, out_front}, false, !open);
  add_box(q, k_shell, {-1.88, 1.96, out_back}, {0.36, 3.88, out_front}, false, !open);
  // The two blocks meet on y = 1.96. The upper one's underside there would be a second sheet in the
  // plane of C's floor, so it is left out, and the lower one's top is drawn past it alone.
  const auto drop = [&q](Dvec3 normal, f64 y, f64 width) {
    q.erase(std::remove_if(q.begin(), q.end(),
                           [&](const Quad& face) {
                             return face.room == k_shell && face.normal.y == normal.y &&
                                    face.normal.y != 0.0 && face.centre.y == y &&
                                    std::fabs(face.u.x - width * 0.5) < 1e-9;
                           }),
            q.end());
  };
  drop({0, -1, 0}, 1.96, 2.24);
  drop({0, 1, 0}, 1.96, 4.16);
  const f64 depth = out_front - out_back;
  q.push_back({{1.32, 1.96, out_back + depth * 0.5},
               {0.96, 0, 0},
               {0, 0, depth * 0.5},
               {0, 1, 0},
               k_shell});
  if (open) {
    add_front(q, -1.88, -1.56, -0.28, 3.88);  // the left wall's edge
    add_front(q, 0.04, 0.36, -0.28, 3.88);    // the partition's, and C's right wall's over it
    add_front(q, 1.96, 2.28, -0.28, 1.96);    // B's right wall's
    add_front(q, -1.56, 0.04, -0.28, 0.04);   // the ground slab's, under A and under B
    add_front(q, 0.36, 1.96, -0.28, 0.04);
    add_front(q, -1.56, 0.04, 1.64, 1.96);  // the slab's between A and C, and B's roof's
    add_front(q, 0.36, 1.96, 1.64, 1.96);
    add_front(q, -1.56, 0.04, 3.56, 3.88);  // C's roof's
  }
  return q;
}

void put_f32(std::string& bytes, f64 v) {
  const f32 narrow = static_cast<f32>(v);
  char b[4];
  std::memcpy(b, &narrow, 4);
  bytes.append(b, 4);
}
void put_u32(std::string& bytes, u32 v) {
  char b[4];
  std::memcpy(b, &v, 4);
  bytes.append(b, 4);
}

// The quads as one glTF mesh of one grey, rough material.
bool write_rooms(const test::TempDir& dir, const std::vector<Quad>& quads, std::string& path) {
  std::string bytes;
  const auto n = [](u64 v) { return std::to_string(v); };
  Dvec3 lo{1e9, 1e9, 1e9}, hi{-1e9, -1e9, -1e9};
  for (const Quad& q : quads) {
    const bool flip = brdf_ref::dot(brdf_ref::cross(q.u, q.v), q.normal) < 0.0;
    const Dvec3 u = flip ? q.v : q.u;
    const Dvec3 v = flip ? q.u : q.v;
    for (const Dvec3& c :
         {q.centre - u - v, q.centre + u - v, q.centre + u + v, q.centre - u + v}) {
      put_f32(bytes, c.x);
      put_f32(bytes, c.y);
      put_f32(bytes, c.z);
      lo = {std::min(lo.x, c.x), std::min(lo.y, c.y), std::min(lo.z, c.z)};
      hi = {std::max(hi.x, c.x), std::max(hi.y, c.y), std::max(hi.z, c.z)};
    }
  }
  for (const Quad& q : quads) {
    for (u32 i = 0; i < 4; ++i) {
      put_f32(bytes, q.normal.x);
      put_f32(bytes, q.normal.y);
      put_f32(bytes, q.normal.z);
    }
  }
  const u32 vertices = static_cast<u32>(quads.size()) * 4;
  const u32 indices = static_cast<u32>(quads.size()) * 6;
  for (u32 i = 0; i < vertices; ++i) {
    put_f32(bytes, 0.0);
    put_f32(bytes, 0.0);
  }
  for (u32 q = 0; q < quads.size(); ++q) {
    const u32 b = q * 4;
    for (const u32 i : {b, b + 1, b + 2, b, b + 2, b + 3})
      put_u32(bytes, i);
  }
  const u64 vec3_bytes = u64{vertices} * 12;
  const u64 uv_bytes = u64{vertices} * 8;
  const u64 offsets[4] = {0, vec3_bytes, 2 * vec3_bytes, 2 * vec3_bytes + uv_bytes};
  const u64 lengths[4] = {vec3_bytes, vec3_bytes, uv_bytes, u64{indices} * 4};
  std::string views;
  for (u32 k = 0; k < 4; ++k) {
    views += std::string(k == 0 ? "" : ",") + "{\"buffer\":0,\"byteOffset\":" + n(offsets[k]) +
             ",\"byteLength\":" + n(lengths[k]) + "}";
  }
  const auto corner = [](Dvec3 v) {
    return "[" + std::to_string(v.x) + "," + std::to_string(v.y) + "," + std::to_string(v.z) + "]";
  };
  const std::string count = ",\"count\":" + n(vertices);
  const std::string accessors =
      "{\"bufferView\":0,\"componentType\":5126" + count +
      ",\"type\":\"VEC3\",\"min\":" + corner(lo) + ",\"max\":" + corner(hi) +
      "},{\"bufferView\":1,\"componentType\":5126" + count +
      ",\"type\":\"VEC3\"},{\"bufferView\":2,\"componentType\":5126" + count +
      ",\"type\":\"VEC2\"},{\"bufferView\":3,\"componentType\":5125,\"count\":" + n(indices) +
      ",\"type\":\"SCALAR\"}";
  if (io::write_file(dir.file("rooms.bin"), bytes) != io::Status::Ok) return false;
  const std::string json =
      "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0,\"name\":\"rooms\"}],\"meshes\":[{\"name\":\"rooms\",\"primitives\":["
      "{\"attributes\":{\"POSITION\":0,\"NORMAL\":1,\"TEXCOORD_0\":2},\"indices\":3,"
      "\"material\":0}]}],\"materials\":[{\"name\":\"plaster\",\"pbrMetallicRoughness\":{"
      "\"baseColorFactor\":[0.5,0.5,0.5,1],\"metallicFactor\":0,\"roughnessFactor\":1}}],"
      "\"buffers\":[{\"byteLength\":" +
      n(bytes.size()) + ",\"uri\":\"rooms.bin\"}],\"bufferViews\":[" + views + "],\"accessors\":[" +
      accessors + "]}";
  path = dir.file("rooms.gltf");
  return io::write_file(path, json) == io::Status::Ok;
}

// ---- the views -------------------------------------------------------------------------------

// (Not `View`: view_set.h has one, and a TEST_CASE's body, at global scope, would see both.)
struct RoomView {
  std::string name;
  bool open;
  Dvec3 eye;
  Dvec3 target;
  f64 half_tan;  // the tangent of half the vertical field of view
  f32 znear;
  u32 dark_rooms;  // a bit a `Room` held dark
  bool sees_lit;   // room A is in the picture
};

// The street's three views look down one line, (0, 2, 3), at the middle of the front: over the
// sills of the lower rooms to their floors, and into C.
constexpr Dvec3 k_middle{0.2, 1.8, -0.9};
Dvec3 along_street(f64 distance_m) {
  return k_middle + brdf_ref::normalize(Dvec3{0.0, 2.0, 3.0}) * distance_m;
}
constexpr u32 k_dark_b = 1u << k_room_b;
constexpr u32 k_dark_c = 1u << k_room_c;

enum ViewIndex : u32 { k_view_6m, k_view_70m, k_view_450m, k_view_in_b, k_view_in_a, k_views };

RoomView view_of(u32 index) {
  switch (index) {
    case k_view_6m:
      return {
          "6 m", true, k_middle + Dvec3{0.0, 2.0, 3.0}, k_middle, 0.70, 0.02f, k_dark_b | k_dark_c,
          true};
    case k_view_70m:
      return {"70 m",     true, along_street(70.0),  k_middle,
              2.6 / 70.0, 1.0f, k_dark_b | k_dark_c, true};
    case k_view_450m:
      return {"450 m",     true, along_street(450.0), k_middle,
              2.6 / 450.0, 1.0f, k_dark_b | k_dark_c, true};
    case k_view_in_b:
      return {"in the dark room", false, {1.7, 1.2, -0.4}, {0.4, 0.3, -1.3}, 0.70, 0.02f,
              k_dark_b,           false};
    default:
      return {"in the lit room", false, {-1.3, 1.2, -0.4}, {0.0, 0.3, -1.3}, 0.70, 0.02f, 0u, true};
  }
}

// **The cache levels a view is about, by name.** A cell's level is chosen by its distance from the
// eye and the renderer's cell scale, so a view that drifted or a scale that moved would draw other
// cells than the case is named for, and hold nothing it says.
constexpr u32 k_level_25mm = 0;
constexpr u32 k_level_400mm = 4;
constexpr u32 k_level_1600mm = 6;
constexpr u32 k_level_3200mm = 7;
static_assert(gfx::gi_cell_mm(k_level_25mm) == 25 && gfx::gi_cell_mm(k_level_400mm) == 400 &&
              gfx::gi_cell_mm(k_level_1600mm) == 1600 && gfx::gi_cell_mm(k_level_3200mm) == 3200);

struct LevelRange {
  u32 nearest;   // of the nearest surface of the three rooms
  u32 farthest;  // and of the farthest
};

constexpr LevelRange levels_of(u32 index) {
  switch (index) {
    case k_view_6m: return {k_level_25mm, k_level_25mm};
    case k_view_70m: return {k_level_400mm, k_level_400mm};
    case k_view_450m: return {k_level_3200mm, k_level_3200mm};
    default: return {k_level_1600mm, k_level_3200mm};  // the closed rooms, at a cell scale of 1
  }
}

FrameDesc look(const RoomView& view) {
  FrameDesc frame;
  frame.camera.position = WorldPos{view.eye.x, view.eye.y, view.eye.z};
  frame.camera.target = WorldPos{view.target.x, view.target.y, view.target.z};
  frame.camera.fov_y = static_cast<f32>(2.0 * std::atan(view.half_tan));
  frame.camera.znear = view.znear;
  return frame;
}

// What each pixel's centre sees: the room of the nearest quad, `k_shell` for the building's own
// faces, for the sky, and within 4 cm of a quad's edge, where a pixel is not one surface's.
struct Seen {
  std::vector<u32> room;
  std::vector<u32> face;  // the quad, by its place in `three_rooms`; read where `room` is a room
  u32 counts[k_rooms] = {};
  f64 nearest_m = 1e30;  // over the pixels of the three rooms
  f64 farthest_m = 0.0;
};

Seen seen_from(const RoomView& view) {
  constexpr f64 k_edge = 0.04;
  const std::vector<Quad> quads = three_rooms(view.open);
  // The pixel's ray, as look_at and the projection lay it out (row 0 the top; lamp_tests.cpp's).
  const Dvec3 f = brdf_ref::normalize(view.target - view.eye);
  const Dvec3 s = brdf_ref::normalize(brdf_ref::cross(f, Dvec3{0.0, 1.0, 0.0}));
  const Dvec3 up = brdf_ref::cross(s, f);
  const f64 aspect = static_cast<f64>(k_width) / k_height;
  Seen out;
  out.room.assign(k_pixels, k_shell);
  out.face.assign(k_pixels, 0);
  for (u32 py = 0; py < k_height; ++py) {
    for (u32 px = 0; px < k_width; ++px) {
      const f64 xn = (2.0 * (px + 0.5) / k_width - 1.0) * view.half_tan * aspect;
      const f64 yn = (1.0 - 2.0 * (py + 0.5) / k_height) * view.half_tan;
      const Dvec3 d = brdf_ref::normalize(f + s * xn + up * yn);
      f64 best = 1e30;
      f64 inside = 0.0;
      u32 room = k_shell;
      u32 face = 0;
      for (const Quad& q : quads) {
        const f64 facing = brdf_ref::dot(d, q.normal);
        if (std::fabs(facing) < 1e-12) continue;
        const f64 t = brdf_ref::dot(q.centre - view.eye, q.normal) / facing;
        if (t <= 0.0 || t >= best) continue;
        const Dvec3 from = view.eye + d * t - q.centre;
        const f64 lu = std::sqrt(brdf_ref::dot(q.u, q.u));
        const f64 lv = std::sqrt(brdf_ref::dot(q.v, q.v));
        const f64 margin = std::min(lu - std::fabs(brdf_ref::dot(from, q.u)) / lu,
                                    lv - std::fabs(brdf_ref::dot(from, q.v)) / lv);
        if (margin < 0.0) continue;
        best = t;
        inside = margin;
        room = q.room;
        face = static_cast<u32>(&q - quads.data());
      }
      if (room == k_shell) continue;
      out.nearest_m = std::min(out.nearest_m, best);
      out.farthest_m = std::max(out.farthest_m, best);
      if (inside < k_edge) continue;
      out.room[py * k_width + px] = room;
      out.face[py * k_width + px] = face;
      ++out.counts[room];
    }
  }
  return out;
}

// The levels a view's surfaces stand at under `cell_scale`, by the shader's own rule
// (`gi key probe: ...` in domain/gfx holds the two together).
LevelRange levels_at(const Seen& seen, f32 cell_scale) {
  return {gfx::gi_level(static_cast<f32>(seen.nearest_m), cell_scale),
          gfx::gi_level(static_cast<f32>(seen.farthest_m), cell_scale)};
}

// A drawn case's premise, before it checks anything: under the cell scale the renderer resolved,
// the view stands at the levels it is named for. `gi leak: the views stand at the cells they are
// named for` measures the same with no device.
void require_cache_level(u32 index, const Seen& seen, f32 cell_scale) {
  const LevelRange named = levels_of(index);
  const LevelRange at = levels_at(seen, cell_scale);
  const std::string view_name = view_of(index).name;
  CAPTURE(view_name);
  CAPTURE(cell_scale);
  REQUIRE(at.nearest == named.nearest);
  REQUIRE(at.farthest == named.farthest);
}

// ---- the lamp and the rig --------------------------------------------------------------------

// The lamp lit, in the stand-in's units, and turned down: not taken away, so that both pictures are
// drawn by the same pipelines.
constexpr f32 k_lit = 3.0f;
constexpr f32 k_out = k_lit * 1e-6f;

constexpr Vec3 k_white{1.0f, 1.0f, 1.0f};

FireDesc lamp_in_a(f32 intensity, Vec3 color) {
  FireDesc lamp;
  lamp.lamp = true;
  lamp.name = "lamp";
  lamp.position = WorldPos{-0.76, 0.84, -0.9};
  lamp.intensity = intensity;
  lamp.color = color;
  lamp.reach_m = 12.0f;
  lamp.radius_m = 0.0f;  // no globe: nothing between the lamp and what it lights
  return lamp;
}

RenderSettings rig_settings() {
  RenderSettings settings;
  settings.shadows = ShadowMode::RayTraced;
  settings.lights = false;  // the stand-in's two orbiting lights
  settings.scene_lights = true;
  settings.dither = false;
  return settings;
}

struct Rig {
  SceneData data;
  ResolvedSettings resolved;
  GpuScene scene;
  SceneRenderer renderer;
  ReferenceRenderer reference;
  std::string error;

  bool build(const gfx::Device& device, const std::string& gltf, f32 intensity,
             bool with_reference, Vec3 color = k_white) {
    SceneDesc desc;
    desc.meshes.push_back(gltf);
    desc.cache = false;
    if (!load_scene(desc, data, error)) return false;
    data.lamps.push_back(lamp_in_a(intensity, color));
    resolve_settings(rig_settings(), device.features(), &data, resolved);
    const RenderAvailability availability = check_availability(resolved, device.features());
    if (availability != RenderAvailability::Ok) {
      error = "unavailable: " + unavailable_reason(availability, device);
      return false;
    }
    if (with_reference && !reference_available(resolved, device, &error)) {
      error = "unavailable: " + error;
      return false;
    }
    if (!scene.create(device, data, resolved, &error)) return false;
    SceneRenderer::Desc rd;
    rd.width = k_width;
    rd.height = k_height;
    rd.color_format = gfx::Format::R16G16B16A16Sfloat;
    rd.display = gfx::DisplayEncoding::Linear;
    if (!renderer.create(device, scene, resolved, rd, &error)) return false;
    return !with_reference || reference.create(device, scene, renderer, {}, &error);
  }

  // A pixel's linear light, the mean of its three channels, after `frames` frames of one pose; and
  // the three channels themselves where `rgb` is given.
  bool light_after(FrameDesc frame, u32 frames, std::vector<f64>& out,
                   std::vector<f64>* rgb = nullptr) {
    for (u32 i = 0; i + 1 < frames; ++i) {
      frame.frame_index = i;
      if (!renderer.render_offscreen(frame, &error)) return false;
    }
    frame.frame_index = frames - 1;
    CaptureChannels channels;
    channels.color = false;
    channels.light = true;
    CapturedFrame shot;
    if (!renderer.capture(frame, channels, shot, &error)) return false;
    if (shot.light.size() != size_t{k_pixels} * 3) {
      error = "the light capture is not three floats a pixel";
      return false;
    }
    mean_of_channels(shot.light, 3, out);
    if (rgb != nullptr) three_channels(shot.light, 3, *rgb);
    return true;
  }

  // The path tracer's at the pixels' centres: at three bounces, 256 samples; with `direct` the
  // lights alone, which one sample gives exactly (every light is traced at every vertex).
  bool reference_light(const FrameDesc& frame, u32 seed, bool direct, std::vector<f64>& out,
                       std::vector<f64>* rgb = nullptr) {
    ReferenceSettings settings;
    settings.spp = direct ? 1 : 256;
    settings.batch = direct ? 1 : 64;
    settings.max_bounces = direct ? 0 : 3;
    settings.pixel_center = true;
    settings.seed = seed;
    ReferenceFrame picture;
    if (!reference.render(frame.camera, settings, picture, &error)) return false;
    if (picture.hdr.size() != size_t{k_pixels} * 4) {
      error = "the reference is not four floats a pixel";
      return false;
    }
    mean_of_channels(picture.hdr, 4, out);
    if (rgb != nullptr) three_channels(picture.hdr, 4, *rgb);
    return true;
  }

  static void three_channels(const Vector<f32>& values, u32 stride, std::vector<f64>& out) {
    out.resize(size_t{k_pixels} * 3);
    for (u32 p = 0; p < k_pixels; ++p) {
      for (u32 c = 0; c < 3; ++c)
        out[p * 3 + c] = static_cast<f64>(values[p * stride + c]);
    }
  }

  static void mean_of_channels(const Vector<f32>& values, u32 stride, std::vector<f64>& out) {
    out.resize(k_pixels);
    for (u32 p = 0; p < k_pixels; ++p) {
      const u32 at = p * stride;
      out[p] = (static_cast<f64>(values[at]) + static_cast<f64>(values[at + 1]) +
                static_cast<f64>(values[at + 2])) /
               3.0;
    }
  }
};

// What the reference says of a view: the lamp's light a pixel at two seeds (the picture with it lit
// less the one with it down, the same paths), and how far apart the seeds' own pictures stand.
struct Truth {
  bool made = false;
  std::vector<f64> lamp[2];
  std::vector<f64> direct;  // the lamp's light with no bounce
  std::vector<f64> seeds_apart;
};

constexpr u32 k_seeds[2] = {11, 12};

// Made once a view for the process: doctest runs a case again for each of its subcases, and the
// reference is the same for all of them. Null, with a message, where it cannot be made here.
const Truth* truth_of(const gfx::Device& device, const std::string& gltf, u32 index) {
  static Truth truths[k_views];
  Truth& out = truths[index];
  if (out.made) return &out;
  const FrameDesc frame = look(view_of(index));
  std::vector<f64> lit[2], down[2], direct_lit, direct_down;
  for (const bool on : {true, false}) {
    Rig rig;
    if (!rig.build(device, gltf, on ? k_lit : k_out, true)) {
      REQUIRE_MESSAGE(rig.error.rfind("unavailable", 0) == 0, rig.error);
      MESSAGE("skipped: " << rig.error);
      return nullptr;
    }
    for (u32 s = 0; s < 2; ++s) {
      REQUIRE_MESSAGE(rig.reference_light(frame, k_seeds[s], false, on ? lit[s] : down[s]),
                      rig.error);
    }
    REQUIRE_MESSAGE(rig.reference_light(frame, k_seeds[0], true, on ? direct_lit : direct_down),
                    rig.error);
    CHECK(rig.renderer.stats().lamp_lights == 1);
  }
  out.seeds_apart.resize(k_pixels);
  out.direct.resize(k_pixels);
  for (u32 s = 0; s < 2; ++s)
    out.lamp[s].resize(k_pixels);
  for (u32 p = 0; p < k_pixels; ++p) {
    for (u32 s = 0; s < 2; ++s)
      out.lamp[s][p] = lit[s][p] - down[s][p];
    out.direct[p] = direct_lit[p] - direct_down[p];
    out.seeds_apart[p] = std::fabs(down[0][p] - down[1][p]);
  }
  out.made = true;
  return &out;
}

// ---- the modes -------------------------------------------------------------------------------

struct Mode {
  const char* name;
  const char* gi;
  const char* hits;    // `renderer.lights.hits`
  const char* levers;  // `renderer.gi.spread`, `memory` and `guide`
  // The hits are lit with no shadow ray, so a lamp lights them through a wall: what that value says
  // of itself, and here the proof that this rig sees a lamp's light on the wrong side of one.
  bool through_walls;
};

constexpr Mode k_modes[] = {
    {"off", "off", "off", "false", false},
    {"sky", "sky", "off", "false", false},
    {"bounce, its hits without lamps", "bounce", "off", "false", false},
    {"bounce, its hits lit through walls", "bounce", "unshadowed", "false", true},
    {"bounce, its hits lit and shadowed", "bounce", "shadowed", "false", false},
    {"bounce, shadowed, with the measured read, the memory and the guide", "bounce", "shadowed",
     "true", false},
};

constexpr u32 k_frames = 64;  // four of a cell's histories (`gfx::k_gi_history_frames`)

// One room's pixels: the lamp's light the renderer shows there, and what the reference allows.
struct RoomLight {
  u32 pixels = 0;
  f64 mean = 0.0;         // signed
  f64 worst = 0.0;        // the largest over its own pixel's allowance
  f64 worst_light = 0.0;  // that pixel's light
  f64 worst_block = 0.0;  // the largest of a block's light over the block's allowance
  u32 block_at = 0;       // that block, y * (k_width / k_block) + x in blocks
  u32 block_pixels = 0;   // the room's pixels in it; 0 where no block has any light
  f64 block_light = 0.0;  // their light, summed with its sign
  f64 block_allowed = 0.0;
  f64 allowed = 0.0;      // the mean of the allowances
  f64 reference = 0.0;    // the reference's own mean, the two seeds'
  f64 reference_worst = 0.0;
  f64 direct = 0.0;  // the reference's mean with no bounce
  f64 seeds_apart = 0.0;
  // Printed and never checked (`say_what_parts_them`).
  u32 worst_pixel = k_pixels;  // the worst one, y * k_width + x; k_pixels where none differs
  u32 differ = 0;      // the pixels whose two pictures are not the same number
  u32 over = 0;        // the pixels past their own allowance
  f64 brighter = 0.0;  // the light of the pixels it is above nothing in, summed
  f64 darker = 0.0;    // and of those it is below nothing in
};

// **The bound.** A pixel may show as much of the lamp as the reference does at the worse of two
// seeds — in a room the lamp cannot reach, its paths' own noise, which the pairing takes to zero —
// plus what the pictures cannot hold: half a step of a half float for each of the two (1/2048 of
// the pixel), and 2^-12 of the pixel, the light the resolve may add untested where it is that faint
// (`renderer.shadow.light_tolerance`). The last term, 1e-7, keeps a black pixel's ratio finite.
//
// **In the guided mode the same allowance is held over a block of 16 by 16 pixels and not over one
// pixel**: a block's light, summed with its sign, may not pass the sum of its pixels' allowances,
// lit against down and twice the lamp against lit. No number is wider than before; the measure is
// weaker for a single pixel. What it no longer holds, a pixel's own allowance being 5/4096 of its
// light, 0.12 %, where the reference finds nothing:
//
//   - *a pixel alone*. In a whole block whose pixels are alike it may be up to 256 times past its
//     allowance, which is 31 % brighter (256 * 5/4096). One darker than the rest of its block may
//     be further past: about 520 times, 65 % brighter, for one like the pixel furthest past in the
//     room above (its allowance 3.6e-5) in a block at that room's mean (7.3e-5 a pixel);
//   - *a thin line of light*. One a pixel wide puts 16 of its pixels in each whole block it runs
//     straight across, and in a block whose pixels are alike each may be up to 16 times past its
//     allowance (256 / 16), 2 % brighter. It may be as long as the room, and the room's mean stops
//     none: where every block is within its allowance, so is the room;
//   - *a patch over the corner of four blocks*, which is shared among them and may be up to four
//     times the size one block would stop. And noise of the other sign in a block is taken off a
//     leak's light there.
//
// Why, measured on 2026-12-28 on an RTX 5090. The guided mode's pictures are not pairs, pixel by
// pixel, and what parts them is no light of the lamp's:
//
//   - two pictures of one lamp differ in 0 pixels, in all three dark rooms, so it is the lamp's
//     strength alone that parts them;
//   - at both pixels furthest past their allowance the second step goes the other way, where a
//     lamp's light would step up again: it takes back a third of the first beside (+0.00097 and
//     then -0.00030) and all of it above (+0.00164 and then -0.00163), where the light reads
//     0.028656 with the lamp down, 0.028656 down again, 0.0302938 lit and 0.0286611 at twice the
//     lamp;
//   - the two steps are -0.34 (beside) and -0.54 (above) alike, where three pictures drawn apart
//     from each other give -0.5 and a lamp's light gives nearly +1.
//
// A measure of that mode sharp to a pixel is R578's.
RoomLight light_in(u32 room, const Seen& seen, const Truth& truth, const std::vector<f64>& lit,
                   const std::vector<f64>& down) {
  RoomLight out;
  struct Block {
    f64 light = 0.0, allowed = 0.0;
    u32 pixels = 0;
  };
  std::vector<Block> blocks((k_width / k_block) * (k_height / k_block));
  for (u32 p = 0; p < k_pixels; ++p) {
    if (seen.room[p] != room) continue;
    const f64 light = lit[p] - down[p];
    const f64 reference = std::max(std::fabs(truth.lamp[0][p]), std::fabs(truth.lamp[1][p]));
    const f64 allowed = reference + (std::fabs(lit[p]) + std::fabs(down[p])) / 2048.0 +
                        std::fabs(down[p]) / 4096.0 + 1e-7;
    ++out.pixels;
    out.mean += light;
    out.allowed += allowed;
    Block& block =
        blocks[p / k_width / k_block * (k_width / k_block) + p % k_width / k_block];
    block.light += light;
    block.allowed += allowed;
    ++block.pixels;
    out.reference += (truth.lamp[0][p] + truth.lamp[1][p]) * 0.5;
    out.reference_worst = std::max(out.reference_worst, reference);
    out.direct += truth.direct[p];
    out.seeds_apart += truth.seeds_apart[p];
    if (std::fabs(light) > 0.0) ++out.differ;
    if (std::fabs(light) > allowed) ++out.over;
    out.brighter += std::max(light, 0.0);
    out.darker += std::min(light, 0.0);
    if (std::fabs(light) / allowed > out.worst) {
      out.worst = std::fabs(light) / allowed;
      out.worst_light = light;
      out.worst_pixel = p;
    }
  }
  for (u32 b = 0; b < static_cast<u32>(blocks.size()); ++b) {
    const Block& block = blocks[b];
    if (block.pixels == 0 || std::fabs(block.light) / block.allowed <= out.worst_block) continue;
    out.worst_block = std::fabs(block.light) / block.allowed;
    out.block_at = b;
    out.block_pixels = block.pixels;
    out.block_light = block.light;
    out.block_allowed = block.allowed;
  }
  const f64 n = std::max(1.0, static_cast<f64>(out.pixels));
  out.mean /= n;
  out.allowed /= n;
  out.reference /= n;
  out.direct /= n;
  out.seeds_apart /= n;
  return out;
}

std::string room_name(u32 room) {
  if (room == k_room_a) return "the lit room";
  return room == k_room_b ? "the room beside it" : "the room above it";
}

// **What parts two pictures of a dark room, in the mode whose rays follow what the cache learned**
// (printed; nothing here is checked). With the guide on, a sample's direction is drawn from its
// cell's shares, so a small change of a share can send a ray elsewhere: two pictures of one room
// stop being a pair ray for ray and part in places. Where they part, the paths' own noise no longer
// cancels, and a pixel's difference may be that noise and no lamp's light. Two more pictures help
// to tell the two apart:
//
//   - *the lamp down once more*. Nothing is changed, so a pixel that differs differs by the order
//     the card's threads arrive in.
//   - *the lamp twice as bright*. A lamp's light is in proportion to it, so of light that came
//     through a wall the second step (once to twice) is the first (down to once) over again, pixel
//     by pixel, and the likeness of the two steps nears 1 where that light stands above the noise.
//     Steps that are noise are about -1/2 alike where all three pictures lie equally far apart, and
//     nearer 0 where they have parted little.
//
// **The likeness is read with the two sums, the brighter and the darker, never alone**: a leak that
// falls in rare places can have a noise's likeness, but it only adds. Both signs and a likeness
// from about -0.7 to about 0 is noise; one sign is a leak whatever the likeness; near 1 is a leak.
// All of these are over the room, where a leak of a few pixels drowns, so **the worst pixel is
// printed by itself**: light through the wall gives it a second step about equal to its first.
void say_what_parts_them(const gfx::Device& device, const std::string& gltf, const RoomView& view,
                         const std::string& mode_name, const Seen& seen, const Truth& truth,
                         const std::vector<f64>& lit, const std::vector<f64>& down,
                         const std::vector<f64>& twice) {
  std::vector<f64> again;
  {
    Rig rig;
    if (!rig.build(device, gltf, k_out, false) ||
        !rig.light_after(look(view), k_frames, again)) {
      MESSAGE("what parts the two pictures is not said: " << rig.error);
      return;
    }
  }
  for (u32 room = k_room_b; room <= k_room_c; ++room) {
    if ((view.dark_rooms & (1u << room)) == 0u) continue;
    const auto say = [&](const std::string& pair, const std::vector<f64>& a,
                         const std::vector<f64>& b) {
      const RoomLight r = light_in(room, seen, truth, a, b);
      MESSAGE(view.name << ", " << mode_name << ", " << room_name(room) << ", " << pair << ": "
                        << r.differ << " of " << r.pixels << " pixels differ, " << r.over
                        << " past their allowance, the worst " << r.worst << " of it; brighter by "
                        << r.brighter << " in all and darker by " << r.darker << ", " << r.mean
                        << " in the mean");
    };
    say("the lamp lit against down", lit, down);
    say("the lamp down against down again", again, down);
    say("the lamp twice as bright against lit", twice, lit);
    f64 both = 0.0, first = 0.0, second = 0.0;
    for (u32 p = 0; p < k_pixels; ++p) {
      if (seen.room[p] != room) continue;
      const f64 once = lit[p] - down[p];
      const f64 more = twice[p] - lit[p];
      both += once * more;
      first += once * once;
      second += more * more;
    }
    // What decides, in two lines a room: the first step beside the second, over the room and at the
    // pixel the bound finds worst.
    const RoomLight step = light_in(room, seen, truth, lit, down);
    const RoomLight next = light_in(room, seen, truth, twice, lit);
    const f64 n = std::max(1.0, static_cast<f64>(step.pixels));
    const f64 scale = std::sqrt(first * second);
    const std::string where = view.name + ", " + mode_name + ", " + room_name(room);
    MESSAGE(where << ", OVER THE ROOM: the first step (lit against down) " << step.mean
                  << " in the mean, " << std::sqrt(first / n)
                  << " in size; the second step (twice the lamp against lit) " << next.mean
                  << " in the mean, " << std::sqrt(second / n)
                  << " in size; the likeness of the two steps "
                  << (scale > 0.0 ? both / scale : 0.0)
                  << std::string(scale > 0.0 ? "" : " (a step is nothing)"));
    const u32 at = step.worst_pixel;
    if (at >= k_pixels) {
      MESSAGE(where << ", AT THE WORST PIXEL: there is none, lit and down are the same");
      continue;
    }
    MESSAGE(where << ", AT THE WORST PIXEL, x " << at % k_width << " y " << at / k_width
                  << ": the first step (lit against down) " << lit[at] - down[at]
                  << "; the second step (twice the lamp against lit) " << twice[at] - lit[at]
                  << "; its light with the lamp down " << down[at] << ", down again " << again[at]
                  << ", lit " << lit[at] << ", twice " << twice[at]);
  }
  MESSAGE(view.name << ", " << mode_name
                    << ", HOW TO READ THE STEPS: a second step about equal to the first is light, "
                       "a leak. Unequal steps with a likeness at noise level (about -0.7 to about "
                       "0, pixels both brighter and darker) are the guide's directions parting. "
                       "Pixels brighter alone are a leak whatever the likeness");
}

// ---- the lamp's light told by its colour -----------------------------------------------------
//
// **The first stage of R578's measure: printed, and nothing here is held**
// (docs/experiments/guided-bounce-leak-measure-2026-12.md, "7. A first stage"). Every surface here
// is one grey, the ground is neutral, the sun is white and the sky is `k_sky`, so light that never
// met the lamp is a mixture of white and the sky's colour whichever rays were drawn. Its product
// with `k_tint`, at right angles to both, is nothing but the arithmetic's rounding. A green lamp's
// light is not: what the product finds in a dark pixel of one picture is the lamp's.
//
// Every figure is for a white lamp of the green one's luminance, so that it stands beside the
// allowances above, and mostly as a share of the pixel's own light.
constexpr Dvec3 k_tint{-0.20, 0.35, -0.15};
constexpr Vec3 k_green{0.0f, 1.0f, 0.0f};
constexpr f64 k_green_luminance = 0.7152;  // `gi_luminance`'s weight, what the guide learns by
constexpr f32 k_green_lit = k_lit / static_cast<f32>(k_green_luminance);

// The page's figures for the bound that is to come, in shares of a pixel's light. The floor is its
// estimate for the noisiest kind of pixel, not measured; the arithmetic is the capture's rounding
// and the light a lamp may add untested; the spreads are for one picture's pixels, for those of two
// pictures, and for the lines of `k_line`.
constexpr f64 k_worst_floor = 2.0e-3;
constexpr f64 k_arithmetic = 1.0 / 1430.0 + 1.0 / 4096.0;
constexpr f64 k_pixel_spreads = 5.2;
constexpr f64 k_twice_spreads = 5.3;
constexpr f64 k_line_spreads = 5.45;
constexpr u32 k_line = 16;
constexpr f64 k_planted_pixel = 0.014;
constexpr f64 k_planted_line = 0.005;
// The fewest pixels a kind is taken for the noisiest by. The largest of many spreads is asked for,
// and a spread over n pixels is itself uncertain by about 1 / sqrt(2 (n - 1)) of its size: 71 % at
// two pixels, which can name a kind the noisiest by chance, and 13 % at thirty.
constexpr u32 k_kind_pixels = 30;

f64 light_at(const std::vector<f64>& rgb, u32 p) {
  return (rgb[p * 3] + rgb[p * 3 + 1] + rgb[p * 3 + 2]) / 3.0;
}

f64 lamp_by_colour(const std::vector<f64>& rgb, u32 p) {
  const Dvec3 colour{rgb[p * 3], rgb[p * 3 + 1], rgb[p * 3 + 2]};
  return brdf_ref::dot(k_tint, colour) / k_tint.y * k_green_luminance;
}

// The same over the pixel's own light, for every pixel; nothing where a pixel has none.
std::vector<f64> shares_of(const std::vector<f64>& rgb) {
  std::vector<f64> out(k_pixels, 0.0);
  for (u32 p = 0; p < k_pixels; ++p) {
    const f64 light = light_at(rgb, p);
    if (light > 0.0) out[p] = lamp_by_colour(rgb, p) / light;
  }
  return out;
}

// A kind of dark pixel: its room, the face of the room, and its light within a doubling. The
// rounding is a share of the light that differs from kind to kind, so it is never pooled over a
// room. The kind is taken from the lamp-down picture and is one pixel's in every picture.
struct Kind {
  u32 room = k_shell;
  u32 face = 0;
  int doubling = 0;  // the light is from 2^(doubling - 1) up to 2^doubling
  u32 pixels = 0;
  std::string name;
};

struct Kinds {
  std::vector<Kind> list;
  std::vector<u32> of;  // each pixel's place in `list`; `k_pixels` for a pixel of none
  u32 unlit = 0;        // the dark rooms' pixels with no light at all, which have no share
};

std::string face_name(const Dvec3& normal) {
  if (normal.y != 0.0) return normal.y > 0.0 ? "floor" : "ceiling";
  if (normal.x != 0.0) return normal.x > 0.0 ? "left wall" : "right wall";
  return normal.z > 0.0 ? "back wall" : "front wall";
}

Kinds kinds_of(const RoomView& view, const Seen& seen, const std::vector<f64>& down_rgb) {
  const std::vector<Quad> quads = three_rooms(view.open);
  Kinds out;
  out.of.assign(k_pixels, k_pixels);
  for (u32 p = 0; p < k_pixels; ++p) {
    const u32 room = seen.room[p];
    if (room == k_shell || (view.dark_rooms & (1u << room)) == 0u) continue;
    const f64 light = light_at(down_rgb, p);
    if (!(light > 0.0)) {
      ++out.unlit;
      continue;
    }
    int doubling = 0;
    (void)std::frexp(light, &doubling);
    const u32 face = seen.face[p];
    u32 k = 0;
    while (k < out.list.size() && (out.list[k].room != room || out.list[k].face != face ||
                                   out.list[k].doubling != doubling)) {
      ++k;
    }
    if (k == out.list.size()) {
      std::ostringstream name;
      name << room_name(room) << ", its " << face_name(quads[face].normal) << ", light "
           << std::ldexp(1.0, doubling - 1) << " to " << std::ldexp(1.0, doubling);
      Kind kind;
      kind.room = room;
      kind.face = face;
      kind.doubling = doubling;
      kind.name = name.str();
      out.list.push_back(kind);
    }
    ++out.list[k].pixels;
    out.of[p] = k;
  }
  return out;
}

struct Scatter {
  f64 mean = 0.0;      // an offset: nothing where no light of the lamp's is there
  f64 spread = 0.0;    // the standard deviation about it
  f64 furthest = 0.0;  // the furthest from it, signed
};

Scatter scatter_of(const Kinds& kinds, u32 kind, const std::vector<f64>& share) {
  Scatter out;
  const f64 n = static_cast<f64>(kinds.list[kind].pixels);
  for (u32 p = 0; p < k_pixels; ++p) {
    if (kinds.of[p] == kind) out.mean += share[p] / n;
  }
  f64 squares = 0.0;
  for (u32 p = 0; p < k_pixels; ++p) {
    if (kinds.of[p] != kind) continue;
    const f64 off = share[p] - out.mean;
    squares += off * off;
    if (std::fabs(off) > std::fabs(out.furthest)) out.furthest = off;
  }
  if (n > 1.0) out.spread = std::sqrt(squares / (n - 1.0));
  return out;
}

// A room's straight lines of `k_line` pixels, in four directions: how much less their means scatter
// than their pixels do (a quarter where pixels are independent, all of it where a line's pixels
// share one rounding), and the line with the most of the lamp in it. One offset is taken off for
// the room, so kinds whose means differ make a line keep more: that errs to a wider bound.
struct Lines {
  u32 count = 0;
  f64 kept = 0.0;  // the means' spread over the pixels'
  f64 most = 0.0;  // the largest mean
  u32 from = k_pixels;
  u32 way = 0;
};
constexpr i32 k_ways[4][2] = {{1, 0}, {0, 1}, {1, 1}, {1, -1}};

bool in_room(const Kinds& kinds, u32 p, u32 room) {
  return kinds.of[p] < kinds.list.size() && kinds.list[kinds.of[p]].room == room;
}

Lines lines_of(const Kinds& kinds, u32 room, const std::vector<f64>& share) {
  constexpr i32 wide = static_cast<i32>(k_width);
  constexpr i32 high = static_cast<i32>(k_height);
  constexpr i32 last = static_cast<i32>(k_line) - 1;
  Lines out;
  f64 means = 0.0, mean_squares = 0.0, pixel_squares = 0.0;
  for (u32 way = 0; way < 4; ++way) {
    const i32 dx = k_ways[way][0];
    const i32 dy = k_ways[way][1];
    for (i32 y = 0; y < high; ++y) {
      for (i32 x = 0; x < wide; ++x) {
        if (x + dx * last >= wide || y + dy * last < 0 || y + dy * last >= high) continue;
        f64 sum = 0.0, squares = 0.0;
        i32 held = 0;
        for (; held <= last; ++held) {
          const u32 p = static_cast<u32>((y + dy * held) * wide + x + dx * held);
          if (!in_room(kinds, p, room)) break;
          sum += share[p];
          squares += share[p] * share[p];
        }
        if (held <= last) continue;
        const f64 mean = sum / k_line;
        ++out.count;
        means += mean;
        mean_squares += mean * mean;
        pixel_squares += squares / k_line;
        if (out.from == k_pixels || mean > out.most) {
          out.most = mean;
          out.from = static_cast<u32>(y * wide + x);
          out.way = way;
        }
      }
    }
  }
  if (out.count == 0) return out;
  const f64 n = static_cast<f64>(out.count);
  const f64 offset = means / n;
  const f64 of_pixels = pixel_squares / n - offset * offset;
  const f64 of_means = mean_squares / n - offset * offset;
  if (of_pixels > 0.0) out.kept = std::sqrt(std::max(of_means, 0.0) / of_pixels);
  return out;
}

std::string place(u32 p) {
  return "x " + std::to_string(p % k_width) + " y " + std::to_string(p / k_width);
}

// The stage, from 6 m, for the guided mode and for the one that lights its hits through walls. The
// lamp-down picture is `hold`'s own, whose lamp is white and a millionth: it is the null, and what
// it shows is the floor. The green pictures are drawn beside the white ones, which every check of
// `hold` keeps. The guided mode's two: the lamp at the white one's luminance and at twice it; and
// the green lamp's reference. The other mode's: the lamp once, which should show in both rooms.
void say_the_lamps_colour(const gfx::Device& device, const std::string& gltf, const RoomView& view,
                          const Mode& mode, const Seen& seen, const Truth& truth,
                          const std::vector<f64>& down_rgb) {
  const std::string where = view.name + ", " + mode.name + ", BY COLOUR, ";
  const bool guided = !mode.through_walls;
  // What the reading rests on.
  const f64 of_white = brdf_ref::dot(k_tint, brdf_ref::dvec3(k_white));
  const f64 of_sky = brdf_ref::dot(k_tint, brdf_ref::dvec3(k_sky));
  REQUIRE_MESSAGE(std::fabs(of_white) < 1e-7, "white light has a part along the tint");
  REQUIRE_MESSAGE(std::fabs(of_sky) < 1e-7, "the sky's light has a part along the tint");
  REQUIRE_MESSAGE(down_rgb.size() == size_t{k_pixels} * 3,
                  "the lamp-down picture kept no three channels");
  for (const u32 room : {k_room_a, k_room_b, k_room_c}) {
    const std::string hardly_seen = room_name(room) + " is hardly in the picture";
    REQUIRE_MESSAGE(seen.counts[room] > 1000, hardly_seen);
  }
  const Kinds kinds = kinds_of(view, seen, down_rgb);
  REQUIRE_MESSAGE(!kinds.list.empty(), "no pixel of a dark room has any light");

  const auto build = [&](Rig& rig, f32 intensity, bool with_reference) {
    REQUIRE_MESSAGE(rig.build(device, gltf, intensity, with_reference, k_green), rig.error);
    const Vec3 ground = rig.data.ground_albedo;
    const bool neutral = ground.x == ground.y && ground.y == ground.z;
    const bool stand_in_sky = !rig.data.sky.has_value();
    const bool one_lamp = rig.data.lamps.size() == 1;
    bool grey = !rig.data.sources.empty();
    for (const auto& source : rig.data.sources) {
      for (const auto& material : source.data.materials) {
        const Vec4 base = material.base_color;
        grey = grey && base.x == base.y && base.y == base.z && material.base_color_image < 0;
      }
    }
    REQUIRE_MESSAGE(grey, "a surface has a colour, or the scene has no mesh to read one from");
    REQUIRE_MESSAGE(neutral, "the ground has a colour");
    REQUIRE_MESSAGE(stand_in_sky, "the scene names a sky, whose light is not `k_sky`'s");
    REQUIRE_MESSAGE(one_lamp, "the scene has not one lamp");
  };
  const auto draw = [&](f32 intensity, std::vector<f64>& rgb) {
    Rig rig;
    std::vector<f64> mean;
    build(rig, intensity, false);
    REQUIRE_MESSAGE(rig.light_after(look(view), k_frames, mean, &rgb), rig.error);
    REQUIRE_MESSAGE(rig.renderer.stats().lamp_lights == 1, "the green lamp is not drawn");
  };
  std::vector<f64> lit_rgb, twice_rgb;
  draw(k_green_lit, lit_rgb);
  if (guided) draw(k_green_lit * 2.0f, twice_rgb);

  struct Picture {
    std::string name;
    std::vector<f64> share;
    f64 spreads;  // the page's bound for it, in spreads of the floor
  };
  std::vector<Picture> pictures;
  pictures.push_back({"THE NULL (the lamp down)", shares_of(down_rgb), k_pixel_spreads});
  pictures.push_back({"THE GREEN LAMP", shares_of(lit_rgb), k_pixel_spreads});
  if (guided) {
    pictures.push_back({"THE GREEN LAMP AT TWICE", shares_of(twice_rgb), k_twice_spreads});
  }

  // The floor, a kind of pixel at a time; the noisiest is taken from the kinds of `k_kind_pixels`
  // and more, and the others are named.
  u32 noisiest = k_pixels;  // none
  f64 noisiest_spread = 0.0;
  u32 left_out = 0;
  std::ostringstream small_kinds;
  for (u32 k = 0; k < kinds.list.size(); ++k) {
    const Kind& kind = kinds.list[k];
    for (const Picture& picture : pictures) {
      const Scatter s = scatter_of(kinds, k, picture.share);
      MESSAGE(where << "A KIND OF PIXEL, " << kind.name << ", " << kind.pixels << " pixels, "
                    << picture.name << ", shares of its light: mean " << s.mean << ", spread "
                    << s.spread << ", furthest from the mean " << s.furthest << ", "
                    << (s.spread > 0.0 ? std::fabs(s.furthest) / s.spread : 0.0) << " spreads");
    }
    const f64 null_spread = scatter_of(kinds, k, pictures[0].share).spread;
    if (kind.pixels < k_kind_pixels) {
      ++left_out;
      small_kinds << "; " << kind.name << ", " << kind.pixels << " pixels, spread " << null_spread;
    } else if (noisiest == k_pixels || null_spread > noisiest_spread) {
      noisiest = k;
      noisiest_spread = null_spread;
    }
  }
  MESSAGE(where << "KINDS LEFT OUT of the floor, under " << k_kind_pixels << " pixels: " << left_out
                << " of " << kinds.list.size() << small_kinds.str());
  const f64 floor_spread = std::max(k_worst_floor, noisiest_spread);
  const f64 bound = k_pixel_spreads * floor_spread + k_arithmetic;
  f64 kept = 0.0;
  for (u32 room = k_room_b; room <= k_room_c; ++room) {
    const Lines null_lines = lines_of(kinds, room, pictures[0].share);
    kept = std::max(kept, null_lines.kept);
    MESSAGE(where << "LINES OF " << k_line << " in " << room_name(room) << ", the null: "
                  << null_lines.count << " lines, whose means keep " << null_lines.kept
                  << " of their pixels' spread (0.25: the pixels are independent; 1: a line shares "
                     "one rounding)");
  }
  // No line is taken for quieter than independent pixels would make it.
  const f64 line_bound = k_line_spreads * floor_spread * std::max(kept, 0.25);
  std::ostringstream which;
  if (noisiest == k_pixels) {
    which << "no kind is large enough to give one, and the page's estimate stands alone";
  } else {
    which << "the noisiest kind is " << kinds.list[noisiest].name << ", "
          << kinds.list[noisiest].pixels << " pixels, spread " << noisiest_spread;
  }
  MESSAGE(where << "THE FLOOR: " << which.str() << " (estimated: at most " << k_worst_floor
                << "); " << kinds.unlit << " dark pixels have no light. The bound it would give, "
                << "held nowhere: " << bound << " of a pixel's light, " << line_bound
                << " for a line's mean");

  // Where each picture stands to that bound, and the most of the lamp it shows.
  for (const Picture& picture : pictures) {
    const f64 limit = picture.spreads * floor_spread + k_arithmetic;
    for (u32 room = k_room_b; room <= k_room_c; ++room) {
      u32 over = 0, held = 0, most = k_pixels;
      for (u32 p = 0; p < k_pixels; ++p) {
        if (!in_room(kinds, p, room)) continue;
        ++held;
        if (picture.share[p] > limit) ++over;
        if (most == k_pixels || picture.share[p] > picture.share[most]) most = p;
      }
      if (most == k_pixels) continue;
      const Lines lines = lines_of(kinds, room, picture.share);
      MESSAGE(where << picture.name << ", " << room_name(room) << ": " << over << " of " << held
                    << " pixels past " << limit << ", the most " << picture.share[most] << " at "
                    << place(most) << "; the line with the most " << lines.most << " of an allowed "
                    << line_bound);
    }
  }

  // Whether the lamp's light keeps its colour on its way: all of a room's gain is green, and the
  // one picture's reading is the pair's gain in luminance.
  for (const u32 room : {k_room_a, k_room_b, k_room_c}) {
    const f64 n = static_cast<f64>(seen.counts[room]);
    f64 gain[3] = {};
    f64 read = 0.0;
    for (u32 p = 0; p < k_pixels; ++p) {
      if (seen.room[p] != room) continue;
      for (u32 c = 0; c < 3; ++c)
        gain[c] += (lit_rgb[p * 3 + c] - down_rgb[p * 3 + c]) / n;
      read += lamp_by_colour(lit_rgb, p) / n;
    }
    MESSAGE(where << "THE LAMP'S COLOUR, " << room_name(room)
                  << ": the green lamp's picture less the lamp-down one is red " << gain[0]
                  << ", green " << gain[1] << ", blue " << gain[2]
                  << " in the mean; the green in luminance " << gain[1] * k_green_luminance
                  << ", and read by colour from the one picture " << read);
  }
  if (!guided) return;

  // The green lamp's reference beside the white one's. On one grey a white lamp's light w is w in
  // each channel, so scaled channel by channel to the green lamp it is w * k_green_lit / k_lit in
  // the green alone, which reads as w: the two are compared as they stand.
  {
    const ScopedTunable plain("renderer.gi.mode", "off");  // no cache, as for the white one's
    Rig rig;
    std::vector<f64> mean, whole_rgb, direct_rgb;
    build(rig, k_green_lit, true);
    REQUIRE_MESSAGE(rig.reference_light(look(view), k_seeds[0], false, mean, &whole_rgb),
                    rig.error);
    REQUIRE_MESSAGE(rig.reference_light(look(view), k_seeds[0], true, mean, &direct_rgb),
                    rig.error);
    for (const u32 room : {k_room_a, k_room_b, k_room_c}) {
      const f64 n = static_cast<f64>(seen.counts[room]);
      f64 green = 0.0, white = 0.0, green_direct = 0.0, white_direct = 0.0, drawn = 0.0;
      f64 squares = 0.0, furthest = 0.0, direct_furthest = 0.0, share = 0.0;
      for (u32 p = 0; p < k_pixels; ++p) {
        if (seen.room[p] != room) continue;
        const f64 whole = lamp_by_colour(whole_rgb, p);
        const f64 direct = lamp_by_colour(direct_rgb, p);
        const f64 apart = whole - truth.lamp[0][p];
        const f64 light = light_at(whole_rgb, p);
        green += whole / n;
        white += truth.lamp[0][p] / n;
        green_direct += direct / n;
        white_direct += truth.direct[p] / n;
        drawn += lamp_by_colour(lit_rgb, p) / n;
        squares += apart * apart / n;
        furthest = std::max(furthest, std::fabs(apart));
        direct_furthest = std::max(direct_furthest, std::fabs(direct - truth.direct[p]));
        if (light > 0.0) share = std::max(share, std::fabs(whole) / light);
      }
      MESSAGE(where << "THE REFERENCE, " << room_name(room) << ": the green lamp's light " << green
                    << " in the mean, the white one's scaled " << white << ", apart by "
                    << std::sqrt(squares) << " in size and " << furthest
                    << " at the worst pixel; with no bounce " << green_direct << " and "
                    << white_direct << ", apart by " << direct_furthest
                    << " at the worst; the most the green one shows of a pixel's light " << share
                    << "; the renderer's green lamp " << drawn);
    }
  }

  // A leak made by hand in a copy of the green lamp's picture: this shows the bound's arithmetic
  // finds one, and nothing about how light would come through a wall.
  if (noisiest == k_pixels) {
    MESSAGE(where << "NO LEAK PLANTED: no kind has " << k_kind_pixels << " pixels to choose from");
    return;
  }
  const auto plant = [](std::vector<f64>& rgb, u32 p, f64 share) {
    rgb[p * 3 + 1] += share * light_at(rgb, p) / k_green_luminance;
  };
  const auto found = [](bool yes) { return std::string(yes ? "FOUND" : "NOT FOUND"); };
  u32 at = k_pixels;
  u32 passed = 0;
  for (u32 p = 0; p < k_pixels && at == k_pixels; ++p) {
    if (kinds.of[p] == noisiest && ++passed > kinds.list[noisiest].pixels / 2) at = p;
  }
  REQUIRE_MESSAGE(at < k_pixels, "the noisiest kind has no pixel to plant a leak in");
  std::vector<f64> planted = lit_rgb;
  plant(planted, at, k_planted_pixel);
  const f64 after = shares_of(planted)[at];
  MESSAGE(where << "A LEAK PLANTED in one pixel of the noisiest kind, " << k_planted_pixel
                << " of its light, at " << place(at) << ": it read " << pictures[1].share[at]
                << " and reads " << after << " against " << bound << ", " << found(after > bound));

  // The first line across the picture that is all of that kind, or else all of its room.
  const u32 room = kinds.list[noisiest].room;
  u32 from = k_pixels;
  for (const bool alike : {true, false}) {
    for (u32 p = 0; p + k_line <= k_pixels && from == k_pixels; ++p) {
      if (p % k_width + k_line > k_width) continue;
      u32 held = 0;
      while (held < k_line && in_room(kinds, p + held, room) &&
             (!alike || kinds.of[p + held] == noisiest)) {
        ++held;
      }
      if (held == k_line) from = p;
    }
  }
  if (from == k_pixels) {
    MESSAGE(where << "A LEAK PLANTED in a line: no line of " << k_line << " lies in "
                  << room_name(room));
    return;
  }
  planted = lit_rgb;
  for (u32 i = 0; i < k_line; ++i)
    plant(planted, from + i, k_planted_line);
  const std::vector<f64> planted_share = shares_of(planted);
  f64 before_mean = 0.0, after_mean = 0.0;
  u32 alone = 0;
  for (u32 i = 0; i < k_line; ++i) {
    before_mean += pictures[1].share[from + i] / k_line;
    after_mean += planted_share[from + i] / k_line;
    if (planted_share[from + i] > bound) ++alone;
  }
  const Lines lines = lines_of(kinds, room, planted_share);
  MESSAGE(where << "A LEAK PLANTED in a line of " << k_line << ", " << k_planted_line
                << " of each pixel's light, from " << place(from) << ": its mean read "
                << before_mean << " and reads " << after_mean << " against " << line_bound << ", "
                << found(after_mean > line_bound) << "; " << alone
                << " of its pixels past the one-pixel bound; the room's line with the most "
                << lines.most << " from " << place(lines.from) << ", a step of "
                << k_ways[lines.way][0] << " across and " << k_ways[lines.way][1] << " down");
}

// One mode at one view: the lamp's light in the rooms it cannot reach, held to the reference.
void hold(const gfx::Device& device, const std::string& gltf, u32 index, const Mode& mode,
          const Truth& truth) {
  const RoomView view = view_of(index);
  const Seen seen = seen_from(view);
  const std::string mode_name = mode.name;
  const ScopedTunable gi("renderer.gi.mode", mode.gi);
  const ScopedTunable hits("renderer.lights.hits", mode.hits);
  const ScopedTunable spread("renderer.gi.spread", mode.levers);
  const ScopedTunable memory("renderer.gi.memory", mode.levers);
  const ScopedTunable guide("renderer.gi.guide", mode.levers);
  // The two pictures are compared, and with the bounce on a full bucket and the young cells' rays
  // go by the order the card's threads arrive (R500): a cache wide enough, and no young rays.
  const ScopedTunable cache("renderer.gi.cache_mib", "1024");
  const ScopedTunable young("renderer.gi.young_rays", "false");
  // Off is its default: on, it mixes the ambient channel by channel (`say_the_lamps_colour`).
  const ScopedTunable highlight("renderer.ambient.highlight", "off");
  std::vector<f64> lit, down, down_rgb;
  for (const bool on : {true, false}) {
    Rig rig;
    REQUIRE_MESSAGE(rig.build(device, gltf, on ? k_lit : k_out, false), rig.error);
    // The scale this renderer hands its passes and its resolve.
    require_cache_level(index, seen, rig.renderer.settings().gi_cell_scale);
    REQUIRE_MESSAGE(
        rig.light_after(look(view), k_frames, on ? lit : down, on ? nullptr : &down_rgb),
        rig.error);
    CHECK(rig.renderer.stats().lamp_lights == 1);
    // The mode is the one asked for: `resolve_settings` turns the cache off where it cannot run,
    // and a cache that is off shares nothing.
    CHECK((rig.resolved.gi_mode == GiMode::Off) == (std::string(mode.gi) == "off"));
    CHECK((rig.resolved.gi_mode == GiMode::Bounce) == (std::string(mode.gi) == "bounce"));
    CHECK(rig.resolved.gi_guide == (std::string(mode.levers) == "true"));
    CHECK(((rig.renderer.resolve_diagnose() & gfx::k_resolve_diagnose_hit_lamps) != 0u) ==
          (std::string(mode.hits) != "off"));
  }
  if (view.sees_lit) {
    // The lamp is lit and the picture shows it: without this every bound below is met by a lamp
    // that does nothing.
    // At an albedo of a half the bounces add at most the direct light again (1/2 + 1/4 + ...), so
    // the direct light alone, which every mode draws, is half the reference's; a quarter is asked,
    // since the direct light and its bounces do not fall alike over the part of the room seen.
    const RoomLight a = light_in(k_room_a, seen, truth, lit, down);
    MESSAGE(view.name << ", " << mode_name << ", " << room_name(k_room_a) << ": the lamp's light "
                      << a.mean << ", the reference's " << a.reference << ", " << a.direct
                      << " of it with no bounce");
    CHECK(a.pixels > 1000);
    CHECK(a.reference > 0.0);
    CHECK(a.mean > a.reference * 0.25);
    // **And the cache holds it**, in every mode whose hits are lit: a cache with none of the lamp's
    // light in it would keep the dark rooms dark whatever its key shares. The first bounce is over
    // a half of the reference's three (1 / (1 + 1/2 + 1/4) at this albedo, and the open front loses
    // more of the later ones), so a cache of one bounce shows over half of what the bounces add; a
    // half of that is asked, which is that the light is there and not how near it comes.
    CHECK(a.reference > a.direct);
    if (std::string(mode.hits) != "off") {
      CHECK(a.mean - a.direct > (a.reference - a.direct) * 0.25);
    }
  }
  const bool guided = std::string(mode.levers) == "true" && view.dark_rooms != 0u;
  std::vector<f64> twice;
  if (guided) {
    Rig rig;
    REQUIRE_MESSAGE(rig.build(device, gltf, k_lit * 2.0f, false), rig.error);
    REQUIRE_MESSAGE(rig.light_after(look(view), k_frames, twice), rig.error);
    CHECK(rig.renderer.stats().lamp_lights == 1);
    if (view.sees_lit) {
      // The lamp is twice as bright and the picture shows it: without this the second step below is
      // met by a lamp nobody turned up. The step adds the lamp's light over again, so a quarter of
      // the reference's is asked of it as of the first. On 2026-12-28 from 6 m the reference's was
      // 0.631, so 0.158 is asked; the direct light alone was 0.401, and doubling the lamp doubles
      // that whatever the cache does with the bounces.
      const RoomLight more = light_in(k_room_a, seen, truth, twice, lit);
      MESSAGE(view.name << ", " << mode_name << ", " << room_name(k_room_a)
                        << ": the lamp's light again at twice the lamp " << more.mean
                        << ", the reference's " << more.reference);
      CHECK(more.mean > more.reference * 0.25);
    }
  }
  for (u32 room = k_room_b; room <= k_room_c; ++room) {
    if ((view.dark_rooms & (1u << room)) == 0u) continue;
    const RoomLight r = light_in(room, seen, truth, lit, down);
    MESSAGE(view.name << ", " << mode_name << ", " << room_name(room) << ": the lamp's light "
                      << r.mean << " in the mean, allowed " << r.allowed << "; the worst pixel "
                      << r.worst_light << ", " << r.worst << " of its allowance; the reference "
                      << r.reference << ", at worst " << r.reference_worst
                      << ", its two seeds' pictures " << r.seeds_apart << " apart");
    CHECK(r.pixels > 1000);
    if (mode.through_walls) {
      // Lit through the wall, by that value's own definition, wherever the lamp stands in reach.
      CHECK(r.mean > r.allowed);
      CHECK(r.worst > 1.0);
      continue;
    }
    CHECK(std::fabs(r.mean) <= r.allowed);
    if (!guided) {
      CHECK(r.worst <= 1.0);
      continue;
    }
    // The guide sends a pixel's rays elsewhere for one unit's change of a share, so its two
    // pictures are no pair pixel by pixel. The same allowance is held over every block of the room,
    // and by both steps of the lamp: a lamp's light is in both. What that lets by is said over
    // `light_in`.
    const RoomLight next = light_in(room, seen, truth, twice, lit);
    const auto say_block = [&](const std::string& step, const RoomLight& of) {
      MESSAGE(view.name << ", " << mode_name << ", " << room_name(room) << ", THE WORST BLOCK, "
                        << step << ": from x " << of.block_at % (k_width / k_block) * k_block
                        << " y " << of.block_at / (k_width / k_block) * k_block << ", "
                        << of.block_pixels << " of the room's pixels in it, their light "
                        << of.block_light << " in all of an allowed " << of.block_allowed << ", "
                        << of.worst_block << " of it");
    };
    say_block("the first step (lit against down)", r);
    say_block("the second step (twice the lamp against lit)", next);
    CHECK(r.worst_block <= 1.0);
    CHECK(next.worst_block <= 1.0);
    // A pixel that is not a finite number makes its block's ratio not a number, and the next
    // block's takes that one's place. It stays in the room's mean, so the mean is asked to be
    // finite, which it is for every finite picture: this is red for nothing else.
    CHECK(std::isfinite(next.mean));
  }
  if (guided) say_what_parts_them(device, gltf, view, mode_name, seen, truth, lit, down, twice);
  if (index == k_view_6m && (guided || mode.through_walls)) {
    say_the_lamps_colour(device, gltf, view, mode, seen, truth, down_rgb);
  }
}

// The reference itself finds the dark rooms dark, or its difference would be the bound's own hole:
// at the worst pixel under a thousandth of what the lamp puts on the plaster a metre away (its
// intensity times the albedo over pi).
void reference_is_dark(u32 index, const Truth& truth) {
  const RoomView view = view_of(index);
  const Seen seen = seen_from(view);
  const f64 a_metre_away = static_cast<f64>(k_lit) * 0.5 / static_cast<f64>(k_pi);
  f64 dark = 0.0;
  for (u32 p = 0; p < k_pixels; ++p) {
    if (seen.room[p] == k_shell || (view.dark_rooms & (1u << seen.room[p])) == 0u) continue;
    dark = std::max({dark, std::fabs(truth.lamp[0][p]), std::fabs(truth.lamp[1][p])});
  }
  CHECK(dark < a_metre_away * 1e-3);
}

bool open_device(gfx::Device& device) {
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("skipped: no Vulkan device: " << error);
    return false;
  }
  if (!device.features().buffer_int64_atomics || !device.features().ray_query) {
    MESSAGE("skipped: the device has no 64-bit buffer atomics or no ray queries");
    return false;
  }
  return true;
}

// A view's rooms on disk and its reference, then each mode by name.
void every_mode(u32 index) {
  gfx::Device device;
  if (!open_device(device)) return;
  // The level first, from the settings every renderer below resolves; `hold` asks it again of the
  // renderer that draws.
  ResolvedSettings resolved;
  resolve_settings(rig_settings(), device.features(), nullptr, resolved);
  require_cache_level(index, seen_from(view_of(index)), resolved.gi_cell_scale);
  const test::TempDir dir("renderer_gi_leak");
  std::string gltf;
  REQUIRE(write_rooms(dir, three_rooms(view_of(index).open), gltf));
  const Truth* truth = truth_of(device, gltf, index);
  if (truth == nullptr) return;
  reference_is_dark(index, *truth);
  for (const Mode& mode : k_modes) {
    // A view of the lit room alone holds no dark one: it is there to show that the lamp is lit, and
    // the modes that carry its light are enough for that.
    if (view_of(index).dark_rooms == 0u && std::string(mode.hits) != "shadowed") continue;
    SUBCASE(mode.name) { hold(device, gltf, index, mode, *truth); }
  }
}

}  // namespace

TEST_CASE("gi leak: the views stand at the cells they are named for") {
  // No device: the pictures' own geometry, and the reading of the key each view was placed by
  // (domain/gfx's `gi cache key: a partition's two sides are apart, ...` holds the reading). The
  // 70 and 450 m views are here and not in a picture's case yet (the file's head).
  const f32 scale = 0.004f;
  for (u32 index = k_view_6m; index <= k_view_450m; ++index) {
    const RoomView view = view_of(index);
    CAPTURE(view.name);
    const Seen seen = seen_from(view);
    MESSAGE(view.name << ": " << seen.nearest_m << " to " << seen.farthest_m << " m; "
                      << seen.counts[k_room_a] << ", " << seen.counts[k_room_b] << " and "
                      << seen.counts[k_room_c] << " pixels of the three rooms");
    const LevelRange at = levels_at(seen, scale);
    CHECK(at.nearest == levels_of(index).nearest);
    CHECK(at.farthest == levels_of(index).farthest);
    for (const u32 room : {k_room_a, k_room_b, k_room_c})
      CHECK(seen.counts[room] > 1000);
  }
  // What shares a cell: A's edge of the partition with B's at 40 cm, A's floor with C's at 3.2 m;
  // and from 6 m not even the top of the ladder's read reaches over the partition.
  CHECK(gfx::gi_floor_div(39, gfx::gi_cell_mm(4)) == gfx::gi_floor_div(361, gfx::gi_cell_mm(4)));
  CHECK(gfx::gi_floor_div(40, gfx::gi_cell_mm(7)) == gfx::gi_floor_div(1960, gfx::gi_cell_mm(7)));
  CHECK(static_cast<f64>(gfx::gi_cell_mm(gfx::k_gi_ladder - 1)) * 1.5e-3 < k_gap);
  // In the closed room, at a cell scale of 1, every cell read is wide enough to span it.
  const Seen in_b = seen_from(view_of(k_view_in_b));
  MESSAGE("in the dark room: " << in_b.nearest_m << " to " << in_b.farthest_m << " m; "
                               << in_b.counts[k_room_b] << " pixels");
  const u32 finest = gfx::gi_level(static_cast<f32>(in_b.nearest_m), 1.0f);
  CHECK(static_cast<f64>(gfx::gi_cell_mm(finest)) * 1e-3 > k_gap);
  CHECK(in_b.counts[k_room_b] > 1000);
  CHECK(in_b.counts[k_room_a] + in_b.counts[k_room_c] == 0);
  CHECK(seen_from(view_of(k_view_in_a)).counts[k_room_a] > 1000);
  for (const u32 index : {k_view_in_b, k_view_in_a}) {
    const RoomView view = view_of(index);
    CAPTURE(view.name);
    const LevelRange at = levels_at(seen_from(view), 1.0f);
    CHECK(at.nearest == levels_of(index).nearest);
    CHECK(at.farthest == levels_of(index).farthest);
  }
}

TEST_CASE("gi leak: a lamp's light stays in its room, seen from 6 m") { every_mode(k_view_6m); }

TEST_CASE("gi leak: a room no eye sees gives a closed one beside it nothing, whatever the cell") {
  const ScopedTunable scale("renderer.gi.cell_scale", "1.0");
  SUBCASE("the eye in the dark room") { every_mode(k_view_in_b); }
  SUBCASE("the eye in the lit room, which shows the lamp") { every_mode(k_view_in_a); }
}

// **The same two with the resolve's own read by one probe a level** (R585,
// `renderer.gi.resolve_read_one`, off; renderer.md, "One probe a level"). It draws one of the cells
// the full read blends, and where the drawn corner holds nothing the point's own: every cell it may
// meet is keyed as the full read's are, so a dark room stays as dark by the same bound. The two
// pictures of a room stay a pair, since a pixel's draws are made of its place, the frame and what
// it shows, and not of the lamp. The modes whose hits are lit through walls are red's proof here
// too.
TEST_CASE("gi leak: by one probe a level a lamp's light stays in its room, seen from 6 m") {
  const ScopedTunable read_one("renderer.gi.resolve_read_one", "true");
  every_mode(k_view_6m);
}

TEST_CASE("gi leak: by one probe a level a closed room no eye sees gives nothing, any cell") {
  const ScopedTunable read_one("renderer.gi.resolve_read_one", "true");
  const ScopedTunable scale("renderer.gi.cell_scale", "1.0");
  SUBCASE("the eye in the dark room") { every_mode(k_view_in_b); }
  SUBCASE("the eye in the lit room, which shows the lamp") { every_mode(k_view_in_a); }
}
