// **The reference path tracer lights the frame's fires and lamps** (roadmap R346;
// docs/subsystems/renderer.md, "Reference renderer"; docs/experiments/line-light-grounding.md,
// "Stage 2"). The path tracer reads the fires and then the lamps where the frame uploaded them for
// the resolve, from the first fire as a traced hit does (R347), and takes each by the resolve's own
// `light_sample` and BSDF, every one a vertex with a ray each (the default) or one a vertex chosen
// by its unshadowed light (`ReferenceSettings::one_lamp`). Held here, with no bounce (`max_bounces`
// 0: the direct light alone) and the pixel's centre (so the default's every sample is the same
// number and one sample is the converged value), against `brdf_reference.h`'s model in double
// through `hit_lamps_reference.h`:
//  - one point lamp over a grey plane;
//  - one fire over the plane, its light as the frame burns it at the reference's clock (the one
//    case that holds the fire being read: an address that skips it fails here);
//  - one spot: inside its inner cone, through its falloff, and nothing moved past its outer cone;
//  - two lamps and a slab hiding one of them from part of the floor, behind the stand-in's leading
//    lights and a fire in both pictures: the shadowed pixel is the model with that lamp removed,
//    and the address the frame gives skips the leading lights (not that it starts at the fire,
//    which is the fire case's);
//  - the resolve against the path tracer on three lamps and the slab, and the one-lamp estimator's
//    mean over 256 samples against the every-lamp value within five standard deviations of that
//    mean (the variance its choice has, computed from the model);
//  - with no fire and no lamp both estimators give the same picture, and a fire and a lamp the
//    frame does not light (`scene_lights` off) give the picture of none;
//  - a floor under a clear coat (R469): a lamp on it by the resolve, the path tracer and the model,
//    and, the one case here that takes a bounce, the floor under a white sky against the model's
//    integral, which is what holds the coat's draw and its weight on a device.
// No case holds a lamp past the first vertex, a globe's radius, foliage or a sky.
// Every case needs the reference, which needs cluster acceleration structures and ray queries; a
// device without them (the vertex path's tier) skips with the reason.

#include "test_device.h"

#include <domain/gfx/device.h>
#include <foundation/io/vfs.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/fire.h>
#include <systems/renderer/gpu_scene.h>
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
#include <hit_lamps_reference.h>
#include <string>
#include <utility>
#include <vector>

using namespace engine;
using namespace engine::renderer;

