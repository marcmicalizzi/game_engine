// The sun's ray on alternating pixels, under accumulation (roadmap R162;
// docs/subsystems/renderer.md, "The sun's ray on alternating pixels";
// docs/experiments/temporal-sampling.md, "What the rays could give back").
//
// **What is held.** With no device: whose turn a pixel's is (the C++ function; its twin in the
// shader is held by the counts and bytes below), the order the cycle's offsets are drawn in so that
// a pixel tracing every other frame still sees them spread over itself, and what the switch is
// refused beside. On a card, a box 4 m above a still ground with the accumulation and the sun pass
// on: the switch off keeps nothing; the first frame after a reset is the sun pass's own to the
// byte; a held view asks about half its rays from the second frame on, a panned one not many more;
// a replay draws the same bytes; and a shadow that has moved is gone from the answers two frames
// later. And five bars' shadows, whose edges settle near the converged picture's; and under a sky,
// a frame whose sun is left out (R450), which asks nothing and leaves no answer to the next. The
// bound the accumulation itself was accepted at, on leaf-cards' crowns, is not held here.
//
// The rays are counted by reading back the bits the pass wrote (`sun_alternate_history`), so no
// case here can pass with the pass tracing every pixel.
#include "../src/sun_alternate.h"
#include "shadow_fixture.h"

#include <domain/gfx/commands.h>
#include <domain/gfx/display.h>
#include <domain/gfx/resources.h>
#include <domain/scene_gen/scene_gen.h>
#include <domain/scene_gen/sky.h>
#include <foundation/tunables/tunables.h>

#include <doctest/doctest.h>

#include <bit>
#include <cmath>
#include <cstring>
#include <string>

using namespace engine;
using namespace engine::renderer;

