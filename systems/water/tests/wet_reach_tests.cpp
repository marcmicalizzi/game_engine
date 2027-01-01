// The wet ground's reach table on the CPU (roadmap R330; docs/subsystems/water.md, "The wet
// ground's reach table"): no device. The table answers before the walk, so what is held is that it
// never refuses a point the walk finds something at, over seeded bodies, swashes, tides and banks
// in instances of different cells; that it does so because of what the builder marks (a table built
// with the stretches' reach left out misses some); that it refuses dry ground, which is all it is
// for; its bytes for a stated extent; and that the switch moves a pipeline's word only when on.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/gfx/cluster_cull.h>
#include <domain/gfx/gi_cache.h>
#include <domain/gfx/glossy_reflect.h>
#include <domain/gfx/highlight_occlusion.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/reflect_cut.h>
#include <domain/gfx/resolve_classes.h>
#include <domain/gfx/snow_cover.h>
#include <domain/gfx/standing_water.h>
#include <domain/gfx/sun_disc.h>
#include <domain/gfx/sward_card.h>
#include <domain/gfx/sward_shade.h>
#include <domain/gfx/vertex_color.h>
#include <domain/gfx/visibility_resolve.h>
#include <domain/gfx/water_whitecaps.h>
#include <domain/gfx/wet_ground.h>
#include <domain/gfx/wet_reach.h>
#include <domain/gfx/wet_surface.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/scene_pipeline_list.h>
#include <systems/renderer/water_reach.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>

using namespace engine;
using namespace engine::renderer;

namespace {

// SplitMix64 (public domain): the same worlds on every machine.
struct Rng {
  u64 state = 0;
  u64 next() {
    state += 0x9e3779b97f4a7c15ull;
    u64 z = state;
    z = (z ^ (z >> 30u)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27u)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31u);
  }
  f32 between(f32 a, f32 b) {
    return a + (b - a) * static_cast<f32>(static_cast<f64>(next() >> 11u) / 9007199254740992.0);
  }
};

// Shore records as the GPU scene writes them: the bodies', then the banks' tree in `reference`'s
// frame.
struct World {
  Vector<gfx::InstanceDesc> instances;
  Vector<gfx::WaterShore> shores;
  Vector<gfx::WaterShore> stretches;  // the tree's leaves, in the reference's frame
  u32 bodies = 0;
  u32 reference = 0;
};

gfx::InstanceDesc place(Vec3i cell, Vec3 at) {
  gfx::InstanceDesc d;
  d.cell = cell;
  d.rows[0].w = at.x;
  d.rows[1].w = at.y;
  d.rows[2].w = at.z;
  return d;
}

