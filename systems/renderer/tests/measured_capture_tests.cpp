// The channels a tool measures with (roadmap T242; docs/subsystems/renderer.md, "The channels a
// tool measures with"): `depth_m`, metres along the view's axis, and `position_from_eye`, the point
// under the pixel from the frame's eye.
//
// **The truth is a wall whose faces are known.** Thirty-two bricks stand at positions f64 holds
// exactly, the reference casts each pixel's ray against them in f64 with a basis of its own, and
// every rasterizer and the ray path must give the same distance and the same point to two
// millimetres. Bricks and not one slab: the software rasterizer leaves out a triangle whose box is
// over 64 x 64 pixels in area, so one slab would be a wall with nothing drawn on it. Two
// millimetres is the hardware's: it snaps a vertex to a 256th of a pixel, and on the wall's far
// end, 13 m off and seen 60 degrees from square, a pixel is up to 0.13 m of depth, so a snapped
// corner moves the plane by about half a millimetre. Where the wall stands from the camera, and
// that enough of its pixels can be judged, is the premise of all that: `measure_wall` takes it from
// the scene's own data, one case holds it with no device, and the case that draws requires it
// first.
//
// The rest needs no device: the point from a depth and a view alone, in every layout and with the
// sub-pixel offset in it, and the files on disk, with every file a capture wrote before these two
// held to the same bytes when they are asked for beside it.
#include "test_device.h"

#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/gfx/device.h>
#include <foundation/io/vfs.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/view_set.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <string>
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

std::string n(u64 v) { return std::to_string(v); }

