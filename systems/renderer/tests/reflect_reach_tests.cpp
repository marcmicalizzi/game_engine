// What a reflection can see when the eye cannot (roadmap R257;
// docs/experiments/reflection-reach.md; docs/subsystems/renderer.md, "Reflections on smooth
// surfaces"). On the tree's fixture content/test-scenes/glass-reach: a glass front beside a plaza,
// and towers that stand where a camera looking at the glass cannot see them. A smooth surface's ray
// is traced against the frame's own structures (the cut, the shadow casters, and the eye's shell),
// so what is in a pane depends on where the camera looks. The cases count it against the whole
// scene traced on the CPU: the scene is nine boxes and the front a plane, so each pane pixel's
// mirror ray has an exact answer.
#include "test_device.h"

#include <domain/gfx/device.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <string>

using namespace engine;
using namespace engine::renderer;

namespace {

constexpr u32 k_width = 480;
constexpr u32 k_height = 270;
constexpr f64 k_pi = 3.14159265358979323846;
constexpr f64 k_morning_s = 10.0 * 3600.0;  // the sky's epoch is midnight; the fixture's 10:00

// A box of the scene: the centre and full size of an instance's mesh bounds as placed, read from
// the loaded scene (`boxes_from_scene`), so the CPU traces what the renderer was given. The plaza
// and the front are unit cubes scaled; the towers are authored in metres and placed unscaled, as an
// exporter writes a building, so the cull's spheres are their own and not a scaled cube's (a cube
// scaled 16 x 60 x 16 is tested as a sphere of 0.87 x 60 m, which reaches the eye from 40 m).
struct Box {
  f64 c[3];
  f64 s[3];
  const char* name;
};
constexpr i32 k_max_boxes = 16;
// The fixture's instances, in the scene file's order.
constexpr const char* k_fixture_names[] = {
    "plaza",
    "glass front",
    "tower 20 m behind (in the shell)",
    "tower 40 m behind",
    "tower 100 m behind",
    "tower 250 m behind",
    "tower beside (in view from 45 degrees)",
    "block (in the shell)",
    "tower hidden behind the block (in view at 75)",
};
constexpr i32 k_fixture_count = static_cast<i32>(sizeof(k_fixture_names) / sizeof(char*));
// The boxes the CPU traces against: the scene being counted.
Vector<Box> g_boxes;
i32 box_count() { return static_cast<i32>(g_boxes.size()); }
constexpr i32 k_front = 1;
constexpr i32 k_shell_tower = 2;
constexpr i32 k_beside = 6;
constexpr i32 k_sky = -1;
constexpr i32 k_not_front = -2;
constexpr i32 k_edge = -3;

// The eye and the headings: azimuth from +x (the front's normal, reversed) towards +z, ten degrees
// up. The front is in view at every one; the frame is 91.6 degrees wide.
constexpr f64 k_eye[3] = {0.0, 1.7, 0.0};
constexpr f64 k_headings_deg[] = {0, 15, 30, 45, 60, 75};
constexpr u32 k_heading_count = sizeof(k_headings_deg) / sizeof(k_headings_deg[0]);
constexpr f64 k_pitch_deg = 10.0;
constexpr f64 k_fov_y = 60.0 * k_pi / 180.0;

struct V3 {
  f64 x, y, z;
};
V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
V3 operator*(V3 a, f64 k) { return {a.x * k, a.y * k, a.z * k}; }
f64 dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
V3 cross(V3 a, V3 b) {
  return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
V3 normalized(V3 a) { return a * (1.0 / std::sqrt(dot(a, a))); }

// The nearest entry of a ray into a box, or a negative number.
f64 hit_box(const Box& b, V3 o, V3 d) {
  const f64 origin[3] = {o.x, o.y, o.z};
  const f64 dir[3] = {d.x, d.y, d.z};
  f64 t0 = 0.0;
  f64 t1 = 1e30;
  for (u32 a = 0; a < 3; ++a) {
    const f64 lo = b.c[a] - 0.5 * b.s[a];
    const f64 hi = b.c[a] + 0.5 * b.s[a];
    if (std::fabs(dir[a]) < 1e-300) {
      if (origin[a] < lo || origin[a] > hi) return -1.0;
      continue;
    }
    f64 ta = (lo - origin[a]) / dir[a];
    f64 tb = (hi - origin[a]) / dir[a];
    if (ta > tb) {
      const f64 t = ta;
      ta = tb;
      tb = t;
    }
    if (ta > t0) t0 = ta;
    if (tb < t1) t1 = tb;
    if (t0 > t1) return -1.0;
  }
  return t0;
}

i32 nearest_box(V3 o, V3 d, i32 skip, f64* t_out) {
  i32 best = k_sky;
  f64 best_t = 1e30;
  for (i32 i = 0; i < box_count(); ++i) {
    if (i == skip) continue;
    const f64 t = hit_box(g_boxes[i], o, d);
    if (t > 0.0 && t < best_t) {
      best_t = t;
      best = i;
    }
  }
  if (t_out != nullptr) *t_out = best_t;
  return best;
}

// The camera's own basis (math.h's look_at with +y up, perspective_reversed_z), in f64.
struct Basis {
  V3 f, s, u;
  f64 tx, ty;  // tan of the half field across and up
};
V3 heading_dir(f64 deg) {
  const f64 h = deg * k_pi / 180.0;
  const f64 p = k_pitch_deg * k_pi / 180.0;
  return {std::cos(p) * std::cos(h), std::sin(p), std::cos(p) * std::sin(h)};
}
Basis basis_at(f64 deg) {
  Basis b;
  b.f = normalized(heading_dir(deg));
  b.s = normalized(cross(b.f, V3{0, 1, 0}));
  b.u = cross(b.s, b.f);
  b.ty = std::tan(k_fov_y * 0.5);
  b.tx = b.ty * static_cast<f64>(k_width) / static_cast<f64>(k_height);
  return b;
}
Camera camera_at(f64 deg) {
  const V3 d = heading_dir(deg);
  Camera c;
  c.position = WorldPos(k_eye[0], k_eye[1], k_eye[2]);
  c.target = WorldPos(k_eye[0] + 10.0 * d.x, k_eye[1] + 10.0 * d.y, k_eye[2] + 10.0 * d.z);
  c.fov_y = static_cast<f32>(k_fov_y);
  return c;
}
// The ray through a point of the image, x right and y down in pixels (a pixel's centre is +0.5).
V3 pixel_ray(const Basis& b, f64 px, f64 py) {
  const f64 nx = 2.0 * px / k_width - 1.0;
  const f64 ny = 1.0 - 2.0 * py / k_height;
  return normalized(b.f + b.s * (nx * b.tx) + b.u * (ny * b.ty));
}

// What a structure of the whole scene would answer for the mirror ray at one point of the image:
// k_not_front where the eye's ray meets something else first, else the box the mirror ray meets
// first, or k_sky.
i32 truth_at(const Basis& b, f64 px, f64 py) {
  const V3 eye{k_eye[0], k_eye[1], k_eye[2]};
  const V3 d = pixel_ray(b, px, py);
  f64 t = 0.0;
  if (nearest_box(eye, d, -1, &t) != k_front) return k_not_front;
  const V3 p = eye + d * t;
  const V3 r{-d.x, d.y, d.z};  // the front's face is the plane x = 10, its normal -x
  return nearest_box(p + r * 1e-6, r, k_front, nullptr);
}
// The pixel's answer where its centre and four points 0.45 px from it agree, else k_edge: a pixel
// at an edge of what the mirror shows is the rasterizer's and the ray's rounding, not the property.
i32 interior_truth(const Basis& b, u32 x, u32 y) {
  const f64 cx = x + 0.5;
  const f64 cy = y + 0.5;
  const i32 c = truth_at(b, cx, cy);
  constexpr f64 k_o = 0.45;
  const f64 offsets[4][2] = {{-k_o, -k_o}, {k_o, -k_o}, {-k_o, k_o}, {k_o, k_o}};
  for (const auto& o : offsets) {
    if (truth_at(b, cx + o[0], cy + o[1]) != c) return k_edge;
  }
  return c;
}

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

// Every tunable a case here sets goes back to its own default when the case leaves, by a failed
// REQUIRE as well as at its end. `far_sun` too: the shaded case's probe sets it to 0, and until
// R260's second mend it was not reset, so the probe's 0 leaked into the next tier's shots and the
// `--raster rt --shadows rt` tier was drawn with the far field's sun ray off.
struct RestoreReflect {
  ~RestoreReflect() {
    for (const char* name : {"renderer.reflect.surfaces", "renderer.reflect.shell_m",
                             "renderer.rt.cache", "renderer.reflect.far",
                             "renderer.reflect.far_sun"}) {
      if (tunables::Tunable* t = tunables::find(name)) t->reset();
    }
  }
};

// The instances' boxes, from the loaded scene: each mesh's bounds over its own vertices, scaled and
// placed. Every instance here is unrotated, and a rotated one is refused rather than boxed wrong.
bool boxes_from_scene(const SceneDesc& desc, const SceneData& data, const char* const* names,
                      Vector<Box>& out, std::string& error) {
  out.clear();
  const Vector<Vec3>& v = data.lod.mesh.vertices;
  for (u32 i = 0; i < static_cast<u32>(desc.instances.size()); ++i) {
    const SceneInstance& in = desc.instances[i];
    const Quat q = in.transform.rotation;
    if (q.x != 0.0f || q.y != 0.0f || q.z != 0.0f) {
      error = "instance " + std::to_string(i) + " is rotated";
      return false;
    }
    const geometry::ClusterMeshPart& part = data.parts[in.mesh];
    u32 end = static_cast<u32>(v.size());
    for (const geometry::ClusterMeshPart& other : data.parts) {
      if (other.first_vertex > part.first_vertex && other.first_vertex < end) {
        end = other.first_vertex;
      }
    }
    f64 lo[3] = {1e30, 1e30, 1e30};
    f64 hi[3] = {-1e30, -1e30, -1e30};
    for (u32 k = part.first_vertex; k < end; ++k) {
      const f64 p[3] = {static_cast<f64>(v[k].x), static_cast<f64>(v[k].y),
                        static_cast<f64>(v[k].z)};
      for (u32 a = 0; a < 3; ++a) {
        if (p[a] < lo[a]) lo[a] = p[a];
        if (p[a] > hi[a]) hi[a] = p[a];
      }
    }
    if (end <= part.first_vertex) {
      error = "instance " + std::to_string(i) + "'s mesh has no vertices";
      return false;
    }
    const f64 at[3] = {in.origin.x + static_cast<f64>(in.transform.position.x),
                       in.origin.y + static_cast<f64>(in.transform.position.y),
                       in.origin.z + static_cast<f64>(in.transform.position.z)};
    const f64 scale[3] = {static_cast<f64>(in.transform.scale.x),
                          static_cast<f64>(in.transform.scale.y),
                          static_cast<f64>(in.transform.scale.z)};
    Box b{};
    for (u32 a = 0; a < 3; ++a) {
      b.c[a] = at[a] + scale[a] * 0.5 * (lo[a] + hi[a]);
      b.s[a] = scale[a] * (hi[a] - lo[a]);
    }
    b.name = names != nullptr ? names[i] : "";
    out.push_back(b);
  }
  return true;
}

std::string fixture_file(const std::string& name) {
  return test::data_path(ENGINE_SOURCE_DIR "/content/test-scenes/glass-reach/" + name,
                         "content/test-scenes/glass-reach/" + name);
}

struct Rig {
  SceneDesc desc;
  SceneData data;
  ResolvedSettings resolved;
  GpuScene scene;
  SceneRenderer renderer;
  std::string error;
  bool traced = false;

  bool build(const gfx::Device& device, const std::string& path, const std::string& ddc,
             RenderSettings settings) {
    if (!read_scene_file(path, desc, error)) return false;
    desc.ddc = ddc;
    if (!load_scene(desc, data, error)) return false;
    resolve_settings(settings, device.features(), &data, resolved);
    if (check_availability(resolved, device.features()) != RenderAvailability::Ok) {
      error = "unavailable";
      return false;
    }
    traced = resolved.shadows;
    if (!scene.create(device, data, resolved, &error)) return false;
    SceneRenderer::Desc rd;
    rd.width = k_width;
    rd.height = k_height;
    return renderer.create(device, scene, resolved, rd, &error);
  }
  bool shoot(const Camera& camera, CapturedFrame& shot) {
    FrameDesc frame;
    frame.camera = camera;
    frame.sky_time_s = k_morning_s;
    CaptureChannels channels;
    channels.ids = true;
    // Two frames, so the counts the second reads back are the first's.
    if (!renderer.render_offscreen(frame, &error)) return false;
    return renderer.capture(frame, channels, shot, &error);
  }
};

// One heading's count, in the diagnostic (renderer.reflect.surfaces=3: a traced pixel green where
// its ray met a surface, red where it met nothing).
struct HeadingCount {
  u32 front = 0;        // interior pixels of the front, by the CPU and the ids alike
  u32 calibration = 0;  // interior pixels the CPU and the ids disagree on (the front or not)
  u32 should_meet = 0;  // of `front`, those whose mirror ray meets a box of the whole scene
  u32 met = 0;          // of `front`, those the diagnostic shows green
  u32 lost = 0;         // should meet, shown red: what the frame's structures did not hold
  u32 extra = 0;        // should miss, shown green
  u32 untraced = 0;     // neither colour: the pixel did not trace
  u32 lost_by_box[k_max_boxes] = {};
  u32 shown_by_box[k_max_boxes] = {};  // the box's pixels in the pane at this heading
  u32 casters = 0;
  Vector<i8> state;  // per pixel: -1 not counted, 0 red, 1 green, 2 untraced
  Vector<i8> truth;  // per pixel: the interior truth, or k_edge / k_not_front
};

HeadingCount count_heading(Rig& rig, f64 deg, std::string& error) {
  HeadingCount out;
  CapturedFrame shot;
  if (!rig.shoot(camera_at(deg), shot) || !rig.shoot(camera_at(deg), shot)) {
    error = rig.error;
    return out;
  }
  out.casters = rig.renderer.stats().shadow_casters;
  const Basis b = basis_at(deg);
  out.state.assign(u64{k_width} * k_height, static_cast<i8>(-1));
  out.truth.assign(u64{k_width} * k_height, static_cast<i8>(k_edge));
  for (u32 y = 0; y < k_height; ++y) {
    for (u32 x = 0; x < k_width; ++x) {
      const u32 p = y * k_width + x;
      const i32 truth = interior_truth(b, x, y);
      out.truth[p] = static_cast<i8>(truth);
      if (truth == k_edge) continue;
      const u32 instance = shot.ids[u64{p} * k_id_words];
      const bool gpu_front = instance == static_cast<u32>(k_front);
      const bool cpu_front = truth != k_not_front;
      if (gpu_front != cpu_front) {
        ++out.calibration;
        continue;
      }
      if (!cpu_front) continue;
      ++out.front;
      const u8* a = &shot.color[u64{p} * 4];
      const bool green = a[1] == 255 && a[0] < 200;
      const bool red = a[0] == 255 && a[1] < 200;
      out.state[p] = static_cast<i8>(green ? 1 : red ? 0 : 2);
      if (green) ++out.met;
      if (!green && !red) ++out.untraced;
      if (truth >= 0) {
        ++out.should_meet;
        ++out.shown_by_box[truth];
        if (red) {
          ++out.lost;
          ++out.lost_by_box[truth];
        }
      } else if (green) {
        ++out.extra;
      }
    }
  }
  return out;
}

// The pane's pixels whose shown state differs between two headings for the same direction from the
// eye: each counted pixel of `to` mapped to the pixel of `from` its direction falls in.
struct TurnCount {
  u32 compared = 0;
  u32 changed = 0;
  // Of `changed`, by the box the mirror ray should meet (k_max_boxes: the sky), and which way.
  u32 appeared_by_box[k_max_boxes + 1] = {};  // shown red at `from`, green at `to`
  u32 vanished_by_box[k_max_boxes + 1] = {};  // green at `from`, red at `to`
};
TurnCount count_turn(f64 from_deg, const HeadingCount& from, f64 to_deg, const HeadingCount& to) {
  TurnCount out;
  const Basis bf = basis_at(from_deg);
  const Basis bt = basis_at(to_deg);
  for (u32 y = 0; y < k_height; ++y) {
    for (u32 x = 0; x < k_width; ++x) {
      const u32 p = y * k_width + x;
      if (to.state[p] < 0 || to.state[p] == 2) continue;
      const V3 d = pixel_ray(bt, x + 0.5, y + 0.5);
      const f64 zc = dot(d, bf.f);
      if (zc <= 0.0) continue;
      const f64 px = (dot(d, bf.s) / (zc * bf.tx) + 1.0) * 0.5 * k_width;
      const f64 py = (1.0 - dot(d, bf.u) / (zc * bf.ty)) * 0.5 * k_height;
      if (px < 0.0 || py < 0.0 || px >= k_width || py >= k_height) continue;
      const u32 q = static_cast<u32>(py) * k_width + static_cast<u32>(px);
      if (from.state[q] < 0 || from.state[q] == 2 || from.truth[q] != to.truth[p]) continue;
      ++out.compared;
      if (from.state[q] != to.state[p]) {
        ++out.changed;
        const i32 box = to.truth[p] >= 0 ? to.truth[p] : k_max_boxes;
        if (to.state[p] == 1) {
          ++out.appeared_by_box[box];
        } else {
          ++out.vanished_by_box[box];
        }
      }
    }
  }
  return out;
}

struct TierCount {
  std::string name;
  std::string error;  // why the tier did not build: "unavailable" on a device without it
  bool ran = false;
  HeadingCount headings[k_heading_count];
  TurnCount turns[k_heading_count - 1];
};

struct Measurement {
  bool done = false;
  std::string skipped;
  Vector<TierCount> tiers;
  u32 far_meshes = 0;  // with the far field (R260): what the last tier's load built
  u32 far_instances = 0;
};

// Both cases read one measurement: the second asserts what the first reports. With `far`, the
// same with `renderer.reflect.far` on from the load (R260), at today's shell.
void measure_into(Measurement& m, bool far) {
  m.done = true;
  Gpu gpu;
  if (!gpu.ok) {
    m.skipped = gpu.why;
    return;
  }
  const RestoreReflect restore;
  if (far && !tunables::apply_overrides("renderer.reflect.far=1")) {
    m.skipped = "no renderer.reflect.far tunable";
    return;
  }
  const test::TempDir tmp("renderer_reflect_reach");
  if (!tmp.ok()) {
    m.skipped = "no scratch directory";
    return;
  }
  for (u32 t = 0; t < 2; ++t) {
    TierCount tier;
    RenderSettings settings;
    if (t == 1) {
      settings.raster = RasterMode::RayTrace;
      settings.shadows = ShadowMode::RayTraced;
    }
    tier.name = t == 0 ? "default raster" : "--raster rt --shadows rt";
    Rig rig;
    if (!rig.build(gpu.device, fixture_file("scene.json"), tmp.file("ddc"), settings)) {
      tier.error = rig.error;
      m.tiers.push_back(tier);
      continue;
    }
    if (!rig.traced) {
      m.tiers.push_back(tier);
      continue;
    }
    if (far && !rig.scene.reflect_far().built()) {
      m.skipped = "this device builds no far field (no cluster structures)";
      return;
    }
    if (rig.desc.instances.size() != static_cast<u64>(k_fixture_count)) {
      m.skipped = "the scene file's instances are not the case's boxes";
      return;
    }
    if (!boxes_from_scene(rig.desc, rig.data, k_fixture_names, g_boxes, m.skipped)) return;
    (void)tunables::apply_overrides("renderer.reflect.surfaces=3");
    tier.ran = true;
    for (u32 h = 0; h < k_heading_count; ++h) {
      std::string error;
      tier.headings[h] = count_heading(rig, k_headings_deg[h], error);
      if (!error.empty()) {
        m.skipped = error;
        return;
      }
    }
    for (u32 h = 0; h + 1 < k_heading_count; ++h) {
      tier.turns[h] = count_turn(k_headings_deg[h], tier.headings[h], k_headings_deg[h + 1],
                                 tier.headings[h + 1]);
    }
    m.far_meshes = rig.scene.reflect_far().meshes;
    m.far_instances = rig.scene.reflect_far().instances;
    m.tiers.push_back(tier);
  }
}

const Measurement& measure() {
  static Measurement m;
  if (!m.done) measure_into(m, false);
  return m;
}

const Measurement& measure_far() {
  static Measurement m;
  if (!m.done) measure_into(m, true);
  return m;
}

}  // namespace

TEST_CASE(
    "reflect reach: the glass front's mirror rays against the whole scene, heading by heading") {
  const Measurement& m = measure();
  if (!m.skipped.empty()) {
    MESSAGE("skipped: " << m.skipped);
    return;
  }
  for (const TierCount& tier : m.tiers) {
    CAPTURE(tier.name);
    // A tier the device cannot run says so; any other failure to build is the case's.
    CHECK_MESSAGE((tier.error.empty() || tier.error == "unavailable"), tier.error);
    if (!tier.ran) {
      MESSAGE(tier.name << ": this device does not trace a reflection");
      continue;
    }
    for (u32 h = 0; h < k_heading_count; ++h) {
      const HeadingCount& c = tier.headings[h];
      std::string boxes;
      for (i32 i = 0; i < box_count(); ++i) {
        if (c.shown_by_box[i] == 0) continue;
        boxes += std::string("; ") + g_boxes[i].name + " " + std::to_string(c.lost_by_box[i]) +
                 " lost of " + std::to_string(c.shown_by_box[i]);
      }
      MESSAGE(tier.name << " heading " << k_headings_deg[h] << ": front " << c.front
                        << ", should meet " << c.should_meet << ", met " << c.met << ", lost "
                        << c.lost << ", extra " << c.extra << ", untraced " << c.untraced
                        << ", calibration " << c.calibration << ", casters " << c.casters << boxes);
      // The case's own geometry is the scene's: the CPU's front is the ids' front.
      CHECK(c.calibration * 1000 <= c.front);
      CHECK(c.front > 10000);
      // Every front pixel traces (glass's share is over the floor at every angle).
      CHECK(c.untraced == 0);
      // Nothing is met where the whole scene has nothing.
      CHECK(c.extra == 0);
      // What the structures hold today (renderer.md, "Reflections on smooth surfaces"): the shell
      // holds the tower 20 m behind, and the frame's cut the tower beside once it is in view (its
      // sphere touches the frustum from about 38 degrees; 45 is the first heading past it).
      CHECK(c.lost_by_box[k_shell_tower] == 0);
      if (k_headings_deg[h] >= 45.0) CHECK(c.lost_by_box[k_beside] == 0);
      // And the towers past the shell outside every view are not: the defect, counted.
      CHECK(c.lost <= c.should_meet);
    }
    for (u32 h = 0; h + 1 < k_heading_count; ++h) {
      const TurnCount& t = tier.turns[h];
      std::string boxes;
      for (i32 i = 0; i <= k_max_boxes; ++i) {
        if (t.appeared_by_box[i] == 0 && t.vanished_by_box[i] == 0) continue;
        boxes += std::string("; ") + (i < box_count() ? g_boxes[i].name : "the sky") +
                 " appeared " + std::to_string(t.appeared_by_box[i]) + ", vanished " +
                 std::to_string(t.vanished_by_box[i]);
      }
      MESSAGE(tier.name << " turn " << k_headings_deg[h] << " -> " << k_headings_deg[h + 1]
                        << ": compared " << t.compared << ", changed " << t.changed << boxes);
    }
  }
}

// **The row's open promise** (R257): what a fixed pane shows of a fixed scene from a fixed eye is
// what a structure of the whole scene shows, whatever the camera looks at. Live and expected to
// fail until the design lands; `may_fail` rather than `should_fail` because a device that does not
// trace has nothing to assert and passes. R260's far field keeps it, off by default, in a case of
// its own: `reflect reach: with the far field a reflection does not depend on where the camera
// looks`, below.
TEST_CASE("reflect reach: a reflection does not depend on where the camera looks" *
          doctest::may_fail()) {
  const Measurement& m = measure();
  if (!m.skipped.empty()) return;
  for (const TierCount& tier : m.tiers) {
    if (!tier.ran) continue;
    CAPTURE(tier.name);
    for (u32 h = 0; h < k_heading_count; ++h) {
      CAPTURE(k_headings_deg[h]);
      CHECK(tier.headings[h].lost == 0);
    }
    for (u32 h = 0; h + 1 < k_heading_count; ++h) {
      CAPTURE(k_headings_deg[h]);
      CHECK(tier.turns[h].changed == 0);
    }
  }
}

// **The promise kept by the far field** (R260; reflection-reach.md, "The far field"): the same
// fixture, headings and counts with `renderer.reflect.far` on from the load and today's 32 m
// shell. Past the shell a pane's ray meets the far field's copy of every tower, so nothing is
// lost at any heading and nothing changes with the turn; and nothing is met where the whole scene
// has nothing, so the far field adds no surface that is not there.
TEST_CASE("reflect reach: with the far field a reflection does not depend on where the camera "
          "looks") {
  const Measurement& m = measure_far();
  if (!m.skipped.empty()) {
    MESSAGE("skipped: " << m.skipped);
    return;
  }
  for (const TierCount& tier : m.tiers) {
    if (!tier.ran) continue;
    CAPTURE(tier.name);
    MESSAGE(tier.name << ", the far field: " << m.far_meshes << " meshes, " << m.far_instances
                      << " instances");
    CHECK(m.far_meshes > 0);
    CHECK(m.far_instances == static_cast<u32>(k_fixture_count));
    for (u32 h = 0; h < k_heading_count; ++h) {
      CAPTURE(k_headings_deg[h]);
      const HeadingCount& c = tier.headings[h];
      MESSAGE(tier.name << " heading " << k_headings_deg[h] << ", the far field: should meet "
                        << c.should_meet << ", lost " << c.lost << ", extra " << c.extra
                        << ", untraced " << c.untraced << ", casters " << c.casters);
      CHECK(c.lost == 0);
      CHECK(c.extra == 0);
      CHECK(c.untraced == 0);
    }
    for (u32 h = 0; h + 1 < k_heading_count; ++h) {
      CAPTURE(k_headings_deg[h]);
      CHECK(tier.turns[h].changed == 0);
    }
  }
}

namespace {

// **What a far hit shows** (R260's mend): the counts above read the diagnostic, which says only
// that a ray met something. Here the pane is drawn shaded, two ways that must agree: (a) today's
// 32 m shell with the far field on, so every tower past it is a far hit (its decode, material,
// cluster, UVs and sun ray), and (b) a 256 m shell that holds the whole fixture with the far field
// off, so every tower is the frame's own hit (R257's shell that loses 0). At the far field's
// 0.1 m cut a box tower's cut is its finest level, so the two must give the same colour.
struct PaneShots {
  std::string error;
  bool ran = false;
  bool no_far = false;  // the device traces but built no far field
  CapturedFrame shots[k_heading_count];
};
void shoot_panes(const gfx::Device& device, const std::string& ddc, RenderSettings settings,
                 bool far, u32 shell_m, PaneShots& out, const char* extra = nullptr) {
  const RestoreReflect restore;
  if ((extra != nullptr && !tunables::apply_overrides(extra)) ||
      !tunables::apply_overrides(far ? "renderer.reflect.far=1" : "renderer.reflect.far=0") ||
      !tunables::apply_overrides("renderer.reflect.shell_m=" + std::to_string(shell_m))) {
    out.error = "no renderer.reflect tunables";
    return;
  }
  Rig rig;
  if (!rig.build(device, fixture_file("scene.json"), ddc, settings)) {
    out.error = rig.error;
    return;
  }
  if (!rig.traced) return;
  if (far && !rig.scene.reflect_far().built()) {
    out.no_far = true;
    return;
  }
  if (!boxes_from_scene(rig.desc, rig.data, k_fixture_names, g_boxes, out.error)) return;
  for (u32 h = 0; h < k_heading_count; ++h) {
    if (!rig.shoot(camera_at(k_headings_deg[h]), out.shots[h]) ||
        !rig.shoot(camera_at(k_headings_deg[h]), out.shots[h])) {
      out.error = rig.error;
      return;
    }
  }
  out.ran = true;
}

}  // namespace

TEST_CASE("reflect reach: a far hit is shaded as the frame's own hit on the same tower") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const test::TempDir tmp("renderer_reflect_reach_far_shade");
  REQUIRE(tmp.ok());
  for (u32 t = 0; t < 2; ++t) {
    RenderSettings settings;
    if (t == 1) {
      settings.raster = RasterMode::RayTrace;
      settings.shadows = ShadowMode::RayTraced;
    }
    const std::string tier = t == 0 ? "default raster" : "--raster rt --shadows rt";
    CAPTURE(tier);
    PaneShots far_on;
    PaneShots whole;
    shoot_panes(gpu.device, tmp.file("ddc"), settings, true, 32, far_on);
    if (far_on.error == "unavailable" || (!far_on.ran && far_on.error.empty())) {
      MESSAGE(tier << std::string(far_on.no_far ? ": this device builds no far field"
                                                : ": this device does not trace a reflection"));
      continue;
    }
    REQUIRE_MESSAGE(far_on.error.empty(), far_on.error);
    shoot_panes(gpu.device, tmp.file("ddc"), settings, false, 256, whole);
    REQUIRE_MESSAGE(whole.error.empty(), whole.error);
    REQUIRE(whole.ran);
    // The far hits' sun ray, seen: the same as `far_on` with `renderer.reflect.far_sun=0`, so a
    // pane pixel that changes is one whose far hit the far field shadows.
    PaneShots unsunned;
    shoot_panes(gpu.device, tmp.file("ddc"), settings, true, 32, unsunned,
                "renderer.reflect.far_sun=0");
    REQUIRE_MESSAGE(unsunned.error.empty(), unsunned.error);
    for (u32 h = 0; h < k_heading_count; ++h) {
      CAPTURE(k_headings_deg[h]);
      const Basis b = basis_at(k_headings_deg[h]);
      const CapturedFrame& a = far_on.shots[h];
      const CapturedFrame& w = whole.shots[h];
      u32 compared = 0;
      u32 outside = 0;
      u32 largest = 0;
      u32 by_box[k_max_boxes + 1] = {};
      u32 largest_by_box[k_max_boxes + 1] = {};
      std::string samples;
      u32 far_shadowed = 0;  // pane pixels the far sun ray changed
      u32 brighter = 0;      // of `outside`, brighter with the far field
      u32 darker = 0;
      for (u32 y = 0; y < k_height; ++y) {
        for (u32 x = 0; x < k_width; ++x) {
          const u32 p = y * k_width + x;
          const i32 truth = interior_truth(b, x, y);
          if (truth == k_edge || truth == k_not_front) continue;
          if (a.ids[u64{p} * k_id_words] != static_cast<u32>(k_front) ||
              w.ids[u64{p} * k_id_words] != static_cast<u32>(k_front)) {
            continue;
          }
          ++compared;
          u32 d = 0;
          for (u32 c = 0; c < 3; ++c) {
            const i32 da = static_cast<i32>(a.color[u64{p} * 4 + c]) -
                           static_cast<i32>(w.color[u64{p} * 4 + c]);
            const u32 ad = static_cast<u32>(da < 0 ? -da : da);
            if (ad > d) d = ad;
          }
          if (d > largest) largest = d;
          if (unsunned.ran) {
            for (u32 c = 0; c < 3; ++c) {
              const u8 sa = a.color[u64{p} * 4 + c];
              const u8 su = unsunned.shots[h].color[u64{p} * 4 + c];
              if ((sa > su ? sa - su : su - sa) > 2) {
                ++far_shadowed;
                break;
              }
            }
          }
          if (d > 2 && a.color[u64{p} * 4 + 1] > w.color[u64{p} * 4 + 1]) ++brighter;
          if (d > 2 && a.color[u64{p} * 4 + 1] <= w.color[u64{p} * 4 + 1]) ++darker;
          const i32 box = truth >= 0 ? truth : k_max_boxes;
          if (d > largest_by_box[box]) largest_by_box[box] = d;
          if (d > 2) {
            ++outside;
            ++by_box[box];
            if (samples.size() < 600) {
              // Where the mirror ray meets what it shows: its length and the point's distance
              // from the eye (the hand-off is the shell's ball about the eye).
              const V3 eye{k_eye[0], k_eye[1], k_eye[2]};
              const V3 dir = pixel_ray(b, x + 0.5, y + 0.5);
              f64 t_front = 0.0;
              (void)nearest_box(eye, dir, -1, &t_front);
              const V3 at = eye + dir * t_front;
              const V3 r{-dir.x, dir.y, dir.z};
              f64 s = 0.0;
              (void)nearest_box(at + r * 1e-6, r, k_front, &s);
              const V3 q = at + r * s;
              const V3 e{q.x - eye.x, q.y - eye.y, q.z - eye.z};
              samples += " [" + std::to_string(x) + "," + std::to_string(y) + " ray " +
                         std::to_string(static_cast<i32>(s)) + " m, from eye " +
                         std::to_string(static_cast<i32>(std::sqrt(dot(e, e)))) + " m, at (" +
                         std::to_string(static_cast<i32>(q.x)) + "," +
                         std::to_string(static_cast<i32>(q.z)) + "), far " +
                         std::to_string(a.color[u64{p} * 4]) + "/" +
                         std::to_string(a.color[u64{p} * 4 + 1]) + "/" +
                         std::to_string(a.color[u64{p} * 4 + 2]) + " whole " +
                         std::to_string(w.color[u64{p} * 4]) + "/" +
                         std::to_string(w.color[u64{p} * 4 + 1]) + "/" +
                         std::to_string(w.color[u64{p} * 4 + 2]) + "]";
            }
          }
        }
      }
      if (!samples.empty()) MESSAGE("outside, the first: " << samples);
      std::string boxes;
      for (i32 i = 0; i <= k_max_boxes; ++i) {
        if (largest_by_box[i] == 0) continue;
        boxes += std::string("; ") + (i < box_count() ? g_boxes[i].name : "the sky") + " " +
                 std::to_string(by_box[i]) + " outside, largest " +
                 std::to_string(largest_by_box[i]);
      }
      MESSAGE(tier << " heading " << k_headings_deg[h] << ": pane pixels " << compared
                   << ", outside 2 of 255 " << outside << " (brighter " << brighter << ", darker "
                   << darker << "), largest difference " << largest << boxes
                   << "; pixels the far sun ray shadows " << far_shadowed);
      CHECK(compared > 10000);
      CHECK(outside == 0);
    }
  }
}

