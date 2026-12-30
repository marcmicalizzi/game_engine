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
#include <foundation/image/png.h>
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
  Vector<Vec2> uvs;  // a face's own square, read only by a textured scene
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
      m.uvs.push_back(Vec2{s, t});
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
bool leaves_as_roots(const MeshSource& source, geometry::ClusterLodMesh& out, std::string& error,
                     bool uvs = false) {
  geometry::AttributeSource attributes;
  attributes.normals = std::span<const Vec3>(source.normals.data(), source.normals.size());
  if (uvs) attributes.uvs = std::span<const Vec2>(source.uvs.data(), source.uvs.size());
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

// The comb 1.5 m above the ground in the held eye's view, `shift` metres along x.
SceneInstance comb_at(f32 shift) {
  return placed(1, Vec3{-1.5f + shift, 1.5f, -1.7f}, Vec3{1.0f, 1.0f, 1.0f});
}

// A grey of white noise, 512 texels square, one value a texel from 0.15 to 0.85: on the 12 m ground
// a texel is 2.3 cm, about a pixel at 512 x 288 from the held eye, so the offsets move every
// pixel's sample across texels of other values (the mip's limit, where a still picture varies
// most).
bool noise_texture(assets::ImageRef& out) {
  constexpr u32 k_side = 512;
  Vector<u8> texels(k_side * k_side * 4);
  for (u32 i = 0; i < k_side * k_side; ++i) {
    u32 h = i * 0x9e3779b9u;
    h ^= h >> 16;
    h *= 0x85ebca6bu;
    h ^= h >> 13;
    const u8 v = static_cast<u8>(38u + (h & 0xffu) * 179u / 255u);
    texels[i * 4] = v;
    texels[i * 4 + 1] = v;
    texels[i * 4 + 2] = v;
    texels[i * 4 + 3] = 255;
  }
  out.name = "noise";
  out.mime_type = "image/png";
  return image::encode_png(k_side, k_side, 4, std::span<const u8>(texels.data(), texels.size()),
                           out.bytes);
}

// **A comb of thin bars** (R317): sixteen bars 6 cm square and 3 m long along z, 16 cm apart, so
// their shadows on the ground are stripes of 2.6 pixels with gaps of 4.3 at 512 x 288 from the held
// eye: every 3x3 near them holds both lights, as a sward's blades' shadows on the soil do.
constexpr u32 k_comb_bars = 16;
constexpr f32 k_comb_period = 0.16f;

MeshSource comb_mesh() {
  MeshSource m;
  const f32 w = 0.06f;
  const Vec3 x{w, 0.0f, 0.0f};
  const Vec3 y{0.0f, w, 0.0f};
  const Vec3 z{0.0f, 0.0f, 3.0f};
  for (u32 b = 0; b < k_comb_bars; ++b) {
    const f32 left = (static_cast<f32>(b) - 0.5f * static_cast<f32>(k_comb_bars)) * k_comb_period;
    const Vec3 o{left, 0.0f, -1.5f};
    add_face(m, o + x, y, z, 1);
    add_face(m, o, z, y, 1);
    add_face(m, o + y, z, x, 1);
    add_face(m, o, x, z, 1);
    add_face(m, o + z, x, y, 1);
    add_face(m, o, y, x, 1);
  }
  return m;
}

// `textured`: both meshes sample the noise above (the box's albedo raised to show it).
// `comb`: the caster is the comb above, not the box.
bool make_rigid_scene(f32 step, SceneData& out, std::string& error, bool textured = false,
                      bool comb = false) {
  geometry::ClusterLodMesh parts[2];
  if (!leaves_as_roots(sheet_mesh(), parts[0], error, textured) ||
      !leaves_as_roots(comb ? comb_mesh() : box_mesh(), parts[1], error, textured) ||
      !geometry::merge_cluster_meshes(std::span<const geometry::ClusterLodMesh>(parts, 2), out.lod,
                                      out.parts, &error)) {
    return false;
  }
  const f32 albedo[2] = {0.8f, textured ? 0.5f : 0.05f};
  for (u32 m = 0; m < 2; ++m) {
    SourceMesh source;
    assets::Material material;
    material.base_color = Vec4{albedo[m], albedo[m], albedo[m], 1.0f};
    material.metallic = 0.0f;
    material.roughness = 0.9f;
    if (textured) {
      assets::ImageRef image;
      if (!noise_texture(image)) {
        error = "cannot encode the noise texture";
        return false;
      }
      source.data.images.push_back(std::move(image));
      material.base_color_image = 0;
    }
    source.data.materials.push_back(material);
    source.part_material.push_back(0);
    source.part_of_cluster.resize(out.parts[m].cluster_count, 0u);
    out.sources.push_back(std::move(source));
    out.mesh_fit.push_back(Mat4::identity());
  }
  const SceneInstance instances[2] = {placed(0, Vec3{}, Vec3{12.0f, 1.0f, 12.0f}),
                                      comb ? comb_at(0.0f) : box_at(step, 0)};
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
    rd.accumulation_budget = renderer_test::unstated_budget();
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
  u64 witnessed = 0;   // the census's pixels the witness took, over the flight (census on)
  CapturedFrame last;  // the accumulated renderer's last frame, with its ids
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
    out.witnessed += accumulated.renderer.stats().last.history_witnessed;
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
  out.last = std::move(shot);
  out.ok = true;
  return out;
}

// The pixels that are instance `id` in both frames with every pixel within `reach` so, how many of
// them differ in colour and by how many codes at most. A silhouette's pixels are left out: the
// history read there reaches the ground behind, whose history the witness does change. The
// Catmull-Rom read takes texels up to two pixels from where the pixel was, so a reach of 2 leaves
// a caster that moves under a pixel a frame (the palm's fronds) only pixels whose read is its own;
// a rigid box that moves whole keeps its history's footprint on itself with a reach of 1.
struct Own {
  u32 pixels = 0;
  u32 differ = 0;
  u32 worst = 0;
};

Own own_pixels(const CapturedFrame& a, const CapturedFrame& b, u32 id, u32 reach = 1) {
  Own out;
  const u32 side = 2 * reach + 1;
  for (u32 p = 0; p < (g_width * g_height); ++p) {
    const u32 x = p % g_width;
    const u32 y = p / g_width;
    if (x < reach || y < reach || x + reach >= g_width || y + reach >= g_height) continue;
    bool inside = true;
    for (u32 n = 0; n < side * side; ++n) {
      const u32 q = (y + n / side - reach) * g_width + (x + n % side - reach);
      inside = inside && a.ids[q * k_id_words] == id && b.ids[q * k_id_words] == id;
    }
    if (!inside) continue;
    ++out.pixels;
    u32 apart = 0;
    for (u32 c = 0; c < 3; ++c) {
      const i32 d = static_cast<i32>(a.color[p * 4 + c]) - static_cast<i32>(b.color[p * 4 + c]);
      apart = std::max(apart, static_cast<u32>(d < 0 ? -d : d));
    }
    out.differ += apart != 0 ? 1u : 0u;
    out.worst = std::max(out.worst, apart);
  }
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
  ScopedTunable census("renderer.reconstruction.census", "true");
  g_width = 512;
  g_height = 288;
  const f32 steps[] = {0.03f, 0.1f, 0.2f, 0.4f};
  u32 moving = 0;    // the speeds whose shadow moved past the 3 x 3 (the checks below ran)
  u32 own_seen = 0;  // the box's own pixels compared, over every speed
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
    // The box's own pixels: an instance the host moved is never asked (`ever_moved`), so they are
    // the same bytes whatever the rule.
    const Own own_clip = own_pixels(off.last, clip.last, k_caster);
    const Own own_cut = own_pixels(off.last, cut.last, k_caster);
    MESSAGE(at << ": the witness took " << clip.witnessed << " (clip) and " << cut.witnessed
               << " (cut) pixels over the flight; of the box's own " << own_clip.pixels
               << " pixels " << own_clip.differ << " and " << own_cut.differ << " differ from off");
    CHECK(off.witnessed == 0u);   // the switch off asks nothing
    own_seen += own_clip.pixels;  // the fastest box has left the picture by the last frame
    CHECK(own_clip.differ == 0u);
    CHECK(own_cut.differ == 0u);
    if (off.drift > 1.5) {
      ++moving;
      // Main's rule leaves the light's old place: the case can fail...
      CHECK_FALSE(within(off));
      // ...and the witness takes it out, by a clip or a cut, having run.
      CHECK(within(clip));
      CHECK(within(cut));
      CHECK(clip.witnessed > 0u);
      CHECK(cut.witnessed > 0u);
    }
  }
  // The three faster speeds move the shadow past the 3 x 3: a drift measured wrong skips nothing.
  REQUIRE(moving >= 3u);
  CHECK(own_seen > 1000u);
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
  ScopedTunable census("renderer.reconstruction.census", "true");
  u64 witnessed = 0;  // the census's pixels the witness took, over every flight
  const auto converge = [&](const char* accumulation, const char* follow, CapturedFrame& out,
                            const char* sigma = "0") {
    ScopedTunable mode("renderer.reconstruction.accumulation", accumulation);
    ScopedTunable rule("renderer.reconstruction.light_follow", follow);
    ScopedTunable moments("renderer.reconstruction.light_moments", sigma);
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
      witnessed += rig.renderer.stats().last.history_witnessed;
    }
  };
  CapturedFrame mean;
  CapturedFrame off;
  CapturedFrame clip;
  CapturedFrame cut;
  converge("mean", "off", mean);
  converge("on", "off", off);
  converge("on", "clip", clip);
  converge("on", "cut", cut);
  // R317's second witness, on the same still edge: the same bytes as main's rule too.
  CapturedFrame moments;
  converge("on", "off", moments, "3");
  f64 hi = 0.0;
  f64 lo = 255.0;
  for (u32 p = 0; p < (g_width * g_height); ++p) {
    if (mean.ids[p * k_id_words] != k_ground) continue;
    hi = std::max(hi, luma(mean.color, p));
    lo = std::min(lo, luma(mean.color, p));
  }
  f64 off_sum = 0.0;
  f64 clip_sum = 0.0;
  f64 cut_sum = 0.0;
  u32 edge = 0;
  u32 apart = 0;
  for (u32 p = 0; p < (g_width * g_height); ++p) {
    apart += std::memcmp(&off.color[p * 4], &clip.color[p * 4], 4) != 0 ? 1u : 0u;
    apart += std::memcmp(&off.color[p * 4], &cut.color[p * 4], 4) != 0 ? 1u : 0u;
    apart += std::memcmp(&off.color[p * 4], &moments.color[p * 4], 4) != 0 ? 1u : 0u;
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
    const f64 c = luma(cut.color, p) - luma(mean.color, p);
    off_sum += a * a;
    clip_sum += b * b;
    cut_sum += c * c;
    ++edge;
  }
  const f64 off_rms = edge > 0 ? std::sqrt(off_sum / edge) : 0.0;
  const f64 clip_rms = edge > 0 ? std::sqrt(clip_sum / edge) : 0.0;
  const f64 cut_rms = edge > 0 ? std::sqrt(cut_sum / edge) : 0.0;
  MESSAGE("a still shadow's edge over "
          << edge << " px after 32 frames, rms from the converged mean: main's rule " << off_rms
          << " codes, clip " << clip_rms << ", cut " << cut_rms << "; " << apart
          << " pixels differ; the witness took " << witnessed);
  REQUIRE(edge > 30);
  // The witness takes nothing from a shadow that does not move: the same bytes as main's rule,
  // and the census says it took nothing (the gate was open: the host's move in place).
  CHECK(apart == 0u);
  CHECK(witnessed == 0u);
  CHECK(clip_rms <= off_rms);
  CHECK(cut_rms <= off_rms);
}