namespace {

namespace fixture = engine::renderer::shadow_fixture;

struct ScopedTunable {
  tunables::Tunable* tunable = nullptr;
  std::string previous;
  ScopedTunable(const char* name, const char* value) {
    tunable = tunables::find(name);
    REQUIRE_MESSAGE(tunable != nullptr, std::string(name));
    tunable->append_value(previous);
    REQUIRE(tunable->set_from_text(value));
  }
  ~ScopedTunable() {
    if (tunable != nullptr) (void)tunable->set_from_text(previous);
  }
};

constexpr u32 k_across = 256;
constexpr u32 k_down = 144;
constexpr u32 k_count = k_across * k_down;
constexpr u32 k_row_words = (k_across + 31u) / 32u;
constexpr u32 k_plane_words = k_row_words * k_down;

SceneInstance placed(u32 mesh, Vec3 at, Vec3 scale) {
  SceneInstance instance;
  instance.mesh = mesh;
  instance.transform.position = at;
  instance.transform.scale = scale;
  return instance;
}

// The box, 2 m across and 4 m up, `x` metres along x.
SceneInstance box_at(f32 x) { return placed(1, Vec3{x, 4.0f, 0.0f}, Vec3{1.0f, 1.0f, 1.0f}); }

// Which caster stands over the ground: the box, or five flat bars 0.4 m wide, 0.8 m apart and 3 m
// long along z, whose ten long shadow edges run up the picture.
enum class Over : u8 { box, bars };

// A ground 24 m across and the caster, both of one plain grey, the LOD builder's leaves as roots so
// every frame draws one cut.
bool make_ground_scene(Over over, SceneData& out, std::string& error) {
  fixture::MeshSource sheet;
  fixture::add_face(sheet, Vec3{-1.0f, 0.0f, -1.0f}, Vec3{0.0f, 0.0f, 2.0f},
                    Vec3{2.0f, 0.0f, 0.0f});
  fixture::MeshSource box;
  if (over == Over::box) {
    fixture::add_box(box, -1.0f, -1.0f, -1.0f, 1.0f, 1.0f, 1.0f);
  } else {
    for (u32 b = 0; b < 5; ++b) {
      const f32 left = -1.8f + 0.8f * static_cast<f32>(b);
      fixture::add_box(box, left, -0.05f, -1.5f, left + 0.4f, 0.05f, 1.5f);
    }
  }
  geometry::ClusterLodMesh parts[2];
  if (!fixture::leaves_as_roots(sheet, parts[0], error) ||
      !fixture::leaves_as_roots(box, parts[1], error) ||
      !geometry::merge_cluster_meshes(std::span<const geometry::ClusterLodMesh>(parts, 2), out.lod,
                                      out.parts, &error)) {
    return false;
  }
  for (u32 m = 0; m < 2; ++m) {
    SourceMesh source;
    source.part_material.push_back(-1);
    source.part_of_cluster.resize(out.parts[m].cluster_count, 0u);
    out.sources.push_back(std::move(source));
    out.mesh_fit.push_back(Mat4::identity());
  }
  const SceneInstance instances[2] = {placed(0, Vec3{}, Vec3{12.0f, 1.0f, 12.0f}), box_at(0.0f)};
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
  const gfx::Device* device = nullptr;
  bool available = true;

  // The sun alone, traced, no dither: a difference between two frames is the offsets' or the rays'.
  bool build(const gfx::Device& on, Over over = Over::box) {
    return make_ground_scene(over, data, error) && build_loaded(on);
  }

  // The same over whatever `data` holds.
  bool build_loaded(const gfx::Device& on) {
    device = &on;
    RenderSettings settings;
    settings.raster = RasterMode::Hardware;
    settings.shadows = ShadowMode::RayTraced;
    settings.lights = false;
    settings.dither = false;
    resolve_settings(settings, on.features(), &data, resolved);
    const RenderAvailability availability = check_availability(resolved, on.features());
    if (availability != RenderAvailability::Ok || !resolved.shadows) {
      available = false;
      error = availability != RenderAvailability::Ok ? unavailable_reason(availability, on)
                                                     : "the device traces no shadow rays";
      return false;
    }
    if (!scene.create(on, data, resolved, &error)) return false;
    SceneRenderer::Desc rd;
    rd.accumulation_budget = renderer_test::unstated_budget();
    rd.width = k_across;
    rd.height = k_down;
    rd.frames_in_flight = 2;
    return renderer.create(on, scene, resolved, rd, &error);
  }

  bool shoot(const FrameDesc& frame, CapturedFrame& out) {
    CaptureChannels channels;
    channels.ids = true;
    return renderer.capture(frame, channels, out, &error);
  }

  bool move_box(f32 x) {
    const SceneInstance at = box_at(x);
    const u32 index = 1;
    return renderer.move_instances(std::span<const u32>(&index, 1),
                                   std::span<const SceneInstance>(&at, 1), &error);
  }

  // The last frame's planes: asked, then blocked.
  bool planes(Vector<u32>& out) {
    const gfx::BufferResource* history = renderer.sun_alternate_history();
    if (history == nullptr) {
      error = "the renderer alternates no sun ray";
      return false;
    }
    const u64 bytes = u64{k_plane_words} * 2 * sizeof(u32);
    if (history->size < bytes) {
      error = "the history is smaller than the picture's planes";
      return false;
    }
    gfx::BufferResource staging;
    if (!gfx::create_buffer(*device, bytes, gfx::BufferUsage::TransferDst, true, staging, &error))
      return false;
    const bool copied = gfx::submit_immediate(
        *device,
        [&](gfx::CommandList cb) {
          const gfx::BufferCopy copy{0, 0, bytes};
          cb.copy_buffer(history->buffer, staging.buffer, copy);
        },
        &error);
    if (copied) {
      out.resize(k_plane_words * 2);
      std::memcpy(out.data(), staging.mapped, bytes);
    }
    gfx::destroy_buffer(*device, staging);
    return copied;
  }
};

u32 bits_set(const Vector<u32>& planes, u32 plane) {
  u32 n = 0;
  for (u32 w = 0; w < k_plane_words; ++w)
    n += static_cast<u32>(std::popcount(planes[plane * k_plane_words + w]));
  return n;
}

bool bit_at(const Vector<u32>& planes, u32 plane, u32 p) {
  const u32 x = p % k_across;
  const u32 y = p / k_across;
  return (planes[plane * k_plane_words + y * k_row_words + x / 32u] >> (x % 32u) & 1u) != 0u;
}

FrameDesc frame_at(f32 along) {
  FrameDesc frame;
  frame.camera.position = absolute(WorldPos::origin(), Vec3{-1.5f + along, 7.0f, 3.5f});
  frame.camera.target = absolute(WorldPos::origin(), Vec3{-1.5f + along, 0.0f, -1.7f});
  return frame;
}

// The bars' shadows from below the bars: the eye 3 m up, under the caster's 4, so no bar is in the
// picture. The renderer's stand-in sun, (0.4, 0.8, 0.45) before it is made a unit, throws the bars'
// middle to (-2, 0, -2.25), where the eye looks.
FrameDesc frame_under_bars() {
  FrameDesc frame;
  frame.camera.position = absolute(WorldPos::origin(), Vec3{-2.0f, 3.0f, 0.5f});
  frame.camera.target = absolute(WorldPos::origin(), Vec3{-2.0f, 0.0f, -2.25f});
  return frame;
}

// The light a pixel shows, in linear light, where a blend of samples is a mean.
Vector<f32> light_of(const CapturedFrame& shot) {
  Vector<f32> out(k_count);
  for (u32 p = 0; p < k_count; ++p) {
    out[p] = 0.2126f * gfx::sdr_decode(static_cast<f32>(shot.color[p * 4]) / 255.0f) +
             0.7152f * gfx::sdr_decode(static_cast<f32>(shot.color[p * 4 + 1]) / 255.0f) +
             0.0722f * gfx::sdr_decode(static_cast<f32>(shot.color[p * 4 + 2]) / 255.0f);
  }
  return out;
}

// A pixel a shadow's edge crosses, and the light between its two sides.
struct EdgePixel {
  u32 p = 0;
  f32 contrast = 0.0f;
};

// **How an edge is found**, in the converged picture alone, so a wrong arm cannot choose the pixels
// it is judged on: where the 5x5 about a pixel holds both the ground lit and the ground in shadow
// (its brightest and darkest are apart by more than half of the picture's own contrast) and the
// pixel stands between them, more than a twentieth from either. The whole picture has to be ground.
void edge_pixels(const Vector<f32>& light, Vector<EdgePixel>& out) {
  f32 brightest = 0.0f;
  f32 darkest = 1.0e9f;
  for (const f32 v : light) {
    brightest = v > brightest ? v : brightest;
    darkest = v < darkest ? v : darkest;
  }
  for (u32 y = 2; y + 2 < k_down; ++y) {
    for (u32 x = 2; x + 2 < k_across; ++x) {
      f32 high = 0.0f;
      f32 low = 1.0e9f;
      for (u32 j = 0; j < 5; ++j) {
        for (u32 i = 0; i < 5; ++i) {
          const f32 v = light[(y + j - 2) * k_across + (x + i - 2)];
          high = v > high ? v : high;
          low = v < low ? v : low;
        }
      }
      if (high - low <= 0.5f * (brightest - darkest)) continue;
      const f32 share = (light[y * k_across + x] - low) / (high - low);
      if (share <= 0.05f || share >= 0.95f) continue;
      EdgePixel edge;
      edge.p = y * k_across + x;
      edge.contrast = high - low;
      out.push_back(edge);
    }
  }
}

// How far `light` stands from `converged` over the edges, rms, as a share of each edge's contrast.
f64 edge_error(const Vector<EdgePixel>& edges, const Vector<f32>& light,
               const Vector<f32>& converged) {
  f64 sum = 0.0;
  for (const EdgePixel& edge : edges) {
    const f64 d = static_cast<f64>(light[edge.p] - converged[edge.p]) /
                  static_cast<f64>(edge.contrast);
    sum += d * d;
  }
  return edges.empty() ? 0.0 : std::sqrt(sum / static_cast<f64>(edges.size()));
}

// The first moment after noon, by steps of ten seconds, that `entry`'s sun stands at or under the
// height whose sine is `below`.
f64 moment_below(const scene::Sky& entry, f32 below) {
  scene_gen::SkyProvider provider;
  const scene_gen::SkyProviderDesc* desc = scene_gen::GeneratorRegistry::global().find_sky("earth");
  REQUIRE(desc != nullptr);
  std::string error;
  REQUIRE_MESSAGE(desc->make(entry, provider, &error), error);
  scene_gen::SkyState state;
  for (f64 t = 12.0 * 3600.0; t < 30.0 * 3600.0; t += 10.0) {
    provider.state(t, state);
    if (state.sun.y <= below) return t;
  }
  REQUIRE_MESSAGE(false, "the sun never stands that low on this calendar");
  return 0.0;
}

bool same_bytes(const CapturedFrame& a, const CapturedFrame& b) {
  return a.color.size() == b.color.size() &&
         std::memcmp(a.color.data(), b.color.data(), a.color.size()) == 0;
}

}  // namespace