namespace {

// A mesh as text glTF beside its .bin: positions, normals, UVs and indices, one material at the
// roughness given, the accessor bounds from the positions.
bool write_mesh_gltf(const test::TempDir& tmp, const std::string& stem, const Vector<f32>& pos,
                     const Vector<f32>& nrm, const Vector<f32>& uv, const Vector<u32>& idx,
                     const char* roughness) {
  f32 lo[3] = {1e30f, 1e30f, 1e30f};
  f32 hi[3] = {-1e30f, -1e30f, -1e30f};
  for (u32 i = 0; i + 2 < static_cast<u32>(pos.size()); i += 3) {
    for (u32 a = 0; a < 3; ++a) {
      if (pos[i + a] < lo[a]) lo[a] = pos[i + a];
      if (pos[i + a] > hi[a]) hi[a] = pos[i + a];
    }
  }
  const u64 pos_bytes = pos.size() * 4;
  const u64 nrm_bytes = nrm.size() * 4;
  const u64 uv_bytes = uv.size() * 4;
  const u64 idx_bytes = idx.size() * 4;
  {
    std::ofstream bin(tmp.file(stem + ".bin"), std::ios::binary);
    bin.write(reinterpret_cast<const char*>(pos.data()), static_cast<std::streamsize>(pos_bytes));
    bin.write(reinterpret_cast<const char*>(nrm.data()), static_cast<std::streamsize>(nrm_bytes));
    bin.write(reinterpret_cast<const char*>(uv.data()), static_cast<std::streamsize>(uv_bytes));
    bin.write(reinterpret_cast<const char*>(idx.data()), static_cast<std::streamsize>(idx_bytes));
    if (!bin) return false;
  }
  const u32 verts = static_cast<u32>(pos.size() / 3);
  std::string g =
      "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],\"meshes\":[{\"primitives\":[{\"attributes\":"
      "{\"POSITION\":0,\"NORMAL\":1,\"TEXCOORD_0\":2},\"indices\":3,\"material\":0}]}],"
      "\"materials\":[{\"name\":\"curtain-wall glass\",\"pbrMetallicRoughness\":"
      "{\"baseColorFactor\":[0.04,0.05,0.06,1],\"metallicFactor\":0,"
      "\"roughnessFactor\":" +
      std::string(roughness) + "}}],";
  g += "\"buffers\":[{\"uri\":\"" + stem +
       ".bin\",\"byteLength\":" + std::to_string(pos_bytes + nrm_bytes + uv_bytes + idx_bytes) +
       "}],";
  g += "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":" +
       std::to_string(pos_bytes) + "},{\"buffer\":0,\"byteOffset\":" + std::to_string(pos_bytes) +
       ",\"byteLength\":" + std::to_string(nrm_bytes) +
       "},{\"buffer\":0,\"byteOffset\":" + std::to_string(pos_bytes + nrm_bytes) +
       ",\"byteLength\":" + std::to_string(uv_bytes) +
       "},{\"buffer\":0,\"byteOffset\":" + std::to_string(pos_bytes + nrm_bytes + uv_bytes) +
       ",\"byteLength\":" + std::to_string(idx_bytes) + "}],";
  g +=
      "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":" + std::to_string(verts) +
      ",\"type\":\"VEC3\",\"min\":[" + std::to_string(lo[0]) + "," + std::to_string(lo[1]) + "," +
      std::to_string(lo[2]) + "],\"max\":[" + std::to_string(hi[0]) + "," + std::to_string(hi[1]) +
      "," + std::to_string(hi[2]) +
      "]},"
      "{\"bufferView\":1,\"componentType\":5126,\"count\":" +
      std::to_string(verts) +
      ",\"type\":\"VEC3\"},{\"bufferView\":2,\"componentType\":5126,\"count\":" +
      std::to_string(verts) +
      ",\"type\":\"VEC2\"},{\"bufferView\":3,\"componentType\":5125,"
      "\"count\":" +
      std::to_string(idx.size()) + ",\"type\":\"SCALAR\"}]}";
  std::ofstream out(tmp.file(stem + ".gltf"), std::ios::binary);
  out << g;
  return static_cast<bool>(out);
}

// A curtain-wall tower authored in metres: a box of 16 x 16 quads a face (3,072 triangles, its own
// cluster DAG), glass at the roughness given (0.06, or 0.8 for a city with no smooth surface), its
// base at y = 0.
bool write_tower(const test::TempDir& tmp, const std::string& stem, f32 sx, f32 sy, f32 sz,
                 const char* roughness) {
  constexpr u32 n = 16;
  const f32 size[3] = {sx, sy, sz};
  Vector<f32> pos;
  Vector<f32> nrm;
  Vector<f32> uv;
  Vector<u32> idx;
  for (u32 face = 0; face < 6; ++face) {
    const u32 axis = face / 2;
    const f32 sign = (face % 2) == 0 ? 1.0f : -1.0f;
    const u32 a1 = (axis + 1) % 3;
    const u32 a2 = (axis + 2) % 3;
    const u32 base = static_cast<u32>(pos.size() / 3);
    for (u32 j = 0; j <= n; ++j) {
      for (u32 i = 0; i <= n; ++i) {
        f32 v[3];
        v[axis] = 0.5f * sign;
        v[a1] = static_cast<f32>(i) / n - 0.5f;
        v[a2] = static_cast<f32>(j) / n - 0.5f;
        f32 nn[3] = {0, 0, 0};
        nn[axis] = sign;
        for (u32 k = 0; k < 3; ++k)
          pos.push_back(v[k] * size[k] + (k == 1 ? 0.5f * sy : 0.0f));
        for (u32 k = 0; k < 3; ++k)
          nrm.push_back(nn[k]);
        uv.push_back(static_cast<f32>(i) / n);
        uv.push_back(static_cast<f32>(j) / n);
      }
    }
    for (u32 j = 0; j < n; ++j) {
      for (u32 i = 0; i < n; ++i) {
        const u32 q0 = base + j * (n + 1) + i;
        const u32 q1 = q0 + 1;
        const u32 q2 = q0 + (n + 1);
        const u32 q3 = q2 + 1;
        // Counter-clockwise seen from outside: a1 x a2 is +axis, so the positive face winds
        // (q0, q1, q3) and the negative one the other way.
        const u32 tri[2][6] = {{q0, q1, q3, q0, q3, q2}, {q0, q3, q1, q0, q2, q3}};
        for (const u32 v : tri[sign > 0.0f ? 0 : 1])
          idx.push_back(v);
      }
    }
  }
  return write_mesh_gltf(tmp, stem, pos, nrm, uv, idx, roughness);
}

// A city of such towers on a grid of streets: 12 m square, five heights from 20 to 80 m chosen by
// a hash of the place, each placed unscaled.
constexpr u32 k_city_heights = 5;
bool write_city(const test::TempDir& tmp, u32 side, f64 spacing, const char* roughness,
                std::string& scene_path) {
  for (u32 k = 0; k < k_city_heights; ++k) {
    if (!write_tower(tmp, "tower-" + std::to_string(k), 12.0f, 20.0f + 15.0f * k, 12.0f,
                     roughness)) {
      return false;
    }
  }
  std::string pavement = fixture_file("pavement.gltf");
  for (char& ch : pavement) {
    if (ch == '\\') ch = '/';
  }
  std::string s =
      "{\"format\":\"engine.scene.v1\",\"name\":\"reflect-reach city\",\"sky\":"
      "{\"latitude_deg\":43.65,\"day_of_year\":140,\"turbidity\":2.5},\"meshes\":[";
  for (u32 k = 0; k < k_city_heights; ++k) {
    s += "{\"name\":\"tower " + std::to_string(k) + "\",\"path\":\"tower-" + std::to_string(k) +
         ".gltf\"},";
  }
  s += "{\"name\":\"pavement\",\"path\":\"" + pavement + "\"}],\"instances\":[";
  const f64 extent = side * spacing;
  s += "{\"mesh\":" + std::to_string(k_city_heights) + ",\"translation\":[0,-0.1,0],\"scale\":[" +
       std::to_string(extent + 40) + ",0.2," + std::to_string(extent + 40) + "]}";
  for (u32 j = 0; j < side; ++j) {
    for (u32 i = 0; i < side; ++i) {
      u32 hsh = (i * 73856093u) ^ (j * 19349663u);
      hsh ^= hsh >> 13;
      hsh *= 0x5bd1e995u;
      hsh ^= hsh >> 15;
      const f64 x = (i + 0.5) * spacing - 0.5 * extent;
      const f64 z = (j + 0.5) * spacing - 0.5 * extent;
      s += ",{\"mesh\":" + std::to_string(hsh % k_city_heights) + ",\"translation\":[" +
           std::to_string(x) + ",0," + std::to_string(z) + "]}";
    }
  }
  s += "]}";
  scene_path = tmp.file("city.json");
  std::ofstream out(scene_path, std::ios::binary);
  out << s;
  return static_cast<bool>(out);
}

}  // namespace

