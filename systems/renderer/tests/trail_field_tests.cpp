// The trail a walker leaves in the cover (trail_field.h; roadmap W222;
// docs/experiments/trail-in-cover.md). On the CPU: nothing is allocated before a stamp, the same
// stamps write the same bytes, a line stamped across a patch lays the blades inside it by at least
// the stated angle toward the way of travel and leaves those outside untouched, after the cover's
// time every root is upright again and the frame's words are zero, and the window moves under a
// trail without moving it. Where the flora capability is built, on the card: a sward patch walked
// across draws differently and its neighbour draws the same bytes, nothing stamped draws the bytes
// the switch off draws, and after the cover's time the walked patch is its unwalked bytes again;
// a laid trail across the frame's edge is culled by spheres that hold it, a walker laying a trail
// allocates nothing in steady state, and a trail moved by whole world cells draws the same bytes.

#include <domain/gfx/flora_motion.h>
#include <systems/renderer/flora_motion.h>
#include <systems/renderer/frame_places.h>
#include <systems/renderer/trail_field.h>

#include <doctest/doctest.h>

#include <cmath>
#include <cstddef>
#include <cstring>

using namespace engine;
using namespace engine::renderer;

namespace {

TrailConfig small_config() {
  TrailConfig c;
  c.cell_m = 0.25f;
  c.side = 64;  // 16 m
  return c;
}

// A line across the ground along +x at z = 0 from x = -2 to 2, a stamp every 0.25 m, each laying
// what is under its centre by `strength`.
void stamp_line(TrailField& field, f64 time_s, f32 strength) {
  for (u32 k = 0; k <= 16; ++k) {
    TrailStamp s;
    s.at = WorldPos{-2.0 + 0.25 * static_cast<f64>(k), 0.0, 0.0};
    s.direction = Vec2{1.0f, 0.0f};
    s.radius_m = 0.3f;
    s.strength = strength;
    s.time_s = time_s;
    field.stamp(s);
  }
}

gfx::FloraFieldFrame words(const TrailField& field, const WorldPos& eye, f64 time_s) {
  gfx::FloraFieldFrame f;
  field.frame_words(to_eye(eye), time_s, 0x10000u, f);
  return f;
}

// The angle and way a blade rooted at world (x, z) lies, as the pool pass computes it.
Vec2 lean_at(const TrailField& field, const gfx::FloraFieldFrame& f, const WorldPos& eye, f64 x,
             f64 z) {
  const Vec3 root = relative(WorldPos{x, 0.0, z}, eye);
  return gfx::trail_lean(f, field.cells(), root);
}

}  // namespace

TEST_CASE("renderer: a trail with no stamp allocates nothing and writes no word") {
  TrailField field(small_config());
  CHECK_FALSE(field.allocated());
  CHECK(field.host_bytes() == 0);
  CHECK_FALSE(field.active(10.0));
  field.follow(WorldPos{100.0, 0.0, 100.0});  // a window that does not exist does not move
  CHECK_FALSE(field.allocated());
  gfx::FloraFieldFrame f;
  std::memset(static_cast<void*>(&f), 0xab, sizeof(f));
  const gfx::FloraFieldFrame before = f;
  field.frame_words(to_eye(WorldPos{}), 10.0, 0x10000u, f);
  CHECK_FALSE(gfx::trail_present(f));
  CHECK(f.trail_side == 0);
  CHECK(f.trail_angle == 0.0f);
  // Only the trail's words were written: the wind's and the walker's are the caller's.
  CHECK(std::memcmp(&f, &before, offsetof(gfx::FloraFieldFrame, trail_address)) == 0);
  // A stamp of no strength or no way is no stamp.
  TrailStamp none;
  none.strength = 0.0f;
  field.stamp(none);
  TrailStamp still;
  still.direction = Vec2{};
  field.stamp(still);
  CHECK_FALSE(field.allocated());
}

TEST_CASE("renderer: the same stamps write the same trail bytes") {
  TrailField a(small_config());
  TrailField b(small_config());
  stamp_line(a, 5.0, 0.7f);
  stamp_line(b, 5.0, 0.7f);
  REQUIRE(a.allocated());
  CHECK(a.host_bytes() == 64u * 64u * sizeof(gfx::TrailCell));
  CHECK(std::memcmp(a.cells(), b.cells(), a.host_bytes()) == 0);
  u32 written = 0;
  for (u32 i = 0; i < 64 * 64; ++i)
    written += a.cells()[i].lean != 0 ? 1u : 0u;
  MESSAGE("cells written by the line: " << written);
  CHECK(written > 0);
  // A different strength writes different bytes, so the comparison can tell.
  TrailField c(small_config());
  stamp_line(c, 5.0, 0.5f);
  CHECK(std::memcmp(a.cells(), c.cells(), a.host_bytes()) != 0);
}

TEST_CASE("renderer: a line stamped across a patch lays the blades inside it and none outside") {
  TrailConfig config = small_config();
  TrailField field(config);
  // Two passes of a walker's strength, as a walker's stamps lay a point on its centre line.
  const f32 strength = trail_stamp_strength(config.pass, config.step_m, 0.3f);
  stamp_line(field, 5.0, strength);
  stamp_line(field, 5.0, strength);
  const WorldPos eye{0.5, 1.7, 3.0};
  const gfx::FloraFieldFrame f = words(field, eye, 5.0);
  REQUIRE(gfx::trail_present(f));
  // The stated angle: a root on the line, two passes on it, lies at least `pass` of the whole
  // angle down (the second pass lays it further), within 5 degrees of the way of travel.
  const f32 stated = config.pass * config.angle;
  u32 inside = 0;
  u32 laid = 0;
  for (f64 x = -1.5; x <= 1.5; x += 0.05) {
    for (f64 z = -0.05; z <= 0.05; z += 0.05) {
      const Vec2 lean = lean_at(field, f, eye, x, z);
      const f32 amount = std::sqrt(lean.x * lean.x + lean.y * lean.y);
      ++inside;
      const bool along = amount > 0.0f && lean.x / amount >= std::cos(5.0f * 3.14159265f / 180.0f);
      if (amount * config.angle >= stated && along) ++laid;
    }
  }
  MESSAGE("roots on the line laid at least " << stated << " rad toward the way: " << laid << " of "
                                             << inside);
  CHECK(laid == inside);
  // Outside the stamps' reach and a cell's interpolation, nothing at all: the exact zero the
  // pool pass needs to write a blade's rest pose to the bit.
  u32 outside = 0;
  u32 untouched = 0;
  for (f64 x = -6.0; x <= 6.0; x += 0.1) {
    for (f64 z : {-1.0, -0.6, 0.6, 1.0, 3.0}) {
      ++outside;
      const Vec2 lean = lean_at(field, f, eye, x, z);
      if (lean.x == 0.0f && lean.y == 0.0f) ++untouched;
    }
  }
  for (f64 z = -6.0; z <= 6.0; z += 0.1) {
    for (f64 x : {-3.0, 2.9, 5.0}) {
      ++outside;
      const Vec2 lean = lean_at(field, f, eye, x, z);
      if (lean.x == 0.0f && lean.y == 0.0f) ++untouched;
    }
  }
  MESSAGE("roots outside untouched: " << untouched << " of " << outside);
  CHECK(untouched == outside);
}

