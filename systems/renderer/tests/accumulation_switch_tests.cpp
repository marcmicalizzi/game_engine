// The accumulation switched on and off in a running renderer (roadmap R496;
// docs/subsystems/renderer.md, "The accumulation switched in play").
//
// **What is held.** With no device: `accumulation_on` gives, field for field, what a load that
// asked for the accumulation resolves to. On a card: from the switch on, a renderer draws what one
// loaded that way draws, to the byte, and the device holds as much as it does for that one; what
// the device refuses at a switch leaves off drawn and is had by asking again; a settled frame on
// either side allocates nothing; and a renderer nobody asks is the renderer it was.
#include "test_device.h"

#include <core/containers/vector.h>
#include <core/math/math.h>
#include <core/math/world.h>
#include <core/memory/memory.h>
#include <domain/gfx/device.h>
#include <domain/gfx/device_memory.h>
#include <domain/gfx/memory_refusal.h>
#include <domain/gfx/resources.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/accumulation_off.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/view_set.h>

#include <doctest/doctest.h>

#include <cstring>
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
    REQUIRE_MESSAGE(tunable != nullptr, std::string(name));
    tunable->append_value(previous);
    REQUIRE(tunable->set_from_text(value));
  }
  ~ScopedTunable() {
    if (tunable != nullptr) (void)tunable->set_from_text(previous);
  }
};

constexpr const char* k_mode = "renderer.reconstruction.accumulation";

// The ground alone, the ground deformed (a second pool), or the ground under a traced sun.
enum class Kind : u8 { plain, deformed, traced };

struct Rig {
  SceneData data;
  ResolvedSettings resolved;
  GpuScene scene;
  SceneRenderer renderer;
  std::string error;
  bool available = true;

  bool build(const gfx::Device& device, Kind kind, const char* mode,
             RasterMode raster = RasterMode::Hardware) {
    const ScopedTunable accumulation(k_mode, mode);  // read here, at the load, and no later
    SceneDesc desc;
    desc.meshes.push_back("");
    if (!load_scene(desc, data, error)) return false;
    RenderSettings settings;
    settings.raster = raster;
    settings.shadows = kind == Kind::traced ? ShadowMode::RayTraced : ShadowMode::Off;
    settings.dither = false;
    if (kind == Kind::deformed) {
      settings.deform = true;
      settings.deform_kind = gfx::k_deform_wave;
      settings.deform_amplitude = 0.04f;
    }
    resolve_settings(settings, device.features(), &data, resolved);
    const RenderAvailability availability = check_availability(resolved, device.features());
    if (availability != RenderAvailability::Ok || (kind == Kind::traced && !resolved.shadows)) {
      available = false;
      error = availability != RenderAvailability::Ok ? unavailable_reason(availability, device)
                                                     : "the device traces no shadow rays";
      return false;
    }
    if (!scene.create(device, data, resolved, &error)) return false;
    SceneRenderer::Desc rd;
    rd.accumulation_budget = renderer_test::unstated_budget();
    rd.width = 256;
    rd.height = 144;
    rd.frames_in_flight = 2;
    return renderer.create(device, scene, resolved, rd, &error);
  }

  FrameDesc frame(u32 index) const {
    FrameDesc out;
    out.camera = orbit_camera_at(data.center, data.radius, 22.0f, 0.4f, k_orbit_pitch);
    out.frame_index = index;
    if (index >= 3) out.camera.position += DVec3{static_cast<f64>(data.radius) * 0.01, 0.0, 0.0};
    return out;
  }

  // Five frames with no reset asked for, so a history a switch left behind would be drawn, and the
  // camera moved before the last two.
  bool draw(Vector<CapturedFrame>& out) {
    CaptureChannels channels;
    channels.ids = true;
    out.resize(5);
    for (u32 i = 0; i < out.size(); ++i) {
      if (!renderer.capture(frame(i), channels, out[i], &error)) return false;
    }
    return true;
  }

  // A switch asked for and its pipelines waited for: the next frame drawn is the other side's.
  bool ask(bool on) {
    if (!renderer.request_accumulation(on, &error)) return false;
    renderer.finish_accumulation_switch();
    return true;
  }
};

struct Held {
  u32 count = 0;
  u64 bytes = 0;
  bool operator==(const Held&) const = default;
};

