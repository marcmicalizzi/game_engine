// A card with no room for the accumulation plays without it (accumulation_off.h; roadmap R495;
// docs/subsystems/renderer.md, "A card with no room for the accumulation").
//
// **What is held.** With no device: the settings a fallen renderer keeps are, field for field, the
// ones a load with the accumulation off resolves to. On a card, with every allocation the
// accumulation makes refused in turn (`gfx::MemoryRefusalScope`), at the load and at a resize: the
// session goes on, its frames are the frames of a renderer that never asked to the byte, the device
// holds as many allocations of as many bytes as that renderer's, and one line of the log names what
// was refused and the bytes asked for.
//
// **Which allocations those are is measured, not listed**: the same load is asked with the
// accumulation off and on, and what the second list has over the first is refused, one after
// another. So an image added to the accumulation later is refused here without a line changed, and
// one made outside its passes stops the case (the two lists differ in more than one run of asks).
// The names the log gave are then held to the ones known today.
#include "test_device.h"

#include <core/containers/vector.h>
#include <core/log/log.h>
#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/gfx/device.h>
#include <domain/gfx/device_memory.h>
#include <domain/gfx/memory_refusal.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/accumulation_off.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/reconstruction.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/view_set.h>

#include <doctest/doctest.h>

#include <cstring>
#include <span>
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
constexpr const char* k_line = "no memory for the accumulation; it is off for this session";

constexpr u32 k_width = 256;
constexpr u32 k_height = 144;
constexpr u32 k_wider = 320;  // the size a resize goes to
constexpr u32 k_taller = 180;

// Which scene and light a rig draws: the ground alone, the ground deformed (a pool), or the ground
// under a traced sun.
enum class Kind : u8 { plain, deformed, traced };

struct Rig {
  SceneData data;
  ResolvedSettings resolved;
  GpuScene scene;
  SceneRenderer renderer;
  std::string error;
  Vector<gfx::MemoryAsk> asks;  // the renderer's own at its load, or at the last `resize`
  bool refused = false;
  bool available = true;

  // The scope stands around the renderer alone: what the scene asks for is not what falls.
  bool build(const gfx::Device& device, Kind kind = Kind::plain,
             u32 refuse = gfx::MemoryRefusalScope::k_none) {
    SceneDesc desc;
    desc.meshes.push_back("");
    if (!load_scene(desc, data, error)) return false;
    RenderSettings settings;
    settings.raster = RasterMode::Hardware;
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
    rd.width = k_width;
    rd.height = k_height;
    rd.frames_in_flight = 2;
    gfx::MemoryRefusalScope scope(refuse);  // not const: the device's asks are written into it
    const bool made = renderer.create(device, scene, resolved, rd, &error);
    asks = scope.asks();
    refused = scope.refused();
    return made;
  }

  bool resize(u32 width, u32 height, u32 refuse = gfx::MemoryRefusalScope::k_none) {
    gfx::MemoryRefusalScope scope(refuse);  // not const: the device's asks are written into it
    const bool made = renderer.resize(width, height, &error);
    asks = scope.asks();
    refused = scope.refused();
    return made;
  }

  // Five frames from a reset, the camera moved before the last two: a renderer that offset its
  // frames, blended them or turned their cross-fade would draw others.
  bool draw(Vector<CapturedFrame>& out) {
    FrameDesc frame;
    frame.camera = orbit_camera_at(data.center, data.radius, 22.0f, 0.4f, k_orbit_pitch);
    CaptureChannels channels;
    channels.ids = true;
    out.resize(5);
    for (u32 i = 0; i < out.size(); ++i) {
      frame.frame_index = i;
      frame.history_reset = i == 0;
      if (i >= 3)
        frame.camera.position += DVec3{static_cast<f64>(data.radius) * 0.01, 0.0, 0.0};
      if (!renderer.capture(frame, channels, out[i], &error)) return false;
    }
    return true;
  }
};

// What the device holds.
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

struct CaptureLog {
  log::RingSink sink{512};
  CaptureLog() { log::add_sink(&sink); }
  ~CaptureLog() { log::remove_sink(&sink); }
  CaptureLog(const CaptureLog&) = delete;
  CaptureLog& operator=(const CaptureLog&) = delete;
};

