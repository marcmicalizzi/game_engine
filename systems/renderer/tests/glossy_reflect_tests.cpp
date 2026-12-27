// Glossy reflections between a mirror and a matte (roadmap R456; docs/subsystems/renderer.md, the
// section of that name; glossy_reflect.slang): the switch, and on a card the band over the
// glass street's honed panel, a row of spheres by roughness against the reference path tracer, and
// the band beside a lamp's picture (R459), whose records stand before its blocks in one buffer.
// The lobe's own arithmetic has its cases with no device in domain/gfx/tests/glossy_tests.cpp.
#include "test_device.h"

#include <domain/gfx/device.h>
#include <domain/gfx/glossy_reflect.h>
#include <domain/gfx/visibility_resolve.h>
#include <foundation/io/vfs.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/camera_path.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/reference.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/surface_reflect.h>
#include <systems/renderer/view_set.h>

#include "../src/resolve_classes.h"

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

using namespace engine;
using namespace engine::renderer;

namespace {

constexpr f64 k_morning_s = 10.0 * 3600.0;  // surface_reflect_tests.cpp's hour

// The glass street's meshes, in its order.
constexpr i32 k_glass = 0;
constexpr i32 k_honed = 1;  // roughness 0.15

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

// The tiers a reflection is counted on (surface_reflect_tests.cpp's two).
struct Tier {
  std::string name;
  RenderSettings settings;
};
Vector<Tier> tiers() {
  Vector<Tier> out;
  out.push_back(Tier{"default raster", RenderSettings{}});
  RenderSettings rt;
  rt.raster = RasterMode::RayTrace;
  rt.shadows = ShadowMode::RayTraced;
  out.push_back(Tier{"--raster rt --shadows rt", rt});
  return out;
}

struct Drawn {
  SceneDesc desc;
  SceneData data;
  ResolvedSettings resolved;
  GpuScene scene;
  SceneRenderer renderer;
  ReferenceRenderer reference;
  Camera camera;
  std::string error;

  bool build(const gfx::Device& device, const std::string& ddc, const RenderSettings& settings,
             const std::string& scene_file) {
    if (!read_scene_file(scene_file, desc, error)) return false;
    desc.ddc = ddc;
    if (!load_scene(desc, data, error)) return false;
    CameraPath camera_path;
    if (!read_camera_path(desc.camera_path, &desc.terrain, camera_path, error)) return false;
    camera = sample_camera_path(camera_path, 0.0);
    resolve_settings(settings, device.features(), &data, resolved);
    if (check_availability(resolved, device.features()) != RenderAvailability::Ok) {
      error = "unavailable";
      return false;
    }
    if (!scene.create(device, data, resolved, &error)) return false;
    SceneRenderer::Desc rd;
    rd.width = 480 * view_count_of(resolved.settings.views);
    rd.height = 270;
    rd.views.layout = resolved.settings.views;
    rd.views.surround.side_yaw = resolved.settings.side_yaw;
    rd.accumulation_budget = renderer_test::unstated_budget();
    return renderer.create(device, scene, resolved, rd, &error);
  }

  i32 mesh_at(const CapturedFrame& shot, u32 p) const {
    const u32 instance = shot.ids[u64{p} * k_id_words];
    if (instance >= data.instances.size()) return -1;
    return static_cast<i32>(data.instances[instance].mesh);
  }