// The turn is the pixel's and the frame's count's: every frame half the pixels of any 2x2 block,
// and every pixel in one of any two frames.
TEST_CASE("sun alternate: a pixel's turn is every other frame, and half of every block's") {
  for (u64 n = 0; n < 5; ++n) {
    for (u32 y = 0; y < 6; ++y) {
      for (u32 x = 0; x < 6; ++x) {
        CHECK(sun_alternate_turn(x, y, n) != sun_alternate_turn(x, y, n + 1));
        const u32 block = (sun_alternate_turn(x, y, n) ? 1u : 0u) +
                          (sun_alternate_turn(x + 1, y, n) ? 1u : 0u) +
                          (sun_alternate_turn(x, y + 1, n) ? 1u : 0u) +
                          (sun_alternate_turn(x + 1, y + 1, n) ? 1u : 0u);
        CHECK(block == 2u);
      }
    }
  }
}

// The offsets' order: the same offsets a cycle, and each pixel's own — the even frames' or the odd
// frames' — about its centre. The control is the sequence's own order, whose even frames all fall
// on one side of the centre in x, which is why the order is changed.
TEST_CASE("sun alternate: the paired order keeps the cycle and spreads both halves of it") {
  for (u32 phases = 1; phases <= 64; ++phases) {
    Vector<u32> seen(phases, 0u);
    bool inside = true;
    for (u32 k = 0; k < phases; ++k) {
      const u32 at = paired_phase(k, phases);
      inside = inside && at < phases;
      if (at < phases) ++seen[at];
    }
    INFO("phases " << phases);
    CHECK(inside);
    bool once = true;
    for (const u32 n : seen)
      once = once && n == 1u;
    CHECK(once);
  }
  const auto mean_offset = [](u32 parity, bool paired, f64& mx, f64& my) {
    mx = 0.0;
    my = 0.0;
    for (u32 k = parity; k < 16; k += 2) {
      f32 x = 0.0f;
      f32 y = 0.0f;
      sample_offset(paired ? paired_phase(k, 16) : k, x, y);
      mx += static_cast<f64>(x) / 8.0;
      my += static_cast<f64>(y) / 8.0;
    }
  };
  for (u32 parity = 0; parity < 2; ++parity) {
    f64 x = 0.0;
    f64 y = 0.0;
    mean_offset(parity, true, x, y);
    INFO("parity " << parity << " mean " << x << ", " << y);
    CHECK(std::abs(x) < 0.1);
    CHECK(std::abs(y) < 0.1);
  }
  f64 control_x = 0.0;
  f64 control_y = 0.0;
  mean_offset(0, false, control_x, control_y);
  CHECK(control_x > 0.2);
}

