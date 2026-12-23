// The edge filter drawn (roadmap R478; docs/subsystems/renderer.md, "The edge filter"), on any
// device with 64-bit buffer atomics:
//
//   1. **Off registers nothing**, and the ids and the depth of a frame are the same words on and
//      off: the filter changes the colour alone.
//   2. **A pixel the rule leaves alone is the same bytes** as one drawn through the linear image
//      and the encode without the filter, dither and all.
//   3. **A pixel it mixes is the CPU's mix** (edge_filter.h over the words the capture read back)
//      of the unfiltered linear picture's pixels, to a half float's precision: the shader's rule is
//      the CPU's, against the stand-in sky's clear too, which no white balances.
//   4. **A display look and the filter are both drawn**, in a build that has a look.
//
// The scene is hills under the stand-in sky, whose ridges against the sky and each other are the
// staircases; the case fails if none of them is one.

#include "test_device.h"

#include <core/containers/vector.h>
#include <core/math/math.h>
#include <domain/gfx/device.h>
#include <domain/gfx/display.h>
#include <domain/gfx/visibility_resolve.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/edge_filter.h>
#include <systems/renderer/frame_pass.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/view_set.h>

#include <doctest/doctest.h>

#include <bit>
#include <cmath>
#include <string>

using namespace engine;
using namespace engine::renderer;

namespace {

constexpr u32 k_width = 320;
constexpr u32 k_height = 180;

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

// A tunable set for the length of a scope.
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

struct Rig {
  SceneData data;
  ResolvedSettings resolved;
  GpuScene scene;
  SceneRenderer renderer;
  std::string error;

  // The settings are read inside, so the filter is on only if its tunable is while this runs.
  bool build(const gfx::Device& device, bool edges, bool linear) {
    const ScopedTunable filter("renderer.edge_filter", edges ? "true" : "false");
    SceneDesc hills;
    hills.meshes.push_back("");
    hills.heightfield_grid = 65;
    hills.cache = false;
    if (!load_scene(hills, data, error)) return false;
    RenderSettings settings;
    settings.shadows = ShadowMode::Off;
    resolve_settings(settings, device.features(), &data, resolved);
    if (check_availability(resolved, device.features()) != RenderAvailability::Ok) {
      error = "unavailable";
      return false;
    }
    if (!scene.create(device, data, resolved, &error)) return false;
    SceneRenderer::Desc rd;
    rd.width = k_width;
    rd.height = k_height;
    if (linear) {
      rd.color_format = gfx::Format::R16G16B16A16Sfloat;
      rd.display = gfx::DisplayEncoding::Linear;
    }
    return renderer.create(device, scene, resolved, rd, &error);
  }
};

// Low over the hills towards the horizon, as frame_pass_tests.cpp looks at them.
FrameDesc looking() {
  FrameDesc frame;
  const Vec3 eye{0.0f, 3.0f, 0.0f};
  const Vec3 towards = normalize(Vec3{0.35f, -0.12f, -1.0f});
  frame.camera.position = absolute(WorldPos::origin(), eye);
  frame.camera.target = absolute(WorldPos::origin(), eye + towards * 100.0f);
  frame.camera.fov_y = 60.0f * 3.14159265f / 180.0f;
  frame.camera.znear = 0.05f;
  frame.dt_s = 1.0 / 60.0;
  return frame;
}

bool nothing(const FramePassContext&, void*, std::string*) { return true; }

// The words the capture was read from, as the filter tells them apart: the scene is one instance,
// so a cluster and a triangle name a pair and its triangle.
Vector<u64> words_of(const CapturedFrame& frame) {
  Vector<u64> words;
  words.resize(frame.depth.size());
  for (u32 p = 0; p < words.size(); ++p) {
    const u32 cluster = frame.ids[p * k_id_words + 1];
    if (cluster == k_no_id) continue;  // 0, as the buffer holds
    const u32 id = (cluster << 8) | frame.ids[p * k_id_words + 2];
    words[p] = (u64{std::bit_cast<u32>(frame.depth[p])} << 32) | id;
  }
  return words;
}

// What the filter takes at every pixel, by the CPU.
Vector<EdgeWeights> weights_of(const CapturedFrame& frame) {
  ViewSet views;
  std::string error;
  REQUIRE_MESSAGE(views.build(ViewSetDesc{}, k_width, k_height, &error), error);
  views.update(looking().camera);
  REQUIRE(views.size() == 1);
  const EdgeView view = edge_view(views[0].clip_to_ray, k_width, k_height);
  REQUIRE(view.pitch_x > 0.0f);
  const Vector<u64> data = words_of(frame);
  const auto words = [&data](i32 x, i32 y) {
    return data[static_cast<u32>(y) * k_width + static_cast<u32>(x)];
  };
  Vector<EdgeWeights> out;
  out.resize(k_width * k_height);
  for (u32 y = 0; y < k_height; ++y)
    for (u32 x = 0; x < k_width; ++x)
      out[y * k_width + x] =
          edge_weights(view, words, static_cast<i32>(x), static_cast<i32>(y));
  return out;
}

bool shoot(Rig& rig, bool linear, CapturedFrame& out) {
  CaptureChannels channels;
  channels.color = !linear;
  channels.light = linear;
  channels.ids = true;
  channels.depth = true;
  return rig.renderer.capture(looking(), channels, out, &rig.error);
}

// Two pictures by what the rule does at each pixel.
struct Difference {
  u32 mixed = 0;  // pixels the rule mixes
  u32 moved = 0;  // of those, the ones of another code
  u32 stray = 0;  // left alone by the rule, and not the same bytes
};
Difference difference(const Vector<EdgeWeights>& weights, const CapturedFrame& a,
                      const CapturedFrame& b) {
  REQUIRE(a.color.size() == usize{k_width} * k_height * 4);
  REQUIRE(b.color.size() == a.color.size());
  Difference out;
  for (u32 p = 0; p < weights.size(); ++p) {
    bool same = true;
    for (u32 c = 0; c < 4; ++c)
      same = same && a.color[p * 4 + c] == b.color[p * 4 + c];
    const bool mixes = weights[p].sum() > 0.0f;
    out.mixed += mixes ? 1u : 0u;
    out.moved += mixes && !same ? 1u : 0u;
    out.stray += !mixes && !same ? 1u : 0u;
  }
  return out;
}

}  // namespace