  bool shoot(CapturedFrame& shot) {
    FrameDesc frame;
    frame.camera = camera;
    frame.sky_time_s = k_morning_s;
    CaptureChannels channels;
    channels.ids = true;
    if (!renderer.render_offscreen(frame, &error)) return false;
    return renderer.capture(frame, channels, shot, &error);
  }
};

std::string street_file() {
  return test::data_path(ENGINE_SOURCE_DIR "/content/test-scenes/glass-street/scene.json",
                         "content/test-scenes/glass-street/scene.json");
}

bool same_colour(const u8* a, const u8* b) {
  return a[0] == b[0] && a[1] == b[1] && a[2] == b[2];
}

// ---- a row of spheres by roughness, written into the case's own directory --------------------

constexpr u32 k_spheres = 10;
// Through the mirror's end, the mirror's own fade's end from both sides, and the band's end.
constexpr f32 k_roughness[k_spheres] = {0.05f, 0.10f, 0.14f, 0.18f, 0.22f,
                                        0.26f, 0.30f, 0.34f, 0.38f, 0.45f};

void put_f32(std::string& out, f32 v) {
  char bytes[sizeof(v)];
  std::memcpy(bytes, &v, sizeof(v));
  out.append(bytes, sizeof(bytes));
}
void put_u32(std::string& out, u32 v) {
  char bytes[sizeof(v)];
  std::memcpy(bytes, &v, sizeof(v));
  out.append(bytes, sizeof(bytes));
}

std::string number(f64 v) {
  char text[48];
  std::snprintf(text, sizeof(text), "%.9g", v);
  return text;
}

// One mesh of one material: positions and normals interleaved by array, u32 indices, as a glTF in
// text beside its buffer.
struct Shape {
  std::string positions;
  std::string normals;
  std::string indices;
  u32 vertices = 0;
  u32 index_count = 0;
  f32 half = 0.0f;  // the bounds, a cube round the origin
};

Shape sphere_shape() {
  constexpr u32 k_segments = 96;
  constexpr u32 k_rings = 64;
  Shape s;
  s.half = 1.0f;
  for (u32 r = 0; r <= k_rings; ++r) {
    const f64 phi = 3.14159265358979 * static_cast<f64>(r) / k_rings;
    for (u32 k = 0; k <= k_segments; ++k) {
      const f64 theta = 2.0 * 3.14159265358979 * static_cast<f64>(k) / k_segments;
      const f32 p[3] = {static_cast<f32>(std::sin(phi) * std::cos(theta)),
                        static_cast<f32>(std::cos(phi)),
                        static_cast<f32>(std::sin(phi) * std::sin(theta))};
      for (const f32 v : p) {
        put_f32(s.positions, v);
        put_f32(s.normals, v);
      }
      ++s.vertices;
    }
  }
  for (u32 r = 0; r < k_rings; ++r) {
    for (u32 k = 0; k < k_segments; ++k) {
      const u32 a = r * (k_segments + 1) + k;
      const u32 b = a + k_segments + 1;
      // Counter-clockwise seen from outside; a pole's quad is one triangle.
      if (r > 0)
        for (const u32 i : {a, a + 1, b}) {
          put_u32(s.indices, i);
          ++s.index_count;
        }
      if (r + 1 < k_rings)
        for (const u32 i : {a + 1, b + 1, b}) {
          put_u32(s.indices, i);
          ++s.index_count;
        }
    }
  }
  return s;
}

bool write_shape(const std::string& dir, const std::string& name, const Shape& s, f32 roughness) {
  const std::string bin = s.positions + s.normals + s.indices;
  const std::string half = number(static_cast<f64>(s.half));
  const std::string count = std::to_string(s.vertices);
  std::string json =
      "{\"asset\": {\"version\": \"2.0\"}, \"scene\": 0, \"scenes\": [{\"nodes\": [0]}], "
      "\"nodes\": [{\"mesh\": 0}], \"meshes\": [{\"primitives\": [{\"attributes\": "
      "{\"POSITION\": 0, \"NORMAL\": 1}, \"indices\": 2, \"material\": 0}]}], "
      "\"materials\": [{\"name\": \"" +
      name +
      "\", \"pbrMetallicRoughness\": {\"baseColorFactor\": [0.75, 0.75, 0.75, 1], "
      "\"metallicFactor\": 1, \"roughnessFactor\": " +
      number(static_cast<f64>(roughness)) + "}}], \"buffers\": [{\"byteLength\": " +
      std::to_string(bin.size()) + ", \"uri\": \"" + name + ".bin\"}], \"bufferViews\": [" +
      "{\"buffer\": 0, \"byteOffset\": 0, \"byteLength\": " + std::to_string(s.positions.size()) +
      "}, {\"buffer\": 0, \"byteOffset\": " + std::to_string(s.positions.size()) +
      ", \"byteLength\": " + std::to_string(s.normals.size()) +
      "}, {\"buffer\": 0, \"byteOffset\": " +
      std::to_string(s.positions.size() + s.normals.size()) +
      ", \"byteLength\": " + std::to_string(s.indices.size()) +
      "}], \"accessors\": [{\"bufferView\": 0, \"componentType\": 5126, \"count\": " + count +
      ", \"type\": \"VEC3\", \"min\": [-" + half + ", -" + half + ", -" + half + "], \"max\": [" +
      half + ", " + half + ", " + half +
      "]}, {\"bufferView\": 1, \"componentType\": 5126, \"count\": " + count +
      ", \"type\": \"VEC3\"}, {\"bufferView\": 2, \"componentType\": 5125, \"count\": " +
      std::to_string(s.index_count) + ", \"type\": \"SCALAR\"}]}";
  return io::write_file(dir + "/" + name + ".bin", bin) == io::Status::Ok &&
         io::write_file(dir + "/" + name + ".gltf", json) == io::Status::Ok;
}

// The glass street's own meshes `parts` names, beside a scene that a case writes.
template <size_t N>
bool copy_street_parts(const std::string& dir, const char* const (&parts)[N], std::string& error) {
  for (const char* part : parts) {
    std::string bytes;
    const std::string from = test::data_path(
        std::string(ENGINE_SOURCE_DIR "/content/test-scenes/glass-street/") + part,
        std::string("content/test-scenes/glass-street/") + part);
    if (io::read_file(from, bytes) != io::Status::Ok ||
        io::write_file(dir + "/" + part, bytes) != io::Status::Ok) {
      error = std::string(part) + " could not be copied into " + dir;
      return false;
    }
  }
  return true;
}

// Ten metal spheres of a radius of 0.55 m in a row, 1.25 m apart, on the glass street's pavement
// under its sky, with its red box and its rough stone behind the eye for them to reflect. Returns
// the scene file, or "" with `error` set. Mesh k is sphere k.
std::string write_row(const std::string& dir, std::string& error) {
  if (io::make_directories(dir) != io::Status::Ok) {
    error = "no directory " + dir;
    return {};
  }
  const Shape shape = sphere_shape();
  std::string meshes;
  std::string instances;
  for (u32 k = 0; k < k_spheres; ++k) {
    const std::string name = "sphere" + std::to_string(k);
    if (!write_shape(dir, name, shape, k_roughness[k])) {
      error = name + " not written";
      return {};
    }
    meshes += "{\"name\": \"" + name + "\", \"path\": \"" + name + ".gltf\"}, ";
    const f64 x = (static_cast<f64>(k) - 0.5 * (k_spheres - 1)) * 1.25;
    instances += "{\"mesh\": " + std::to_string(k) + ", \"name\": \"" + name +
                 "\", \"translation\": [" + number(x) +
                 ", 0.55, 0], \"scale\": [0.55, 0.55, 0.55]}, ";
  }
  if (!copy_street_parts(dir, {"red.gltf", "rough.gltf", "pavement.gltf"}, error)) return {};
  const std::string scene =
      "{\"format\": \"engine.scene.v1\", \"name\": \"spheres-by-roughness\", "
      "\"camera_path\": \"camera-path.json\", "
      "\"sky\": {\"latitude_deg\": 43.65, \"day_of_year\": 140, \"turbidity\": 2.5}, "
      "\"meshes\": [" +
      meshes +
      "{\"name\": \"red\", \"path\": \"red.gltf\"}, {\"name\": \"rough\", \"path\": "
      "\"rough.gltf\"}, {\"name\": \"pavement\", \"path\": \"pavement.gltf\"}], "
      "\"instances\": [" +
      instances +
      "{\"mesh\": 10, \"name\": \"red wall\", \"translation\": [0, 2, 12], "
      "\"scale\": [16, 1, 0.5]}, "
      "{\"mesh\": 11, \"name\": \"grey posts\", \"translation\": [-3, 1.5, 8], "
      "\"scale\": [0.6, 3, 0.6]}, "
      "{\"mesh\": 11, \"name\": \"grey post\", \"translation\": [3, 1.5, 8], "
      "\"scale\": [0.6, 3, 0.6]}, "
      "{\"mesh\": 12, \"name\": \"ground\", \"translation\": [0, -0.1, 0], "
      "\"scale\": [60, 0.2, 60]}]}";
  const std::string path =
      "{\"format\": \"engine.camera-path.v1\", \"name\": \"held\", \"fps\": 60, "
      "\"interpolation\": \"Smooth\", \"keys\": ["
      "{\"time\": 0, \"fov_deg\": 45, \"position\": [0, 1.5, 11], \"target\": [0, 0.55, 0]}, "
      "{\"time\": 1, \"fov_deg\": 45, \"position\": [0, 1.5, 11], \"target\": [0, 0.55, 0]}]}";
  if (io::write_file(dir + "/scene.json", scene) != io::Status::Ok ||
      io::write_file(dir + "/camera-path.json", path) != io::Status::Ok) {
    error = "the scene could not be written";
    return {};
  }
  return dir + "/scene.json";
}

// One metal ball of roughness 0.15 on the street's pavement beside a lamp that points straight
// down, with no sky: the lamp's cone is a disc 2.5 m in radius on the ground, clear of the ball,
// and a red box stands outside the view for the ball to reflect. `pictured`: the lamp throws bars.
// Returns the scene file, or "" with `error` set.
constexpr i32 k_ball = 0;
constexpr i32 k_ground = 2;
std::string write_lamp_and_ball(const std::string& dir, bool pictured, std::string& error) {
  if (io::make_directories(dir) != io::Status::Ok) {
    error = "no directory " + dir;
    return {};
  }
  if (!write_shape(dir, "ball", sphere_shape(), 0.15f)) {
    error = "the ball was not written";
    return {};
  }
  if (!copy_street_parts(dir, {"red.gltf", "pavement.gltf"}, error)) return {};
  const std::string picture =
      pictured ? ", \"picture\": {\"pattern\": \"Bars\", \"period\": 0.25, \"open\": 0.5}" : "";
  const std::string scene =
      "{\"format\": \"engine.scene.v1\", \"name\": \"lamp-and-ball\", "
      "\"camera_path\": \"camera-path.json\", "
      "\"meshes\": [{\"name\": \"ball\", \"path\": \"ball.gltf\"}, "
      "{\"name\": \"red\", \"path\": \"red.gltf\"}, "
      "{\"name\": \"pavement\", \"path\": \"pavement.gltf\"}], "
      "\"instances\": ["
      "{\"mesh\": 0, \"name\": \"ball\", \"translation\": [3.5, 1.2, -1], "
      "\"scale\": [1.2, 1.2, 1.2]}, "
      "{\"mesh\": 1, \"name\": \"red box beside the view\", \"translation\": [6.5, 1.5, 4], "
      "\"scale\": [3, 3, 0.5]}, "
      "{\"mesh\": 2, \"name\": \"ground\", \"translation\": [0, -0.1, 0], "
      "\"scale\": [60, 0.2, 60]}], "
      "\"lamps\": [{\"name\": \"lamp\", \"position\": [-2.5, 3, 0], \"direction\": [0, -1, 0], "
      "\"intensity\": 5, \"reach_m\": 12, \"inner_cone_deg\": 38, \"outer_cone_deg\": 40" +
      picture + "}]}";
  const std::string path =
      "{\"format\": \"engine.camera-path.v1\", \"name\": \"held\", \"fps\": 60, "
      "\"interpolation\": \"Smooth\", \"keys\": ["
      "{\"time\": 0, \"fov_deg\": 45, \"position\": [0, 3, 9], \"target\": [0, 0.8, 0]}, "
      "{\"time\": 1, \"fov_deg\": 45, \"position\": [0, 3, 9], \"target\": [0, 0.8, 0]}]}";
  if (io::write_file(dir + "/scene.json", scene) != io::Status::Ok ||
      io::write_file(dir + "/camera-path.json", path) != io::Status::Ok) {
    error = "the scene could not be written";
    return {};
  }
  return dir + "/scene.json";
}

// Whether a specialization holds constant `id`.
bool holds(const gfx::Specialization& spec, u32 id) {
  for (u32 k = 0; k < spec.count; ++k)
    if (spec.ids[k] == id) return true;
  return false;
}

}  // namespace