Held held_by(const gfx::Device& device) {
  gfx::DeviceMemoryReport report;
  REQUIRE(gfx::device_memory_report(device, report));
  return Held{report.allocation_count,
              report.device_local_allocation_bytes + report.host_allocation_bytes};
}

template <class T>
bool same_bytes(const Vector<T>& a, const Vector<T>& b) {
  return a.size() == b.size() && !a.empty() &&
         std::memcmp(a.data(), b.data(), a.size() * sizeof(T)) == 0;
}

void check_same_pictures(const Vector<CapturedFrame>& drawn, const Vector<CapturedFrame>& wanted) {
  REQUIRE(drawn.size() == wanted.size());
  for (u32 i = 0; i < drawn.size(); ++i) {
    CAPTURE(i);
    CHECK(same_bytes(drawn[i].color, wanted[i].color));
    CHECK(same_bytes(drawn[i].ids, wanted[i].ids));
  }
}

// What a renderer loaded each way draws, and what the device holds once it has drawn.
struct Loaded {
  Vector<CapturedFrame> frames;
  Held held;
  u32 zones = 0;
};

// False where the device draws no such scene, with why in `why`.
bool load(const gfx::Device& device, Kind kind, const char* mode, Loaded& out, std::string& why) {
  Rig rig;
  const bool built = rig.build(device, kind, mode);
  why = rig.error;
  if (!rig.available) return false;
  REQUIRE_MESSAGE(built, rig.error);
  REQUIRE_MESSAGE(rig.draw(out.frames), rig.error);
  out.held = held_by(device);
  out.zones = rig.renderer.stats().timer.capacity;
  return true;
}

}  // namespace

// Fails with a field `accumulation_on` leaves behind or sets where `resolve_settings` refuses it.
TEST_CASE("accumulation switch: on is what a load that asked resolves to") {
  gfx::DeviceFeatures features;
  features.mesh_shader = true;
  features.buffer_int64_atomics = true;
  features.ray_query = true;
  features.acceleration_structure = true;
  features.cluster_acceleration_structure = true;
  const auto resolve = [&features](ShadowMode shadows) {
    RenderSettings settings;
    settings.raster = RasterMode::Hardware;
    settings.shadows = shadows;
    ResolvedSettings resolved;
    resolve_settings(settings, features, nullptr, resolved);
    return resolved;
  };
  const ScopedTunable sun_pass("renderer.shadow.sun_pass", "true");
  const ScopedTunable alternate("renderer.shadow.sun_alternate", "true");
  const ScopedTunable turn("renderer.reconstruction.fade_turn", "true");
  for (const char* inputs_asked : {"false", "true"}) {
    for (const char* moments_asked : {"0", "3"}) {  // the second refuses the alternating ray
      for (const ShadowMode shadows : {ShadowMode::Off, ShadowMode::RayTraced}) {
        CAPTURE(std::string(inputs_asked));
        CAPTURE(std::string(moments_asked));
        const ScopedTunable inputs("renderer.reconstruction.inputs", inputs_asked);
        const ScopedTunable moments("renderer.reconstruction.light_moments", moments_asked);
        const ResolvedSettings off = resolve(shadows);
        REQUIRE(off.accumulation == Accumulation::Off);
        const ScopedTunable mode(k_mode, "on");
        const ResolvedSettings on = resolve(shadows);
        REQUIRE(on.accumulation == Accumulation::On);
        ResolvedSettings switched = off;
        accumulation_on(switched);
        CHECK(switched == on);
        accumulation_off(switched);
        CHECK(switched == off);
        copy_accumulation(switched, on);  // every field the two write, and no other
        CHECK(switched == on);
      }
    }
  }
  ResolvedSettings direct = resolve(ShadowMode::Off);
  direct.direct = true;
  accumulation_on(direct);
  CHECK(direct.accumulation == Accumulation::Off);
  CHECK(std::string(accumulation_off_reason_name(AccumulationOffReason::Failed)) == "failed");
}

