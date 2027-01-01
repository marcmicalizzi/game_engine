// The caster policy's untraced species under a traced picture (docs/subsystems/renderer.md, "The
// caster policy"; roadmap R110). `traced = false` — the sward's — was implemented as "not in the
// ray tracing chain", which under `--raster rt` meant "not drawn": the forest proof of concept's
// v20 grass was simply absent from the ray path's picture. The policy's intent is that no light's
// ray meets the grass, and that stands; the picture is the other contract. So:
//
// - a frame whose picture is rasterized, with traced shadows, keeps the instance out of the chain
//   exactly as before: nothing built for it, nothing wanted, no shadow;
// - the ray path builds its drawn entries, so its primary rays draw it where the policy-off run
//   draws it, word for word, rigid and deformed — and still no shadow ray meets it, which is the
//   top-level mask's doing (gfx.md, "The ray mask");
// - the reference path tracer's camera ray sees it and its light rays do not.
//
// The scene is the shadow fixture's floating cube over the ground (shadow_fixture.h), its mesh
// named the sward's species so the policy applies to it as it does to grass, against the same run
// with `renderer.flora.caster_policy=false`. A cube rather than the card: the card faces away from
// this camera, so its clusters are all casters and the picture has none of it to draw.
#include "shadow_fixture.h"

#include <domain/gfx/cluster_acceleration.h>
#include <domain/gfx/device.h>
#include <domain/gfx/gi_cache.h>
#include <domain/gfx/sward_shade.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/flora_motion.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/reference.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <canopy_reference.h>
#include <cmath>
#include <cstring>
#include <string>
#include <sward_shade_reference.h>

using namespace engine;
using namespace engine::renderer;
using namespace engine::renderer::shadow_fixture;

namespace {

constexpr u32 k_cube = 1;  // the caster's instance

// `renderer.flora.caster_policy` for a scope: read when the scene is made, so the other cases in
// the binary see the default again after it.
struct ScopedPolicy {
  tunables::Tunable* tunable = nullptr;
  std::string previous;
  explicit ScopedPolicy(bool on) {
    tunable = tunables::find("renderer.flora.caster_policy");
    REQUIRE(tunable != nullptr);
    tunable->append_value(previous);
    REQUIRE(tunable->set_from_text(on ? "true" : "false"));
  }
  ~ScopedPolicy() {
    if (tunable != nullptr) (void)tunable->set_from_text(previous);
  }
};

struct Picture {
  CapturedFrame frame;  // the shadow view: black where the sun's ray is blocked; and the ids
  u32 wanted = 0;       // RtStats::wanted + references_wanted: every structure it asked for
  u32 built_here = 0;   // RtStats::wanted alone: the frame's own records, the cache's aside
  u32 untraced = 0;     // FloraStats::untraced
  bool available = true;
  std::string why;
  ReferenceFrame reference;  // direct light only, when asked
  bool referenced = false;
  bool drawn_only_resolved = false;  // R226's switch in the resolved settings: none without meshes
  bool rasterized = false;           // Stats::drawn_only: the frame drew them over its trace
  u32 canopies = 0;                  // GpuScene::canopy_area_count: meshes stating theirs (G304)
};

struct Options {
  RasterMode raster = RasterMode::Hardware;
  bool policy = true;
  bool deform = false;
  bool reference = false;
  // G249's candidates (docs/experiments/grass-shadows-g249.md), each 0 (off) unless a case asks.
  f32 caster_m = 0.0f;   // renderer.sward.caster_m
  f32 contact_m = 0.0f;  // renderer.sward.contact_m, with the thickness below
  f32 contact_thickness_m = 0.03f;
  ShadowMode shadows = ShadowMode::RayTraced;
  bool ground_field = false;  // the ground named the sward's species too: a contact receiver
  u64 frame_index = 7;        // the wave's phase, when deformed
  // The mend's cases (G249): another caster, another camera, the point lights, the shaded view, and
  // the caster a two-sided leaf (foliage optics: lit through itself, as a blade is).
  Caster caster = Caster::cube;
  Vec3 eye = k_eye_local;
  Vec3 target = k_target_local;
  f32 fov_y = 0.9599310886f;
  bool lights = false;
  gfx::ResolveMode view = gfx::ResolveMode::Shadow;
  bool leaf = false;
  // G268's cut and the bounce it is about: renderer.sward.caster_sun_only, renderer.gi.mode=bounce.
  bool sun_only = false;
  bool bounce = false;
  // G269: renderer.sward.caster_error_m, which needs the casters' own records
  // (renderer.rt.caster_instances), and the caster's authored level moved by `level_shift`.
  f32 caster_error_m = 0.0f;
  bool own_records = false;
  Vec3 level_shift{};
  // G250: renderer.sward.canopy_lai, and the cube given a field's motion contract (one part, every
  // vertex at this arc fraction along it, 0 the root and 1 the tip); below 0 it carries none.
  f32 canopy_lai = 0.0f;
  f32 canopy_fraction = -1.0f;
  // G245: renderer.sward.vertex_shade, and the record every vertex of the cube carries (0: none,
  // and the section absent) or, `shade_by_place`, a record a vertex whose age is `age_at` of its own
  // place; renderer.trace.raster_drawn_only, R226's draw over the trace.
  bool vertex_shade = false;
  u32 shade_record = 0;
  bool shade_by_place = false;
  bool drawn_only = false;
  // The leaf's base colour, and the cube the near form of a hand-off whose band is [3, 20) m.
  Vec4 leaf_color{0.2f, 0.4f, 0.1f, 1.0f};
  bool near_role = false;
  // G304: the leaf area the cube's mesh states, drawn and whole; a whole of 0 states none.
  geometry::ClusterFileLeafArea leaf_area{};
  u32 cascades = k_default_shadow_cascades;  // RenderSettings::shadow_cascades, under the maps
};

// An age byte linear in the vertex's place in the cube's own frame (0.5 either way of its axis, 0.5
// to 1.5 up): 0 at one corner, 255 at the far one, about 11 a step of the cube's eight.
u8 age_at(Vec3 p) {
  const f32 age = 85.0f * (p.x + p.y + p.z + 0.5f) + 0.5f;
  return static_cast<u8>(std::min(255.0f, std::max(0.0f, age)));
}

// A tunable set from text for a scope, put back after it.
struct ScopedTunable {
  tunables::Tunable* tunable = nullptr;
  std::string previous;
  ScopedTunable(const char* name, const std::string& value) {
    tunable = tunables::find(name);
    REQUIRE(tunable != nullptr);
    tunable->append_value(previous);
    REQUIRE(tunable->set_from_text(value));
  }
  ~ScopedTunable() {
    if (tunable != nullptr) (void)tunable->set_from_text(previous);
  }
};

Picture draw(const gfx::Device& device, const Options& options) {
  Picture out;
  const ScopedPolicy policy(options.policy);
  const ScopedTunable caster("renderer.sward.caster_m", std::to_string(options.caster_m));
  const ScopedTunable contact("renderer.sward.contact_m", std::to_string(options.contact_m));
  const ScopedTunable thickness("renderer.sward.contact_thickness_m",
                                std::to_string(options.contact_thickness_m));
  const ScopedTunable sun_only("renderer.sward.caster_sun_only",
                               options.sun_only ? "true" : "false");
  const ScopedTunable gi("renderer.gi.mode", options.bounce ? "bounce" : "off");
  const ScopedTunable coarse("renderer.sward.caster_error_m",
                             std::to_string(options.caster_error_m));
  const ScopedTunable own("renderer.rt.caster_instances", options.own_records ? "true" : "false");
  SceneData data;
  std::string error;
  REQUIRE_MESSAGE(make_scene(options.caster, data, error, 0.0f, Vec3{}, options.level_shift),
                  error);
  const ScopedTunable canopy("renderer.sward.canopy_lai", std::to_string(options.canopy_lai));
  // A cube given a field's contract is posed by the field stage: with no wind it stands at rest to
  // the bit (deform.slang's field pose), so every canopy run draws the same pixels; 1 is the
  // default.
  const ScopedTunable calm("renderer.flora.wind_strength",
                           options.canopy_fraction >= 0.0f ? "0" : "1");
  const ScopedTunable shade("renderer.sward.vertex_shade", options.vertex_shade ? "true" : "false");
  const ScopedTunable over("renderer.trace.raster_drawn_only",
                           options.drawn_only ? "true" : "false");
  if (options.shade_record != 0u) {
    const u32 first = data.parts[k_cube].first_vertex;
    const u32 end = k_cube + 1 < data.parts.size()
                        ? data.parts[k_cube + 1].first_vertex
                        : static_cast<u32>(data.lod.mesh.vertices.size());
    geometry::ClusterFileSwardVertex record;
    static_assert(sizeof(record) == sizeof(options.shade_record));
    // Through void*: the record has member initializers, and GCC refuses a memcpy into such a type
    // from anything but bytes (-Wclass-memaccess).
    std::memcpy(static_cast<void*>(&record), &options.shade_record, sizeof(record));
    data.sources[k_cube].sward_vertices.resize(end - first, record);
  }
  if (options.shade_by_place) {
    const u32 first = data.parts[k_cube].first_vertex;
    for (u32 v = first; v < data.lod.mesh.vertices.size(); ++v) {  // the cube is the last mesh
      geometry::ClusterFileSwardVertex record;
      record.age = age_at(data.lod.mesh.vertices[v]);
      data.sources[k_cube].sward_vertices.push_back(record);
    }
  }
  if (options.near_role) {
    gfx::set_instance_handoff(data.instances[k_cube], gfx::k_instance_handoff_near,
                              gfx::pack_handoff_band(3.0f, 20.0f), 0u);
  }
  data.sources[k_cube].species = "sward";  // the field species' policy: never met by a light's ray
  data.sources[k_cube].leaf_area = options.leaf_area;
  if (options.ground_field) data.sources[k_ground].species = "sward";
  if (options.canopy_fraction >= 0.0f) {
    // One blade's contract over the whole cube: a parentless part rooted at the mesh's origin, and
    // every vertex's record at the one fraction (never all zero: 0 is the "no contract" word).
    const u32 first = data.parts[k_cube].first_vertex;
    const u32 end = k_cube + 1 < data.parts.size()
                        ? data.parts[k_cube + 1].first_vertex
                        : static_cast<u32>(data.lod.mesh.vertices.size());
    geometry::ClusterFileMotionPart part;
    part.pivot = Vec3{};
    part.direction = Vec3{0.0f, 1.0f, 0.0f};
    part.length = 1.0f;
    data.sources[k_cube].motion_parts.push_back(part);
    geometry::ClusterFileMotionVertex record;
    record.part = 0;
    record.weight = static_cast<u16>(std::max(1.0f, options.canopy_fraction * 65535.0f + 0.5f));
    data.sources[k_cube].motion_vertices.resize(end - first, record);
  }
  if (options.leaf) {
    // A leaf as an exporter states one (two-sided, KHR_materials_diffuse_transmission's share).
    assets::Material leaf;
    leaf.name = "leaf";
    leaf.base_color = options.leaf_color;
    leaf.metallic = 0.0f;
    leaf.double_sided = true;
    leaf.transmission = 0.5f;
    data.sources[k_cube].data.materials.push_back(leaf);
    std::fill(data.sources[k_cube].part_material.begin(), data.sources[k_cube].part_material.end(),
              0);
  }
  RenderSettings settings;
  settings.raster = options.raster;
  settings.shadows = options.shadows;
  settings.lights = options.lights;  // the sun alone unless a case asks
  settings.shadow_cascades = options.cascades;
  if (options.deform) {
    settings.deform = true;
    settings.deform_kind = gfx::k_deform_wave;
    settings.deform_amplitude = 0.02f;
  }
  ResolvedSettings resolved;
  resolve_settings(settings, device.features(), &data, resolved);
  const RenderAvailability availability = check_availability(resolved, device.features());
  if (availability != RenderAvailability::Ok ||
      (options.reference && !reference_available(resolved, device, &error))) {
    out.available = false;
    out.why =
        availability != RenderAvailability::Ok ? unavailable_reason(availability, device) : error;
    return out;
  }
  out.drawn_only_resolved = resolved.trace_raster_drawn_only;
  GpuScene scene;
  REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
  out.untraced = scene.flora_stats().untraced;
  out.canopies = scene.canopy_area_count();
  SceneRenderer renderer;
  SceneRenderer::Desc desc;
  desc.width = k_width;
  desc.height = k_height;
  REQUIRE_MESSAGE(renderer.create(device, scene, resolved, desc, &error), error);
  const Mat4 rotation = fixture_frame();
  FrameDesc frame;
  frame.camera.position = absolute(WorldPos::origin(), to_world(rotation, options.eye));
  frame.camera.target = absolute(WorldPos::origin(), to_world(rotation, options.target));
  frame.camera.fov_y = options.fov_y;
  frame.view_mode = static_cast<u32>(options.view);
  frame.frame_index = options.frame_index;  // the wave's phase, when deformed
  CaptureChannels channels;
  channels.color = true;
  channels.ids = true;
  // Twice: the chain's counts are read back a frame late.
  REQUIRE_MESSAGE(renderer.capture(frame, channels, out.frame, &error), error);
  REQUIRE_MESSAGE(renderer.capture(frame, channels, out.frame, &error), error);
  // The frame's own records and, with the resident cluster cache, the references to its cached
  // structures: together every structure the frame's top level names.
  out.wanted = renderer.stats().rt.wanted + renderer.stats().rt.references_wanted;
  out.built_here = renderer.stats().rt.wanted;
  out.rasterized = renderer.stats().drawn_only;
  if (options.reference) {
    ReferenceRenderer reference;
    REQUIRE_MESSAGE(reference.create(device, scene, renderer, {}, &error), error);
    ReferenceSettings rs;
    rs.spp = 1;
    rs.batch = 1;
    rs.max_bounces = 0;  // direct light alone: the sun's shadow ray is the one light query
    rs.pixel_center = true;
    rs.frame_index = frame.frame_index;
    REQUIRE_MESSAGE(reference.render(frame.camera, rs, out.reference, &error), error);
    out.referenced = true;
    reference.destroy();
  }
  renderer.destroy();
  scene.destroy();
  return out;
}

u32 instance_at(const Picture& p, u32 pixel) { return p.frame.ids[u64{pixel} * k_id_words]; }

u32 pixels_of(const Picture& p, u32 instance) {
  u32 n = 0;
  for (u32 px = 0; px < k_width * k_height; ++px)
    n += instance_at(p, px) == instance ? 1u : 0u;
  return n;
}

// The fixture's `is_ground` and `id_differences` take a Shot; the same on a Picture.
bool is_ground_px(const Picture& p, u32 pixel) { return instance_at(p, pixel) == k_ground; }

u32 id_differences_of(const Picture& a, const Picture& b) {
  u32 out = 0;
  for (u32 w = 0; w < a.frame.ids.size() && w < b.frame.ids.size(); ++w)
    out += a.frame.ids[w] != b.frame.ids[w] ? 1u : 0u;
  return out + (a.frame.ids.size() != b.frame.ids.size() ? 1u : 0u);
}

u32 color_differences(const Picture& a, const Picture& b) {
  u32 out = 0;
  for (u32 px = 0; px < k_width * k_height; ++px) {
    bool differ = false;
    for (u32 c = 0; c < 3; ++c)
      differ = differ || a.frame.color[u64{px} * 4 + c] != b.frame.color[u64{px} * 4 + c];
    out += differ ? 1u : 0u;
  }
  return out;
}

u32 shadowed_ground(const Picture& p) {
  u32 n = 0;
  for (u32 px = 0; px < k_width * k_height; ++px)
    n += is_ground_px(p, px) && p.frame.color[u64{px} * 4] == 0 ? 1u : 0u;
  return n;
}

}  // namespace

