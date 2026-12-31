// **The lamps at a traced hit** (roadmap R347; docs/subsystems/renderer.md, "What a traced hit is
// lit by"; docs/experiments/line-light-grounding.md, stage 3): `renderer.lights.hits` off,
// unshadowed and shadowed. Held to `hit_lamps_reference.h` (double, beside brdf_reference.h): a
// mirror floor's reflection of a lamp-lit wall — the reflection's hit — with a panel whose shadow
// the shadowed value keeps and the unshadowed one does not, a spot's cone at the hit, the bars a
// lamp throws (R459), the stand-in's leading lights left to the pixel, and two lamps of one colour
// with the board hiding one of them from part of the walls, frame by frame against the shadowed
// estimate's two outcomes and its mean over 64 and 256 frames; and the bounce's first-bounce
// irradiance in a closed box against what the cache holds once it settles.
// Then the bytes: a scene with no lamp, and the cascaded maps (a device with no ray queries), the
// same at every value; and with the switch off the resolve's and the bounce's pipelines are the
// ones made without the bit, as they are with the scene's lights out (R361), whose prediction off
// any device sets neither the bit nor the shadow rays' cap.

#include "test_device.h"

#include <core/math/world.h>
#include <domain/gfx/device.h>
#include <domain/gfx/gi_cache.h>
#include <domain/gfx/pipeline_batch.h>
#include <domain/gfx/visibility_resolve.h>
#include <foundation/io/vfs.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/early_pipelines.h>
#include <systems/renderer/fire.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/lamp_picture.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <brdf_reference.h>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <hit_lamps_reference.h>
#include <string>
#include <utility>
#include <vector>

using namespace engine;
using namespace engine::renderer;

namespace {

constexpr u32 k_width = 256;
constexpr u32 k_height = 192;

// A tunable set for the length of a scope (read when a renderer is made, and the hits' value each
// frame).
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

constexpr const char* k_values[] = {"off", "unshadowed", "shadowed"};

void put_f32(std::string& bytes, f32 v) {
  char b[4];
  std::memcpy(b, &v, 4);
  bytes.append(b, 4);
}
void put_u32(std::string& bytes, u32 v) {
  char b[4];
  std::memcpy(b, &v, 4);
  bytes.append(b, 4);
}

struct Quad {
  Vec3 centre, u, v, normal;  // half-axes; drawn counter-clockwise seen from `normal`
};
struct Part {
  std::vector<Quad> quads;
  Vec3 base;
  f32 metallic = 0.0f;
  f32 roughness = 1.0f;
};

// One glTF mesh, a primitive and a material a part.
bool write_parts(const test::TempDir& dir, const std::string& name, const std::vector<Part>& parts,
                 std::string& gltf_path) {
  std::string bytes;
  std::string views, accessors, primitives, materials;
  const auto n = [](u64 v) { return std::to_string(v); };
  const auto f = [](f32 v) { return std::to_string(v); };
  u32 view = 0;
  for (u32 p = 0; p < parts.size(); ++p) {
    const Part& part = parts[p];
    const u32 vertices = static_cast<u32>(part.quads.size()) * 4;
    const u32 indices = static_cast<u32>(part.quads.size()) * 6;
    const u64 at = bytes.size();
    for (const Quad& q : part.quads) {
      const bool flip = dot(cross(q.u, q.v), q.normal) < 0.0f;
      const Vec3 u = flip ? q.v : q.u;
      const Vec3 v = flip ? q.u : q.v;
      for (const Vec3& c :
           {q.centre - u - v, q.centre + u - v, q.centre + u + v, q.centre - u + v}) {
        put_f32(bytes, c.x);
        put_f32(bytes, c.y);
        put_f32(bytes, c.z);
      }
    }
    for (const Quad& q : part.quads) {
      for (u32 i = 0; i < 4; ++i) {
        put_f32(bytes, q.normal.x);
        put_f32(bytes, q.normal.y);
        put_f32(bytes, q.normal.z);
      }
    }
    for (u32 i = 0; i < vertices; ++i) {
      put_f32(bytes, 0.0f);
      put_f32(bytes, 0.0f);
    }
    for (u32 q = 0; q < part.quads.size(); ++q) {
      const u32 b = q * 4;
      for (const u32 i : {b, b + 1, b + 2, b, b + 2, b + 3})
        put_u32(bytes, i);
    }
    const u64 vec3_bytes = u64{vertices} * 12;
    const u64 uv_bytes = u64{vertices} * 8;
    const u64 offsets[4] = {at, at + vec3_bytes, at + 2 * vec3_bytes,
                            at + 2 * vec3_bytes + uv_bytes};
    const u64 lengths[4] = {vec3_bytes, vec3_bytes, uv_bytes, u64{indices} * 4};
    for (u32 k = 0; k < 4; ++k) {
      views += std::string(view + k == 0 ? "" : ",") +
               "{\"buffer\":0,\"byteOffset\":" + n(offsets[k]) +
               ",\"byteLength\":" + n(lengths[k]) + "}";
    }
    if (p != 0) accessors += ",";
    accessors += "{\"bufferView\":" + n(view) + ",\"componentType\":5126,\"count\":" + n(vertices) +
                 ",\"type\":\"VEC3\",\"min\":[-3,-3,-3],\"max\":[3,4,3]},"
                 "{\"bufferView\":" +
                 n(view + 1) + ",\"componentType\":5126,\"count\":" + n(vertices) +
                 ",\"type\":\"VEC3\"},{\"bufferView\":" + n(view + 2) +
                 ",\"componentType\":5126,\"count\":" + n(vertices) +
                 ",\"type\":\"VEC2\"},{\"bufferView\":" + n(view + 3) +
                 ",\"componentType\":5125,\"count\":" + n(indices) + ",\"type\":\"SCALAR\"}";
    if (p != 0) primitives += ",";
    primitives += "{\"attributes\":{\"POSITION\":" + n(view) + ",\"NORMAL\":" + n(view + 1) +
                  ",\"TEXCOORD_0\":" + n(view + 2) + "},\"indices\":" + n(view + 3) +
                  ",\"material\":" + n(p) + "}";
    if (p != 0) materials += ",";
    materials += "{\"name\":\"m" + n(p) + "\",\"pbrMetallicRoughness\":{\"baseColorFactor\":[" +
                 f(part.base.x) + "," + f(part.base.y) + "," + f(part.base.z) +
                 ",1],\"metallicFactor\":" + f(part.metallic) +
                 ",\"roughnessFactor\":" + f(part.roughness) + "}}";
    view += 4;
  }
  const std::string bin = dir.file(name + ".bin");
  if (io::write_file(bin, bytes) != io::Status::Ok) return false;
  const std::string json =
      "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0,\"name\":\"room\"}],\"meshes\":[{\"name\":\"room\",\"primitives\":[" +
      primitives + "]}],\"materials\":[" + materials +
      "],\"buffers\":[{\"byteLength\":" + n(bytes.size()) + ",\"uri\":\"" + name +
      ".bin\"}],\"bufferViews\":[" + views + "],\"accessors\":[" + accessors + "]}";
  gltf_path = dir.file(name + ".gltf");
  return io::write_file(gltf_path, json) == io::Status::Ok;
}

// The six inward faces of the box [lo, hi] as quads, the floor first.
std::vector<Quad> box_inward(Vec3 lo, Vec3 hi) {
  const Vec3 c = (lo + hi) * 0.5f;
  const Vec3 h = (hi - lo) * 0.5f;
  return {
      {Vec3{c.x, lo.y, c.z}, Vec3{h.x, 0, 0}, Vec3{0, 0, h.z}, Vec3{0, 1, 0}},
      {Vec3{c.x, hi.y, c.z}, Vec3{h.x, 0, 0}, Vec3{0, 0, h.z}, Vec3{0, -1, 0}},
      {Vec3{lo.x, c.y, c.z}, Vec3{0, h.y, 0}, Vec3{0, 0, h.z}, Vec3{1, 0, 0}},
      {Vec3{hi.x, c.y, c.z}, Vec3{0, h.y, 0}, Vec3{0, 0, h.z}, Vec3{-1, 0, 0}},
      {Vec3{c.x, c.y, lo.z}, Vec3{h.x, 0, 0}, Vec3{0, h.y, 0}, Vec3{0, 0, 1}},
      {Vec3{c.x, c.y, hi.z}, Vec3{h.x, 0, 0}, Vec3{0, h.y, 0}, Vec3{0, 0, -1}},
  };
}
// A closed box [lo, hi], outward.
std::vector<Quad> box_outward(Vec3 lo, Vec3 hi) {
  std::vector<Quad> q = box_inward(lo, hi);
  for (Quad& face : q) {
    face.normal = face.normal * -1.0f;
  }
  return q;
}

FireDesc point_lamp(Vec3 at, f32 intensity) {
  FireDesc lamp;
  lamp.lamp = true;
  lamp.name = "lamp";
  lamp.position = WorldPos{static_cast<f64>(at.x), static_cast<f64>(at.y), static_cast<f64>(at.z)};
  lamp.intensity = intensity;  // the stand-in's units
  lamp.color = Vec3{1.0f, 1.0f, 1.0f};
  lamp.reach_m = 12.0f;
  lamp.radius_m = 0.0f;  // no globe: nothing between the lamp and what it lights
  return lamp;
}

hit_lamps_ref::Lamp reference_lamp(const FireDesc& lamp) {
  hit_lamps_ref::Lamp out;
  out.position = brdf_ref::Dvec3{lamp.position.x, lamp.position.y, lamp.position.z};
  out.color = brdf_ref::dvec3(lamp.color);
  out.intensity = static_cast<f64>(lamp.intensity);
  out.reach = static_cast<f64>(lamp.reach_m);
  out.spot = lamp.direction.x != 0.0f || lamp.direction.y != 0.0f || lamp.direction.z != 0.0f;
  out.axis = brdf_ref::dvec3(lamp.direction);
  out.cos_inner = static_cast<f64>(lamp.cos_inner);
  out.cos_outer = static_cast<f64>(lamp.cos_outer);
  return out;
}

struct Rig {
  SceneData data;
  ResolvedSettings resolved;
  GpuScene scene;
  SceneRenderer renderer;
  std::string error;