// **A still view whose frames vary** (the reader's first finding): the still edge above is the same
// picture in every frame on the rays, so it cannot show the witness taking noise. Here the ground
// and the box sample a noise texture a texel about a pixel wide, the bounce is on where the device
// traces (its cache's samples change every frame), the box is moved once in place so the gate is
// open, and nothing moves. Each rule's 32nd frame against `mean` mode's converged cycle, rms luma
// over the ground away from the box; and the pixels the witness took a frame. **The promise**: with
// nothing moving, `clip` and `cut` stand no further from the converged picture than a quarter more
// than main's rule does. **It does not hold** (2026-11-30, the RTX 5090: off 0.50 codes, clip 0.99,
// cut 4.04, the witness taking 3,439 pixels a frame of 116,772 ground pixels; renderer.md, "Light
// that moves over a still surface"): `may_fail` until a witness that takes no noise lands (R278),
// and the margin is not tuned to pass it. The flights are flown once and read by two cases: the
// promise (`may_fail`), and what does hold, the box's own pixels (`ever_moved`) and the premises.
namespace {
struct StillNoise {
  bool ran = false;
  bool traces = false;
  // off, clip, cut, and R317's second witness (light_moments 3, light_follow off)
  f64 rms[4] = {};
  u64 witnessed[4] = {};
  u32 varied[4] = {};
  Own own_clip;
  Own own_cut;
  Own own_moments;
};

const StillNoise& still_noise(Gpu& gpu) {
  static StillNoise out;
  if (out.ran) return out;
  g_width = 512;
  g_height = 288;
  const bool traces = gpu.device.features().ray_query;
  ScopedTunable census("renderer.reconstruction.census", "true");
  ScopedTunable gi("renderer.gi.mode", traces ? "bounce" : "off");
  ScopedTunable guide("renderer.gi.guide", "true");
  ScopedTunable memory("renderer.gi.memory", "true");
  constexpr u32 k_held = 32;
  const auto converge = [&](const char* accumulation, const char* follow, CapturedFrame& captured,
                            u64& witnessed, u32& varied, const char* sigma) {
    ScopedTunable mode("renderer.reconstruction.accumulation", accumulation);
    ScopedTunable rule("renderer.reconstruction.light_follow", follow);
    ScopedTunable moments("renderer.reconstruction.light_moments", sigma);
    Rig rig;
    std::string error;
    REQUIRE_MESSAGE(make_rigid_scene(0.0f, rig.data, error, true), error);
    REQUIRE_MESSAGE(rig.finish(gpu.device), rig.error);
    const SceneInstance at = box_at(0.0f, 0);
    REQUIRE_MESSAGE(rig.renderer.move_instances(std::span<const u32>(&k_caster, 1),
                                                std::span<const SceneInstance>(&at, 1), &rig.error),
                    rig.error);
    FrameDesc frame = held_frame();
    CaptureChannels channels;
    channels.ids = true;
    const u32 frames = std::strcmp(accumulation, "mean") == 0 ? 1u : k_held;
    CapturedFrame before;
    witnessed = 0;
    varied = 0;
    for (u32 k = 0; k < frames; ++k) {
      frame.history_reset = k == 0;
      frame.frame_index = k;
      REQUIRE_MESSAGE(rig.renderer.capture(frame, channels, captured, &rig.error), rig.error);
      witnessed += rig.renderer.stats().last.history_witnessed;
      if (k + 1 == frames && k > 0) {
        for (u32 p = 0; p < (g_width * g_height); ++p)
          varied += std::memcmp(&before.color[p * 4], &captured.color[p * 4], 4) != 0 ? 1u : 0u;
      }
      if (k + 2 == frames) before = captured;
    }
  };
  CapturedFrame mean;
  CapturedFrame runs[4];
  u64 witnessed[4] = {};
  u32 varied[4] = {};
  u64 unused = 0;
  u32 unused_varied = 0;
  const char* rules[4] = {"off", "clip", "cut", "off"};
  const char* sigmas[4] = {"0", "0", "0", "3"};
  const char* names[4] = {"off", "clip", "cut", "moments 3"};
  converge("mean", "off", mean, unused, unused_varied, "0");
  for (u32 r = 0; r < 4; ++r)
    converge("on", rules[r], runs[r], witnessed[r], varied[r], sigmas[r]);
  // The ground away from the box: its 3 x 3 all ground in the converged frame.
  f64 sum[4] = {};
  u32 ground = 0;
  for (u32 p = 0; p < (g_width * g_height); ++p) {
    const u32 x = p % g_width;
    const u32 y = p / g_width;
    if (x == 0 || y == 0 || x + 1 == g_width || y + 1 == g_height) continue;
    bool inside = true;
    for (u32 n = 0; n < 9; ++n)
      inside = inside &&
               mean.ids[((y + n / 3 - 1) * g_width + (x + n % 3 - 1)) * k_id_words] == k_ground;
    if (!inside) continue;
    ++ground;
    for (u32 r = 0; r < 4; ++r) {
      const f64 d = luma(runs[r].color, p) - luma(mean.color, p);
      sum[r] += d * d;
    }
  }
  REQUIRE(ground > 1000u);
  out.traces = traces;
  for (u32 r = 0; r < 4; ++r) {
    out.rms[r] = std::sqrt(sum[r] / ground);
    out.witnessed[r] = witnessed[r];
    out.varied[r] = varied[r];
    MESSAGE(
        (std::string(names[r]) + (traces ? " (rays, the bounce)" : " (cascaded maps, no bounce)"))
        << ": " << out.rms[r] << " codes rms from the converged mean over " << ground
        << " ground pixels; the witness took " << static_cast<f64>(witnessed[r]) / (k_held - 1)
        << " pixels a frame; " << varied[r] << " pixels changed between the last two frames");
  }
  // The box held still but moved by the host: its own pixels are never asked.
  out.own_clip = own_pixels(runs[0], runs[1], k_caster);
  out.own_cut = own_pixels(runs[0], runs[2], k_caster);
  out.own_moments = own_pixels(runs[0], runs[3], k_caster);
  MESSAGE("the box's own " << out.own_clip.pixels << " pixels: " << out.own_clip.differ
                           << " (clip), " << out.own_cut.differ << " (cut) and "
                           << out.own_moments.differ << " (moments) differ from off");
  out.ran = true;
  return out;
}
}  // namespace