TEST_CASE("renderer: a moved instance keeps its caster policy and every flag but the scale's") {
  // A move changes the placement and nothing else (renderer.md, "Moving an instance").
  // `gfx::set_instance_placement` writes the flags from the scale alone; until 2026-10-31
  // `place_instances` let it, so a moved instance lost its species' caster policy (an untraced one
  // became traced, a one-cascade one cast into every cascade) and its static-structure bit.
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const ScopedPolicy policy(true);
  SceneData data;
  std::string error;
  REQUIRE_MESSAGE(make_scene(Caster::cube, data, error), error);
  data.sources[k_cube].species = "sward";  // untraced, one cascade, at rest
  RenderSettings settings;
  settings.shadows = ShadowMode::Cascaded;
  ResolvedSettings resolved;
  resolve_settings(settings, gpu.device.features(), &data, resolved);
  const u32 cube_mesh = data.instances[k_cube].mesh;
  data.mesh_fit.resize(data.parts.size(), Mat4::identity());  // the fixture's meshes are not fitted
  GpuScene scene;
  REQUIRE_MESSAGE(scene.create(gpu.device, data, resolved, &error), error);
  const u32 before = scene.instance_flags(k_cube);
  REQUIRE((before & gfx::k_instance_untraced) != 0);
  REQUIRE((before & gfx::k_instance_cascade_mask) != 0);
  SceneInstance moved;
  CAPTURE(cube_mesh);
  moved.mesh = scene.instance_mesh(k_cube);
  REQUIRE(moved.mesh == cube_mesh);
  moved.transform.position = Vec3{0.5f, 0.0f, -0.25f};
  moved.transform.scale = Vec3{1.5f, 1.0f, 1.0f};  // not uniform: the one bit a move may change
  const u32 index = k_cube;
  REQUIRE_MESSAGE(scene.place_instances(std::span<const u32>(&index, 1),
                                        std::span<const SceneInstance>(&moved, 1), &error),
                  error);
  const u32 after = scene.instance_flags(k_cube);
  CHECK((after & ~gfx::k_instance_uniform_scale) == (before & ~gfx::k_instance_uniform_scale));
  CHECK((after & gfx::k_instance_uniform_scale) == 0);
  // And back to a uniform scale: the bit is the placement's again.
  moved.transform.scale = Vec3{2.0f, 2.0f, 2.0f};
  REQUIRE_MESSAGE(scene.place_instances(std::span<const u32>(&index, 1),
                                        std::span<const SceneInstance>(&moved, 1), &error),
                  error);
  CHECK(scene.instance_flags(k_cube) ==
        ((before & ~gfx::k_instance_uniform_scale) | gfx::k_instance_uniform_scale));
}