  bool build(const gfx::Device& device, const std::string& room, ShadowMode shadows,
             const FireDesc* lamp, bool stand_in_lights = false,
             const FireDesc* second_lamp = nullptr, bool scene_lights = true,
             const LampPictureDesc* picture = nullptr) {
    SceneDesc desc;
    desc.meshes.push_back(room);
    desc.cache = false;
    if (!load_scene(desc, data, error)) return false;
    if (lamp != nullptr) data.lamps.push_back(*lamp);
    if (second_lamp != nullptr) data.lamps.push_back(*second_lamp);
    if (picture != nullptr) data.lamp_pictures.push_back(*picture);  // R459: what `lamp` names
    RenderSettings settings;
    settings.shadows = shadows;
    settings.lights = stand_in_lights;
    settings.scene_lights = scene_lights;  // off: `--no-lights` (R361)
    settings.dither = false;
    resolve_settings(settings, device.features(), &data, resolved);
    const RenderAvailability availability = check_availability(resolved, device.features());
    if (availability != RenderAvailability::Ok) {
      error = "unavailable: " + unavailable_reason(availability, device);
      return false;
    }
    if (!scene.create(device, data, resolved, &error)) return false;
    SceneRenderer::Desc rd;
    rd.width = k_width;
    rd.height = k_height;
    rd.color_format = gfx::Format::R16G16B16A16Sfloat;
    rd.display = gfx::DisplayEncoding::Linear;
    return renderer.create(device, scene, resolved, rd, &error);
  }

  // The linear light after `frames` frames (the last one captured).
  bool light_after(const FrameDesc& base, u32 frames, Vector<f32>& out) {
    FrameDesc frame = base;
    for (u32 i = 0; i + 1 < frames; ++i) {
      frame.frame_index = i;
      if (!renderer.render_offscreen(frame, &error)) return false;
    }
    frame.frame_index = frames - 1;
    return light_of(frame, out);
  }
  // The linear light of one frame, drawn and captured.
  bool light_of(const FrameDesc& frame, Vector<f32>& out) {
    CaptureChannels channels;
    channels.color = false;
    channels.light = true;
    CapturedFrame shot;
    if (!renderer.capture(frame, channels, shot, &error)) return false;
    out = std::move(shot.light);
    return true;
  }
};

bool open_device(gfx::Device& device, bool needs_rays) {
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("skipped: no Vulkan device: " << error);
    return false;
  }
  if (!device.features().buffer_int64_atomics) {
    MESSAGE("skipped: no 64-bit buffer atomics");
    return false;
  }
  if (needs_rays && !device.features().ray_query) {
    MESSAGE("skipped here: the device has no ray queries (the case below holds that tier)");
    return false;
  }
  return true;
}

FrameDesc look(Vec3 eye, Vec3 target, f32 fov_y) {
  FrameDesc frame;
  frame.camera.position =
      WorldPos{static_cast<f64>(eye.x), static_cast<f64>(eye.y), static_cast<f64>(eye.z)};
  frame.camera.target =
      WorldPos{static_cast<f64>(target.x), static_cast<f64>(target.y), static_cast<f64>(target.z)};
  frame.camera.fov_y = fov_y;
  frame.camera.znear = 0.02f;
  return frame;
}

// The pixel's ray, as look_at and the projection lay it out (row 0 the top; lamp_tests.cpp's).
brdf_ref::Dvec3 pixel_ray(Vec3 eye, Vec3 target, f32 fov_y, u32 px, u32 py) {
  const Vec3 f = normalize(target - eye);
  const Vec3 s = normalize(cross(f, Vec3{0.0f, 1.0f, 0.0f}));
  const Vec3 u = cross(s, f);
  const f64 t = std::tan(0.5 * static_cast<f64>(fov_y));
  const f64 aspect = static_cast<f64>(k_width) / k_height;
  const f64 xn = (2.0 * (px + 0.5) / k_width - 1.0) * t * aspect;
  const f64 yn = (1.0 - 2.0 * (py + 0.5) / k_height) * t;
  return brdf_ref::normalize(brdf_ref::dvec3(f) + brdf_ref::dvec3(s) * xn +
                             brdf_ref::dvec3(u) * yn);
}

// Whether the segment from `a` along `d` for [0, t_max] meets the box [lo, hi] (the slab test).
bool segment_meets_box(brdf_ref::Dvec3 a, brdf_ref::Dvec3 d, f64 t_max, brdf_ref::Dvec3 lo,
                       brdf_ref::Dvec3 hi) {
  f64 t0 = 0.0, t1 = t_max;
  const f64 o[3] = {a.x, a.y, a.z}, dd[3] = {d.x, d.y, d.z};
  const f64 l[3] = {lo.x, lo.y, lo.z}, h[3] = {hi.x, hi.y, hi.z};
  for (u32 k = 0; k < 3; ++k) {
    if (std::fabs(dd[k]) < 1e-12) {
      if (o[k] < l[k] || o[k] > h[k]) return false;
      continue;
    }
    const f64 a0 = (l[k] - o[k]) / dd[k], a1 = (h[k] - o[k]) / dd[k];
    t0 = std::max(t0, std::min(a0, a1));
    t1 = std::min(t1, std::max(a0, a1));
  }
  return t0 <= t1;
}

brdf_ref::Dvec3 grown(brdf_ref::Dvec3 v, f64 by) { return {v.x + by, v.y + by, v.z + by}; }

// ---- the mirror room: the reflection's hit ----------------------------------------------------
//
// A 4 x 3 x 4 m room of grey walls (0.5, roughness 1) round a mirror floor (0.9, metallic,
// roughness 0.05, so its reflected share replaces the ambient wholly, surface_reflect.slang), one
// lamp under the ceiling, and — with `panel` — a thin closed board between the lamp and the +x
// wall. The floor's pixel, with the hits' lamps less without (the same renderer settings otherwise,
// and nothing else differs: no cache, one frame), is the floor's reflected share
// (`env_specular_of`) times the lamp's light on the wall the reflection meets (`lit_radiance`,
// seen from the floor point), or zero where the board stands between that wall point and the lamp
// and the value is shadowed.
const Vec3 k_room_lo{-2.0f, 0.0f, -2.0f};
const Vec3 k_room_hi{2.0f, 3.0f, 2.0f};
const brdf_ref::Dvec3 k_panel_lo{0.98, 1.4, -0.5};
const brdf_ref::Dvec3 k_panel_hi{1.02, 2.6, 0.5};
const Vec3 k_mirror_lamp{0.0f, 2.4f, 0.0f};
const Vec3 k_mirror_eye{-1.7f, 1.2f, 0.15f};
const Vec3 k_mirror_target{1.0f, 0.2f, 0.0f};
const f32 k_mirror_fov = 70.0f * k_pi / 180.0f;

bool write_mirror_room(const test::TempDir& dir, bool panel, std::string& path) {
  std::vector<Quad> faces = box_inward(k_room_lo, k_room_hi);
  Part floor;
  floor.quads.push_back(faces[0]);
  floor.base = Vec3{0.9f, 0.9f, 0.9f};
  floor.metallic = 1.0f;
  floor.roughness = 0.05f;
  Part walls;
  walls.quads.assign(faces.begin() + 1, faces.end());
  if (panel) {
    const std::vector<Quad> board =
        box_outward(Vec3{static_cast<f32>(k_panel_lo.x), static_cast<f32>(k_panel_lo.y),
                         static_cast<f32>(k_panel_lo.z)},
                    Vec3{static_cast<f32>(k_panel_hi.x), static_cast<f32>(k_panel_hi.y),
                         static_cast<f32>(k_panel_hi.z)});
    walls.quads.insert(walls.quads.end(), board.begin(), board.end());
  }
  walls.base = Vec3{0.5f, 0.5f, 0.5f};
  return write_parts(dir, panel ? "mirror_panel" : "mirror", {floor, walls}, path);
}

