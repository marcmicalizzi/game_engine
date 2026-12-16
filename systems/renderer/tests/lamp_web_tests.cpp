// A lamp's photometric web (fire.h's `read_lamp_web`; renderer.md, "A lamp's photometric web";
// roadmap R389): a scene's lamp naming a profile read, its web shared, its refusals named; the
// light array's word; a lamp that names none the light it was and no pipeline moved — and on a
// GPU, a webbed lamp's floor held to the BSDF's CPU reference (brdf_reference.h's
// `web_attenuation`) under traced shadows and the maps, a street of poles under a head thrown
// along it held to a CPU meter beside R239's cone, and the resolve's pipeline the base's
// without a web. Every photometric file here is written by the case (assets'
// photometric_tests.cpp has the formats); no maker's file is read.

#include "test_device.h"

#include <core/math/world.h>
#include <domain/assets/photometric.h>
#include <domain/geometry/cluster.h>
#include <domain/gfx/device.h>
#include <domain/gfx/pipeline_batch.h>
#include <domain/gfx/visibility_resolve.h>
#include <foundation/io/vfs.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/early_pipelines.h>
#include <systems/renderer/fire.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/lighting.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <bit>
#include <brdf_reference.h>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <span>
#include <string>
#include <vector>

using namespace engine;
using namespace engine::renderer;

namespace {

constexpr f64 k_pi_d = 3.14159265358979323846;

std::string num(f64 v) {
  char buffer[64];
  const std::to_chars_result r = std::to_chars(buffer, buffer + sizeof(buffer), v);
  return std::string(buffer, r.ptr);
}

// An LM-63 file of `planes` horizontal angles 0 to `last_c` and vertical angles every `step`
// degrees from 0 to `last_gamma`, its candela `candela(gamma, c)`: the layout assets'
// photometric_tests.cpp writes, absolute photometry.
template <class F>
std::string ies_text(f64 last_gamma, f64 step, f64 last_c, f64 c_step, F candela) {
  std::vector<f64> gammas, cs;
  for (f64 g = 0.0; g <= last_gamma + 1e-9; g += step)
    gammas.push_back(g);
  for (f64 c = 0.0; c <= last_c + 1e-9; c += c_step)
    cs.push_back(c);
  std::string s = "IESNA:LM-63-2002\n[TEST] synthetic, written by the case\nTILT=NONE\n";
  s += "1 -1 1 " + std::to_string(gammas.size()) + " " + std::to_string(cs.size()) +
       " 1 2 0.3 0.3 0.05\n1 1 60\n";
  for (const f64 g : gammas)
    s += num(g) + " ";
  s += "\n";
  for (const f64 c : cs)
    s += num(c) + " ";
  s += "\n";
  for (const f64 c : cs) {
    for (const f64 g : gammas)
      s += num(candela(g, c)) + " ";
    s += "\n";
  }
  return s;
}

// A head that throws its light along its C0-C180 plane: a downlight falling linearly to nothing
// at 90 degrees, doubled towards 60 degrees along the plane and not across it. Values in
// candela; an exact table on 5-degree and 15-degree nodes.
f64 street_head(f64 gamma, f64 c) {
  if (gamma >= 90.0) return 0.0;
  const f64 s = std::sin(gamma * k_pi_d / 180.0);
  const f64 along = std::cos(c * k_pi_d / 180.0);
  return 100.0 * (1.0 - gamma / 90.0) * (1.0 + 4.0 * s * s * along * along);
}

// A lopsided head: the same downlight, raised towards C90 (up to 3.25 times at 60 degrees) and
// plain from C180 round through C270 to C360, so which way C turns and where C0 lies both show.
f64 lopsided_head(f64 gamma, f64 c) {
  if (gamma >= 90.0) return 0.0;
  const f64 s = std::sin(gamma * k_pi_d / 180.0);
  const f64 side = std::max(0.0, std::sin(c * k_pi_d / 180.0));
  return 100.0 * (1.0 - gamma / 90.0) * (1.0 + 3.0 * s * s * side);
}

std::string scene_json(const std::string& lamps) {
  return R"({"format":"engine.scene.v1","name":"webs","terrain":{"size":17,"extent":16,"seed":1},
      "lamps":[)" +
         lamps + "]}";
}

}  // namespace