// Four bodies (a still one, a swash, a tide with a swash, one that wets nothing), each in its own
// instance, and three brooks of 40 stretches: a wandering one, one that falls 3 m in a stretch with
// its spray, and one with stretches of no length. The bodies' instances stand up to `apart` world
// cells (64 m) from the grid's middle.
World world_of(u64 seed, f32 apart = 9.0f) {
  Rng rng{seed};
  World w;
  for (u32 i = 0; i < 4; ++i) {
    // In braces, which draw left to right on every compiler; a call's arguments need not.
    const Vec3 cell{rng.between(-apart, apart), rng.between(-1.0f, 2.0f),
                    rng.between(-apart, apart)};
    const Vec3 at{rng.between(0.0f, 64.0f), rng.between(0.0f, 64.0f), rng.between(0.0f, 64.0f)};
    w.instances.push_back(place(
        Vec3i{static_cast<i32>(cell.x), static_cast<i32>(cell.y), static_cast<i32>(cell.z)}, at));
    gfx::WaterShore s;
    s.instance = i;
    s.wet_m = i == 3 ? 0.0f : rng.between(0.05f, 1.0f);
    if (i == 1 || i == 2) {
      s.run_up_m = rng.between(0.05f, 0.8f);
      s.period_s = 3.0f;
    }
    if (i == 2) s.tide_m = rng.between(0.1f, 0.6f);
    const f32 half = rng.between(20.0f, 200.0f);
    s.lo = Vec2{-half, -half * 0.5f};
    s.hi = Vec2{half * 0.75f, half};
    w.shores.push_back(s);
  }
  w.bodies = w.shores.size();
  w.reference = w.instances.size();
  w.instances.push_back(place(Vec3i{2, 0, -3}, Vec3{11.25f, 7.5f, 40.0f}));
  for (u32 brook = 0; brook < 3; ++brook) {
    Vec3 at{rng.between(-300.0f, 300.0f), rng.between(5.0f, 40.0f), rng.between(-300.0f, 300.0f)};
    f32 heading = rng.between(0.0f, 6.28f);
    f32 half = rng.between(0.3f, 3.0f);
    for (u32 k = 0; k < 40; ++k) {
      const bool fall = brook == 1 && k == 20;
      const f32 run = brook == 2 && k % 8 == 7 ? 0.0f : rng.between(2.0f, 14.0f);
      heading += rng.between(-0.5f, 0.5f);
      const Vec3 to{at.x + run * std::cos(heading), at.y - (fall ? 3.0f : 0.02f * run),
                    at.z + run * std::sin(heading)};
      const f32 next_half = std::max(0.2f, half + rng.between(-0.3f, 0.3f));
      gfx::WaterShore s;
      s.wet_m = fall ? 1.9f : rng.between(0.1f, 0.45f);
      s.stretch_a = Vec4{at.x, at.z, at.y, half};
      s.stretch_b = Vec4{to.x, to.z, to.y, next_half};
      const f32 grow = std::max(half, next_half) + gfx::k_bank_run * s.wet_m;
      s.lo = Vec2{std::min(at.x, to.x) - grow, std::min(at.z, to.z) - grow};
      s.hi = Vec2{std::max(at.x, to.x) + grow, std::max(at.z, to.z) + grow};
      w.stretches.push_back(s);
      at = to;
      half = next_half;
    }
  }
  Vector<gfx::WaterShore> leaves = w.stretches;
  gfx::build_bank_tree(leaves, w.reference, 0xffffffffu, w.shores);
  return w;
}

// `reference`'s place less instance `i`'s, metres: what takes a point of the reference's frame into
// the instance's, as the shader's two subtractions do.
Vec3 from_reference(const World& w, u32 i, Vec3 p) {
  const gfx::InstanceDesc& a = w.instances[w.reference];
  const gfx::InstanceDesc& b = w.instances[i];
  const auto axis = [&](u32 r, i32 ca, i32 cb, f32 v) {
    return static_cast<f32>((static_cast<f64>(ca) - static_cast<f64>(cb)) * k_world_cell_m +
                            static_cast<f64>(a.rows[r].w) - static_cast<f64>(b.rows[r].w) +
                            static_cast<f64>(v));
  };
  return Vec3{axis(0, a.cell.x, b.cell.x, p.x), axis(1, a.cell.y, b.cell.y, p.y),
              axis(2, a.cell.z, b.cell.z, p.z)};
}
Vec3 to_reference(const World& w, u32 i, Vec3 p) {
  const Vec3 zero = from_reference(w, i, Vec3{0.0f, 0.0f, 0.0f});
  return Vec3{p.x - zero.x, p.y - zero.y, p.z - zero.z};
}

// Whether the walk (water_ground.slang, `water_ground_wetness_of`) asks a record's formula at
// a point of the reference's frame: a body's own height test in its box, or a bank that wets it. A
// body asked may still answer nothing (a swash's front is elsewhere): the table has to hold it.
bool walk_asks(const World& w, Vec3 p) {
  for (u32 b = 0; b < w.bodies; ++b) {
    const gfx::WaterShore& s = w.shores[b];
    const Vec3 local = from_reference(w, s.instance, p);
    if (local.x < s.lo.x || local.z < s.lo.y || local.x > s.hi.x || local.z > s.hi.y) continue;
    const bool swash = s.run_up_m > 0.0f && s.period_s > 0.0f;
    if (!swash && !(s.tide_m > 0.0f)) {
      if (s.wet_m > 0.0f && local.y >= 0.0f && local.y < s.wet_m) return true;
      continue;
    }
    const f32 top = std::max(s.wet_m, 1.5f * s.run_up_m) + s.tide_m;
    if (local.y < top && local.y > -s.tide_m - 1.5f * s.run_up_m) return true;
  }
  return gfx::bank_tree_saturation(w.shores, p, w.bodies) > 0.0f;
}