struct MirrorCounts {
  u32 checked = 0;
  u32 shadowed = 0;
  u32 inner = 0, falloff = 0, outside = 0;
  u32 bar = 0, between = 0;  // R459: inside the inner cone, a lit bar's and the dark beside it
  f64 worst = 0.0;
};

// The three values' pictures of the mirror room, and every usable floor pixel held to the
// reference: `got[1]` (unshadowed) less `got[0]` (off) to the unshadowed light, `got[2]` less
// `got[0]` to the shadowed.
// With `stand_in`, the stand-in's two orbiting point lights lead the array (as in every scene with
// no sky and `RenderSettings::lights`): the hits skip them, so the pixel's difference is still the
// lamp's term alone. With `picture`, a pattern the lamp throws (R459), read by the reference over
// the ray's width at the hit; a hit within four of those widths of a bar's edge is left out.
void mirror_room(const FireDesc& lamp, bool panel, MirrorCounts& counts, bool stand_in = false,
                 const LampPictureDesc* picture = nullptr) {
  gfx::Device device;
  if (!open_device(device, true)) return;
  const test::TempDir dir("renderer_hit_lamps_mirror");
  std::string room;
  REQUIRE(write_mirror_room(dir, panel, room));
  const FrameDesc frame = look(k_mirror_eye, k_mirror_target, k_mirror_fov);
  Vector<f32> got[3];
  for (u32 v = 0; v < 3; ++v) {
    const ScopedTunable hits("renderer.lights.hits", k_values[v]);
    Rig rig;
    if (!rig.build(device, room, ShadowMode::RayTraced, &lamp, stand_in, nullptr, true, picture)) {
      REQUIRE_MESSAGE(rig.error.rfind("unavailable", 0) == 0, rig.error);
      MESSAGE("skipped: " << rig.error);
      return;
    }
    CHECK(rig.renderer.lamp_pictures() == (picture != nullptr));
    CHECK(((rig.renderer.resolve_diagnose() & gfx::k_resolve_diagnose_hit_lamps) != 0u) ==
          (v != 0));
    REQUIRE_MESSAGE(rig.light_after(frame, 1, got[v]), rig.error);
    REQUIRE(got[v].size() == size_t{k_width} * k_height * 3);
    CHECK(rig.renderer.stats().lamp_lights == 1);
  }
  // R464: the only lamp casts no shadow, so the shadowed value has no lamp to ask a ray toward.
  if (!lamp.shadow) CHECK(got[2] == got[1]);
  hit_lamps_ref::Lamp ref = reference_lamp(lamp);
  brdf_ref::Picture slide;
  if (picture != nullptr) {
    slide.u = brdf_ref::dvec3(lamp.picture_u);
    slide.v = brdf_ref::dvec3(cross(lamp.direction, lamp.picture_u));
    slide.widths_a_slope = static_cast<f64>(picture->widths_a_slope);
    slide.scale_x = 1.0 / static_cast<f64>(picture->period);
    slide.scale_y = slide.scale_x;
    slide.open = static_cast<f64>(picture->open);
    slide.grid = picture->kind == gfx::k_lamp_picture_grid;
    ref.picture = &slide;
  }
  // The ray's width a metre of its path: a pixel's angle, as the shader's `surface_seen` takes it.
  const f64 pixel_angle = 2.0 * std::tan(0.5 * static_cast<f64>(k_mirror_fov)) / k_height;
  const brdf_ref::Dvec3 e = brdf_ref::dvec3(k_mirror_eye);
  const brdf_ref::Dvec3 lo = brdf_ref::dvec3(k_room_lo), hi = brdf_ref::dvec3(k_room_hi);
  for (u32 py = 1; py < k_height; py += 2) {
    for (u32 px = 1; px < k_width; px += 2) {
      const brdf_ref::Dvec3 d = pixel_ray(k_mirror_eye, k_mirror_target, k_mirror_fov, px, py);
      if (d.y >= -1e-3) continue;
      const f64 tf = -e.y / d.y;
      const brdf_ref::Dvec3 p = e + d * tf;
      if (std::fabs(p.x) > 1.85 || std::fabs(p.z) > 1.85) continue;
      if (panel && segment_meets_box(e, d, tf, grown(k_panel_lo, -0.05), grown(k_panel_hi, 0.05)))
        continue;
      // The mirror direction, and the face it meets first.
      const brdf_ref::Dvec3 r{d.x, -d.y, d.z};
      f64 t_hit = 1e30;
      brdf_ref::Dvec3 n_hit;
      const f64 o[3] = {p.x, p.y, p.z}, rr[3] = {r.x, r.y, r.z};
      const f64 lw[3] = {lo.x, lo.y, lo.z}, hw[3] = {hi.x, hi.y, hi.z};
      for (u32 k = 0; k < 3; ++k) {
        if (std::fabs(rr[k]) < 1e-9) continue;
        const f64 plane = rr[k] > 0.0 ? hw[k] : lw[k];
        const f64 t = (plane - o[k]) / rr[k];
        if (t > 1e-6 && t < t_hit) {
          t_hit = t;
          n_hit = brdf_ref::Dvec3{};
          (&n_hit.x)[k] = rr[k] > 0.0 ? -1.0 : 1.0;
        }
      }
      const brdf_ref::Dvec3 h = p + r * t_hit;
      // Away from the room's edges, and from the board seen in the mirror.
      bool near_edge = false;
      const f64 hp[3] = {h.x, h.y, h.z};
      for (u32 k = 0; k < 3; ++k) {
        if ((&n_hit.x)[k] != 0.0) continue;
        near_edge = near_edge || hp[k] - lw[k] < 0.1 || hw[k] - hp[k] < 0.1;
      }
      if (near_edge) continue;
      if (panel &&
          segment_meets_box(p, r, t_hit, grown(k_panel_lo, -0.05), grown(k_panel_hi, 0.05)))
        continue;
      // The board's shadow on the wall point, and its edge: the segment to the lamp meeting the
      // board grown by 5 cm and not the board shrunk by 5 cm is a footprint astride the edge.
      const brdf_ref::Dvec3 to_lamp = ref.position - h;
      const f64 lamp_d = std::sqrt(brdf_ref::dot(to_lamp, to_lamp));
      const brdf_ref::Dvec3 l = to_lamp * (1.0 / lamp_d);
      bool in_shadow = false;
      if (panel) {
        const bool wide =
            segment_meets_box(h, l, lamp_d, grown(k_panel_lo, -0.05), grown(k_panel_hi, 0.05));
        const bool narrow =
            segment_meets_box(h, l, lamp_d, grown(k_panel_lo, 0.05), grown(k_panel_hi, -0.05));
        if (wide != narrow) continue;
        in_shadow = narrow;
      }
      if (picture != nullptr) {
        // The two axes of the face hit, which its normal is square to, each the ray's width long.
        const f64 ray_width = pixel_angle * (tf + t_hit);
        const brdf_ref::Dvec3 x_way{ray_width, 0.0, 0.0}, y_way{0.0, ray_width, 0.0};
        const brdf_ref::Dvec3 z_way{0.0, 0.0, ray_width};
        ref.picture_dp_dx = n_hit.x != 0.0 ? y_way : x_way;
        ref.picture_dp_dy = n_hit.z != 0.0 ? y_way : z_way;
        const f64 lit_share =
            brdf_ref::picture_attenuation(h - ref.position, ref.axis, slide,
                                          ref.picture_dp_dx * 4.0, ref.picture_dp_dy * 4.0)
                .x;
        if (lit_share > 1e-6 && lit_share < 1.0 - 1e-6) continue;
        if (brdf_ref::dot(l * -1.0, ref.axis) >= ref.cos_inner)
          ++(lit_share > 0.5 ? counts.bar : counts.between);
      }
      brdf_ref::Surface floor;
      floor.position = p;
      floor.normal = brdf_ref::Dvec3{0.0, 1.0, 0.0};
      floor.view = d * -1.0;
      floor.albedo = brdf_ref::splat(0.9);
      floor.roughness = 0.05;
      floor.metallic = 1.0;
      const brdf_ref::Dvec3 share = brdf_ref::env_specular_of(floor, floor.view.y);
      const brdf_ref::Dvec3 seen =
          hit_lamps_ref::lit_radiance(brdf_ref::splat(0.5), 1.0, 0.0, h, n_hit, p, ref) * share;
      if (ref.spot) {
        const f64 c = brdf_ref::dot(l * -1.0, ref.axis);
        if (c >= ref.cos_inner) {
          ++counts.inner;
        } else if (c > ref.cos_outer + 0.01) {
          ++counts.falloff;
        } else if (c < ref.cos_outer - 0.01) {
          ++counts.outside;
        } else {
          continue;  // a margin of 0.01 in the cosine at the cone's end
        }
      }
      const u32 i = (py * k_width + px) * 3;
      for (u32 v = 1; v < 3; ++v) {
        // R464: a lamp that casts no shadow lights the wall point behind the board at both values.
        const brdf_ref::Dvec3 want =
            (v == 2 && in_shadow && lamp.shadow) ? brdf_ref::Dvec3{} : seen;
        for (u32 ch = 0; ch < 3; ++ch) {
          const f64 on = static_cast<f64>(got[v][i + ch]);
          const f64 off = static_cast<f64>(got[0][i + ch]);
          const f64 w = ch == 0 ? want.x : (ch == 1 ? want.y : want.z);
          // 2% and 0.002 as lamp_tests.cpp's floor, and a half's rounding of each picture (the
          // target is R16G16B16A16: 2^-11 of each value, two of them).
          const f64 allow = std::fabs(w) * 0.02 + 2e-3 + (std::fabs(on) + std::fabs(off)) / 2048.0;
          const f64 err = std::fabs((on - off) - w) / allow;
          counts.worst = std::max(counts.worst, err);
          if (err > 1.0) {
            MESSAGE(k_values[v] << " pixel " << px << "," << py << " wall (" << h.x << ", " << h.y
                                << ", " << h.z << ") channel " << ch << ": " << (on - off)
                                << " against the reference's " << w);
          }
          CHECK(err <= 1.0);
        }
      }
      ++counts.checked;
      if (in_shadow) {
        ++counts.shadowed;
        // The unshadowed value lights the shadowed wall point: visibly more than the shadowed one.
        const f64 lit_on = static_cast<f64>(got[1][i + 1]) - static_cast<f64>(got[0][i + 1]);
        const f64 dark_on = static_cast<f64>(got[2][i + 1]) - static_cast<f64>(got[0][i + 1]);
        if (lamp.shadow) CHECK(lit_on > dark_on + 0.25 * seen.y);
      }
    }
  }
}