TEST_CASE("light trails: a still view whose frames vary leaves a moved instance alone") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const StillNoise& still = still_noise(gpu);
  REQUIRE(still.ran);
  CHECK(still.varied[0] > 1000u);  // the fixture's premise: the frames vary on a still view
  CHECK(still.witnessed[0] == 0u);
  CHECK(still.own_clip.pixels > 100u);
  CHECK(still.own_clip.differ == 0u);
  CHECK(still.own_cut.differ == 0u);
  CHECK(still.own_moments.differ == 0u);
}

TEST_CASE("light trails: a still view whose frames vary is not roughened" * doctest::may_fail()) {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const StillNoise& still = still_noise(gpu);
  REQUIRE(still.ran);
  CHECK(still.rms[1] <= 1.25 * still.rms[0]);
  CHECK(still.rms[2] <= 1.25 * still.rms[0]);
}

// **R317's promise on the same still view**: the second witness holds a sample to the pixel's own
// spread over time, which the offsets and the texel at the mip's limit put there, and asks for two
// frames running, so with nothing moving it stands no further from the converged picture than a
// quarter more than main's rule.
TEST_CASE("light trails: a still view whose frames vary is not roughened by the second witness") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const StillNoise& still = still_noise(gpu);
  REQUIRE(still.ran);
  CHECK(still.rms[3] <= 1.25 * still.rms[0]);
}

