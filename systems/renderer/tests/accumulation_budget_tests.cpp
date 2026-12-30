// The card's budget asked before the accumulation is made (accumulation_off.h; roadmap R495;
// docs/subsystems/renderer.md, "The budget asked first").
//
// **What is held.** With no device: what the accumulation takes at two resolutions, option by
// option, and the rule over every kind of answer a budget can give. On a card, with the budget the
// test's own (`SceneRenderer::Desc::accumulation_budget`): the bytes the question names are the
// bytes the device is then asked for; a budget short of them by one byte makes nothing of it, at
// the load, at a resize and at a switch on, and the frames, the allocations and the reason are a
// renderer's that never asked; with room, or with no budget reported, everything is as it was; and
// the question is asked once at each of the three and by no frame.
//
// Every budget here is made up but the last case's, which reads the device's own and holds no figure
// of it.
#include "../src/accumulation_need.h"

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
#include <limits>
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
constexpr const char* k_fall = "no memory for the accumulation; it is off for this session";
constexpr u64 k_mib = u64{1} << 20;
constexpr u64 k_ample = u64{1} << 40;

constexpr u32 k_width = 256;
constexpr u32 k_height = 144;
constexpr u32 k_wider = 320;  // the size a resize goes to
constexpr u32 k_taller = 180;

// A card of the test's own: `left` bytes of its budget are free, whatever this machine's has. It
// counts the questions, which is how a case sees that a frame asks none.
struct Card {
  u64 left = k_ample;
  u64 held = 512 * k_mib;
  bool reports = true;  // false: a device without the budget
  u32 asked = 0;

  static bool ask(void* context, const gfx::Device&, gfx::MemoryBudget& out) {
    Card& card = *static_cast<Card*>(context);
    ++card.asked;
    if (!card.reports) return false;
    out = gfx::MemoryBudget{};
    out.valid = true;
    out.heap_used_bytes = card.held;
    out.heap_budget_bytes = card.held + card.left;
    return true;
  }
};

// The ground alone, the ground deformed (a second pool), or the ground under a traced sun.
enum class Kind : u8 { plain, deformed, traced };

struct Rig {
  SceneData data;
  ResolvedSettings resolved;
  GpuScene scene;
  SceneRenderer renderer;
  std::string error;
  Vector<gfx::MemoryAsk> asks;  // the renderer's own at its load, or at the last `resize`
  bool available = true;

  // `card` null: the device answers, as in every host.
  bool build(const gfx::Device& device, Kind kind, const char* mode, Card* card) {
    const ScopedTunable accumulation(k_mode, mode);  // read here, at the load, and no later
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
    rd.width = k_width;
    rd.height = k_height;
    rd.frames_in_flight = 2;
    if (card != nullptr) rd.accumulation_budget = AccumulationBudgetSource{&Card::ask, card};
    gfx::MemoryRefusalScope scope;  // refuses nothing: the list alone
    const bool made = renderer.create(device, scene, resolved, rd, &error);
    asks = scope.asks();
    return made;
  }

  bool resize(u32 width, u32 height) {
    gfx::MemoryRefusalScope scope;
    const bool made = renderer.resize(width, height, &error);
    asks = scope.asks();
    return made;
  }

  FrameDesc frame(u32 index) const {
    FrameDesc out;
    out.camera = orbit_camera_at(data.center, data.radius, 22.0f, 0.4f, k_orbit_pitch);
    out.frame_index = index;
    if (index >= 3) out.camera.position += DVec3{static_cast<f64>(data.radius) * 0.01, 0.0, 0.0};
    return out;
  }

  // Five frames from a reset, the camera moved before the last two.
  bool draw(Vector<CapturedFrame>& out) {
    CaptureChannels channels;
    channels.ids = true;
    out.resize(5);
    for (u32 i = 0; i < out.size(); ++i) {
      FrameDesc desc = frame(i);
      desc.history_reset = i == 0;
      if (!renderer.capture(desc, channels, out[i], &error)) return false;
    }
    return true;
  }

