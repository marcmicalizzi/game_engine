// The edge filter drawn (roadmap R478; docs/subsystems/renderer.md, "The edge filter"), on any
// device with 64-bit buffer atomics:
//
//   1. **Off is the default frame, to the byte**, and registers nothing: held against the frame of
//      a renderer nobody told of the switch, which has no linear image and no encode. The ids and
//      the depth are the same words on and off: the filter changes the colour alone.
//   2. **A pixel the rule leaves alone is the same bytes** as the filter's own module draws with
//      nothing to mix (`no_edges`, below), dither and all. Of the pixels no edge is beside, none
//      may differ; of the others, only one whose answer hangs on a rounding (`hangs`, below). That
//      frame and the one the encode's own module draws are a code apart at most.
//   3. **A pixel it mixes is the CPU's mix** (edge_filter.h over the words the capture read back)
//      of the unfiltered linear picture's pixels, to a half float's precision: the shader's rule is
//      the CPU's, against the stand-in sky's clear too, which no white balances.
//   4. **A neighbour over the display's white is mixed as the white it is shown as.**
//   5. **A display look and the filter are both drawn**, in a build that has a look, and in the
//      order the pages give: the mix is of what the look shows, and not the look of a mix.
//
// The scene is hills under the stand-in sky, whose ridges against the sky and each other are the
// staircases; the cases fail if none of them is one.

#include "test_device.h"