TEST_CASE("renderer: after its cover's time a trail is upright again and its words are zero") {
  TrailConfig config = small_config();
  config.rebound_s = 30.0;
  config.recovery_s = 600.0;
  TrailField field(config);
  stamp_line(field, 100.0, 0.8f);
  const WorldPos eye{0.0, 1.7, 2.0};
  const Vec2 fresh = lean_at(field, words(field, eye, 100.0), eye, 0.0, 0.0);
  const Vec2 sprung = lean_at(field, words(field, eye, 130.0), eye, 0.0, 0.0);
  const Vec2 half = lean_at(field, words(field, eye, 400.0), eye, 0.0, 0.0);
  MESSAGE("lean on the line: fresh " << fresh.x << ", after the rebound " << sprung.x
                                     << ", half way " << half.x);
  CHECK(fresh.x > 0.5f);
  // The springing share is gone after its 30 s, and the rest falls linearly.
  CHECK(std::fabs(sprung.x - fresh.x * (1.0f - config.rebound) * (1.0f - 30.0f / 600.0f)) < 2e-3f);
  CHECK(std::fabs(half.x - fresh.x * (1.0f - config.rebound) * 0.5f) < 2e-3f);
  CHECK(field.active(699.0));
  CHECK_FALSE(field.active(700.0));
  // Recovered: the frame names no trail, and every root reads none even through the ring.
  gfx::FloraFieldFrame f = words(field, eye, 700.0);
  CHECK_FALSE(gfx::trail_present(f));
  gfx::FloraFieldFrame forced = words(field, eye, 699.0);
  forced.trail_now = trail_tick(700.5);
  u32 upright = 0;
  u32 roots = 0;
  for (f64 x = -3.0; x <= 3.0; x += 0.1) {
    for (f64 z = -0.5; z <= 0.5; z += 0.1) {
      const Vec2 lean = lean_at(field, forced, eye, x, z);
      ++roots;
      upright += lean.x == 0.0f && lean.y == 0.0f ? 1u : 0u;
    }
  }
  CHECK(upright == roots);
}

TEST_CASE("renderer: the trail's window moves without moving the trail") {
  TrailField field(small_config());
  stamp_line(field, 5.0, 0.7f);
  const WorldPos eye{0.0, 1.7, 2.0};
  const i32 i0 = field.corner_i();
  const i32 j0 = field.corner_j();
  Vec2 before[13];
  for (u32 k = 0; k < 13; ++k)
    before[k] = lean_at(field, words(field, eye, 6.0), eye, -1.5 + 0.25 * k, 0.0);
  // Within the middle half: the window stays.
  field.follow(WorldPos{1.5, 0.0, 0.0});
  CHECK(field.corner_i() == i0);
  // Past it: the window moves by whole cells (its west edge to -3.5 m, the line's reach from
  // -2.3 m still inside), and the line reads the same at every root.
  field.follow(WorldPos{4.5, 0.0, 1.0});
  CHECK(field.corner_i() != i0);
  CHECK(field.corner_j() == j0);
  const gfx::FloraFieldFrame moved = words(field, eye, 6.0);
  u32 same = 0;
  for (u32 k = 0; k < 13; ++k) {
    const Vec2 after = lean_at(field, moved, eye, -1.5 + 0.25 * k, 0.0);
    same += std::memcmp(&after, &before[k], sizeof(Vec2)) == 0 ? 1u : 0u;
  }
  MESSAGE("roots reading the same lean after the move: " << same << " of 13");
  CHECK(same == 13);
  // Moved away by more than the window: the trail is gone, and the window is all new ground.
  field.follow(WorldPos{200.0, 0.0, 0.0});
  u32 nonzero = 0;
  for (u32 i = 0; i < 64 * 64; ++i)
    nonzero += field.cells()[i].lean != 0 ? 1u : 0u;
  CHECK(nonzero == 0);
}

TEST_CASE("renderer: a walker stamps by the ground it covers, not by the frames it takes") {
  TrailConfig config = small_config();
  TrailField a(config);
  TrailField b(config);
  TrailWalk wa;
  TrailWalk wb;
  // 1.4 m/s for about 5 s: at 60 frames a second and at 30, the same 7.09 m, the same stamps.
  u32 sa = 0;
  u32 sb = 0;
  for (u32 f = 0; f <= 304; ++f)
    sa += wa.step(a, WorldPos{1.4 * f / 60.0, 0.0, 0.0}, 0.3f, f / 60.0);
  for (u32 f = 0; f <= 152; ++f)
    sb += wb.step(b, WorldPos{1.4 * f / 30.0, 0.0, 0.0}, 0.3f, 10.0);
  MESSAGE("stamps over 7 m: " << sa << " at 60 Hz, " << sb << " at 30 Hz");
  CHECK(sa == 28);  // 7.09 m at 0.25 m
  CHECK(sb == 28);
  // Standing still stamps nothing.
  CHECK(wa.step(a, WorldPos{1.4 * 304 / 60.0, 0.0, 0.0}, 0.3f, 6.0) == 0);
  // A teleport is not a walk.
  CHECK(wa.step(a, WorldPos{60.0, 0.0, 0.0}, 0.3f, 6.1) == 0);
}