TEST_CASE("renderer: an untraced instance is drawn by the ray path and met by no light's ray") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const Picture hw = draw(gpu.device, Options{RasterMode::Hardware, true, false, false});
  if (!hw.available) {
    MESSAGE("ray-traced shadows unavailable here: " << hw.why);
    return;
  }
  const Picture hw_all = draw(gpu.device, Options{RasterMode::Hardware, false, false, false});
  CHECK(hw.untraced == 1);
  CHECK(hw_all.untraced == 0);
  // The witness: with the policy off the cube throws a real shadow onto the ground in view.
  const u32 cast = shadowed_ground(hw_all);
  CHECK(cast > 200);
  // A rasterized picture with traced shadows: nothing changes. The cube is drawn (by the
  // rasterizer), casts nothing, and the chain wants nothing for it — fewer structures than the
  // policy-off frame, which wants the cube's drawn clusters and its casters.
  CHECK(pixels_of(hw, k_cube) == pixels_of(hw_all, k_cube));
  CHECK(shadowed_ground(hw) == 0);
  CHECK(hw.wanted < hw_all.wanted);

  const Picture rt = draw(gpu.device, Options{RasterMode::RayTrace, true, false, false});
  if (!rt.available) {
    MESSAGE("rt path unavailable here: " << rt.why);
    return;
  }
  const Picture rt_all = draw(gpu.device, Options{RasterMode::RayTrace, false, false, false});
  u32 culled_clusters = 0;
  u32 cube_clusters = 0;
  {
    SceneData data;
    std::string error;
    REQUIRE_MESSAGE(make_scene(Caster::cube, data, error), error);
    culled_clusters = cone_culled(data, cube_clusters);
  }
  const u32 id_diff = id_differences_of(rt, rt_all);
  MESSAGE("cube " << pixels_of(rt, k_cube) << " px on the ray path with the policy, "
                  << pixels_of(rt_all, k_cube) << " without it, " << pixels_of(hw, k_cube)
                  << " rasterized; " << id_diff << " id words differ; shadowed ground "
                  << shadowed_ground(rt) << " / " << shadowed_ground(rt_all) << " / "
                  << shadowed_ground(hw) << " / " << cast << "; structures wanted hw " << hw.wanted
                  << " / " << hw_all.wanted << ", rt " << rt.wanted << " / " << rt_all.wanted
                  << " (built by the frame itself, rt: " << rt.built_here << " / "
                  << rt_all.built_here << "); the cube's clusters " << cube_clusters << ", "
                  << culled_clusters << " facing away");
  // The primary rays draw the cube where the policy-off run draws it, word for word: before R110
  // every one of its pixels held the ground behind it.
  CHECK(pixels_of(rt, k_cube) > 1000);
  CHECK(id_diff == 0);
  // And no shadow ray meets it: the ground is lit where the policy-off run's is shadowed.
  CHECK(shadowed_ground(rt_all) > 200);
  CHECK(shadowed_ground(rt) == 0);
  // The chain wants the cube's drawn clusters on the ray path and none of its casters: the
  // facing clusters above the hw frame's, the cube's back faces fewer than the policy-off frame's.
  CHECK(rt.wanted - hw.wanted == cube_clusters - culled_clusters);
  CHECK(rt_all.wanted - rt.wanted == culled_clusters);

  // Deformed: every instance read out of the pool, the cube's drawn entries built from their
  // blocks, and the resolve reading the same blocks through the pair table.
  const Picture rt_wave = draw(gpu.device, Options{RasterMode::RayTrace, true, true, false});
  const Picture rt_wave_all = draw(gpu.device, Options{RasterMode::RayTrace, false, true, false});
  MESSAGE("deformed: " << id_differences_of(rt_wave, rt_wave_all) << " id words differ, cube "
                       << pixels_of(rt_wave, k_cube) << " px, shadowed ground "
                       << shadowed_ground(rt_wave) << " / " << shadowed_ground(rt_wave_all));
  CHECK(pixels_of(rt_wave, k_cube) > 1000);
  CHECK(id_differences_of(rt_wave, rt_wave_all) == 0);
  CHECK(shadowed_ground(rt_wave) == 0);
  CHECK(shadowed_ground(rt_wave_all) > 200);
}

TEST_CASE(
    "renderer: the reference path tracer sees an untraced instance and is not shadowed by it") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const Picture on = draw(gpu.device, Options{RasterMode::Hardware, true, false, true});
  if (!on.available || !on.referenced) {
    MESSAGE("no reference here: " << on.why);
    return;
  }
  const Picture off = draw(gpu.device, Options{RasterMode::Hardware, false, false, true});
  REQUIRE(off.referenced);
  REQUIRE(on.reference.width == k_width);
  // The region the policy-off cube shadows (the resolve's rays say where), and the ground the sun
  // reaches in both.
  f64 shade_on = 0.0;
  f64 shade_off = 0.0;
  f64 lit_on = 0.0;
  u32 shade = 0;
  u32 lit = 0;
  u32 cube = 0;
  u32 cube_differ = 0;
  for (u32 px = 0; px < k_width * k_height; ++px) {
    const f32* a = &on.reference.hdr[u64{px} * 4];
    const f32* b = &off.reference.hdr[u64{px} * 4];
    if (instance_at(on, px) == k_cube && instance_at(off, px) == k_cube) {
      // The camera ray meets the cube in both: the same surface, lit the same.
      ++cube;
      const f32 scale = std::max(std::fabs(b[1]), 1e-4f);
      cube_differ += std::fabs(a[1] - b[1]) > 1e-3f * scale ? 1u : 0u;
      continue;
    }
    if (!is_ground_px(on, px) || !is_ground_px(off, px)) continue;
    if (off.frame.color[u64{px} * 4] == 0) {
      ++shade;
      shade_on += static_cast<f64>(a[1]);
      shade_off += static_cast<f64>(b[1]);
    } else {
      ++lit;
      lit_on += static_cast<f64>(a[1]);
    }
  }
  REQUIRE(shade > 200);
  REQUIRE(lit > 200);
  REQUIRE(cube > 1000);
  shade_on /= shade;
  shade_off /= shade;
  lit_on /= lit;
  MESSAGE("reference, direct light: ground the cube shadows "
          << shade_on << " with the policy, " << shade_off << " without; lit " << lit_on
          << "; cube " << cube << " px, " << cube_differ << " differ");
  // The policy-off reference shadows the ground (direct light only: black), the policy's does not:
  // there the shadowed region is as bright as the rest of the lit ground.
  CHECK(shade_off < 0.05 * lit_on);
  CHECK(shade_on > 0.8 * lit_on);
  // Its camera ray sees the cube (the frame built its drawn entries, `rt_complete`): every cube
  // pixel the same as the policy-off reference's, where before R110 it held the ground behind.
  CHECK(cube_differ <= cube / 100);
}

namespace {
// The ground pixels whose shadow answer differs between two pictures of the same camera.
u32 shadow_differences(const Picture& a, const Picture& b) {
  u32 n = 0;
  for (u32 px = 0; px < k_width * k_height; ++px) {
    if (!is_ground_px(a, px) || !is_ground_px(b, px)) continue;
    n += (a.frame.color[u64{px} * 4] == 0) != (b.frame.color[u64{px} * 4] == 0) ? 1u : 0u;
  }
  return n;
}
}  // namespace

