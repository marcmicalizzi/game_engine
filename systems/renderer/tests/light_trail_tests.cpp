// The accumulation follows light that moves over a still surface (roadmap R272;
// docs/subsystems/renderer.md, "Light that moves over a still surface").
//
// **What is measured.** A caster moves between the sun and a still ground for thirty frames with
// the eye held and the accumulation on; a second renderer of the same scene draws every frame from
// a reset (one sample, nothing of the frames before), and its frames say where the shadow fell. The
// pixels of ground whose shadow came or went exactly `a` frames before the last and stayed so since
// (and whose 3x3 in the last fresh frame is all of one state, so a pixel at the edge's antialiasing
// is not counted) are where the light's trail lies; the trail at age `a` is the mean |accumulated -
// fresh| luma over them, in display codes, against the same over ground the shadow never touched
// (the floor: one fresh frame's own aliasing) and the lit ground's contrast with the shadowed.
//
// Before R272 the clip ran only where a pixel's surface moved (`clip_still` is 0, for the thin
// leaves of far crowns), so under a still ground a shadow's old place faded at the blend's weight:
// nine tenths of the contrast left a frame after, four tenths at eight. A caster that moves as a
// rigid instance the host moves, and one the wind deforms (the young palm of trail_tests.cpp, at a
// breeze, a strong wind and a gale), each at several speeds of its shadow's edge; and beside them
// what a mend must not roughen: a still shadow's edge after the cycle against `mean` mode's
// converged frame.
#include "shadow_fixture.h"
#include "test_device.h"

#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/geometry/cluster.h>
#include <domain/geometry/cluster_lod.h>
#include <domain/gfx/device.h>
#include <foundation/tunables/tunables.h>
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
#include <fstream>
#include <string>

using namespace engine;
using namespace engine::renderer;