// ---- R423: the rows a failed recording took ----------------------------------------------------
//
// No device: the field and the frame's places alone. A recording takes its place's dirty rows and
// their copy to the card is one of its passes, so a recording that fails (or that the queue
// refuses) leaves that region without them, and the next recording, at the same place, has to take
// them again. The renderer tells the field of an accepted recording (`TrailState::committed`, which
// is `commit_taken`) where it steps the place.
namespace {

constexpr u32 k_ring_side = 64;  // small_config's

// How often each row was handed out by one take at `place`; false when the rows came out of order.
bool take_rows(TrailField& field, FramePlace place, u32 (&times)[k_ring_side], u32& taken) {
  for (u32& t : times)
    t = 0;
  bool ascending = true;
  u32 next = 0;
  taken = field.take_dirty(place.index(), [&](u32 row) {
    if (row < next || row >= k_ring_side) {
      ascending = false;
      return;
    }
    next = row + 1;
    ++times[row];
  });
  return ascending;
}

constexpr u32 k_side = 16;  // the model's ring: 4 m

// One run of `steps` recordings of a copy of `start` (a field of `k_side` cells no region has
// taken yet) over a card of a region a place, each after a stamp somewhere new (and, once, a move
// of the window, which clears what leaves it): recording r fails where bit r of `fails` is set, and
// what it wrote into its place's staging is then never copied. Before recording `remade_at` the
// renderer is made again, so its places start over while the field and the card's regions stay.
// Returns how many accepted recordings read a region that was not the field's own cells. `told`
// false is the field as it was, every take taken for good.
u32 stale_regions(const TrailField& start, u32 steps, u32 fails, u32 remade_at, bool told) {
  TrailField field = start;
  FramePlaces places;
  places.reset(2);
  gfx::TrailCell staging[FramePlaces::k_places][k_side * k_side];
  gfx::TrailCell card[FramePlaces::k_places][k_side * k_side];
  u32 stale = 0;
  for (u32 r = 0; r < steps; ++r) {
    if (r == remade_at) places.reset(2);
    TrailStamp s;
    s.at = WorldPos{-1.0 + 0.25 * static_cast<f64>(r), 0.0, -1.25 + 0.2 * static_cast<f64>(r)};
    s.time_s = 10.0 + static_cast<f64>(r);
    field.stamp(s);
    // Columns -12 to 3 become -2 to 13: -5 to -3 leave with what the first stamps laid in them,
    // which marks their rows while a failed recording's may be owed, and the later stamps stay in.
    if (r == 4) field.follow(WorldPos{1.5, 0.0, -1.25});
    const u32 place = places.write().index();
    bool rows[k_side] = {};
    field.take_dirty(place, [&](u32 row) {
      rows[row] = true;
      for (u32 c = 0; c < k_side; ++c)
        staging[place][row * k_side + c] = field.cells()[row * k_side + c];
    });
    const bool failed = ((fails >> r) & 1u) != 0;
    if (!failed || !told) field.commit_taken();
    if (failed) continue;
    places.commit();
    bool same = true;
    for (u32 row = 0; row < k_side; ++row) {
      for (u32 c = 0; c < k_side; ++c) {
        const u32 at = row * k_side + c;
        if (rows[row]) card[place][at] = staging[place][at];
        const gfx::TrailCell& cell = field.cells()[at];
        same = same && card[place][at].lean == cell.lean && card[place][at].tick == cell.tick;
      }
    }
    if (!same) ++stale;
  }
  return stale;
}

}  // namespace

TEST_CASE("renderer: the trail rows a failed recording took are taken again at its place") {
  TrailField field(small_config());
  field.set_slots(FramePlaces::k_places);
  FramePlaces places;
  places.reset(2);
  u32 times[k_ring_side] = {};
  u32 taken = 0;
  stamp_line(field, 10.0, 0.5f);
  // The first take of every region is the whole ring, and a region that has it owes nothing.
  for (u32 k = 0; k < FramePlaces::k_places; ++k) {
    CHECK(take_rows(field, places.write(), times, taken));
    CHECK(taken == k_ring_side);
    field.commit_taken();
    places.commit();
  }
  CHECK(take_rows(field, places.write(), times, taken));
  CHECK(taken == 0u);
  field.commit_taken();
  places.commit();

  // A line is stamped and the recording that took its rows fails: neither the place nor the rows
  // are committed. Twice over, since a call may fail again.
  stamp_line(field, 11.0, 0.5f);
  const FramePlace failed = places.write();
  u32 lost[k_ring_side] = {};
  u32 lost_rows = 0;
  CHECK(take_rows(field, failed, lost, lost_rows));
  REQUIRE(lost_rows > 0u);
  REQUIRE(lost_rows < k_ring_side);
  CHECK(places.write() == failed);
  CHECK(take_rows(field, failed, times, taken));
  CHECK(taken == lost_rows);
  // The next recording is at the same place and takes them again, each once, with the rows
  // stamped since.
  TrailStamp more;
  more.at = WorldPos{0.0, 0.0, 3.0};
  more.time_s = 12.0;
  field.stamp(more);
  CHECK(places.write() == failed);
  CHECK(take_rows(field, failed, times, taken));
  CHECK(taken > lost_rows);
  u32 missing = 0;
  u32 twice = 0;
  for (u32 row = 0; row < k_ring_side; ++row) {
    if (lost[row] != 0u && times[row] == 0u) ++missing;
    if (times[row] > 1u) ++twice;
  }
  CHECK(missing == 0u);
  CHECK(twice == 0u);
  field.commit_taken();
  places.commit();
  // Committed: the other two regions take the same rows once, and none of the three any again.
  const u32 owed = taken;
  for (u32 k = 1; k < FramePlaces::k_places; ++k) {
    CHECK(take_rows(field, places.write(), times, taken));
    CHECK(taken == owed);
    field.commit_taken();
    places.commit();
  }
  for (u32 k = 0; k < FramePlaces::k_places; ++k) {
    CHECK(take_rows(field, places.write(), times, taken));
    CHECK(taken == 0u);
    field.commit_taken();
    places.commit();
  }
}