// ---- the closed box: the bounce's hit ---------------------------------------------------------
//
// A 4 m box of grey walls (0.5, roughness 1), closed, one point lamp inside, the eye close to the
// -x wall seeing the +x wall alone. With `renderer.gi.mode=bounce`, the hits' fallback off and no
// shell round the eye, only the +x wall's pixels sample the cache, so a bounce's hit on any other
// wall reads an empty cell (nothing) and the cache at the +x wall holds the first bounce of the
// lamp's light and nothing past it (renderer.md, "Indirect light: the world-space cache"): the
// mean radiance of its hemisphere, E / pi. The pixel takes it times its ambient weights
// (`env_albedo + env_specular_of`, the resolve's untraced line); the pixel with the hits' lamps
// less without is that, since without them the box holds no indirect light at all.
const Vec3 k_box_lo{-2.0f, -2.0f, -2.0f};
const Vec3 k_box_hi{2.0f, 2.0f, 2.0f};
const Vec3 k_box_lamp{-0.4f, 0.8f, 0.5f};
const Vec3 k_box_eye{-1.95f, 0.0f, 0.0f};
const Vec3 k_box_target{2.0f, 0.0f, 0.0f};
constexpr u32 k_box_frames = 256;

}  // namespace

TEST_CASE("hit lamps: a mirror's reflection of a lamp-lit wall, and a board's shadow on it") {
  MirrorCounts counts;
  mirror_room(point_lamp(k_mirror_lamp, 3.0f), true, counts);
  if (counts.checked == 0) return;  // skipped, said above
  MESSAGE("the mirror room: " << counts.checked << " floor pixels held on both values ("
                              << counts.shadowed << " see a wall point in the board's shadow), "
                              << "worst at " << counts.worst << " of the allowance");
  CHECK(counts.checked > 1500);
  CHECK(counts.shadowed > 100);
}

// R464 (renderer.md, "A lamp that casts no shadow"): the board's shadow on the wall is not drawn,
// and the shadowed value is the unshadowed one's bytes. Fails with `light_casts` left out of
// `hit_lamps`.
TEST_CASE("hit lamps: a lamp that casts no shadow lights a mirror's wall through the board") {
  FireDesc lamp = point_lamp(k_mirror_lamp, 3.0f);
  lamp.shadow = false;
  MirrorCounts counts;
  mirror_room(lamp, true, counts);
  if (counts.checked == 0) return;  // skipped, said above
  MESSAGE("the lamp that casts none: " << counts.checked << " floor pixels held on both values ("
                                       << counts.shadowed << " see a wall point behind the board), "
                                       << "worst at " << counts.worst << " of the allowance");
  CHECK(counts.checked > 1500);
  CHECK(counts.shadowed > 100);
}

TEST_CASE("hit lamps: a spot's cone at the reflection's hit") {
  FireDesc spot = point_lamp(k_mirror_lamp, 6.0f);
  spot.direction = normalize(Vec3{1.0f, -0.35f, 0.0f});
  spot.cos_inner = std::cos(15.0f * k_pi / 180.0f);
  spot.cos_outer = std::cos(30.0f * k_pi / 180.0f);
  MirrorCounts counts;
  mirror_room(spot, false, counts);
  if (counts.checked == 0) return;
  MESSAGE("the spot: " << counts.inner << " floor pixels see a wall point inside its inner cone, "
                       << counts.falloff << " in its falloff, " << counts.outside
                       << " past its outer cone; worst at " << counts.worst << " of the allowance");
  CHECK(counts.inner > 50);
  CHECK(counts.falloff > 50);
  CHECK(counts.outside > 50);
}

TEST_CASE("hit lamps: the bars a lamp throws are in the mirror's wall") {
  // R459: four bars across an 80-degree cone, thrown at the +x wall and seen in the floor. A hit
  // read with no picture is lit between the bars, and one whose record is not the lamp's own, or
  // whose slope is an angle, has them elsewhere.
  FireDesc spot = point_lamp(k_mirror_lamp, 6.0f);
  spot.direction = normalize(Vec3{1.0f, -0.35f, 0.0f});
  spot.cos_inner = std::cos(35.0f * k_pi / 180.0f);
  spot.cos_outer = std::cos(40.0f * k_pi / 180.0f);
  spot.picture = 1u;
  spot.picture_u = Vec3{0.0f, 0.0f, 1.0f};
  LampPictureDesc bars;
  bars.kind = gfx::k_lamp_picture_bars;
  bars.widths_a_slope = 0.5f / std::tan(40.0f * k_pi / 180.0f);
  bars.period = 0.25f;
  bars.open = 0.5f;
  MirrorCounts counts;
  mirror_room(spot, false, counts, false, &bars);
  if (counts.checked == 0) return;
  MESSAGE("the bars: " << counts.bar << " floor pixels see a lit one on the walls, "
                       << counts.between << " the dark between two; worst at " << counts.worst
                       << " of the allowance");
  CHECK(counts.bar > 400);
  CHECK(counts.between > 400);
}

TEST_CASE("hit lamps: the stand-in's leading lights are not a hit's, the lamp's term alone is") {
  // The stand-in's two orbiting point lights lead the array and the bit is set: the floor's pixel
  // with the hits' lamps less without is still the lamp's term at the wall alone, so a hit that
  // read the leading lights (the word's first light wrong) would add theirs and fail here.
  MirrorCounts counts;
  mirror_room(point_lamp(k_mirror_lamp, 3.0f), true, counts, true);
  if (counts.checked == 0) return;
  MESSAGE("the stand-in's lights on: " << counts.checked << " floor pixels held ("
                                       << counts.shadowed << " in the board's shadow), worst at "
                                       << counts.worst << " of the allowance");
  CHECK(counts.checked > 1500);
  CHECK(counts.shadowed > 100);
}

namespace {

// The second lamp of the two-lamp case: weaker, under the ceiling on the +z side, so the board
// hides it from the +x wall's -z end where it hides the first from the wall's middle.
const Vec3 k_second_lamp{0.3f, 2.7f, 1.3f};
constexpr u32 k_two_frames = 256;
constexpr u32 k_two_short = 64;  // the seed's frame bits' period, the mean held against it

struct TwoPixel {
  u32 index = 0;              // of the first channel in the light capture
  brdf_ref::Dvec3 sum;        // S times the floor's share: the unshadowed value
  brdf_ref::Dvec3 shadowed;   // Σ v L times the share
  brdf_ref::Dvec3 mean;       // the estimate's mean over the choice, times the share
  brdf_ref::Dvec3 low;        // the outcome where the hidden lamp is chosen, times the share
  brdf_ref::Dvec3 deviation;  // the estimate's standard deviation over the choice, times the share
  bool varies = false;        // one lamp of the two hidden: two outcomes
};

f64 channel(const brdf_ref::Dvec3& v, u32 ch) { return ch == 0 ? v.x : (ch == 1 ? v.y : v.z); }

}  // namespace