TEST_CASE("reflect reach: the eye's shell by its radius, on the fixture and on a city") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const RestoreReflect restore;
  const test::TempDir tmp("renderer_reflect_reach_shell");
  REQUIRE(tmp.ok());
  RenderSettings settings;
  settings.raster = RasterMode::RayTrace;
  settings.shadows = ShadowMode::RayTraced;
  const char* radii[] = {"0", "32", "64", "128", "256", "512", "1024"};

  // The fixture at 30 degrees: what each radius brings into the pane.
  {
    Rig rig;
    if (!rig.build(gpu.device, fixture_file("scene.json"), tmp.file("ddc"), settings)) {
      REQUIRE_MESSAGE(rig.error == "unavailable", rig.error);
      MESSAGE("skipped: this device does not trace");
      return;
    }
    if (!rig.traced) {
      MESSAGE("skipped: this device does not trace a reflection");
      return;
    }
    REQUIRE(rig.desc.instances.size() == static_cast<u64>(k_fixture_count));
    std::string box_error;
    REQUIRE_MESSAGE(boxes_from_scene(rig.desc, rig.data, k_fixture_names, g_boxes, box_error),
                    box_error);
    REQUIRE(tunables::apply_overrides("renderer.reflect.surfaces=3"));
    u32 last_lost = ~0u;
    for (const char* r : radii) {
      REQUIRE(tunables::apply_overrides(std::string("renderer.reflect.shell_m=") + r));
      std::string error;
      const HeadingCount c = count_heading(rig, 30.0, error);
      REQUIRE_MESSAGE(error.empty(), error);
      const RtStats& rt = rig.renderer.stats().rt;
      MESSAGE("fixture, shell " << std::string(r) << " m: lost " << c.lost << " of "
                                << c.should_meet << ", casters " << c.casters << ", built "
                                << rt.built << ", references " << rt.references << ", chain bytes "
                                << rt.bytes);
      // A larger shell holds at least what a smaller one did.
      CHECK(c.lost <= last_lost);
      last_lost = c.lost;
    }
    // A shell that reaches every tower, at every heading: what the larger shell does to the count.
    REQUIRE(tunables::apply_overrides("renderer.reflect.shell_m=256"));
    HeadingCount at[k_heading_count];
    for (u32 h = 0; h < k_heading_count; ++h) {
      std::string error;
      at[h] = count_heading(rig, k_headings_deg[h], error);
      REQUIRE_MESSAGE(error.empty(), error);
      MESSAGE("fixture, shell 256 m, heading " << k_headings_deg[h] << ": lost " << at[h].lost
                                               << " of " << at[h].should_meet << ", casters "
                                               << at[h].casters);
      CHECK(at[h].lost == 0);
    }
    for (u32 h = 0; h + 1 < k_heading_count; ++h) {
      const TurnCount turn = count_turn(k_headings_deg[h], at[h], k_headings_deg[h + 1], at[h + 1]);
      MESSAGE("fixture, shell 256 m, turn " << k_headings_deg[h] << " -> " << k_headings_deg[h + 1]
                                            << ": changed " << turn.changed << " of "
                                            << turn.compared);
      CHECK(turn.changed == 0);
    }
  }
  // The city: 45 x 45 towers 24 m apart, the eye at a crossing near the middle.
  // Three cities: glass under the resident cluster cache (the default: a rigid instance of the
  // scene's own mesh references its clusters, built once), the same glass with the cache off (what
  // a city of unique meshes pays, every structure built every frame), and the same towers rough,
  // which has no smooth surface and so no shell at any radius.
  struct City {
    const char* name;
    const char* roughness;
    const char* cache;
  };
  const City cities[] = {{"glass, cache on", "0.06", "renderer.rt.cache=true"},
                         {"glass, cache off", "0.06", "renderer.rt.cache=false"},
                         {"rough, cache on", "0.8", "renderer.rt.cache=true"}};
  for (const City& c : cities) {
    CAPTURE(std::string(c.name));
    const test::TempDir dir("renderer_reflect_reach_city");
    REQUIRE(dir.ok());
    std::string city;
    REQUIRE(write_city(dir, 45, 24.0, c.roughness, city));
    REQUIRE(tunables::apply_overrides(c.cache));
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, city, dir.file("ddc"), settings), rig.error);
    REQUIRE(tunables::apply_overrides("renderer.reflect.surfaces=1"));
    Camera camera;
    camera.position = WorldPos(0.0, 1.7, 0.0);
    camera.target = WorldPos(10.0, 3.0, 2.0);
    camera.fov_y = static_cast<f32>(k_fov_y);
    MESSAGE("city (" << std::string(c.name) << "): " << rig.data.instances.size() << " instances, "
                     << rig.scene.rt_union_clusters() << " clusters in every pair, reflective "
                     << rig.scene.has_reflective_materials());
    if (&c == &cities[0]) {
      // On the CPU, for the page's table: the towers whose bounding sphere (the box's, centred, of
      // radius half its diagonal) comes within each radius of the eye, and Unreal's size rule — a
      // tower kept when its sphere's angular radius from the eye, asin(r / d), passes the angle —
      // with the farthest tower each angle keeps.
      Vector<Box> towers;
      std::string box_error;
      REQUIRE_MESSAGE(boxes_from_scene(rig.desc, rig.data, nullptr, towers, box_error), box_error);
      const f64 eye[3] = {0.0, 1.7, 0.0};
      std::string reach;
      for (const char* r : radii) {
        const f64 radius = std::stod(r);
        u32 within = 0;
        for (u32 i = 1; i < static_cast<u32>(towers.size()); ++i) {
          const Box& b = towers[i];
          const f64 dx = b.c[0] - eye[0], dy = b.c[1] - eye[1], dz = b.c[2] - eye[2];
          const f64 d = std::sqrt(dx * dx + dy * dy + dz * dz);
          const f64 rs = 0.5 * std::sqrt(b.s[0] * b.s[0] + b.s[1] * b.s[1] + b.s[2] * b.s[2]);
          if (d - rs <= radius) ++within;
        }
        reach += std::string("; ") + r + " m " + std::to_string(within);
      }
      std::string angles;
      for (const f64 deg : {2.0, 3.0, 5.0, 10.0}) {
        const f64 s = std::sin(deg * 3.14159265358979323846 / 180.0);
        u32 kept = 0;
        f64 farthest = 0.0;
        for (u32 i = 1; i < static_cast<u32>(towers.size()); ++i) {
          const Box& b = towers[i];
          const f64 dx = b.c[0] - eye[0], dy = b.c[1] - eye[1], dz = b.c[2] - eye[2];
          const f64 d = std::sqrt(dx * dx + dy * dy + dz * dz);
          const f64 rs = 0.5 * std::sqrt(b.s[0] * b.s[0] + b.s[1] * b.s[1] + b.s[2] * b.s[2]);
          if (rs >= d * s || d <= rs) {
            ++kept;
            if (d > farthest) farthest = d;
          }
        }
        angles += "; " + std::to_string(static_cast<i32>(deg)) + " deg " + std::to_string(kept) +
                  " (farthest " + std::to_string(static_cast<i32>(farthest + 0.5)) + " m)";
      }
      MESSAGE("city towers on the CPU (" << towers.size() - 1 << "): whose sphere a radius reaches"
                                         << reach << "; kept by the size rule" << angles);
    }
    u32 first_casters = 0;
    u32 last_casters = 0;
    for (const char* r : radii) {
      REQUIRE(tunables::apply_overrides(std::string("renderer.reflect.shell_m=") + r));
      CapturedFrame shot;
      REQUIRE_MESSAGE(rig.shoot(camera, shot), rig.error);
      REQUIRE_MESSAGE(rig.shoot(camera, shot), rig.error);
      const Stats& st = rig.renderer.stats();
      MESSAGE("city (" << std::string(c.name) << "), shell " << std::string(r) << " m: casters "
                       << st.shadow_casters << ", visible " << st.visible_pairs() << ", built "
                       << st.rt.built << ", wanted " << st.rt.wanted << ", references "
                       << st.rt.references << ", cache occupied " << st.rt.cache_occupied
                       << ", blas built " << st.rt.blas_built << ", chain bytes " << st.rt.bytes
                       << ", capacity " << st.rt.capacity << ", dropped instances "
                       << st.rt.dropped_instances << ", rays " << st.surface_reflect_rays);
      CHECK(st.shadow_casters >= last_casters);
      if (r == radii[0]) first_casters = st.shadow_casters;
      last_casters = st.shadow_casters;
    }
    // A scene with no smooth surface carries no shell: its casters do not follow the radius.
    if (std::string(c.roughness) == "0.8") {
      CHECK(!rig.scene.has_reflective_materials());
      CHECK(last_casters == first_casters);
    }
  }
}