  // A switch asked for and its pipelines waited for: the next frame begins with it.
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

// The bytes of a list of asks, an image at the eight bytes a pixel every image of the
// accumulation has: between two lists the images both have cancel, whatever their format.
u64 bytes_asked(const Vector<gfx::MemoryAsk>& asks) {
  u64 bytes = 0;
  for (const gfx::MemoryAsk& ask : asks)
    bytes += ask.bytes != 0 ? ask.bytes : u64{ask.width} * ask.height * 8;
  return bytes;
}

bool same_asks(const Vector<gfx::MemoryAsk>& a, const Vector<gfx::MemoryAsk>& b) {
  if (a.size() != b.size()) return false;
  for (u32 i = 0; i < a.size(); ++i) {
    if (!(a[i] == b[i])) return false;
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

// The fall as the device's own refusal leaves it, and that this one was decided before it.
void check_fell_first(const SceneRenderer& renderer, const Card& card, u64 needed) {
  CHECK(renderer.reconstruction().native());
  CHECK(renderer.accumulation_bytes() == 0);
  CHECK(renderer.accumulation_off_reason() == AccumulationOffReason::NoMemory);
  CHECK(std::string(accumulation_off_reason_name(renderer.accumulation_off_reason())) ==
        "no memory");
  REQUIRE(renderer.accumulation_refusal().any());
  CHECK(std::string(renderer.accumulation_refusal().image) == "the accumulation");
  CHECK(renderer.accumulation_refusal().bytes == needed);
  const AccumulationFit& fit = renderer.accumulation_fit();
  CHECK(fit.room == AccumulationRoom::DoesNotFit);
  CHECK(fit.needed == needed);
  CHECK(fit.held == card.held);
  CHECK(fit.budget == card.held + card.left);
  CHECK(fit.held + fit.needed + fit.reserve > fit.budget);
}

struct CaptureLog {
  log::RingSink sink{512};
  CaptureLog() { log::add_sink(&sink); }
  ~CaptureLog() { log::remove_sink(&sink); }
  CaptureLog(const CaptureLog&) = delete;
  CaptureLog& operator=(const CaptureLog&) = delete;
};

// The fall's lines, and the last one's answer and numbers.
struct Said {
  u32 lines = 0;
  std::string budget_said;
  u64 needed = 0;
  u64 held = 0;
  u64 budget = 0;
};

Said fall_of(const CaptureLog& capture) {
  Said said;
  capture.sink.for_each(0, [&said](const log::RingSink::Entry& entry) {
    if (entry.message != k_fall) return;
    ++said.lines;
    for (const log::Field& field : entry.fields) {
      if (field.key == "budget_said" && field.kind == log::Field::Kind::String)
        said.budget_said = std::string(field.string());
      if (field.kind != log::Field::Kind::Uint) continue;
      if (field.key == "needed") said.needed = field.value.u;
      if (field.key == "held") said.held = field.value.u;
      if (field.key == "budget") said.budget = field.value.u;
    }
  });
  return said;
}

gfx::MemoryBudget budget_of(u64 budget, u64 used, u64 free = 0) {
  gfx::MemoryBudget out;
  out.valid = true;
  out.heap_budget_bytes = budget;
  out.heap_used_bytes = used;
  out.heap_free_bytes = free;
  return out;
}

AccumulationExtent extent_of(u32 width, u32 height, const ViewSetDesc& desc = {}) {
  ViewSet views;
  std::string error;
  REQUIRE_MESSAGE(views.build(desc, width, height, &error), error);
  AccumulationExtent extent = accumulation_extent(views);
  extent.width = width;
  extent.height = height;
  extent.frames_in_flight = 2;
  extent.linear = true;
  return extent;
}

}  // namespace

// The figures of renderer.md's "The budget asked first", worked there by hand: 44 bytes a pixel and
// 276,640 a frame slot. Red with a part left out of the table, or one that grew: the page's
// figures are then the ones to change.
TEST_CASE("accumulation budget: what it takes at 1080p and at 4K") {
  constexpr u64 k_slot = 276'640;
  struct Size {
    u32 width;
    u32 height;
    u64 whole;
    u64 sun;
  };
  constexpr Size k_sizes[] = {{1920, 1080, 91'791'680, 1'037'696},
                              {3840, 2160, 365'506'880, 4'148'096}};
  for (const Size& size : k_sizes) {
    CAPTURE(size.width);
    const u64 pixels = u64{size.width} * size.height;
    const AccumulationExtent plain = extent_of(size.width, size.height);
    CHECK(accumulation_need(plain, false) == size.whole);
    CHECK(size.whole == pixels * 44 + 2 * k_slot);
    CHECK(accumulation_need(plain, true) == pixels * 44);  // a resize keeps the slots' blocks
    AccumulationExtent other = plain;
    other.linear = false;  // another frame pass made it already
    CHECK(accumulation_need(other, false) == size.whole - pixels * 8);
    other = plain;
    other.light_samples = true;
    CHECK(accumulation_need(other, false) == size.whole + pixels * 8);
    other = plain;
    other.light_moments = true;
    CHECK(accumulation_need(other, false) == size.whole + pixels * 8);
    other = plain;
    other.sun = true;
    CHECK(accumulation_need(other, false) == size.whole + size.sun);
    other = plain;
    other.pool_bytes = 123'456;
    CHECK(accumulation_need(other, false) == size.whole + 123'456);
    CHECK(accumulation_need(other, true) == pixels * 44);  // the pool is not the screen's
    other = plain;
    other.frames_in_flight = 3;
    CHECK(accumulation_need(other, false) == size.whole + k_slot);
  }
  // Three views back to back keep as many source pixels as the target they fill.
  ViewSetDesc surround;
  surround.layout = ViewLayout::Surround3;
  CHECK(accumulation_need(extent_of(5760, 1080, surround), true) == u64{5760} * 1080 * 44);
  // Every part has a name to be refused by, and an image has its format.
  AccumulationExtent all = extent_of(64, 64);
  all.light_samples = all.light_moments = all.sun = true;
  all.pool_bytes = 16;
  for (u32 i = 0; i < k_accumulation_parts; ++i) {
    CAPTURE(i);
    const AccumulationMemory part = accumulation_memory(static_cast<AccumulationPart>(i), all);
    REQUIRE(part.name != nullptr);
    CHECK(part.bytes > 0);
    CHECK(part.count > 0);
    CHECK((part.width != 0) == (part.format != gfx::Format::Undefined));
  }
}

// The rule. Red with the sums' figures read for the heap's, the reserve left out, or a sum that
// wraps.
TEST_CASE("accumulation budget: the rule over every answer a budget gives") {
  constexpr u64 k_max = std::numeric_limits<u64>::max();
  const auto room = [](const gfx::MemoryBudget& budget, u64 needed, u64 given_back, u64 reserve) {
    return accumulation_room(budget, needed, given_back, reserve).room;
  };
  using Room = AccumulationRoom;
  // Not reported: not known, whatever is asked, and never guessed from the heaps' size.
  gfx::MemoryBudget silent;
  silent.device_local_bytes = 1000;
  CHECK(room(silent, 10, 0, 0) == Room::NotKnown);
  CHECK(room(silent, k_max, 0, 0) == Room::NotKnown);
  CHECK(room(budget_of(0, 0), 10, 0, 0) == Room::NotKnown);  // a heap with no answer of its own
  // To the byte, with the reserve and without.
  CHECK(room(budget_of(1000, 600), 300, 0, 100) == Room::Fits);
  CHECK(room(budget_of(1000, 601), 300, 0, 100) == Room::DoesNotFit);
  CHECK(room(budget_of(1000, 600), 301, 0, 100) == Room::DoesNotFit);
  CHECK(room(budget_of(1000, 600), 300, 0, 101) == Room::DoesNotFit);
  CHECK(room(budget_of(1000, 600), 400, 0, 0) == Room::Fits);
  CHECK(room(budget_of(1000, 600), 401, 0, 0) == Room::DoesNotFit);
  // A card already past its budget, and figures no sum of would hold.
  CHECK(room(budget_of(1000, 1001), 1, 0, 0) == Room::DoesNotFit);
  CHECK(room(budget_of(1000, 10), k_max, 0, 100) == Room::DoesNotFit);
  CHECK(room(budget_of(1000, 10), 100, 0, k_max) == Room::DoesNotFit);
  CHECK(room(budget_of(k_max, k_max), 1, 0, 0) == Room::DoesNotFit);
  // The sums beside the heap's own decide nothing.
  gfx::MemoryBudget sums = budget_of(1000, 900);
  sums.budget_bytes = 100'000;
  CHECK(room(sums, 200, 0, 0) == Room::DoesNotFit);
  // A resize. What was given back and is still in the allocator's blocks is not held...
  CHECK(room(budget_of(1000, 900), 300, 250, 50) == Room::DoesNotFit);
  CHECK(room(budget_of(1000, 900, 250), 300, 250, 50) == Room::Fits);
  CHECK(room(budget_of(1000, 900, 250), 300, 250, 51) == Room::DoesNotFit);
  // ...and only that: blocks free for another reason may be free in pieces.
  CHECK(room(budget_of(1000, 900, 800), 300, 250, 51) == Room::DoesNotFit);
  CHECK(room(budget_of(1000, 900, 800), 300, 0, 0) == Room::DoesNotFit);
  // To no more than it held: no reserve is asked for again, and past the budget it still falls.
  CHECK(room(budget_of(1000, 700), 300, 300, 5000) == Room::Fits);
  CHECK(room(budget_of(1000, 701), 300, 300, 5000) == Room::DoesNotFit);
  // The numbers it was decided on are the ones reported.
  const AccumulationFit fit = accumulation_room(budget_of(1000, 900, 250), 300, 250, 51);
  CHECK(fit.needed == 300);
  CHECK(fit.held == 650);
  CHECK(fit.budget == 1000);
  CHECK(fit.reserve == 51);
  CHECK(std::string(accumulation_room_name(Room::NotAsked)) == "not asked");
  CHECK(std::string(accumulation_room_name(Room::NotKnown)) == "not known");
  CHECK(std::string(accumulation_room_name(Room::Fits)) == "fits");
  CHECK(std::string(accumulation_room_name(Room::DoesNotFit)) == "does not fit");
}

// Read at the load whichever side it draws, since a switch in play asks too. Red with the reserve
// resolved under `on` alone.
TEST_CASE("accumulation budget: the reserve is the tunable's on either side") {
  gfx::DeviceFeatures features;
  features.mesh_shader = true;
  features.buffer_int64_atomics = true;
  const ScopedTunable reserve("renderer.reconstruction.accumulation_reserve_mib", "7");
  for (const char* mode : {"off", "on"}) {
    CAPTURE(std::string(mode));
    const ScopedTunable accumulation(k_mode, mode);
    RenderSettings settings;
    settings.raster = RasterMode::Hardware;
    ResolvedSettings resolved;
    resolve_settings(settings, features, nullptr, resolved);
    CHECK(resolved.accumulation_reserve_bytes == 7 * k_mib);
  }
}

// **The sum is what is made**: the bytes the question names against the asks the device then got,
// each scene kind, at the load and at a resize, with every witness on where one may be. Red with
// a buffer made past the table, or a condition the question reads differently from its maker.
TEST_CASE("accumulation budget: the bytes asked about are the bytes then made") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  for (const Kind kind : {Kind::plain, Kind::deformed, Kind::traced}) {
    CAPTURE(static_cast<u32>(kind));
    const bool traced = kind == Kind::traced;
    const ScopedTunable sun_pass("renderer.shadow.sun_pass", traced ? "true" : "false");
    const ScopedTunable alternate("renderer.shadow.sun_alternate", traced ? "true" : "false");
    // The second witness refuses the alternating ray, so the two are seen in different kinds.
    const ScopedTunable follow("renderer.reconstruction.light_follow", "clip");
    const ScopedTunable moments("renderer.reconstruction.light_moments", traced ? "0" : "3");
    Card card;
    Rig off;
    const bool built = off.build(gpu.device, kind, "off", &card);
    if (!off.available) {
      MESSAGE("skipped: " << off.error);
      continue;
    }
    REQUIRE_MESSAGE(built, off.error);
    CHECK(card.asked == 0);  // a load that does not accumulate asks nothing
    CHECK(off.renderer.accumulation_fit().room == AccumulationRoom::NotAsked);
    const u64 off_load = bytes_asked(off.asks);
    REQUIRE_MESSAGE(off.resize(k_wider, k_taller), off.error);
    const u64 off_resize = bytes_asked(off.asks);
    CHECK(card.asked == 0);
    Rig on;
    REQUIRE_MESSAGE(on.build(gpu.device, kind, "on", &card), on.error);
    CHECK((on.renderer.sun_alternate_bytes() > 0) == traced);
    CHECK(card.asked == 1);
    CHECK(on.renderer.accumulation_fit().room == AccumulationRoom::Fits);
    CHECK(on.renderer.accumulation_fit().needed == bytes_asked(on.asks) - off_load);
    REQUIRE_MESSAGE(on.resize(k_wider, k_taller), on.error);
    CHECK(card.asked == 2);
    CHECK(on.renderer.accumulation_fit().room == AccumulationRoom::Fits);
    CHECK(on.renderer.accumulation_fit().needed == bytes_asked(on.asks) - off_resize);
  }
}

// The row's own condition at the load: short by one byte, and by all of it. Red with the question
// taken out of `create_motion` (it is made, and the asks and the pictures differ), or with the
// reserve left out of it.
TEST_CASE("accumulation budget: a load it does not fit makes nothing of it") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  Vector<CapturedFrame> wanted;
  {
    Rig warm;  // what a device keeps from its first renderer on is not a leak of the fall's
    REQUIRE_MESSAGE(warm.build(gpu.device, Kind::plain, "off", nullptr), warm.error);
    REQUIRE_MESSAGE(warm.draw(wanted), warm.error);
  }
  Vector<gfx::MemoryAsk> off_asks;
  Held off_loaded;
  Held off_drawn;
  {
    Rig off;
    REQUIRE_MESSAGE(off.build(gpu.device, Kind::plain, "off", nullptr), off.error);
    off_asks = off.asks;
    off_loaded = held_by(gpu.device);
    REQUIRE_MESSAGE(off.draw(wanted), off.error);
    off_drawn = held_by(gpu.device);
  }
  u64 needed = 0;
  u64 reserve = 0;
  {
    Card card;
    Rig on;
    REQUIRE_MESSAGE(on.build(gpu.device, Kind::plain, "on", &card), on.error);
    needed = on.renderer.accumulation_fit().needed;
    reserve = on.renderer.accumulation_fit().reserve;
    REQUIRE(needed > 0);
    REQUIRE(reserve >= on.resolved.accumulation_reserve_bytes);
    REQUIRE(reserve > 0);
  }
  {
    Card card;
    card.left = needed + reserve;  // exactly enough
    Rig on;
    REQUIRE_MESSAGE(on.build(gpu.device, Kind::plain, "on", &card), on.error);
    CHECK(on.renderer.accumulation_off_reason() == AccumulationOffReason::NotOff);
  }
  for (const u64 left : {needed + reserve - 1, needed, u64{0}}) {
    CAPTURE(left);
    Card card;
    card.left = left;
    CaptureLog capture;
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, Kind::plain, "on", &card), rig.error);
    check_fell_first(rig.renderer, card, needed);
    CHECK(rig.renderer.motion_bytes() == 0);
    CHECK(same_asks(rig.asks, off_asks));  // not one allocation of it was tried
    CHECK(held_by(gpu.device) == off_loaded);
    Vector<CapturedFrame> drawn;
    REQUIRE_MESSAGE(rig.draw(drawn), rig.error);
    check_same_pictures(drawn, wanted);
    CHECK(held_by(gpu.device) == off_drawn);
    CHECK(card.asked == 1);  // and by none of the five frames
    const Said said = fall_of(capture);
    CHECK(said.lines == 1);
    CHECK(said.budget_said == "does not fit");
    CHECK(said.needed == needed);
    CHECK(said.held == card.held);
    CHECK(said.budget == card.held + left);
    // Room that comes back is not looked for: a later resize asks nothing and stays off.
    card.left = k_ample;
    REQUIRE_MESSAGE(rig.resize(k_wider, k_taller), rig.error);
    CHECK(rig.renderer.accumulation_off_reason() == AccumulationOffReason::NoMemory);
    CHECK(card.asked == 1);
  }
}