#include <core/containers/vector.h>
#include <core/math/math.h>
#include <domain/gfx/device.h>
#include <domain/gfx/display.h>
#include <domain/gfx/look.h>
#include <domain/gfx/resources.h>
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

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <cstring>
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
  bool scrgb = false;  // an scRGB target where the picture is not the linear radiance

  // The settings are read inside, so the filter is on only if its tunable is while this runs.
  bool build(const gfx::Device& device, bool edges, bool linear, bool dither = true) {
    const ScopedTunable filter("renderer.edge_filter", edges ? "true" : "false");
    return load(device, linear, dither);
  }

  // The same with the switch as it stands: its default, where no scope sets it.
  bool load(const gfx::Device& device, bool linear, bool dither) {
    SceneDesc hills;
    hills.meshes.push_back("");
    hills.heightfield_grid = 65;
    hills.cache = false;
    if (!load_scene(hills, data, error)) return false;
    RenderSettings settings;
    settings.shadows = ShadowMode::Off;
    settings.dither = dither;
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
    } else if (scrgb) {
      rd.color_format = gfx::Format::R16G16B16A16Sfloat;
      rd.display = gfx::DisplayEncoding::ScRgb;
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

// A frame pass that draws nothing and names one factor for the encode to multiply the picture by,
// as the eye's adaptation does: host memory the CPU alone writes, so there is no read to declare.
struct Gain {
  const gfx::Device& device;
  gfx::BufferResource factor;
  Gain(const gfx::Device& on, f32 value) : device(on) {
    std::string error;
    REQUIRE_MESSAGE(
        gfx::create_buffer(device, sizeof(f32),
                           gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress, true,
                           factor, &error),
        error);
    std::memcpy(factor.mapped, &value, sizeof(value));
  }
  ~Gain() { gfx::destroy_buffer(device, factor); }
  Gain(const Gain&) = delete;
  Gain& operator=(const Gain&) = delete;
  static bool record(const FramePassContext& context, void* user, std::string*) {
    context.report->exposure_address = static_cast<const Gain*>(user)->factor.address;
    return true;
  }
};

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

// Whether `edge_between`'s answer for `p` and the pixel `step` beyond it **hangs on a rounding**:
// a comparison of floats so near its threshold that two devices may take it two ways. Everything
// else of the rule is integers. The rule's own quantities in doubles, against how far rounding can
// move them. An add or a product is correctly rounded with the direction left open, so it errs by
// under one unit in the last place (u = 2^-23), and may be fused, which errs by less, or
// reassociated (docs/experiments/exact-arithmetic-in-shaders.md, "What NoContraction promises, and
// what it does not"); a division errs by 2.5 units, a square root by its inverse square root's
// error (docs/experiments/water-step-on-the-card.md, "Division, the square root, the cube root"):
//
//   - a jump or a slope: a difference, a product and a quotient, 4.5 u of itself. The break's
//     comparison |J - S| - (1 + |S|) is then moved by 5.5 |J| + 11 |S| + 1 u at most; as much
//     again for the CPU's own is under 32 u (1 + |J| + |S|), 2^-18 of that sum;
//   - the crease's sine and cosine: with U and V one more than the two tangents' sizes, under
//     64 u (1 + |ga|)(1 + |gb|)(U^2 + V^2), and 2^-16 of that product with the CPU's own. The
//     crease's root may err by 30 units and stay inside.
//
// Reassociating the sums and products as they are written keeps every term inside those products.
// The one regrouping that would round at the depths' size (some 300 u here against the 32), J - S
// with its divisor taken out, the shader forbids: its differences are `exact_sub`'s
// (domain/gfx/shaders/exact.slang), which carry SPIR-V's NoContraction.
template <class Words>
bool hangs(const EdgeView& view, const Words& words, EdgePixel p, EdgePixel step) {
  const EdgePixel q = p + step;
  if (!edge_inside(view, p) || !edge_inside(view, q)) return false;
  const u64 a = words(p.x, p.y);
  const u64 b = words(q.x, q.y);
  if (a == 0 || b == 0 || edge_id(a) == edge_id(b)) return false;
  const auto beyond = [&](EdgePixel at) {
    return edge_inside(view, at) ? words(at.x, at.y) : u64{0};
  };
  const u64 a_out = beyond(p - step);
  const u64 b_out = beyond(q + step);
  const auto depth = [](u64 word) { return static_cast<f64>(edge_depth(word)); };
  const f64 u = static_cast<f64>(view.origin_x) + p.x * static_cast<f64>(view.pitch_x);
  const f64 v = static_cast<f64>(view.origin_y) + p.y * static_cast<f64>(view.pitch_y);
  const bool row = step.x != 0;
  const f64 pitch = static_cast<f64>(row ? view.pitch_x : view.pitch_y);
  const f64 along = (row ? u : v) + 0.5 * pitch;
  const f64 across = row ? v : u;

  const f64 da = depth(a);
  const f64 db = depth(b);
  const f64 unit = std::max(da, db) * pitch;
  const f64 jump = (db - da) / unit;
  // Over 0 the side misses the jump by enough for a break; within `room` of 0 it is not settled.
  const auto side = [&](f64 slope, f64& room) {
    room = (1.0 + std::fabs(jump) + std::fabs(slope)) / 262144.0;
    return std::fabs(jump - slope) - (static_cast<f64>(k_edge_break) + std::fabs(slope));
  };
  f64 room_a = 0.0;
  f64 room_b = 0.0;
  const f64 past_a = side(a_out != 0 ? (da - depth(a_out)) / unit : 0.0, room_a);
  const f64 past_b = side(b_out != 0 ? (depth(b_out) - db) / unit : 0.0, room_b);
  if (past_a > room_a && past_b > room_b) return false;     // a break on any device
  if (past_a >= -room_a && past_b >= -room_b) return true;  // one on some
  if (a_out == 0 || b_out == 0) return false;
  if (edge_id(a_out) != edge_id(a) || edge_id(b_out) != edge_id(b)) return false;
  const f64 ga = (da - depth(a_out)) / (da * pitch);
  const f64 gb = (depth(b_out) - db) / (db * pitch);
  const f64 stretch = 1.0 + across * across;
  const f64 cosine = (1.0 - ga * along) * (1.0 - gb * along) + ga * gb * stretch;
  const f64 sine = std::fabs(ga - gb) * std::sqrt(stretch);
  const f64 wide = 1.0 + std::fabs(along);
  const f64 high = 1.0 + std::fabs(across);
  const f64 room =
      (1.0 + std::fabs(ga)) * (1.0 + std::fabs(gb)) * (wide * wide + high * high) / 65536.0;
  // The sine is never under 0, so a cosine that is leaves this over 0 too: the one comparison.
  return std::fabs(sine - static_cast<f64>(k_edge_crease) * cosine) <= room;
}

// What the rule does at a pixel, by the CPU, and what may be asked of a device there.
struct Verdict {
  EdgeWeights weights;
  // Its neighbours in the view all hold its own id, or are empty as it is: no edge is beside it,
  // and integers alone say so.
  bool alone = false;
  // Its answer hangs on a rounding: one of its four sides, or an edge the walk along one of them
  // reads, does.
  bool hanging = false;
  // Its two axes have as much to give to within the areas' own rounding, so a device may answer
  // with the rows, with the columns or with half of each, and with nothing else.
  bool tied = false;
  EdgeWeights ties[3];
};

Vector<Verdict> judge(const CapturedFrame& frame) {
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
  const EdgePixel across{1, 0};
  const EdgePixel down{0, 1};
  const auto side_in_doubt = [&](EdgePixel from, EdgePixel step, EdgePixel along) {
    if (hangs(view, words, from, step)) return true;
    if (edge_at(view, words, from, step) == EdgeKind::None) return false;
    for (i32 i = -k_edge_reach; i <= k_edge_reach; ++i) {
      for (i32 j = -1; j <= 1; ++j) {
        const EdgePixel at{from.x + i * along.x + j * step.x, from.y + i * along.y + j * step.y};
        if (hangs(view, words, at, step)) return true;
      }
    }
    return false;
  };
  Vector<Verdict> out;
  out.resize(k_width * k_height);
  for (u32 y = 0; y < k_height; ++y) {
    for (u32 x = 0; x < k_width; ++x) {
      const EdgePixel p{static_cast<i32>(x), static_cast<i32>(y)};
      const u64 own = words(p.x, p.y);
      const auto same = [&](EdgePixel q) {
        if (!edge_inside(view, q)) return true;
        const u64 other = words(q.x, q.y);
        return (own == 0) == (other == 0) && edge_id(own) == edge_id(other);
      };
      Verdict& verdict = out[y * k_width + x];
      verdict.weights = edge_weights(view, words, p.x, p.y);
      verdict.alone = same(p - across) && same(p + across) && same(p - down) && same(p + down);
      verdict.hanging = side_in_doubt(p - down, down, across) || side_in_doubt(p, down, across) ||
                        side_in_doubt(p - across, across, down) || side_in_doubt(p, across, down);
      EdgeWeights rows;
      rows.above = edge_side(view, words, p - down, down, across).second;
      rows.below = edge_side(view, words, p, down, across).first;
      EdgeWeights columns;
      columns.left = edge_side(view, words, p - across, across, down).second;
      columns.right = edge_side(view, words, p, across, down).first;
      verdict.tied =
          rows.sum() > 0.0f && std::fabs(rows.sum() - columns.sum()) <= 1.0f / 65536.0f;
      rows = edge_choose(rows);
      columns = edge_choose(columns);
      verdict.ties[0] = rows;
      verdict.ties[1] = columns;
      verdict.ties[2] = EdgeWeights{0.5f * rows.above, 0.5f * rows.below, 0.5f * columns.left,
                                    0.5f * columns.right};
    }
  }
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
  u32 alone = 0;          // pixels no edge is beside
  u32 alone_moved = 0;    // of those, the ones not the same bytes
  u32 mixed = 0;          // pixels the rule mixes
  u32 moved = 0;          // of those, the ones of another code
  u32 stray = 0;          // pixels the rule does not mix, and not the same bytes
  u32 stray_settled = 0;  // of those, the ones whose answer hangs on no rounding
};
Difference difference(const Vector<Verdict>& verdicts, const CapturedFrame& a,
                      const CapturedFrame& b) {
  REQUIRE(a.color.size() == usize{k_width} * k_height * 4);
  REQUIRE(b.color.size() == a.color.size());
  Difference out;
  for (u32 p = 0; p < verdicts.size(); ++p) {
    bool same = true;
    for (u32 c = 0; c < 4; ++c)
      same = same && a.color[p * 4 + c] == b.color[p * 4 + c];
    const Verdict& verdict = verdicts[p];
    const bool mixes = verdict.weights.sum() > 0.0f;
    out.alone += verdict.alone ? 1u : 0u;
    out.alone_moved += verdict.alone && !same ? 1u : 0u;
    out.mixed += mixes ? 1u : 0u;
    out.moved += mixes && !same ? 1u : 0u;
    out.stray += !mixes && !same ? 1u : 0u;
    out.stray_settled += !mixes && !same && !verdict.hanging ? 1u : 0u;
  }
  return out;
}

// How many pixels are in doubt, for a MESSAGE. The words alone decide it, so no device's rounding
// raises it: some 300 of this view, nearly all of them ties. Many more is another picture than the
// one this was written for (the filter's page, "The stage's limits").
std::string doubts(const Vector<Verdict>& verdicts) {
  u32 hanging = 0;
  u32 tied = 0;
  for (const Verdict& verdict : verdicts) {
    hanging += verdict.hanging ? 1u : 0u;
    tied += verdict.tied && !verdict.hanging ? 1u : 0u;
  }
  return std::to_string(hanging) + " in doubt by a rounding and " + std::to_string(tied) +
         " by a tie";
}

// Takes the filter's block back from the encode, so the frame is drawn by the filter's own module
// with nothing to mix. Two modules of one text may round a value at a code's edge two ways
// (docs/experiments/exact-arithmetic-in-shaders.md, "What claims to be exact"), so only this frame
// can be asked for the same bytes. At `Exposure`, where the filter is registered at the load: a
// stage's passes run in the order registered, so this one runs after it.
//
// **What this rests on**: the driver compiling the encode's tail once for both ways into it. One
// that compiled it twice in the one pipeline, and rounded the two copies differently, could change
// a pixel with no edge beside it and break no rule.
bool no_edges(const FramePassContext& context, void*, std::string*) {
  context.report->edges_address = 0;
  return true;
}
bool shoot_unmixed(Rig& rig, CapturedFrame& out) {
  return rig.renderer.add_frame_pass(FramePassStage::Exposure, no_edges, nullptr, "no edges",
                                     &rig.error) &&
         shoot(rig, false, out);
}

// The filter against its own module with nothing to mix: **no pixel without an edge beside it may
// differ**, not one, and of the rest that the rule leaves alone only one whose answer hangs on a
// rounding.
void hold_to_the_rule(const Vector<Verdict>& verdicts, const Difference& d) {
  MESSAGE("mixed " << d.mixed << " of " << verdicts.size() << " pixels, " << d.moved
                   << " of them another code; no edge beside " << d.alone << ", " << d.alone_moved
                   << " of them changed; not mixed and changed " << d.stray << ", "
                   << d.stray_settled << " of them settled; " << doubts(verdicts));
  REQUIRE(d.alone > 0);
  CHECK(d.alone_moved == 0);
  CHECK(d.stray_settled == 0);
  REQUIRE(d.mixed > 0);
  CHECK(d.moved > 0);
}

}  // namespace