// The fall's line as the log has it: how many, and the last one's image and bytes.
struct Said {
  u32 lines = 0;
  bool warned = true;  // every one at the warning level
  std::string image;
  u64 bytes = 0;
};

Said fall_of(const CaptureLog& capture) {
  Said said;
  capture.sink.for_each(0, [&said](const log::RingSink::Entry& entry) {
    if (entry.message != k_line) return;
    ++said.lines;
    said.warned = said.warned && entry.level == log::Level::Warn;
    for (const log::Field& field : entry.fields) {
      if (field.key == "image" && field.kind == log::Field::Kind::String)
        said.image = std::string(field.string());
      if (field.key == "bytes" && field.kind == log::Field::Kind::Uint) said.bytes = field.value.u;
    }
  });
  return said;
}

// The bytes the log gives for an ask: a buffer's own, an image's at the eight bytes a pixel every
// image of the accumulation has.
u64 bytes_of(const gfx::MemoryAsk& ask) {
  return ask.bytes != 0 ? ask.bytes : u64{ask.width} * ask.height * 8;
}

// The one run of asks `on` has and `off` has not; false where the two differ in any other way.
bool extra_asks(const Vector<gfx::MemoryAsk>& off, const Vector<gfx::MemoryAsk>& on, u32& first,
                u32& count) {
  if (on.size() <= off.size()) return false;
  const u32 shared = static_cast<u32>(off.size());
  first = 0;
  count = static_cast<u32>(on.size()) - shared;
  while (first < shared && on[first] == off[first])
    ++first;
  for (u32 i = first; i < shared; ++i) {
    if (!(on[i + count] == off[i])) return false;
  }
  return true;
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
    CHECK(drawn[i].width == wanted[i].width);
    CHECK(same_bytes(drawn[i].color, wanted[i].color));
    CHECK(same_bytes(drawn[i].ids, wanted[i].ids));
  }
}

// The whole of off, as the renderer says it: no provider, no inputs, nothing kept, and the reason.
void check_fallen(const Rig& rig) {
  CHECK(rig.renderer.reconstruction().native());
  CHECK(rig.renderer.reconstruction().provider == ReconstructionProvider::Off);
  CHECK_FALSE(rig.renderer.reconstruction().inputs);
  CHECK(rig.renderer.accumulation_bytes() == 0);
  CHECK(rig.renderer.motion_bytes() == 0);
  CHECK(rig.renderer.sun_alternate_bytes() == 0);
  CHECK(rig.renderer.accumulation_off_reason() == AccumulationOffReason::NoMemory);
  CHECK(rig.renderer.accumulation_refusal().any());
}

void check_said(const CaptureLog& capture, const gfx::MemoryAsk& ask, Vector<std::string>& names) {
  const Said said = fall_of(capture);
  CHECK(said.lines == 1);
  CHECK(said.warned);
  CHECK(said.bytes == bytes_of(ask));
  CHECK_FALSE(said.image.empty());
  names.push_back(said.image);
}

void check_names(const Vector<std::string>& names, std::span<const char* const> expected) {
  for (const char* wanted : expected) {
    bool found = false;
    for (const std::string& name : names)
      found = found || name == wanted;
    CHECK_MESSAGE(found, std::string("never refused: ") << wanted);
  }
}

}  // namespace

// `accumulation_off` against `resolve_settings` itself, with everything on that the accumulation
// brings and with the inputs asked for beside it. Fails with any field of it left behind.
TEST_CASE("accumulation memory: off is what a load that never asked resolves to") {
  gfx::DeviceFeatures features;
  features.mesh_shader = true;
  features.buffer_int64_atomics = true;
  features.ray_query = true;
  features.acceleration_structure = true;
  features.cluster_acceleration_structure = true;
  const auto resolve = [&features] {
    RenderSettings settings;
    settings.raster = RasterMode::Hardware;
    settings.shadows = ShadowMode::RayTraced;
    ResolvedSettings resolved;
    resolve_settings(settings, features, nullptr, resolved);
    return resolved;
  };
  const ScopedTunable sun_pass("renderer.shadow.sun_pass", "true");
  const ScopedTunable alternate("renderer.shadow.sun_alternate", "true");
  const ScopedTunable turn("renderer.reconstruction.fade_turn", "true");
  for (const char* inputs_asked : {"false", "true"}) {
    CAPTURE(std::string(inputs_asked));
    const ScopedTunable inputs("renderer.reconstruction.inputs", inputs_asked);
    const ResolvedSettings off = resolve();
    REQUIRE(off.accumulation == Accumulation::Off);
    const ScopedTunable mode(k_mode, "on");
    ResolvedSettings fallen = resolve();
    REQUIRE(fallen.accumulation == Accumulation::On);
    REQUIRE(fallen.accumulation_fade_turn);
    REQUIRE(fallen.sun_alternate);
    CHECK_FALSE(fallen == off);
    accumulation_off(fallen);
    CHECK(fallen == off);
  }
  CHECK(std::string(accumulation_off_reason_name(AccumulationOffReason::NoMemory)) == "no memory");
}