// The default path: with room, and with no budget reported, the device is asked for what it was
// asked for before and the frames are the same bytes. Red with "not known" read as a no.
TEST_CASE("accumulation budget: with room, or none reported, everything is as it was") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  Vector<CapturedFrame> off;
  Vector<CapturedFrame> wanted;
  Vector<gfx::MemoryAsk> load_asks;
  Vector<gfx::MemoryAsk> resize_asks;
  // What it draws and asks for with no question in the way: tried whatever the budget says.
  Card silent;
  silent.reports = false;
  {
    Rig plain;
    REQUIRE_MESSAGE(plain.build(gpu.device, Kind::plain, "off", nullptr), plain.error);
    REQUIRE_MESSAGE(plain.draw(off), plain.error);
  }
  {
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, Kind::plain, "on", &silent), rig.error);
    const AccumulationFit& fit = rig.renderer.accumulation_fit();
    CHECK(fit.room == AccumulationRoom::NotKnown);
    CHECK(fit.needed > 0);
    CHECK(fit.budget == 0);
    CHECK(rig.renderer.accumulation_off_reason() == AccumulationOffReason::NotOff);
    load_asks = rig.asks;
    REQUIRE_MESSAGE(rig.draw(wanted), rig.error);
    CHECK_FALSE(same_bytes(wanted[4].color, off[4].color));  // it accumulates
    REQUIRE_MESSAGE(rig.resize(k_wider, k_taller), rig.error);
    resize_asks = rig.asks;
    CHECK(rig.renderer.accumulation_off_reason() == AccumulationOffReason::NotOff);
    CHECK(silent.asked == 2);
  }
  Card ample;
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, Kind::plain, "on", &ample), rig.error);
  CHECK(same_asks(rig.asks, load_asks));
  Vector<CapturedFrame> drawn;
  REQUIRE_MESSAGE(rig.draw(drawn), rig.error);
  check_same_pictures(drawn, wanted);
  CHECK(ample.asked == 1);
  REQUIRE_MESSAGE(rig.resize(k_wider, k_taller), rig.error);
  CHECK(same_asks(rig.asks, resize_asks));
  CHECK(ample.asked == 2);
}