// The default frame is encoded by the resolve, with no linear image and no encode between, and off
// has to be that frame and no other module's. A filtered renderer is drawn between the two, so what
// it might leave behind on the device or in the switch would show.
TEST_CASE("edge filter: off is the default frame, to the byte") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  CapturedFrame by_default;
  CapturedFrame filtered;
  CapturedFrame off;
  // Drawn by the resolve alone: no frame pass and no encode of any name.
  const auto resolved_alone = [](const Rig& rig) {
    CHECK_FALSE(rig.resolved.edge_filter);
    CHECK(rig.renderer.frame_pass_count() == 0);
    u32 encodes = 0;
    for (const ScenePipeline& p : rig.renderer.pipeline_list())
      encodes += p.shader.find("frame_encode") != std::string::npos ? 1u : 0u;
    CHECK(encodes == 0);
  };
  {
    Rig rig;
    REQUIRE_MESSAGE(rig.load(gpu.device, false, true), rig.error);
    resolved_alone(rig);
    REQUIRE_MESSAGE(shoot(rig, false, by_default), rig.error);
  }
  {
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, true, false), rig.error);
    REQUIRE_MESSAGE(shoot(rig, false, filtered), rig.error);
    CHECK(filtered.edge_filter);
  }
  {
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, false, false), rig.error);
    resolved_alone(rig);
    REQUIRE_MESSAGE(shoot(rig, false, off), rig.error);
    CHECK_FALSE(off.edge_filter);
  }
  REQUIRE(by_default.color.size() == usize{k_width} * k_height * 4);
  CHECK(off.color == by_default.color);
  CHECK(off.ids == by_default.ids);
  CHECK(off.depth == by_default.depth);
  CHECK_FALSE(filtered.color == by_default.color);  // and the filter's is another picture
}