// Seen red with `fall_from_accumulation` returning false: the first refusal fails the load.
TEST_CASE("accumulation memory: each allocation refused at the load leaves the frames of off") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  // The two witnesses' buffers beside the images, so every allocation it can make is asked for.
  const ScopedTunable follow("renderer.reconstruction.light_follow", "clip");
  const ScopedTunable moments("renderer.reconstruction.light_moments", "3");
  Vector<CapturedFrame> wanted;
  Vector<gfx::MemoryAsk> off_asks;
  {
    Rig warm;  // what a device keeps from its first renderer on is not a leak of the fall's
    REQUIRE_MESSAGE(warm.build(gpu.device), warm.error);
    REQUIRE_MESSAGE(warm.draw(wanted), warm.error);
  }
  const Held none = held_by(gpu.device);
  Held off_loaded;
  Held off_drawn;
  {
    Rig off;
    REQUIRE_MESSAGE(off.build(gpu.device), off.error);
    CHECK(off.renderer.accumulation_off_reason() == AccumulationOffReason::NotAsked);
    off_loaded = held_by(gpu.device);
    REQUIRE_MESSAGE(off.draw(wanted), off.error);
    off_drawn = held_by(gpu.device);
    off_asks = off.asks;
  }
  CHECK(held_by(gpu.device) == none);
  const ScopedTunable mode(k_mode, "on");
  Vector<gfx::MemoryAsk> on_asks;
  {
    Rig on;
    REQUIRE_MESSAGE(on.build(gpu.device), on.error);
    CHECK(on.renderer.accumulation_off_reason() == AccumulationOffReason::NotOff);
    CHECK(on.renderer.accumulation_bytes() > 0);
    on_asks = on.asks;
  }
  u32 first = 0;
  u32 count = 0;
  REQUIRE(extra_asks(off_asks, on_asks, first, count));
  MESSAGE(count << " allocations refused in turn at the load");
  Vector<std::string> names;
  for (u32 k = first; k < first + count; ++k) {
    CAPTURE(k);
    CaptureLog capture;
    {
      Rig rig;
      REQUIRE_MESSAGE(rig.build(gpu.device, Kind::plain, k), rig.error);
      REQUIRE(rig.refused);
      check_fallen(rig);
      CHECK(held_by(gpu.device) == off_loaded);
      Vector<CapturedFrame> drawn;
      REQUIRE_MESSAGE(rig.draw(drawn), rig.error);
      check_same_pictures(drawn, wanted);
      CHECK(held_by(gpu.device) == off_drawn);
      // A host still asks for what the tunables say: the same settings are no change.
      std::string why;
      CHECK_MESSAGE(rig.renderer.request_settings(rig.resolved, &why), why);
      check_said(capture, on_asks[k], names);
    }
    CHECK(held_by(gpu.device) == none);
  }
  const char* const expected[] = {"motion blocks",
                                  "moved instances",
                                  "fresh slots",
                                  "motion",
                                  "last frame's visibility",
                                  "last frame's motion",
                                  "last frame's depth",
                                  "accumulation blocks",
                                  "accumulation census",
                                  "accumulated image",
                                  "light samples",
                                  "light moments",
                                  "linear image"};
  check_names(names, expected);
}