// At a resize, from a renderer that has been accumulating: the images of the old size are given
// back, none of the new is asked for, and the next frames are off's. A window made smaller asks for
// no reserve. Red with the question taken out of `resize_accumulation`, or with the bytes given
// back forgotten.
TEST_CASE("accumulation budget: a resize it does not fit goes on without it") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  Vector<CapturedFrame> wanted;
  {
    Rig warm;
    REQUIRE_MESSAGE(warm.build(gpu.device, Kind::plain, "off", nullptr), warm.error);
    REQUIRE_MESSAGE(warm.draw(wanted), warm.error);
  }
  Vector<gfx::MemoryAsk> off_asks;
  Held off_drawn;
  {
    Rig off;
    REQUIRE_MESSAGE(off.build(gpu.device, Kind::plain, "off", nullptr), off.error);
    REQUIRE_MESSAGE(off.draw(wanted), off.error);
    REQUIRE_MESSAGE(off.resize(k_wider, k_taller), off.error);
    off_asks = off.asks;
    REQUIRE_MESSAGE(off.draw(wanted), off.error);
    off_drawn = held_by(gpu.device);
  }
  Card card;
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, Kind::plain, "on", &card), rig.error);
  Vector<CapturedFrame> drawn;
  REQUIRE_MESSAGE(rig.draw(drawn), rig.error);
  // Larger with room, smaller with none to spare past its own bytes, and larger with none.
  REQUIRE_MESSAGE(rig.resize(k_wider, k_taller), rig.error);
  const u64 larger = rig.renderer.accumulation_fit().needed;
  CHECK(rig.renderer.accumulation_fit().reserve == rig.resolved.accumulation_reserve_bytes);
  card.left = accumulation_need(extent_of(k_width, k_height), true);
  REQUIRE_MESSAGE(rig.resize(k_width, k_height), rig.error);
  CHECK(rig.renderer.accumulation_fit().needed == card.left);
  CHECK(rig.renderer.accumulation_fit().reserve == 0);
  CHECK(rig.renderer.accumulation_off_reason() == AccumulationOffReason::NotOff);
  REQUIRE_MESSAGE(rig.draw(drawn), rig.error);
  CHECK(card.asked == 3);
  card.left = larger + rig.resolved.accumulation_reserve_bytes - 1;
  CaptureLog capture;
  REQUIRE_MESSAGE(rig.resize(k_wider, k_taller), rig.error);
  check_fell_first(rig.renderer, card, larger);
  CHECK(rig.renderer.motion_bytes() == 0);
  CHECK(same_asks(rig.asks, off_asks));
  CHECK(fall_of(capture).lines == 1);
  REQUIRE_MESSAGE(rig.draw(drawn), rig.error);
  check_same_pictures(drawn, wanted);
  CHECK(held_by(gpu.device) == off_drawn);
  CHECK(card.asked == 4);
}