// What the switch is taken with and what it is refused beside, off any device: `mean` is the
// reference a picture is held to, so it keeps every ray, and the second light witness would read a
// carried answer as light that changed.
TEST_CASE("sun alternate: taken under the blend alone, and refused under mean") {
  gfx::DeviceFeatures features;
  features.mesh_shader = true;
  features.buffer_int64_atomics = true;
  features.ray_query = true;
  features.acceleration_structure = true;
  features.cluster_acceleration_structure = true;
  const auto alternates = [&features](ShadowMode shadows) {
    RenderSettings settings;
    settings.raster = RasterMode::Hardware;
    settings.shadows = shadows;
    ResolvedSettings resolved;
    resolve_settings(settings, features, nullptr, resolved);
    return resolved.sun_alternate;
  };
  const ScopedTunable sun_pass("renderer.shadow.sun_pass", "true");
  const ScopedTunable mode("renderer.reconstruction.accumulation", "on");
  CHECK_FALSE(alternates(ShadowMode::RayTraced));  // off by default
  const ScopedTunable alternate("renderer.shadow.sun_alternate", "true");
  REQUIRE(alternates(ShadowMode::RayTraced));
  CHECK_FALSE(alternates(ShadowMode::Off));
  {
    const ScopedTunable mean("renderer.reconstruction.accumulation", "mean");
    CHECK_FALSE(alternates(ShadowMode::RayTraced));
  }
  {
    const ScopedTunable none("renderer.reconstruction.accumulation", "off");
    CHECK_FALSE(alternates(ShadowMode::RayTraced));
  }
  {
    const ScopedTunable no_pass("renderer.shadow.sun_pass", "false");
    CHECK_FALSE(alternates(ShadowMode::RayTraced));
  }
  {
    const ScopedTunable witness("renderer.reconstruction.light_moments", "3");
    CHECK_FALSE(alternates(ShadowMode::RayTraced));
  }
  CHECK(alternates(ShadowMode::RayTraced));  // each put back
}