// The same at a resize, from a renderer that has been accumulating. The fall holds through the next
// resize, to a size the accumulation had room at: a session does not change its mind back.
TEST_CASE("accumulation memory: each allocation refused at a resize leaves the frames of off") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const ScopedTunable follow("renderer.reconstruction.light_follow", "clip");
  const ScopedTunable moments("renderer.reconstruction.light_moments", "3");
  Vector<CapturedFrame> before;
  Vector<CapturedFrame> wanted;
  Vector<gfx::MemoryAsk> off_asks;
  {
    Rig warm;
    REQUIRE_MESSAGE(warm.build(gpu.device), warm.error);
    REQUIRE_MESSAGE(warm.draw(before), warm.error);
  }
  const Held none = held_by(gpu.device);
  Held off_drawn;
  {
    Rig off;
    REQUIRE_MESSAGE(off.build(gpu.device), off.error);
    REQUIRE_MESSAGE(off.draw(before), off.error);
    REQUIRE_MESSAGE(off.resize(k_wider, k_taller), off.error);
    off_asks = off.asks;
    REQUIRE_MESSAGE(off.draw(wanted), off.error);
    REQUIRE(wanted[0].width == k_wider);
    off_drawn = held_by(gpu.device);
  }
  const ScopedTunable mode(k_mode, "on");
  Vector<gfx::MemoryAsk> on_asks;
  {
    Rig on;
    REQUIRE_MESSAGE(on.build(gpu.device), on.error);
    Vector<CapturedFrame> drawn;
    REQUIRE_MESSAGE(on.draw(drawn), on.error);
    CHECK_FALSE(same_bytes(drawn[4].color, before[4].color));  // it was accumulating
    REQUIRE_MESSAGE(on.resize(k_wider, k_taller), on.error);
    CHECK(on.renderer.accumulation_bytes() > 0);
    on_asks = on.asks;
  }
  u32 first = 0;
  u32 count = 0;
  REQUIRE(extra_asks(off_asks, on_asks, first, count));
  MESSAGE(count << " allocations refused in turn at a resize");
  Vector<std::string> names;
  for (u32 k = first; k < first + count; ++k) {
    CAPTURE(k);
    CaptureLog capture;
    {
      Rig rig;
      REQUIRE_MESSAGE(rig.build(gpu.device), rig.error);
      Vector<CapturedFrame> drawn;
      REQUIRE_MESSAGE(rig.draw(drawn), rig.error);
      CHECK(rig.renderer.accumulation_off_reason() == AccumulationOffReason::NotOff);
      REQUIRE_MESSAGE(rig.resize(k_wider, k_taller, k), rig.error);
      REQUIRE(rig.refused);
      check_fallen(rig);
      REQUIRE_MESSAGE(rig.draw(drawn), rig.error);
      check_same_pictures(drawn, wanted);
      CHECK(held_by(gpu.device) == off_drawn);
      REQUIRE_MESSAGE(rig.resize(k_width, k_height), rig.error);
      check_fallen(rig);
      REQUIRE_MESSAGE(rig.draw(drawn), rig.error);
      check_same_pictures(drawn, before);
      check_said(capture, on_asks[k], names);
    }
    CHECK(held_by(gpu.device) == none);
  }
  const char* const expected[] = {"motion",
                                  "last frame's visibility",
                                  "last frame's motion",
                                  "last frame's depth",
                                  "accumulated image",
                                  "light samples",
                                  "light moments",
                                  "linear image"};
  check_names(names, expected);
}

// A deforming scene keeps last frame's shapes as well, the largest single buffer of the inputs.
TEST_CASE("accumulation memory: the second pool refused leaves a deformed scene as off draws it") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  Vector<CapturedFrame> wanted;
  u64 pool_bytes = 0;
  {
    Rig off;
    REQUIRE_MESSAGE(off.build(gpu.device, Kind::deformed), off.error);
    REQUIRE(off.resolved.deform_pass);
    pool_bytes = off.scene.deform_pool_bytes();
    REQUIRE_MESSAGE(off.draw(wanted), off.error);
  }
  const ScopedTunable mode(k_mode, "on");
  u32 pool_ask = gfx::MemoryRefusalScope::k_none;
  gfx::MemoryAsk asked;
  {
    Rig on;
    REQUIRE_MESSAGE(on.build(gpu.device, Kind::deformed), on.error);
    for (u32 i = 0; i < on.asks.size(); ++i) {
      if (on.asks[i].bytes != pool_bytes) continue;
      pool_ask = i;
      asked = on.asks[i];
    }
  }
  REQUIRE(pool_ask != gfx::MemoryRefusalScope::k_none);
  CaptureLog capture;
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, Kind::deformed, pool_ask), rig.error);
  check_fallen(rig);
  Vector<CapturedFrame> drawn;
  REQUIRE_MESSAGE(rig.draw(drawn), rig.error);
  check_same_pictures(drawn, wanted);
  Vector<std::string> names;
  check_said(capture, asked, names);
  const char* const expected[] = {"last frame's pool"};
  check_names(names, expected);
}