// **Thin shadows that move over a still ground** (R317; docs/experiments/light-in-the-sward.md).
// On G237's meadow the trail the owner saw is the blades' shadows on the bare soil: stripes a few
// pixels wide, so every 3x3 holds both lights and R272's witness, which holds last frame's sample
// to this frame's 3x3, takes a tenth of the soil whose light changed. Here the comb's shadow,
// stripes of 2.6 pixels with gaps of 4.3, jumps by half its period at frame `k_comb_jump` (every
// striped pixel's light flips) and holds. The trail at age `a` is the mean |accumulated - fresh|
// luma over the ground pixels whose fresh light flipped at the jump and held since, `a` frames
// after it; the frames until the history agrees are the first age within `trail_tests.cpp`'s bound.
// The fresh frames are drawn at the cycle's first offset (a reset starts the phase again), so a
// pixel steady in them may still be one a stripe's edge crosses under the accumulated one's offsets.
namespace {
constexpr u32 k_comb_frames = 32;
constexpr u32 k_comb_jump = 16;

struct CombTrail {
  f64 age[k_comb_frames - k_comb_jump] = {};  // codes, a = 0 the frame of the jump
  u32 pixels = 0;                             // ground pixels that flipped and held
  f64 floor = 0.0;                            // the same over ground no stripe touched
  f64 contrast = 0.0;                         // lit ground against shadowed, before the jump
  u64 witnessed = 0;                          // the census's pixels taken, over the flight
  u32 left[2] =
      {};  // flipped pixels a quarter of the contrast off at 4 frames: darkened, brightened
  CapturedFrame last;  // the accumulated renderer's last frame
  bool ok = false;
  std::string error;