namespace {

struct Gpu {
  gfx::Device device;
  std::string why;
  bool ok = false;
  Gpu() {
    std::string error;
    if (!device.create(renderer_test::device_options(), &error)) {
      why = "no Vulkan device: " + error;
      if (!renderer_test::device_profile().empty()) {
        FAIL_CHECK("ENGINE_GFX_TEST_DEVICE=" << renderer_test::device_profile() << ": " << why);
      }
      return;
    }
    if (!device.features().buffer_int64_atomics) {
      why = std::string(device.adapter().name) + " has no 64-bit buffer atomics";
      return;
    }
    ok = true;
  }
  ~Gpu() { device.destroy(); }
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

// The picture's size, set by each case before it builds its renderers: a shadow's edge moves as
// many pixels a frame as the picture has across, so a case at 256 x 144 sees a gale's frond
// shadows move a sixteenth as far a frame as the owner's 3840 x 2160 does.
u32 g_width = 256;
u32 g_height = 144;
constexpr u32 k_frames = 30;
constexpr u32 k_ages[4] = {1, 2, 4, 8};

f64 luma(const Vector<u8>& color, u32 p) {
  return 0.2126 * color[p * 4] + 0.7152 * color[p * 4 + 1] + 0.0722 * color[p * 4 + 2];
}

// ---- the rigid scene: a still ground and a box above it ----------------------------------------

struct MeshSource {
  Vector<Vec3> positions;
  Vector<Vec3> normals;
  Vector<u32> indices;
};

void add_face(MeshSource& m, Vec3 origin, Vec3 du, Vec3 dv, u32 n) {
  const Vec3 normal = normalize(cross(du, dv));
  const u32 base = m.positions.size();
  for (u32 j = 0; j <= n; ++j) {
    for (u32 i = 0; i <= n; ++i) {
      const f32 s = static_cast<f32>(i) / static_cast<f32>(n);
      const f32 t = static_cast<f32>(j) / static_cast<f32>(n);
      m.positions.push_back(origin + du * s + dv * t);
      m.normals.push_back(normal);
    }
  }
  for (u32 j = 0; j < n; ++j) {
    for (u32 i = 0; i < n; ++i) {
      const u32 a = base + j * (n + 1) + i;
      const u32 quad[6] = {a, a + 1, a + n + 2, a, a + n + 2, a + n + 1};
      for (const u32 q : quad)
        m.indices.push_back(q);
    }
  }
}

MeshSource box_mesh() {
  MeshSource m;
  constexpr u32 n = 4;
  const Vec3 x{2.0f, 0.0f, 0.0f};
  const Vec3 y{0.0f, 2.0f, 0.0f};
  const Vec3 z{0.0f, 0.0f, 2.0f};
  add_face(m, Vec3{1.0f, -1.0f, -1.0f}, y, z, n);
  add_face(m, Vec3{-1.0f, -1.0f, -1.0f}, z, y, n);
  add_face(m, Vec3{-1.0f, 1.0f, -1.0f}, z, x, n);
  add_face(m, Vec3{-1.0f, -1.0f, -1.0f}, x, z, n);
  add_face(m, Vec3{-1.0f, -1.0f, 1.0f}, x, y, n);
  add_face(m, Vec3{-1.0f, -1.0f, -1.0f}, y, x, n);
  return m;
}

MeshSource sheet_mesh() {
  MeshSource m;
  add_face(m, Vec3{-1.0f, 0.0f, -1.0f}, Vec3{0.0f, 0.0f, 2.0f}, Vec3{2.0f, 0.0f, 0.0f}, 16);
  return m;
}

// The LOD builder's leaves as roots, so every frame draws the same cut (trail_tests.cpp's).
bool leaves_as_roots(const MeshSource& source, geometry::ClusterLodMesh& out, std::string& error) {
  geometry::AttributeSource attributes;
  attributes.normals = std::span<const Vec3>(source.normals.data(), source.normals.size());
  if (!geometry::build_cluster_lod(
          std::span<const Vec3>(source.positions.data(), source.positions.size()),
          std::span<const u32>(source.indices.data(), source.indices.size()),
          geometry::ClusterLodOptions{}, out, &error, attributes)) {
    return false;
  }
  const u32 leaves = out.level_cluster_counts[0];
  out.mesh.clusters.resize(leaves);
  out.lod.resize(leaves);
  for (u32 c = 0; c < leaves; ++c) {
    geometry::ClusterLodDesc& lod = out.lod[c];
    lod.parent = lod.own;
    lod.own_error = 0.0f;
    lod.parent_error = geometry::k_lod_terminal_error;
    lod.group = c;
  }
  out.level_cluster_counts.resize(1);
  out.group_count = leaves;
  return true;
}

constexpr u32 k_ground = 0;  // the ground's instance in both scenes
constexpr u32 k_caster = 1;  // and the caster's

SceneInstance placed(u32 mesh, Vec3 at, Vec3 scale) {
  SceneInstance instance;
  instance.mesh = mesh;
  instance.transform.position = at;
  instance.transform.scale = scale;
  return instance;
}

// The box at its place for frame `k`: a cube 2 m across 4 m up, `step` metres along x a frame,
// centred on frame 15.
SceneInstance box_at(f32 step, u32 k) {
  return placed(1, Vec3{step * (static_cast<f32>(k) - 15.0f), 4.0f, 0.0f}, Vec3{1.0f, 1.0f, 1.0f});
}

bool make_rigid_scene(f32 step, SceneData& out, std::string& error) {
  geometry::ClusterLodMesh parts[2];
  if (!leaves_as_roots(sheet_mesh(), parts[0], error) ||
      !leaves_as_roots(box_mesh(), parts[1], error) ||
      !geometry::merge_cluster_meshes(std::span<const geometry::ClusterLodMesh>(parts, 2), out.lod,
                                      out.parts, &error)) {
    return false;
  }
  const f32 albedo[2] = {0.8f, 0.05f};
  for (u32 m = 0; m < 2; ++m) {
    SourceMesh source;
    assets::Material material;
    material.base_color = Vec4{albedo[m], albedo[m], albedo[m], 1.0f};
    material.metallic = 0.0f;
    material.roughness = 0.9f;
    source.data.materials.push_back(material);
    source.part_material.push_back(0);
    source.part_of_cluster.resize(out.parts[m].cluster_count, 0u);
    out.sources.push_back(std::move(source));
    out.mesh_fit.push_back(Mat4::identity());
  }
  const SceneInstance instances[2] = {placed(0, Vec3{}, Vec3{12.0f, 1.0f, 12.0f}), box_at(step, 0)};
  for (const SceneInstance& source : instances) {
    gfx::InstanceDesc instance;
    std::string why;
    if (!make_instance(out, source, out.pair_count, instance, &why)) {
      error = why;
      return false;
    }
    out.pair_count += out.parts[source.mesh].cluster_count;
    out.instances.push_back(instance);
  }
  update_scene_bounds(out);
  out.center = WorldPos{};
  out.radius = 14.0f;
  return true;
}

// The young palm of trail_tests.cpp standing on a square of ground 24 m across.
bool make_palm_scene(const test::TempDir& tmp, SceneData& out, std::string& error) {
  const std::string palm = tmp.file("young.flora.json");
  const std::string ground = tmp.file("ground.glb");
  {
    std::ofstream f(palm, std::ios::binary);
    f << R"({"species":"date_palm","palm":{"seed":4,"height_m":3.5,"frond_count":10,)"
         R"("leaflet_count":12,"dead_skirt_fronds":3,"triangle_budget":9000}})";
  }
  if (!shadow_fixture::write_ground_glb(ground)) {
    error = "cannot write the ground";
    return false;
  }
  SceneDesc desc;
  desc.meshes.push_back(ground);
  desc.meshes.push_back(palm);
  desc.instances.push_back(placed(0, Vec3{}, Vec3{24.0f, 1.0f, 24.0f}));
  desc.instances.push_back(placed(1, Vec3{}, Vec3{1.0f, 1.0f, 1.0f}));
  desc.ddc = tmp.file("ddc");
  desc.cache = true;
  return load_scene(desc, out, error);
}

struct Rig {
  SceneData data;
  ResolvedSettings resolved;
  GpuScene scene;
  SceneRenderer renderer;
  std::string error;