namespace {

// **A tower of many clusters across the frustum's edge** (the second leg's count): a slab 90 m
// long, 40 m tall and 8 m deep with fins on its long faces (`write_slab`, its own cluster DAG),
// placed unscaled along the street behind the eye with its long face to the glass, so that on one
// heading part of it is in the view and the rest is not. A rule that turns a far copy on or off per
// instance sees an instance the frame built something for; a cluster of it that the frame did not
// build is still missing. The case counts the pane's pixels whose mirror ray meets the slab where
// the eye cannot see it (its hit point outside the view) and loses it.
constexpr const char* k_slab_names[] = {"plaza", "glass front", "slab"};
constexpr i32 k_slab = 2;
constexpr f64 k_slab_headings_deg[] = {30, 45, 60, 75};
constexpr u32 k_slab_heading_count = sizeof(k_slab_headings_deg) / sizeof(f64);
constexpr f64 k_near_field_m = 32.0;  // the eye's shell today, as a split by distance would use it

std::string fixture_url(const char* name) {
  std::string p = fixture_file(name);
  for (char& ch : p) {
    if (ch == '\\') ch = '/';
  }
  return p;
}

// One quad, wound counter-clockwise seen from the side `out` points to.
void push_quad(Vector<f32>& pos, Vector<f32>& nrm, Vector<f32>& uv, Vector<u32>& idx,
               const f32 (&p)[4][3], const f32 (&out)[3]) {
  const u32 base = static_cast<u32>(pos.size() / 3);
  const f32 e1[3] = {p[1][0] - p[0][0], p[1][1] - p[0][1], p[1][2] - p[0][2]};
  const f32 e2[3] = {p[2][0] - p[0][0], p[2][1] - p[0][1], p[2][2] - p[0][2]};
  const f32 n[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2],
                    e1[0] * e2[1] - e1[1] * e2[0]};
  const bool flip = n[0] * out[0] + n[1] * out[1] + n[2] * out[2] < 0.0f;
  const f32 corner_uv[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
  for (u32 k = 0; k < 4; ++k) {
    for (u32 a = 0; a < 3; ++a) {
      pos.push_back(p[k][a]);
      nrm.push_back(out[a]);
    }
    uv.push_back(corner_uv[k][0]);
    uv.push_back(corner_uv[k][1]);
  }
  const u32 order[2][6] = {{0, 1, 2, 0, 2, 3}, {0, 2, 1, 0, 3, 2}};
  for (const u32 v : order[flip ? 1 : 0])
    idx.push_back(base + v);
}

// The slab: 90 m along x, 40 m tall, 8 m deep, its base at y = 0, and its two long faces folded
// into fins 1 m deep every 3 m (a balcony's depth), 8 rows of 5 m. A flat face simplifies with no
// error, so a flat slab's cut is its root, one cluster for the whole building whatever the
// distance (the case's first form showed it); the fins give its coarse levels an error, so its cut
// keeps clusters as a facade with relief does. The fins are inside the box, so a mirror ray that
// enters the box through a long face meets the slab.
bool write_slab(const test::TempDir& tmp, const std::string& stem) {
  constexpr f32 k_len = 90.0f;
  constexpr f32 k_tall = 40.0f;
  constexpr f32 k_deep = 8.0f;
  constexpr f32 k_fin = 1.0f;
  constexpr u32 k_segments = 60;  // 1.5 m each, the fin's two faces
  constexpr u32 k_rows = 8;
  Vector<f32> pos;
  Vector<f32> nrm;
  Vector<f32> uv;
  Vector<u32> idx;
  for (const f32 side : {1.0f, -1.0f}) {
    const f32 out[3] = {0.0f, 0.0f, side};
    for (u32 j = 0; j < k_rows; ++j) {
      const f32 y0 = k_tall * static_cast<f32>(j) / k_rows;
      const f32 y1 = k_tall * static_cast<f32>(j + 1) / k_rows;
      for (u32 i = 0; i < k_segments; ++i) {
        const f32 x0 = -0.5f * k_len + k_len * static_cast<f32>(i) / k_segments;
        const f32 x1 = -0.5f * k_len + k_len * static_cast<f32>(i + 1) / k_segments;
        const f32 z0 = side * (0.5f * k_deep - ((i % 2) != 0 ? k_fin : 0.0f));
        const f32 z1 = side * (0.5f * k_deep - (((i + 1) % 2) != 0 ? k_fin : 0.0f));
        const f32 q[4][3] = {{x0, y0, z0}, {x1, y0, z1}, {x1, y1, z1}, {x0, y1, z0}};
        push_quad(pos, nrm, uv, idx, q, out);
      }
    }
  }
  const f32 hx = 0.5f * k_len;
  const f32 hz = 0.5f * k_deep;
  for (const f32 side : {1.0f, -1.0f}) {
    const f32 out_x[3] = {side, 0.0f, 0.0f};
    const f32 end[4][3] = {
        {side * hx, 0, -hz}, {side * hx, 0, hz}, {side * hx, k_tall, hz}, {side * hx, k_tall, -hz}};
    push_quad(pos, nrm, uv, idx, end, out_x);
  }
  for (const f32 y : {0.0f, k_tall}) {
    const f32 out_y[3] = {0.0f, y > 0.0f ? 1.0f : -1.0f, 0.0f};
    const f32 cap[4][3] = {{-hx, y, -hz}, {hx, y, -hz}, {hx, y, hz}, {-hx, y, hz}};
    push_quad(pos, nrm, uv, idx, cap, out_y);
  }
  return write_mesh_gltf(tmp, stem, pos, nrm, uv, idx, "0.8");
}

bool write_slab_scene(const test::TempDir& tmp, std::string& path) {
  if (!write_slab(tmp, "slab")) return false;
  const std::string s =
      "{\"format\":\"engine.scene.v1\",\"name\":\"reflect-reach slab\",\"sky\":"
      "{\"latitude_deg\":43.65,\"day_of_year\":140,\"turbidity\":2.5},\"meshes\":["
      "{\"name\":\"glass\",\"path\":\"" +
      fixture_url("glass.gltf") + "\"},{\"name\":\"pavement\",\"path\":\"" +
      fixture_url("pavement.gltf") +
      "\"},{\"name\":\"slab\",\"path\":\"slab.gltf\"}],\"instances\":["
      "{\"mesh\":1,\"translation\":[-124,-0.1,70],\"scale\":[272,0.2,260]},"
      "{\"mesh\":0,\"translation\":[10.15,15,30],\"scale\":[0.3,30,180]},"
      "{\"mesh\":2,\"translation\":[-55,0,90]}]}";
  path = tmp.file("slab.json");
  std::ofstream out(path, std::ios::binary);
  out << s;
  return static_cast<bool>(out);
}

struct SlabHeading {
  HeadingCount base;
  u32 on = 0;             // mirror rays that meet the slab where the eye sees it
  u32 on_lost = 0;        // of them, shown red
  u32 off = 0;            // mirror rays that meet the slab outside the view
  u32 off_lost = 0;       // of them, shown red: the count
  u32 off_lost_near = 0;  // of off_lost, the hit within k_near_field_m of the pane along the ray
  f64 off_t_min = 1e30;   // the ray lengths of the off-screen hits, pane to slab
  f64 off_t_max = 0.0;
  f64 off_eye_min = 1e30;  // and their distance from the eye
  u32 clusters_seen = 0;   // distinct slab clusters in the ids
};

struct SlabLod {
  f32 lod_px = 1.0f;
  u32 mesh_clusters = 0;
  u32 leaf_clusters = 0;
  SlabHeading headings[k_slab_heading_count];
};

struct SlabMeasurement {
  bool done = false;
  std::string skipped;
  bool ran = false;
  SlabLod lods[2];
};

SlabHeading count_slab(Rig& rig, f64 deg, std::string& error) {
  SlabHeading out;
  out.base = count_heading(rig, deg, error);
  if (!error.empty()) return out;
  CapturedFrame shot;
  if (!rig.shoot(camera_at(deg), shot)) {
    error = rig.error;
    return out;
  }
  Vector<u32> seen;
  for (u32 p = 0; p < k_width * k_height; ++p) {
    if (shot.ids[u64{p} * k_id_words] != static_cast<u32>(k_slab)) continue;
    const u32 cluster = shot.ids[u64{p} * k_id_words + 1];
    bool known = false;
    for (const u32 c : seen)
      known = known || c == cluster;
    if (!known) seen.push_back(cluster);
  }
  out.clusters_seen = static_cast<u32>(seen.size());
  const Basis b = basis_at(deg);
  const V3 eye{k_eye[0], k_eye[1], k_eye[2]};
  for (u32 y = 0; y < k_height; ++y) {
    for (u32 x = 0; x < k_width; ++x) {
      const u32 p = y * k_width + x;
      if (out.base.truth[p] != k_slab || out.base.state[p] < 0) continue;
      const V3 d = pixel_ray(b, x + 0.5, y + 0.5);
      f64 t = 0.0;
      (void)nearest_box(eye, d, -1, &t);
      const V3 at = eye + d * t;
      const V3 r{-d.x, d.y, d.z};
      f64 t2 = 0.0;
      if (nearest_box(at + r * 1e-6, r, k_front, &t2) != k_slab) continue;
      const V3 hit = at + r * t2;
      const V3 v = hit + eye * -1.0;
      const f64 zc = dot(v, b.f);
      const bool seen_by_eye = zc > 0.0 && std::fabs(dot(v, b.s) / (zc * b.tx)) <= 1.0 &&
                               std::fabs(dot(v, b.u) / (zc * b.ty)) <= 1.0;
      const bool lost = out.base.state[p] == 0;
      if (seen_by_eye) {
        ++out.on;
        if (lost) ++out.on_lost;
        continue;
      }
      ++out.off;
      if (t2 < out.off_t_min) out.off_t_min = t2;
      if (t2 > out.off_t_max) out.off_t_max = t2;
      const f64 e = std::sqrt(dot(v, v));
      if (e < out.off_eye_min) out.off_eye_min = e;
      if (lost) {
        ++out.off_lost;
        if (t2 <= k_near_field_m) ++out.off_lost_near;
      }
    }
  }
  return out;
}

// With `far`, the far field on from the load (R260) and the shell at `shell_m`.
SlabMeasurement& measure_slab_into(SlabMeasurement& m, bool far, u32 shell_m) {
  m.done = true;
  Gpu gpu;
  if (!gpu.ok) {
    m.skipped = gpu.why;
    return m;
  }
  const RestoreReflect restore;
  if (far && (!tunables::apply_overrides("renderer.reflect.far=1") ||
              !tunables::apply_overrides("renderer.reflect.shell_m=" + std::to_string(shell_m)))) {
    m.skipped = "no renderer.reflect.far tunable";
    return m;
  }
  const test::TempDir tmp("renderer_reflect_reach_slab");
  std::string scene;
  if (!tmp.ok() || !write_slab_scene(tmp, scene)) {
    m.skipped = "could not write the slab's scene";
    return m;
  }
  // The default LOD threshold, and a quarter of it: a facade with relief keeps more clusters at a
  // distance than this flat one, and the count is per cluster.
  const f32 lod_px[2] = {1.0f, 0.25f};
  for (u32 l = 0; l < 2; ++l) {
    RenderSettings settings;
    settings.raster = RasterMode::RayTrace;
    settings.shadows = ShadowMode::RayTraced;
    settings.lod_px = lod_px[l];
    Rig rig;
    if (!rig.build(gpu.device, scene, tmp.file("ddc"), settings)) {
      m.skipped = rig.error == "unavailable" ? "this device does not trace" : rig.error;
      return m;
    }
    if (!rig.traced) {
      m.skipped = "this device does not trace a reflection";
      return m;
    }
    if (far && !rig.scene.reflect_far().built()) {
      m.skipped = "this device builds no far field (no cluster structures)";
      return m;
    }
    if (!boxes_from_scene(rig.desc, rig.data, k_slab_names, g_boxes, m.skipped)) return m;
    (void)tunables::apply_overrides("renderer.reflect.surfaces=3");
    SlabLod& lod = m.lods[l];
    lod.lod_px = lod_px[l];
    lod.mesh_clusters = rig.data.parts[rig.desc.instances[k_slab].mesh].cluster_count;
    lod.leaf_clusters = rig.data.parts[rig.desc.instances[k_slab].mesh].leaf_cluster_count;
    for (u32 h = 0; h < k_slab_heading_count; ++h) {
      lod.headings[h] = count_slab(rig, k_slab_headings_deg[h], m.skipped);
      if (!m.skipped.empty()) return m;
    }
  }
  m.ran = true;
  return m;
}

const SlabMeasurement& measure_slab() {
  static SlabMeasurement m;
  return m.done ? m : measure_slab_into(m, false, 32);
}

// The far field at today's shell, and with the shell at 110 m, which the slab's 86 to 139 m from
// the eye straddles: its near part is the frame's casters and its far part the far field's.
constexpr u32 k_slab_straddle_shell_m = 110;
const SlabMeasurement& measure_slab_far(u32 shell_m) {
  static SlabMeasurement at_32;
  static SlabMeasurement straddled;
  SlabMeasurement& m = shell_m == 32 ? at_32 : straddled;
  return m.done ? m : measure_slab_into(m, true, shell_m);
}

}  // namespace