TEST_CASE("edge filter: drawn, it changes the pixels its rule mixes and no other byte") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  CapturedFrame off;    // the encode's own module
  CapturedFrame on;     // the filter's
  CapturedFrame plain;  // the filter's with nothing to mix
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
    CHECK_FALSE(rig.renderer.edge_filtered());
  }
  {
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, true, false), rig.error);
    CHECK(rig.resolved.edge_filter);
    CHECK(rig.renderer.frame_pass_count() == 1);
    REQUIRE_MESSAGE(shoot(rig, false, on), rig.error);
    CHECK(on.edge_filter);
    CHECK(rig.renderer.edge_filtered());
    // The same frame twice is the same bytes.
    CapturedFrame again;
    REQUIRE_MESSAGE(shoot(rig, false, again), rig.error);
    CHECK(again.color == on.color);
    // A debug view is drawn without frame passes: the switch is on and the frame is not filtered.
    FrameDesc normals = looking();
    normals.view_mode = static_cast<u32>(gfx::ResolveMode::Normals);
    CaptureChannels channels;
    channels.color = true;
    CapturedFrame debug;
    REQUIRE_MESSAGE(rig.renderer.capture(normals, channels, debug, &rig.error), rig.error);
    CHECK_FALSE(debug.edge_filter);
    CHECK_FALSE(rig.renderer.edge_filtered());
    REQUIRE_MESSAGE(shoot_unmixed(rig, plain), rig.error);
  }
  CHECK(on.ids == off.ids);
  CHECK(on.depth == off.depth);
  CHECK(plain.ids == on.ids);
  CHECK(plain.depth == on.depth);
  const Vector<Verdict> verdicts = judge(off);
  hold_to_the_rule(verdicts, difference(verdicts, on, plain));

  // The two modules' frames with nothing mixed in either: the same text, so a code apart at most.
  REQUIRE(plain.color.size() == off.color.size());
  u32 differ = 0;
  i32 worst = 0;
  for (u32 i = 0; i < off.color.size(); ++i) {
    const i32 apart = std::abs(static_cast<i32>(plain.color[i]) - static_cast<i32>(off.color[i]));
    differ += apart != 0 ? 1u : 0u;
    worst = std::max(worst, apart);
  }
  MESSAGE("nothing to mix against no filter: " << differ << " of " << off.color.size()
                                               << " channels differ, worst " << worst);
  CHECK(worst <= 1);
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
  // `unmixed`: the same renderer's frame with nothing to mix.
  const auto draw = [&gpu](const char* look, CapturedFrame& out, CapturedFrame& unmixed) {
    const ScopedTunable looked("renderer.display.look", look);
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, true, false), rig.error);
    REQUIRE_MESSAGE(shoot(rig, false, out), rig.error);
    CHECK(out.edge_filter);
    REQUIRE_MESSAGE(shoot_unmixed(rig, unmixed), rig.error);
  };
  CapturedFrame filter_alone;
  CapturedFrame neither;
  CapturedFrame both;
  CapturedFrame look_alone;
  draw("off", filter_alone, neither);
  draw("on", both, look_alone);
  const Vector<Verdict> verdicts = judge(look_alone);
  hold_to_the_rule(verdicts, difference(verdicts, both, look_alone));
  // Where the filter does nothing, so the look's alone.
  const Difference look = difference(verdicts, both, filter_alone);
  MESSAGE("the look changes " << look.alone_moved << " of the " << look.alone
                              << " pixels no edge is beside");
  CHECK(look.alone_moved > 0);
}