  // The sun alone, its shadow as the device takes it (rays where it has them, the cascaded maps
  // where it does not), no dither.
  bool finish(const gfx::Device& device) {
    RenderSettings settings;
    settings.raster = RasterMode::Hardware;
    settings.shadows = ShadowMode::Auto;
    settings.lights = false;
    settings.dither = false;
    resolve_settings(settings, device.features(), &data, resolved);
    const RenderAvailability availability = check_availability(resolved, device.features());
    if (availability != RenderAvailability::Ok) {
      error = unavailable_reason(availability, device);
      return false;
    }
    if (!scene.create(device, data, resolved, &error)) return false;
    SceneRenderer::Desc rd;
    rd.width = g_width;
    rd.height = g_height;
    rd.frames_in_flight = 2;
    return renderer.create(device, scene, resolved, rd, &error);
  }
};

const Vec3 k_eye{-1.5f, 7.0f, 3.5f};
const Vec3 k_target{-1.5f, 0.0f, -1.7f};

FrameDesc held_frame() {
  FrameDesc frame;
  frame.camera.position = absolute(WorldPos::origin(), k_eye);
  frame.camera.target = absolute(WorldPos::origin(), k_target);
  return frame;
}

// ---- the measurement ---------------------------------------------------------------------------

struct LightTrail {
  f64 age[4] = {};     // codes over the pixels whose shadow came or went `k_ages[i]` frames ago
  u32 pixels[4] = {};  // how many
  f64 floor = 0.0;     // the same over ground the shadow never touched
  f64 contrast = 0.0;  // lit ground against shadowed, in the last fresh frame
  f64 speed = 0.0;     // pixels a frame the shadow's edge moved: changed pixels over edge pixels
  f64 drift = 0.0;     // pixels a frame the shadow's centroid moved (a rigid caster's speed)
  bool ok = false;
  std::string error;
};

// `setup(k, frame, rig)` makes frame `k` of one renderer (moves the caster, sets the wind).
template <typename Setup>
LightTrail fly(Rig& accumulated, Rig& fresh, Setup setup) {
  LightTrail out;
  Vector<Vector<u8>> shadow(k_frames);           // 1: ground in shadow in that fresh frame
  Vector<u8> excluded((g_width * g_height), 0);  // the caster or beside it in some frame
  CaptureChannels channels;
  channels.ids = true;
  CapturedFrame shot;
  CapturedFrame drawn;
  Vector<f64> lit_luma;
  u32 ground = k_ground;  // the ground's instance: the id at the bottom of the first frame
  for (u32 k = 0; k < k_frames; ++k) {
    FrameDesc a = held_frame();
    FrameDesc b = held_frame();
    if (!setup(k, a, accumulated) || !setup(k, b, fresh)) {
      out.error = accumulated.error + fresh.error;
      return out;
    }
    a.history_reset = k == 0;
    b.history_reset = true;
    if (!accumulated.renderer.capture(a, channels, shot, &accumulated.error) ||
        !fresh.renderer.capture(b, channels, drawn, &fresh.error)) {
      out.error = accumulated.error + fresh.error;
      return out;
    }
    // Lit or not by the fresh frame's luma against the middle of the ground's two levels, which the
    // first frame finds (the ground's brightest and darkest pixels).
    if (k == 0) {
      ground = drawn.ids[((g_height - 1) * g_width + g_width / 2) * k_id_words];
      f64 hi = 0.0;
      f64 lo = 255.0;
      for (u32 p = 0; p < (g_width * g_height); ++p) {
        if (drawn.ids[p * k_id_words] != ground) continue;
        hi = std::max(hi, luma(drawn.color, p));
        lo = std::min(lo, luma(drawn.color, p));
      }
      lit_luma.push_back(0.5 * (hi + lo));
    }
    shadow[k].resize((g_width * g_height));
    for (u32 p = 0; p < (g_width * g_height); ++p) {
      const bool is_ground = drawn.ids[p * k_id_words] == ground;
      shadow[k][p] = is_ground && luma(drawn.color, p) < lit_luma[0] ? 1 : 0;
      if (is_ground) continue;
      const i32 x = static_cast<i32>(p % g_width);
      const i32 y = static_cast<i32>(p / g_width);
      for (i32 dy = -1; dy <= 1; ++dy) {
        for (i32 dx = -1; dx <= 1; ++dx) {
          const i32 nx = x + dx;
          const i32 ny = y + dy;
          if (nx < 0 || ny < 0 || nx >= static_cast<i32>(g_width) ||
              ny >= static_cast<i32>(g_height))
            continue;
          excluded[static_cast<u32>(ny) * g_width + static_cast<u32>(nx)] = 1;
        }
      }
    }
  }
  const u32 last = k_frames - 1;
  f64 floor_sum = 0.0;
  u32 floor_n = 0;
  f64 lit_sum = 0.0;
  u32 lit_n = 0;
  f64 dark_sum = 0.0;
  u32 dark_n = 0;
  u32 changed = 0;
  u32 edges = 0;
  f64 drift_sum = 0.0;
  u32 drift_n = 0;
  for (u32 k = 1; k < k_frames; ++k) {
    f64 c[2][3] = {};
    for (u32 j = 0; j < 2; ++j) {
      for (u32 p = 0; p < (g_width * g_height); ++p) {
        if (shadow[k - j][p] == 0 || excluded[p] != 0) continue;
        c[j][0] += p % g_width;
        c[j][1] += p / g_width;
        c[j][2] += 1.0;
      }
    }
    if (c[0][2] < 10.0 || c[1][2] < 10.0) continue;
    const f64 dx = c[0][0] / c[0][2] - c[1][0] / c[1][2];
    const f64 dy = c[0][1] / c[0][2] - c[1][1] / c[1][2];
    drift_sum += std::sqrt(dx * dx + dy * dy);
    ++drift_n;
  }
  out.drift = drift_n > 0 ? drift_sum / drift_n : 0.0;
  for (u32 p = 0; p < (g_width * g_height); ++p) {
    if (excluded[p] != 0) continue;
    const f64 apart = std::abs(luma(shot.color, p) - luma(drawn.color, p));
    bool touched = false;
    for (u32 k = 0; k < k_frames; ++k)
      touched = touched || shadow[k][p] != 0;
    if (!touched) {
      floor_sum += apart;
      ++floor_n;
    }
    // Whether the pixel's 3x3 in the last fresh frame is all of one state.
    const u32 x = p % g_width;
    const u32 y = p / g_width;
    bool mixed = false;
    for (u32 n = 0; n < 9; ++n) {
      const i32 nx = static_cast<i32>(x) + static_cast<i32>(n % 3) - 1;
      const i32 ny = static_cast<i32>(y) + static_cast<i32>(n / 3) - 1;
      if (nx < 0 || ny < 0 || nx >= static_cast<i32>(g_width) || ny >= static_cast<i32>(g_height))
        continue;
      mixed = mixed || shadow[last][static_cast<u32>(ny) * g_width + static_cast<u32>(nx)] !=
                           shadow[last][p];
    }
    if (shadow[last][p] != 0) {
      dark_sum += luma(drawn.color, p);
      ++dark_n;
    } else {
      lit_sum += luma(drawn.color, p);
      ++lit_n;
    }
    for (u32 k = 1; k < k_frames; ++k)
      changed += shadow[k][p] != shadow[k - 1][p] ? 1u : 0u;
    edges += mixed ? 1u : 0u;
    if (mixed) continue;
    for (u32 i = 0; i < 4; ++i) {
      const u32 a = k_ages[i];
      // The state changed between frame last - a - 1 and last - a, and held since.
      if (shadow[last - a][p] == shadow[last - a - 1][p]) continue;
      bool held = true;
      for (u32 k = last - a; k <= last; ++k)
        held = held && shadow[k][p] == shadow[last][p];
      if (!held) continue;
      out.age[i] += apart;
      ++out.pixels[i];
    }
  }
  for (u32 i = 0; i < 4; ++i)
    out.age[i] = out.pixels[i] > 0 ? out.age[i] / out.pixels[i] : 0.0;
  out.floor = floor_n > 0 ? floor_sum / floor_n : 0.0;
  out.contrast = lit_n > 0 && dark_n > 0 ? lit_sum / lit_n - dark_sum / dark_n : 0.0;
  out.speed = edges > 0 ? static_cast<f64>(changed) /
                              (static_cast<f64>(k_frames - 1) * (static_cast<f64>(edges) / 2.0))
                        : 0.0;
  out.ok = true;
  return out;
}

void report(const std::string& what, const LightTrail& t) {
  MESSAGE(what << ": edge " << t.speed << " px a frame (centroid " << t.drift << "), contrast "
               << t.contrast << " codes, floor " << t.floor
               << "; left at age 1, 2, 4, 8: " << t.age[0] << " (" << t.pixels[0] << " px), "
               << t.age[1] << " (" << t.pixels[1] << "), " << t.age[2] << " (" << t.pixels[2]
               << "), " << t.age[3] << " (" << t.pixels[3] << ")");
}

// The trail_tests.cpp bound: the floor and a twentieth of the contrast, at every age with pixels.
bool within(const LightTrail& t) {
  bool ok = true;
  for (u32 i = 0; i < 4; ++i) {
    if (t.pixels[i] > 10) ok = ok && t.age[i] <= t.floor + t.contrast / 20.0;
  }
  return ok;
}

LightTrail rigid_flight(const gfx::Device& device, f32 step) {
  Rig accumulated;
  Rig fresh;
  LightTrail out;
  if (!make_rigid_scene(step, accumulated.data, out.error) ||
      !make_rigid_scene(step, fresh.data, out.error) || !accumulated.finish(device) ||
      !fresh.finish(device)) {
    out.error += accumulated.error + fresh.error;
    return out;
  }
  return fly(accumulated, fresh, [&](u32 k, FrameDesc&, Rig& rig) {
    if (k == 0) return true;
    const SceneInstance at = box_at(step, k);
    return rig.renderer.move_instances(std::span<const u32>(&k_caster, 1),
                                       std::span<const SceneInstance>(&at, 1), &rig.error);
  });
}

}  // namespace

// A box the host moves 3 m above a still ground, its shadow's edge at about two thirds of a pixel,
// two, three and six pixels a frame. Main's rule (`light_follow` off) leaves the shadow's old
// places at the blend's weight; the witness clips them where the edge moved further in a frame than
// the 3x3 brackets, which is a pixel: slower than that the offsets alone could have made the
// change, and the light still follows over the blend's length (the case says how much).
TEST_CASE("light trails: a shadow the host moves over a still ground") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  ScopedTunable mode("renderer.reconstruction.accumulation", "on");
  g_width = 512;
  g_height = 288;
  const f32 steps[] = {0.03f, 0.1f, 0.2f, 0.4f};
  for (const f32 step : steps) {
    CAPTURE(step);
    LightTrail off;
    LightTrail clip;
    LightTrail cut;
    {
      ScopedTunable follow("renderer.reconstruction.light_follow", "off");
      off = rigid_flight(gpu.device, step);
    }
    {
      ScopedTunable follow("renderer.reconstruction.light_follow", "clip");
      clip = rigid_flight(gpu.device, step);
    }
    {
      ScopedTunable follow("renderer.reconstruction.light_follow", "cut");
      cut = rigid_flight(gpu.device, step);
    }
    REQUIRE_MESSAGE(off.ok, off.error);
    REQUIRE_MESSAGE(clip.ok, clip.error);
    REQUIRE_MESSAGE(cut.ok, cut.error);
    const std::string at = std::to_string(step) + " m a frame";
    report("off, " + at, off);
    report("clip, " + at, clip);
    report("cut, " + at, cut);
    CHECK(off.contrast > 40.0);
    CHECK(off.pixels[0] + off.pixels[1] + off.pixels[2] + off.pixels[3] > 40);
    if (off.drift > 1.5) {
      // Main's rule leaves the light's old place: the case can fail...
      CHECK_FALSE(within(off));
      // ...and the witness takes it out, by a clip or a cut.
      CHECK(within(clip));
      CHECK(within(cut));
    }
  }
}