// Off by default, and without the switch a renderer that accumulates with the sun pass keeps
// nothing of it; with the switch and no accumulation, the same.
TEST_CASE("sun alternate: off by default, and refused without the accumulation") {
  fixture::Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const ScopedTunable sun_pass("renderer.shadow.sun_pass", "true");
  {
    const ScopedTunable mode("renderer.reconstruction.accumulation", "on");
    Rig rig;
    const bool built = rig.build(gpu.device);
    if (!rig.available) {
      MESSAGE("skipped: " << rig.error);
      return;
    }
    REQUIRE_MESSAGE(built, rig.error);
    CHECK_FALSE(rig.resolved.sun_alternate);
    CHECK(rig.renderer.sun_pass_built());
    CHECK(rig.renderer.sun_alternate_bytes() == 0);
    CHECK(rig.renderer.sun_alternate_history() == nullptr);
  }
  const ScopedTunable alternate("renderer.shadow.sun_alternate", "true");
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device), rig.error);
  CHECK_FALSE(rig.resolved.sun_alternate);
  CHECK(rig.renderer.sun_alternate_bytes() == 0);
}

// The first frame has nothing to carry, so it is the sun pass's to the byte (offset 0 is the same
// in both orders); the frames after it ask about half as many rays; a replay draws the same bytes.
TEST_CASE("sun alternate: a held view asks half its rays and replays to the byte") {
  fixture::Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const ScopedTunable sun_pass("renderer.shadow.sun_pass", "true");
  const ScopedTunable phases("renderer.reconstruction.phases", "16");
  const ScopedTunable mode("renderer.reconstruction.accumulation", "on");
  CapturedFrame full_first;
  {
    Rig rig;
    const bool built = rig.build(gpu.device);
    if (!rig.available) {
      MESSAGE("skipped: " << rig.error);
      return;
    }
    REQUIRE_MESSAGE(built, rig.error);
    FrameDesc frame = frame_at(0.0f);
    frame.history_reset = true;
    REQUIRE_MESSAGE(rig.shoot(frame, full_first), rig.error);
  }
  const ScopedTunable alternate("renderer.shadow.sun_alternate", "true");
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device), rig.error);
  REQUIRE(rig.resolved.sun_alternate);
  CHECK(rig.renderer.sun_alternate_bytes() >= u64{k_plane_words} * 2 * sizeof(u32) * 2);
  CapturedFrame first;
  CapturedFrame held;
  Vector<u32> planes;
  u32 all = 0;
  u32 most = 0;
  u32 least = k_count;
  FrameDesc frame = frame_at(0.0f);
  for (u32 k = 0; k < 32; ++k) {
    frame.history_reset = k == 0;
    REQUIRE_MESSAGE(rig.shoot(frame, k == 0 ? first : held), rig.error);
    CHECK(rig.renderer.sun_alternate_carries() == (k > 0));
    REQUIRE_MESSAGE(rig.planes(planes), rig.error);
    const u32 asked = bits_set(planes, 0);
    if (k == 0) {
      all = asked;
      CHECK(bits_set(planes, 1) > 200);  // the fixture's premise: the box's shadow is in view
      continue;
    }
    most = asked > most ? asked : most;
    least = asked < least ? asked : least;
  }
  REQUIRE(all > k_count / 4);  // the premise: most of the picture is ground that asks
  CHECK(same_bytes(first, full_first));
  MESSAGE("rays: " << all << " on the first frame, " << least << " to " << most << " after it");
  // Half, and beside it the pixels whose cluster last frame's sample was not on: the outlines'.
  CHECK(least >= all * 2 / 5);
  CHECK(most <= all * 3 / 5);

  CapturedFrame again;
  for (u32 k = 0; k < 32; ++k) {
    frame.history_reset = k == 0;
    REQUIRE_MESSAGE(rig.shoot(frame, again), rig.error);
  }
  CHECK(same_bytes(held, again));
}