TEST_CASE("hit lamps: two lamps and a board, the shadowed value's one ray against its estimator") {
  gfx::Device device;
  if (!open_device(device, true)) return;
  const test::TempDir dir("renderer_hit_lamps_two");
  std::string room;
  REQUIRE(write_mirror_room(dir, true, room));
  const FireDesc strong = point_lamp(k_mirror_lamp, 3.0f);
  const FireDesc weak = point_lamp(k_second_lamp, 1.5f);
  const FrameDesc frame = look(k_mirror_eye, k_mirror_target, k_mirror_fov);
  const hit_lamps_ref::Lamp refs[2] = {reference_lamp(strong), reference_lamp(weak)};

  // The pixels held, from the geometry alone, as the mirror room's: a floor point away from the
  // room's edges whose reflection meets a wall away from its edges and not the board, and whose
  // wall point is, for each lamp, clearly in the board's shadow or clearly out of it.
  std::vector<TwoPixel> pixels;
  u32 classes[3] = {0, 0, 0};  // both seen, one hidden, both hidden
  const brdf_ref::Dvec3 e = brdf_ref::dvec3(k_mirror_eye);
  const brdf_ref::Dvec3 lo = brdf_ref::dvec3(k_room_lo), hi = brdf_ref::dvec3(k_room_hi);
  for (u32 py = 1; py < k_height; py += 2) {
    for (u32 px = 1; px < k_width; px += 2) {
      const brdf_ref::Dvec3 d = pixel_ray(k_mirror_eye, k_mirror_target, k_mirror_fov, px, py);
      if (d.y >= -1e-3) continue;
      const f64 tf = -e.y / d.y;
      const brdf_ref::Dvec3 p = e + d * tf;
      if (std::fabs(p.x) > 1.85 || std::fabs(p.z) > 1.85) continue;
      if (segment_meets_box(e, d, tf, grown(k_panel_lo, -0.05), grown(k_panel_hi, 0.05))) continue;
      const brdf_ref::Dvec3 r{d.x, -d.y, d.z};
      f64 t_hit = 1e30;
      brdf_ref::Dvec3 n_hit;
      const f64 o[3] = {p.x, p.y, p.z}, rr[3] = {r.x, r.y, r.z};
      const f64 lw[3] = {lo.x, lo.y, lo.z}, hw[3] = {hi.x, hi.y, hi.z};
      for (u32 k = 0; k < 3; ++k) {
        if (std::fabs(rr[k]) < 1e-9) continue;
        const f64 plane = rr[k] > 0.0 ? hw[k] : lw[k];
        const f64 t = (plane - o[k]) / rr[k];
        if (t > 1e-6 && t < t_hit) {
          t_hit = t;
          n_hit = brdf_ref::Dvec3{};
          (&n_hit.x)[k] = rr[k] > 0.0 ? -1.0 : 1.0;
        }
      }
      const brdf_ref::Dvec3 h = p + r * t_hit;
      bool near_edge = false;
      const f64 hp[3] = {h.x, h.y, h.z};
      for (u32 k = 0; k < 3; ++k) {
        if ((&n_hit.x)[k] != 0.0) continue;
        near_edge = near_edge || hp[k] - lw[k] < 0.1 || hw[k] - hp[k] < 0.1;
      }
      if (near_edge) continue;
      if (segment_meets_box(p, r, t_hit, grown(k_panel_lo, -0.05), grown(k_panel_hi, 0.05)))
        continue;
      brdf_ref::Dvec3 lit[2];
      bool seen[2] = {true, true};
      bool astride = false;
      for (u32 j = 0; j < 2; ++j) {
        const brdf_ref::Dvec3 to_lamp = refs[j].position - h;
        const f64 lamp_d = std::sqrt(brdf_ref::dot(to_lamp, to_lamp));
        const brdf_ref::Dvec3 l = to_lamp * (1.0 / lamp_d);
        const bool wide =
            segment_meets_box(h, l, lamp_d, grown(k_panel_lo, -0.05), grown(k_panel_hi, 0.05));
        const bool narrow =
            segment_meets_box(h, l, lamp_d, grown(k_panel_lo, 0.05), grown(k_panel_hi, -0.05));
        astride = astride || wide != narrow;
        seen[j] = !narrow;
        lit[j] = hit_lamps_ref::lit_radiance(brdf_ref::splat(0.5), 1.0, 0.0, h, n_hit, p, refs[j]);
      }
      if (astride) continue;
      // Both lamps must reach the point for the choice to be between two.
      if (!(brdf_ref::luminance(lit[0]) > 0.0 && brdf_ref::luminance(lit[1]) > 0.0))
        continue;
      brdf_ref::Surface floor;
      floor.position = p;
      floor.normal = brdf_ref::Dvec3{0.0, 1.0, 0.0};
      floor.view = d * -1.0;
      floor.albedo = brdf_ref::splat(0.9);
      floor.roughness = 0.05;
      floor.metallic = 1.0;
      const brdf_ref::Dvec3 share = brdf_ref::env_specular_of(floor, floor.view.y);
      const hit_lamps_ref::ShadowedEstimate est = hit_lamps_ref::shadowed_estimate(lit, seen, 2);
      TwoPixel t;
      t.index = (py * k_width + px) * 3;
      t.sum = est.sum * share;
      t.shadowed = est.shadowed * share;
      t.mean = est.mean * share;
      t.deviation = brdf_ref::Dvec3{std::sqrt(est.variance.x), std::sqrt(est.variance.y),
                                    std::sqrt(est.variance.z)} *
                    share;
      t.varies = seen[0] != seen[1];
      t.low = t.varies ? hit_lamps_ref::shadowed_outcome(lit, seen, 2, seen[0] ? 1 : 0) * share
                       : t.mean;
      // One colour: the estimator's mean is the shadowed sum, the reference's own check.
      for (u32 ch = 0; ch < 3; ++ch) {
        CHECK(std::fabs(channel(t.mean, ch) - channel(t.shadowed, ch)) <=
              1e-9 * (channel(t.sum, ch) + 1e-12));
      }
      ++classes[(seen[0] ? 0u : 1u) + (seen[1] ? 0u : 1u)];
      pixels.push_back(t);
    }
  }
  MESSAGE("the two lamps: " << classes[0] << " floor pixels see both at their wall point, "
                            << classes[1] << " one of them, " << classes[2] << " neither");
  CHECK(classes[0] > 500);
  CHECK(classes[1] > 100);

  // Off, at the first frame and at the last: the picture the lamps' terms are taken from, the same
  // at every frame (nothing in the room moves with the frame or the world's clock).
  const auto at = [&frame](u32 f) {
    FrameDesc out = frame;
    out.frame_index = f;
    out.world_time_s = static_cast<f64>(f) / 60.0;  // the world's clock runs, as engine-view's
    return out;
  };
  Vector<f32> off, off_last;
  {
    const ScopedTunable hits("renderer.lights.hits", "off");
    Rig rig;
    if (!rig.build(device, room, ShadowMode::RayTraced, &strong, false, &weak)) {
      REQUIRE_MESSAGE(rig.error.rfind("unavailable", 0) == 0, rig.error);
      MESSAGE("skipped: " << rig.error);
      return;
    }
    REQUIRE_MESSAGE(rig.light_of(at(0), off), rig.error);
    REQUIRE_MESSAGE(rig.light_of(at(k_two_frames - 1), off_last), rig.error);
    CHECK(rig.renderer.stats().lamp_lights == 2);
  }
  REQUIRE(off.size() == size_t{k_width} * k_height * 3);
  CHECK(off_last == off);

  // Shadowed, frame by frame.
  const ScopedTunable hits("renderer.lights.hits", "shadowed");
  Rig rig;
  REQUIRE_MESSAGE(rig.build(device, room, ShadowMode::RayTraced, &strong, false, &weak), rig.error);
  REQUIRE((rig.renderer.resolve_diagnose() & gfx::k_resolve_diagnose_hit_lamps) != 0u);
  const auto allowance = [](f64 want, f64 on, f64 base) {
    // The mirror room's: 2% and 0.002, and a half's rounding of each picture (R16G16B16A16).
    return std::fabs(want) * 0.02 + 2e-3 + (std::fabs(on) + std::fabs(base)) / 2048.0;
  };
  std::vector<f64> sum_short(pixels.size() * 3, 0.0), sum_long(pixels.size() * 3, 0.0);
  u64 flat_wrong = 0, at_sum = 0, at_low = 0, at_neither = 0;
  f64 flat_worst = 0.0;
  Vector<f32> light;
  for (u32 f = 0; f < k_two_frames; ++f) {
    REQUIRE_MESSAGE(rig.light_of(at(f), light), rig.error);
    REQUIRE(light.size() == off.size());
    for (size_t k = 0; k < pixels.size(); ++k) {
      const TwoPixel& t = pixels[k];
      for (u32 ch = 0; ch < 3; ++ch) {
        const f64 base = static_cast<f64>(off[t.index + ch]);
        const f64 on = static_cast<f64>(light[t.index + ch]) - base;
        sum_long[k * 3 + ch] += on;
        if (f < k_two_short) sum_short[k * 3 + ch] += on;
        if (!t.varies) {
          // Both seen or both hidden: no variance, every frame the value itself.
          const f64 want = channel(t.mean, ch);
          const f64 err = std::fabs(on - want) / allowance(want, on + base, base);
          flat_worst = std::max(flat_worst, err);
          if (err > 1.0 && flat_wrong++ < 8) {
            MESSAGE("frame " << f << " pixel " << t.index / 3 << " channel " << ch << ": " << on
                             << " against " << want);
          }
          continue;
        }
        // One hidden: one of the estimator's two outcomes, S or the low one.
        const f64 s = channel(t.sum, ch), l = channel(t.low, ch);
        const bool near_s = std::fabs(on - s) <= allowance(s, on + base, base);
        const bool near_l = std::fabs(on - l) <= allowance(l, on + base, base);
        if (near_s) {
          ++at_sum;
        } else if (near_l) {
          ++at_low;
        } else if (at_neither++ < 8) {
          MESSAGE("frame " << f << " pixel " << t.index / 3 << " channel " << ch << ": " << on
                           << " is neither outcome, " << s << " or " << l);
        }
      }
    }
  }
  MESSAGE("no-variance pixels: worst at " << flat_worst << " of the allowance over "
                                          << k_two_frames << " frames");
  CHECK(flat_wrong == 0);
  // A single frame is S or the low outcome; both occur, which the unshadowed sum alone (every
  // frame S) and a value that traced no ray do not.
  MESSAGE("one-hidden pixel-channel-frames: " << at_sum << " at S, " << at_low
                                              << " at the low outcome, " << at_neither
                                              << " at neither");
  CHECK(at_neither == 0);
  CHECK(at_sum > 0);
  CHECK(at_low > 0);

  // The mean over N frames against Σ v L. The bound is the reference's own: the model's allowance
  // at S (each frame's outcome carries at most that) plus five standard deviations of a mean of N
  // independent choices, sd / sqrt(N) (over the few hundred pixel-channels held, a normal tail of
  // five deviations is under 1e-6 each). Worst measured: written below when the case runs.
  f64 worst_long = 0.0, worst_short = 0.0, z_long = 0.0, z_short = 0.0;
  f64 square_long = 0.0, square_short = 0.0;
  u64 held = 0, moved = 0;
  for (size_t k = 0; k < pixels.size(); ++k) {
    const TwoPixel& t = pixels[k];
    if (!t.varies) continue;
    for (u32 ch = 0; ch < 3; ++ch) {
      const f64 want = channel(t.shadowed, ch);
      const f64 sd = channel(t.deviation, ch);
      const f64 base = static_cast<f64>(off[t.index + ch]);
      const f64 s = channel(t.sum, ch);
      const f64 m_long = sum_long[k * 3 + ch] / k_two_frames;
      const f64 m_short = sum_short[k * 3 + ch] / k_two_short;
      const f64 sd_long = sd / std::sqrt(static_cast<f64>(k_two_frames));
      const f64 sd_short = sd / std::sqrt(static_cast<f64>(k_two_short));
      const f64 e_long = std::fabs(m_long - want) / (allowance(s, s + base, base) + 5.0 * sd_long);
      const f64 e_short =
          std::fabs(m_short - want) / (allowance(s, s + base, base) + 5.0 * sd_short);
      worst_long = std::max(worst_long, e_long);
      worst_short = std::max(worst_short, e_short);
      if (sd > 0.0) {
        z_long = std::max(z_long, std::fabs(m_long - want) / sd_long);
        z_short = std::max(z_short, std::fabs(m_short - want) / sd_short);
      }
      square_long += (m_long - want) * (m_long - want);
      square_short += (m_short - want) * (m_short - want);
      ++held;
      if (std::fabs(m_long - m_short) > 1e-6 * (std::fabs(s) + 1e-6)) ++moved;
      CHECK(e_long <= 1.0);
      CHECK(e_short <= 1.0);
    }
  }
  const f64 rms_long = held > 0 ? std::sqrt(square_long / static_cast<f64>(held)) : 0.0;
  const f64 rms_short = held > 0 ? std::sqrt(square_short / static_cast<f64>(held)) : 0.0;
  MESSAGE("the mean of " << k_two_frames << " frames: worst at " << worst_long
                         << " of its bound, the farthest " << z_long << " deviations; of "
                         << k_two_short << ": " << worst_short << " and " << z_short
                         << "; rms from the shadowed sum " << rms_long << " against " << rms_short
                         << "; " << moved << " of " << held << " pixel-channels moved past "
                         << k_two_short << " frames");
  // The choice's period is longer than the frame bits' 64 (the world's clock seeds it as well):
  // the mean over 256 frames is not the mean over the first 64 again, and is nearer the sum.
  CHECK(moved * 10 >= held * 9);
  CHECK(rms_long < rms_short);
}