// **What a mend must not roughen.** The box held still above the ground for two cycles: a shadow
// edge that does not move converges to the cycle's mean, and the witness, gated on (the host moved
// the box once, in place), leaves it as main's rule does. The edge's pixels are those whose 3x3 in
// `mean` mode's converged frame spans more than half the contrast; rms against that frame.
TEST_CASE("light trails: a still shadow's edge converges as before") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  g_width = 512;
  g_height = 288;
  const auto converge = [&](const char* accumulation, const char* follow, CapturedFrame& out) {
    ScopedTunable mode("renderer.reconstruction.accumulation", accumulation);
    ScopedTunable rule("renderer.reconstruction.light_follow", follow);
    Rig rig;
    std::string error;
    REQUIRE_MESSAGE(make_rigid_scene(0.0f, rig.data, error), error);
    REQUIRE_MESSAGE(rig.finish(gpu.device), rig.error);
    const SceneInstance at = box_at(0.0f, 0);
    REQUIRE_MESSAGE(rig.renderer.move_instances(std::span<const u32>(&k_caster, 1),
                                                std::span<const SceneInstance>(&at, 1), &rig.error),
                    rig.error);
    FrameDesc frame = held_frame();
    CaptureChannels channels;
    channels.ids = true;
    const u32 frames = std::strcmp(accumulation, "mean") == 0 ? 1u : 32u;
    for (u32 k = 0; k < frames; ++k) {
      frame.history_reset = k == 0;
      REQUIRE_MESSAGE(rig.renderer.capture(frame, channels, out, &rig.error), rig.error);
    }
  };
  CapturedFrame mean;
  CapturedFrame off;
  CapturedFrame clip;
  converge("mean", "off", mean);
  converge("on", "off", off);
  converge("on", "clip", clip);
  f64 hi = 0.0;
  f64 lo = 255.0;
  for (u32 p = 0; p < (g_width * g_height); ++p) {
    if (mean.ids[p * k_id_words] != k_ground) continue;
    hi = std::max(hi, luma(mean.color, p));
    lo = std::min(lo, luma(mean.color, p));
  }
  f64 off_sum = 0.0;
  f64 clip_sum = 0.0;
  u32 edge = 0;
  u32 apart = 0;
  for (u32 p = 0; p < (g_width * g_height); ++p) {
    apart += std::memcmp(&off.color[p * 4], &clip.color[p * 4], 4) != 0 ? 1u : 0u;
    if (mean.ids[p * k_id_words] != k_ground) continue;
    const u32 x = p % g_width;
    const u32 y = p / g_width;
    if (x == 0 || y == 0 || x + 1 == g_width || y + 1 == g_height) continue;
    f64 nlo = 255.0;
    f64 nhi = 0.0;
    bool ground = true;  // a shadow's edge, not the box's silhouette against the ground
    for (u32 n = 0; n < 9; ++n) {
      const u32 q = (y + n / 3 - 1) * g_width + (x + n % 3 - 1);
      ground = ground && mean.ids[q * k_id_words] == k_ground;
      nlo = std::min(nlo, luma(mean.color, q));
      nhi = std::max(nhi, luma(mean.color, q));
    }
    if (!ground || nhi - nlo < 0.5 * (hi - lo)) continue;
    const f64 a = luma(off.color, p) - luma(mean.color, p);
    const f64 b = luma(clip.color, p) - luma(mean.color, p);
    off_sum += a * a;
    clip_sum += b * b;
    ++edge;
  }
  const f64 off_rms = edge > 0 ? std::sqrt(off_sum / edge) : 0.0;
  const f64 clip_rms = edge > 0 ? std::sqrt(clip_sum / edge) : 0.0;
  MESSAGE("a still shadow's edge over " << edge << " px after 32 frames, rms from the converged "
                                        << "mean: main's rule " << off_rms << " codes, the witness "
                                        << clip_rms << "; " << apart << " pixels differ");
  REQUIRE(edge > 30);
  // The witness takes nothing from a shadow that does not move: the same bytes as main's rule.
  CHECK(apart == 0u);
  CHECK(clip_rms <= off_rms);
}