TEST_CASE("renderer: whatever recordings fail, a committed one reads the trail as it stands") {
  constexpr u32 k_steps = 7;
  TrailConfig config = small_config();
  config.side = k_side;
  TrailField start(config);
  start.set_slots(FramePlaces::k_places);
  TrailStamp first;
  first.at = WorldPos{-1.0, 0.0, -1.25};
  first.time_s = 5.0;
  start.stamp(first);
  REQUIRE(start.allocated());
  u32 stale = 0;
  u32 stale_remade = 0;
  for (u32 fails = 0; fails < (1u << k_steps); ++fails) {
    stale += stale_regions(start, k_steps, fails, ~0u, true);
    // A renderer made again starts at the first place, which need not be the one that failed: the
    // rows are owed to the region they were taken from.
    for (u32 at = 1; at < k_steps; ++at)
      stale_remade += stale_regions(start, k_steps, fails, at, true);
  }
  CHECK(stale == 0u);
  CHECK(stale_remade == 0u);
  // The count has teeth: with every take taken for good, as it was, the recording after a failed
  // one reads a region without the rows (here recording 1's, the region's whole first upload), and
  // with none failed there is nothing to lose.
  CHECK(stale_regions(start, k_steps, 0u, ~0u, false) == 0u);
  CHECK(stale_regions(start, k_steps, 1u << 1, ~0u, false) > 0u);
}

#if ENGINE_RENDERER_TESTS_FLORA

#include "shadow_fixture.h"

#include <core/memory/memory.h>
#include <domain/gfx/resources.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <test_temp_dir.h>

#include <fstream>
#include <string>

using namespace engine::renderer::shadow_fixture;

namespace {

constexpr const char* k_trail_sward =
    R"({"species":"sward","sward":{"species":"perennial_ryegrass","blades_m2":192,"density":0.5,)"
    R"("tillers_per_clump":4,"leaves_per_tiller":3,"clumpiness":0.6,"seed":8801,)"
    R"("triangle_budget":2400,"card_px":32}})";
constexpr u32 k_tw = 960;
constexpr u32 k_th = 720;

struct TrailTunable {
  tunables::Tunable* tunable = nullptr;
  std::string previous;
  TrailTunable(const char* name, const char* value) {
    tunable = tunables::find(name);
    REQUIRE_MESSAGE(tunable != nullptr, name);
    tunable->append_value(previous);
    REQUIRE(tunable->set_from_text(value));
  }
  ~TrailTunable() {
    if (tunable != nullptr) (void)tunable->set_from_text(previous);
  }
};

enum class Walked { None, Line, LineRecovered };

struct TrailShot {
  CapturedFrame frame;
  bool available = true;
  std::string why;
  u64 device_bytes = 0;
  u64 host_bytes = 0;
  bool allocated = false;
  i32 corner_j_first = 0;
  i32 corner_j_last = 0;
};

// Two sward patches side by side, 3 m apart along x, seen from 4 m up and 5 m back; `walked` a
// line stamped across the first along x, read at once or after its cover's time.
bool draw_patches(const gfx::Device& device, const test::TempDir& tmp, RasterMode raster,
                  Walked walked, TrailShot& out, std::string& error) {
  SceneDesc desc;
  desc.meshes.push_back(tmp.file("sward.flora.json"));
  desc.ddc = tmp.file("ddc");
  desc.cache = true;
  for (u32 i = 0; i < 2; ++i) {
    SceneInstance p;
    p.mesh = 0;
    p.transform.position = Vec3{-1.5f + 3.0f * static_cast<f32>(i), 0.0f, 0.0f};
    desc.instances.push_back(p);
  }
  SceneData data;
  if (!load_scene(desc, data, error)) return false;
  RenderSettings settings;
  settings.raster = raster;
  settings.shadows = ShadowMode::Off;
  settings.lights = false;
  ResolvedSettings resolved;
  resolve_settings(settings, device.features(), &data, resolved);
  const RenderAvailability availability = check_availability(resolved, device.features());
  if (availability != RenderAvailability::Ok) {
    out.available = false;
    out.why = unavailable_reason(availability, device);
    return true;
  }
  if (!resolved.flora_motion) {
    out.available = false;
    out.why = "the field is not posed here";
    return true;
  }
  GpuScene scene;
  if (!scene.create(device, data, resolved, &error)) return false;
  SceneRenderer renderer;
  SceneRenderer::Desc rd;
  rd.width = k_tw;
  rd.height = k_th;
  if (!renderer.create(device, scene, resolved, rd, &error)) return false;
  const f64 t0 = 50.0;
  if (walked != Walked::None) {
    // The engine's own call: across the first patch's middle, a walker's two passes.
    TrailField& field = scene.trail().field();
    const f32 strength = trail_stamp_strength(field.config().pass, field.config().step_m, 0.3f);
    for (u32 pass = 0; pass < 2; ++pass) {
      for (u32 k = 0; k <= 12; ++k) {
        TrailStamp s;
        s.at = WorldPos{-3.0 + 0.25 * static_cast<f64>(k), 0.0, 0.0};
        s.direction = Vec2{1.0f, 0.0f};
        s.strength = strength;
        s.time_s = t0;
        field.stamp(s);
      }
    }
    out.corner_j_first = field.corner_j();
  }
  FrameDesc frame;
  frame.camera.position = absolute(WorldPos::origin(), Vec3{0.0f, 4.0f, 5.0f});
  frame.camera.target = absolute(WorldPos::origin(), Vec3{0.0f, 0.0f, -0.5f});
  frame.world_time_s = walked == Walked::LineRecovered ? t0 + 4.0 * 3600.0 + 1.0 : t0 + 1.0;
  frame.flora.wind_set = true;
  frame.flora.wind_strength = 0.0f;  // calm: what moves is the trail
  CaptureChannels channels;
  channels.ids = true;
  channels.depth = true;
  bool ok = renderer.capture(frame, channels, out.frame, &error) &&
            renderer.capture(frame, channels, out.frame, &error) &&
            renderer.capture(frame, channels, out.frame, &error);
  out.device_bytes = scene.trail().device_bytes();
  out.host_bytes = scene.trail().field().host_bytes();
  out.allocated = scene.trail().field().allocated();
  out.corner_j_last = scene.trail().field().corner_j();
  renderer.destroy();
  scene.destroy();
  return ok;
}

// Pixels of instance `instance` (in either capture) that differ in id or depth between the two.
u32 patch_differs(const CapturedFrame& a, const CapturedFrame& b, u32 instance, u32& pixels) {
  u32 differ = 0;
  pixels = 0;
  for (u32 px = 0; px < k_tw * k_th; ++px) {
    const bool in_a = a.depth[px] != 0.0f && a.ids[u64{px} * k_id_words] == instance;
    const bool in_b = b.depth[px] != 0.0f && b.ids[u64{px} * k_id_words] == instance;
    if (!in_a && !in_b) continue;
    ++pixels;
    const bool same = std::memcmp(&a.ids[u64{px} * k_id_words], &b.ids[u64{px} * k_id_words],
                                  k_id_words * sizeof(u32)) == 0 &&
                      std::memcmp(&a.depth[px], &b.depth[px], sizeof(f32)) == 0;
    differ += same ? 0u : 1u;
  }
  return differ;
}

u32 frame_differs(const CapturedFrame& a, const CapturedFrame& b) {
  u32 n = 0;
  for (u32 px = 0; px < k_tw * k_th; ++px) {
    const bool same = std::memcmp(&a.ids[u64{px} * k_id_words], &b.ids[u64{px} * k_id_words],
                                  k_id_words * sizeof(u32)) == 0 &&
                      std::memcmp(&a.depth[px], &b.depth[px], sizeof(f32)) == 0 &&
                      std::memcmp(&a.color[u64{px} * 4], &b.color[u64{px} * 4], 4) == 0;
    n += same ? 0u : 1u;
  }
  return n;
}

}  // namespace