TEST_CASE("hit lamps: the bounce's first bounce in a closed box against the CPU's integral") {
  gfx::Device device;
  if (!open_device(device, true)) return;
  const test::TempDir dir("renderer_hit_lamps_box");
  Part walls;
  walls.quads = box_inward(k_box_lo, k_box_hi);
  walls.base = Vec3{0.5f, 0.5f, 0.5f};
  std::string room;
  REQUIRE(write_parts(dir, "box", {walls}, room));
  const FireDesc lamp = point_lamp(k_box_lamp, 1.5f);
  // The +x wall alone in view: its half-width at the eye's distance fills the width.
  const f64 aspect = static_cast<f64>(k_width) / k_height;
  const f32 fov_y = static_cast<f32>(2.0 * std::atan(1.9 / (3.95 * aspect)));
  const FrameDesc frame = look(k_box_eye, k_box_target, fov_y);
  const ScopedTunable mode("renderer.gi.mode", "bounce");
  const ScopedTunable fallback("renderer.gi.hit_fallback", "false");
  const ScopedTunable two_levels("renderer.gi.hit_two_levels", "true");  // R591: as it was measured
  const ScopedTunable shell("renderer.gi.shell_rays", "0");
  Vector<f32> got[3];
  for (u32 v = 0; v < 3; ++v) {
    const ScopedTunable hits("renderer.lights.hits", k_values[v]);
    Rig rig;
    if (!rig.build(device, room, ShadowMode::RayTraced, &lamp)) {
      REQUIRE_MESSAGE(rig.error.rfind("unavailable", 0) == 0, rig.error);
      MESSAGE("skipped: " << rig.error);
      return;
    }
    REQUIRE(rig.resolved.gi_mode == GiMode::Bounce);
    REQUIRE_MESSAGE(rig.light_after(frame, k_box_frames, got[v]), rig.error);
  }
  // One lamp and nothing between it and any wall: the shadowed value's one ray is never blocked,
  // so its estimate is the unshadowed sum, and the two pictures are the same bytes.
  CHECK(got[2] == got[1]);

  const hit_lamps_ref::Face faces[] = {
      {{-2, -2, -2}, {4, 0, 0}, {0, 0, 4}, {0, 1, 0}},
      {{-2, 2, -2}, {4, 0, 0}, {0, 0, 4}, {0, -1, 0}},
      {{-2, -2, -2}, {0, 4, 0}, {0, 0, 4}, {1, 0, 0}},
      {{2, -2, -2}, {0, 4, 0}, {0, 0, 4}, {-1, 0, 0}},
      {{-2, -2, -2}, {4, 0, 0}, {0, 4, 0}, {0, 0, 1}},
      {{-2, -2, 2}, {4, 0, 0}, {0, 4, 0}, {0, 0, -1}},
  };
  const hit_lamps_ref::Lamp ref = reference_lamp(lamp);
  const brdf_ref::Dvec3 e = brdf_ref::dvec3(k_box_eye);
  f64 worst = 0.0;
  u32 points = 0;
  for (const f64 y : {-1.0, 0.0, 1.0}) {
    for (const f64 z : {-1.2, 0.0, 1.2}) {
      const brdf_ref::Dvec3 x{2.0, y, z};
      const brdf_ref::Dvec3 nx{-1.0, 0.0, 0.0};
      const brdf_ref::Dvec3 irradiance = hit_lamps_ref::first_bounce_irradiance(
          x, nx, faces, 6, brdf_ref::splat(0.5), 1.0, ref, 64);
      brdf_ref::Surface s;
      s.position = x;
      s.normal = nx;
      s.view = brdf_ref::normalize(e - x);
      s.albedo = brdf_ref::splat(0.5);
      s.roughness = 1.0;
      const f64 n_dot_v = brdf_ref::dot(s.normal, s.view);
      const brdf_ref::Dvec3 weight =
          brdf_ref::env_albedo(s, n_dot_v) + brdf_ref::env_specular_of(s, n_dot_v);
      const brdf_ref::Dvec3 want = irradiance * (1.0 / brdf_ref::k_pi) * weight;
      // The pixels whose wall point lies within 10 cm of x: their mean, on and off.
      f64 sum = 0.0;
      u32 count = 0;
      for (u32 py = 0; py < k_height; ++py) {
        for (u32 px = 0; px < k_width; ++px) {
          const brdf_ref::Dvec3 d = pixel_ray(k_box_eye, k_box_target, fov_y, px, py);
          if (d.x <= 0.0) continue;
          const brdf_ref::Dvec3 w = e + d * ((2.0 - e.x) / d.x);
          if ((w.y - y) * (w.y - y) + (w.z - z) * (w.z - z) > 0.01) continue;
          const u32 i = (py * k_width + px) * 3 + 1;
          sum += static_cast<f64>(got[1][i]) - static_cast<f64>(got[0][i]);
          ++count;
        }
      }
      REQUIRE(count > 50);
      const f64 mean = sum / count;
      const f64 apart = std::fabs(mean - want.y) / want.y;
      worst = std::max(worst, apart);
      ++points;
      MESSAGE("wall point (2, " << y << ", " << z << "): the cache's first bounce " << mean
                                << " over " << count << " pixels, the integral's " << want.y
                                << " (E " << irradiance.y << "), " << apart * 100.0 << "% apart");
      // Measured on the RTX 5090, 2026-12-10: the nine points 0.09% to 0.68% apart
      // (the cache's settling and the reference's 64 x 64 midpoint cells); held at 2%,
      // three times the worst, which a lamp's light lost or doubled at the hit is far outside.
      CHECK(apart <= 0.02);
    }
  }
  MESSAGE("the box: " << points << " wall points, the worst " << worst * 100.0 << "% apart");
}