TEST_CASE("edge filter: drawn, it changes the pixels its rule mixes and no other byte") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  CapturedFrame off;
  CapturedFrame on;
  {
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, false, false), rig.error);
    CHECK_FALSE(rig.resolved.edge_filter);
    CHECK(rig.renderer.frame_pass_count() == 0);
    // Through the linear image and the encode, as the filtered frame is drawn.
    REQUIRE_MESSAGE(rig.renderer.add_frame_pass(FramePassStage::AfterResolve, nothing, nullptr,
                                                "nothing", &rig.error),
                    rig.error);
    REQUIRE_MESSAGE(shoot(rig, false, off), rig.error);
    CHECK_FALSE(off.edge_filter);
  }
  {
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, true, false), rig.error);
    CHECK(rig.resolved.edge_filter);
    CHECK(rig.renderer.frame_pass_count() == 1);
    REQUIRE_MESSAGE(shoot(rig, false, on), rig.error);
    CHECK(on.edge_filter);
    // A debug view is drawn without frame passes: the switch is on and the frame is not filtered.
    FrameDesc normals = looking();
    normals.view_mode = static_cast<u32>(gfx::ResolveMode::Normals);
    CaptureChannels channels;
    channels.color = true;
    CapturedFrame debug;
    REQUIRE_MESSAGE(rig.renderer.capture(normals, channels, debug, &rig.error), rig.error);
    CHECK_FALSE(debug.edge_filter);
  }
  CHECK(on.ids == off.ids);
  CHECK(on.depth == off.depth);

  const Vector<EdgeWeights> weights = weights_of(off);
  const Difference d = difference(weights, on, off);
  MESSAGE("mixed " << d.mixed << " of " << weights.size() << " pixels, " << d.moved
                   << " of them another code; " << d.stray << " stray");
  REQUIRE(d.mixed > 0);
  CHECK(d.moved > 0);
  // The device's division is not the CPU's to the last bit, so an edge at a threshold may fall the
  // other way; one pixel in a thousand is room for that and for nothing else.
  CHECK(d.stray * 1000 <= weights.size());
}