// ---- with no device --------------------------------------------------------------------------

TEST_CASE("glossy reflect: off by default, and then nothing of it is marked or compiled") {
  CHECK(surface_glossy_mode() == gfx::k_glossy_off);
  CHECK_FALSE(surface_glossy_enabled());
  CHECK(surface_reflect_roughness_end() == gfx::k_reflect_roughness_end);
  // The resolve's pipelines are the ones they were: every combination of the scene's facts.
  for (u32 facts = 0; facts < 64; ++facts) {
    const auto made = [&] {
      return resolve_specialization((facts & 1u) != 0, (facts & 2u) != 0, (facts & 4u) != 0,
                                    (facts & 8u) != 0, (facts & 16u) != 0, (facts & 32u) != 0);
    };
    const gfx::Specialization off = made();
    CHECK_FALSE(holds(off, gfx::k_spec_scene_glossy));
    const ScopedTunable on("renderer.reflect.glossy", "1");
    const gfx::Specialization with = made();
    // On, the constant is there where the scene may reflect and nowhere else.
    CHECK(holds(with, gfx::k_spec_scene_glossy) == ((facts & 8u) != 0));
    CHECK(with.count == off.count + ((facts & 8u) != 0 ? 1u : 0u));
  }
}

TEST_CASE("glossy reflect: a load marks what may reflect by the band it draws") {
  const auto marked = [](f32 roughness, f32 least) {
    gfx::ResolveMaterial material{};
    material.albedo.w = roughness;
    gfx::set_may_reflect(material, least, surface_reflect_roughness_end());
    return gfx::material_reflects(material);
  };
  CHECK(marked(0.15f, 1.0f));
  CHECK_FALSE(marked(0.25f, 1.0f));
  CHECK_FALSE(marked(0.45f, 1.0f));
  {
    const ScopedTunable on("renderer.reflect.glossy", "1");
    CHECK(surface_reflect_roughness_end() == gfx::k_glossy_end);
    CHECK(marked(0.15f, 1.0f));
    CHECK(marked(0.25f, 1.0f));
    CHECK(marked(1.0f, 0.3f));  // by its map's least
    CHECK_FALSE(marked(0.45f, 1.0f));
  }
  CHECK_FALSE(marked(0.25f, 1.0f));
}