TEST_CASE("renderer: a field-kind instance inside renderer.sward.caster_m casts on the ray path") {
  // G249 candidate d (docs/experiments/grass-shadows-g249.md; renderer.md, "The caster policy"):
  // inside the radius the sward's instance takes the caster bit, so the lights' rays meet the
  // clusters the ray path built for its picture, and its shadow moves with its pose. Outside the
  // radius, and with the radius 0, the policy's "never" holds as before.
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  Options off{RasterMode::RayTrace, true, false, false};
  const Picture none = draw(gpu.device, off);
  if (!none.available) {
    MESSAGE("rt path unavailable here: " << none.why);
    return;
  }
  Options near = off;
  near.caster_m = 100.0f;  // the cube's origin is about 6 m from the eye
  const Picture cast = draw(gpu.device, near);
  Options short_reach = off;
  short_reach.caster_m = 1.0f;
  const Picture beyond = draw(gpu.device, short_reach);
  const Picture traced = draw(gpu.device, Options{RasterMode::RayTrace, false, false, false});
  MESSAGE("shadowed ground: radius 0 "
          << shadowed_ground(none) << ", 100 m " << shadowed_ground(cast) << ", 1 m "
          << shadowed_ground(beyond) << ", the policy off " << shadowed_ground(traced)
          << "; structures wanted " << none.wanted << " / " << cast.wanted);
  CHECK(shadowed_ground(none) == 0);
  CHECK(shadowed_ground(beyond) == 0);
  CHECK(shadowed_ground(cast) > 200);
  // The radius builds nothing: the frame's structures are the ones its picture asked for.
  CHECK(cast.wanted == none.wanted);
  // The same picture: only the mask changed.
  CHECK(id_differences_of(cast, none) == 0);
  // Its shadow is the drawn clusters' (the facing ones): at most the policy-off shadow, which has
  // the cube's back faces as casters too.
  CHECK(shadowed_ground(cast) <= shadowed_ground(traced));

  // And it moves: the same camera at two phases of the wave, the cube's pose and its shadow apart.
  Options wave = near;
  wave.deform = true;
  const Picture a = draw(gpu.device, wave);
  wave.frame_index = 23;
  const Picture b = draw(gpu.device, wave);
  MESSAGE("deformed: shadowed ground " << shadowed_ground(a) << " / " << shadowed_ground(b) << ", "
                                       << shadow_differences(a, b) << " ground pixels differ");
  CHECK(shadowed_ground(a) > 200);
  CHECK(shadow_differences(a, b) > 0);
}

TEST_CASE(
    "renderer: renderer.sward.caster_sun_only keeps the sun's blade shadow, not the bounce's") {
  // G268's cut (docs/experiments/grass-shadows-g249.md, "8. What the sward's shadows cost"): inside
  // renderer.sward.caster_m the field-kind instance keeps the caster bit the sun's rays trace with
  // and loses the bounce's own bit, which the bounce's rays then trace alone. So the sun's shadow
  // is the radius's, pixel for pixel, and the indirect light is no longer occluded by the instance.
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  Options near{RasterMode::RayTrace, true, false, false};
  near.caster_m = 100.0f;
  const Picture cast = draw(gpu.device, near);
  if (!cast.available) {
    MESSAGE("rt path unavailable here: " << cast.why);
    return;
  }
  Options cut = near;
  cut.sun_only = true;
  const Picture sun = draw(gpu.device, cut);
  MESSAGE("shadowed ground: the radius " << shadowed_ground(cast) << ", with the cut "
                                         << shadowed_ground(sun) << ", "
                                         << color_differences(cast, sun) << " pixels differ");
  CHECK(shadowed_ground(cast) > 200);
  CHECK(color_differences(cast, sun) == 0);
  CHECK(id_differences_of(cast, sun) == 0);

  // The bounce: the shaded view at the radius, twice, against the cut and against no radius.
  Options lit = near;
  lit.view = gfx::ResolveMode::Shaded;
  lit.bounce = true;
  const Picture a = draw(gpu.device, lit);
  const Picture again = draw(gpu.device, lit);
  Options lit_cut = lit;
  lit_cut.sun_only = true;
  const Picture b = draw(gpu.device, lit_cut);
  Options lit_none = lit;
  lit_none.caster_m = 0.0f;
  const Picture none = draw(gpu.device, lit_none);
  MESSAGE("shaded with the bounce, pixels that differ: the radius twice "
          << color_differences(a, again) << ", the radius and the cut " << color_differences(a, b)
          << ", the radius and none " << color_differences(a, none) << ", the cut and none "
          << color_differences(b, none));
  CHECK(color_differences(a, again) == 0);  // the bounce is the frame's function
  CHECK(color_differences(a, b) > 0);       // and the cut takes the instance out of it
  CHECK(id_differences_of(a, b) == 0);
}

TEST_CASE("renderer: the sward's caster flags need the radius and the switch both") {
  // G268 (docs/experiments/grass-shadows-g249.md, "The first cut"): `sward_casters` sets the top
  // level's sun-only flag, and `sward_gi_step_flags` the bounce's mask flag, only with a radius and
  // `renderer.sward.caster_sun_only` both; either alone writes and traces every mask the frame
  // wrote before the cut. No device: the two functions the frame calls, against the tunables.
  const f32 radii[] = {0.0f, 0.5f, 12.0f, 100.0f};
  u32 wrong = 0;
  u32 cut = 0;
  for (const bool on : {false, true}) {
    const ScopedTunable sun_only("renderer.sward.caster_sun_only", on ? "true" : "false");
    for (const f32 radius : radii) {
      const ScopedTunable caster("renderer.sward.caster_m", std::to_string(radius));
      gfx::TlasReferenceParams references{};
      references.field_caster_flags = 0xffffffffu;  // whatever was there is overwritten
      sward_casters(references, true);
      const bool both = on && radius > 0.0f;
      cut += both ? 1u : 0u;
      wrong += std::fabs(references.field_caster_m - radius) > 1.0e-6f ? 1u : 0u;
      wrong +=
          references.field_caster_flags != (both ? gfx::k_field_caster_sun_only : 0u) ? 1u : 0u;
      wrong +=
          sward_gi_step_flags(references) != (both ? gfx::k_gi_step_bounce_mask : 0u) ? 1u : 0u;
    }
  }
  // The bounce's flag also asks the radius itself, whatever the top level's flags say.
  gfx::TlasReferenceParams no_radius{};
  no_radius.field_caster_flags = gfx::k_field_caster_sun_only;
  MESSAGE(cut << " of 8 settings cut; " << wrong << " fields wrong");
  CHECK(cut == 3);
  CHECK(wrong == 0);
  CHECK(sward_gi_step_flags(no_radius) == 0u);
}

TEST_CASE("renderer: the near field's coarser caster needs the radius, the error and own records") {
  // G269 (docs/experiments/grass-shadows-g249.md, section 9): the cull's two words and the top
  // level's `k_field_caster_coarse` are set together, and only with `renderer.sward.caster_m`,
  // `renderer.sward.caster_error_m` and a frame that keeps the casters in records of their own on
  // the ray path; otherwise the raster words are the two the frame always wrote, then zeros.
  u32 wrong = 0;
  u32 coarse = 0;
  for (const f32 radius : {0.0f, 12.0f}) {
    const ScopedTunable caster("renderer.sward.caster_m", std::to_string(radius));
    for (const f32 error_m : {0.0f, 0.25f}) {
      const ScopedTunable level("renderer.sward.caster_error_m", std::to_string(error_m));
      for (const bool own_records : {false, true}) {
        const bool on = radius > 0.0f && error_m > 0.0f && own_records;
        coarse += on ? 1u : 0u;
        gfx::TlasReferenceParams references{};
        sward_casters(references, own_records);
        wrong +=
            ((references.field_caster_flags & gfx::k_field_caster_coarse) != 0u) != on ? 1u : 0u;
        const Vec4 raster = sward_cull_raster(3.0f, 2.0f, own_records);
        wrong += raster.x != 3.0f || raster.y != 2.0f ? 1u : 0u;
        wrong += raster.z != (on ? radius : 0.0f) ? 1u : 0u;
        wrong += std::fabs(raster.w - (on ? error_m : 0.0f)) > 1.0e-6f ? 1u : 0u;
      }
    }
  }
  MESSAGE(coarse << " of 8 settings coarse; " << wrong << " fields wrong");
  CHECK(coarse == 1);
  CHECK(wrong == 0);
}

TEST_CASE("renderer: renderer.sward.caster_error_m casts a coarser cut and not the drawn one") {
  // G269 (docs/experiments/grass-shadows-g249.md, section 9): inside renderer.sward.caster_m, with
  // renderer.sward.caster_error_m, a field-kind instance's lights' rays meet a cut of its own at
  // that world error, in its caster record, and not its drawn clusters. The cube carries one
  // authored level above it, the same cube moved 1.5 m sideways at 0.5 m of error, so the shadow
  // says which cut cast it: the radius alone casts the drawn cube's, the error past 0.5 m the moved
  // cube's (which the picture never draws, so its ids are the radius's), and an error under it
  // takes the drawn cluster itself, which the drawn record no longer casts: no shadow at all.
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  Options near{RasterMode::RayTrace, true, false, false};
  near.caster_m = 100.0f;
  near.own_records = true;  // R140: the coarser cut is the casters' own records' alone
  near.level_shift = Vec3{0.0f, 0.0f, -1.5f};
  const Picture drawn = draw(gpu.device, near);
  if (!drawn.available) {
    MESSAGE("rt path unavailable here: " << drawn.why);
    return;
  }
  Options coarse = near;
  coarse.caster_error_m = 1.0f;
  const Picture moved = draw(gpu.device, coarse);
  Options finer = near;
  finer.caster_error_m = 0.1f;
  const Picture none = draw(gpu.device, finer);
  u32 only_drawn = 0;  // ground the drawn cube shadows and the moved one leaves lit
  u32 only_moved = 0;
  for (u32 px = 0; px < k_width * k_height; ++px) {
    if (!is_ground_px(drawn, px) || !is_ground_px(moved, px)) continue;
    const bool a = drawn.frame.color[u64{px} * 4] == 0;
    const bool b = moved.frame.color[u64{px} * 4] == 0;
    only_drawn += a && !b ? 1u : 0u;
    only_moved += b && !a ? 1u : 0u;
  }
  MESSAGE("shadowed ground: the drawn cut "
          << shadowed_ground(drawn) << ", the coarser cut " << shadowed_ground(moved) << " ("
          << only_drawn << " only the drawn's, " << only_moved
          << " only the coarser's), an error under the level " << shadowed_ground(none)
          << "; structures wanted " << drawn.wanted << " / " << moved.wanted << " / " << none.wanted
          << "; ids differing from the radius's " << id_differences_of(drawn, moved) << " / "
          << id_differences_of(drawn, none));
  CHECK(shadowed_ground(drawn) > 200);
  CHECK(shadowed_ground(moved) > 200);
  CHECK(only_drawn > 100);  // the drawn cube casts nothing under the error
  CHECK(only_moved > 100);  // and the moved cube does, which no camera ray meets:
  CHECK(id_differences_of(drawn, moved) == 0);
  CHECK(id_differences_of(drawn, none) == 0);
  CHECK(moved.wanted > drawn.wanted);  // the coarser cut's structures are the frame's own
  CHECK(shadowed_ground(none) == 0);
}