TEST_CASE("hit lamps: a scene with no lamp draws the same bytes at every value") {
  gfx::Device device;
  if (!open_device(device, true)) return;
  const test::TempDir dir("renderer_hit_lamps_none");
  std::string room;
  REQUIRE(write_mirror_room(dir, true, room));
  const FrameDesc frame = look(k_mirror_eye, k_mirror_target, k_mirror_fov);
  const ScopedTunable mode("renderer.gi.mode", "bounce");
  Vector<f32> got[3];
  for (u32 v = 0; v < 3; ++v) {
    const ScopedTunable hits("renderer.lights.hits", k_values[v]);
    Rig rig;
    // The stand-in's two point lights lead the array, as in every scene with no sky: a hit never
    // reads them (its sun and ambient stand for them), and no lamp means no bit.
    if (!rig.build(device, room, ShadowMode::RayTraced, nullptr, true)) {
      REQUIRE_MESSAGE(rig.error.rfind("unavailable", 0) == 0, rig.error);
      MESSAGE("skipped: " << rig.error);
      return;
    }
    CHECK((rig.renderer.resolve_diagnose() & gfx::k_resolve_diagnose_hit_lamps) == 0u);
    REQUIRE_MESSAGE(rig.light_after(frame, 8, got[v]), rig.error);
  }
  CHECK(got[1] == got[0]);
  CHECK(got[2] == got[0]);
}

TEST_CASE("hit lamps: the cascaded maps and a device without ray queries, the same bytes") {
  gfx::Device device;
  if (!open_device(device, false)) return;
  const test::TempDir dir("renderer_hit_lamps_maps");
  std::string room;
  REQUIRE(write_mirror_room(dir, true, room));
  const FrameDesc frame = look(k_mirror_eye, k_mirror_target, k_mirror_fov);
  const FireDesc lamp = point_lamp(k_mirror_lamp, 3.0f);
  std::vector<ShadowMode> modes{ShadowMode::Cascaded};
  if (!device.features().ray_query) modes.push_back(ShadowMode::Auto);  // the profile's own pick
  for (const ShadowMode shadows : modes) {
    Vector<f32> got[3];
    u32 made = 0;
    for (u32 v = 0; v < 3; ++v) {
      const ScopedTunable hits("renderer.lights.hits", k_values[v]);
      Rig rig;
      if (!rig.build(device, room, shadows, &lamp)) {
        REQUIRE_MESSAGE(rig.error.rfind("unavailable", 0) == 0, rig.error);
        MESSAGE("not available here: " << rig.error);
        break;
      }
      CHECK((rig.renderer.resolve_diagnose() & gfx::k_resolve_diagnose_hit_lamps) == 0u);
      REQUIRE_MESSAGE(rig.light_after(frame, 2, got[v]), rig.error);
      CHECK(rig.renderer.stats().lamp_lights == 1);
      ++made;
    }
    if (made < 3) continue;
    CHECK(got[1] == got[0]);
    CHECK(got[2] == got[0]);
  }
}

namespace {

void set_statistics_switch(const char* value) {
#if defined(_WIN32)
  (void)_putenv_s("ENGINE_PIPELINE_STATISTICS", value);
#else
  (void)setenv("ENGINE_PIPELINE_STATISTICS", value, 1);
#endif
}

// The switch as the case found it, put back when the case ends: its value, or unset.
struct StatisticsSwitchRestore {
  bool had = false;
  std::string value;
  StatisticsSwitchRestore() {
#if defined(_WIN32)
    char* found = nullptr;
    size_t length = 0;
    if (_dupenv_s(&found, &length, "ENGINE_PIPELINE_STATISTICS") == 0 && found != nullptr) {
      had = true;
      value = found;
    }
    std::free(found);
#else
    const char* found = std::getenv("ENGINE_PIPELINE_STATISTICS");
    had = found != nullptr;
    if (had) value = found;
#endif
  }
  ~StatisticsSwitchRestore() {
    if (had) {
      set_statistics_switch(value.c_str());
      return;
    }
#if defined(_WIN32)
    (void)_putenv_s("ENGINE_PIPELINE_STATISTICS", "");  // an empty value removes it on Windows
#else
    (void)unsetenv("ENGINE_PIPELINE_STATISTICS");
#endif
  }
  StatisticsSwitchRestore(const StatisticsSwitchRestore&) = delete;
  StatisticsSwitchRestore& operator=(const StatisticsSwitchRestore&) = delete;
};

// The statistics of the first pipeline made since `from` whose entry names `entry`.
const Vector<gfx::PipelineStatistic>* statistics_of(const Vector<gfx::PipelineCreation>& all,
                                                    size_t from, const char* entry) {
  for (u32 i = static_cast<u32>(from); i < all.size(); ++i) {
    if (all[i].entry.find(entry) != std::string::npos) return &all[i].statistics;
  }
  return nullptr;
}

bool same_statistics(const Vector<gfx::PipelineStatistic>& a,
                     const Vector<gfx::PipelineStatistic>& b) {
  if (a.size() != b.size()) return false;
  for (u32 i = 0; i < a.size(); ++i) {
    if (a[i].executable != b[i].executable || a[i].name != b[i].name || a[i].value != b[i].value)
      return false;
  }
  return true;
}

}  // namespace

TEST_CASE(
    "hit lamps: with the switch off the resolve's and the bounce's pipelines are the base's") {
  gfx::Device device;
  bool opened = false;
  {
    const StatisticsSwitchRestore restore;  // the value the case found, back once the device is made
    set_statistics_switch("1");
    opened = open_device(device, true);
  }
  if (!opened) return;
  const test::TempDir dir("renderer_hit_lamps_statistics");
  std::string room;
  REQUIRE(write_mirror_room(dir, true, room));
  const FireDesc lamp = point_lamp(k_mirror_lamp, 3.0f);
  const ScopedTunable mode("renderer.gi.mode", "bounce");
  // Four renderers of one device: the lamp's room off; the room with no lamp at unshadowed, whose
  // pipelines are made without the bit (no lamp to light a hit) and are the tree's without R347;
  // the lamp's room at unshadowed, with the bit; and (R361) the lamp's room at shadowed with the
  // scene's lights out (`scene_lights` off, engine-view's `--no-lights`), whose light array holds
  // no lamp, so the bit is not set and the pipelines are the base's again.
  struct Made {
    const char* value;
    bool lamp;
    bool lit;
    size_t from = 0;
  } made[] = {{"off", true, true, 0},
              {"unshadowed", false, true, 0},
              {"unshadowed", true, true, 0},
              {"shadowed", true, false, 0}};
  Vector<gfx::PipelineCreation> creations;
  for (Made& m : made) {
    gfx::pipeline_creations(device, creations);
    m.from = creations.size();
    const ScopedTunable hits("renderer.lights.hits", m.value);
    Rig rig;
    if (!rig.build(device, room, ShadowMode::RayTraced, m.lamp ? &lamp : nullptr, false, nullptr,
                   m.lit)) {
      REQUIRE_MESSAGE(rig.error.rfind("unavailable", 0) == 0, rig.error);
      MESSAGE("skipped: " << rig.error);
      return;
    }
    const bool bit = (rig.renderer.resolve_diagnose() & gfx::k_resolve_diagnose_hit_lamps) != 0u;
    CHECK(bit == (m.lamp && m.lit && std::string(m.value) != "off"));
  }
  gfx::pipeline_creations(device, creations);
  for (const char* entry : {"fs_resolve", "gi_sample_main"}) {
    const Vector<gfx::PipelineStatistic>* off = statistics_of(creations, made[0].from, entry);
    const Vector<gfx::PipelineStatistic>* base = statistics_of(creations, made[1].from, entry);
    const Vector<gfx::PipelineStatistic>* on = statistics_of(creations, made[2].from, entry);
    const Vector<gfx::PipelineStatistic>* out = statistics_of(creations, made[3].from, entry);
    REQUIRE_MESSAGE(off != nullptr, entry);
    REQUIRE_MESSAGE(base != nullptr, entry);
    REQUIRE_MESSAGE(on != nullptr, entry);
    REQUIRE_MESSAGE(out != nullptr, entry);
    if (off->empty()) {
      MESSAGE(
          "the driver reports no statistics (no VK_KHR_pipeline_executable_properties): the "
          "words alone held");
      return;
    }
    CHECK_MESSAGE(same_statistics(*off, *base), entry);
    CHECK_MESSAGE(same_statistics(*out, *off), entry);  // R361: the lights out, the base's
    // And the bit reaches the pipeline: with it, the driver compiles more.
    CHECK_MESSAGE(!same_statistics(*on, *off), entry);
    for (const gfx::PipelineStatistic& s : *on) {
      for (const gfx::PipelineStatistic& t : *off) {
        if (s.executable == t.executable && s.name == t.name && s.value != t.value) {
          MESSAGE(entry << " " << s.name << ": " << t.value << " off, "
                        << s.value << " with the lamps at its hits");
        }
      }
    }
  }
}