// At a switch on: nothing is made and off goes on being drawn; the frames after it do not ask
// again, a host that asks again with room has it, and a switch off asks nothing. Red with the
// question taken out of `switch_accumulation`, or with a retry left on the frame's path.
TEST_CASE("accumulation budget: a switch on it does not fit is answered as a full card is") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  for (const char* inputs_asked : {"false", "true"}) {
    CAPTURE(std::string(inputs_asked));
    const ScopedTunable inputs("renderer.reconstruction.inputs", inputs_asked);
    Vector<CapturedFrame> off;
    Vector<CapturedFrame> on;
    Held off_held;
    {
      Rig warm;
      REQUIRE_MESSAGE(warm.build(gpu.device, Kind::plain, "off", nullptr), warm.error);
      REQUIRE_MESSAGE(warm.draw(off), warm.error);
    }
    {
      Rig plain;
      REQUIRE_MESSAGE(plain.build(gpu.device, Kind::plain, "off", nullptr), plain.error);
      REQUIRE_MESSAGE(plain.draw(off), plain.error);
      off_held = held_by(gpu.device);
    }
    {
      Card card;
      Rig loaded;
      REQUIRE_MESSAGE(loaded.build(gpu.device, Kind::plain, "on", &card), loaded.error);
      REQUIRE_MESSAGE(loaded.draw(on), loaded.error);
    }
    Card card;
    card.left = 0;
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, Kind::plain, "off", &card), rig.error);
    CHECK(card.asked == 0);
    const u64 motion_bytes = rig.renderer.motion_bytes();
    Vector<CapturedFrame> drawn;
    REQUIRE_MESSAGE(rig.draw(drawn), rig.error);
    REQUIRE_MESSAGE(rig.ask(true), rig.error);
    {
      // A frame of a renderer that has drawn asks for nothing, so what is asked is the switch's.
      gfx::MemoryRefusalScope scope;  // not const: the device's asks are written into it
      REQUIRE_MESSAGE(rig.renderer.render_offscreen(rig.frame(0), &rig.error), rig.error);
      CHECK(scope.asks().empty());
    }
    CHECK(card.asked == 1);
    CHECK(rig.renderer.accumulation_off_reason() == AccumulationOffReason::NoMemory);
    CHECK(rig.renderer.accumulation_fit().room == AccumulationRoom::DoesNotFit);
    CHECK(rig.renderer.accumulation_refusal().bytes == rig.renderer.accumulation_fit().needed);
    CHECK_FALSE(rig.renderer.accumulation_switching());
    CHECK(rig.renderer.accumulation_switches() == 0);
    CHECK(rig.renderer.motion_bytes() == motion_bytes);
    REQUIRE_MESSAGE(rig.draw(drawn), rig.error);
    check_same_pictures(drawn, off);
    CHECK(held_by(gpu.device) == off_held);
    CHECK(card.asked == 1);
    const u64 needed = rig.renderer.accumulation_fit().needed;
    card.left = k_ample;
    REQUIRE_MESSAGE(rig.draw(drawn), rig.error);
    CHECK(card.asked == 1);  // room came back, and no frame looks
    REQUIRE_MESSAGE(rig.ask(true), rig.error);
    {
      gfx::MemoryRefusalScope scope;
      REQUIRE_MESSAGE(rig.renderer.render_offscreen(rig.frame(0), &rig.error), rig.error);
      // The inputs drawn by themselves are given back first, and made again among the rest.
      CHECK(bytes_asked(scope.asks()) == needed + motion_bytes);
    }
    CHECK(card.asked == 2);
    CHECK(rig.renderer.accumulation_fit().room == AccumulationRoom::Fits);
    CHECK(rig.renderer.accumulation_off_reason() == AccumulationOffReason::NotOff);
    CHECK_FALSE(rig.renderer.accumulation_refusal().any());
    REQUIRE_MESSAGE(rig.draw(drawn), rig.error);
    check_same_pictures(drawn, on);
    REQUIRE_MESSAGE(rig.ask(false), rig.error);
    REQUIRE_MESSAGE(rig.draw(drawn), rig.error);
    check_same_pictures(drawn, off);
    CHECK(card.asked == 2);
  }
}