// **What a shadow's edge settles on**, over the edge's pixels alone: over the whole picture the
// ground on either side, which every offset answers alike, hides a wrong order under any bound.
//
// The numbers are the fixture's own geometry worked by arithmetic (temporal-sampling.md, "The sun's
// ray on alternating pixels, as written"): this eye, this sun and these bars at 256 x 144, sixteen
// offsets, the blend's running mean. An edge crosses 912 pixels with a share between 0.05 and 0.95.
// Against the cycle's mean the error there is 0.074 of the contrast after 16 frames and 0.082 after
// 32 as built, and **0.262 and 0.276 with the offsets left in the sequence's own order**, whose
// even frames all sample one side of the pixel. 0.15 lies between: 1.8 times the one, and the other
// is 1.7 times it. It is not the bound the accumulation was accepted at, which is leaf-cards'.
// A pass that never alternated would pass here; the held view's count of rays is what fails it.
TEST_CASE("sun alternate: a shadow's edges settle near the converged picture's") {
  fixture::Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const ScopedTunable sun_pass("renderer.shadow.sun_pass", "true");
  const ScopedTunable phases("renderer.reconstruction.phases", "16");
  const ScopedTunable weight("renderer.reconstruction.weight", "0.1");
  Vector<f32> converged;
  {
    const ScopedTunable mean("renderer.reconstruction.accumulation", "mean");
    Rig rig;
    const bool built = rig.build(gpu.device, Over::bars);
    if (!rig.available) {
      MESSAGE("skipped: " << rig.error);
      return;
    }
    REQUIRE_MESSAGE(built, rig.error);
    CapturedFrame shot;
    REQUIRE_MESSAGE(rig.shoot(frame_under_bars(), shot), rig.error);
    // The premises of `edge_pixels`: one instance, the ground, fills the picture, and none of it is
    // clipped at white, which would shorten the contrast an error is a share of.
    u32 other = 0;
    u32 clipped = 0;
    for (u32 p = 0; p < k_count; ++p) {
      other += shot.ids[p * k_id_words] != shot.ids[0] ? 1u : 0u;
      for (u32 c = 0; c < 3; ++c)
        clipped += shot.color[p * 4 + c] == 255 ? 1u : 0u;
    }
    REQUIRE(other == 0);
    REQUIRE(clipped == 0);
    converged = light_of(shot);
  }
  Vector<EdgePixel> edges;
  edge_pixels(converged, edges);
  REQUIRE(edges.size() > 600);  // 912 by the arithmetic above
  const ScopedTunable mode("renderer.reconstruction.accumulation", "on");
  const auto settle = [&](bool alternating, f64& at16, f64& at32) {
    const ScopedTunable alternate("renderer.shadow.sun_alternate", alternating ? "true" : "false");
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, Over::bars), rig.error);
    REQUIRE(rig.resolved.sun_alternate == alternating);
    FrameDesc frame = frame_under_bars();
    CapturedFrame shot;
    for (u32 k = 0; k < 32; ++k) {
      frame.history_reset = k == 0;
      REQUIRE_MESSAGE(rig.shoot(frame, shot), rig.error);
      if (k == 15) at16 = edge_error(edges, light_of(shot), converged);
    }
    at32 = edge_error(edges, light_of(shot), converged);
  };
  f64 full16 = 0.0;
  f64 full32 = 0.0;
  f64 half16 = 0.0;
  f64 half32 = 0.0;
  settle(false, full16, full32);
  settle(true, half16, half32);
  MESSAGE("rms share of the contrast over " << edges.size() << " edge pixels, after 16 and 32 "
                                            << "frames: every pixel tracing " << full16 << ", "
                                            << full32 << "; alternating " << half16 << ", "
                                            << half32);
  CHECK(half16 <= 0.15);
  CHECK(half32 <= 0.15);
  // The measure itself, on the arm that sees the whole cycle: 0.018 and 0.031 by the arithmetic.
  CHECK(full32 <= 0.06);
}