TEST_CASE(
    "reflect reach: a tower of many clusters across the frustum's edge, by the part in view") {
  const SlabMeasurement& m = measure_slab();
  if (!m.skipped.empty()) {
    MESSAGE("skipped: " << m.skipped);
    return;
  }
  for (const SlabLod& lod : m.lods) {
    CAPTURE(lod.lod_px);
    MESSAGE("slab, lod_px " << lod.lod_px << ": " << lod.mesh_clusters << " clusters in its DAG, "
                            << lod.leaf_clusters << " at its finest level");
    for (u32 h = 0; h < k_slab_heading_count; ++h) {
      const SlabHeading& s = lod.headings[h];
      MESSAGE("slab, lod_px " << lod.lod_px << ", heading " << k_slab_headings_deg[h]
                              << ": clusters in the ids " << s.clusters_seen << "; mirror rays to "
                              << "the part in view " << s.on << ", lost " << s.on_lost
                              << "; to the part out of view " << s.off << ", lost " << s.off_lost
                              << " (within " << k_near_field_m << " m of the pane "
                              << s.off_lost_near << "; ray lengths " << s.off_t_min << " to "
                              << s.off_t_max << " m; nearest to the eye " << s.off_eye_min
                              << " m); casters " << s.base.casters << ", calibration "
                              << s.base.calibration << ", untraced " << s.base.untraced);
      CHECK(s.base.calibration * 1000 <= s.base.front);
      CHECK(s.base.untraced == 0);
      CHECK(s.base.extra == 0);
      // What the frame's cut holds today: the part of the slab in the view.
      CHECK(s.on_lost == 0);
    }
  }
}