// The row's own condition, each scene kind: on, off and on again in one renderer. Red with a
// history kept over a switch, a pipeline of the other side left in its slot, or an image not given
// back.
TEST_CASE("accumulation switch: each side draws what a renderer loaded that way draws") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  for (const Kind kind : {Kind::plain, Kind::deformed, Kind::traced}) {
    CAPTURE(static_cast<u32>(kind));
    // The traced sun with its alternating ray (R162), whose module shares the sun pass's slot.
    const char* const traced = kind == Kind::traced ? "true" : "false";
    const ScopedTunable sun_pass("renderer.shadow.sun_pass", traced);
    const ScopedTunable alternate("renderer.shadow.sun_alternate", traced);
    Loaded off;
    Loaded on;
    std::string why;
    // The first renderer on a device leaves what the device keeps from then on.
    if (!load(gpu.device, kind, "off", off, why)) {
      MESSAGE("skipped: " << why);
      continue;
    }
    REQUIRE(load(gpu.device, kind, "off", off, why));
    REQUIRE(load(gpu.device, kind, "on", on, why));
    REQUIRE_FALSE(same_bytes(off.frames[4].color, on.frames[4].color));
    CHECK(off.zones == on.zones);  // the timer's room is the same whichever side was loaded
    for (const bool loaded_on : {false, true}) {
      CAPTURE(loaded_on);
      Rig rig;
      REQUIRE_MESSAGE(rig.build(gpu.device, kind, loaded_on ? "on" : "off"), rig.error);
      Vector<CapturedFrame> drawn;
      REQUIRE_MESSAGE(rig.draw(drawn), rig.error);
      bool side = loaded_on;
      for (u32 turn = 1; turn <= 3; ++turn) {
        CAPTURE(turn);
        side = !side;
        REQUIRE_MESSAGE(rig.ask(side), rig.error);
        CHECK(rig.renderer.accumulation_switching());
        REQUIRE_MESSAGE(rig.draw(drawn), rig.error);
        CHECK_FALSE(rig.renderer.accumulation_switching());
        CHECK(rig.renderer.accumulation_switches() == turn);
        CHECK(rig.renderer.accumulation_off_reason() ==
              (side ? AccumulationOffReason::NotOff : AccumulationOffReason::NotAsked));
        check_same_pictures(drawn, side ? on.frames : off.frames);
        CHECK(held_by(gpu.device) == (side ? on.held : off.held));
        CHECK(rig.renderer.stats().timer.most_lost == 0);
        // A host's settings are resolved from the tunables, which the switch does not move: the
        // same settings are no change of the maps.
        CHECK_MESSAGE(rig.renderer.request_settings(rig.resolved, &why), why);
      }
    }
  }
}

// The default path: asked for what it draws, a renderer makes nothing. Red with anything made
// ahead of an ask that changes something.
TEST_CASE("accumulation switch: asking for what is drawn makes nothing") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  Loaded off;
  std::string why;
  if (!load(gpu.device, Kind::plain, "off", off, why)) {
    MESSAGE("skipped: " << why);
    return;
  }
  REQUIRE(load(gpu.device, Kind::plain, "off", off, why));
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, Kind::plain, "off"), rig.error);
  const u64 before = mem::allocations_on_thread();
  CHECK(rig.renderer.request_accumulation(false));
  CHECK(mem::allocations_on_thread() == before);
  CHECK_FALSE(rig.renderer.accumulation_switching());
  Vector<CapturedFrame> drawn;
  REQUIRE_MESSAGE(rig.draw(drawn), rig.error);
  check_same_pictures(drawn, off.frames);
  CHECK(rig.renderer.accumulation_switches() == 0);
  CHECK(held_by(gpu.device) == off.held);
}

// An ask taken back before its frame draws no other side; what was made for it serves the next.
TEST_CASE("accumulation switch: an ask taken back draws on, and the next one switches") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  Loaded off;
  Loaded on;
  std::string why;
  if (!load(gpu.device, Kind::plain, "off", off, why)) {
    MESSAGE("skipped: " << why);
    return;
  }
  REQUIRE(load(gpu.device, Kind::plain, "on", on, why));
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, Kind::plain, "off"), rig.error);
  REQUIRE_MESSAGE(rig.renderer.request_accumulation(true, &rig.error), rig.error);
  REQUIRE_MESSAGE(rig.ask(false), rig.error);
  CHECK_FALSE(rig.renderer.accumulation_switching());
  Vector<CapturedFrame> drawn;
  REQUIRE_MESSAGE(rig.draw(drawn), rig.error);
  check_same_pictures(drawn, off.frames);
  CHECK(rig.renderer.accumulation_switches() == 0);
  REQUIRE_MESSAGE(rig.renderer.request_accumulation(true, &rig.error), rig.error);
  REQUIRE_MESSAGE(rig.draw(drawn), rig.error);
  check_same_pictures(drawn, on.frames);
  CHECK(rig.renderer.accumulation_switches() == 1);
}