// The inputs asked for by themselves outlive the accumulation that was asked for beside them.
TEST_CASE("accumulation memory: inputs asked for by themselves are kept") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const ScopedTunable inputs("renderer.reconstruction.inputs", "true");
  Vector<CapturedFrame> wanted;
  Vector<gfx::MemoryAsk> off_asks;
  u64 motion_bytes = 0;
  {
    Rig off;
    REQUIRE_MESSAGE(off.build(gpu.device), off.error);
    off_asks = off.asks;
    motion_bytes = off.renderer.motion_bytes();
    REQUIRE(motion_bytes > 0);
    REQUIRE_MESSAGE(off.draw(wanted), off.error);
  }
  const ScopedTunable mode(k_mode, "on");
  u32 first = 0;
  u32 count = 0;
  {
    Rig on;
    REQUIRE_MESSAGE(on.build(gpu.device), on.error);
    REQUIRE(extra_asks(off_asks, on.asks, first, count));
  }
  for (const u32 k : {first, first + count - 1}) {
    CAPTURE(k);
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, Kind::plain, k), rig.error);
    REQUIRE(rig.refused);
    CHECK(rig.renderer.accumulation_off_reason() == AccumulationOffReason::NoMemory);
    CHECK(rig.renderer.reconstruction().provider == ReconstructionProvider::Off);
    CHECK(rig.renderer.reconstruction().inputs);
    CHECK(rig.renderer.motion_bytes() == motion_bytes);
    Vector<CapturedFrame> drawn;
    REQUIRE_MESSAGE(rig.draw(drawn), rig.error);
    check_same_pictures(drawn, wanted);
  }
}

// `mean` is what a picture is held to, and off cannot stand in for it: a load or a resize with no
// room for it fails and says why, and leaves nothing behind.
TEST_CASE("accumulation memory: mean fails where it has no room") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  Vector<gfx::MemoryAsk> off_load;
  Vector<gfx::MemoryAsk> off_resize;
  {
    Rig off;
    REQUIRE_MESSAGE(off.build(gpu.device), off.error);
    off_load = off.asks;
    REQUIRE_MESSAGE(off.resize(k_wider, k_taller), off.error);
    off_resize = off.asks;
  }
  const ScopedTunable mode(k_mode, "mean");
  u32 first = 0;
  u32 count = 0;
  u32 first_resized = 0;
  u32 count_resized = 0;
  {
    Rig mean;
    REQUIRE_MESSAGE(mean.build(gpu.device), mean.error);
    REQUIRE(extra_asks(off_load, mean.asks, first, count));
    REQUIRE_MESSAGE(mean.resize(k_wider, k_taller), mean.error);
    REQUIRE(extra_asks(off_resize, mean.asks, first_resized, count_resized));
  }
  const Held none = held_by(gpu.device);
  CaptureLog capture;
  for (const u32 k : {first, first + count - 1}) {
    CAPTURE(k);
    {
      Rig rig;
      CHECK_FALSE(rig.build(gpu.device, Kind::plain, k));
      CHECK(rig.refused);
      CHECK_FALSE(rig.error.empty());
    }
    CHECK(held_by(gpu.device) == none);
  }
  {
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device), rig.error);
    CHECK_FALSE(rig.resize(k_wider, k_taller, first_resized));
    CHECK_FALSE(rig.error.empty());
  }
  CHECK(held_by(gpu.device) == none);
  CHECK(fall_of(capture).lines == 0);
}