#if ENGINE_RENDERER_TESTS_FLORA
// The young palm swaying in a wind over a still ground, the eye held: its fronds' shadows move as
// the wind bends them (the pool's poses; the cascaded maps' tier draws the same poses into its
// maps). A breeze, a strong wind and a gale, by the flora's strength over a record's mean.
TEST_CASE("light trails: a swaying tree's shadow over a still ground") {
  const test::TempDir tmp("renderer_light_trail_palm");
  REQUIRE(tmp.ok());
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  ScopedTunable mode("renderer.reconstruction.accumulation", "on");
  // A gale's frond shadows move several pixels a frame at the owner's 3840 x 2160; a quarter of
  // that across here.
  g_width = 960;
  g_height = 540;
  const struct {
    const char* what;
    f32 wind;
  } winds[] = {{"a breeze", 0.5f}, {"a strong wind", 1.5f}, {"a gale", 3.0f}};
  for (const auto& w : winds) {
    CAPTURE(w.what);
    LightTrail runs[2];
    const char* rules[2] = {"off", "clip"};
    bool csm = false;
    for (u32 r = 0; r < 2; ++r) {
      ScopedTunable follow("renderer.reconstruction.light_follow", rules[r]);
      Rig accumulated;
      Rig fresh;
      REQUIRE_MESSAGE(make_palm_scene(tmp, accumulated.data, accumulated.error), accumulated.error);
      REQUIRE_MESSAGE(make_palm_scene(tmp, fresh.data, fresh.error), fresh.error);
      REQUIRE_MESSAGE(accumulated.finish(gpu.device), accumulated.error);
      REQUIRE_MESSAGE(fresh.finish(gpu.device), fresh.error);
      REQUIRE(accumulated.resolved.deform_pass);
      csm = accumulated.resolved.csm;
      FrameFlora wind;
      wind.wind_set = true;
      wind.wind_to = Vec2{-1.0f, 0.0f};
      wind.wind_strength = w.wind;
      runs[r] = fly(accumulated, fresh, [&](u32 k, FrameDesc& frame, Rig&) {
        frame.frame_index = 60 + k;
        frame.world_time_s = 2.0 + 0.2 * static_cast<f64>(k);
        frame.flora = wind;
        return true;
      });
      REQUIRE_MESSAGE(runs[r].ok, runs[r].error);
    }
    const std::string tier = csm ? " (cascaded maps)" : " (rays)";
    report(std::string("off, ") + w.what + tier, runs[0]);
    report(std::string("clip, ") + w.what + tier, runs[1]);
    CHECK(runs[0].contrast > 20.0);
    // Where main's rule left a trail past the bound, the witness leaves less of it at every age.
    if (!within(runs[0])) {
      for (u32 i = 0; i < 4; ++i) {
        CAPTURE(k_ages[i]);
        if (runs[1].pixels[i] > 10) CHECK(runs[1].age[i] < runs[0].age[i]);
      }
    }
  }
}
#endif