// A camera that moves: the place a pixel's surface stood is as often a pixel that did not ask as
// one that did, and the neighbour's answer is what keeps the saving. Without that step a pan of
// whole odd pixels asks every ray.
TEST_CASE("sun alternate: a panned view still carries") {
  fixture::Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const ScopedTunable sun_pass("renderer.shadow.sun_pass", "true");
  const ScopedTunable mode("renderer.reconstruction.accumulation", "on");
  const ScopedTunable alternate("renderer.shadow.sun_alternate", "true");
  Rig rig;
  const bool built = rig.build(gpu.device);
  if (!rig.available) {
    MESSAGE("skipped: " << rig.error);
    return;
  }
  REQUIRE_MESSAGE(built, rig.error);
  CapturedFrame shot;
  Vector<u32> planes;
  u32 all = 0;
  u32 most = 0;
  for (u32 k = 0; k < 12; ++k) {
    FrameDesc frame = frame_at(0.04f * static_cast<f32>(k));  // 0.63 of a pixel a frame
    frame.history_reset = k == 0;
    REQUIRE_MESSAGE(rig.shoot(frame, shot), rig.error);
    REQUIRE_MESSAGE(rig.planes(planes), rig.error);
    const u32 asked = bits_set(planes, 0);
    if (k == 0) all = asked;
    if (k > 0 && asked > most) most = asked;
  }
  REQUIRE(all > k_count / 4);
  MESSAGE("rays: " << all << " on the first frame, " << most << " at most while it pans");
  CHECK(most <= all * 3 / 4);
}

// Light that moves: the box moves a metre between two frames, and the ground its shadow left is
// answered from before the move for one frame, by the pixels that did not trace, and by none the
// frame after. Fails with an answer carried twice, and with none carried at all.
TEST_CASE("sun alternate: a shadow that moved is out of the answers two frames later") {
  fixture::Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const ScopedTunable sun_pass("renderer.shadow.sun_pass", "true");
  const ScopedTunable phases("renderer.reconstruction.phases", "16");  // the rim left out fits it
  const ScopedTunable mode("renderer.reconstruction.accumulation", "on");
  const ScopedTunable alternate("renderer.shadow.sun_alternate", "true");
  Rig rig;
  const bool built = rig.build(gpu.device);
  if (!rig.available) {
    MESSAGE("skipped: " << rig.error);
    return;
  }
  REQUIRE_MESSAGE(built, rig.error);
  FrameDesc frame = frame_at(0.0f);
  CapturedFrame before;
  CapturedFrame shot;
  Vector<u32> was;
  Vector<u32> planes[3];
  Vector<u32> settled;
  for (u32 k = 0; k < 4; ++k) {
    frame.history_reset = k == 0;
    REQUIRE_MESSAGE(rig.shoot(frame, before), rig.error);
  }
  REQUIRE_MESSAGE(rig.planes(was), rig.error);
  REQUIRE_MESSAGE(rig.move_box(1.0f), rig.error);
  for (Vector<u32>& each : planes) {
    REQUIRE_MESSAGE(rig.shoot(frame, shot), rig.error);
    REQUIRE_MESSAGE(rig.planes(each), rig.error);
  }
  for (u32 k = 0; k < 4; ++k)
    REQUIRE_MESSAGE(rig.shoot(frame, shot), rig.error);
  REQUIRE_MESSAGE(rig.planes(settled), rig.error);
  // Ground, before the move and now, blocked then and lit since; an edge pixel, whose answer moves
  // with the frame's offset, is left out by asking its four neighbours the same.
  const u32 ground = shot.ids[((k_down - 1) * k_across + k_across / 2) * k_id_words];
  const auto left_by_shadow = [&](u32 p) {
    return before.ids[p * k_id_words] == ground && shot.ids[p * k_id_words] == ground &&
           bit_at(was, 1, p) && !bit_at(settled, 1, p);
  };
  u32 left = 0;
  u32 still[3] = {};
  for (u32 y = 1; y + 1 < k_down; ++y) {
    for (u32 x = 1; x + 1 < k_across; ++x) {
      const u32 p = y * k_across + x;
      if (!left_by_shadow(p) || !left_by_shadow(p - 1) || !left_by_shadow(p + 1) ||
          !left_by_shadow(p - k_across) || !left_by_shadow(p + k_across)) {
        continue;
      }
      ++left;
      for (u32 f = 0; f < 3; ++f)
        still[f] += bit_at(planes[f], 1, p) ? 1u : 0u;
    }
  }
  MESSAGE("the shadow left " << left << " pixels; answered blocked one, two and three frames on: "
                             << still[0] << ", " << still[1] << ", " << still[2]);
  REQUIRE(left > 100);              // the fixture's premise
  CHECK(still[0] >= left * 2 / 5);  // those that did not trace carried the answer of before
  CHECK(still[0] <= left * 3 / 5);
  CHECK(still[1] == 0);
  CHECK(still[2] == 0);
}