TEST_CASE("renderer: a walked sward patch lies down, its neighbour does not, and both recover") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const test::TempDir tmp("renderer_trail_field");
  REQUIRE(tmp.ok());
  {
    std::ofstream file(tmp.file("sward.flora.json"), std::ios::binary);
    file << k_trail_sward;
    REQUIRE(file.good());
  }
  const TrailTunable cells("renderer.trail.cells", "64");
  for (const RasterMode raster : {RasterMode::Hardware, RasterMode::RayTrace}) {
    CAPTURE(static_cast<u32>(raster));
    std::string error;
    TrailShot off;
    {
      const TrailTunable enabled("renderer.trail.enabled", "false");
      REQUIRE_MESSAGE(draw_patches(gpu.device, tmp, raster, Walked::None, off, error), error);
    }
    if (!off.available) {
      MESSAGE("path " << static_cast<u32>(raster) << " unavailable here: " << off.why);
      continue;
    }
    const TrailTunable enabled("renderer.trail.enabled", "true");
    TrailShot none;
    TrailShot walked;
    TrailShot recovered;
    REQUIRE_MESSAGE(draw_patches(gpu.device, tmp, raster, Walked::None, none, error), error);
    REQUIRE_MESSAGE(draw_patches(gpu.device, tmp, raster, Walked::Line, walked, error), error);
    REQUIRE_MESSAGE(draw_patches(gpu.device, tmp, raster, Walked::LineRecovered, recovered, error),
                    error);
    // Nothing stamped: nothing allocated, and the switch's bytes are the switch off's.
    CHECK_FALSE(none.allocated);
    CHECK(none.device_bytes == 0);
    CHECK(frame_differs(none.frame, off.frame) == 0);
    // Walked: the first patch draws differently, the second the same bytes.
    u32 pixels0 = 0;
    u32 pixels1 = 0;
    const u32 moved0 = patch_differs(walked.frame, off.frame, 0, pixels0);
    const u32 moved1 = patch_differs(walked.frame, off.frame, 1, pixels1);
    MESSAGE("path " << static_cast<u32>(raster) << ": walked patch " << moved0 << " of " << pixels0
                    << " pixels moved, its neighbour " << moved1 << " of " << pixels1
                    << "; the field " << walked.host_bytes << " B on the host, "
                    << walked.device_bytes << " B on the card; the window's corner row "
                    << walked.corner_j_first << " -> " << walked.corner_j_last);
    CHECK(pixels0 > 100);
    CHECK(pixels1 > 100);
    CHECK(moved0 * 10 > pixels0);  // a tenth of the walked patch's pixels at least
    CHECK(moved1 == 0);
    CHECK(walked.host_bytes == 64u * 64u * sizeof(gfx::TrailCell));
    CHECK(walked.device_bytes == walked.host_bytes * k_joint_slots);
    // The eye stands 5 m south of the line: the window followed it and the trail is still drawn.
    CHECK(walked.corner_j_last != walked.corner_j_first);
    // After the cover's time: the unwalked bytes again.
    CHECK(frame_differs(recovered.frame, off.frame) == 0);
  }
}

namespace {

// **A general trail scene** (the mend's cases): sward patches at `at` (plus `origin`, whole world
// cells), lines of stamps along +x at the given z's, passed `passes` times, a camera from `eye` to
// `target` (plus `origin`), and the instances' own padding `padding` (the reference's "widest").
struct TrailScene {
  RasterMode raster = RasterMode::Hardware;
  ShadowMode shadows = ShadowMode::Off;
  f32 lod_px = 1.0f;
  WorldPos origin{};
  f32 padding = 0.0f;
  Vec3 eye{0.0f, 4.0f, 5.0f};
  Vec3 target{0.0f, 0.0f, -0.5f};
  f32 first_x = -1.5f;  // patches from here along x, `count` of them `step` apart, at z = 0
  f32 step = 3.0f;
  u32 count = 2;
  f32 line_from = -3.0f;
  f32 line_to = 0.0f;
  f32 line_z[5] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
  u32 lines = 1;
  u32 passes = 2;
};

bool draw_trail(const gfx::Device& device, const test::TempDir& tmp, const TrailScene& ts,
                bool stamped, TrailShot& out, std::string& error) {
  SceneDesc desc;
  desc.meshes.push_back(tmp.file("sward.flora.json"));
  desc.ddc = tmp.file("ddc");
  desc.cache = true;
  for (u32 i = 0; i < ts.count; ++i) {
    SceneInstance p;
    p.mesh = 0;
    p.origin = ts.origin;
    p.transform.position = Vec3{ts.first_x + ts.step * static_cast<f32>(i), 0.0f, 0.0f};
    p.bounds_padding = ts.padding;
    desc.instances.push_back(p);
  }
  SceneData data;
  if (!load_scene(desc, data, error)) return false;
  RenderSettings settings;
  settings.raster = ts.raster;
  settings.shadows = ts.shadows;
  settings.lights = ts.shadows != ShadowMode::Off;
  settings.lod_px = ts.lod_px;
  ResolvedSettings resolved;
  resolve_settings(settings, device.features(), &data, resolved);
  const RenderAvailability availability = check_availability(resolved, device.features());
  if (availability != RenderAvailability::Ok || !resolved.flora_motion) {
    out.available = false;
    out.why = availability != RenderAvailability::Ok ? unavailable_reason(availability, device)
                                                     : std::string("the field is not posed here");
    return true;
  }
  GpuScene scene;
  if (!scene.create(device, data, resolved, &error)) return false;
  SceneRenderer renderer;
  SceneRenderer::Desc rd;
  rd.width = k_tw;
  rd.height = k_th;
  if (!renderer.create(device, scene, resolved, rd, &error)) return false;
  const f64 t0 = 50.0;
  if (stamped) {
    TrailField& field = scene.trail().field();
    const f32 strength = trail_stamp_strength(field.config().pass, field.config().step_m, 0.3f);
    for (u32 pass = 0; pass < ts.passes; ++pass) {
      for (u32 l = 0; l < ts.lines; ++l) {
        for (f32 x = ts.line_from; x <= ts.line_to; x += 0.25f) {
          TrailStamp s;
          s.at = WorldPos{ts.origin.x + static_cast<f64>(x), ts.origin.y,
                          ts.origin.z + static_cast<f64>(ts.line_z[l])};
          s.direction = Vec2{1.0f, 0.0f};
          s.strength = strength;
          s.time_s = t0;
          field.stamp(s);
        }
      }
    }
  }
  FrameDesc frame;
  frame.camera.position = absolute(ts.origin, ts.eye);
  frame.camera.target = absolute(ts.origin, ts.target);
  frame.world_time_s = t0 + 1.0;
  frame.flora.wind_set = true;
  frame.flora.wind_strength = 0.0f;
  CaptureChannels channels;
  channels.ids = true;
  channels.depth = true;
  bool ok = renderer.capture(frame, channels, out.frame, &error) &&
            renderer.capture(frame, channels, out.frame, &error) &&
            renderer.capture(frame, channels, out.frame, &error);
  out.device_bytes = scene.trail().device_bytes();
  out.host_bytes = scene.trail().field().host_bytes();
  out.allocated = scene.trail().field().allocated();
  renderer.destroy();
  scene.destroy();
  return ok;
}

void write_sward(const test::TempDir& tmp) {
  std::ofstream file(tmp.file("sward.flora.json"), std::ios::binary);
  file << k_trail_sward;
  REQUIRE(file.good());
}

}  // namespace