// The row's open promise again, at a building's size: the part of a building the eye cannot see is
// in a pane whatever part of it the eye can.
TEST_CASE("reflect reach: a tower's part out of view is reflected whatever part is in it" *
          doctest::may_fail()) {
  const SlabMeasurement& m = measure_slab();
  if (!m.skipped.empty() || !m.ran) return;
  for (const SlabLod& lod : m.lods) {
    for (u32 h = 0; h < k_slab_heading_count; ++h) {
      CAPTURE(k_slab_headings_deg[h]);
      CHECK(lod.headings[h].off_lost == 0);
    }
  }
}

// **The promise at a building's size, kept by the far field** (R260): at today's shell every ray to
// the slab is past it, and with the shell at 110 m the slab stands across it, near part in the
// frame's casters and far part in the far field — the case the withdrawn rule by instance failed
// (17,489 of the 17,883 rays to the part out of view lost at 30 degrees). Either way the whole slab
// is in the mirror, the part in view as the frame holds it and the rest from the far field, and
// nothing is met where the scene has nothing.
TEST_CASE("reflect reach: with the far field a tower's part out of view is reflected, across the "
          "shell too") {
  for (const u32 shell_m : {32u, k_slab_straddle_shell_m}) {
    const SlabMeasurement& m = measure_slab_far(shell_m);
    if (!m.skipped.empty()) {
      MESSAGE("skipped: " << m.skipped);
      return;
    }
    if (!m.ran) return;
    CAPTURE(shell_m);
    for (const SlabLod& lod : m.lods) {
      CAPTURE(lod.lod_px);
      for (u32 h = 0; h < k_slab_heading_count; ++h) {
        CAPTURE(k_slab_headings_deg[h]);
        const SlabHeading& s = lod.headings[h];
        MESSAGE("slab, far field, shell " << shell_m << " m, lod_px " << lod.lod_px << ", heading "
                                          << k_slab_headings_deg[h] << ": in view " << s.on
                                          << ", lost " << s.on_lost << "; out of view " << s.off
                                          << ", lost " << s.off_lost << "; extra "
                                          << s.base.extra << ", casters " << s.base.casters);
        CHECK(s.on_lost == 0);
        CHECK(s.off_lost == 0);
        CHECK(s.off > 0);
        CHECK(s.base.extra == 0);
        CHECK(s.base.untraced == 0);
      }
    }
  }
}