// The inputs asked for by themselves outlive a load that did not fit, and `mean`, the reference,
// is not asked about: it is made, or it fails.
TEST_CASE("accumulation budget: the inputs stay, and mean is never asked about") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  Card card;
  card.left = 0;
  {
    const ScopedTunable inputs("renderer.reconstruction.inputs", "true");
    Rig off;
    REQUIRE_MESSAGE(off.build(gpu.device, Kind::plain, "off", nullptr), off.error);
    const u64 motion_bytes = off.renderer.motion_bytes();
    REQUIRE(motion_bytes > 0);
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, Kind::plain, "on", &card), rig.error);
    CHECK(rig.renderer.accumulation_off_reason() == AccumulationOffReason::NoMemory);
    CHECK(rig.renderer.accumulation_fit().room == AccumulationRoom::DoesNotFit);
    CHECK(rig.renderer.reconstruction().inputs);
    CHECK(rig.renderer.motion_bytes() == motion_bytes);
    CHECK(same_asks(rig.asks, off.asks));
  }
  CHECK(card.asked == 1);
  Rig mean;
  REQUIRE_MESSAGE(mean.build(gpu.device, Kind::plain, "mean", &card), mean.error);
  CHECK(mean.renderer.accumulation_off_reason() == AccumulationOffReason::NotOff);
  CHECK(mean.renderer.accumulation_fit().room == AccumulationRoom::NotAsked);
  REQUIRE_MESSAGE(mean.resize(k_wider, k_taller), mean.error);
  CHECK(card.asked == 1);
}