TEST_CASE("renderer: renderer.sward.contact_m shadows the ground under a field-kind instance") {
  // G249 candidate c (docs/experiments/grass-shadows-g249.md): the sun's contact shadow marched
  // through the visibility buffer. With shadows off, the only shadow is the march's: a ground that
  // is a receiver (named the sward's species here) darkens where the sun's line from it passes
  // behind the field-kind cube, on every tier; with the length 0 nothing is asked.
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  Options off{};
  off.shadows = ShadowMode::Off;
  off.ground_field = true;
  const Picture none = draw(gpu.device, off);
  REQUIRE(none.available);
  Options on = off;
  on.contact_m = 2.0f;            // the cube's underside is 0.5 m up, the sun 53 degrees
  on.contact_thickness_m = 1.0f;  // the cube's depth: a march behind its face is inside it
  const Picture contact = draw(gpu.device, on);
  // A ground that is no receiver takes nothing from the march.
  Options plain = on;
  plain.ground_field = false;
  const Picture not_receiver = draw(gpu.device, plain);
  MESSAGE("shadowed ground: contact off " << shadowed_ground(none) << ", on "
                                          << shadowed_ground(contact) << ", the ground no receiver "
                                          << shadowed_ground(not_receiver));
  CHECK(shadowed_ground(none) == 0);
  CHECK(shadowed_ground(not_receiver) == 0);
  CHECK(shadowed_ground(contact) > 200);
  CHECK(id_differences_of(contact, none) == 0);

  // It moves with the pose the frame drew.
  Options wave = on;
  wave.deform = true;
  const Picture a = draw(gpu.device, wave);
  wave.frame_index = 23;
  const Picture b = draw(gpu.device, wave);
  MESSAGE("deformed: shadowed ground " << shadowed_ground(a) << " / " << shadowed_ground(b) << ", "
                                       << shadow_differences(a, b) << " ground pixels differ");
  CHECK(shadowed_ground(a) > 200);
  CHECK(shadow_differences(a, b) > 0);
}

namespace {
// A picture's pixels of the caster (the leaf), those the sun's answer was asked for (0 or 255: with
// shadows off a pixel either keeps the sun or the march took it), and those it took.
struct SheetCount {
  u32 pixels = 0;
  u32 asked = 0;
  u32 shadowed = 0;
};
SheetCount sheet_count(const Picture& p) {
  SheetCount out;
  for (u32 px = 0; px < k_width * k_height; ++px) {
    if (instance_at(p, px) != k_cube) continue;
    const u8 c = p.frame.color[u64{px} * 4];
    out.pixels += 1;
    out.asked += c == 0 || c == 255 ? 1u : 0u;
    out.shadowed += c == 0 ? 1u : 0u;
  }
  return out;
}
}  // namespace

TEST_CASE("renderer: renderer.sward.contact_m leaves a leaf's own sheet lit from either side") {
  // G249's mend (docs/experiments/grass-shadows-g249.md, section 4): a blade lit through itself,
  // seen from its dark side, marches towards the sun behind its own sheet, and every sample whose
  // pixel shows that sheet a little nearer was taken as an occluder, so a backlit blade lost its
  // translucent sun to itself. One two-sided leaf alone (nothing else is field kind), shadows off
  // so the march is the only answer, the walk's length and the defaults' 16 steps and 3 cm: from
  // its sun side and from its dark side the term is 1 on every pixel of it that asks.
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  Options behind{};
  behind.shadows = ShadowMode::Off;
  behind.caster = Caster::sheet;
  behind.leaf = true;
  behind.contact_m = 0.5f;
  Options front = behind;  // the camera on the sun's side, mirrored
  front.eye = Vec3{6.0f, 3.0f, 1.2f};
  front.target = Vec3{0.6f, 0.5f, 0.0f};
  const Picture back_lit = draw(gpu.device, behind);
  REQUIRE(back_lit.available);
  const Picture front_lit = draw(gpu.device, front);
  const SheetCount b = sheet_count(back_lit);
  const SheetCount f = sheet_count(front_lit);
  MESSAGE("leaf pixels: lit from behind " << b.pixels << " (asked " << b.asked << ", shadowed "
                                          << b.shadowed << "), from the front " << f.pixels
                                          << " (asked " << f.asked << ", shadowed " << f.shadowed
                                          << ")");
  CHECK(b.asked > 200);
  CHECK(f.asked > 200);
  CHECK(b.shadowed == 0);
  CHECK(f.shadowed == 0);
}

TEST_CASE("renderer: renderer.sward.contact_m's thickness holds at 2 m and at 29 m") {
  // G249's mend (docs/experiments/grass-shadows-g249.md, section 4): the thickness is metres of
  // view depth at any range. It was a window (1e-3 w, thickness], which a 3 cm thickness closes at
  // 30 m, inside the 30 m reach. The slab (6 cm through, 0.5 to 1.5 m up) over a ground that
  // receives, the march 2 m, 3 cm thick, seen from 2 m, 20 m and 29 m with the field of view
  // narrowed so a pixel is the same width on the ground at each: the three find it alike.
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  Options base{};
  base.shadows = ShadowMode::Off;
  base.ground_field = true;
  base.caster = Caster::slab;
  base.contact_m = 2.0f;
  const Vec3 strip{-0.75f, 0.0f, 0.0f};  // the ground under the slab along the sun
  const Vec3 away = normalize(Vec3{-1.0f, 0.6f, 0.25f});
  const f32 half = std::tan(0.5f * 0.9599310886f);
  const f32 distances[3] = {2.0f, 20.0f, 29.0f};
  u32 counts[3] = {};
  for (u32 i = 0; i < 3; ++i) {
    Options o = base;
    o.eye = strip + away * distances[i];
    o.target = strip;
    o.fov_y = 2.0f * std::atan(half * 2.0f / distances[i]);
    const Picture p = draw(gpu.device, o);
    REQUIRE(p.available);
    counts[i] = shadowed_ground(p);
  }
  MESSAGE("contact-shadowed ground pixels from 2 m " << counts[0] << ", 20 m " << counts[1]
                                                     << ", 29 m " << counts[2]);
  CHECK(counts[0] > 100);
  CHECK(counts[1] * 2 >= counts[0]);
  CHECK(counts[2] * 2 >= counts[0]);
}

TEST_CASE("renderer: renderer.sward.contact_m takes the sun and leaves the point lights") {
  // G249 (docs/experiments/grass-shadows-g249.md, section 6): the march multiplies the sun's
  // visibility and nothing else. The contact case's ground under the cube, shaded with and
  // without the renderer's stand-in point lights: inside the contact shadow the lights still add
  // to every pixel they add to without it, and outside it the switch changes no byte.
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  Options on{};
  on.shadows = ShadowMode::Off;
  on.ground_field = true;
  on.contact_m = 2.0f;
  on.contact_thickness_m = 1.0f;
  const Picture mask = draw(gpu.device, on);
  REQUIRE(mask.available);
  on.view = gfx::ResolveMode::Shaded;
  Options off = on;
  off.contact_m = 0.0f;
  Picture shaded[4];  // contact on / off, each with the lights and without
  for (u32 i = 0; i < 4; ++i) {
    Options o = i < 2 ? on : off;
    o.lights = (i % 2) == 0;
    shaded[i] = draw(gpu.device, o);
  }
  u32 inside = 0, lit_with = 0, lit_without = 0, outside_changed = 0;
  for (u32 px = 0; px < k_width * k_height; ++px) {
    if (!is_ground_px(mask, px)) continue;
    const u32 r = px * 4;
    if (mask.frame.color[r] == 0) {
      inside += 1;
      lit_with += shaded[0].frame.color[r] != shaded[1].frame.color[r] ? 1u : 0u;
      lit_without += shaded[2].frame.color[r] != shaded[3].frame.color[r] ? 1u : 0u;
    } else {
      for (u32 k = 0; k < 3; ++k)
        outside_changed += shaded[0].frame.color[r + k] != shaded[2].frame.color[r + k] ? 1u : 0u;
    }
  }
  MESSAGE("contact-shadowed ground " << inside << ": the lights add to " << lit_with
                                     << " with the contact, " << lit_without
                                     << " without; bytes changed outside it " << outside_changed);
  CHECK(inside > 200);
  CHECK(lit_without > 0);
  CHECK(lit_with >= lit_without);
  CHECK(outside_changed == 0);
}