// ---- on a card -------------------------------------------------------------------------------

TEST_CASE("glossy reflect: on the glass street the band moves the honed panel alone") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const test::TempDir tmp("renderer_glossy_street");
  REQUIRE(tmp.ok());
  for (const Tier& tier : tiers()) {
    CAPTURE(tier.name);
    CapturedFrame shots[4];
    bool traced = false;
    bool here = true;
    for (const char* mode : {"0", "1", "2", "3"}) {
      const u32 at = static_cast<u32>(std::atoi(mode));
      CAPTURE(at);
      const ScopedTunable glossy("renderer.reflect.glossy", mode);
      Drawn view;
      if (!view.build(gpu.device, tmp.file("ddc"), tier.settings, street_file())) {
        REQUIRE_MESSAGE(view.error == "unavailable", view.error);
        here = false;
        break;
      }
      traced = view.resolved.shadows;
      REQUIRE_MESSAGE(view.shoot(shots[at]), view.error);
      CapturedFrame again;
      REQUIRE_MESSAGE(view.shoot(again), view.error);
      // Nothing accumulates, so only the forced sample moves with the frame's index, which `shoot`
      // holds: the same frame is the same bytes in every mode.
      CHECK(again.color == shots[at].color);
      if (at == 0) continue;
      u32 panes = 0;
      u32 honed = 0;
      u32 honed_moved = 0;
      u32 elsewhere = 0;
      for (u32 p = 0; p < shots[at].width * shots[at].height; ++p) {
        const i32 mesh = view.mesh_at(shots[at], p);
        const bool moved = !same_colour(&shots[at].color[u64{p} * 4], &shots[0].color[u64{p} * 4]);
        if (mesh == k_glass) ++panes;
        if (mesh == k_honed) {
          ++honed;
          if (moved) ++honed_moved;
        } else if (moved) {
          ++elsewhere;
        }
      }
      MESSAGE(tier.name << ", mode " << at << ": honed pixels " << honed << ", moved "
                        << honed_moved << ", elsewhere " << elsewhere);
      REQUIRE(honed > 0);
      REQUIRE(panes > 0);  // the mirror's own pixels are in the picture, so `elsewhere` holds them
      // The panes (0.06) are the mirror's own ray, the rough stone (0.45) is past the band, and the
      // rest is neither: none of them moves.
      CHECK(elsewhere == 0);
      if (traced) {
        CHECK(honed_moved > 0);
      } else {
        CHECK(honed_moved == 0);
      }
    }
    if (!here) {
      MESSAGE(tier.name << ": not on this device");
      continue;
    }
    if (!traced) {
      MESSAGE(tier.name << ": this device does not trace, and every mode is the ambient");
      continue;
    }
    // With no accumulation there is no history, so the switch on draws the lobe's middle.
    CHECK(shots[1].color == shots[3].color);
    CHECK_FALSE(shots[2].color == shots[3].color);
  }
}