// The light cache the load makes after the accumulation is kept free as well, since the load fails
// without it. Red with the cache left out of the reserve.
TEST_CASE("accumulation budget: a load keeps room for the light cache it makes next") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const ScopedTunable cache("renderer.gi.cache_mib", "8");
  u64 plain = 0;
  {
    const ScopedTunable gi("renderer.gi.mode", "off");
    Card card;
    Rig rig;
    const bool built = rig.build(gpu.device, Kind::traced, "on", &card);
    if (!rig.available) {
      MESSAGE("skipped: " << rig.error);
      return;
    }
    REQUIRE_MESSAGE(built, rig.error);
    plain = rig.renderer.accumulation_fit().reserve;
    CHECK(plain == rig.resolved.accumulation_reserve_bytes);
  }
  const ScopedTunable gi("renderer.gi.mode", "bounce");
  Card card;
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, Kind::traced, "on", &card), rig.error);
  const u64 kept = rig.renderer.accumulation_fit().reserve - plain;
  MESSAGE("kept for the light cache: " << kept << " bytes");
  CHECK(kept > 0);
  bool made = false;
  for (const gfx::MemoryAsk& ask : rig.asks)
    made = made || ask.bytes == kept;
  CHECK(made);  // one buffer of exactly those bytes was asked for
  REQUIRE_MESSAGE(rig.resize(k_wider, k_taller), rig.error);
  CHECK(rig.renderer.accumulation_fit().reserve == plain);  // it is held by then
}

// With no stand-in, as in every host, the device answers, whichever way its card's memory stands.
// Red with the device not asked (its budget is then "not known"), or with a no that was not obeyed.
TEST_CASE("accumulation budget: with no stand-in the device's own budget is read") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, Kind::plain, "on", nullptr), rig.error);
  const AccumulationFit& fit = rig.renderer.accumulation_fit();
  const bool reported = gpu.device.features().memory_budget;
  MESSAGE("the device's answer: " << std::string(accumulation_room_name(fit.room)) << ", held "
                                  << fit.held / k_mib << " of " << fit.budget / k_mib << " MiB");
  CHECK(fit.needed > 0);
  CHECK(fit.room != AccumulationRoom::NotAsked);
  CHECK((fit.room != AccumulationRoom::NotKnown) == reported);
  CHECK((fit.budget > 0) == reported);
  if (fit.room == AccumulationRoom::DoesNotFit) {
    CHECK(rig.renderer.accumulation_off_reason() == AccumulationOffReason::NoMemory);
  }
}