// **Culling never changes the picture with a trail laid** (M2): a row of patches across the
// frame's left edge, every blade laid the whole way into the picture at the widest angle the
// tunable takes, and a second row behind the first, so laid tips swing out of the frustum's edge
// and from behind the patches in front. The instances' spheres are padded for the trail's angle
// (GpuScene::flora_padding_of); the reference pads them by 100 m, which no cull rejects, at the
// same cut (`lod_px` so fine both cuts are the leaves). Hardware rasterizer, and with traced
// shadows where the device traces: 0 pixels differ.
TEST_CASE("renderer: a laid trail at the frame's edge is culled by spheres that hold it") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const test::TempDir tmp("renderer_trail_cull");
  REQUIRE(tmp.ok());
  write_sward(tmp);
  const TrailTunable cells("renderer.trail.cells", "64");
  const TrailTunable enabled("renderer.trail.enabled", "true");
  const TrailTunable angle("renderer.trail.angle", "1.5");
  const bool traces =
      gpu.device.features().ray_query && gpu.device.features().acceleration_structure;
  for (const ShadowMode shadows : {ShadowMode::Off, ShadowMode::RayTraced}) {
    if (shadows == ShadowMode::RayTraced && !traces) {
      MESSAGE("traced shadows skipped: the device traces no rays");
      continue;
    }
    CAPTURE(static_cast<u32>(shadows));
    TrailScene ts;
    ts.shadows = shadows;
    ts.lod_px = 0.05f;
    ts.first_x = -7.0f;
    ts.step = 0.35f;
    ts.count = 20;
    ts.eye = Vec3{0.0f, 1.2f, 3.0f};
    ts.target = Vec3{0.0f, 0.2f, -1.0f};
    ts.line_from = -8.0f;
    ts.line_to = 0.0f;
    ts.line_z[0] = -0.6f;
    ts.line_z[1] = -0.3f;
    ts.line_z[2] = 0.0f;
    ts.line_z[3] = 0.3f;
    ts.line_z[4] = 0.6f;
    ts.lines = 5;
    ts.passes = 6;
    std::string error;
    TrailShot culled;
    TrailShot widest;
    TrailShot upright;
    REQUIRE_MESSAGE(draw_trail(gpu.device, tmp, ts, true, culled, error), error);
    if (!culled.available) {
      MESSAGE("unavailable here: " << culled.why);
      continue;
    }
    TrailScene wide = ts;
    wide.padding = 100.0f;
    REQUIRE_MESSAGE(draw_trail(gpu.device, tmp, wide, true, widest, error), error);
    REQUIRE_MESSAGE(draw_trail(gpu.device, tmp, ts, false, upright, error), error);
    TrailShot upright_widest;
    REQUIRE_MESSAGE(draw_trail(gpu.device, tmp, wide, false, upright_widest, error), error);
    u32 covered = 0;
    u32 lost_ids = 0;  // the visibility buffer: ids and depth
    for (u32 px = 0; px < k_tw * k_th; ++px) {
      covered += widest.frame.depth[px] != 0.0f ? 1u : 0u;
      const bool same =
          std::memcmp(&culled.frame.ids[u64{px} * k_id_words],
                      &widest.frame.ids[u64{px} * k_id_words], k_id_words * sizeof(u32)) == 0 &&
          std::memcmp(&culled.frame.depth[px], &widest.frame.depth[px], sizeof(f32)) == 0;
      lost_ids += same ? 0u : 1u;
    }
    const u32 laid = frame_differs(culled.frame, upright.frame);
    const u32 lost = frame_differs(culled.frame, widest.frame);
    const u32 lost_upright = frame_differs(upright.frame, upright_widest.frame);
    MESSAGE("trail at the edge: " << covered << " pixels drawn, " << laid
                                  << " moved by the trail; against the unculled reference "
                                  << lost_ids << " differ in id or depth, " << lost
                                  << " in anything (" << lost_upright << " with nothing laid)");
    CHECK(covered > 2000);
    CHECK(laid > 1000);
    CHECK(lost_ids == 0);
    // Rasterized and unshadowed, the whole picture. With traced shadows the visibility buffer: the
    // reference's own cut off the screen is not the culled run's (its 100 m spheres hold every
    // cluster at the finest level, the culled run's off-screen casters are at their own), which
    // shades the picture differently with nothing laid too (`lost_upright`), so its colour is said,
    // not held.
    if (shadows == ShadowMode::Off) CHECK(lost == 0);
  }
}