// Every allocation of the switch's own frame refused in turn: off goes on being drawn, the reason
// is the card's, and the same ask made again with room is had. Red with a pass left half made, or
// a refusal that lasts as a load's does.
TEST_CASE("accumulation switch: a card with no room at the switch draws on without it") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  Loaded off;
  Loaded on;
  std::string why;
  if (!load(gpu.device, Kind::deformed, "off", off, why)) {
    MESSAGE("skipped: " << why);
    return;
  }
  REQUIRE(load(gpu.device, Kind::deformed, "off", off, why));
  REQUIRE(load(gpu.device, Kind::deformed, "on", on, why));
  u32 refused = 0;
  for (u32 k = 0; k < 64; ++k) {
    CAPTURE(k);
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, Kind::deformed, "off"), rig.error);
    Vector<CapturedFrame> drawn;
    REQUIRE_MESSAGE(rig.draw(drawn), rig.error);
    REQUIRE_MESSAGE(rig.ask(true), rig.error);
    bool fell = false;
    {
      // A frame of a renderer that has drawn asks for nothing, so the scope's asks are the
      // switch's; the count of them is the loop's end.
      gfx::MemoryRefusalScope scope(k);  // not const: the device's asks are written into it
      REQUIRE_MESSAGE(rig.renderer.render_offscreen(rig.frame(0), &rig.error), rig.error);
      fell = scope.refused();
    }
    if (!fell) {
      CHECK(rig.renderer.accumulation_off_reason() == AccumulationOffReason::NotOff);
      break;
    }
    ++refused;
    CHECK(rig.renderer.accumulation_off_reason() == AccumulationOffReason::NoMemory);
    CHECK(rig.renderer.accumulation_refusal().any());
    CHECK_FALSE(rig.renderer.accumulation_switching());
    CHECK(rig.renderer.accumulation_switches() == 0);
    CHECK(rig.renderer.motion_bytes() == 0);
    REQUIRE_MESSAGE(rig.draw(drawn), rig.error);
    check_same_pictures(drawn, off.frames);
    CHECK(held_by(gpu.device) == off.held);
    REQUIRE_MESSAGE(rig.ask(true), rig.error);
    REQUIRE_MESSAGE(rig.draw(drawn), rig.error);
    CHECK(rig.renderer.accumulation_off_reason() == AccumulationOffReason::NotOff);
    CHECK_FALSE(rig.renderer.accumulation_refusal().any());
    check_same_pictures(drawn, on.frames);
    CHECK(held_by(gpu.device) == on.held);
  }
  MESSAGE(refused << " allocations refused in turn at the switch");
  CHECK(refused >= 8);  // the inputs' blocks and images, the history and the linear image
  CHECK(refused < 64);
}

// Asked inside a frame, which is where a host hands a game's word over: that frame is the side it
// began as, and the switch is begun at the next one's start.
TEST_CASE("accumulation switch: an ask inside a frame is begun at the next one's start") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  Loaded on;
  std::string why;
  if (!load(gpu.device, Kind::plain, "on", on, why)) {
    MESSAGE("skipped: " << why);
    return;
  }
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, Kind::plain, "off"), rig.error);
  rig.renderer.begin_frame();
  REQUIRE_MESSAGE(rig.renderer.request_accumulation(true, &rig.error), rig.error);
  CHECK(rig.renderer.accumulation_off_reason() == AccumulationOffReason::NotAsked);
  CHECK(rig.renderer.accumulation_switching());
  rig.renderer.abort_frame();
  REQUIRE_MESSAGE(rig.renderer.render_offscreen(rig.frame(0), &rig.error), rig.error);
  rig.renderer.finish_accumulation_switch();
  Vector<CapturedFrame> drawn;
  REQUIRE_MESSAGE(rig.draw(drawn), rig.error);
  CHECK(rig.renderer.accumulation_switches() == 1);
  check_same_pictures(drawn, on.frames);
}