TEST_CASE("lamp web: a profile is read once, scaled to a flux, and what it forbids refused") {
  const test::TempDir tmp("renderer_lamp_web_read");
  const std::string ies = ies_text(90.0, 5.0, 180.0, 15.0, street_head);
  REQUIRE(io::write_file(tmp.file("head.ies"), ies) == io::Status::Ok);
  const std::string path = tmp.file("webs.json");
  REQUIRE(io::write_file(path, scene_json(
                                   R"({"name":"a","position":[0,8,0],"profile":"head.ies"},
       {"name":"b","position":[35,8,0],"profile":"head.ies","c0_axis":[0,0,2],"flux_lm":5000},
       {"name":"c","position":[70,8,0],"direction":[0,-1,0],"outer_cone_deg":70})")) ==
          io::Status::Ok);
  SceneDesc desc;
  std::string error;
  REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
  REQUIRE(desc.lamps.size() == 3);
  // One file, one web, whichever lamps name it.
  REQUIRE(desc.lamp_webs.size() == 1);
  const LampWeb& web = desc.lamp_webs[0];
  CHECK(web.image.halves.size() == gfx::k_web_rows * gfx::k_web_columns);
  CHECK(web.flux_lm > 0.0);
  // The head is dark from 90 degrees: its bounding cone ends one row past the last lit one.
  CHECK(web.cut_deg <= 91.5);
  const FireDesc& a = desc.lamps[0];
  CHECK(a.web == 1u);
  CHECK(a.direction == Vec3{0.0f, -1.0f, 0.0f});  // no direction: straight down
  CHECK(a.c0_axis == Vec3{1.0f, 0.0f, 0.0f});     // no C0 axis: the basis's first, world +x
  CHECK(a.intensity == web.image.peak_cd);
  const bool bounded = a.cos_outer <= a.cos_inner && a.cos_outer > -1e-6f;
  CHECK(bounded);
  // A named axis made unit; a flux scales the peak by itself over the file's.
  const FireDesc& b = desc.lamps[1];
  CHECK(b.web == 1u);
  CHECK(b.c0_axis == Vec3{0.0f, 0.0f, 1.0f});
  const f64 scaled = static_cast<f64>(web.image.peak_cd) * 5000.0 / web.flux_lm;
  CHECK(static_cast<f64>(b.intensity) == doctest::Approx(scaled).epsilon(1e-6));
  // A lamp naming no profile is R239's lamp: no web, its own cone.
  const FireDesc& c = desc.lamps[2];
  CHECK(c.web == 0u);
  CHECK(c.c0_axis == Vec3{});
  CHECK(c.intensity == 40.0f);

  // Each refusal names its field.
  const auto refused = [&](const char* lamp, const char* phrase) {
    REQUIRE(io::write_file(path, scene_json(lamp)) == io::Status::Ok);
    SceneDesc bad;
    std::string why;
    CHECK_FALSE(read_scene_file(path, bad, why));
    MESSAGE(why);
    CHECK_MESSAGE(why.find(phrase) != std::string::npos, phrase);
  };
  refused(R"({"name":"x","position":[0,8,0],"profile":"head.ies","intensity":30})", "intensity");
  refused(R"({"name":"x","position":[0,8,0],"profile":"head.ies","outer_cone_deg":60})",
          "outer_cone_deg");
  refused(R"({"name":"x","position":[0,8,0],"profile":"head.ies","c0_axis":[1,0.1,0]})",
          "within a degree");
  refused(R"({"name":"x","position":[0,8,0],"flux_lm":100})", "only with a profile");
  refused(R"({"name":"x","position":[0,8,0],"c0_axis":[1,0,0]})", "only with a profile");
  refused(R"({"name":"x","position":[0,8,0],"profile":"absent.ies"})", "profile");
  refused(R"({"name":"x","position":[0,8,0],"profile":"head.txt"})", "profile");
}

TEST_CASE("lamp web: the light array carries the web's word, and a lamp with none its own") {
  // A webbed lamp and the same lamp with no web, through the fire set as the renderer runs it.
  FireDesc webbed;
  webbed.lamp = true;
  webbed.name = "head";
  webbed.position = WorldPos{0.0, 8.0, 0.0};
  webbed.intensity = 250.0f;
  webbed.direction = Vec3{0.0f, -1.0f, 0.0f};
  webbed.c0_axis = Vec3{0.0f, 0.0f, 1.0f};  // a quarter turn from the basis's +x
  webbed.cos_inner = 0.2f;
  webbed.cos_outer = 0.01f;
  webbed.radius_m = 0.1f;
  webbed.reach_m = 60.0f;
  webbed.web = 1u;
  FireDesc plain = webbed;
  plain.web = 0u;
  plain.c0_axis = Vec3{};
  SceneData data;
  data.lamps.push_back(webbed);
  data.lamps.push_back(plain);
  FireSet set;
  set.reset(data);
  const u32 slots[] = {7u};
  set.bind_webs(std::span<const u32>(slots, 1));
  Vector<FrameFire> burnt;
  set.burn_lamps(1.0f, burnt);
  REQUIRE(burnt.size() == 2);
  CHECK(burnt[0].web == 8u);  // the slot plus one
  CHECK(burnt[1].web == 0u);
  FrameLighting lighting;
  const u32 added = add_lamp_lights(std::span<const FrameFire>(burnt.data(), burnt.size()),
                                    WorldPos{0.0, 0.0, 0.0}, lighting);
  REQUIRE(added == 2u);
  const gfx::ResolveLight& w = lighting.lights[lighting.light_count - 2];
  const gfx::ResolveLight& p = lighting.lights[lighting.light_count - 1];
  // The word: slot 7 plus one low, a quarter turn (16,384 of 65,536) high.
  CHECK(std::bit_cast<u32>(w.spot.w) == (8u | (16384u << 16u)));
  CHECK(gfx::web_axis_turns16(Vec3{0.0f, -1.0f, 0.0f}, Vec3{1.0f, 0.0f, 0.0f}) == 0u);
  // Everything else is R239's spot, word for word, and the lamp with no web is that spot.
  const bool same_head = std::memcmp(&w, &p, 3 * sizeof(Vec4)) == 0;  // the first three words
  CHECK(same_head);
  CHECK(w.spot.x == p.spot.x);
  CHECK(w.spot.y == p.spot.y);
  CHECK(w.spot.z == p.spot.z);
  CHECK(std::bit_cast<u32>(p.spot.w) == 0u);
  // A slot the word cannot hold, or none, puts the web out: the bounding cone draws.
  FireSet far;
  far.reset(data);
  const u32 too_far[] = {gfx::k_web_max_slot + 1u};
  far.bind_webs(std::span<const u32>(too_far, 1));
  far.burn_lamps(1.0f, burnt);
  CHECK(burnt[0].web == 0u);

  // The diagnostic word's bit: set by a lit web, by no lamp without one, and by none with the
  // scene's lights out (`--no-lights`).
  ResolvedSettings resolved;
  resolved.settings.scene_lights = true;
  SceneData none;
  none.lamps.push_back(plain);
  CHECK(scene_light_bits(resolved, none).webs == 0u);
  CHECK(scene_light_bits(resolved, data).webs == gfx::k_resolve_diagnose_webs);
  resolved.settings.scene_lights = false;
  CHECK(scene_light_bits(resolved, data).webs == 0u);
}

// ---- on a GPU
// ------------------------------------------------------------------------------------

namespace {

constexpr u32 k_width = 256;
constexpr u32 k_height = 192;
constexpr f32 k_albedo = 0.5f;

void put_f32(std::string& bytes, f32 v) {
  char b[4];
  std::memcpy(b, &v, 4);
  bytes.append(b, 4);
}

// A floor, `half_x` by `half_z` metres either side of the origin at y = 0, facing up, grey and
// fully rough: one quad, written as a glTF with its buffer beside it.
bool write_floor(const test::TempDir& dir, f32 half_x, f32 half_z, std::string& gltf_path) {
  std::string bytes;
  const f32 corners[4][2] = {
      {-half_x, -half_z}, {half_x, -half_z}, {half_x, half_z}, {-half_x, half_z}};
  // Counter-clockwise seen from above (+y): -x-z, -x+z, +x+z, +x-z by the index order below.
  for (const auto& c : corners) {
    put_f32(bytes, c[0]);
    put_f32(bytes, 0.0f);
    put_f32(bytes, c[1]);
  }
  for (u32 i = 0; i < 4; ++i) {
    put_f32(bytes, 0.0f);
    put_f32(bytes, 1.0f);
    put_f32(bytes, 0.0f);
  }
  for (u32 i = 0; i < 8; ++i)
    put_f32(bytes, 0.0f);
  for (const u32 i : {0u, 3u, 2u, 0u, 2u, 1u}) {
    char b[4];
    std::memcpy(b, &i, 4);
    bytes.append(b, 4);
  }
  if (io::write_file(dir.file("floor.bin"), bytes) != io::Status::Ok) return false;
  const std::string hx = num(static_cast<f64>(half_x));
  const std::string hz = num(static_cast<f64>(half_z));
  const std::string json =
      R"({"asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": [0]}],
  "nodes": [{"mesh": 0, "name": "floor"}],
  "meshes": [{"name": "floor", "primitives": [{"attributes": {"POSITION": 0, "NORMAL": 1,
    "TEXCOORD_0": 2}, "indices": 3, "material": 0}]}],
  "materials": [{"name": "grey", "pbrMetallicRoughness": {"baseColorFactor": [0.5, 0.5, 0.5, 1],
    "metallicFactor": 0, "roughnessFactor": 1}}],
  "buffers": [{"byteLength": 152, "uri": "floor.bin"}],
  "bufferViews": [{"buffer": 0, "byteOffset": 0, "byteLength": 48},
    {"buffer": 0, "byteOffset": 48, "byteLength": 48},
    {"buffer": 0, "byteOffset": 96, "byteLength": 32},
    {"buffer": 0, "byteOffset": 128, "byteLength": 24}],
  "accessors": [
    {"bufferView": 0, "componentType": 5126, "count": 4, "type": "VEC3",
     "min": [-)" +
      hx + R"(, 0, -)" + hz + R"(], "max": [)" + hx + R"(, 0, )" + hz + R"(]},
    {"bufferView": 1, "componentType": 5126, "count": 4, "type": "VEC3"},
    {"bufferView": 2, "componentType": 5126, "count": 4, "type": "VEC2"},
    {"bufferView": 3, "componentType": 5125, "count": 6, "type": "SCALAR"}]})";
  gltf_path = dir.file("floor.gltf");
  return io::write_file(gltf_path, json) == io::Status::Ok;
}

struct WebRig {
  SceneData data;
  ResolvedSettings resolved;
  GpuScene scene;
  SceneRenderer renderer;
  std::string error;

  bool build(const gfx::Device& device, const std::string& mesh, ShadowMode shadows,
             std::span<const FireDesc> lamps, std::span<const LampWeb> webs) {
    SceneDesc desc;
    desc.meshes.push_back(mesh);
    desc.cache = false;
    if (!load_scene(desc, data, error)) return false;
    for (const FireDesc& lamp : lamps)
      data.lamps.push_back(lamp);
    for (const LampWeb& web : webs)
      data.lamp_webs.push_back(web);
    RenderSettings settings;
    settings.shadows = shadows;
    settings.lights = false;  // the stand-in's two lights out: the lamps are the only ones
    settings.dither = false;
    resolve_settings(settings, device.features(), &data, resolved);
    if (check_availability(resolved, device.features()) != RenderAvailability::Ok) {
      error = "unavailable";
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
};

bool open_device(gfx::Device& device) {
  std::string error;
  if (!device.create(renderer_test::device_options(), &error) ||
      !device.features().buffer_int64_atomics) {
    MESSAGE("skipped: no device with 64-bit buffer atomics: " << error);
    return false;
  }
  return true;
}

// A web from the case's own file, as `read_lamp_web` makes it.
bool make_web(const test::TempDir& dir, const std::string& text, LampWeb& out) {
  out.path = dir.file("head.ies");
  if (io::write_file(out.path, text) != io::Status::Ok) return false;
  assets::PhotometricWeb table;
  std::string why;
  if (!assets::read_photometric_web(out.path, table, &why) ||
      !assets::resample_web(table, out.image, &why)) {
    MESSAGE(why);
    return false;
  }
  out.flux_lm = assets::web_flux_lm(table);
  out.cut_deg = 180.0;
  return true;
}

// A head on a pole: straight down, its C0 axis along the street (+x).
FireDesc head_at(f64 x, f32 height, const LampWeb& web, f32 scale) {
  FireDesc lamp;
  lamp.lamp = true;
  lamp.name = "head";
  lamp.position = WorldPos{x, static_cast<f64>(height), 0.0};
  lamp.intensity = web.image.peak_cd * scale;
  lamp.direction = Vec3{0.0f, -1.0f, 0.0f};
  lamp.c0_axis = Vec3{1.0f, 0.0f, 0.0f};
  lamp.cos_inner = -1.0f;  // a bounding cone that is no cone: any fallback would show
  lamp.cos_outer = -1.0f;
  lamp.reach_m = 60.0f;
  lamp.web = 1u;
  return lamp;
}

// The pixels' rays onto the floor (row 0 the top), as look_at and the projection lay them out.
struct Eye {
  Vec3 at, target;
  f32 fov_y;
};
bool floor_point(const Eye& eye, u32 px, u32 py, brdf_ref::Dvec3& p, brdf_ref::Dvec3& view) {
  const Vec3 f = normalize(eye.target - eye.at);
  const Vec3 s = normalize(cross(f, Vec3{0.0f, 1.0f, 0.0f}));
  const Vec3 u = cross(s, f);
  const f64 t = std::tan(0.5 * static_cast<f64>(eye.fov_y));
  const f64 aspect = static_cast<f64>(k_width) / k_height;
  const f64 xn = (2.0 * (px + 0.5) / k_width - 1.0) * t * aspect;
  const f64 yn = (1.0 - 2.0 * (py + 0.5) / k_height) * t;
  const brdf_ref::Dvec3 d =
      brdf_ref::normalize(brdf_ref::dvec3(f) + brdf_ref::dvec3(s) * xn + brdf_ref::dvec3(u) * yn);
  const brdf_ref::Dvec3 e = brdf_ref::dvec3(eye.at);
  if (!(d.y < 0.0)) return false;
  const f64 tf = -e.y / d.y;
  p = brdf_ref::Dvec3{e.x + d.x * tf, 0.0, e.z + d.z * tf};
  view = brdf_ref::normalize(e - p);
  return true;
}

// The reference's light on the floor at `p` from `lamps`, each read through `decoded` (the web's
// halves as floats) or, with `cone`, through R239's cone of its cosines.
brdf_ref::Dvec3 floor_light(brdf_ref::Dvec3 p, brdf_ref::Dvec3 view,
                            std::span<const FireDesc> lamps, const std::vector<f32>& decoded,
                            bool cone) {
  brdf_ref::Surface surface;
  surface.position = p;
  surface.normal = brdf_ref::Dvec3{0.0, 1.0, 0.0};
  surface.view = view;
  surface.albedo = brdf_ref::splat(static_cast<f64>(k_albedo));
  surface.roughness = 1.0;
  brdf_ref::Dvec3 sum{};
  for (const FireDesc& lamp : lamps) {
    const brdf_ref::Dvec3 at{lamp.position.x, lamp.position.y, lamp.position.z};
    const brdf_ref::Dvec3 to_light = at - p;
    const f64 d2 = brdf_ref::dot(to_light, to_light);
    f64 a = brdf_ref::distance_attenuation(d2, static_cast<f64>(lamp.reach_m));
    if (a <= 0.0) continue;
    const brdf_ref::Dvec3 l = brdf_ref::normalize(to_light);
    if (cone) {
      a *= brdf_ref::spot_attenuation(-l, brdf_ref::dvec3(lamp.direction),
                                      static_cast<f64>(lamp.cos_inner),
                                      static_cast<f64>(lamp.cos_outer));
    } else {
      const u32 turns = gfx::web_axis_turns16(lamp.direction, lamp.c0_axis);
      a *= brdf_ref::web_attenuation(-l, brdf_ref::dvec3(lamp.direction), turns, decoded.data());
    }
    const brdf_ref::Dvec3 radiance =
        brdf_ref::dvec3(lamp.color) * (static_cast<f64>(lamp.intensity) * a);
    sum = sum + brdf_ref::direct(surface, l, radiance);
  }
  return sum;
}

std::vector<f32> decode(const LampWeb& web) {
  std::vector<f32> out(web.image.halves.size());
  for (u32 i = 0; i < web.image.halves.size(); ++i)
    out[i] = geometry::f16_to_f32(web.image.halves[i]);
  return out;
}

// **A webbed lamp on the floor** against the reference, within R86's allowance (2 % and 0.002):
// one lopsided head 3 m up, its C0 axis along +z, a quarter turn from the basis, so its raised
// side (C90) is the floor's +x half and a shader that turned C the other way, or read C0 from the
// basis, would light the -x half instead; under traced shadows and the maps alike, since nothing
// stands between it and the floor.
void web_on_the_floor(ShadowMode shadows, const char* name) {
  gfx::Device device;
  if (!open_device(device)) return;
  const test::TempDir dir("renderer_lamp_web_floor");
  std::string floor_gltf;
  REQUIRE(write_floor(dir, 8.0f, 8.0f, floor_gltf));
  LampWeb web;
  REQUIRE(make_web(dir, ies_text(90.0, 5.0, 360.0, 15.0, lopsided_head), web));
  FireDesc lamp = head_at(0.0, 3.0f, web, 0.04f);  // a peak of about 5 in the stand-in's units
  lamp.c0_axis = Vec3{0.0f, 0.0f, 1.0f};
  lamp.reach_m = 12.0f;
  WebRig lit, dark;
  if (!lit.build(device, floor_gltf, shadows, std::span<const FireDesc>(&lamp, 1),
                 std::span<const LampWeb>(&web, 1))) {
    REQUIRE_MESSAGE(lit.error == "unavailable", lit.error);
    MESSAGE("skipped: " << std::string(name) << " is not available here");
    return;
  }
  REQUIRE_MESSAGE(dark.build(device, floor_gltf, shadows, {}, {}), dark.error);
  CHECK((lit.renderer.resolve_diagnose() & gfx::k_resolve_diagnose_webs) != 0u);
  CHECK((dark.renderer.resolve_diagnose() & gfx::k_resolve_diagnose_webs) == 0u);
  const Eye eye{Vec3{0.0f, 9.0f, 7.0f}, Vec3{0.0f, 0.0f, 0.0f}, 70.0f * 3.14159265f / 180.0f};
  FrameDesc frame;
  frame.camera.position = WorldPos{eye.at.x, eye.at.y, eye.at.z};
  frame.camera.target = WorldPos{0.0, 0.0, 0.0};
  frame.camera.fov_y = eye.fov_y;
  frame.camera.znear = 0.05f;
  CaptureChannels channels;
  channels.color = false;
  channels.light = true;
  CapturedFrame a, b;
  REQUIRE_MESSAGE(lit.renderer.capture(frame, channels, a, &lit.error), lit.error);
  REQUIRE_MESSAGE(dark.renderer.capture(frame, channels, b, &dark.error), dark.error);
  CHECK(lit.renderer.stats().lamp_lights == 1);
  REQUIRE(a.light.size() == size_t{k_width} * k_height * 3);
  REQUIRE(b.light.size() == a.light.size());
  const std::vector<f32> decoded = decode(web);
  u32 checked = 0, raised = 0;
  f64 worst = 0.0;
  for (u32 py = 2; py < k_height; py += 3) {
    for (u32 px = 2; px < k_width; px += 3) {
      brdf_ref::Dvec3 p, view;
      if (!floor_point(eye, px, py, p, view)) continue;
      if (std::fabs(p.x) > 7.5 || std::fabs(p.z) > 7.5) continue;
      const brdf_ref::Dvec3 want =
          floor_light(p, view, std::span<const FireDesc>(&lamp, 1), decoded, false);
      const u32 i = (py * k_width + px) * 3;
      const f64 wants[3] = {want.x, want.y, want.z};
      for (u32 ch = 0; ch < 3; ++ch) {
        const f64 got = static_cast<f64>(a.light[i + ch]) - static_cast<f64>(b.light[i + ch]);
        const f64 err = std::fabs(got - wants[ch]) / (std::fabs(wants[ch]) * 0.02 + 2e-3);
        worst = std::max(worst, err);
        if (err > 1.0) {
          MESSAGE("pixel " << px << "," << py << " (" << p.x << ", " << p.z << ") channel " << ch
                           << ": " << got << " against the reference's " << wants[ch]);
        }
        CHECK(err <= 1.0);
      }
      ++checked;
      raised += p.x > 1.0 ? 1u : 0u;
    }
  }
  MESSAGE(std::string(name) << ": " << checked << " floor pixels held to the web's reference ("
                            << raised << " on its raised side), worst at " << worst
                            << " of the allowance");
  CHECK(checked > 1000);
  CHECK(raised > 100);
  // The reference itself lights +x the more: 3 m out each way, 45 degrees from the nadir, where
  // the raised side's factor is 1 + 3 sin^2 45 = 2.5.
  const brdf_ref::Dvec3 up{0.0, 1.0, 0.0};
  const brdf_ref::Dvec3 east = floor_light(brdf_ref::Dvec3{3.0, 0.0, 0.0}, up,
                                           std::span<const FireDesc>(&lamp, 1), decoded, false);
  const brdf_ref::Dvec3 west = floor_light(brdf_ref::Dvec3{-3.0, 0.0, 0.0}, up,
                                           std::span<const FireDesc>(&lamp, 1), decoded, false);
  CHECK(east.y > 2.0 * west.y);
}

}  // namespace

// **C turns from the lamp's C0 axis to C90 = C0 x nadir**, on the CPU reference: the lopsided
// head hung straight down with its C0 axis along +z, a quarter turn from the basis's +x, puts
// C90 at +z x -y = +x. Its light 60 degrees out towards +x is the raised side's and towards -x,
// +z and -z the plain one's, alike. The ratio is not the function's 3.25 at 60 degrees but the
// image's: rows 42 and 43 (59.1 and 60.5 degrees), each read from the table's 5-degree nodes,
// hold 3.20 and 3.27, and the reading between them lies between those.
TEST_CASE("lamp web: the reference turns C from the lamp's C0 axis, its raised side at C90") {
  const test::TempDir dir("renderer_lamp_web_turn");
  LampWeb web;
  REQUIRE(make_web(dir, ies_text(90.0, 5.0, 360.0, 15.0, lopsided_head), web));
  const std::vector<f32> decoded = decode(web);
  const Vec3 nadir{0.0f, -1.0f, 0.0f};
  const u32 turns = gfx::web_axis_turns16(nadir, Vec3{0.0f, 0.0f, 1.0f});
  REQUIRE(turns == 16384u);
  const f64 s60 = std::sqrt(3.0) / 2.0;
  const auto read = [&](brdf_ref::Dvec3 to_surface) {
    return brdf_ref::web_attenuation(to_surface, brdf_ref::dvec3(nadir), turns, decoded.data());
  };
  const f64 plus_x = read(brdf_ref::Dvec3{s60, -0.5, 0.0});
  const f64 minus_x = read(brdf_ref::Dvec3{-s60, -0.5, 0.0});
  const f64 plus_z = read(brdf_ref::Dvec3{0.0, -0.5, s60});
  const f64 minus_z = read(brdf_ref::Dvec3{0.0, -0.5, -s60});
  MESSAGE("60 degrees out: +x " << plus_x << ", -x " << minus_x << ", +z " << plus_z << ", -z "
                                << minus_z);
  REQUIRE(minus_x > 0.0);
  const f64 ratio = plus_x / minus_x;
  CHECK(ratio > 3.19);
  CHECK(ratio < 3.28);
  // The plain side's three directions read one column each of the same plain values.
  CHECK(plus_z == doctest::Approx(minus_x).epsilon(1e-4));
  CHECK(minus_z == doctest::Approx(minus_x).epsilon(1e-4));
  // The same head with no named axis (C0 the basis's +x) has its raised side at +x x -y = -z.
  const f64 turned = brdf_ref::web_attenuation(brdf_ref::Dvec3{0.0, -0.5, -s60},
                                               brdf_ref::dvec3(nadir), 0u, decoded.data());
  CHECK(turned == doctest::Approx(plus_x).epsilon(1e-4));
}

TEST_CASE("lamp web: a webbed lamp's floor is the reference's, rays") {
  web_on_the_floor(ShadowMode::RayTraced, "rays");
}

TEST_CASE("lamp web: a webbed lamp's floor is the reference's, maps") {
  web_on_the_floor(ShadowMode::Cascaded, "maps");
}

// **A street of poles** (the roadmap's acceptance): three heads 8 m up and 35 m apart along +x,
// each throwing along the street, over a 100 m by 20 m floor; the street's middle span, |x| <= 35
// and |z| <= 4, read from a linear capture, and its average and its average over its least held to
// the reference's within 2 %. The light the floor returns is read rather than the illuminance,
// since the capture holds the one: over a fully rough grey floor it follows the illuminance but for
// the specular lobe's share, which the reference computes the same. Beside it R239's cone, 70
// degrees, at the same peak: its middle span is the darker, so the web's uniformity is the better.
TEST_CASE("lamp web: a street of poles under a head thrown along it, beside R239's cone") {
  gfx::Device device;
  if (!open_device(device)) return;
  const test::TempDir dir("renderer_lamp_web_street");
  std::string floor_gltf;
  REQUIRE(write_floor(dir, 50.0f, 10.0f, floor_gltf));
  LampWeb web;
  REQUIRE(make_web(dir, ies_text(90.0, 5.0, 180.0, 15.0, street_head), web));
  FireDesc heads[3];
  FireDesc cones[3];
  for (u32 k = 0; k < 3; ++k) {
    // A hundred times the file's candela: the middle span's least light then stands well above
    // the stand-in sun's, which the dark rig takes away again in halves (2^-11 of the sun's).
    heads[k] = head_at(-35.0 + 35.0 * k, 8.0f, web, 100.0f);
    cones[k] = heads[k];
    cones[k].web = 0u;
    cones[k].cos_inner = 1.0f;
    cones[k].cos_outer = static_cast<f32>(std::cos(70.0 * k_pi_d / 180.0));
  }
  const Eye eye{Vec3{0.0f, 45.0f, 30.0f}, Vec3{0.0f, 0.0f, 0.0f}, 70.0f * 3.14159265f / 180.0f};
  FrameDesc frame;
  frame.camera.position = WorldPos{eye.at.x, eye.at.y, eye.at.z};
  frame.camera.target = WorldPos{0.0, 0.0, 0.0};
  frame.camera.fov_y = eye.fov_y;
  frame.camera.znear = 0.1f;
  CaptureChannels channels;
  channels.color = false;
  channels.light = true;
  const std::vector<f32> decoded = decode(web);
  struct Street {
    f64 avg = 0.0, min = 1e30, cpu_avg = 0.0, cpu_min = 1e30;
    u32 n = 0;
  };
  const auto fly = [&](std::span<const FireDesc> lamps, bool cone, Street& out) {
    WebRig lit, dark;
    const std::span<const LampWeb> webs =
        cone ? std::span<const LampWeb>() : std::span<const LampWeb>(&web, 1);
    if (!lit.build(device, floor_gltf, ShadowMode::RayTraced, lamps, webs)) {
      REQUIRE_MESSAGE(lit.error == "unavailable", lit.error);
      return false;
    }
    REQUIRE_MESSAGE(dark.build(device, floor_gltf, ShadowMode::RayTraced, {}, {}), dark.error);
    CapturedFrame a, b;
    REQUIRE_MESSAGE(lit.renderer.capture(frame, channels, a, &lit.error), lit.error);
    REQUIRE_MESSAGE(dark.renderer.capture(frame, channels, b, &dark.error), dark.error);
    for (u32 py = 0; py < k_height; ++py) {
      for (u32 px = 0; px < k_width; ++px) {
        brdf_ref::Dvec3 p, view;
        if (!floor_point(eye, px, py, p, view)) continue;
        if (std::fabs(p.x) > 35.0 || std::fabs(p.z) > 4.0) continue;
        const u32 i = (py * k_width + px) * 3 + 1;  // green: the luminance's largest share
        const f64 got = static_cast<f64>(a.light[i]) - static_cast<f64>(b.light[i]);
        const f64 want = floor_light(p, view, lamps, decoded, cone).y;
        out.avg += got;
        out.cpu_avg += want;
        out.min = std::min(out.min, got);
        out.cpu_min = std::min(out.cpu_min, want);
        ++out.n;
      }
    }
    out.avg /= out.n;
    out.cpu_avg /= out.n;
    return true;
  };
  Street webbed, coned;
  if (!fly(std::span<const FireDesc>(heads, 3), false, webbed)) {
    MESSAGE("skipped: traced shadows are not available here");
    return;
  }
  REQUIRE(fly(std::span<const FireDesc>(cones, 3), true, coned));
  REQUIRE(webbed.n > 1500);  // about 180 by 19 pixels of the street's middle span
  REQUIRE(webbed.min > 0.0);
  REQUIRE(coned.min > 0.0);
  const f64 ratio = webbed.avg / webbed.min;
  const f64 cpu_ratio = webbed.cpu_avg / webbed.cpu_min;
  MESSAGE("street, web: average " << webbed.avg << " (meter " << webbed.cpu_avg
                                  << "), average over least " << ratio << " (meter " << cpu_ratio
                                  << "); R239's cone: average " << coned.avg
                                  << ", average over least " << coned.avg / coned.min);
  CHECK(std::fabs(webbed.avg / webbed.cpu_avg - 1.0) <= 0.02);
  CHECK(std::fabs(ratio / cpu_ratio - 1.0) <= 0.02);
  CHECK(std::fabs(coned.avg / coned.cpu_avg - 1.0) <= 0.02);
  CHECK(ratio < coned.avg / coned.min);
}

// **No web, no pipeline moved**: a floor under R239's cone and the same floor under no lamp make
// the resolve's pipeline with the base's statistics; the same floor under a
// webbed lamp, which sets the bit, makes others — the constant reaches the driver.
namespace {

void set_statistics_switch(const char* value) {
#if defined(_WIN32)
  (void)_putenv_s("ENGINE_PIPELINE_STATISTICS", value);
#else
  (void)setenv("ENGINE_PIPELINE_STATISTICS", value, 1);
#endif
}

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
    (void)_putenv_s("ENGINE_PIPELINE_STATISTICS", "");
#else
    (void)unsetenv("ENGINE_PIPELINE_STATISTICS");
#endif
  }
  StatisticsSwitchRestore(const StatisticsSwitchRestore&) = delete;
  StatisticsSwitchRestore& operator=(const StatisticsSwitchRestore&) = delete;
};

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

TEST_CASE("lamp web: with no profile the resolve's pipelines are the base's") {
  gfx::Device device;
  bool opened = false;
  {
    const StatisticsSwitchRestore restore;
    set_statistics_switch("1");
    opened = open_device(device);
  }
  if (!opened) return;
  const test::TempDir dir("renderer_lamp_web_statistics");
  std::string floor_gltf;
  REQUIRE(write_floor(dir, 8.0f, 8.0f, floor_gltf));
  LampWeb web;
  REQUIRE(make_web(dir, ies_text(90.0, 5.0, 180.0, 15.0, street_head), web));
  const FireDesc head = head_at(0.0, 3.0f, web, 0.04f);
  FireDesc cone = head;
  cone.web = 0u;
  cone.cos_inner = 1.0f;
  cone.cos_outer = 0.2f;
  struct Made {
    const FireDesc* lamp;
    bool webbed;
    size_t from = 0;
  } made[] = {{nullptr, false, 0}, {&cone, false, 0}, {&head, true, 0}};
  Vector<gfx::PipelineCreation> creations;
  for (Made& m : made) {
    gfx::pipeline_creations(device, creations);
    m.from = creations.size();
    WebRig rig;
    const std::span<const FireDesc> lamps =
        m.lamp != nullptr ? std::span<const FireDesc>(m.lamp, 1) : std::span<const FireDesc>();
    const std::span<const LampWeb> webs =
        m.webbed ? std::span<const LampWeb>(&web, 1) : std::span<const LampWeb>();
    if (!rig.build(device, floor_gltf, ShadowMode::RayTraced, lamps, webs)) {
      REQUIRE_MESSAGE(rig.error == "unavailable", rig.error);
      MESSAGE("skipped: traced shadows are not available here");
      return;
    }
    const bool bit = (rig.renderer.resolve_diagnose() & gfx::k_resolve_diagnose_webs) != 0u;
    CHECK(bit == m.webbed);
  }
  gfx::pipeline_creations(device, creations);
  for (const char* entry : {"fs_resolve"}) {
    const Vector<gfx::PipelineStatistic>* none = statistics_of(creations, made[0].from, entry);
    const Vector<gfx::PipelineStatistic>* coned = statistics_of(creations, made[1].from, entry);
    const Vector<gfx::PipelineStatistic>* webbed = statistics_of(creations, made[2].from, entry);
    REQUIRE_MESSAGE(none != nullptr, entry);
    REQUIRE_MESSAGE(coned != nullptr, entry);
    REQUIRE_MESSAGE(webbed != nullptr, entry);
    if (none->empty()) {
      MESSAGE("the driver reports no statistics: the words alone held");
      return;
    }
    // R239's cone and no lamp make one pipeline, the base's; the web makes another.
    CHECK_MESSAGE(same_statistics(*coned, *none), entry);
    CHECK_MESSAGE(!same_statistics(*webbed, *none), entry);
  }
}