// **The frame loop with the trail on allocates nothing** (decision 4; AGENTS.md, "No allocations
// in the frame loop"): a walker crossing the patches at 1.4 m/s, stamping every frame through the
// host's own path (`FrameFlora::walker`, as engine-view's walker sets it), the window following
// it over several moves; over the second half, the frame's thread makes no engine allocation and
// no device buffer, with the trail on, as with it off.
TEST_CASE("renderer: a walk laying a trail allocates nothing in steady state") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const test::TempDir tmp("renderer_trail_frames");
  REQUIRE(tmp.ok());
  write_sward(tmp);
  const TrailTunable cells("renderer.trail.cells", "64");
  static const mem::TagId k_tag = mem::register_tag("trail-walk-frames");
  u64 allocations[2] = {};
  u64 buffers[2] = {};
  u32 stamps = 0;
  i32 corner_first = 0;
  i32 corner_last = 0;
  u64 copied = 0;
  for (u32 on = 0; on < 2; ++on) {
    const TrailTunable enabled("renderer.trail.enabled", on != 0 ? "true" : "false");
    SceneDesc desc;
    desc.meshes.push_back(tmp.file("sward.flora.json"));
    desc.ddc = tmp.file("ddc");
    desc.cache = true;
    for (u32 i = 0; i < 12; ++i) {
      SceneInstance p;
      p.mesh = 0;
      p.transform.position = Vec3{-2.0f + 3.0f * static_cast<f32>(i), 0.0f, 0.0f};
      desc.instances.push_back(p);
    }
    SceneData data;
    std::string error;
    REQUIRE_MESSAGE(load_scene(desc, data, error), error);
    RenderSettings settings;
    settings.shadows = ShadowMode::Off;
    settings.lights = false;
    ResolvedSettings resolved;
    resolve_settings(settings, gpu.device.features(), &data, resolved);
    if (check_availability(resolved, gpu.device.features()) != RenderAvailability::Ok ||
        !resolved.flora_motion) {
      MESSAGE("the field is not drawn here");
      return;
    }
    GpuScene scene;
    REQUIRE_MESSAGE(scene.create(gpu.device, data, resolved, &error), error);
    SceneRenderer renderer;
    SceneRenderer::Desc rd;
    rd.width = k_tw;
    rd.height = k_th;
    REQUIRE_MESSAGE(renderer.create(gpu.device, scene, resolved, rd, &error), error);
    constexpr u32 k_frames = 240;  // 1.4 m/s at 60 Hz for 4 s, then the counted half
    for (u32 f = 0; f < k_frames; ++f) {
      // 0.1 m a frame (6 m/s) so the 16 m window moves several times in the counted half.
      const f64 x = -3.0 + 0.1 * static_cast<f64>(f);
      FrameDesc frame;
      frame.frame_index = f;
      frame.world_time_s = 50.0 + static_cast<f64>(f) / 60.0;
      frame.camera.position = WorldPos{x, 1.6, 4.0};
      frame.camera.target = WorldPos{x, 0.0, -1.0};
      frame.flora.wind_set = true;
      frame.flora.wind_strength = 0.0f;
      frame.flora.walker = true;
      frame.flora.walker_feet = WorldPos{x, 0.0, 0.0};
      frame.flora.walker_radius = 0.3f;
      const u64 a0 = mem::stats(k_tag).allocation_count;
      const u64 b0 = gfx::buffers_created_on_thread();
      {
        const mem::TagScope scope(k_tag);
        renderer.begin_frame();
        REQUIRE_MESSAGE(renderer.submit_frame(frame, &error) != 0, error);
      }
      if (f >= k_frames / 2) {
        allocations[on] += mem::stats(k_tag).allocation_count - a0;
        buffers[on] += gfx::buffers_created_on_thread() - b0;
        if (on != 0) copied += scene.trail().copied_bytes();
      }
      if (on != 0 && f == k_frames / 2) corner_first = scene.trail().field().corner_i();
    }
    if (on != 0) {
      stamps = scene.trail().field().stamps();
      corner_last = scene.trail().field().corner_i();
    }
    renderer.destroy();
    scene.destroy();
  }
  MESSAGE("the counted half: " << allocations[0] << " allocations and " << buffers[0]
                               << " buffers off, " << allocations[1] << " and " << buffers[1]
                               << " on; " << stamps << " stamps, the window's corner column "
                               << corner_first << " -> " << corner_last << ", " << copied
                               << " bytes copied up");
  CHECK(stamps > 80);                  // 24 m at a stamp every 0.25 m
  CHECK(corner_last != corner_first);  // the window moved in the counted half
  CHECK(copied > 0);
  CHECK(allocations[1] == allocations[0]);
  CHECK(allocations[1] == 0);
  CHECK(buffers[1] == 0);
}

// **A trail moved by whole world cells draws the same bytes** (decision 5; ADR-0053; the model is
// world_translation_tests.cpp): the patches, the camera and the stamps two cells east and three
// north of the first draw, and far out (1,000 cells), give the first draw's ids, depth and colour.
TEST_CASE("renderer: a laid trail moved by whole world cells draws the same bytes") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const test::TempDir tmp("renderer_trail_cells");
  REQUIRE(tmp.ok());
  write_sward(tmp);
  const TrailTunable cells("renderer.trail.cells", "64");
  const TrailTunable enabled("renderer.trail.enabled", "true");
  TrailScene ts;
  std::string error;
  TrailShot home;
  REQUIRE_MESSAGE(draw_trail(gpu.device, tmp, ts, true, home, error), error);
  if (!home.available) {
    MESSAGE("unavailable here: " << home.why);
    return;
  }
  TrailShot upright;
  REQUIRE_MESSAGE(draw_trail(gpu.device, tmp, ts, false, upright, error), error);
  const u32 laid = frame_differs(home.frame, upright.frame);
  CHECK(laid > 100);
  for (const f64 cells_out : {2.0, 1000.0}) {
    TrailScene moved = ts;
    moved.origin = WorldPos{cells_out * k_world_cell_m, 0.0, -1.5 * cells_out * k_world_cell_m};
    TrailShot there;
    REQUIRE_MESSAGE(draw_trail(gpu.device, tmp, moved, true, there, error), error);
    const u32 differ = frame_differs(home.frame, there.frame);
    MESSAGE(cells_out << " cells out: " << differ << " pixels differ; the trail moved " << laid);
    CHECK(differ == 0);
  }
}