// R431 (`renderer.gi.diagnose`; frame-waits-on-the-card.md §20), here for the statistics' helpers
// above: each term out is another program of the bounce's sample to the driver, or its rung would
// time the pass against itself, and the fold and the resolve are the programs they were. Prints
// the sample's figures a word on this small room; the forest's are the page's.
TEST_CASE("gi diagnose: each term out is another sample program and no other pipeline's") {
  gfx::Device device;
  bool opened = false;
  {
    const StatisticsSwitchRestore restore;
    set_statistics_switch("1");
    opened = open_device(device, true);
  }
  if (!opened) return;
  const test::TempDir dir("renderer_gi_diagnose_statistics");
  std::string room;
  REQUIRE(write_mirror_room(dir, true, room));
  const ScopedTunable mode("renderer.gi.mode", "bounce");
  const u32 words[] = {0u,
                       gfx::k_gi_diagnose_shading,
                       gfx::k_gi_diagnose_material,
                       gfx::k_gi_diagnose_sun,
                       gfx::k_gi_diagnose_read,
                       gfx::k_gi_diagnose_shell};
  Vector<gfx::PipelineCreation> creations;
  Vector<size_t> from;
  for (const u32 word : words) {
    gfx::pipeline_creations(device, creations);
    from.push_back(creations.size());
    const std::string text = std::to_string(word);
    const ScopedTunable terms("renderer.gi.diagnose", text.c_str());
    Rig rig;
    if (!rig.build(device, room, ShadowMode::RayTraced, nullptr)) {
      REQUIRE_MESSAGE(rig.error.rfind("unavailable", 0) == 0, rig.error);
      MESSAGE("skipped: " << rig.error);
      return;
    }
  }
  gfx::pipeline_creations(device, creations);
  for (const char* entry : {"gi_sample_main", "gi_fold_main", "fs_resolve"}) {
    const Vector<gfx::PipelineStatistic>* whole = statistics_of(creations, from[0], entry);
    REQUIRE_MESSAGE(whole != nullptr, entry);
    if (whole->empty()) {
      MESSAGE("the driver reports no statistics (no VK_KHR_pipeline_executable_properties)");
      return;
    }
    const bool sample = std::string(entry) == "gi_sample_main";
    for (u32 i = 1; i < from.size(); ++i) {
      INFO(std::string(entry) << ", word " << words[i]);
      const Vector<gfx::PipelineStatistic>* out = statistics_of(creations, from[i], entry);
      REQUIRE(out != nullptr);
      CHECK(same_statistics(*out, *whole) == !sample);
      if (!sample) continue;
      for (const gfx::PipelineStatistic& s : *out) {
        for (const gfx::PipelineStatistic& t : *whole) {
          if (s.executable == t.executable && s.name == t.name && s.value != t.value) {
            MESSAGE("word " << words[i] << ", " << s.name << ": " << t.value << " whole, "
                            << s.value << " without the term");
          }
        }
      }
    }
  }
}

// R361 (renderer.md, "What a traced hit is lit by"): the hits' lamp walk and the shadow rays' cap
// are compiled in from the lights the renderer will load, so a launch with the scene's lights out
// (`scene_lights` off, `--no-lights`) compiles neither. Off any device, through the early compile's
// prediction, which asks the renderer's own two functions with the same settings: seven lamps (two
// leading lights and seven pass the default's eight rays) and, apart, one prop carrying a lamp,
// each setting both bits lit and neither out. The GPU half is the statistics case above.
TEST_CASE("hit lamps: a launch with the scene's lights out compiles neither lamp walk") {
  const ScopedTunable hits("renderer.lights.hits", "shadowed");
  const ScopedTunable rays("renderer.shadow.light_rays", "8");
  SceneDesc lamps;
  for (u32 k = 0; k < 7; ++k)
    lamps.lamps.push_back(point_lamp(Vec3{static_cast<f32>(k), 2.0f, 0.0f}, 1.0f));
  SceneDesc prop;
  prop.props.emplace_back();
  prop.props.back().lamp = point_lamp(Vec3{0.0f, 2.0f, 0.0f}, 1.0f);
  for (const SceneDesc* desc : {&lamps, &prop}) {
    ResolvedSettings resolved;
    resolved.shadows = true;  // the traced shadows, not `direct`
    resolved.settings.scene_lights = true;
    const ResolveVariant lit = predict_resolve_variant(*desc, resolved, gfx::Format::R8G8B8A8Unorm);
    CHECK(lit.light_cap);
    CHECK((lit.diagnose & gfx::k_resolve_diagnose_hit_lamps) != 0u);
    resolved.settings.scene_lights = false;
    const ResolveVariant out = predict_resolve_variant(*desc, resolved, gfx::Format::R8G8B8A8Unorm);
    CHECK_FALSE(out.light_cap);
    CHECK((out.diagnose & gfx::k_resolve_diagnose_hit_lamps) == 0u);
    // Everything else the variant says is the same: only the lights' reading moved.
    ResolveVariant same = out;
    same.light_cap = lit.light_cap;
    same.diagnose = lit.diagnose;
    CHECK(same == lit);
  }
}

// R361, the renderer's own half: `SceneRenderer::create` reads its loaded scene's lights through
// `scene_light_bits`' `SceneData` form, and the prediction above the file through the `SceneDesc`
// one. Off any device, the loaded form of the same seven lamps and of the prop's lamp: both bits
// with the lights in and neither out, the cap and the hits' lamps each as the prediction reads
// them, so a create that read the cap from the file with the lights out (drawing the same bytes and
// missing its early pipeline) fails here (renderer.md, "What a traced hit is lit by").
TEST_CASE("hit lamps: the renderer reads its loaded scene's lights as the early compile does") {
  const ScopedTunable hits("renderer.lights.hits", "shadowed");
  const ScopedTunable rays("renderer.shadow.light_rays", "8");
  SceneDesc lamps_file;
  SceneData lamps_loaded;
  for (u32 k = 0; k < 7; ++k) {
    lamps_file.lamps.push_back(point_lamp(Vec3{static_cast<f32>(k), 2.0f, 0.0f}, 1.0f));
    lamps_loaded.lamps.push_back(lamps_file.lamps.back());
  }
  SceneDesc prop_file;
  prop_file.props.emplace_back();
  prop_file.props.back().lamp = point_lamp(Vec3{0.0f, 2.0f, 0.0f}, 1.0f);
  SceneData prop_loaded;
  prop_loaded.props.push_back(prop_file.props.back());
  const std::pair<const SceneDesc*, const SceneData*> scenes[] = {{&lamps_file, &lamps_loaded},
                                                                  {&prop_file, &prop_loaded}};
  for (const auto& [file, loaded] : scenes) {
    for (const bool scene_lights : {true, false}) {
      CAPTURE(scene_lights);
      ResolvedSettings resolved;
      resolved.shadows = true;  // the traced shadows, not `direct`
      resolved.settings.scene_lights = scene_lights;
      const SceneLightBits bits = scene_light_bits(resolved, *loaded);
      CHECK(bits.light_cap == scene_lights);
      CHECK(bits.hit_lamps == (scene_lights ? gfx::k_resolve_diagnose_hit_lamps : 0u));
      const ResolveVariant predicted =
          predict_resolve_variant(*file, resolved, gfx::Format::R8G8B8A8Unorm);
      CHECK(bits.light_cap == predicted.light_cap);
      CHECK(bits.hit_lamps == (predicted.diagnose & gfx::k_resolve_diagnose_hit_lamps));
    }
  }
}