  f64 bound() const { return floor + contrast / 20.0; }
  // The first age at which the history agrees, and stays so; the flight's length when it never
  // does.
  u32 agrees() const {
    u32 at = k_comb_frames - k_comb_jump;
    for (u32 a = k_comb_frames - k_comb_jump; a-- > 0;) {
      if (age[a] > bound()) break;
      at = a;
    }
    return at;
  }
};

CombTrail comb_flight(const gfx::Device& device) {
  CombTrail out;
  Rig accumulated;
  Rig fresh;
  if (!make_rigid_scene(0.0f, accumulated.data, out.error, false, true) ||
      !make_rigid_scene(0.0f, fresh.data, out.error, false, true) || !accumulated.finish(device) ||
      !fresh.finish(device)) {
    out.error += accumulated.error + fresh.error;
    return out;
  }
  CaptureChannels channels;
  channels.ids = true;
  CapturedFrame shot;
  CapturedFrame drawn;
  const u32 n = g_width * g_height;
  Vector<f64> before(n, 0.0);  // the fresh frame before the jump
  Vector<f64> after(n, 0.0);   // the fresh frame of the jump
  Vector<u8> held(n, 1);       // the fresh light has stayed as it was at the jump since
  Vector<u8> steady(n, 1);     // and as it was before the jump for the eight frames before it
  Vector<u8> still(n, 1);      // the fresh light never moved from the first frame's
  Vector<u8> ground(n, 1);     // ground, with its 3x3, in every fresh frame
  Vector<f64> first(n, 0.0);
  Vector<Vector<f64>> recent(7, Vector<f64>(n, 0.0));  // the fresh frames J - 8 to J - 2
  Vector<Vector<f64>> apart(k_comb_frames - k_comb_jump);
  for (u32 k = 0; k < k_comb_frames; ++k) {
    // Moved once in place at the start, so the frame's gate is open (an instance the host moved).
    if (k == 0 || k == k_comb_jump) {
      const SceneInstance at = comb_at(k == 0 ? 0.0f : 0.5f * k_comb_period);
      for (Rig* rig : {&accumulated, &fresh}) {
        if (!rig->renderer.move_instances(std::span<const u32>(&k_caster, 1),
                                          std::span<const SceneInstance>(&at, 1), &rig->error)) {
          out.error = rig->error;
          return out;
        }
      }
    }
    FrameDesc a = held_frame();
    FrameDesc b = held_frame();
    a.frame_index = k;
    b.frame_index = k;
    a.history_reset = k == 0;
    b.history_reset = true;
    if (!accumulated.renderer.capture(a, channels, shot, &accumulated.error) ||
        !fresh.renderer.capture(b, channels, drawn, &fresh.error)) {
      out.error = accumulated.error + fresh.error;
      return out;
    }
    out.witnessed += accumulated.renderer.stats().last.history_witnessed;
    for (u32 p = 0; p < n; ++p) {
      const f64 y = luma(drawn.color, p);
      if (k == 0) first[p] = y;
      if (k + 1 == k_comb_jump) before[p] = y;
      if (k == k_comb_jump) after[p] = y;
      if (k >= k_comb_jump) held[p] = held[p] != 0 && std::abs(y - after[p]) < 8.0 ? 1 : 0;
      if (k + 1 == k_comb_jump) {
        for (u32 j = 0; j + 1 < 8; ++j)
          steady[p] = steady[p] != 0 && std::abs(recent[j][p] - y) < 8.0 ? 1 : 0;
      }
      if (k + 8 >= k_comb_jump && k + 1 < k_comb_jump) recent[k + 8 - k_comb_jump][p] = y;
      still[p] = still[p] != 0 && std::abs(y - first[p]) < 8.0 ? 1 : 0;
      if (drawn.ids[p * k_id_words] == k_ground) continue;
      const i32 x = static_cast<i32>(p % g_width);
      const i32 yy = static_cast<i32>(p / g_width);
      for (i32 dy = -1; dy <= 1; ++dy) {
        for (i32 dx = -1; dx <= 1; ++dx) {
          const i32 nx = x + dx;
          const i32 ny = yy + dy;
          if (nx < 0 || ny < 0 || nx >= static_cast<i32>(g_width) ||
              ny >= static_cast<i32>(g_height))
            continue;
          ground[static_cast<u32>(ny) * g_width + static_cast<u32>(nx)] = 0;
        }
      }
    }
    if (k >= k_comb_jump) {
      Vector<f64>& row = apart[k - k_comb_jump];
      row.resize(n);
      for (u32 p = 0; p < n; ++p)
        row[p] = std::abs(luma(shot.color, p) - luma(drawn.color, p));
    }
  }
  // The ground's two levels before the jump, from its brightest and darkest pixels.
  f64 hi = 0.0;
  f64 lo = 255.0;
  for (u32 p = 0; p < n; ++p) {
    if (ground[p] == 0) continue;
    hi = std::max(hi, before[p]);
    lo = std::min(lo, before[p]);
  }
  out.contrast = hi - lo;
  f64 floor_sum = 0.0;
  u32 floor_n = 0;
  for (u32 p = 0; p < n; ++p) {
    if (ground[p] == 0) continue;
    if (still[p] != 0) {
      floor_sum += apart.back()[p];
      ++floor_n;
      continue;
    }
    // Flipped: lit to shaded or back by over half the contrast at the jump, steady for the eight
    // frames before it and held since (a pixel an edge straddled before the jump held a mix the
    // offsets made; the page says what is left there).
    if (std::abs(after[p] - before[p]) < 0.5 * out.contrast || held[p] == 0 || steady[p] == 0)
      continue;
    ++out.pixels;
    for (u32 a = 0; a < k_comb_frames - k_comb_jump; ++a)
      out.age[a] += apart[a][p];
    if (apart[4][p] > out.contrast / 4.0) {
      ++out.left[after[p] > before[p] ? 1 : 0];
      if (out.left[0] + out.left[1] <= 4) {
        MESSAGE("left at (" << p % g_width << ", " << p / g_width << "): before " << before[p]
                            << ", after " << after[p] << ", accumulated off by " << apart[4][p]
                            << " at 4 frames");
      }
    }
  }
  for (u32 a = 0; a < k_comb_frames - k_comb_jump; ++a)
    out.age[a] = out.pixels > 0 ? out.age[a] / out.pixels : 0.0;
  out.floor = floor_n > 0 ? floor_sum / floor_n : 0.0;
  out.last = std::move(shot);
  out.ok = true;
  return out;
}

void report(const std::string& what, const CombTrail& t) {
  MESSAGE(what << ": " << t.pixels << " px flipped, contrast " << t.contrast << " codes, floor "
               << t.floor << ", bound " << t.bound()
               << "; left at 0, 1, 2, 4, 8, 15 frames: " << t.age[0] << ", " << t.age[1] << ", "
               << t.age[2] << ", " << t.age[4] << ", " << t.age[8] << ", " << t.age[15]
               << "; agrees after " << t.agrees() << " frames; the witnesses took " << t.witnessed
               << "; left darkened " << t.left[0] << ", brightened " << t.left[1]);
}
}  // namespace