TEST_CASE("renderer: renderer.sward.caster_m and contact_m together shadow a pixel once") {
  // G249 (docs/experiments/grass-shadows-g249.md, section 6): both candidates on multiply two
  // answers of 0 or 1 into the sun, so a pixel either shadows is black once and the pair's shadow
  // is the union of the two; no pixel is darker for being in both. Where the device traces.
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  Options d{RasterMode::RayTrace, true, false, false};
  d.ground_field = true;
  d.caster_m = 100.0f;
  const Picture rays = draw(gpu.device, d);
  if (!rays.available) {
    MESSAGE("rt path unavailable here: " << rays.why);
    return;
  }
  Options c{RasterMode::RayTrace, true, false, false};
  c.ground_field = true;
  c.contact_m = 2.0f;
  c.contact_thickness_m = 1.0f;
  const Picture march = draw(gpu.device, c);
  Options both = d;
  both.contact_m = c.contact_m;
  both.contact_thickness_m = c.contact_thickness_m;
  const Picture pair = draw(gpu.device, both);
  u32 overlap = 0, mismatched = 0, ground = 0;
  for (u32 px = 0; px < k_width * k_height; ++px) {
    if (!is_ground_px(pair, px)) continue;
    const u32 r = px * 4;
    const bool by_rays = rays.frame.color[r] == 0;
    const bool by_march = march.frame.color[r] == 0;
    ground += 1;
    overlap += by_rays && by_march ? 1u : 0u;
    mismatched += (pair.frame.color[r] == 0) != (by_rays || by_march) ? 1u : 0u;
    mismatched += pair.frame.color[r] != 0 && pair.frame.color[r] != rays.frame.color[r] ? 1u : 0u;
  }
  MESSAGE("ground " << ground << ": shadowed by the rays " << shadowed_ground(rays)
                    << ", the march " << shadowed_ground(march) << ", both on "
                    << shadowed_ground(pair) << ", in both " << overlap << "; mismatched "
                    << mismatched);
  CHECK(overlap > 100);
  CHECK(mismatched == 0);
  CHECK(id_differences_of(pair, rays) == 0);
}

TEST_CASE("renderer: renderer.sward.canopy_lai darkens a field pixel by its depth in the canopy") {
  // G250 (docs/experiments/grass-shadows-g249.md, "12. The canopy's own attenuation (G250)"): the
  // field-kind cube given one blade's motion contract, shadows off and the shadow view, so the sun
  // term is the law alone. Off (the leaf area 0), and on over a mesh with no contract or at a
  // blade's tip, the sun-facing cube's bytes are the off run's; on at mid-depth and at the root it
  // darkens them, the root more. The law's numbers are canopy_tests.cpp's, with no device; this
  // case holds the resolve's wiring: the switch, the gate on the contract, the depth share's sign.
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  Options off{};
  off.shadows = ShadowMode::Off;
  off.canopy_fraction = 0.0f;  // the root (stored as the least nonzero fraction)
  const Picture none = draw(gpu.device, off);
  REQUIRE(none.available);
  Options bare = off;  // the switch on, the mesh with no contract
  bare.canopy_lai = 2.0f;
  bare.canopy_fraction = -1.0f;
  Options tip = bare;  // on, every vertex at the blade's tip: nothing above it
  tip.canopy_fraction = 1.0f;
  Options mid = bare;
  mid.canopy_fraction = 0.5f;
  Options root = bare;
  root.canopy_fraction = 0.0f;
  const Picture p_bare = draw(gpu.device, bare);
  const Picture p_tip = draw(gpu.device, tip);
  const Picture p_mid = draw(gpu.device, mid);
  const Picture p_root = draw(gpu.device, root);
  // The cube's pixels the sun term was asked for (255 off: facing the sun, no shadow asked), and
  // how many of them each run changed, and whether the root's is darker than the mid-depth's on
  // every one of them.
  u32 asked = 0, bare_changed = 0, tip_changed = 0, mid_darker = 0, root_darker = 0;
  for (u32 px = 0; px < k_width * k_height; ++px) {
    if (instance_at(none, px) != k_cube || none.frame.color[u64{px} * 4] != 255) continue;
    const u32 r = px * 4;
    asked += 1;
    bare_changed += p_bare.frame.color[r] != 255 ? 1u : 0u;
    tip_changed += p_tip.frame.color[r] != 255 ? 1u : 0u;
    mid_darker += p_mid.frame.color[r] < 255 ? 1u : 0u;
    root_darker += p_root.frame.color[r] < p_mid.frame.color[r] ? 1u : 0u;
  }
  MESSAGE("sun-facing cube pixels " << asked << ": changed with no contract " << bare_changed
                                    << ", at the tip " << tip_changed << "; darker at mid-depth "
                                    << mid_darker << ", darker at the root than mid-depth "
                                    << root_darker);
  // Every run draws the same pixels (the wind held at 0), so a pose that moved fails here by name.
  CHECK(id_differences_of(p_root, none) == 0);
  CHECK(id_differences_of(p_mid, none) == 0);
  CHECK(id_differences_of(p_tip, none) == 0);
  CHECK(id_differences_of(p_bare, none) == 0);
  CHECK(asked > 200);
  CHECK(bare_changed == 0);
  CHECK(tip_changed == 0);
  CHECK(mid_darker == asked);
  CHECK(root_darker == asked);
  // **The shader against the mirror**: the shadow view returns the sun term T as its colour
  // (visibility_resolve.slang, mode 6) before any display encode or dither; the frame's encode
  // pass runs for the shaded mode alone, so the view draws straight into the case's colour target,
  // `SceneRenderer::Desc`'s default R8G8B8A8Unorm, and the capture copies those bytes: a pixel
  // reads round(255 T), as this fixture's other shadow-view cases read 255 lit, 0 blocked and 128
  // facing away. The fixture's sun is normalize(0.4, 0.8, 0.45) (shadow_fixture.h), the cube
  // rotated about +y alone, so the elevation over the patch's plane is asin of that y, 53.0
  // degrees; chi 0.5, Omega 1, share 1 (no band word), the share above 1 - weight / 65535.
  // T = 0.590 at mid-depth and 0.348 at the root: codes 150.4 and 88.7. The bound, 2 codes: the
  // rounding's half, the f32 law's 3e-5 T (0.01 code), and the rest spare; a slip in the
  // shader's law (chi once, not squared; the wrong elevation; the depth's sign) moves the root by
  // 12 codes or more.
  const double sin_beta = 0.8 / std::sqrt(0.4 * 0.4 + 0.8 * 0.8 + 0.45 * 0.45);
  const double beta = std::asin(sin_beta);
  const double mid_w = std::floor(0.5 * 65535.0 + 0.5) / 65535.0;
  const double root_w = 1.0 / 65535.0;
  const double t_mid = gfx::canopy_reference::gap(2.0, 1.0, 0.5, beta, 1.0 - mid_w);
  const double t_root = gfx::canopy_reference::gap(2.0, 1.0, 0.5, beta, 1.0 - root_w);
  const auto off_by = [](u8 code, double want) {
    return std::abs(static_cast<double>(code) - 255.0 * want) > 2.0 ? 1u : 0u;
  };
  u32 mid_off = 0, root_off = 0;
  for (u32 px = 0; px < k_width * k_height; ++px) {
    if (instance_at(none, px) != k_cube || none.frame.color[u64{px} * 4] != 255) continue;
    const u32 r = px * 4;
    mid_off += off_by(p_mid.frame.color[r], t_mid);
    root_off += off_by(p_root.frame.color[r], t_root);
  }
  MESSAGE("T mid " << t_mid << " (" << 255.0 * t_mid << " codes), root " << t_root << " ("
                   << 255.0 * t_root << "); pixels off by more than 2: " << mid_off << ", "
                   << root_off);
  CHECK(mid_off == 0);
  CHECK(root_off == 0);
}