// **The rows a failed recording took go up with the next one** (R423): a line laid across the
// first patch until every region of the card's copy holds it, then a second line across the
// other patch and a recording that a frame step fails after the trail's rows were taken (as
// engine-host's failed call, after which it draws on). The three captures after it read the three
// regions, the failed recording's among them, and are one picture with both lines in it; with the
// take left as it was, the one drawn from the failed recording's region lacks the second line.
namespace {

struct TrailFailure {
  bool fail = false;
  u32 failures = 0;
};

bool trail_failing_step(const FrameStepContext&, void* user, std::string* error) {
  TrailFailure& step = *static_cast<TrailFailure*>(user);
  if (!step.fail) return true;
  step.fail = false;
  ++step.failures;
  if (error != nullptr) *error = "the test step failed";
  return false;
}

}  // namespace

TEST_CASE("renderer: the frame after a failed recording draws the trail laid before it") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const test::TempDir tmp("renderer_trail_failed");
  REQUIRE(tmp.ok());
  write_sward(tmp);
  const TrailTunable cells("renderer.trail.cells", "64");
  const TrailTunable enabled("renderer.trail.enabled", "true");
  SceneDesc desc;
  desc.meshes.push_back(tmp.file("sward.flora.json"));
  desc.ddc = tmp.file("ddc");
  desc.cache = true;
  for (u32 i = 0; i < 2; ++i) {
    SceneInstance p;
    p.mesh = 0;
    p.transform.position = Vec3{-1.5f + 3.0f * static_cast<f32>(i), 0.0f, 0.0f};
    desc.instances.push_back(p);
  }
  SceneData data;
  std::string error;
  REQUIRE_MESSAGE(load_scene(desc, data, error), error);
  RenderSettings settings;
  settings.shadows = ShadowMode::Off;
  settings.lights = false;
  ResolvedSettings resolved;
  resolve_settings(settings, gpu.device.features(), &data, resolved);
  if (check_availability(resolved, gpu.device.features()) != RenderAvailability::Ok ||
      !resolved.flora_motion) {
    MESSAGE("the field is not drawn here");
    return;
  }
  GpuScene scene;
  REQUIRE_MESSAGE(scene.create(gpu.device, data, resolved, &error), error);
  SceneRenderer renderer;
  SceneRenderer::Desc rd;
  rd.width = k_tw;
  rd.height = k_th;
  rd.frames_in_flight = 2;  // where the owner says which region a frame was drawn from
  REQUIRE_MESSAGE(renderer.create(gpu.device, scene, resolved, rd, &error), error);
  TrailFailure step;
  REQUIRE_MESSAGE(
      renderer.add_frame_step(trail_failing_step, nullptr, &step, "test trail fail", &error),
      error);
  const f64 t0 = 50.0;
  const auto lay = [&](f64 from_x) {  // a walker's two passes over 3 m
    TrailField& field = scene.trail().field();
    const f32 strength = trail_stamp_strength(field.config().pass, field.config().step_m, 0.3f);
    for (u32 k = 0; k < 26; ++k) {
      TrailStamp s;
      s.at = WorldPos{from_x + 0.25 * static_cast<f64>(k % 13), 0.0, 0.0};
      s.strength = strength;
      s.time_s = t0;
      field.stamp(s);
    }
  };
  FrameDesc frame;
  frame.camera.position = absolute(WorldPos::origin(), Vec3{0.0f, 4.0f, 5.0f});
  frame.camera.target = absolute(WorldPos::origin(), Vec3{0.0f, 0.0f, -0.5f});
  frame.world_time_s = t0 + 1.0;
  frame.flora.wind_set = true;
  frame.flora.wind_strength = 0.0f;  // calm: what moves is the trail
  CaptureChannels channels;
  channels.ids = true;
  channels.depth = true;
  const FramePlaces& places = renderer.frame_places();

  lay(-3.0);
  CapturedFrame before;
  for (u32 k = 0; k < 2 * FramePlaces::k_places; ++k)
    REQUIRE_MESSAGE(renderer.capture(frame, channels, before, &error), error);
  REQUIRE(scene.trail().copied_bytes() == 0u);  // every region holds the first line

  lay(0.25);
  step.fail = true;
  CapturedFrame shot;
  CHECK_FALSE(renderer.capture(frame, channels, shot, &error));
  REQUIRE(step.failures == 1u);
  const u64 lost = scene.trail().copied_bytes();
  REQUIRE(lost > 0u);  // the failed recording had taken the second line's rows
  const FramePlace failed = places.write();

  CapturedFrame after[FramePlaces::k_places];
  bool from_failed = false;
  u32 single = 0;  // captures of one recording: the ones whose copied bytes are one take's
  for (u32 k = 0; k < FramePlaces::k_places; ++k) {
    CAPTURE(k);
    const u64 commits = places.commits();
    REQUIRE_MESSAGE(renderer.capture(frame, channels, after[k], &error), error);
    // Each region takes the same rows, the failed recording's with the first of them.
    if (places.commits() == commits + 1) {
      CHECK(scene.trail().copied_bytes() == lost);
      ++single;
    }
    FramePlace drawn;
    REQUIRE(places.previous(drawn));
    from_failed = from_failed || drawn == failed;
  }
  CHECK(from_failed);  // the fixture's premise: a picture was read from the failed one's region
  const CapturedFrame& whole = after[FramePlaces::k_places - 1];
  u32 pixels = 0;
  const u32 laid = patch_differs(whole, before, 1, pixels);
  u32 differ[FramePlaces::k_places] = {};
  for (u32 k = 0; k < FramePlaces::k_places; ++k)
    differ[k] = frame_differs(after[k], whole);
  MESSAGE("the trail after a failure: " << lost << " bytes taken again, " << laid << " of "
                                        << pixels << " pixels laid; the first two frames differ "
                                        << "from the last by " << differ[0] << " and "
                                        << differ[1] << "; " << single << " of "
                                        << FramePlaces::k_places
                                        << " captures were one recording");
  CHECK(pixels > 100u);
  CHECK(laid * 10 > pixels);  // the second line is in the picture
  CHECK(differ[0] == 0u);
  CHECK(differ[1] == 0u);
  renderer.remove_frame_step(trail_failing_step, &step);
  renderer.destroy();
  scene.destroy();
}
#endif  // ENGINE_RENDERER_TESTS_FLORA