TEST_CASE("light trails: thin shadows that jump over a still ground") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  ScopedTunable mode("renderer.reconstruction.accumulation", "on");
  ScopedTunable census("renderer.reconstruction.census", "true");
  g_width = 512;
  g_height = 288;
  CombTrail off;
  CombTrail clip;
  CombTrail moments;
  {
    ScopedTunable follow("renderer.reconstruction.light_follow", "off");
    off = comb_flight(gpu.device);
  }
  {
    ScopedTunable follow("renderer.reconstruction.light_follow", "clip");
    clip = comb_flight(gpu.device);
  }
  {
    ScopedTunable follow("renderer.reconstruction.light_follow", "off");
    ScopedTunable sigma("renderer.reconstruction.light_moments", "3");
    moments = comb_flight(gpu.device);
  }
  REQUIRE_MESSAGE(off.ok, off.error);
  REQUIRE_MESSAGE(clip.ok, clip.error);
  REQUIRE_MESSAGE(moments.ok, moments.error);
  report("off", off);
  report("clip (R272)", clip);
  report("moments 3", moments);
  // The fixture's premises: stripes that flip, with a contrast, and a trail main's rule leaves.
  REQUIRE(off.pixels > 300u);
  CHECK(off.contrast > 40.0);
  CHECK(off.agrees() > 8u);
  CHECK(off.witnessed == 0u);
  // R272's witness does not see thin stripes move: every 3x3 near them holds both lights.
  CHECK(clip.agrees() > 4u);
  // The second witness: the frame of the jump strays once, the next frame confirms it and the
  // history starts again. Not everywhere: a pixel a stripe's edge crossed under the offsets had
  // samples of both lights before the jump, a spread no sample after it leaves, and it keeps the
  // blend's trail (a fifth to three tenths of the flipped pixels here; the page). So the trail a
  // frame after the jump is under a third of main's and every age's under half of it and under
  // R272's. Those are ratios, which pass if main's rule and the witness grow worse together, so the
  // witness's own trail is held too: under a quarter more than the largest measured after the jump
  // (7.56 codes at age 2 on the RTX 5090, 6.79 at age 1 on the weaker tier, 2026-12-05).
  constexpr f64 k_comb_moments_most = 1.25 * 7.56;
  CHECK(moments.witnessed > 0u);
  CHECK(moments.age[1] < off.age[1] / 3.0);
  for (u32 a = 1; a < k_comb_frames - k_comb_jump; ++a) {
    CAPTURE(a);
    CHECK(moments.age[a] < 0.5 * off.age[a]);
    CHECK(moments.age[a] < clip.age[a]);
    CHECK(moments.age[a] < k_comb_moments_most);
  }
  CHECK(moments.left[0] + moments.left[1] < (off.left[0] + off.left[1]) / 2u);
  // The comb itself is an instance the host moved, never asked: its own pixels as off.
  const Own own = own_pixels(off.last, moments.last, k_caster);
  MESSAGE("the comb's own " << own.pixels << " pixels: " << own.differ << " differ from off");
  CHECK(own.pixels > 100u);
  CHECK(own.differ == 0u);
}