struct Tally {
  u32 asked = 0;    // points the walk asks a record at
  u32 missed = 0;   // of them, points the table refuses: none, ever
  u32 dry = 0;      // points it asks none at
  u32 refused = 0;  // of them, points the table refuses
};

// Points round every record, in its box and past it, from a metre under what it wets to a metre
// over, and on the table's own cell edges; then the places a record's own answer ends: a body's box
// at its corners and a stretch's reach across its two ends, each at the foot and the top of the
// heights it wets. Every one asked of the walk and of the table.
Tally compare(const World& w, const gfx::WetReach& reach, const Vector<u32>& cells, u64 seed) {
  Rng rng{seed};
  Tally t;
  const auto ask = [&](Vec3 p) {
    const bool held = gfx::wet_reach_holds(reach, cells, p);
    if (walk_asks(w, p)) {
      ++t.asked;
      t.missed += held ? 0u : 1u;
    } else {
      ++t.dry;
      t.refused += held ? 0u : 1u;
    }
  };
  // The two sides of the cell edge nearest `v`, one float apart.
  const auto edge = [&](f32 v, f32 origin, bool under) {
    const f32 c = std::floor((v - origin) * reach.inv_cell);
    const f32 at = origin + c / reach.inv_cell;
    return under ? std::nextafter(at, -1e9f) : at;
  };
  const auto both = [&](Vec3 p) {
    ask(p);
    const u64 pick = rng.next();
    ask(Vec3{edge(p.x, reach.origin.x, (pick & 1u) != 0u), p.y,
             edge(p.z, reach.origin.y, (pick & 2u) != 0u)});
  };
  for (u32 b = 0; b < w.bodies; ++b) {
    const gfx::WaterShore& s = w.shores[b];
    const f32 low = -s.tide_m - 1.5f * s.run_up_m - 1.0f;
    const f32 high = std::max(s.wet_m, 1.5f * s.run_up_m) + s.tide_m + 1.0f;
    for (u32 k = 0; k < 4000; ++k)
      both(to_reference(w, s.instance,
                        Vec3{rng.between(s.lo.x - 3.0f, s.hi.x + 3.0f), rng.between(low, high),
                             rng.between(s.lo.y - 3.0f, s.hi.y + 3.0f)}));
    const f32 foot = std::nextafter(low + 1.0f, 1e9f);
    const f32 top = std::nextafter(high - 1.0f, -1e9f);
    for (const f32 x : {s.lo.x, s.hi.x})
      for (const f32 z : {s.lo.y, s.hi.y})
        for (const f32 y : {foot, 0.0f, top})
          both(to_reference(w, s.instance, Vec3{x, y, z}));
  }
  for (const gfx::WaterShore& s : w.stretches) {
    const f32 low = std::min(s.stretch_a.z, s.stretch_b.z) - gfx::k_bank_below_m - 1.0f;
    const f32 high = std::max(s.stretch_a.z, s.stretch_b.z) + s.wet_m + 1.0f;
    for (u32 k = 0; k < 250; ++k)
      both(Vec3{rng.between(s.lo.x - 3.0f, s.hi.x + 3.0f), rng.between(low, high),
                rng.between(s.lo.y - 3.0f, s.hi.y + 3.0f)});
    const f32 dx = s.stretch_b.x - s.stretch_a.x, dz = s.stretch_b.y - s.stretch_a.y;
    const f32 run = std::sqrt(dx * dx + dz * dz);
    const Vec2 side = run > 0.0f ? Vec2{-dz / run, dx / run} : Vec2{1.0f, 0.0f};
    for (const Vec4 end : {s.stretch_a, s.stretch_b}) {
      const f32 reach_m = 0.999f * (end.w + gfx::k_bank_run * s.wet_m);
      for (const f32 across : {-reach_m, 0.0f, reach_m})
        for (const f32 y : {end.z - 0.999f * gfx::k_bank_below_m, end.z, end.z + 0.999f * s.wet_m})
          both(Vec3{end.x + side.x * across, y, end.y + side.y * across});
    }
  }
  return t;
}