// A unit cube as a GLB: 24 vertices with normals and UVs, twelve triangles, one plain material
// (world_translation_tests.cpp's).
bool write_cube_glb(const std::string& path) {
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
  const u64 normal_offset = bin.size();
  for (u32 f = 0; f < 6; ++f) {
    for (u32 c = 0; c < 4; ++c) {
      put_f32(bin, normals[f].x);
      put_f32(bin, normals[f].y);
      put_f32(bin, normals[f].z);
    }
  }
  const u64 uv_offset = bin.size();
  for (u32 f = 0; f < 6; ++f) {
    const f32 uvs[8] = {0, 0, 1, 0, 1, 1, 0, 1};
    for (const f32 v : uvs)
      put_f32(bin, v);
  }
  const u64 index_offset = bin.size();
  for (u32 f = 0; f < 6; ++f) {
    const u32 base = f * 4;
    const u32 tris[6] = {base, base + 1, base + 2, base, base + 2, base + 3};
    for (const u32 i : tris) {
      bin.push_back(static_cast<u8>(i & 0xffu));
      bin.push_back(static_cast<u8>(i >> 8));
    }
  }
  const u64 index_bytes = bin.size() - index_offset;
  while (bin.size() % 4 != 0)
    bin.push_back(0);
  std::string json =
      "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],"
      "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"NORMAL\":1,"
      "\"TEXCOORD_0\":2},\"indices\":3,\"material\":0}]}],"
      "\"materials\":[{\"pbrMetallicRoughness\":{\"baseColorFactor\":[0.8,0.5,0.2,1],"
      "\"metallicFactor\":0,\"roughnessFactor\":0.6}}],"
      "\"accessors\":["
      "{\"bufferView\":0,\"componentType\":5126,\"count\":24,\"type\":\"VEC3\","
      "\"min\":[-0.5,-0.5,-0.5],\"max\":[0.5,0.5,0.5]},"
      "{\"bufferView\":1,\"componentType\":5126,\"count\":24,\"type\":\"VEC3\"},"
      "{\"bufferView\":2,\"componentType\":5126,\"count\":24,\"type\":\"VEC2\"},"
      "{\"bufferView\":3,\"componentType\":5123,\"count\":36,\"type\":\"SCALAR\"}],"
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
  put_u32(glb, 0x46546c67u);
  put_u32(glb, 2u);
  put_u32(glb, static_cast<u32>(12 + 8 + json.size() + 8 + bin.size()));
  put_u32(glb, static_cast<u32>(json.size()));
  put_u32(glb, 0x4e4f534au);
  glb.insert(glb.end(), json.begin(), json.end());
  put_u32(glb, static_cast<u32>(bin.size()));
  put_u32(glb, 0x004e4942u);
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

std::string bytes_of(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  REQUIRE_MESSAGE(in.is_open(), path);
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

DVec3 crossed(DVec3 a, DVec3 b) {
  return DVec3{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

DVec3 unit(DVec3 v) { return v / length(v); }

// The reference's own pixel ray, in f64 from the camera alone: a point `t` along it is `t` metres
// along the view's axis, because the axis' part of it is one.
struct PixelRays {
  DVec3 axis;
  DVec3 right;  // scaled by the frustum's half width at one metre
  DVec3 up;     // and its half height
  u32 width = 0;
  u32 height = 0;

  PixelRays(const Camera& camera, u32 w, u32 h) : width(w), height(h) {
    axis = unit(camera.target - camera.position);
    const DVec3 side = unit(crossed(axis, DVec3{0.0, 1.0, 0.0}));
    const f64 half = std::tan(static_cast<f64>(camera.fov_y) * 0.5);
    right = side * (half * static_cast<f64>(w) / static_cast<f64>(h));
    up = crossed(side, axis) * half;
  }
  DVec3 at(u32 x, u32 y) const {
    const f64 ndc_x = (static_cast<f64>(x) + 0.5) / static_cast<f64>(width) * 2.0 - 1.0;
    const f64 ndc_y = 1.0 - (static_cast<f64>(y) + 0.5) / static_cast<f64>(height) * 2.0;
    return axis + right * ndc_x + up * ndc_y;
  }
};

// The wall: eight bricks by four, each 1 m by 1 m by 0.5 m, its near face the plane z = -2.75 and
// its extent x -3.5 to 4.5, y -1 to 3, all from the scene's origin.
constexpr u32 k_bricks_x = 8;
constexpr u32 k_bricks_y = 4;
constexpr u32 k_bricks = k_bricks_x * k_bricks_y;
constexpr DVec3 k_brick_half{0.5, 0.5, 0.25};

DVec3 brick_centre(u32 brick) {
  return DVec3{-3.0 + static_cast<f64>(brick % k_bricks_x),
               -0.5 + static_cast<f64>(brick / k_bricks_x), -3.0};
}

SceneDesc wall_at(const std::string& mesh, const std::string& ddc, WorldPos at) {
  SceneDesc desc;
  desc.meshes.push_back(mesh);
  desc.ddc = ddc;
  for (u32 b = 0; b < k_bricks; ++b) {
    SceneInstance brick;
    brick.origin = at;
    brick.transform.position = narrow(brick_centre(b));
    brick.transform.scale = Vec3{1.0f, 1.0f, 0.5f};
    desc.instances.push_back(brick);
  }
  return desc;
}

constexpr u32 k_missed = ~u32{0};

// What the reference's ray meets first: which face of which brick, and how far along the axis.
struct Met {
  u32 face = k_missed;  // brick * 6 + axis * 2 + (the high side)
  f64 distance = std::numeric_limits<f64>::infinity();
};

Met nearest_face(DVec3 eye, DVec3 ray) {
  const f64 from[3] = {eye.x, eye.y, eye.z};
  const f64 along[3] = {ray.x, ray.y, ray.z};
  const f64 half[3] = {k_brick_half.x, k_brick_half.y, k_brick_half.z};
  Met met;
  for (u32 b = 0; b < k_bricks; ++b) {
    const DVec3 c = brick_centre(b);
    const f64 centre[3] = {c.x, c.y, c.z};
    f64 enter = 0.0;
    f64 leave = std::numeric_limits<f64>::infinity();
    u32 face = k_missed;
    for (u32 a = 0; a < 3; ++a) {
      const f64 low = (centre[a] - half[a] - from[a]) / along[a];
      const f64 high = (centre[a] + half[a] - from[a]) / along[a];
      const f64 first = std::min(low, high);
      if (first > enter) {
        enter = first;
        face = b * 6 + a * 2 + (high < low ? 1u : 0u);
      }
      leave = std::min(leave, std::max(low, high));
    }
    if (face == k_missed || enter > leave || enter >= met.distance) continue;
    met.face = face;
    met.distance = enter;
  }
  return met;
}

struct Rig {
  SceneData data;
  ResolvedSettings resolved;
  GpuScene scene;
  SceneRenderer renderer;
  std::string error;

  bool build(const gfx::Device& device, const SceneDesc& desc, const RenderSettings& settings,
             u32 width, u32 height) {
    if (!load_scene(desc, data, error)) return false;
    resolve_settings(settings, device.features(), &data, resolved);
    const RenderAvailability availability = check_availability(resolved, device.features());
    if (availability != RenderAvailability::Ok) {
      error = unavailable_reason(availability, device);
      return false;
    }
    if (!scene.create(device, data, resolved, &error)) return false;
    SceneRenderer::Desc rd;
    rd.width = width;
    rd.height = height;
    return renderer.create(device, scene, resolved, rd, &error);
  }
};

constexpr u32 k_width = 320;
constexpr u32 k_height = 180;

// The scene's origin: whole cells, 419 km out, where a float32 holds a position to 3 cm.
constexpr WorldPos k_far_origin{6548.0 * k_world_cell_m, 0.0, -6548.0 * k_world_cell_m};
constexpr DVec3 k_eye_in_scene{-7.0, 1.75, 4.0};

Camera wall_camera() {
  Camera camera;
  camera.position = k_far_origin + k_eye_in_scene;
  camera.target = k_far_origin + DVec3{0.5, 1.0, -3.0};
  camera.znear = 0.05f;
  return camera;
}

struct Path {
  const char* name;
  RasterMode raster;
  bool capacity;  // the vertex path without geometryShader: the capacity draw
};

const Path k_paths[] = {
    {"mesh", RasterMode::Hardware, false},           {"software", RasterMode::Software, false},
    {"vertex indexed", RasterMode::Vertex, false},   {"vertex capacity", RasterMode::Vertex, true},
    {"ray visibility", RasterMode::RayTrace, false},
};

gfx::DeviceOptions options_for(const Path& path) {
  gfx::DeviceOptions options = renderer_test::device_options();
  if (path.capacity) {
    options.overrides.absent.push_back("VK_EXT_mesh_shader");
    options.overrides.absent.push_back("geometryShader");
  }
  return options;
}

bool same_bits(const Vector<f32>& a, const Vector<f32>& b) {
  return a.size() == b.size() &&
         (a.empty() || std::memcmp(a.data(), b.data(), a.size() * sizeof(f32)) == 0);
}

template <typename T>
bool same_words(const Vector<T>& a, const Vector<T>& b) {
  return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin());
}

// The tolerance of a metre and of each coordinate, and the pixels a path must have been held to:
// the reference finds about 5,800 whose neighbours are all on the same face.
constexpr f64 k_tolerance_m = 0.002;
constexpr u32 k_min_compared = 2500;

// The truth, a pixel each: what the reference's ray through its centre meets first.
std::vector<Met> wall_truth(const PixelRays& rays) {
  std::vector<Met> truth(usize{rays.width} * rays.height);
  for (u32 y = 0; y < rays.height; ++y) {
    for (u32 x = 0; x < rays.width; ++x)
      truth[usize{y} * rays.width + x] = nearest_face(k_eye_in_scene, rays.at(x, y));
  }
  return truth;
}

// Off the edges only: where a pixel and its eight neighbours meet one face (or all of them none), a
// corner snapped by a part of a pixel cannot have put another one under it.
bool one_face_around(const std::vector<Met>& truth, u32 x, u32 y) {
  if (x == 0 || y == 0 || x + 1 == k_width || y + 1 == k_height) return false;
  const u32 face = truth[usize{y} * k_width + x].face;
  for (u32 ny = y - 1; ny <= y + 1; ++ny) {
    for (u32 nx = x - 1; nx <= x + 1; ++nx) {
      if (truth[usize{ny} * k_width + nx].face != face) return false;
    }
  }
  return true;
}

// **The wall's premise**: where its known faces stand from the camera, from the scene's own data
// and with no device. The pixels counted are the ones a drawn frame is judged at.
struct WallPremise {
  bool placed = false;  // the scene's instances are the reference's bricks, seen from its eye
  u32 front = 0;        // judged pixels on the near face, the plane z = -2.75
  u32 side = 0;         // on the end towards the camera, the plane x = -3.5
  u32 elsewhere = 0;    // whose point is on neither: the reference is not of this wall
  u32 empty = 0;        // judged pixels that look past the wall
  f64 nearest_m = std::numeric_limits<f64>::infinity();  // along the view's axis
  f64 farthest_m = 0.0;
};

WallPremise measure_wall(const SceneDesc& desc, const Camera& camera, const PixelRays& rays,
                         const std::vector<Met>& truth) {
  WallPremise wall;
  wall.placed = camera.position - k_far_origin == k_eye_in_scene && desc.meshes.size() == 1 &&
                desc.instances.size() == k_bricks;
  for (u32 b = 0; wall.placed && b < k_bricks; ++b) {
    const SceneInstance& brick = desc.instances[b];
    // The mesh is a unit cube, so half the scale is half the brick.
    wall.placed = brick.mesh == 0 && brick.origin == k_far_origin &&
                  DVec3{brick.transform.position} == brick_centre(b) &&
                  brick.transform.rotation == Quat::identity() &&
                  DVec3{brick.transform.scale} * 0.5 == k_brick_half;
  }
  constexpr f64 k_on = 1.0e-9;  // metres: f64's own rounding over a dozen of them
  for (u32 y = 0; y < k_height; ++y) {
    for (u32 x = 0; x < k_width; ++x) {
      if (!one_face_around(truth, x, y)) continue;
      const Met& met = truth[usize{y} * k_width + x];
      if (met.face == k_missed) {
        ++wall.empty;
        continue;
      }
      const DVec3 p = k_eye_in_scene + rays.at(x, y) * met.distance;
      const bool in_height = p.y >= -1.0 - k_on && p.y <= 3.0 + k_on;
      const bool in_width = p.x >= -3.5 - k_on && p.x <= 4.5 + k_on;
      const bool in_depth = p.z >= -3.25 - k_on && p.z <= -2.75 + k_on;
      if (in_height && in_width && std::abs(p.z + 2.75) <= k_on) {
        ++wall.front;
      } else if (in_height && in_depth && std::abs(p.x + 3.5) <= k_on) {
        ++wall.side;
      } else {
        ++wall.elsewhere;
      }
      wall.nearest_m = std::min(wall.nearest_m, met.distance);
      wall.farthest_m = std::max(wall.farthest_m, met.distance);
    }
  }
  return wall;
}

// What the case that draws rests on. The distances are the ones the tolerance is argued from: a
// wall moved further off would be judged by a bound that was never meant for it.
bool wall_premise_holds(const WallPremise& wall) {
  return wall.placed && wall.elsewhere == 0 && wall.front > 0 && wall.side > 0 &&
         wall.front + wall.side >= k_min_compared && wall.empty > 0 && wall.nearest_m > 7.0 &&
         wall.farthest_m < 13.0;
}

std::string wall_text(const WallPremise& wall) {
  return std::string("the wall's premise: ") + (wall.placed ? "placed" : "NOT placed") + ", " +
         n(wall.front) + " judged pixels on the near face, " + n(wall.side) + " on the end, " +
         n(wall.elsewhere) + " elsewhere, " + n(wall.empty) + " empty, " +
         std::to_string(wall.nearest_m) + " m to " + std::to_string(wall.farthest_m) + " m";
}

}  // namespace

TEST_CASE("measured capture: a depth and its view give the point back, in every layout") {
  struct Layout {
    const char* name;
    ViewSetDesc desc;
    f32 offset_x;
    f32 offset_y;
  };
  ViewSetDesc single;
  ViewSetDesc surround;
  surround.layout = ViewLayout::Surround3;
  surround.surround.side_yaw = 0.5235988f;  // 30 degrees
  ViewSetDesc panini;
  panini.layout = ViewLayout::Panini;
  const Layout layouts[] = {{"single", single, 0.0f, 0.0f},
                            {"single, off the centre", single, 0.3125f, -0.4375f},
                            {"surround", surround, 0.0f, 0.0f},
                            {"surround, off the centre", surround, -0.25f, 0.375f},
                            {"panini", panini, 0.0f, 0.0f}};
  Camera camera;
  camera.position = WorldPos{1.0e7 + 0.125, 1.75, -1.0e7 + 0.0009765625};
  camera.target = camera.position + DVec3{3.0, -0.75, -5.0};
  camera.znear = 0.05f;
  const f64 distances[] = {0.0625, 1.0, 13.0, 300.0, 5000.0};
  for (const Layout& layout : layouts) {
    CAPTURE(layout.name);
    ViewSet views;
    std::string error;
    REQUIRE_MESSAGE(views.build(layout.desc, 960, 360, &error), error);
    views.update(camera, layout.offset_x, layout.offset_y);
    // The eye is the camera's, to the bit of its f64, 10,000 km out.
    CHECK(views.eye() == camera.position);
    f64 worst_pixel = 0.0;
    f64 worst_metres = 0.0;  // as a part of the distance
    for (u32 v = 0; v < views.size(); ++v) {
      const View& view = views[v];
      const f64 znear = static_cast<f64>(view.view_proj.at(2, 3));
      CHECK(znear == doctest::Approx(0.05).epsilon(1e-6));
      for (const f64 distance : distances) {
        const f32 depth = static_cast<f32>(znear / distance);
        for (u32 gy = 0; gy < 5; ++gy) {
          for (u32 gx = 0; gx < 5; ++gx) {
            const u32 x = gx * (view.source_width - 1) / 4;
            const u32 y = gy * (view.source_height - 1) / 4;
            const SeenPoint seen = seen_point(view, x, y, depth);
            const DVec3 p{seen.from_eye};
            const auto row = [&](usize r) {
              return static_cast<f64>(view.view_proj.at(r, 0)) * p.x +
                     static_cast<f64>(view.view_proj.at(r, 1)) * p.y +
                     static_cast<f64>(view.view_proj.at(r, 2)) * p.z +
                     static_cast<f64>(view.view_proj.at(r, 3));
            };
            // Projected by the matrix the frame is drawn with, it is on that pixel's centre at
            // that distance.
            const f64 w = row(3);
            const f64 px = (row(0) / w + 1.0) * 0.5 * static_cast<f64>(view.source_width);
            const f64 py = (1.0 - row(1) / w) * 0.5 * static_cast<f64>(view.source_height);
            worst_pixel = std::max(worst_pixel, std::abs(px - (static_cast<f64>(x) + 0.5)));
            worst_pixel = std::max(worst_pixel, std::abs(py - (static_cast<f64>(y) + 0.5)));
            worst_metres = std::max(worst_metres, std::abs(w - distance) / distance);
            worst_metres = std::max(worst_metres,
                                    std::abs(static_cast<f64>(seen.depth_m) - distance) / distance);
          }
        }
      }
    }
    CHECK(worst_pixel < 0.01);
    CHECK(worst_metres < 1.0e-5);
  }
}

TEST_CASE("measured capture: a point is where the camera's own geometry puts it") {
  // The same function against a basis that is not the view set's: the eye, the target and the
  // field of view, in f64.
  constexpr u32 k_w = 640;
  constexpr u32 k_h = 360;
  const Camera camera = wall_camera();
  ViewSet views;
  std::string error;
  REQUIRE_MESSAGE(views.build(ViewSetDesc{}, k_w, k_h, &error), error);
  views.update(camera);
  REQUIRE(views.size() == 1);
  const PixelRays rays(camera, k_w, k_h);
  f64 worst = 0.0;  // as a part of the distance
  for (const f64 distance : {0.5, 13.0, 300.0}) {
    const f32 depth = static_cast<f32>(static_cast<f64>(camera.znear) / distance);
    for (u32 y = 0; y < k_h; y += 7) {
      for (u32 x = 0; x < k_w; x += 11) {
        const SeenPoint seen = seen_point(views[0], x, y, depth);
        const DVec3 off = DVec3{seen.from_eye} - rays.at(x, y) * distance;
        worst = std::max(worst, length(off) / distance);
      }
    }
  }
  CHECK(worst < 1.0e-5);
}

TEST_CASE("measured capture: two files a channel, and every other file the bytes it was") {
  const test::TempDir plain_dir("engine_measured_capture_plain");
  const test::TempDir dir("engine_measured_capture");
  CapturedFrame frame;
  frame.width = 2;
  frame.height = 1;
  frame.color = {1, 2, 3, 255, 4, 5, 6, 255};
  frame.normals = {128, 128, 255, 0, 0, 0};
  frame.ids = {0, 1, 2, k_no_id, k_no_id, k_no_id};
  frame.depth = {0.5f, 0.0f};
  frame.depth_min = 0.25f;
  frame.depth_max = 0.75f;
  frame.covered = 1;
  frame.motion = {0.5f, -0.5f, 0.0f, 0.0f};
  frame.light = {0.1f, 0.2f, 0.3f, 0.0f, 0.0f, 0.0f};
  frame.codes.bits = 8;
  frame.codes.counts.resize(3u << 8);
  frame.eye = WorldPos{10000000.125, -2.5, 4.0009765625};
  CapturedFrame measured = frame;
  measured.depth_m = {12.345678f, k_no_surface_m};
  measured.position_from_eye = {-0.1f,          2.5f,           -12.345678f,
                                k_no_surface_m, k_no_surface_m, k_no_surface_m};

  CaptureFiles plain_files;
  CaptureFiles files;
  std::string error;
  REQUIRE_MESSAGE(write_capture(plain_dir.path(), "shot", frame, plain_files, error), error);
  REQUIRE_MESSAGE(write_capture(dir.path(), "shot", measured, files, error), error);
  CHECK(plain_files.depth_m.empty());
  CHECK(plain_files.depth_m_header.empty());
  CHECK(plain_files.position_from_eye.empty());
  CHECK(plain_files.position_from_eye_header.empty());

  // A frame that was not asked for them names and writes the files it always did, and the same
  // files are the same bytes beside the four new ones.
  const Vector<std::string> plain_names = capture_file_names(frame, "shot");
  const Vector<std::string> names = capture_file_names(measured, "shot");
  REQUIRE(names.size() == plain_names.size() + 4);
  for (u32 i = 0; i < plain_names.size(); ++i) {
    INFO(plain_names[i]);
    CHECK(names[i] == plain_names[i]);
    const bool same = bytes_of(plain_dir.file(plain_names[i])) == bytes_of(dir.file(names[i]));
    CHECK(same);
  }
  Vector<io::DirEntry> entries;
  REQUIRE(io::list_directory(dir.path(), entries) == io::Status::Ok);
  REQUIRE(entries.size() == names.size());
  for (const std::string& name : names) {
    INFO(name);
    bool found = false;
    for (const io::DirEntry& e : entries)
      found = found || e.name == name;
    CHECK(found);
  }

  // The numbers come back to the bit, the infinities among them.
  const std::string metres = bytes_of(files.depth_m);
  REQUIRE(metres.size() == measured.depth_m.size() * sizeof(f32));
  CHECK(std::memcmp(metres.data(), measured.depth_m.data(), metres.size()) == 0);
  const std::string points = bytes_of(files.position_from_eye);
  REQUIRE(points.size() == measured.position_from_eye.size() * sizeof(f32));
  CHECK(std::memcmp(points.data(), measured.position_from_eye.data(), points.size()) == 0);
  // And the headers say how to read them, the eye to the last bit of its f64.
  const std::string depth_header = bytes_of(files.depth_m_header);
  CHECK(depth_header ==
        "{\"format\":\"engine.renderer.depth_m.v1\",\"file\":\"shot.depth_m.bin\",\"width\":2,"
        "\"height\":1,\"type\":\"f32\",\"byte_order\":\"little\",\"words_per_pixel\":1,"
        "\"channels\":[\"depth_m\"],\"order\":\"row_major_top_first\",\"unit\":\"m\","
        "\"measure\":\"along the view's axis\",\"empty\":\"+infinity\",\"covered\":1,"
        "\"eye\":[10000000.125,-2.5,4.0009765625]}\n");
  const std::string point_header = bytes_of(files.position_from_eye_header);
  CHECK(point_header == position_from_eye_header(measured, "shot.position_from_eye.bin"));
  CHECK(point_header.find("\"words_per_pixel\":3,\"channels\":[\"x\",\"y\",\"z\"]") !=
        std::string::npos);
  CHECK(point_header.find("\"eye\":[10000000.125,-2.5,4.0009765625]") != std::string::npos);
}

TEST_CASE("measured capture: the wall's known faces stand where the camera can judge them") {
  // No device and no file: the premise of the case below, from the scene it draws.
  const Camera camera = wall_camera();
  const PixelRays rays(camera, k_width, k_height);
  const WallPremise wall =
      measure_wall(wall_at("cube.glb", "ddc", k_far_origin), camera, rays, wall_truth(rays));
  MESSAGE(wall_text(wall));
  CHECK(wall.placed);
  CHECK(wall.elsewhere == 0);
  CHECK(wall.front > 0);
  CHECK(wall.side > 0);
  CHECK(wall.front + wall.side >= k_min_compared);
  CHECK(wall.empty > 0);
  CHECK(wall.nearest_m > 7.0);
  CHECK(wall.farthest_m < 13.0);
  CHECK(wall_premise_holds(wall));
  // And it is the scene that is measured: a brick a millimetre out of its place is not this wall.
  SceneDesc moved = wall_at("cube.glb", "ddc", k_far_origin);
  moved.instances[k_bricks - 1].transform.position.z += 0.001f;
  CHECK_FALSE(wall_premise_holds(measure_wall(moved, camera, rays, wall_truth(rays))));
}

TEST_CASE("measured capture: a wall of known faces is where every rasterizer says it is") {
  {
    gfx::Device probe;
    std::string why;
    if (!probe.create(renderer_test::device_options(), &why)) {
      MESSAGE("renderer unavailable here: " << why);
      return;
    }
    if (!probe.features().buffer_int64_atomics) {
      MESSAGE("no 64-bit buffer atomics here");
      probe.destroy();
      return;
    }
    probe.destroy();
  }
  const test::TempDir tmp("engine_measured_capture_wall");
  const std::filesystem::path dir = tmp.native();
  const std::string mesh = slashes(dir / "cube.glb");
  const std::string ddc = slashes(dir / "ddc");
  const Camera camera = wall_camera();

  // The truth, once: the same for every path. And the premise before anything is judged by it.
  const PixelRays rays(camera, k_width, k_height);
  const std::vector<Met> truth = wall_truth(rays);
  const WallPremise wall = measure_wall(wall_at(mesh, ddc, k_far_origin), camera, rays, truth);
  REQUIRE_MESSAGE(wall_premise_holds(wall), wall_text(wall));
  REQUIRE(write_cube_glb(mesh));

  for (const Path& path : k_paths) {
    const std::string path_name = path.name;  // doctest prints a `const char*` as its address
    CAPTURE(path_name);
    gfx::Device device;
    std::string why;
    if (!device.create(options_for(path), &why)) {
      MESSAGE(std::string(path.name) << ": not drawn here: " << why);
      continue;
    }
    RenderSettings settings;
    settings.raster = path.raster;
    settings.shadows = ShadowMode::Off;
    CaptureChannels before;
    before.ids = true;
    before.depth = true;
    CaptureChannels asked = before;
    asked.depth_m = true;
    asked.position_from_eye = true;
    FrameDesc frame;
    frame.camera = camera;
    CapturedFrame plain;
    CapturedFrame shot;
    // A renderer each, so both pictures are a renderer's first frame.
    bool drawn = false;
    {
      Rig rig;
      drawn = rig.build(device, wall_at(mesh, ddc, k_far_origin), settings, k_width, k_height);
      if (!drawn) {
        MESSAGE(std::string(path.name) << ": not drawn here: " << rig.error);
      } else {
        REQUIRE_MESSAGE(rig.renderer.capture(frame, before, plain, &why), why);
      }
    }
    if (drawn) {
      Rig rig;
      REQUIRE_MESSAGE(
          rig.build(device, wall_at(mesh, ddc, k_far_origin), settings, k_width, k_height),
          rig.error);
      REQUIRE_MESSAGE(rig.renderer.capture(frame, asked, shot, &why), why);
      // The frame just drawn, read again without a draw, is the same numbers.
      CaptureChannels only;
      only.color = false;
      only.depth_m = true;
      only.position_from_eye = true;
      CapturedFrame again;
      REQUIRE_MESSAGE(rig.renderer.read_last_frame(only, again, &why), why);
      CHECK(again.eye == camera.position);
      CHECK(same_bits(again.depth_m, shot.depth_m));
      CHECK(same_bits(again.position_from_eye, shot.position_from_eye));
      // Through another camera's views the word would be metres of nothing: refused by name, and
      // the ids, which no view decides, still read.
      Camera other = camera;
      other.position += DVec3{0.0, 5.0, 0.0};
      rig.renderer.update_views(other);
      why.clear();
      CHECK_FALSE(rig.renderer.read_last_frame(only, again, &why));
      CHECK(why.find("views") != std::string::npos);
      CaptureChannels ids;
      ids.color = false;
      ids.ids = true;
      REQUIRE_MESSAGE(rig.renderer.read_last_frame(ids, again, &why), why);
      CHECK(same_words(again.ids, shot.ids));
      CHECK(again.eye == camera.position);  // the frame's, not the camera the views moved to
    }
    device.destroy();
    if (!drawn) continue;

    // What a capture gave before is what it gives with the two beside it.
    CHECK(plain.depth_m.empty());
    CHECK(plain.position_from_eye.empty());
    CHECK(same_words(plain.color, shot.color));
    CHECK(same_words(plain.ids, shot.ids));
    CHECK(same_bits(plain.depth, shot.depth));
    CHECK(plain.covered == shot.covered);
    CHECK(plain.depth_min == shot.depth_min);
    CHECK(plain.depth_max == shot.depth_max);
    CHECK(plain.eye == camera.position);
    CHECK(shot.eye == camera.position);

    REQUIRE(shot.depth_m.size() == k_width * k_height);
    REQUIRE(shot.position_from_eye.size() == k_width * k_height * 3);
    REQUIRE(shot.ids.size() == k_width * k_height * k_id_words);
    u32 compared = 0;
    u32 empty_compared = 0;
    u32 disagree = 0;    // a pixel covered by one channel's word and not by another's
    u32 wrong_side = 0;  // covered where the reference meets nothing, or the other way
    f64 worst_depth = 0.0;
    f64 worst_point = 0.0;
    for (u32 y = 0; y < k_height; ++y) {
      for (u32 x = 0; x < k_width; ++x) {
        const u32 p = y * k_width + x;
        const bool covered = shot.ids[p * k_id_words] != k_no_id;
        bool words = std::isfinite(shot.depth_m[p]) == covered;
        for (u32 a = 0; a < 3; ++a)
          words = words && std::isfinite(shot.position_from_eye[p * 3 + a]) == covered;
        if (!covered) words = words && shot.depth_m[p] > 0.0f;  // the infinity is the far one
        disagree += words ? 0u : 1u;
        if (!one_face_around(truth, x, y)) continue;
        const Met& met = truth[p];
        if (covered != (met.face != k_missed)) {
          ++wrong_side;
          continue;
        }
        if (!covered) {
          ++empty_compared;
          continue;
        }
        ++compared;
        const f32* const said = shot.position_from_eye.data() + usize{p} * 3;
        const DVec3 off = DVec3{Vec3{said[0], said[1], said[2]}} - rays.at(x, y) * met.distance;
        worst_depth =
            std::max(worst_depth, std::abs(static_cast<f64>(shot.depth_m[p]) - met.distance));
        worst_point = std::max(worst_point, std::max(std::abs(off.x), std::abs(off.y)));
        worst_point = std::max(worst_point, std::abs(off.z));
      }
    }
    MESSAGE(std::string(path.name)
            << ": " << compared << " pixels against the wall, worst depth " << worst_depth * 1000.0
            << " mm, worst coordinate " << worst_point * 1000.0 << " mm; " << empty_compared
            << " empty pixels");
    CHECK(disagree == 0);
    CHECK(wrong_side == 0);
    CHECK(compared >= k_min_compared);
    CHECK(empty_compared > 0);
    CHECK(worst_depth <= k_tolerance_m);
    CHECK(worst_point <= k_tolerance_m);
  }
}

TEST_CASE("measured capture: the direct raster path refuses the two by name") {
  // Where the direct path is drawn at all: a device without mesh shaders draws the vertex path in
  // its place, and there the two are answered (below).
  gfx::Device device;
  std::string why;
  if (!device.create(renderer_test::device_options(), &why)) {
    MESSAGE("renderer unavailable here: " << why);
    return;
  }
  const test::TempDir tmp("engine_measured_capture_direct");
  const std::filesystem::path dir = tmp.native();
  const std::string mesh = slashes(dir / "cube.glb");
  REQUIRE(write_cube_glb(mesh));
  {
    RenderSettings settings;
    settings.raster = RasterMode::Direct;
    settings.shadows = ShadowMode::Off;
    Rig rig;
    if (!rig.build(device, wall_at(mesh, slashes(dir / "ddc"), k_far_origin), settings, k_width,
                   k_height)) {
      MESSAGE("the direct path is not drawn here: " << rig.error);
    } else if (!rig.renderer.settings().direct) {
      // `Direct` is mesh shaders straight to colour. A device without them resolves the request to
      // the baseline tier's vertex path (`resolve_settings`, settings.cpp; held with no device by
      // `renderer: settings resolve the same way for every host`, renderer_tests.cpp), which writes
      // a visibility buffer, so there is nothing to refuse and both channels are answered
      // (docs/subsystems/renderer.md, "Capture channels, and the id encoding"). Only such a device
      // may come here.
      CHECK_FALSE(device.features().mesh_shader);
      CHECK(rig.renderer.settings().vertex_path);
      FrameDesc frame;
      frame.camera = wall_camera();
      CapturedFrame shot;
      CaptureChannels metres;
      metres.depth_m = true;
      REQUIRE_MESSAGE(rig.renderer.capture(frame, metres, shot, &why), why);
      CHECK(shot.depth_m.size() == k_width * k_height);
      CHECK(shot.position_from_eye.empty());
      CaptureChannels points;
      points.position_from_eye = true;
      REQUIRE_MESSAGE(rig.renderer.capture(frame, points, shot, &why), why);
      CHECK(shot.position_from_eye.size() == k_width * k_height * 3);
      CHECK(shot.depth_m.empty());
      metres.color = false;
      REQUIRE_MESSAGE(rig.renderer.read_last_frame(metres, shot, &why), why);
      CHECK(shot.depth_m.size() == k_width * k_height);
    } else {
      FrameDesc frame;
      frame.camera = wall_camera();
      CapturedFrame shot;
      CaptureChannels metres;
      metres.depth_m = true;
      CHECK_FALSE(rig.renderer.capture(frame, metres, shot, &why));
      CHECK(why.find("depth_m") != std::string::npos);
      CaptureChannels points;
      points.position_from_eye = true;
      CHECK_FALSE(rig.renderer.capture(frame, points, shot, &why));
      CHECK(why.find("position_from_eye") != std::string::npos);
      // A frame it did draw, read back without a draw (a replay's marker), is refused the same.
      CaptureChannels picture;
      REQUIRE_MESSAGE(rig.renderer.capture(frame, picture, shot, &why), why);
      CHECK(shot.depth_m.empty());
      metres.color = false;
      why.clear();
      CHECK_FALSE(rig.renderer.read_last_frame(metres, shot, &why));
      CHECK(why.find("visibility buffer") != std::string::npos);
    }
  }
  device.destroy();
}