namespace {

// The tiers a sward's vertex shade must read the same on (G245): the vertex pipeline with no
// shadow, the mesh path under the cascaded maps and under the rays, the ray path, and the ray path
// with the drawn-only entries rasterized over it (R226).
struct ShadeTier {
  const char* name;
  RasterMode raster;
  ShadowMode shadows;
  bool drawn_only;
};
constexpr ShadeTier k_shade_tiers[] = {
    {"vertex", RasterMode::Vertex, ShadowMode::Off, false},
    {"hardware, maps", RasterMode::Hardware, ShadowMode::Cascaded, false},
    {"hardware, rays", RasterMode::Hardware, ShadowMode::RayTraced, false},
    {"ray path", RasterMode::RayTrace, ShadowMode::RayTraced, false},
    {"ray path, drawn-only", RasterMode::RayTrace, ShadowMode::RayTraced, true},
};

constexpr u32 shade_word(u32 ao, u32 hue, u32 age) {
  return ao | (128u << 8) | (hue << 16) | (age << 24);
}

// Pixels whose bytes differ between two pictures, on the cube or off it.
u32 bytes_changed(const Picture& a, const Picture& b, bool on_cube) {
  u32 n = 0;
  for (u32 px = 0; px < k_width * k_height; ++px) {
    if ((instance_at(a, px) == k_cube) != on_cube) continue;
    n += std::memcmp(&a.frame.color[u64{px} * 4], &b.frame.color[u64{px} * 4], 4) != 0 ? 1u : 0u;
  }
  return n;
}

}  // namespace

TEST_CASE("renderer: a sward vertex's tone is the mirror's on every tier") {
  // G245 (docs/experiments/grass-kinds.md, "The vertex's own shade"): the albedo view of a leaf of
  // base colour (0.1, 0.2, 0.05), which is not the sward's own, so a multiplier baked for that one
  // would show. Every vertex one record: off with the records in the scene, and on with none or
  // with the neutral one, the bytes are the plain run's; on, each cube pixel is the mirror's albedo
  // through the view's 1/2.2 encode, within 1 code (the rounding's half, the f32 form's 1e-5 and
  // the store's), and no other pixel moves. Then every vertex a record of its own, by its place:
  // each pixel lies between the codes of its own triangle's three, so the three read are its.
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const double base[3] = {0.1, 0.2, 0.05};
  SceneData mesh;  // what `draw` draws, for the triangles the ids name
  std::string error;
  REQUIRE_MESSAGE(make_scene(Caster::cube, mesh, error), error);
  for (const ShadeTier& tier : k_shade_tiers) {
    Options plain{};
    plain.raster = tier.raster;
    plain.shadows = tier.shadows;
    plain.drawn_only = tier.drawn_only;
    plain.leaf = true;
    plain.leaf_color = Vec4{0.1f, 0.2f, 0.05f, 1.0f};
    plain.view = gfx::ResolveMode::Albedo;
    const Picture none = draw(gpu.device, plain);
    if (!none.available) {
      MESSAGE(std::string(tier.name) << " unavailable here: " << none.why);
      continue;
    }
    if (tier.drawn_only && !none.drawn_only_resolved) {
      MESSAGE(std::string(tier.name) << " unavailable here: the device has no mesh shaders");
      continue;
    }
    INFO("tier " << std::string(tier.name));
    CHECK(none.rasterized == tier.drawn_only);
    CHECK(pixels_of(none, k_cube) > 200);
    Options off = plain;  // the records there, the switch off
    off.shade_record = shade_word(89, 102, 255);
    Options bare = plain;  // the switch on, no record
    bare.vertex_shade = true;
    Options neutral = bare;
    neutral.shade_record = gfx::k_sward_shade_neutral;
    for (const Options& same : {off, bare, neutral}) {
      const Picture p = draw(gpu.device, same);
      CHECK(id_differences_of(p, none) == 0);
      CHECK(bytes_changed(none, p, true) == 0);
      CHECK(bytes_changed(none, p, false) == 0);
    }
    const u32 cases[4][2] = {{102, 0}, {153, 0}, {128, 255}, {102, 128}};  // hue, age
    for (const auto& c : cases) {
      Options on = bare;
      on.shade_record = shade_word(255, c[0], c[1]);
      const Picture p = draw(gpu.device, on);
      CHECK(p.rasterized == tier.drawn_only);
      CHECK(id_differences_of(p, none) == 0);
      CHECK(bytes_changed(none, p, false) == 0);
      CHECK(bytes_changed(none, p, true) > 200);  // the record is seen: 4 codes of green or more
      double worst = 0.0;
      for (u32 px = 0; px < k_width * k_height; ++px) {
        if (instance_at(p, px) != k_cube) continue;
        for (int k = 0; k < 3; ++k) {
          const double linear =
              gfx::sward_shade_reference::albedo(k, base, c[0] / 128.0, c[1] / 255.0);
          const double want = 255.0 * std::pow(std::fmin(linear, 1.0), 1.0 / 2.2);
          const double got = static_cast<double>(p.frame.color[u64{px} * 4 + static_cast<u32>(k)]);
          worst = std::fmax(worst, std::abs(got - want));
        }
      }
      INFO("hue " << c[0] << ", age " << c[1] << ", worst " << worst << " codes");
      CHECK(worst <= 1.0);
    }
    Options placed = bare;  // a record a vertex, the age by its place
    placed.shade_by_place = true;
    const Picture p = draw(gpu.device, placed);
    CHECK(id_differences_of(p, none) == 0);
    CHECK(bytes_changed(none, p, false) == 0);
    u32 compared = 0, outside = 0;
    u8 lowest = 255, highest = 0;
    for (u32 px = 0; px < k_width * k_height; ++px) {
      if (instance_at(p, px) != k_cube) continue;
      const geometry::ClusterMesh& m = mesh.lod.mesh;
      const geometry::ClusterDesc& cluster = m.clusters[p.frame.ids[px * k_id_words + 1]];
      const u32 packed = m.triangles[cluster.triangle_offset + p.frame.ids[px * k_id_words + 2]];
      double least = 255.0, most = 0.0;
      for (u32 k = 0; k < 3; ++k) {
        const u32 v = cluster.vertex_offset + geometry::ClusterMesh::unpack(packed, k);
        const double age = age_at(m.vertices[v]) / 255.0;
        // The red goes one way with the age: 0.1 live to 0.249 dead.
        const double red = gfx::sward_shade_reference::albedo(0, base, 1.0, age);
        const double code = 255.0 * std::pow(red, 1.0 / 2.2);
        least = std::fmin(least, code);
        most = std::fmax(most, code);
      }
      const u8 got = p.frame.color[u64{px} * 4];
      lowest = std::min(lowest, got);
      highest = std::max(highest, got);
      const double code = static_cast<double>(got);
      outside += code < least - 1.0 || code > most + 1.0 ? 1u : 0u;
      compared += 1;
    }
    INFO("by place: codes " << u32{lowest} << " to " << u32{highest});
    CHECK(compared > 200);
    CHECK(outside == 0);
    // A triangle spans about 4 codes and the cube 46, so a vertex read for another is seen.
    CHECK(highest - lowest >= 20);
  }
}

TEST_CASE("renderer: a sward vertex's occlusion takes the ambient and never the sun") {
  // G245: the shaded cube, about 6 m from the eye, where the occlusion is whole, every vertex at an
  // occlusion of 0. With no sky, no bounce and no lamp a pixel turned from the sun holds the
  // ambient alone, so it goes black (a code of dither); one the sun reaches loses the ambient and
  // keeps the sun; and nothing off the cube moves. The shadow view, the sun's term alone, does not
  // move at all, which is what keeps this and the canopy's law (G250) from taking the sun twice.
  // The eye stands in the plane of the sun and the up axis, so the two faces it sees are the one
  // turned from the sun and the top. Last, the cube as the near form of a hand-off that starts at
  // 3 m: its own band ends the fade, so at 6 m the same records leave its bytes alone, where the
  // session's band, 21 m, draws them whole.
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  for (const ShadeTier& tier : k_shade_tiers) {
    Options off{};
    off.raster = tier.raster;
    off.shadows = tier.shadows;
    off.drawn_only = tier.drawn_only;
    off.eye = Vec3{-6.0f, 3.0f, 0.0f};
    const Picture sun_off = draw(gpu.device, off);
    if (!sun_off.available) {
      MESSAGE(std::string(tier.name) << " unavailable here: " << sun_off.why);
      continue;
    }
    if (tier.drawn_only && !sun_off.drawn_only_resolved) {
      MESSAGE(std::string(tier.name) << " unavailable here: the device has no mesh shaders");
      continue;
    }
    INFO("tier " << std::string(tier.name));
    CHECK(sun_off.rasterized == tier.drawn_only);
    Options on = off;
    on.vertex_shade = true;
    on.shade_record = shade_word(0, 128, 0);
    const Picture sun_on = draw(gpu.device, on);
    CHECK(bytes_changed(sun_off, sun_on, true) == 0);
    CHECK(bytes_changed(sun_off, sun_on, false) == 0);
    off.view = gfx::ResolveMode::Shaded;
    on.view = gfx::ResolveMode::Shaded;
    const Picture lit = draw(gpu.device, off);
    const Picture shaded = draw(gpu.device, on);
    CHECK(id_differences_of(lit, shaded) == 0);
    CHECK(bytes_changed(lit, shaded, false) == 0);
    u32 away = 0, away_black = 0, sunlit = 0, sunlit_kept = 0;
    for (u32 px = 0; px < k_width * k_height; ++px) {
      if (instance_at(lit, px) != k_cube) continue;
      const u8 sun = sun_off.frame.color[u64{px} * 4];
      const u8 before = lit.frame.color[u64{px} * 4 + 1];
      const u8 after = shaded.frame.color[u64{px} * 4 + 1];
      if (sun == 255) {
        sunlit += 1;
        sunlit_kept += after > 0 && after < before ? 1u : 0u;
      } else if (sun == 127 || sun == 128) {  // turned from the sun: the view's 0.5, as stored
        away += 1;
        away_black += after <= 1 && before > 1 ? 1u : 0u;
      }
    }
    MESSAGE(std::string(tier.name) << ": turned from the sun " << away << ", black " << away_black
                                   << "; sunlit " << sunlit << ", darker and lit " << sunlit_kept);
    CHECK(sunlit > 200);
    CHECK(sunlit_kept == sunlit);
    CHECK(away > 200);
    CHECK(away_black == away);
    off.near_role = true;
    on.near_role = true;
    const Picture banded = draw(gpu.device, off);
    const Picture banded_on = draw(gpu.device, on);
    CHECK(pixels_of(banded, k_cube) > 200);
    CHECK(id_differences_of(banded, banded_on) == 0);
    CHECK(bytes_changed(banded, banded_on, true) == 0);
    CHECK(bytes_changed(banded, banded_on, false) == 0);
  }
}