namespace {

constexpr u32 k_width = 128;
constexpr u32 k_height = 96;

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

// The quads' material as glTF writes it, and the extensions the file says it uses.
struct QuadMaterial {
  std::string json =
      "{\"name\":\"grey\",\"pbrMetallicRoughness\":{\"baseColorFactor\":[0.5,0.5,0.5,1],"
      "\"metallicFactor\":0,\"roughnessFactor\":0.5}}";
  std::string used;
};

// One glTF mesh of quads of one material, grey (albedo 0.5, roughness 0.5, dielectric) unless given:
// the floor, and the slab when there is one.
bool write_quads(const test::TempDir& dir, const std::string& name, const std::vector<Quad>& quads,
                 std::string& gltf_path, const QuadMaterial& material = {}) {
  std::string bytes;
  const auto n = [](u64 v) { return std::to_string(v); };
  const u32 vertices = static_cast<u32>(quads.size()) * 4;
  const u32 indices = static_cast<u32>(quads.size()) * 6;
  for (const Quad& q : quads) {
    const bool flip = dot(cross(q.u, q.v), q.normal) < 0.0f;
    const Vec3 a = flip ? q.v : q.u;
    const Vec3 b = flip ? q.u : q.v;
    for (const Vec3& c : {q.centre - a - b, q.centre + a - b, q.centre + a + b, q.centre - a + b}) {
      put_f32(bytes, c.x);
      put_f32(bytes, c.y);
      put_f32(bytes, c.z);
    }
  }
  for (const Quad& q : quads) {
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
  for (u32 q = 0; q < quads.size(); ++q) {
    const u32 first = q * 4;
    for (const u32 i : {first, first + 1, first + 2, first, first + 2, first + 3})
      put_u32(bytes, i);
  }
  const u64 vec3_bytes = u64{vertices} * 12;
  const u64 uv_bytes = u64{vertices} * 8;
  const std::string views =
      "{\"buffer\":0,\"byteOffset\":0,\"byteLength\":" + n(vec3_bytes) +
      "},{\"buffer\":0,\"byteOffset\":" + n(vec3_bytes) + ",\"byteLength\":" + n(vec3_bytes) +
      "},{\"buffer\":0,\"byteOffset\":" + n(2 * vec3_bytes) + ",\"byteLength\":" + n(uv_bytes) +
      "},{\"buffer\":0,\"byteOffset\":" + n(2 * vec3_bytes + uv_bytes) +
      ",\"byteLength\":" + n(u64{indices} * 4) + "}";
  const std::string accessors =
      "{\"bufferView\":0,\"componentType\":5126,\"count\":" + n(vertices) +
      ",\"type\":\"VEC3\",\"min\":[-7,-1,-5],\"max\":[7,2,8]},{\"bufferView\":1,"
      "\"componentType\":5126,\"count\":" +
      n(vertices) +
      ",\"type\":\"VEC3\"},{\"bufferView\":2,\"componentType\":5126,\"count\":" + n(vertices) +
      ",\"type\":\"VEC2\"},{\"bufferView\":3,\"componentType\":5125,\"count\":" + n(indices) +
      ",\"type\":\"SCALAR\"}";
  const std::string bin = dir.file(name + ".bin");
  if (io::write_file(bin, bytes) != io::Status::Ok) return false;
  const std::string json =
      "{\"asset\":{\"version\":\"2.0\"}," + material.used +
      "\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0,\"name\":\"floor\"}],\"meshes\":[{\"name\":\"floor\",\"primitives\":"
      "[{\"attributes\":{\"POSITION\":0,\"NORMAL\":1,\"TEXCOORD_0\":2},\"indices\":3,"
      "\"material\":0}]}],\"materials\":[" +
      material.json +
      "],"
      "\"buffers\":[{\"byteLength\":" +
      n(bytes.size()) + ",\"uri\":\"" + name + ".bin\"}],\"bufferViews\":[" + views +
      "],\"accessors\":[" + accessors + "]}";
  gltf_path = dir.file(name + ".gltf");
  return io::write_file(gltf_path, json) == io::Status::Ok;
}

constexpr f64 k_albedo = 0.5;
constexpr f64 k_roughness = 0.5;

// The floor, y = 0, x in [-6, 6] and z in [-4.5, 7.5]; the slab is a closed box over its middle.
const Vec3 k_floor_centre{0.0f, 0.0f, 1.5f};
const brdf_ref::Dvec3 k_slab_lo{-1.6, 1.0, 0.6};
const brdf_ref::Dvec3 k_slab_hi{-0.4, 1.1, 1.8};
const Vec3 k_eye{0.0f, 4.0f, -3.0f};
const Vec3 k_target{0.0f, 0.0f, 1.5f};
const f32 k_fov = 60.0f * k_pi / 180.0f;

std::vector<Quad> scene_quads(bool slab) {
  std::vector<Quad> quads = {
      {k_floor_centre, Vec3{6.0f, 0.0f, 0.0f}, Vec3{0.0f, 0.0f, 6.0f}, Vec3{0.0f, 1.0f, 0.0f}}};
  if (slab) {
    const Vec3 lo{static_cast<f32>(k_slab_lo.x), static_cast<f32>(k_slab_lo.y),
                  static_cast<f32>(k_slab_lo.z)};
    const Vec3 hi{static_cast<f32>(k_slab_hi.x), static_cast<f32>(k_slab_hi.y),
                  static_cast<f32>(k_slab_hi.z)};
    const Vec3 c = (lo + hi) * 0.5f;
    const Vec3 h = (hi - lo) * 0.5f;
    // Outward faces of the closed box.
    quads.push_back({Vec3{c.x, lo.y, c.z}, Vec3{h.x, 0, 0}, Vec3{0, 0, h.z}, Vec3{0, -1, 0}});
    quads.push_back({Vec3{c.x, hi.y, c.z}, Vec3{h.x, 0, 0}, Vec3{0, 0, h.z}, Vec3{0, 1, 0}});
    quads.push_back({Vec3{lo.x, c.y, c.z}, Vec3{0, h.y, 0}, Vec3{0, 0, h.z}, Vec3{-1, 0, 0}});
    quads.push_back({Vec3{hi.x, c.y, c.z}, Vec3{0, h.y, 0}, Vec3{0, 0, h.z}, Vec3{1, 0, 0}});
    quads.push_back({Vec3{c.x, c.y, lo.z}, Vec3{h.x, 0, 0}, Vec3{0, h.y, 0}, Vec3{0, 0, -1}});
    quads.push_back({Vec3{c.x, c.y, hi.z}, Vec3{h.x, 0, 0}, Vec3{0, h.y, 0}, Vec3{0, 0, 1}});
  }
  return quads;
}

FireDesc point_lamp(Vec3 at, f32 intensity, Vec3 color) {
  FireDesc lamp;
  lamp.lamp = true;
  lamp.name = "lamp";
  lamp.position = WorldPos{static_cast<f64>(at.x), static_cast<f64>(at.y), static_cast<f64>(at.z)};
  lamp.intensity = intensity;  // the stand-in's units
  lamp.color = color;
  lamp.reach_m = 9.0f;
  lamp.radius_m = 0.0f;
  return lamp;
}

FireDesc spot_lamp(Vec3 at, f32 intensity, Vec3 color, Vec3 axis, f32 inner_deg, f32 outer_deg) {
  FireDesc lamp = point_lamp(at, intensity, color);
  lamp.direction = normalize(axis);
  lamp.cos_inner = std::cos(inner_deg * k_pi / 180.0f);
  lamp.cos_outer = std::cos(outer_deg * k_pi / 180.0f);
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

// A fire standing on the floor with no flicker and no smoke: its light a point at
// `k_fire_light_height` of its height, which is tall here so the light stands over the floor.
FireDesc floor_fire(Vec3 at, f32 intensity) {
  FireDesc fire;
  fire.name = "fire";
  fire.position = WorldPos{static_cast<f64>(at.x), static_cast<f64>(at.y), static_cast<f64>(at.z)};
  fire.radius_m = 0.2f;
  fire.height_m = 4.0f;
  fire.intensity = intensity;  // the stand-in's units
  fire.flicker = 0.0f;
  fire.smoke_density = 0.0f;
  return fire;
}

// The fire's light as the frame burns it at the reference's clock (zero), for the model.
hit_lamps_ref::Lamp reference_fire(const FireDesc& fire) {
  const FrameFire f = burn_fire(fire, fire.position, 1.0f, 0.0);
  hit_lamps_ref::Lamp out;
  out.position = brdf_ref::Dvec3{
      f.base.x, f.base.y + static_cast<f64>(k_fire_light_height * f.height_m), f.base.z};
  out.color = brdf_ref::dvec3(f.color);
  out.intensity = static_cast<f64>(f.intensity);
  out.reach = static_cast<f64>(f.reach_m);
  out.spot = false;
  return out;
}

// A device that can run a reference, or a skip with the reason.
bool open_device(gfx::Device& device) {
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("skipped: no Vulkan device: " << error);
    return false;
  }
  if (!device.features().buffer_int64_atomics) {
    MESSAGE("skipped: no 64-bit buffer atomics");
    return false;
  }
  if (!device.features().cluster_acceleration_structure || !device.features().ray_query) {
    MESSAGE("skipped here: " << unavailable_reason(RenderAvailability::NoAccelerationStructures,
                                                   device));
    return false;
  }
  return true;
}

FrameDesc look() {
  FrameDesc frame;
  frame.camera.position =
      WorldPos{static_cast<f64>(k_eye.x), static_cast<f64>(k_eye.y), static_cast<f64>(k_eye.z)};
  frame.camera.target = WorldPos{static_cast<f64>(k_target.x), static_cast<f64>(k_target.y),
                                 static_cast<f64>(k_target.z)};
  frame.camera.fov_y = k_fov;
  frame.camera.znear = 0.02f;
  return frame;
}

// The pixel's ray, as look_at and the projection lay it out (row 0 the top; lamp_tests.cpp's).
brdf_ref::Dvec3 pixel_ray(u32 px, u32 py) {
  const Vec3 f = normalize(k_target - k_eye);
  const Vec3 s = normalize(cross(f, Vec3{0.0f, 1.0f, 0.0f}));
  const Vec3 u = cross(s, f);
  const f64 t = std::tan(0.5 * static_cast<f64>(k_fov));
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

// **The band at a shadow's edge**: a lamp is held seen or hidden only where the segment to it meets
// the slab grown by 5 cm and the slab shrunk by 5 cm alike; between them the pixel is left out.
constexpr f64 k_band_m = 0.05;

struct Rig {
  SceneData data;
  ResolvedSettings resolved;
  GpuScene scene;
  SceneRenderer renderer;
  ReferenceRenderer reference;
  std::string error;

  bool build(const gfx::Device& device, const std::string& gltf, const std::vector<FireDesc>& lamps,
             bool stand_in_lights = false, bool scene_lights = true,
             const std::vector<FireDesc>& fires = {}) {
    SceneDesc desc;
    desc.meshes.push_back(gltf);
    desc.cache = false;
    if (!load_scene(desc, data, error)) return false;
    for (const FireDesc& lamp : lamps)
      data.lamps.push_back(lamp);
    for (const FireDesc& fire : fires)
      data.fires.push_back(fire);
    RenderSettings settings;
    settings.shadows = ShadowMode::RayTraced;
    settings.lights = stand_in_lights;
    settings.scene_lights = scene_lights;
    settings.dither = false;
    resolve_settings(settings, device.features(), &data, resolved);
    const RenderAvailability availability = check_availability(resolved, device.features());
    if (availability != RenderAvailability::Ok) {
      error = "unavailable: " + unavailable_reason(availability, device);
      return false;
    }
    if (!reference_available(resolved, device, &error)) {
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
    return reference.create(device, scene, renderer, {}, &error);
  }

  // The path tracer's direct light (no bounce) at the pixels' centres.
  bool direct(u32 spp, bool one_lamp, ReferenceFrame& out) {
    ReferenceSettings settings;
    settings.spp = spp;
    settings.batch = spp < 64 ? spp : 64;
    settings.max_bounces = 0;
    settings.pixel_center = true;
    settings.one_lamp = one_lamp;
    settings.seed = 11;
    return reference.render(look().camera, settings, out, &error);
  }

  // The resolve's linear light of one frame.
  bool resolve_light(Vector<f32>& out) {
    CaptureChannels channels;
    channels.color = false;
    channels.light = true;
    CapturedFrame shot;
    if (!renderer.capture(look(), channels, shot, &error)) return false;
    out = std::move(shot.light);
    return true;
  }
};

// A rig, or a skip: `false` with a message where the reference is not available here.
bool build_or_skip(Rig& rig, const gfx::Device& device, const std::string& gltf,
                   const std::vector<FireDesc>& lamps, bool stand_in_lights = false,
                   bool scene_lights = true, const std::vector<FireDesc>& fires = {}) {
  if (rig.build(device, gltf, lamps, stand_in_lights, scene_lights, fires)) return true;
  REQUIRE_MESSAGE(rig.error.rfind("unavailable", 0) == 0, rig.error);
  MESSAGE("skipped: " << rig.error);
  return false;
}

// A floor pixel the model can stand for: where the pixel's ray meets the floor (not the slab, nor
// near it seen from the eye), away from the floor's edges.
bool floor_point(u32 px, u32 py, bool slab, brdf_ref::Dvec3& p, brdf_ref::Dvec3& view) {
  const brdf_ref::Dvec3 e = brdf_ref::dvec3(k_eye);
  const brdf_ref::Dvec3 d = pixel_ray(px, py);
  if (d.y >= -1e-3) return false;
  const f64 tf = -e.y / d.y;
  p = e + d * tf;
  if (std::fabs(p.x) > 5.8 || p.z < -4.3 || p.z > 7.3) return false;
  if (slab && segment_meets_box(e, d, tf, grown(k_slab_lo, -k_band_m), grown(k_slab_hi, k_band_m)))
    return false;
  view = d * -1.0;
  return true;
}

// Whether the lamp is seen from the floor point past the slab: 1 seen, 0 hidden, -1 in the band.
int lamp_seen(brdf_ref::Dvec3 p, const hit_lamps_ref::Lamp& lamp, bool slab) {
  if (!slab) return 1;
  const brdf_ref::Dvec3 to = lamp.position - p;
  const f64 dist = std::sqrt(brdf_ref::dot(to, to));
  const brdf_ref::Dvec3 l = to * (1.0 / dist);
  const bool wide =
      segment_meets_box(p, l, dist, grown(k_slab_lo, -k_band_m), grown(k_slab_hi, k_band_m));
  const bool narrow =
      segment_meets_box(p, l, dist, grown(k_slab_lo, k_band_m), grown(k_slab_hi, -k_band_m));
  if (wide != narrow) return -1;
  return narrow ? 0 : 1;
}

// The floor's unshadowed radiance towards the eye from one lamp (`brdf_reference.h`'s `direct`).
brdf_ref::Dvec3 floor_term(brdf_ref::Dvec3 p, const hit_lamps_ref::Lamp& lamp) {
  return hit_lamps_ref::lit_radiance(brdf_ref::splat(k_albedo), k_roughness, 0.0, p,
                                     brdf_ref::Dvec3{0.0, 1.0, 0.0}, brdf_ref::dvec3(k_eye), lamp);
}

f64 channel(brdf_ref::Dvec3 v, u32 ch) { return ch == 0 ? v.x : (ch == 1 ? v.y : v.z); }

// The reference frame's linear radiance at a pixel, a channel.
f64 hdr(const ReferenceFrame& frame, u32 px, u32 py, u32 ch) {
  return static_cast<f64>(frame.hdr[(py * frame.width + px) * 4 + ch]);
}

// 2% and 0.002, as lamp_tests.cpp's floor and the reference's other lamp cases hold the model.
f64 allowance(f64 want) { return std::fabs(want) * 0.02 + 2e-3; }

}  // namespace

TEST_CASE("reference lamps: one point lamp over a plane against the model in double") {
  gfx::Device device;
  if (!open_device(device)) return;
  const test::TempDir dir("renderer_reference_lamps_point");
  std::string gltf;
  REQUIRE(write_quads(dir, "floor", scene_quads(false), gltf));
  const FireDesc lamp = point_lamp(Vec3{0.3f, 2.5f, 1.5f}, 3.0f, Vec3{1.0f, 1.0f, 1.0f});
  Rig with;
  if (!build_or_skip(with, device, gltf, {lamp})) return;
  Rig without;
  if (!build_or_skip(without, device, gltf, {})) return;
  ReferenceFrame on, off, chosen;
  REQUIRE_MESSAGE(with.direct(1, false, on), with.error);
  REQUIRE_MESSAGE(without.direct(1, false, off), without.error);
  REQUIRE_MESSAGE(with.direct(1, true, chosen), with.error);
  CHECK(with.renderer.stats().lamp_lights == 1);
  CHECK(without.renderer.stats().lamp_lights == 0);
  // One lamp: the one-lamp estimator chooses it with probability 1 and weights it by W / w, which
  // is 1 to the GPU's division (2.5 ulp in Vulkan's precision rules, not IEEE's exact x / x), so
  // the two pictures agree to a few ulp rather than to the byte.
  REQUIRE(on.hdr.size() == chosen.hdr.size());
  f64 worst_ulp = 0.0;
  for (u32 i = 0; i < static_cast<u32>(on.hdr.size()); ++i) {
    const f64 a = static_cast<f64>(on.hdr[i]);
    const f64 b = static_cast<f64>(chosen.hdr[i]);
    worst_ulp = std::max(worst_ulp, std::fabs(a - b) / (std::fabs(a) * 1.1920929e-7 + 1e-30));
  }
  MESSAGE("one lamp against every lamp: at worst " << worst_ulp << " ulp");
  CHECK(worst_ulp <= 4.0);
  const hit_lamps_ref::Lamp ref = reference_lamp(lamp);
  u32 checked = 0;
  f64 worst = 0.0;
  for (u32 py = 1; py < k_height; py += 2) {
    for (u32 px = 1; px < k_width; px += 2) {
      brdf_ref::Dvec3 p, view;
      if (!floor_point(px, py, false, p, view)) continue;
      const brdf_ref::Dvec3 want = floor_term(p, ref);
      for (u32 ch = 0; ch < 3; ++ch) {
        const f64 got = hdr(on, px, py, ch) - hdr(off, px, py, ch);
        const f64 err = std::fabs(got - channel(want, ch)) / allowance(channel(want, ch));
        worst = std::max(worst, err);
        if (err > 1.0) {
          MESSAGE("pixel " << px << "," << py << " channel " << ch << ": " << got
                           << " against the model's " << channel(want, ch));
        }
        CHECK(err <= 1.0);
      }
      ++checked;
    }
  }
  MESSAGE(checked << " floor pixels held, the worst at " << worst << " of the allowance");
  CHECK(checked > 1000);
}

TEST_CASE("reference lamps: one fire over a plane against the model in double") {
  gfx::Device device;
  if (!open_device(device)) return;
  const test::TempDir dir("renderer_reference_lamps_fire");
  std::string gltf;
  REQUIRE(write_quads(dir, "floor", scene_quads(false), gltf));
  const FireDesc fire = floor_fire(Vec3{1.5f, 0.0f, 3.0f}, 3.0f);
  Rig with;
  if (!build_or_skip(with, device, gltf, {}, false, true, {fire})) return;
  Rig without;
  if (!build_or_skip(without, device, gltf, {})) return;
  ReferenceFrame on, off;
  REQUIRE_MESSAGE(with.direct(1, false, on), with.error);
  REQUIRE_MESSAGE(without.direct(1, false, off), without.error);
  CHECK(with.renderer.stats().fire_lights == 1);
  CHECK(with.renderer.stats().lamp_lights == 0);
  const hit_lamps_ref::Lamp ref = reference_fire(fire);
  // This case holds the fire being read at all: an address past it (the line in `record_frame`
  // without `- stats_.fire_lights`) reads the slot behind the frame's one light, a zero record that
  // lights nothing, and every pixel here falls short of the fire's term.
  // The flame's column, which no pixel is held through.
  const brdf_ref::Dvec3 flame_lo{1.5 - 0.2 - k_band_m, 0.0, 3.0 - 0.2 - k_band_m};
  const brdf_ref::Dvec3 flame_hi{1.5 + 0.2 + k_band_m, 4.0 + k_band_m, 3.0 + 0.2 + k_band_m};
  u32 checked = 0;
  f64 worst = 0.0;
  for (u32 py = 1; py < k_height; py += 2) {
    for (u32 px = 1; px < k_width; px += 2) {
      brdf_ref::Dvec3 p, view;
      if (!floor_point(px, py, false, p, view)) continue;
      const brdf_ref::Dvec3 e = brdf_ref::dvec3(k_eye);
      const brdf_ref::Dvec3 to = p - e;
      const f64 dist = std::sqrt(brdf_ref::dot(to, to));
      if (segment_meets_box(e, to * (1.0 / dist), dist, flame_lo, flame_hi)) continue;
      const brdf_ref::Dvec3 want = floor_term(p, ref);
      for (u32 ch = 0; ch < 3; ++ch) {
        const f64 got = hdr(on, px, py, ch) - hdr(off, px, py, ch);
        const f64 err = std::fabs(got - channel(want, ch)) / allowance(channel(want, ch));
        worst = std::max(worst, err);
        if (err > 1.0) {
          MESSAGE("pixel " << px << "," << py << " channel " << ch << ": " << got
                           << " against the model's " << channel(want, ch));
        }
        CHECK(err <= 1.0);
      }
      ++checked;
    }
  }
  MESSAGE(checked << " floor pixels held, the worst at " << worst << " of the allowance");
  CHECK(checked > 1000);
}

TEST_CASE("reference lamps: a spot inside its cone, across its edge, and outside") {
  gfx::Device device;
  if (!open_device(device)) return;
  const test::TempDir dir("renderer_reference_lamps_spot");
  std::string gltf;
  REQUIRE(write_quads(dir, "floor", scene_quads(false), gltf));
  const FireDesc lamp = spot_lamp(Vec3{0.0f, 2.5f, 1.5f}, 4.0f, Vec3{1.0f, 0.82f, 0.58f},
                                  Vec3{0.0f, -1.0f, 0.0f}, 20.0f, 35.0f);
  Rig with;
  if (!build_or_skip(with, device, gltf, {lamp})) return;
  Rig without;
  if (!build_or_skip(without, device, gltf, {})) return;
  ReferenceFrame on, off;
  REQUIRE_MESSAGE(with.direct(1, false, on), with.error);
  REQUIRE_MESSAGE(without.direct(1, false, off), without.error);
  const hit_lamps_ref::Lamp ref = reference_lamp(lamp);
  u32 inner = 0, falloff = 0, outside = 0;
  f64 worst = 0.0;
  for (u32 py = 1; py < k_height; py += 2) {
    for (u32 px = 1; px < k_width; px += 2) {
      brdf_ref::Dvec3 p, view;
      if (!floor_point(px, py, false, p, view)) continue;
      const brdf_ref::Dvec3 l = brdf_ref::normalize(ref.position - p);
      const f64 c = brdf_ref::dot(l * -1.0, ref.axis);
      if (c < ref.cos_outer - 0.01) {
        // Past the outer cone the lamp adds nothing and spends no ray: the bytes of no lamp.
        for (u32 ch = 0; ch < 3; ++ch)
          CHECK(hdr(on, px, py, ch) == hdr(off, px, py, ch));
        ++outside;
        continue;
      }
      if (c >= ref.cos_inner) {
        ++inner;
      } else if (c > ref.cos_outer + 0.01) {
        ++falloff;
      } else {
        continue;  // a margin of 0.01 in the cosine at the cone's end
      }
      const brdf_ref::Dvec3 want = floor_term(p, ref);
      for (u32 ch = 0; ch < 3; ++ch) {
        const f64 got = hdr(on, px, py, ch) - hdr(off, px, py, ch);
        const f64 err = std::fabs(got - channel(want, ch)) / allowance(channel(want, ch));
        worst = std::max(worst, err);
        CHECK(err <= 1.0);
      }
    }
  }
  MESSAGE(inner << " pixels inside the inner cone, " << falloff << " in its falloff, " << outside
                << " past the outer, the worst at " << worst << " of the allowance");
  CHECK(inner > 20);
  CHECK(falloff > 20);
  CHECK(outside > 100);
}

namespace {

// The slab over the floor and two lamps, the first behind it from part of the floor. With `casts`
// false (R464; renderer.md, "A lamp that casts no shadow") the first casts no shadow, and the model
// is the one with that lamp's shadow term taken out.
void lamp_behind_slab(bool casts) {
  gfx::Device device;
  if (!open_device(device)) return;
  const test::TempDir dir("renderer_reference_lamps_slab");
  std::string gltf;
  REQUIRE(write_quads(dir, "slab", scene_quads(true), gltf));
  std::vector<FireDesc> lamps = {
      point_lamp(Vec3{-1.0f, 2.2f, 1.2f}, 3.0f, Vec3{1.0f, 0.82f, 0.58f}),
      point_lamp(Vec3{1.4f, 2.0f, 2.4f}, 2.0f, Vec3{0.45f, 0.7f, 1.0f})};
  lamps[0].shadow = casts;
  // Both pictures carry the stand-in's two leading lights and one fire, at the same frame and the
  // same clock, so their difference is the lamps' alone. It holds an address that does not skip the
  // leading lights, and, with the address at the fire, a count that leaves the fire out (the
  // difference becomes the fire and the first lamp). It does not hold the fire itself: an address
  // that skips the fire, with or without the fire in the count, reads the two lamps and then slots
  // past the frame's lights, which `record_frame` never writes and a fresh device holds at zero,
  // and a zero record lights nothing. That the fire is read at all is the fire case's.
  const std::vector<FireDesc> fires = {floor_fire(Vec3{3.5f, 0.0f, 5.5f}, 1.0f)};
  Rig with;
  if (!build_or_skip(with, device, gltf, lamps, true, true, fires)) return;
  Rig without;
  if (!build_or_skip(without, device, gltf, {}, true, true, fires)) return;
  ReferenceFrame on, off;
  REQUIRE_MESSAGE(with.direct(1, false, on), with.error);
  REQUIRE_MESSAGE(without.direct(1, false, off), without.error);
  CHECK(with.renderer.stats().fire_lights == 1);
  CHECK(without.renderer.stats().fire_lights == 1);
  CHECK(with.renderer.stats().lamp_lights == 2);
  const hit_lamps_ref::Lamp a = reference_lamp(lamps[0]);
  const hit_lamps_ref::Lamp b = reference_lamp(lamps[1]);
  u32 both = 0, hidden = 0;
  f64 worst = 0.0;
  for (u32 py = 1; py < k_height; py += 2) {
    for (u32 px = 1; px < k_width; px += 2) {
      brdf_ref::Dvec3 p, view;
      if (!floor_point(px, py, true, p, view)) continue;
      const int seen_a = lamp_seen(p, a, true);
      const int seen_b = lamp_seen(p, b, true);
      if (seen_a < 0 || seen_b < 0) continue;
      if (seen_b == 0) continue;  // the few points the slab hides the second lamp from
      const brdf_ref::Dvec3 want =
          (seen_a == 1 || !casts ? floor_term(p, a) : brdf_ref::Dvec3{}) + floor_term(p, b);
      for (u32 ch = 0; ch < 3; ++ch) {
        const f64 got = hdr(on, px, py, ch) - hdr(off, px, py, ch);
        const f64 err = std::fabs(got - channel(want, ch)) / allowance(channel(want, ch));
        worst = std::max(worst, err);
        if (err > 1.0) {
          MESSAGE("pixel " << px << "," << py << " (first lamp "
                           << std::string(seen_a == 1 ? "seen" : "hidden") << ") channel " << ch
                           << ": " << got << " against " << channel(want, ch));
        }
        CHECK(err <= 1.0);
      }
      if (seen_a == 1) {
        ++both;
      } else {
        ++hidden;
        // The hidden lamp's light is visibly missing: the pixel is short of both lamps' light; or
        // where that lamp casts no shadow, visibly there.
        const f64 second = channel(floor_term(p, b), 1);
        const f64 halfway = second + 0.5 * channel(floor_term(p, a), 1);
        const f64 got = hdr(on, px, py, 1) - hdr(off, px, py, 1);
        if (casts) {
          CHECK(got < halfway + 1e-6);
        } else {
          CHECK(got > halfway - 1e-6);
        }
      }
    }
  }
  MESSAGE(both << " pixels see both lamps, " << hidden << " have the slab before the first, the "
               << "worst at " << worst << " of the allowance");
  CHECK(both > 500);
  CHECK(hidden > 30);
}

}  // namespace

// R469 (gfx.md, "A clear coat"), dry: a dark floor under a whole coat, so that the coat is a large
// part of what it returns. No normal map leans it: that the draw stays unbiased where one does is
// clear_coat_tests.cpp's, on the CPU.
TEST_CASE("reference lamps: a coated floor by the resolve, the path tracer and the model") {
  gfx::Device device;
  if (!open_device(device)) return;
  const ScopedTunable coat("renderer.material.clear_coat", "1");
  const ScopedTunable faint("renderer.shadow.light_tolerance", "0");
  const test::TempDir dir("renderer_reference_lamps_coat");
  std::string gltf;
  const QuadMaterial varnished = {
      "{\"name\":\"varnished\",\"pbrMetallicRoughness\":{\"baseColorFactor\":[0.05,0.05,0.05,1],"
      "\"metallicFactor\":0,\"roughnessFactor\":0.5},\"extensions\":{\"KHR_materials_clearcoat\":{"
      "\"clearcoatFactor\":1,\"clearcoatRoughnessFactor\":0.4}}}",
      "\"extensionsUsed\":[\"KHR_materials_clearcoat\"],"};
  REQUIRE(write_quads(dir, "coated", scene_quads(false), gltf, varnished));
  const FireDesc lamp = point_lamp(Vec3{0.3f, 2.5f, 1.5f}, 3.0f, Vec3{1.0f, 0.82f, 0.58f});
  Rig with;
  if (!build_or_skip(with, device, gltf, {lamp})) return;
  Rig without;
  if (!build_or_skip(without, device, gltf, {})) return;
  REQUIRE(with.scene.has_coated_materials());
  REQUIRE(without.scene.has_coated_materials());

  brdf_ref::Surface floor;
  floor.normal = brdf_ref::Dvec3{0.0, 1.0, 0.0};
  floor.coat_normal = floor.normal;
  floor.albedo = brdf_ref::splat(0.05);
  floor.roughness = 0.5;
  floor.coat = 1.0;
  floor.coat_roughness = 0.4;

  Vector<f32> resolve_on, resolve_off;
  REQUIRE_MESSAGE(with.resolve_light(resolve_on), with.error);
  REQUIRE_MESSAGE(without.resolve_light(resolve_off), without.error);
  REQUIRE(resolve_on.size() == size_t{k_width} * k_height * 3);
  REQUIRE(resolve_off.size() == resolve_on.size());
  ReferenceFrame on, off;
  REQUIRE_MESSAGE(with.direct(1, false, on), with.error);
  REQUIRE_MESSAGE(without.direct(1, false, off), without.error);

  // The floor under a white sky, one bounce: the draw on a coated surface and its weight.
  ReferenceSettings furnace;
  furnace.spp = 512;
  furnace.batch = 64;
  furnace.max_bounces = 1;
  furnace.uniform_sky = true;
  furnace.pixel_center = true;
  furnace.seed = 11;
  ReferenceFrame white;
  REQUIRE_MESSAGE(without.reference.render(look().camera, furnace, white, &without.error),
                  without.error);
  // What the model returns of that sky towards each n.v, by quadrature: a table from 0.3 to 1.
  constexpr u32 k_nodes = 29;
  constexpr u32 k_steps = 96;
  const auto returns = [&](f64 n_dot_v, f64 strength) {
    brdf_ref::Surface s = floor;
    s.coat = strength;
    s.view = brdf_ref::Dvec3{std::sqrt(std::max(1.0 - n_dot_v * n_dot_v, 0.0)), n_dot_v, 0.0};
    f64 sum = 0.0;
    for (u32 i = 0; i < k_steps; ++i) {
      const f64 up = (static_cast<f64>(i) + 0.5) / k_steps;
      const f64 side = std::sqrt(1.0 - up * up);
      for (u32 j = 0; j < k_steps; ++j) {
        const f64 turn = 2.0 * brdf_ref::k_pi * (static_cast<f64>(j) + 0.5) / k_steps;
        sum += brdf_ref::direct(
                   s, brdf_ref::Dvec3{side * std::cos(turn), up, side * std::sin(turn)},
                   brdf_ref::splat(1.0))
                   .x;
      }
    }
    return sum * 2.0 * brdf_ref::k_pi / (k_steps * k_steps);
  };
  f64 coated_table[k_nodes], bare_table[k_nodes];
  for (u32 i = 0; i < k_nodes; ++i) {
    const f64 at = 0.3 + 0.7 * static_cast<f64>(i) / (k_nodes - 1);
    coated_table[i] = returns(at, 1.0);
    bare_table[i] = returns(at, 0.0);
  }
  const auto read = [](const f64* table, f64 n_dot_v) {
    const f64 at = (n_dot_v - 0.3) / 0.7 * (k_nodes - 1);
    const u32 i = std::min(static_cast<u32>(std::max(at, 0.0)), k_nodes - 2);
    return table[i] + (table[i + 1] - table[i]) * (at - static_cast<f64>(i));
  };

  const hit_lamps_ref::Lamp ref = reference_lamp(lamp);
  u32 checked = 0, shows = 0;
  f64 worst_model = 0.0, worst_resolve = 0.0;
  f64 returned = 0.0, wanted = 0.0, bare = 0.0;
  for (u32 py = 1; py < k_height; py += 2) {
    for (u32 px = 1; px < k_width; px += 2) {
      brdf_ref::Dvec3 p, view;
      if (!floor_point(px, py, false, p, view)) continue;
      floor.position = p;
      floor.view = view;
      brdf_ref::Dvec3 towards;
      f64 distance = 0.0;
      const brdf_ref::Dvec3 light = hit_lamps_ref::lamp_radiance(ref, p, towards, distance);
      const brdf_ref::Dvec3 want = brdf_ref::direct(floor, towards, light);
      brdf_ref::Surface uncoated = floor;
      uncoated.coat = 0.0;
      const brdf_ref::Dvec3 without_coat = brdf_ref::direct(uncoated, towards, light);
      const u32 i_pixel = (py * k_width + px) * 3;
      for (u32 ch = 0; ch < 3; ++ch) {
        const f64 traced = hdr(on, px, py, ch) - hdr(off, px, py, ch);
        const f64 err = std::fabs(traced - channel(want, ch)) / allowance(channel(want, ch));
        worst_model = std::max(worst_model, err);
        // The resolve's target is halves: a half's rounding of each picture beside the allowance.
        const f64 r_on = static_cast<f64>(resolve_on[i_pixel + ch]);
        const f64 r_off = static_cast<f64>(resolve_off[i_pixel + ch]);
        const f64 allow_r = allowance(traced) + (std::fabs(r_on) + std::fabs(r_off)) / 2048.0;
        const f64 err_r = std::fabs((r_on - r_off) - traced) / allow_r;
        worst_resolve = std::max(worst_resolve, err_r);
        if (err > 1.0 || err_r > 1.0) {
          MESSAGE("pixel " << px << "," << py << " channel " << ch << ": the path tracer " << traced
                           << ", the resolve " << (r_on - r_off) << ", the model "
                           << channel(want, ch));
        }
        CHECK(err <= 1.0);
        CHECK(err_r <= 1.0);
      }
      if (std::fabs(want.x - without_coat.x) > 2.0 * allowance(want.x)) ++shows;
      const f64 n_dot_v = brdf_ref::dot(floor.normal, view);
      returned += hdr(white, px, py, 1) / 0.70;  // the stand-in sky's green, as reference_tests.cpp
      wanted += read(coated_table, n_dot_v);
      bare += read(bare_table, n_dot_v);
      ++checked;
    }
  }
  REQUIRE(checked > 1000);
  returned /= checked;
  wanted /= checked;
  bare /= checked;
  MESSAGE(checked << " floor pixels held, " << shows << " where the coat shows; the path tracer at "
                  << worst_model << " of the allowance from the model, the resolve at "
                  << worst_resolve << " from the path tracer; of a white sky the floor returns "
                  << returned << ", the model " << wanted << ", with no coat " << bare);
  CHECK(shows > 100);
  // By the model a sample's weight spreads by at most 0.13 over these views, so the mean of 512 in
  // each of over 1000 pixels stands within 1.8e-4: five of those, the table's 1.4e-4 between its
  // nodes, and as much again for single precision. The coat itself is 0.034 or more of the sky.
  CHECK(std::fabs(returned - wanted) < 0.002);
  CHECK(wanted - bare > 0.02);  // else the line above could not tell a coat from none
}

namespace {

// The resolve against the path tracer on three lamps and the slab, and the one-lamp estimator's
// mean against the every-lamp value. With `casts` false the first lamp casts no shadow (R464).
void resolve_against_path_tracer(bool casts) {
  gfx::Device device;
  if (!open_device(device)) return;
  // The resolve traces every lamp's ray at every pixel here: no light too faint to test, and three
  // lamps under the cap's eight (renderer.md, "A cap on the shadow rays a pixel traces").
  const ScopedTunable faint("renderer.shadow.light_tolerance", "0");
  const test::TempDir dir("renderer_reference_lamps_resolve");
  std::string gltf;
  REQUIRE(write_quads(dir, "slab", scene_quads(true), gltf));
  std::vector<FireDesc> lamps = {
      point_lamp(Vec3{-1.0f, 2.2f, 1.2f}, 3.0f, Vec3{1.0f, 0.82f, 0.58f}),
      point_lamp(Vec3{1.4f, 2.0f, 2.4f}, 2.0f, Vec3{0.45f, 0.7f, 1.0f}),
      spot_lamp(Vec3{0.5f, 2.5f, 0.0f}, 4.0f, Vec3{1.0f, 1.0f, 1.0f}, Vec3{0.0f, -1.0f, 0.2f},
                15.0f, 30.0f)};
  lamps[0].shadow = casts;
  Rig with;
  if (!build_or_skip(with, device, gltf, lamps)) return;
  Rig without;
  if (!build_or_skip(without, device, gltf, {})) return;
  Vector<f32> resolve_on, resolve_off;
  REQUIRE_MESSAGE(with.resolve_light(resolve_on), with.error);
  REQUIRE_MESSAGE(without.resolve_light(resolve_off), without.error);
  REQUIRE(resolve_on.size() == size_t{k_width} * k_height * 3);
  REQUIRE(resolve_off.size() == resolve_on.size());
  constexpr u32 k_samples = 256;
  ReferenceFrame on, off, chosen;
  REQUIRE_MESSAGE(with.direct(1, false, on), with.error);
  REQUIRE_MESSAGE(without.direct(1, false, off), without.error);
  REQUIRE_MESSAGE(with.direct(k_samples, true, chosen), with.error);
  CHECK(chosen.samples == k_samples);
  CHECK(with.renderer.stats().lamp_lights == 3);
  hit_lamps_ref::Lamp refs[3];
  for (u32 i = 0; i < 3; ++i)
    refs[i] = reference_lamp(lamps[i]);
  u32 checked = 0, hidden = 0, mixed = 0;
  f64 worst_resolve = 0.0, worst_sigma = 0.0;
  for (u32 py = 1; py < k_height; py += 2) {
    for (u32 px = 1; px < k_width; px += 2) {
      brdf_ref::Dvec3 p, view;
      if (!floor_point(px, py, true, p, view)) continue;
      int seen[3];
      bool band = false;
      for (u32 i = 0; i < 3; ++i) {
        seen[i] = lamp_seen(p, refs[i], true);
        band = band || seen[i] < 0;
      }
      if (band) continue;
      const u32 seen_count = static_cast<u32>(seen[0] + seen[1] + seen[2]);
      if (!casts) seen[0] = 1;  // the slab hides it and stops none of its light
      // The one-lamp estimator's variance over its choice, from the model: lamp j of term L_j and
      // weight w_j (its luminance) is chosen with p_j = w_j / W and returns v_j L_j W / w_j, so
      // E[X^2] = sum v_j L_j^2 W / w_j and the mean of N choices varies by (E[X^2] - E[X]^2) / N.
      brdf_ref::Dvec3 term[3];
      f64 w[3];
      f64 total = 0.0;
      for (u32 i = 0; i < 3; ++i) {
        term[i] = floor_term(p, refs[i]);
        w[i] = brdf_ref::luminance(term[i]);
        total += w[i];
      }
      const u32 i_pixel = (py * k_width + px) * 3;
      for (u32 ch = 0; ch < 3; ++ch) {
        f64 mean = 0.0, second = 0.0;
        for (u32 i = 0; i < 3; ++i) {
          if (!(w[i] > 0.0) || seen[i] == 0) continue;
          const f64 l = channel(term[i], ch);
          mean += l;
          second += l * l * total / w[i];
        }
        const f64 sigma = std::sqrt(std::max(second - mean * mean, 0.0) / k_samples);
        const f64 every = hdr(on, px, py, ch) - hdr(off, px, py, ch);
        // The resolve's light with the lamps less without (its target is halves: a half's rounding
        // of each picture, 2^-11 of each value) against the path tracer's, exact at one sample.
        const f64 r_on = static_cast<f64>(resolve_on[i_pixel + ch]);
        const f64 r_off = static_cast<f64>(resolve_off[i_pixel + ch]);
        const f64 allow_r = allowance(every) + (std::fabs(r_on) + std::fabs(r_off)) / 2048.0;
        const f64 err_r = std::fabs((r_on - r_off) - every) / allow_r;
        worst_resolve = std::max(worst_resolve, err_r);
        if (err_r > 1.0) {
          MESSAGE("pixel " << px << "," << py << " channel " << ch << ": the resolve "
                           << (r_on - r_off) << ", the path tracer " << every);
        }
        CHECK(err_r <= 1.0);
        // The one-lamp mean against the every-lamp value: five standard deviations of the mean of
        // 256 choices, and 1e-4 and 0.1% for the f32 sums and the model's terms against the GPU's.
        const f64 one = hdr(chosen, px, py, ch) - hdr(off, px, py, ch);
        const f64 spread = std::fabs(one - every) / (sigma + 1e-4 + 1e-3 * std::fabs(every));
        worst_sigma = std::max(worst_sigma, spread);
        if (spread > 5.0) {
          MESSAGE("pixel " << px << "," << py << " channel " << ch << ": one lamp " << one
                           << ", every lamp " << every << ", sigma " << sigma);
        }
        CHECK(spread <= 5.0);
      }
      ++checked;
      if (seen_count < 3) ++hidden;
      u32 candidates = 0;
      for (u32 i = 0; i < 3; ++i)
        candidates += w[i] > 0.0 ? 1u : 0u;
      if (candidates > 1) ++mixed;
    }
  }
  MESSAGE(checked << " floor pixels held (" << hidden << " with a lamp hidden, " << mixed
                  << " where the one-lamp estimator chooses among two or three); the resolve at "
                     "worst "
                  << worst_resolve << " of its allowance, one lamp at worst " << worst_sigma
                  << " of its bound's unit (five allowed)");
  CHECK(checked > 500);
  CHECK(hidden > 30);
  CHECK(mixed > 300);
}

}  // namespace

TEST_CASE("reference lamps: a lamp behind a slab is the model with that lamp removed") {
  lamp_behind_slab(true);
}

// R464. Fails with `light_casts` left out of `lamp_seen`, or its constant out of reference.cpp.
TEST_CASE("reference lamps: a lamp that casts no shadow is the model with its shadow taken out") {
  lamp_behind_slab(false);
}

TEST_CASE("reference lamps: the resolve against the path tracer, and one lamp against every lamp") {
  resolve_against_path_tracer(true);
}

// R464. Fails with `light_casts` left out of either of the two.
TEST_CASE("reference lamps: the resolve and the path tracer agree on a lamp that casts no shadow") {
  resolve_against_path_tracer(false);
}

TEST_CASE(
    "reference lamps: with no fire and no lamp both estimators agree, and unlit ones add none") {
  gfx::Device device;
  if (!open_device(device)) return;
  const test::TempDir dir("renderer_reference_lamps_none");
  std::string gltf;
  REQUIRE(write_quads(dir, "slab", scene_quads(true), gltf));
  // The stand-in's two orbiting lights lead the array, the bounce runs and the samples jitter: the
  // whole integrator, with no fire and no lamp to read, gives one picture by either estimator.
  ReferenceSettings settings;
  settings.spp = 16;
  settings.batch = 8;
  settings.max_bounces = 2;
  settings.seed = 3;
  const Camera camera = look().camera;
  Rig none;
  if (!build_or_skip(none, device, gltf, {}, true)) return;
  ReferenceFrame every, chosen;
  REQUIRE_MESSAGE(none.reference.render(camera, settings, every, &none.error), none.error);
  settings.one_lamp = true;
  REQUIRE_MESSAGE(none.reference.render(camera, settings, chosen, &none.error), none.error);
  CHECK(none.renderer.stats().fire_lights == 0);
  CHECK(none.renderer.stats().lamp_lights == 0);
  REQUIRE(every.color.size() == chosen.color.size());
  CHECK(std::memcmp(every.color.data(), chosen.color.data(), every.color.size()) == 0);
  CHECK(std::memcmp(every.hdr.data(), chosen.hdr.data(), every.hdr.size() * sizeof(f32)) == 0);
  // A fire and a lamp the frame does not light (`scene_lights` off, `--no-lights`) are not the
  // path tracer's either: the picture of none, so the count is the frame's and not the scene's.
  Rig unlit;
  if (!build_or_skip(unlit, device, gltf,
                     {point_lamp(Vec3{0.3f, 2.5f, 1.5f}, 3.0f, Vec3{1.0f, 1.0f, 1.0f})}, true,
                     false, {floor_fire(Vec3{3.5f, 0.0f, 5.5f}, 1.0f)})) {
    return;
  }
  settings.one_lamp = false;
  ReferenceFrame dark;
  REQUIRE_MESSAGE(unlit.reference.render(camera, settings, dark, &unlit.error), unlit.error);
  CHECK(unlit.renderer.stats().fire_lights == 0);
  CHECK(unlit.renderer.stats().lamp_lights == 0);
  REQUIRE(dark.color.size() == every.color.size());
  CHECK(std::memcmp(dark.color.data(), every.color.data(), every.color.size()) == 0);
  CHECK(std::memcmp(dark.hdr.data(), every.hdr.data(), every.hdr.size() * sizeof(f32)) == 0);
}