u32 spec_value(const gfx::Specialization& spec, u32 id) {
  for (u32 i = 0; i < spec.count; ++i)
    if (spec.ids[i] == id) return spec.values[i];
  return ~0u;
}

// `renderer.water.wet_reach`, put back at the end.
struct Switch {
  Switch() = default;
  Switch(const Switch&) = delete;
  Switch& operator=(const Switch&) = delete;
  ~Switch() { (void)tunables::apply_overrides("renderer.water.wet_reach=false"); }
  void set(bool on) {
    REQUIRE(tunables::apply_overrides(on ? "renderer.water.wet_reach=true"
                                         : "renderer.water.wet_reach=false"));
  }
};

}  // namespace

TEST_CASE("wet reach: the table holds every point the walk asks a record at") {
  // The last two worlds' bodies stand up to 19 km out, where a float's step is a millimetre or two
  // and the table's cells are tens of metres wide.
  for (u64 seed = 1; seed <= 8; ++seed) {
    CAPTURE(seed);
    const World w = world_of(seed, seed > 6 ? 300.0f : 9.0f);
    gfx::WetReach reach;
    Vector<u32> cells;
    gfx::build_wet_reach(w.shores, w.instances, reach, cells);
    REQUIRE(reach.width > 0u);
    REQUIRE(cells.size() == reach.width * reach.height);
    CHECK(reach.reference == w.reference);
    CHECK(reach.cells_held > 0u);
    const Tally t = compare(w, reach, cells, seed * 7919u);
    MESSAGE("seed " << seed << ": " << reach.width << " x " << reach.height << " cells, "
                    << reach.cells_held << " held; " << t.asked << " points asked, " << t.missed
                    << " missed; " << t.dry << " dry, " << t.refused << " refused");
    CHECK(t.missed == 0u);
    CHECK(t.asked > 5000u);
    CHECK(t.refused > 1000u);
  }
}

// The case above fails when the builder marks too little: the same worlds, the table built from
// records whose stretches have no fringe, so neither their run past the bank nor their height.
TEST_CASE("wet reach: a table built without the stretches' reach misses points") {
  const World w = world_of(1);
  Vector<gfx::WaterShore> bare = w.shores;
  for (gfx::WaterShore& s : bare)
    if (s.stretch_a.w > 0.0f) s.wet_m = 0.0f;
  gfx::WetReach reach;
  Vector<u32> cells;
  gfx::build_wet_reach(bare, w.instances, reach, cells);
  REQUIRE(reach.width > 0u);
  const Tally t = compare(w, reach, cells, 7919u);
  MESSAGE(t.missed << " of " << t.asked << " points missed");
  CHECK(t.missed > 100u);
}

// What the table is for: over a body's box the ground above the fringe and the ground below the
// level is refused, whatever its place in the box, which a bit a cell could not do.
TEST_CASE("wet reach: dry ground inside a body's box is refused by its height") {
  Vector<gfx::InstanceDesc> instances;
  instances.push_back(place(Vec3i{5, 1, -4}, Vec3{3.0f, 2.0f, 1.0f}));
  gfx::WaterShore lake;
  lake.wet_m = 0.43f;
  lake.lo = Vec2{0.0f, 0.0f};
  lake.hi = Vec2{100.0f, 60.0f};
  Vector<gfx::WaterShore> shores;
  shores.push_back(lake);
  gfx::WetReach reach;
  Vector<u32> cells;
  gfx::build_wet_reach(shores, instances, reach, cells);
  // 100.5 m by 60.5 m with the margin, in 2 m cells.
  CHECK(reach.width == 51u);
  CHECK(reach.height == 31u);
  CHECK(cells.size() == 51u * 31u);
  CHECK(reach.cells_held == cells.size());
  CHECK(reach.inv_cell == 0.5f);
  for (const Vec2 at : {Vec2{0.0f, 0.0f}, Vec2{50.0f, 30.0f}, Vec2{100.0f, 60.0f}}) {
    CHECK(gfx::wet_reach_holds(reach, cells, Vec3{at.x, 0.0f, at.y}));
    CHECK(gfx::wet_reach_holds(reach, cells, Vec3{at.x, 0.429f, at.y}));
    CHECK(!gfx::wet_reach_holds(reach, cells, Vec3{at.x, 1.0f, at.y}));
    CHECK(!gfx::wet_reach_holds(reach, cells, Vec3{at.x, -0.5f, at.y}));
  }
  CHECK(!gfx::wet_reach_holds(reach, cells, Vec3{-10.0f, 0.1f, 30.0f}));
  CHECK(!gfx::wet_reach_holds(reach, cells, Vec3{110.0f, 0.1f, 30.0f}));
  // Not a number is in no box: the walk's own comparisons say so, and the table's.
  const f32 nan = std::numeric_limits<f32>::quiet_NaN();
  CHECK(!gfx::wet_reach_holds(reach, cells, Vec3{nan, 0.1f, 30.0f}));
  CHECK(!gfx::wet_reach_holds(reach, cells, Vec3{50.0f, nan, 30.0f}));
}