TEST_CASE("glossy reflect: a row of spheres by roughness settles on the reference path tracer") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const test::TempDir tmp("renderer_glossy_row");
  REQUIRE(tmp.ok());
  std::string error;
  const std::string scene = write_row(tmp.file("row"), error);
  REQUIRE_MESSAGE(!scene.empty(), error);
  // The settled picture: the plain mean of a whole cycle, which is what a held view tends to.
  const ScopedTunable mean("renderer.reconstruction.accumulation", "mean");
  for (const Tier& tier : tiers()) {
    CAPTURE(tier.name);
    RenderSettings settings = tier.settings;
    settings.shadows = ShadowMode::RayTraced;
    struct Row {
      f64 code[k_spheres] = {};
    };
    CapturedFrame shots[2];
    ReferenceFrame truth;
    Row off_error;
    Row on_error;
    Row counted;
    bool here = true;
    for (const bool on : {false, true}) {
      const ScopedTunable glossy("renderer.reflect.glossy", on ? "1" : "0");
      Drawn view;
      if (!view.build(gpu.device, tmp.file("ddc"), settings, scene)) {
        REQUIRE_MESSAGE(view.error == "unavailable", view.error);
        here = false;
        break;
      }
      if (!view.resolved.shadows || !reference_available(view.resolved, gpu.device, &error)) {
        here = false;
        break;
      }
      REQUIRE_MESSAGE(view.shoot(shots[on ? 1 : 0]), view.error);
      if (!on) {
        // The reference draws the scene whatever the switch says: it samples this lobe already.
        REQUIRE_MESSAGE(
            view.reference.create(gpu.device, view.scene, view.renderer, {}, &error), error);
        ReferenceSettings rs;
        rs.spp = 1024;
        rs.batch = 32;
        rs.max_bounces = 2;
        rs.sky_time_s = k_morning_s;
        REQUIRE_MESSAGE(view.reference.render(view.camera, rs, truth, &error), error);
        REQUIRE(truth.width == shots[0].width);
      }
      const CapturedFrame& shot = shots[on ? 1 : 0];
      for (u32 p = 0; p < shot.width * shot.height; ++p) {
        const i32 mesh = view.mesh_at(shot, p);
        if (mesh < 0 || mesh >= static_cast<i32>(k_spheres)) continue;
        f64 apart = 0.0;
        for (u32 c = 0; c < 3; ++c)
          apart += std::fabs(static_cast<f64>(shot.color[u64{p} * 4 + c]) -
                             static_cast<f64>(truth.color[u64{p} * 4 + c])) /
                   3.0;
        (on ? on_error : off_error).code[mesh] += apart;
        if (on) counted.code[mesh] += 1.0;
      }
    }
    if (!here) {
      MESSAGE(tier.name << ": this device draws no traced reflection or no reference");
      continue;
    }
    for (u32 k = 0; k < k_spheres; ++k) {
      REQUIRE(counted.code[k] > 100.0);  // a sphere is a few hundred pixels at this size
      const f64 before = off_error.code[k] / counted.code[k];
      const f64 after = on_error.code[k] / counted.code[k];
      MESSAGE(tier.name << ", roughness " << k_roughness[k] << ": mean |difference| from the "
                        << "reference " << before << " codes off, " << after << " on");
      // Within the band and clear of its two ends, the traced lobe is nearer the reference than the
      // ambient is. How much nearer is the figure this case is run for; no bound is written before
      // a card has said it.
      if (k_roughness[k] > 0.15f && k_roughness[k] < 0.35f) CHECK(after < before);
    }
    // At or under the mirror's end, and past the band's, the switch changes no pixel's shading, so
    // the two pictures are as far from the reference: to a code, since the spheres stand in one
    // another's reflections and those do not trace on.
    CHECK(std::fabs(on_error.code[0] - off_error.code[0]) / counted.code[0] < 1.0);
    CHECK(std::fabs(on_error.code[9] - off_error.code[9]) / counted.code[9] < 1.0);
  }
}

