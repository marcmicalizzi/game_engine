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

// The scene file's instances, in its order: centre and full size of each box. The plaza and the
// front are unit cubes scaled; the towers are authored in metres and placed unscaled, as an
// exporter writes a building, so the cull's spheres are their own and not a scaled cube's (a cube
// scaled 16 x 60 x 16 is tested as a sphere of 0.87 x 60 m, which reaches the eye from 40 m).
struct Box {
  f64 c[3];
  f64 s[3];
  const char* name;
};
constexpr Box k_boxes[] = {
    {{-124, -0.1, 70}, {272, 0.2, 260}, "plaza"},
    {{10.15, 15, 30}, {0.3, 30, 180}, "glass front"},
    {{-12.86, 6, -15.32}, {6, 12, 6}, "tower 20 m behind (in the shell)"},
    {{-40, 6, 0}, {6, 12, 6}, "tower 40 m behind"},
    {{-86.6, 22.5, 50}, {16, 45, 16}, "tower 100 m behind"},
    {{-234.92, 40, 85.51}, {30, 80, 30}, "tower 250 m behind"},
    {{-10.42, 15, 59.09}, {10, 30, 10}, "tower beside (in view from 45 degrees)"},
    {{-12.5, 15, 21.65}, {8, 30, 8}, "block (in the shell)"},
    {{-100, 22.5, 173.21}, {16, 45, 16}, "tower hidden behind the block (in view at 75)"},
};
constexpr i32 k_box_count = static_cast<i32>(sizeof(k_boxes) / sizeof(k_boxes[0]));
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
V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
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
  for (i32 i = 0; i < k_box_count; ++i) {
    if (i == skip) continue;
    const f64 t = hit_box(k_boxes[i], o, d);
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

struct RestoreReflect {
  ~RestoreReflect() {
    (void)tunables::apply_overrides("renderer.reflect.surfaces=1");
    (void)tunables::apply_overrides("renderer.reflect.shell_m=32");
  }
};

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
  u32 lost_by_box[k_box_count] = {};
  u32 shown_by_box[k_box_count] = {};  // the box's pixels in the pane at this heading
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
      if (from.state[q] != to.state[p]) ++out.changed;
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
};

// Both cases read one measurement: the second asserts what the first reports.
const Measurement& measure() {
  static Measurement m;
  if (m.done) return m;
  m.done = true;
  Gpu gpu;
  if (!gpu.ok) {
    m.skipped = gpu.why;
    return m;
  }
  const RestoreReflect restore;
  const test::TempDir tmp("renderer_reflect_reach");
  if (!tmp.ok()) {
    m.skipped = "no scratch directory";
    return m;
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
    if (rig.desc.instances.size() != static_cast<u64>(k_box_count)) {
      m.skipped = "the scene file's instances are not the case's boxes";
      return m;
    }
    (void)tunables::apply_overrides("renderer.reflect.surfaces=3");
    tier.ran = true;
    for (u32 h = 0; h < k_heading_count; ++h) {
      std::string error;
      tier.headings[h] = count_heading(rig, k_headings_deg[h], error);
      if (!error.empty()) {
        m.skipped = error;
        return m;
      }
    }
    for (u32 h = 0; h + 1 < k_heading_count; ++h) {
      tier.turns[h] = count_turn(k_headings_deg[h], tier.headings[h], k_headings_deg[h + 1],
                                 tier.headings[h + 1]);
    }
    m.tiers.push_back(tier);
  }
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
      for (i32 i = 0; i < k_box_count; ++i) {
        if (c.shown_by_box[i] == 0) continue;
        boxes += std::string("; ") + k_boxes[i].name + " " + std::to_string(c.lost_by_box[i]) +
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
      // holds the tower 20 m behind, and the frame's cut the tower beside once it is in view.
      CHECK(c.lost_by_box[k_shell_tower] == 0);
      if (k_headings_deg[h] >= 60.0) CHECK(c.lost_by_box[k_beside] == 0);
      // And the towers past the shell outside every view are not: the defect, counted.
      CHECK(c.lost <= c.should_meet);
    }
    for (u32 h = 0; h + 1 < k_heading_count; ++h) {
      MESSAGE(tier.name << " turn " << k_headings_deg[h] << " -> " << k_headings_deg[h + 1]
                        << ": compared " << tier.turns[h].compared << ", changed "
                        << tier.turns[h].changed);
    }
  }
}

// **The row's open promise** (R257): what a fixed pane shows of a fixed scene from a fixed eye is
// what a structure of the whole scene shows, whatever the camera looks at. Live and expected to
// fail until the design lands; `may_fail` rather than `should_fail` because a device that does not
// trace has nothing to assert and passes.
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

namespace {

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
      ",\"type\":\"VEC3\",\"min\":[" + std::to_string(-0.5f * sx) + ",0," +
      std::to_string(-0.5f * sz) + "],\"max\":[" + std::to_string(0.5f * sx) + "," +
      std::to_string(sy) + "," + std::to_string(0.5f * sz) +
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
  (void)tunables::apply_overrides("renderer.rt.cache=true");
}