TEST_CASE("wet reach: its bytes are bounded, and what it cannot hold is walked") {
  Vector<gfx::InstanceDesc> instances;
  instances.push_back(place(Vec3i{0, 0, 0}, Vec3{0.0f, 0.0f, 0.0f}));
  gfx::WaterShore sea;
  sea.wet_m = 0.25f;
  sea.lo = Vec2{-4000.0f, -4000.0f};
  sea.hi = Vec2{4000.0f, 4000.0f};
  Vector<gfx::WaterShore> shores;
  gfx::WetReach reach;
  Vector<u32> cells;
  gfx::build_wet_reach(shores, instances, reach, cells);  // no record: no table
  CHECK(reach.width == 0u);
  CHECK(cells.empty());
  shores.push_back(sea);
  gfx::build_wet_reach(shores, instances, reach, cells);
  CHECK(reach.width >= gfx::k_wet_reach_cells_max - 1u);
  CHECK(reach.width <= gfx::k_wet_reach_cells_max);
  CHECK(reach.height <= gfx::k_wet_reach_cells_max);
  CHECK(u64{cells.size()} * sizeof(u32) <= u64{4} * 1024u * 1024u);
  CHECK(gfx::wet_reach_holds(reach, cells, Vec3{4000.0f, 0.1f, 4000.0f}));
  CHECK(gfx::wet_reach_holds(reach, cells, Vec3{-4000.0f, 0.1f, -4000.0f}));
  // Too far, not finite, or an instance past the table: no table, and every point is walked.
  for (u32 fault = 0; fault < 3; ++fault) {
    CAPTURE(fault);
    shores[0] = sea;
    if (fault == 0) shores[0].hi.x = 1.0e6f;
    if (fault == 1) shores[0].lo.x = -std::numeric_limits<f32>::infinity();
    if (fault == 2) shores[0].instance = 9u;
    gfx::build_wet_reach(shores, instances, reach, cells);
    CHECK(reach.width == 0u);
    CHECK(cells.empty());
    CHECK(gfx::wet_reach_holds(reach, cells, Vec3{0.0f, 500.0f, 0.0f}));
  }
}

// The upload: with the switch off nothing is made, so the scene uploads the records from where they
// stand; with it on, the records' own bytes first, the header right after them where the shader
// looks for it, and the cells. Records no table can hold are the switch off again.
TEST_CASE("wet reach: the buffer is the records, the header and the cells") {
  Switch held;
  const World w = world_of(2);
  const u32 records = static_cast<u32>(w.shores.size() * sizeof(gfx::WaterShore));
  gfx::WetReach reach;
  Vector<u8> bytes;
  held.set(false);
  water_reach_upload(w.shores, w.instances, reach, bytes);
  CHECK(reach.width == 0u);
  CHECK(bytes.empty());
  held.set(true);
  water_reach_upload(w.shores, w.instances, reach, bytes);
  REQUIRE(reach.width > 0u);
  REQUIRE(bytes.size() ==
          records + sizeof(gfx::WetReach) + u64{reach.width} * reach.height * sizeof(u32));
  CHECK(std::memcmp(bytes.data(), w.shores.data(), records) == 0);
  gfx::WetReach read;
  std::memcpy(&read, bytes.data() + records, sizeof(read));
  CHECK(std::memcmp(&read, &reach, sizeof(read)) == 0);
  Vector<gfx::WaterShore> past = w.shores;
  past[0].hi.x = 1.0e6f;
  water_reach_upload(past, w.instances, reach, bytes);
  CHECK(reach.width == 0u);
  CHECK(bytes.empty());
}