TEST_CASE("renderer: renderer.sward.canopy_lai is refused beside the near casters") {
  // G250 (docs/experiments/grass-shadows-g249.md, "Beside the near casters: refused"): where the
  // drawn blades already cast on the grass (renderer.sward.caster_m, or the contact march's
  // renderer.sward.contact_m), the law would take their leaf area a second time. G237's tall
  // fescue draws 3.53 of its canopy's 4.0, so at 53 degrees (k = 0.528) the drawn blades' own
  // shadows leave a base exp(-0.528 * 3.53) = 0.155 of the sun, the whole canopy's law alone
  // 0.121, and the two together 0.019. This cube's mesh states no leaf area of its own (one that
  // does takes the law beside the casters: G304's case below), so the switch gives way: with either
  // caster on, the root's sun term is the casters' alone, the bytes of the same run with the leaf
  // area 0. The ids are held equal first. Red where the law runs regardless.
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  for (const bool contact : {false, true}) {
    Options off{};
    off.shadows = ShadowMode::Off;
    off.canopy_fraction = 0.0f;  // the root: the whole canopy above it
    if (contact) {
      off.contact_m = 2.0f;
    } else {
      off.caster_m = 100.0f;  // the cube's origin is about 6 m from the eye
    }
    Options on = off;
    on.canopy_lai = 2.0f;
    const Picture p_off = draw(gpu.device, off);
    REQUIRE(p_off.available);
    const Picture p_on = draw(gpu.device, on);
    CHECK(id_differences_of(p_on, p_off) == 0);
    u32 asked = 0, changed = 0;
    for (u32 px = 0; px < k_width * k_height; ++px) {
      if (instance_at(p_off, px) != k_cube || p_off.frame.color[u64{px} * 4] == 0) continue;
      asked += 1;
      changed += p_on.frame.color[u64{px} * 4] != p_off.frame.color[u64{px} * 4] ? 1u : 0u;
    }
    MESSAGE(std::string(contact ? "contact" : "casters")
            << ": lit cube pixels " << asked << ", changed by the leaf area " << changed);
    CHECK(asked > 200);
    CHECK(changed == 0);
  }
}

namespace {

// How `on`'s lit cube pixels read against two gap laws: a lit pixel is one `off`, the same run with
// the leaf area 0, draws at 255 (facing the sun, no shadow on it), so its code is 255 T alone.
struct LawCount {
  u32 lit = 0;
  u32 whole = 0;    // within 2 codes of the whole canopy's law
  u32 undrawn = 0;  // within 2 codes of the undrawn leaf area's
};
LawCount law_count(const Picture& off, const Picture& on, double whole, double undrawn) {
  LawCount n;
  const auto near = [](u8 code, double t) {
    return std::abs(static_cast<double>(code) - 255.0 * t) <= 2.0 ? 1u : 0u;
  };
  for (u32 px = 0; px < k_width * k_height; ++px) {
    if (instance_at(off, px) != k_cube || off.frame.color[u64{px} * 4] != 255) continue;
    n.lit += 1;
    n.whole += near(on.frame.color[u64{px} * 4], whole);
    n.undrawn += near(on.frame.color[u64{px} * 4], undrawn);
  }
  return n;
}

}  // namespace

TEST_CASE("renderer: a mesh that states its leaf area takes the canopy's law beside its casters") {
  // G304 (docs/experiments/grass-shadows-g249.md, "What the mend took"): the cube states G237's
  // tall fescue's leaf area, 3.53 drawn of 4.0, and stands at the root, the sun at 53 degrees.
  // Where its own clusters cast on the grass the law takes the undrawn 0.47 alone, T = 0.780, and
  // elsewhere the whole canopy's 0.121: codes 199 and 31, the bound 2 codes for the reason the
  // law's case above gives. `renderer.sward.canopy_lai` is 2 throughout and only the switch: were
  // its value taken, the root would read 89. Without the row the runs beside the casters read 255
  // (refused), and with the casters not told apart, 31. A convex cube's lit faces meet no caster,
  // so a pixel's code is the law's alone; the blades' own mean shadow is canopy_tests.cpp's.
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const double beta = std::asin(0.8 / std::sqrt(0.4 * 0.4 + 0.8 * 0.8 + 0.45 * 0.45));
  const double above = 1.0 - 1.0 / 65535.0;
  const double whole = gfx::canopy_reference::gap(4.0, 1.0, 0.5, beta, above);
  const double undrawn = gfx::canopy_reference::gap(4.0 - 3.53, 1.0, 0.5, beta, above);
  const auto pair = [&](Options options, const char* name) {
    options.canopy_fraction = 0.0f;
    options.leaf_area = geometry::make_leaf_area(3.53, 4.0);
    options.canopy_lai = 0.0f;
    const Picture off = draw(gpu.device, options);
    if (!off.available) {
      MESSAGE(std::string(name) << " unavailable here: " << off.why);
      return LawCount{};
    }
    // The premise: the scene holds one mesh that states a canopy, the cube, and not the ground.
    REQUIRE(off.canopies == 1u);
    options.canopy_lai = 2.0f;
    const Picture on = draw(gpu.device, options);
    CHECK(id_differences_of(on, off) == 0);
    const LawCount n = law_count(off, on, whole, undrawn);
    MESSAGE(std::string(name) << ": lit " << n.lit << ", the whole canopy's law " << n.whole
                              << ", the undrawn's " << n.undrawn);
    CHECK(n.lit > 200);
    return n;
  };
  SUBCASE("no shadow asked: the whole canopy") {
    Options options{};
    options.shadows = ShadowMode::Off;
    const LawCount n = pair(options, "shadows off");
    CHECK(n.whole == n.lit);
  }
  SUBCASE("a rasterized picture's rays meet no blade, whatever the radius: the whole canopy") {
    Options options{};
    options.caster_m = 100.0f;
    const LawCount n = pair(options, "raster, 100 m");
    CHECK(n.whole == n.lit);
  }
  SUBCASE("the ray path: the undrawn inside the radius, the whole outside it") {
    Options options{RasterMode::RayTrace, true, false, false};
    const LawCount none = pair(options, "rays, radius 0");
    CHECK(none.whole == none.lit);
    options.caster_m = 100.0f;  // the cube's origin is about 6.8 m from the eye
    const LawCount inside = pair(options, "rays, 100 m");
    CHECK(inside.undrawn == inside.lit);
    options.caster_m = 1.0f;
    const LawCount outside = pair(options, "rays, 1 m");
    CHECK(outside.whole == outside.lit);
  }
  SUBCASE("the maps: the undrawn in the nearest cascade, one law or the other in every pixel") {
    // The field kind casts into the nearest cascade alone, so with one cascade every pixel's lookup
    // is in it; with four each pixel is in it or past it, and takes one of the two laws whole. Some
    // are past it: the first of four slices ends about 2.5 m from the eye, so its square reaches
    // about 3.1 m from its centre at a corner, and the cube's lit top runs to 3.7 m from it across
    // the light. Were every surface taken to be in the first cascade, that count alone would be 0.
    Options options{};
    options.shadows = ShadowMode::Cascaded;
    options.cascades = 1;
    const LawCount one = pair(options, "one cascade");
    CHECK(one.undrawn == one.lit);
    options.cascades = 4;
    const LawCount four = pair(options, "four cascades");
    CHECK(four.undrawn + four.whole == four.lit);
    const bool some_past = four.lit == 0 || four.whole > 0;  // lit is 0 where maps are unavailable
    CHECK(some_past);
  }
}