TEST_CASE("glossy reflect: a frame with no history draws the middle and a held view the samples") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const test::TempDir tmp("renderer_glossy_history");
  REQUIRE(tmp.ok());
  const ScopedTunable on("renderer.reconstruction.accumulation", "on");
  for (const Tier& tier : tiers()) {
    CAPTURE(tier.name);
    // The first frame after a reset, in the switch's own mode and with the middle forced: the same
    // bytes. Then thirty-two frames of a held view, which are not, since the samples came in. Then
    // a debug view, which the accumulation does not draw, and the shaded frame after it, whose
    // history starts again: the same bytes once more.
    CapturedFrame first[2];
    CapturedFrame held[2];
    CapturedFrame after[2];
    bool here = true;
    for (const char* mode : {"1", "3"}) {
      const u32 at = mode[0] == '1' ? 0u : 1u;
      const ScopedTunable glossy("renderer.reflect.glossy", mode);
      Drawn view;
      if (!view.build(gpu.device, tmp.file("ddc"), tier.settings, street_file())) {
        REQUIRE_MESSAGE(view.error == "unavailable", view.error);
        here = false;
        break;
      }
      if (!view.resolved.shadows) {
        here = false;
        break;
      }
      FrameDesc frame;
      frame.camera = view.camera;
      frame.sky_time_s = k_morning_s;
      CaptureChannels channels;
      channels.ids = true;
      REQUIRE_MESSAGE(view.renderer.capture(frame, channels, first[at], &view.error), view.error);
      for (u32 k = 1; k <= 32; ++k) {
        frame.frame_index = k;
        REQUIRE_MESSAGE(view.renderer.render_offscreen(frame, &view.error), view.error);
      }
      frame.frame_index = 33;
      REQUIRE_MESSAGE(view.renderer.capture(frame, channels, held[at], &view.error), view.error);
      frame.frame_index = 34;
      frame.view_mode = static_cast<u32>(gfx::ResolveMode::Shadow);
      REQUIRE_MESSAGE(view.renderer.render_offscreen(frame, &view.error), view.error);
      frame.frame_index = 35;
      frame.view_mode = ~u32{0};
      REQUIRE_MESSAGE(view.renderer.capture(frame, channels, after[at], &view.error), view.error);
    }
    if (!here) {
      MESSAGE(tier.name << ": no traced reflection on this device");
      continue;
    }
    CHECK(first[0].color == first[1].color);
    CHECK_FALSE(held[0].color == held[1].color);
    CHECK(after[0].color == after[1].color);
  }
}