// The inputs asked for by themselves outlive a switch either way.
TEST_CASE("accumulation switch: inputs asked for by themselves are kept") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const ScopedTunable inputs("renderer.reconstruction.inputs", "true");
  Loaded off;
  Loaded on;
  std::string why;
  if (!load(gpu.device, Kind::plain, "off", off, why)) {
    MESSAGE("skipped: " << why);
    return;
  }
  REQUIRE(load(gpu.device, Kind::plain, "off", off, why));
  REQUIRE(load(gpu.device, Kind::plain, "on", on, why));
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, Kind::plain, "off"), rig.error);
  const u64 motion_bytes = rig.renderer.motion_bytes();
  REQUIRE(motion_bytes > 0);
  Vector<CapturedFrame> drawn;
  REQUIRE_MESSAGE(rig.ask(true), rig.error);
  REQUIRE_MESSAGE(rig.draw(drawn), rig.error);
  check_same_pictures(drawn, on.frames);
  REQUIRE_MESSAGE(rig.ask(false), rig.error);
  REQUIRE_MESSAGE(rig.draw(drawn), rig.error);
  check_same_pictures(drawn, off.frames);
  CHECK(rig.renderer.reconstruction().inputs);
  CHECK(rig.renderer.motion_bytes() == motion_bytes);
  CHECK(held_by(gpu.device) == off.held);
}

// The frame loop's rule on either side of a switch: the ask's frame and the switch's may allocate,
// a settled one may not. Red with a string or a list on the path a frame takes once `switch_` is
// there.
TEST_CASE("accumulation switch: a settled frame on either side allocates nothing") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  Rig rig;
  const bool built = rig.build(gpu.device, Kind::plain, "off");
  if (!rig.available) {
    MESSAGE("skipped: " << rig.error);
    return;
  }
  REQUIRE_MESSAGE(built, rig.error);
  Vector<CapturedFrame> drawn;
  REQUIRE_MESSAGE(rig.draw(drawn), rig.error);
  for (const bool on : {true, false}) {
    CAPTURE(on);
    REQUIRE_MESSAGE(rig.ask(on), rig.error);
    u64 allocations = 0;
    u64 buffers = 0;
    for (u32 f = 0; f < 12; ++f) {
      const FrameDesc frame = rig.frame(2);
      const u64 a0 = mem::allocations_on_thread();
      const u64 b0 = gfx::buffers_created_on_thread();
      REQUIRE_MESSAGE(rig.renderer.render_offscreen(frame, &rig.error), rig.error);
      if (f < 4) continue;  // the switch's frame, and the slots after it
      allocations += mem::allocations_on_thread() - a0;
      buffers += gfx::buffers_created_on_thread() - b0;
    }
    MESSAGE(std::string(on ? "on" : "off") << ": " << allocations << " allocations and " << buffers
                                           << " buffers over eight settled frames");
    CHECK(allocations == 0);
    CHECK(buffers == 0);
  }
  CHECK(rig.renderer.accumulation_switches() == 2);
}

// What a switch cannot be asked of: `mean`, the tests' reference, and the direct path. Nothing is
// made for either, and the caller is told why.
TEST_CASE("accumulation switch: mean and the direct path refuse it") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  Rig unloaded;
  std::string why;
  CHECK_FALSE(unloaded.renderer.request_accumulation(true, &why));
  CHECK_FALSE(why.empty());
  {
    Rig mean;
    REQUIRE_MESSAGE(mean.build(gpu.device, Kind::plain, "mean"), mean.error);
    for (const bool on : {true, false}) {
      why.clear();
      CHECK_FALSE(mean.renderer.request_accumulation(on, &why));
      CHECK(why.find("mean") != std::string::npos);
    }
    CHECK_FALSE(mean.renderer.accumulation_switching());
  }
  Rig direct;
  const bool built = direct.build(gpu.device, Kind::plain, "off", RasterMode::Direct);
  if (!built || !direct.resolved.direct) {
    MESSAGE("the direct path is not drawn here: " << direct.error);
    return;
  }
  why.clear();
  CHECK_FALSE(direct.renderer.request_accumulation(true, &why));
  CHECK(why.find("direct") != std::string::npos);
}