// The pipelines follow the table a scene holds and not the switch: one turned after the load would
// otherwise read a header past the end of a buffer that has none.
TEST_CASE("wet reach: the switch is off, and moves no pipeline while it is off") {
  Switch held;
  CHECK(!water_wet_reach_tunable());  // the default
  ScenePipelineFacts facts;
  facts.water = true;
  CHECK(!facts.wet_reach);
  for (const bool shadows : {true, false}) {
    CAPTURE(shadows);
    held.set(false);
    facts.wet_reach = false;
    const ResolvePipelineChoice off = resolve_pipeline_choice(facts, shadows, 0);
    CHECK(spec_value(off.specialization, gfx::k_spec_water_wet_reach) == ~0u);
    held.set(true);
    const ResolvePipelineChoice late = resolve_pipeline_choice(facts, shadows, 0);
    CHECK(spec_value(late.specialization, gfx::k_spec_water_wet_reach) == ~0u);
    facts.wet_reach = true;
    const ResolvePipelineChoice on = resolve_pipeline_choice(facts, shadows, 0);
    CHECK(spec_value(on.specialization, gfx::k_spec_water_wet_reach) == 1u);
    CHECK(on.specialization.count == off.specialization.count + 1u);
    CHECK(std::string(on.module) == std::string(off.module));
    // A scene with no water has no module that declares it.
    const ResolvePipelineChoice dry = resolve_pipeline_choice(ScenePipelineFacts{}, shadows, 0);
    CHECK(spec_value(dry.specialization, gfx::k_spec_water_wet_reach) == ~0u);
  }
  // The class fold sets it on the classes that may run the water module alone.
  for (u32 c = 0; c < gfx::k_resolve_classes; ++c) {
    CAPTURE(c);
    gfx::Specialization spec;
    water_wet_reach_specialize_class(spec, false, c);
    CHECK(spec.count == 0u);
    water_wet_reach_specialize_class(spec, true, c);
    const bool water = (gfx::k_resolve_class_water_mask & (1u << c)) != 0u;
    CHECK(spec.count == (water ? 1u : 0u));
  }
  // **The fullest word the resolve can be made with** (gfx.md, "Specialization constants"): every
  // scene fact away from its default, a lamp's web and a live body in the diagnostic word, every
  // switch on. Twelve constants first, then each of the others added alone, so that one that stops
  // being set, or that takes another's place, is named; the last count is all of them, and there is
  // room.
  struct Restore {
    ~Restore() {
      (void)tunables::apply_overrides(
          "renderer.water.shore_fade=baked,renderer.water.underwater=false,"
          "renderer.sward.vertex_shade=false,renderer.sward.card_law=false,"
          "renderer.water.live_flume_slope=false,renderer.water.live_detail=false,"
          "renderer.reflect.cut_m=0,renderer.water.channel_flume=false,"
          "renderer.ambient.highlight=off,renderer.textures.hit_floor=false,"
          "renderer.gi.resolve_read_one=false,renderer.reflect.glossy=0");
    }
  } restore;
  REQUIRE(tunables::apply_overrides("renderer.water.shore_fade=neither"));
  REQUIRE(tunables::apply_overrides("renderer.water.underwater=true"));
  ScenePipelineFacts full;
  full.water = true;
  full.wet_reach = true;
  full.foliage = false;
  full.light_cap = false;
  full.specular = false;
  full.reflect = true;
  full.transmit = true;
  full.projection = false;
  const u32 word = gfx::k_resolve_diagnose_webs | gfx::k_resolve_diagnose_water_live;
  const auto made = [&] { return resolve_pipeline_choice(full, true, word).specialization; };
  gfx::Specialization fullest = made();
  CHECK(fullest.count == 12u);
  CHECK(spec_value(fullest, gfx::k_spec_resolve_diagnose) == word);
  // `id` is not in the word before what sets it, and is the one constant more after.
  const auto adds = [&](u32 id) {
    CAPTURE(id);
    const gfx::Specialization now = made();
    CHECK(spec_value(fullest, id) == ~0u);
    CHECK(spec_value(now, id) != ~0u);
    CHECK(now.count == fullest.count + 1u);
    fullest = now;
  };
  // Every module's: G245's, G305's and R458's switches (off).
  REQUIRE(tunables::apply_overrides("renderer.sward.vertex_shade=true"));
  adds(gfx::k_spec_sward_shade);
  REQUIRE(tunables::apply_overrides("renderer.sward.card_law=true"));
  adds(gfx::k_spec_sward_card_law);
  REQUIRE(tunables::apply_overrides("renderer.ambient.highlight=along_lobe"));
  adds(gfx::k_spec_highlight_occlusion);
  // Every module's whose shadows are traced: R455's switch (off), as the load read it.
  full.sun_disc = true;
  adds(gfx::k_spec_sun_disc);
  // A scene that may reflect: R456's switch (off).
  REQUIRE(tunables::apply_overrides("renderer.reflect.glossy=1"));
  adds(gfx::k_spec_scene_glossy);
  // A live body's water: W365's and R274's switches (off).
  REQUIRE(tunables::apply_overrides("renderer.water.live_flume_slope=true"));
  adds(gfx::k_spec_water_live_flume);
  REQUIRE(tunables::apply_overrides("renderer.water.live_detail=true"));
  adds(gfx::k_spec_water_live_detail);
  // What the renderer or the scene says: R380's pass, R244's colours, R261's tints, W133's caps.
  full.water_reflect_pass = true;
  adds(gfx::k_spec_water_reflect_pass);
  full.vertex_color = true;
  adds(gfx::k_spec_scene_vertex_color);
  full.tint = true;
  adds(gfx::k_spec_scene_tint);
  full.unshadowed_lamps = true;  // R464: a lamp of the scene casts no shadow
  adds(gfx::k_spec_scene_unshadowed_lamps);
  full.whitecaps = true;  // W133: an open body of the scene carries whitecaps
  adds(gfx::k_spec_water_whitecaps);
  full.pane_share = true;  // R270: a transmitting material, loaded with its share given up
  adds(gfx::k_spec_transmit_share);
  full.coat = true;  // R469: a material with a clear coat, loaded with its switch on
  adds(gfx::k_spec_scene_coat);
  full.lamp_pictures = true;  // R459: a lamp of the scene throws a picture
  adds(gfx::k_spec_scene_lamp_pictures);
  // R253's switch (0), on every traced module where a material may reflect.
  REQUIRE(tunables::apply_overrides("renderer.reflect.cut_m=100"));
  adds(gfx::k_spec_reflect_cut);
  // W387's switch (off), on every water module.
  REQUIRE(tunables::apply_overrides("renderer.water.channel_flume=true"));
  adds(gfx::k_spec_water_channel_flume);
  // W445's switch (off), on every traced module.
  REQUIRE(tunables::apply_overrides("renderer.textures.hit_floor=true"));
  adds(gfx::k_spec_hit_density_floor);
  // R585's switch (off), on every traced module.
  REQUIRE(tunables::apply_overrides("renderer.gi.resolve_read_one=true"));
  adds(gfx::k_spec_gi_resolve_read_one);
  full.wet = true;  // W408: a surface the rain or a waterline has wet
  adds(gfx::k_spec_scene_wet);
  full.standing_water = true;  // W409: the terrain states puddles
  adds(gfx::k_spec_scene_standing_water);
  full.snow = true;  // W410: the ground's snow lies on the scene's meshes
  adds(gfx::k_spec_scene_snow);
  full.decals = true;  // R467: the scene lists a decal
  adds(gfx::k_spec_scene_decals);
  full.detail_map = true;  // R468: a material wears a detail map
  adds(gfx::k_spec_scene_detail_map);
  CHECK(fullest.count == 36u);
  CHECK(fullest.count <= gfx::k_max_specialization);
}