// A display look draws the encode with a module of its own, in the place the filter's takes: with
// both on, each still has to do its work.
TEST_CASE("edge filter: with a display look on, both are drawn") {
  if (tunables::find("renderer.display.look") == nullptr) {
    MESSAGE("nothing to draw: this build has no renderer.display.look");
    return;
  }
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const auto draw = [&gpu](bool edges, const char* look, CapturedFrame& out) {
    const ScopedTunable looked("renderer.display.look", look);
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, edges, false), rig.error);
    REQUIRE_MESSAGE(shoot(rig, false, out), rig.error);
    CHECK(out.edge_filter == edges);
  };
  CapturedFrame look_alone;
  CapturedFrame filter_alone;
  CapturedFrame both;
  draw(false, "on", look_alone);
  draw(true, "off", filter_alone);
  draw(true, "on", both);
  const Vector<EdgeWeights> weights = weights_of(look_alone);
  const Difference filter = difference(weights, both, look_alone);
  const Difference look = difference(weights, both, filter_alone);
  MESSAGE("the filter moved " << filter.moved << " of " << filter.mixed << " mixed pixels and "
                              << filter.stray << " others; the look " << look.stray << " others");
  REQUIRE(filter.mixed > 0);
  CHECK(filter.moved > 0);
  CHECK(filter.stray * 1000 <= weights.size());
  CHECK(look.stray > 0);  // where the filter does nothing, so the look's alone
}

TEST_CASE("edge filter: the shader's mix is the CPU's, in the linear radiance") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  // With no white, and with one: the encode balances what was drawn and not the stand-in sky's
  // clear, so a silhouette against it is mixed from one side balanced and one side not.
  for (const char* white : {"off", "a"}) {
    CAPTURE(white);
    const ScopedTunable declared("renderer.display.white", white);
    CapturedFrame off;
    CapturedFrame on;
    {
      Rig rig;
      REQUIRE_MESSAGE(rig.build(gpu.device, false, true), rig.error);
      REQUIRE_MESSAGE(shoot(rig, true, off), rig.error);
    }
    {
      Rig rig;
      REQUIRE_MESSAGE(rig.build(gpu.device, true, true), rig.error);
      REQUIRE_MESSAGE(shoot(rig, true, on), rig.error);
      CHECK(on.edge_filter);
    }
    REQUIRE(off.light.size() == usize{k_width} * k_height * 3);
    REQUIRE(on.light.size() == off.light.size());

    const Vector<EdgeWeights> weights = weights_of(off);
    const auto empty = [&off](u32 p) { return off.ids[p * k_id_words + 1] == k_no_id; };
    u32 mixed = 0;
    u32 wrong = 0;
    u32 horizon = 0;        // mixed from a surface and the clear
    u32 horizon_wrong = 0;  // of those, the ones off the CPU's mix
    f64 worst = 0.0;
    for (u32 p = 0; p < weights.size(); ++p) {
      const EdgeWeights& w = weights[p];
      if (w.sum() > 0.0f) ++mixed;
      const bool against = (w.above > 0.0f && empty(p - k_width) != empty(p)) ||
                           (w.below > 0.0f && empty(p + k_width) != empty(p)) ||
                           (w.left > 0.0f && empty(p - 1) != empty(p)) ||
                           (w.right > 0.0f && empty(p + 1) != empty(p));
      bool within = true;
      for (u32 c = 0; c < 3; ++c) {
        const auto light = [&](u32 pixel) { return static_cast<f64>(off.light[pixel * 3 + c]); };
        f64 want = light(p) * (1.0 - static_cast<f64>(w.sum()));
        if (w.above > 0.0f) want += static_cast<f64>(w.above) * light(p - k_width);
        if (w.below > 0.0f) want += static_cast<f64>(w.below) * light(p + k_width);
        if (w.left > 0.0f) want += static_cast<f64>(w.left) * light(p - 1);
        if (w.right > 0.0f) want += static_cast<f64>(w.right) * light(p + 1);
        const f64 error = std::fabs(static_cast<f64>(on.light[p * 3 + c]) - want);
        // A half rounds to one part in 2,048; twice that, and a floor for the smallest values.
        if (error > want / 1024.0 + 1e-5) {
          within = false;
          worst = error > worst ? error : worst;
        }
      }
      if (!within) ++wrong;
      if (against) ++horizon;
      if (against && !within) ++horizon_wrong;
    }
    MESSAGE("white " << white << ": mixed " << mixed << " of " << weights.size() << " pixels; "
                     << wrong << " off the CPU's mix, worst by " << worst << "; " << horizon
                     << " against the sky, " << horizon_wrong << " of them off");
    REQUIRE(mixed > 0);
    CHECK(wrong * 1000 <= weights.size());  // edges at a threshold, as above
    // The horizon alone is too few pixels for the line above to see it wrong.
    REQUIRE(horizon > 0);
    CHECK(horizon_wrong * 10 <= horizon);
  }
}