// A slot's resolve buffer holds the records of the lamps' pictures (R459) and, behind them, the
// band's block a view (`resolve_slot_bytes`, scene_renderer.cpp). With both in one frame the bars
// lie where the picture alone puts them and the ball shows what the band alone puts on it.
//
// **Three views, because one would hide the fault.** In bytes from the buffer's head: the views'
// blocks are 3 x 752 = 2,256, and everything else before the pictures 284,768, so the pictures'
// room is asked for from 287,024. A record starts a whole number of 64-byte steps from the lights,
// which are at 2,256: 4,450 steps on, so the lamp's record is [287,056, 287,120) and the blocks
// belong behind 256 of them, at [303,440, 303,536). Blocks written at the end before the pictures
// would be [287,024, 287,120): the second and the third cover the record whole, which then says a
// lit share of 0, and the lit bars go. With one view the one block is [285,520, 285,552) and the
// record starts at 285,552, so the same fault writes over nothing.
//
// So this holds that no block lies on the lamp's record, and that the blocks found their room: with
// none, a frame says so with a zero and the ball keeps its mirror's faded ray. It does not hold
// what a block says, since with nothing accumulating every word the band acts on is 0.
TEST_CASE("glossy reflect: beside a lamp's picture the band and the bars are as each is alone") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const test::TempDir tmp("renderer_glossy_lamp_picture");
  REQUIRE(tmp.ok());
  std::string error;
  const std::string pictured = write_lamp_and_ball(tmp.file("bars"), true, error);
  REQUIRE_MESSAGE(!pictured.empty(), error);
  const std::string plain = write_lamp_and_ball(tmp.file("plain"), false, error);
  REQUIRE_MESSAGE(!plain.empty(), error);
  // A traced hit is lit without the lamps and with no cache, so the bars are on the ground alone
  // and never in the ball: what the ball shows is the band's.
  const ScopedTunable hits("renderer.lights.hits", "off");
  const ScopedTunable gi("renderer.gi.mode", "off");
  struct Side {
    bool bars;
    const char* glossy;
  };
  constexpr Side k_sides[3] = {{true, "0"}, {false, "1"}, {true, "1"}};
  for (const Tier& tier : tiers()) {
    CAPTURE(tier.name);
    CapturedFrame shots[3];  // the picture alone, the band alone, both
    Vector<i32> meshes;      // the mesh each pixel shows, the same in all three
    bool here = true;
    RenderSettings settings = tier.settings;
    settings.views = ViewLayout::Surround3;
    settings.side_yaw = radians(30.0f);
    for (u32 at = 0; at < 3 && here; ++at) {
      CAPTURE(at);
      const ScopedTunable glossy("renderer.reflect.glossy", k_sides[at].glossy);
      Drawn view;
      if (!view.build(gpu.device, tmp.file("ddc"), settings,
                      k_sides[at].bars ? pictured : plain)) {
        REQUIRE_MESSAGE(view.error == "unavailable", view.error);
        here = false;
        break;
      }
      if (!view.resolved.shadows) {
        here = false;
        break;
      }
      REQUIRE_MESSAGE(view.shoot(shots[at]), view.error);
      // The premises of the load: three views, the slot has the records' room or not, the ball is
      // one that may reflect on either side of the switch, and the lamp is lit.
      REQUIRE(view.renderer.stats().view_count == 3u);
      REQUIRE(shots[at].width == 3u * 480u);
      REQUIRE(view.renderer.lamp_pictures() == k_sides[at].bars);
      REQUIRE(view.scene.has_reflective_materials());
      REQUIRE(view.renderer.stats().lamp_lights == 1u);
      REQUIRE(shots[at].ids == shots[0].ids);
      if (at == 0) {
        for (u32 p = 0; p < shots[0].width * shots[0].height; ++p)
          meshes.push_back(view.mesh_at(shots[0], p));
      }
    }
    if (!here) {
      MESSAGE(tier.name << ": no traced reflection on this device");
      continue;
    }
    u32 bars_there = 0;  // ground the picture alone and the band alone show apart: the bars
    u32 band_there = 0;  // the ball's pixels they show apart: the band
    u32 bars_moved = 0;  // ground pixels of both together that are not the picture's alone
    u32 band_moved = 0;  // the ball's that are not the band's alone
    u32 elsewhere = 0;   // any other pixel that is not the same in all three
    for (u32 p = 0; p < static_cast<u32>(meshes.size()); ++p) {
      const u8* bars = &shots[0].color[u64{p} * 4];
      const u8* band = &shots[1].color[u64{p} * 4];
      const u8* both = &shots[2].color[u64{p} * 4];
      if (meshes[p] == k_ground) {
        if (!same_colour(bars, band)) ++bars_there;
        if (!same_colour(both, bars)) ++bars_moved;
      } else if (meshes[p] == k_ball) {
        if (!same_colour(bars, band)) ++band_there;
        if (!same_colour(both, band)) ++band_moved;
      } else if (!same_colour(both, bars) || !same_colour(both, band)) {
        ++elsewhere;
      }
    }
    MESSAGE(tier.name << ": the bars on " << bars_there << " ground pixels, the band on "
                      << band_there << " of the ball's; together, " << bars_moved
                      << " ground pixels, " << band_moved << " of the ball's and " << elsewhere
                      << " others are not as they are alone");
    // The disc under the lamp is some 7,000 pixels, half of it behind the bars, and the ball some
    // 5,000, both whole in the middle view: it is the picture one view draws, at the camera's own
    // field of view, and reaches 36 degrees to a side where the disc ends at 31 and the ball at 26.
    REQUIRE_MESSAGE(bars_there > 500u, "premise: the picture's bars are on the ground");
    REQUIRE_MESSAGE(band_there > 500u, "premise: the band is on the ball");
    CHECK(bars_moved == 0u);
    CHECK(band_moved == 0u);
    CHECK(elsewhere == 0u);
  }
}