// The two together against each alone, and the order of them. An scRGB target is half floats, so
// the light captured from it is the look's own output over paper white with no code between: with
// both on, a pixel is the CPU's mix of the picture the look draws alone, and one no edge is beside
// is that picture's. Had the mix come first the picture would be the look of the mixed radiance,
// which the case works out from the linear light and has to find another picture before it holds
// anything.
//
// **The stand-in sky's clear is mixed from the linear image's**, for no look is on it. It is kept
// as a half float twice, in the linear image at its own light and in the target at 200 / 80 of it,
// and the two round apart. The shader mixes the first, and a pixel it does not mix keeps the
// second, so the case reads each where the shader does and holds the two to each other by
// themselves.
TEST_CASE("edge filter: a display look tones each pixel before the mix") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const auto draw = [&gpu](bool look, bool edges, bool linear, CapturedFrame& out) {
    const ScopedTunable looked("renderer.display.look", look ? "on" : "off");
    Rig rig;
    rig.scrgb = !linear;
    REQUIRE_MESSAGE(rig.build(gpu.device, edges, linear, false), rig.error);
    REQUIRE(rig.resolved.look == look);
    REQUIRE(rig.resolved.edge_filter == edges);
    REQUIRE_MESSAGE(shoot(rig, true, out), rig.error);
    REQUIRE(out.edge_filter == edges);
    REQUIRE(out.light.size() == usize{k_width} * k_height * 3);
  };
  CapturedFrame radiance;  // neither, and no display's curve
  CapturedFrame look_alone;
  CapturedFrame filter_alone;
  CapturedFrame both;
  draw(false, false, true, radiance);
  draw(true, false, false, look_alone);
  draw(false, true, false, filter_alone);
  draw(true, true, false, both);
  REQUIRE(both.ids == look_alone.ids);
  REQUIRE(both.depth == look_alone.depth);
  REQUIRE(radiance.ids == look_alone.ids);

  const gfx::LookTerms terms = gfx::look_terms(gfx::LookNumbers{});
  const f32 ceiling = gfx::k_default_peak_nits / gfx::k_default_paper_white_nits;
  const auto empty = [&look_alone](u32 p) { return look_alone.ids[p * k_id_words + 1] == k_no_id; };
  // Whether the clear is in a pixel's mix: the pixel itself is empty, or one it takes from is.
  const auto takes_clear = [&empty](const EdgeWeights& w, u32 p) {
    return w.sum() > 0.0f &&
           (empty(p) || (w.above > 0.0f && empty(p - k_width)) ||
            (w.below > 0.0f && empty(p + k_width)) || (w.left > 0.0f && empty(p - 1)) ||
            (w.right > 0.0f && empty(p + 1)));
  };
  // The pixel and its neighbours' shares of one picture's light. In a mix the clear is the linear
  // image's, whose bits `radiance` holds: its target is the same format, cleared to the same light.
  const auto mixed = [&radiance, &empty](const CapturedFrame& from, const EdgeWeights& w, u32 p,
                                         f64 out[3]) {
    const bool mixes = w.sum() > 0.0f;
    for (u32 c = 0; c < 3; ++c) {
      const auto light = [&](u32 pixel) {
        const CapturedFrame& held = mixes && empty(pixel) ? radiance : from;
        return static_cast<f64>(held.light[pixel * 3 + c]);
      };
      out[c] = light(p) * (1.0 - static_cast<f64>(w.sum()));
      if (w.above > 0.0f) out[c] += static_cast<f64>(w.above) * light(p - k_width);
      if (w.below > 0.0f) out[c] += static_cast<f64>(w.below) * light(p + k_width);
      if (w.left > 0.0f) out[c] += static_cast<f64>(w.left) * light(p - 1);
      if (w.right > 0.0f) out[c] += static_cast<f64>(w.right) * light(p + 1);
    }
  };
  // How far a light is from the one wanted, past two stores to a half float: the bound of the
  // linear radiance's case, below. The two are a surface's in the look's own picture, which the
  // shader's tap has not been through, and the mixed pixel's. The clear's tap adds none, since both
  // sides read the same half ("a mix with the clear reads the half the shader reads",
  // edge_filter_tests.cpp, has the arithmetic).
  const auto apart = [](const f64 got[3], const f64 want[3]) {
    f64 most = 0.0;
    for (u32 c = 0; c < 3; ++c) {
      const f64 error = std::fabs(got[c] - want[c]);
      if (error > want[c] / 1024.0 + 1e-5) most = std::max(most, error);
    }
    return most;
  };
  const auto at = [](const CapturedFrame& from, u32 p, f64 out[3]) {
    for (u32 c = 0; c < 3; ++c)
      out[c] = static_cast<f64>(from.light[p * 3 + c]);
  };

  // **The clear as the target shows it** is the clear the taps read, neither exposed, balanced nor
  // toned: one light stored twice, at its own scale and at 200 / 80 of it. A half's last place is
  // 2^(e-10) for a value in [2^e, 2^(e+1)), so at most 1 / 1,024 of the value at either scale. A
  // store to the nearest errs by half a place, so two by 1 / 1,024 of the light between them; one
  // that cuts falls short by under a place, both the same way, so the two are under 1 / 1,024 apart
  // again. (Both are one format's clear, so a card does both alike.) The floor takes the bound's
  // being a part of the stored light and not of the true one, under 2^-20 of it, and the scaling's
  // own rounding. That is `apart`'s bound, reached another way.
  u32 skies = 0;
  u32 clear_off = 0;
  f64 clear_most = 0.0;
  for (u32 p = 0; p < k_width * k_height; ++p) {
    if (!empty(p)) continue;
    ++skies;
    f64 read[3];
    f64 kept[3];
    at(radiance, p, read);
    at(look_alone, p, kept);
    clear_off += apart(read, kept) > 0.0 ? 1u : 0u;
    for (u32 c = 0; c < 3; ++c)
      clear_most = std::max(clear_most, std::fabs(read[c] - kept[c]));
  }

  const Vector<Verdict> verdicts = judge(look_alone);
  u32 settled = 0;        // mixed, and the answer hangs on no rounding and no tie
  u32 other_order = 0;    // of those, the ones the look of the mix would show another light
  u32 against = 0;        // mixed with the clear, and the answer hangs on no rounding
  u32 wrong = 0;          // off the CPU's mix of the look's own picture
  u32 wrong_settled = 0;  // of those, the ones that hang on no rounding
  u32 wrong_clear = 0;    // off the mix, and the clear is in it
  u32 smoothed = 0;       // settled, and not the light the look alone draws
  u32 alone = 0;          // pixels no edge is beside
  u32 toned = 0;          // of those, the ones not the light the filter alone draws
  f64 worst = 0.0;
  for (u32 p = 0; p < verdicts.size(); ++p) {
    const Verdict& verdict = verdicts[p];
    f64 got[3];
    f64 want[3];
    f64 other[3];
    at(both, p, got);
    mixed(look_alone, verdict.weights, p, want);
    f64 miss = apart(got, want);
    // A tied pixel is held to one of its three answers, any one, for all its channels.
    for (u32 k = 0; k < 3 && verdict.tied && miss > 0.0; ++k) {
      mixed(look_alone, verdict.ties[k], p, other);
      miss = std::min(miss, apart(got, other));
    }
    worst = std::max(worst, miss);
    wrong += miss > 0.0 ? 1u : 0u;
    wrong_settled += miss > 0.0 && !verdict.hanging ? 1u : 0u;
    const bool clear_in = takes_clear(verdict.weights, p);
    wrong_clear += miss > 0.0 && clear_in ? 1u : 0u;
    against += clear_in && !verdict.hanging ? 1u : 0u;
    if (verdict.alone) {
      ++alone;
      at(filter_alone, p, other);
      toned += apart(got, other) > 0.0 ? 1u : 0u;
    }
    if (verdict.weights.sum() <= 0.0f || verdict.hanging || verdict.tied) continue;
    ++settled;
    at(look_alone, p, other);
    smoothed += apart(got, other) > 0.0 ? 1u : 0u;
    f64 light[3];
    mixed(radiance, verdict.weights, p, light);
    const f32 exposed[3] = {static_cast<f32>(light[0]), static_cast<f32>(light[1]),
                            static_cast<f32>(light[2])};
    f32 shown[3];
    gfx::look_tone(exposed, ceiling, terms, shown);
    for (u32 c = 0; c < 3; ++c)
      other[c] = static_cast<f64>(shown[c]);
    other_order += apart(other, want) > 0.0 ? 1u : 0u;
  }
  MESSAGE("mixed and settled " << settled << " of " << verdicts.size() << " pixels, " << other_order
                               << " of them another light were the mix first; off the mix of the "
                               << "look's picture " << wrong << ", " << wrong_settled
                               << " of them settled, worst by " << worst << "; the filter moves "
                               << smoothed << " under the look, and the look " << toned
                               << " of the " << alone << " pixels no edge is beside; "
                               << doubts(verdicts));
  // Off pixels that all have the clear in their mix point at how it is kept; others, at the rule,
  // the look or the order.
  MESSAGE("of the " << wrong << " off, " << wrong_clear << " have the clear in their mix, as "
                    << against << " mixed pixels have; the target's clear is off the linear one at "
                    << clear_off << " of " << skies << " empty pixels, at most "
                    << clear_most << " apart");
  REQUIRE(settled > 0);
  REQUIRE(other_order > 0);  // the two orders are two pictures here
  REQUIRE(alone > 0);
  REQUIRE(against > 0);
  REQUIRE(skies > 0);
  CHECK(clear_off == 0);
  CHECK(wrong_settled == 0);
  CHECK(smoothed > 0);
  CHECK(toned > 0);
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

    const Vector<Verdict> verdicts = judge(off);
    const auto empty = [&off](u32 p) { return off.ids[p * k_id_words + 1] == k_no_id; };
    u32 settled = 0;        // mixed, and the answer hangs on no rounding
    u32 horizon = 0;        // of those, the ones mixed from a surface and the clear
    u32 wrong = 0;          // off the CPU's mix
    u32 wrong_settled = 0;  // of those, the ones that hang on no rounding
    f64 worst = 0.0;
    for (u32 p = 0; p < verdicts.size(); ++p) {
      const EdgeWeights& w = verdicts[p].weights;
      const bool against = (w.above > 0.0f && empty(p - k_width) != empty(p)) ||
                           (w.below > 0.0f && empty(p + k_width) != empty(p)) ||
                           (w.left > 0.0f && empty(p - 1) != empty(p)) ||
                           (w.right > 0.0f && empty(p + 1) != empty(p));
      // How far the pixel is off the mix by `shares`, in the channel worst off; 0 where all three
      // are within the stores' rounding.
      const auto missed = [&](const EdgeWeights& shares) {
        f64 most = 0.0;
        for (u32 c = 0; c < 3; ++c) {
          const auto light = [&](u32 pixel) { return static_cast<f64>(off.light[pixel * 3 + c]); };
          f64 want = light(p) * (1.0 - static_cast<f64>(shares.sum()));
          if (shares.above > 0.0f) want += static_cast<f64>(shares.above) * light(p - k_width);
          if (shares.below > 0.0f) want += static_cast<f64>(shares.below) * light(p + k_width);
          if (shares.left > 0.0f) want += static_cast<f64>(shares.left) * light(p - 1);
          if (shares.right > 0.0f) want += static_cast<f64>(shares.right) * light(p + 1);
          const f64 error = std::fabs(static_cast<f64>(on.light[p * 3 + c]) - want);
          // Two stores to a half, the unfiltered picture's and this one's: each rounds by one part
          // in 2,048, or cuts by up to one in 1,024 and then both the same way. The floor is the
          // areas' and the smallest values' rounding.
          if (error > want / 1024.0 + 1e-5) most = std::max(most, error);
        }
        return most;
      };
      // A tied pixel is held to one of its three answers, any one, for all its channels.
      f64 miss = missed(w);
      for (u32 k = 0; k < 3 && verdicts[p].tied && miss > 0.0; ++k)
        miss = std::min(miss, missed(verdicts[p].ties[k]));
      const bool within = !(miss > 0.0);
      worst = std::max(worst, miss);
      const bool sure = !verdicts[p].hanging;
      settled += w.sum() > 0.0f && sure ? 1u : 0u;
      horizon += against && sure ? 1u : 0u;
      wrong += within ? 0u : 1u;
      wrong_settled += !within && sure ? 1u : 0u;
    }
    MESSAGE("white " << white << ": mixed and settled " << settled << " of " << verdicts.size()
                     << " pixels, " << horizon << " of them against the sky; off the CPU's mix "
                     << wrong << ", " << wrong_settled << " of them settled, worst by " << worst
                     << "; " << doubts(verdicts));
    REQUIRE(settled > 0);
    REQUIRE(horizon > 0);
    CHECK(wrong_settled == 0);
  }
}