#if ENGINE_RENDERER_TESTS_FLORA
// The young palm swaying in a wind over a still ground, the eye held: its fronds' shadows move as
// the wind bends them (the pool's poses; the cascaded maps' tier draws the same poses into its
// maps). A breeze, a strong wind and a gale, by the flora's strength over a record's mean.
TEST_CASE("light trails: a swaying tree's shadow over a still ground") {
  const test::TempDir tmp("renderer_light_trail_palm");
  REQUIRE(tmp.ok());
  // The young palm of trail_tests.cpp standing on a square of ground 24 m across (in the case: a
  // helper that only the flora build calls is refused by Clang's minimal build).
  const auto make_palm_scene = [&tmp](SceneData& out, std::string& error) {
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
  };
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  ScopedTunable mode("renderer.reconstruction.accumulation", "on");
  ScopedTunable census("renderer.reconstruction.census", "true");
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
      REQUIRE_MESSAGE(make_palm_scene(accumulated.data, accumulated.error), accumulated.error);
      REQUIRE_MESSAGE(make_palm_scene(fresh.data, fresh.error), fresh.error);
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
    // The palm's own pixels: a deformed instance is never asked (the witness's rigid test), so its
    // swaying fronds keep their history as main's rule keeps it (R194's crowns).
    // Its fronds move under a pixel a frame, so only the pixels whose history read is all palm
    // (a reach of 2); the 3 x 3's count is said beside it (its rim reads the ground's history).
    const Own own = own_pixels(runs[0].last, runs[1].last, k_caster, 2);
    const Own rim = own_pixels(runs[0].last, runs[1].last, k_caster, 1);
    MESSAGE(std::string(w.what) << tier << ": the witness took " << runs[1].witnessed
                                << " pixels over the flight; of the palm's own " << own.pixels
                                << " pixels " << own.differ
                                << " differ from off (within its 3 x 3: " << rim.differ << " of "
                                << rim.pixels << ", at most " << rim.worst << " codes)");
    CHECK(runs[0].witnessed == 0u);
    CHECK(runs[1].witnessed > 0u);
    CHECK(own.pixels > 100u);
    // Not the same bytes: a frond's history read still reaches ground whose history the witness
    // changed, and that shows as rounding, 2 to 7 of its 8,300 pixels a code or two apart (the RTX
    // 5090, 2026-11-30). An asked frond is clipped or restarted instead: with the rigid test taken
    // out, 11 to 29 codes within the 3 x 3 and 107 to 265 of the 8,300 pixels apart. So the bound
    // is two codes anywhere inside the palm's 3 x 3.
    CHECK(rim.worst <= 2u);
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