// The sun's ray on alternating pixels stands on the accumulation (R162) and keeps two histories of
// its own: one refused takes the accumulation with it, and the sun pass traces every pixel again,
// through the pipeline a load with it off makes.
TEST_CASE("accumulation memory: the alternating sun ray refused leaves every pixel its own ray") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const ScopedTunable sun_pass("renderer.shadow.sun_pass", "true");
  const ScopedTunable alternate("renderer.shadow.sun_alternate", "true");
  Vector<CapturedFrame> wanted;
  Vector<CapturedFrame> wanted_wider;
  Vector<gfx::MemoryAsk> off_load;
  Vector<gfx::MemoryAsk> off_resize;
  {
    Rig warm;  // as the load's case: what a device keeps from its first renderer on
    const bool built = warm.build(gpu.device, Kind::traced);
    if (!warm.available) {
      MESSAGE("skipped: " << warm.error);
      return;
    }
    REQUIRE_MESSAGE(built, warm.error);
    REQUIRE_MESSAGE(warm.draw(wanted), warm.error);
  }
  Held off_loaded;
  {
    Rig off;
    REQUIRE_MESSAGE(off.build(gpu.device, Kind::traced), off.error);
    REQUIRE(off.renderer.sun_pass_built());
    off_loaded = held_by(gpu.device);
    off_load = off.asks;
    REQUIRE_MESSAGE(off.draw(wanted), off.error);
    REQUIRE_MESSAGE(off.resize(k_wider, k_taller), off.error);
    off_resize = off.asks;
    REQUIRE_MESSAGE(off.draw(wanted_wider), off.error);
  }
  const ScopedTunable mode(k_mode, "on");
  u32 first = 0;
  u32 count = 0;
  u32 first_resized = 0;
  u32 count_resized = 0;
  Vector<gfx::MemoryAsk> on_load;
  Vector<gfx::MemoryAsk> on_resize;
  {
    Rig on;
    REQUIRE_MESSAGE(on.build(gpu.device, Kind::traced), on.error);
    REQUIRE(on.resolved.sun_alternate);
    REQUIRE(on.renderer.sun_alternate_bytes() > 0);
    on_load = on.asks;
    REQUIRE(extra_asks(off_load, on_load, first, count));
    Vector<CapturedFrame> drawn;
    REQUIRE_MESSAGE(on.draw(drawn), on.error);
    REQUIRE_MESSAGE(on.resize(k_wider, k_taller), on.error);
    on_resize = on.asks;
    REQUIRE(extra_asks(off_resize, on_resize, first_resized, count_resized));
  }
  REQUIRE(count >= 4);  // its blocks, one a frame in flight, and the two histories, asked for last
  Vector<std::string> names;
  for (u32 k = first + count - 4; k < first + count; ++k) {
    CAPTURE(k);
    CaptureLog capture;
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, Kind::traced, k), rig.error);
    REQUIRE(rig.refused);
    check_fallen(rig);
    // Here alone the linear image had been made before the refusal, so here alone the fall has it
    // to give back.
    CHECK(held_by(gpu.device) == off_loaded);
    CHECK(rig.renderer.sun_pass_built());
    Vector<CapturedFrame> drawn;
    REQUIRE_MESSAGE(rig.draw(drawn), rig.error);
    check_same_pictures(drawn, wanted);
    check_said(capture, on_load[k], names);
  }
  const char* const expected[] = {"sun blocks", "sun history"};
  check_names(names, expected);
  // At a resize: the two histories, and the linear image, which is asked for after them there.
  REQUIRE(count_resized >= 3);
  for (u32 k = first_resized + count_resized - 3; k < first_resized + count_resized; ++k) {
    CAPTURE(k);
    CaptureLog capture;
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, Kind::traced), rig.error);
    Vector<CapturedFrame> drawn;
    REQUIRE_MESSAGE(rig.draw(drawn), rig.error);
    REQUIRE_MESSAGE(rig.resize(k_wider, k_taller, k), rig.error);
    REQUIRE(rig.refused);
    check_fallen(rig);
    CHECK(rig.renderer.sun_pass_built());
    REQUIRE_MESSAGE(rig.draw(drawn), rig.error);
    check_same_pictures(drawn, wanted_wider);
    check_said(capture, on_resize[k], names);
  }
}