// What a pixel shows is never over the display's white, so a share of a neighbour is a share of
// that white and not of the light behind it. With no sky the curve is the identity and only the
// store clips, after the mix: a tap has to clip by itself. The picture is multiplied by eight so
// that the ground stands over white and the clear beside it, which nothing multiplies, does not.
TEST_CASE("edge filter: a tap over white is mixed as white") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  Gain gain(gpu.device, 8.0f);
  CapturedFrame light;
  CapturedFrame shown;
  {
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, false, true), rig.error);
    REQUIRE_MESSAGE(
        rig.renderer.add_frame_pass(FramePassStage::Exposure, Gain::record, &gain, "gain",
                                    &rig.error),
        rig.error);
    REQUIRE_MESSAGE(shoot(rig, true, light), rig.error);
  }
  {
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, true, false, false), rig.error);
    REQUIRE_MESSAGE(
        rig.renderer.add_frame_pass(FramePassStage::Exposure, Gain::record, &gain, "gain",
                                    &rig.error),
        rig.error);
    REQUIRE_MESSAGE(shoot(rig, false, shown), rig.error);
    CHECK(shown.edge_filter);
  }
  REQUIRE(light.light.size() == usize{k_width} * k_height * 3);
  REQUIRE(shown.color.size() == usize{k_width} * k_height * 4);
  CHECK(shown.ids == light.ids);

  const Vector<Verdict> verdicts = judge(light);
  const auto code = [](f64 value) {
    return static_cast<i32>(gfx::display_code(static_cast<f32>(std::pow(value, 1.0 / 2.2)), 255));
  };
  u32 over = 0;   // values a mix of unclipped light would show as another code
  u32 wrong = 0;  // values more than a code from the clipped mix
  i32 worst = 0;
  for (u32 p = 0; p < verdicts.size(); ++p) {
    const EdgeWeights& w = verdicts[p].weights;
    if (!(w.sum() > 0.0f) || verdicts[p].hanging || verdicts[p].tied) continue;
    for (u32 c = 0; c < 3; ++c) {
      const auto mix = [&](f64 most) {
        const auto tap = [&](u32 pixel) {
          return std::min(static_cast<f64>(light.light[pixel * 3 + c]), most);
        };
        f64 sum = tap(p) * (1.0 - static_cast<f64>(w.sum()));
        if (w.above > 0.0f) sum += static_cast<f64>(w.above) * tap(p - k_width);
        if (w.below > 0.0f) sum += static_cast<f64>(w.below) * tap(p + k_width);
        if (w.left > 0.0f) sum += static_cast<f64>(w.left) * tap(p - 1);
        if (w.right > 0.0f) sum += static_cast<f64>(w.right) * tap(p + 1);
        return code(sum);
      };
      const i32 want = mix(1.0);
      over += mix(1e9) > want + 2 ? 1u : 0u;
      // The half's rounding is under a tenth of a code, so it moves a value over one edge at most.
      const i32 off_by = std::abs(static_cast<i32>(shown.color[p * 4 + c]) - want);
      wrong += off_by > 1 ? 1u : 0u;
      worst = std::max(worst, off_by);
    }
  }
  MESSAGE(over << " values the clip moves; " << wrong << " off the clipped mix, worst by "
               << worst << " codes");
  REQUIRE(over > 0);
  CHECK(wrong == 0);
}
