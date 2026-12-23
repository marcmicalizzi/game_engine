// The sun's ray on alternating pixels, under accumulation (roadmap R162;
// docs/subsystems/renderer.md, "The sun's ray on alternating pixels";
// docs/experiments/temporal-sampling.md, "What the rays could give back").
//
// **What is held.** With no device: whose turn a pixel's is, and the order the cycle's offsets are
// drawn in so that a pixel tracing every other frame still sees them spread over itself. On a card,
// a box 4 m above a still ground with the accumulation and the sun pass on: the switch off keeps
// nothing; the first frame after a reset is the sun pass's own to the byte; a held view asks about
// half its rays from the second frame on, a panned one not many more; the picture converges within
// the bound the accumulation was accepted at; a replay draws the same bytes; and a shadow that has
// moved is gone from the answers two frames later.
//
// The rays are counted by reading back the bits the pass wrote (`sun_alternate_history`), so no
// case here can pass with the pass tracing every pixel.
#include "../src/sun_alternate.h"
#include "shadow_fixture.h"

#include <domain/gfx/commands.h>
#include <domain/gfx/resources.h>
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

// A ground 24 m across and the box, both of one plain grey, the LOD builder's leaves as roots so
// every frame draws one cut.
bool make_box_scene(SceneData& out, std::string& error) {
  fixture::MeshSource sheet;
  fixture::add_face(sheet, Vec3{-1.0f, 0.0f, -1.0f}, Vec3{0.0f, 0.0f, 2.0f},
                    Vec3{2.0f, 0.0f, 0.0f});
  fixture::MeshSource box;
  fixture::add_box(box, -1.0f, -1.0f, -1.0f, 1.0f, 1.0f, 1.0f);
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
  bool build(const gfx::Device& on) {
    device = &on;
    if (!make_box_scene(data, error)) return false;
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

f64 rms_codes(const Vector<u8>& a, const Vector<u8>& b) {
  f64 sum = 0.0;
  for (u32 p = 0; p < k_count; ++p) {
    const f64 d = 0.2126 * (f64{1.0} * a[p * 4] - b[p * 4]) +
                  0.7152 * (f64{1.0} * a[p * 4 + 1] - b[p * 4 + 1]) +
                  0.0722 * (f64{1.0} * a[p * 4 + 2] - b[p * 4 + 2]);
    sum += d * d;
  }
  return std::sqrt(sum / k_count);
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
// in both orders); the frames after it ask about half as many rays; the picture they leave is
// within the accumulation's own bound of the converged one; a replay draws the same bytes.
TEST_CASE("sun alternate: a held view asks half its rays and converges within the bound") {
  fixture::Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const ScopedTunable sun_pass("renderer.shadow.sun_pass", "true");
  const ScopedTunable phases("renderer.reconstruction.phases", "16");
  CapturedFrame converged;
  CapturedFrame full_first;
  CapturedFrame full_held;
  {
    const ScopedTunable mode("renderer.reconstruction.accumulation", "mean");
    Rig rig;
    const bool built = rig.build(gpu.device);
    if (!rig.available) {
      MESSAGE("skipped: " << rig.error);
      return;
    }
    REQUIRE_MESSAGE(built, rig.error);
    REQUIRE_MESSAGE(rig.shoot(frame_at(0.0f), converged), rig.error);
  }
  const ScopedTunable mode("renderer.reconstruction.accumulation", "on");
  {
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device), rig.error);
    FrameDesc frame = frame_at(0.0f);
    for (u32 k = 0; k < 32; ++k) {
      frame.history_reset = k == 0;
      REQUIRE_MESSAGE(rig.shoot(frame, k == 0 ? full_first : full_held), rig.error);
    }
  }
  const ScopedTunable alternate("renderer.shadow.sun_alternate", "true");
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device), rig.error);
  REQUIRE(rig.resolved.sun_alternate);
  CHECK(rig.renderer.sun_alternate_bytes() >= u64{k_plane_words} * 2 * sizeof(u32) * 2);
  CapturedFrame first;
  CapturedFrame sixteenth;
  CapturedFrame held;
  Vector<u32> planes;
  u32 all = 0;
  u32 most = 0;
  u32 least = k_count;
  FrameDesc frame = frame_at(0.0f);
  for (u32 k = 0; k < 32; ++k) {
    frame.history_reset = k == 0;
    REQUIRE_MESSAGE(rig.shoot(frame, k == 0 ? first : k == 15 ? sixteenth : held), rig.error);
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
  const f64 at16 = rms_codes(sixteenth.color, converged.color);
  const f64 at32 = rms_codes(held.color, converged.color);
  MESSAGE("rms luma codes of the cycle's mean: " << at16 << " after 16 frames, " << at32
                                                 << " after 32; every pixel tracing, "
                                                 << rms_codes(full_held.color, converged.color));
  CHECK(at16 <= 8.0);  // R158's bound (temporal-sampling.md)
  CHECK(at32 <= 8.0);

  CapturedFrame again;
  for (u32 k = 0; k < 32; ++k) {
    frame.history_reset = k == 0;
    REQUIRE_MESSAGE(rig.shoot(frame, again), rig.error);
  }
  CHECK(same_bytes(held, again));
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
    FrameDesc frame = frame_at(0.04f * static_cast<f32>(k));  // about a pixel a frame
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
// frame after. Fails with an answer carried twice.
TEST_CASE("sun alternate: a shadow that moved is out of the answers two frames later") {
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
  REQUIRE(left > 100);            // the fixture's premise
  CHECK(still[0] <= left * 3 / 5);  // those that did not trace
  CHECK(still[1] == 0);
  CHECK(still[2] == 0);
}