// **A frame whose sun R450 leaves out** (light_reach.h; `renderer.shadow.skip_unreaching`): two
// frames of an afternoon, one of the night, and the afternoon again. The night's frame asks no ray,
// in either colour, though the history could be taken from; and the frame after it finds no ray's
// answer there, so every pixel traces and its two planes are the first frame's to the bit. One
// offset a cycle, so that every frame draws one picture and the planes can be compared. The control
// is the same flight with the rule off, whose night does ask.
//
// The built-in hills at 256 x 144 by arithmetic, over eight azimuths of the sun: 22,900 pixels
// covered; at a sine of 0.3, 12,000 to 21,000 of them face it and 3,000 to 5,700 of those are
// blocked; at -0.35, 1,400 to 9,800 face it, about half of which have their turn.
TEST_CASE("sun alternate: a frame whose sun is left out asks nothing and leaves no answer") {
  fixture::Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const ScopedTunable sun_pass("renderer.shadow.sun_pass", "true");
  const ScopedTunable phases("renderer.reconstruction.phases", "1");
  const ScopedTunable mode("renderer.reconstruction.accumulation", "on");
  const ScopedTunable alternate("renderer.shadow.sun_alternate", "true");
  scene::Sky entry;
  entry.latitude_deg = 31.1f;
  entry.day_of_year = 100.0f;
  entry.moon = false;
  SceneDesc desc;
  desc.meshes.push_back("");
  desc.heightfield_grid = 65;
  desc.cache = false;
  desc.sky = entry;
  Rig rig;
  REQUIRE_MESSAGE(load_scene(desc, rig.data, rig.error), rig.error);
  const bool built = rig.build_loaded(gpu.device);
  if (!rig.available) {
    MESSAGE("skipped: " << rig.error);
    return;
  }
  REQUIRE_MESSAGE(built, rig.error);
  REQUIRE(rig.resolved.sun_alternate);
  const f64 day = moment_below(entry, 0.3f);
  const f64 night = moment_below(entry, -0.35f);
  const f64 times[4] = {day, day, night, day};
  FrameDesc frame;
  frame.camera.position = WorldPos{0.0, 7.0, 13.0};
  frame.camera.target = WorldPos{0.0, 0.0, 0.0};
  frame.camera.fov_y = 0.9f;
  for (const bool left_out : {false, true}) {
    CAPTURE(left_out);
    const ScopedTunable rule("renderer.shadow.skip_unreaching", left_out ? "true" : "false");
    CapturedFrame shot;
    Vector<u32> planes[4];
    for (u32 k = 0; k < 4; ++k) {
      frame.sky_time_s = times[k];
      frame.history_reset = k == 0;
      REQUIRE_MESSAGE(rig.shoot(frame, shot), rig.error);
      // The night resets nothing, so what the last frame does is the bits' doing.
      CHECK(rig.renderer.sun_alternate_carries() == (k > 0));
      REQUIRE_MESSAGE(rig.planes(planes[k]), rig.error);
    }
    const u32 all = bits_set(planes[0], 0);
    const u32 held = bits_set(planes[1], 0);
    const u32 at_night = bits_set(planes[2], 0);
    const u32 back = bits_set(planes[3], 0);
    const std::string which = left_out ? "on" : "off";
    MESSAGE("rays with the rule " << which << ": " << all << ", " << bits_set(planes[0], 1)
                                  << " of them blocked; " << held << " held, " << at_night
                                  << " at night, " << back << " after it");
    REQUIRE(all > 6000);
    REQUIRE(bits_set(planes[0], 1) > 1000);
    CHECK(held <= all * 3 / 5);
    if (!left_out) {
      REQUIRE(at_night > 100);  // or the zero below would say nothing of the rule
      continue;
    }
    CHECK(at_night == 0);
    CHECK(back == all);
    CHECK(std::memcmp(planes[3].data(), planes[0].data(), planes[0].size() * sizeof(u32)) == 0);
  }
}
