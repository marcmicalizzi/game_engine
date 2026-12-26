// The step over the wet workgroups alone, held to the step over every cell on one card (roadmap
// W403; docs/subsystems/water_live.md, "Only the wet workgroups"). The two forms run side by side
// from the same bytes and every comparison is of bytes: both copies of the state, plane by plane,
// the workgroups' records and the ledger. The whole grid's form is held to the reference by the
// step's own cases, so the same bytes hold this one to it. The card's list is held to
// wet_groups.h's rule, which tests/wet_groups_tests.cpp holds without a device.
#include "water_live_test_device.h"
#include "wet_group_scenes.h"

#include <domain/gfx/commands.h>
#include <domain/gfx/device.h>
#include <domain/gfx/render_graph.h>
#include <domain/water_state/fall_link.h>
#include <domain/water_state/water_state.h>
#include <foundation/tunables/tunables.h>
#include <systems/water_live/device_fall.h>
#include <systems/water_live/live_water.h>
#include <systems/water_live/water_live.h>
#include <systems/water_live/wet_groups.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <span>
#include <string>
#include <vector>

using namespace engine;
using water_live::DeviceStep;
using water_live::Ops;
using water_live::StepOptions;
using water_live_test::k_scene_dt;
using water_live_test::open_device;
using water_live_test::WetScene;
using water_state::Edge;
using water_state::EdgeRun;

namespace {

constexpr f32 k_dt = static_cast<f32>(k_scene_dt);

// One flow in both forms.
struct Forms {
  DeviceStep whole;
  DeviceStep wet;
  u32 groups = 0;
  u32 across = 0;

  template <class Call>
  void both(Call&& call) {
    std::string error;
    REQUIRE_MESSAGE(call(whole, &error), error);
    REQUIRE_MESSAGE(call(wet, &error), error);
  }
};

struct Sides {
  std::array<f64, water_state::k_edge_count> discharge{};
  std::array<f64, water_state::k_edge_count> level{};
};

void load(Forms& f, const gfx::Device& device, const WetScene& s, Ops ops, const Sides& sides = {},
          bool feet = false) {
  std::string error;
  StepOptions options;
  options.ops = ops;
  REQUIRE_MESSAGE(f.whole.create(device, s.config, options, &error), error);
  options.wet_groups = true;
  REQUIRE_MESSAGE(f.wet.create(device, s.config, options, &error), error);
  REQUIRE_FALSE(f.whole.runs_wet_groups());
  REQUIRE(f.wet.runs_wet_groups());
  f.groups = f.wet.group_count();
  f.across = water_live::wet_groups_along(s.config.nx);
  f.both([&](DeviceStep& step, std::string* why) {
    return (!feet || step.accept_feet(why)) && step.set_bed(s.bed, 0.0, why) &&
           step.set_manning(s.manning, why) &&
           step.set_edges(sides.discharge, sides.level, 0.0, why) &&
           step.write_state(s.h, s.hu, s.hv, why);
  });
}

// One copy of the state as the card holds it: the current one, or the one before it.
std::vector<f32> copy_of(DeviceStep& step, bool older) {
  std::vector<f32> planes(usize{step.state_planes()} * step.cell_count());
  std::string error;
  const u32 current = step.current_copy();
  if (older) step.set_current_copy(current ^ 1u);
  const bool read = step.read_state_bits(planes, &error);
  step.set_current_copy(current);
  REQUIRE_MESSAGE(read, error);
  return planes;
}

template <class T>
bool same_bytes(const std::vector<T>& a, const std::vector<T>& b) {
  return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(T)) == 0;
}

// Every byte the two forms keep. The records and the ledger are copied as they stand, unflushed.
void same(Forms& f) {
  CHECK(f.whole.current_copy() == f.wet.current_copy());
  CHECK(same_bytes(copy_of(f.whole, false), copy_of(f.wet, false)));
  CHECK(same_bytes(copy_of(f.whole, true), copy_of(f.wet, true)));
  std::vector<water_live::WaterPartial> a(f.groups), b(f.groups);
  water_live::WaterLedger la, lb;
  std::string error;
  REQUIRE_MESSAGE(f.whole.read_partials_bits(a, &error), error);
  REQUIRE_MESSAGE(f.wet.read_partials_bits(b, &error), error);
  REQUIRE_MESSAGE(f.whole.read_ledger_bits(la, &error), error);
  REQUIRE_MESSAGE(f.wet.read_ledger_bits(lb, &error), error);
  CHECK(same_bytes(a, b));
  CHECK(std::memcmp(&la, &lb, sizeof la) == 0);
}

struct Words {
  std::vector<u32> all;
  u32 ran = 0;
};

Words words_of(Forms& f) {
  Words w;
  w.all.resize(usize{f.groups} * water_live::k_wet_words_a_group);
  std::string error;
  REQUIRE_MESSAGE(f.wet.read_wet_groups(w.all, w.ran, &error), error);
  return w;
}

std::span<const u32> part(const Words& w, u32 groups, u32 which) {
  return std::span<const u32>(w.all).subspan(usize{which} * groups, groups);
}

// One step of both forms, the bytes compared, each copy's occupancy held to the copy's own bytes
// and the card's list to the rule; how many workgroups the wet form ran. For a grid with no ghosts.
u32 checked_step(Forms& f, const WetScene& s) {
  const Words before = words_of(f);
  const u32 from = f.wet.current_copy();
  std::vector<u32> list(f.groups, 0u);
  const u32 due = water_live::mark_groups(f.across, part(before, f.groups, from),
                                          part(before, f.groups, from ^ 1u),
                                          part(before, f.groups, 2), {}, list);
  f.both([](DeviceStep& step, std::string* why) { return step.run_steps(1, k_dt, why); });
  same(f);
  const Words after = words_of(f);
  CHECK(after.ran == due);
  const std::span<const u32> listed = part(after, f.groups, 3);
  CHECK(std::equal(list.begin(), list.begin() + due, listed.begin()));
  for (const bool older : {false, true}) {
    CAPTURE(older);
    std::vector<u32> bits(f.groups, 0u);
    water_live::add_occupancy<f32>(s.config.nx, s.config.ny, copy_of(f.wet, older), bits);
    const std::span<const u32> kept =
        part(after, f.groups, f.wet.current_copy() ^ (older ? 1u : 0u));
    // The copy just written says exactly what it holds. The one read may say more, never less:
    // write_carried counts every workgroup of it as wet.
    u32 unsaid = 0;
    u32 different = 0;
    for (u32 g = 0; g < f.groups; ++g) {
      if ((bits[g] & ~kept[g]) != 0u) ++unsaid;
      if (bits[g] != kept[g]) ++different;
    }
    CHECK(unsaid == 0u);
    if (!older) CHECK(different == 0u);
  }
  return after.ran;
}

struct Ran {
  u32 first = 0;
  u32 last = 0;
  u32 most = 0;
};

// A scene in both forms: the first eight steps one by one, then every eighth.
Ran follow(const gfx::Device& device, const WetScene& s, Ops ops) {
  Forms f;
  load(f, device, s, ops);
  Ran out;
  for (u32 step = 0; step < s.steps; ++step) {
    if (!s.source.empty() && step == s.source_from)
      f.both([&](DeviceStep& on, std::string* why) {
        return on.set_source(s.source, 1, s.compensate, why);
      });
    if (step < 8 || step % 8 == 7 || step + 1 == s.steps) {
      const u32 ran = checked_step(f, s);
      if (step == 0) out.first = ran;
      out.last = ran;
      out.most = std::max(out.most, ran);
    } else {
      f.both([](DeviceStep& on, std::string* why) { return on.run_steps(1, k_dt, why); });
    }
  }
  return out;
}

}  // namespace

TEST_CASE("water_live: wet workgroups: the card's five flows are the whole grid's bytes") {
  gfx::Device device;
  if (!open_device(device)) return;
  for (const Ops ops : {Ops::native, Ops::fixed}) {
    CAPTURE(static_cast<u32>(ops));
    for (const WetScene& s : water_live_test::wet_scenes()) {
      CAPTURE(s.name);
      const Ran ran = follow(device, s, ops);
      const u32 groups = water_live_test::groups_of(s);
      MESSAGE(std::string(s.name) << ": " << ran.first << " of " << groups
                                  << " workgroups ran first, " << ran.last << " last, " << ran.most
                                  << " at most");
      CHECK(ran.first < groups);
    }
    // By hand, as in the case without a device: the dam in six of fifteen; nothing before the rain;
    // one cell at a corner in three of nine; and none once the body has drained and both copies are
    // clear of it.
    const Ran dam = follow(device, water_live_test::dam_break(), ops);
    CHECK(dam.first == 6u);
    CHECK(dam.last > dam.first);
    CHECK(follow(device, water_live_test::rain_on_dry(), ops).first == 0u);
    CHECK(follow(device, water_live_test::crossing(), ops).first == 3u);
    const Ran drained = follow(device, water_live_test::draining(), ops);
    CHECK(drained.first > 0u);
    CHECK(drained.last == 0u);
  }
}

TEST_CASE("water_live: wet workgroups: water let in over a side is the whole grid's bytes") {
  // A dry floor of 3 by 2 workgroups with a flux in from the west, a stage of 0.2 m on the east and
  // an outflow-only edge on the north. Then the west side split, a wall below and the flux above,
  // so that one workgroup of it has water beside it and the other a ghost of nothing.
  gfx::Device device;
  if (!open_device(device)) return;
  for (const Ops ops : {Ops::native, Ops::fixed}) {
    CAPTURE(static_cast<u32>(ops));
    for (const bool split : {false, true}) {
      CAPTURE(split);
      WetScene s = water_live_test::dry_scene("three sides", 48, 32, 0);
      s.config.edges.west = Edge::flux;
      s.config.edges.east = Edge::stage;
      s.config.edges.north = Edge::outflow;
      const std::vector<EdgeRun> runs{EdgeRun{Edge::closed, 20}, EdgeRun{Edge::flux, 12}};
      if (split) s.config.edge_runs[0] = runs;
      Sides sides;
      sides.discharge[0] = 0.5;
      sides.level[1] = 0.2;
      Forms f;
      load(f, device, s, ops, sides);
      f.both([](DeviceStep& step, std::string* why) { return step.run_steps(1, k_dt, why); });
      same(f);
      // Both workgroups of the east, and both of the west or its northern one.
      CHECK(words_of(f).ran == (split ? 3u : 4u));
      for (u32 k = 0; k < 12; ++k) {
        f.both([](DeviceStep& step, std::string* why) { return step.run_steps(4, k_dt, why); });
        same(f);
      }
      // The west shut off and the stage dropped under the floor: what is in runs out as it may.
      f.both([](DeviceStep& step, std::string* why) {
        return step.set_edges({}, {0.0, -1.0, 0.0, 0.0}, 0.0, why) && step.run_steps(16, k_dt, why);
      });
      same(f);
    }
  }
}

TEST_CASE("water_live: wet workgroups: a tick's empty slots and a state written over another") {
  // An advance pads its last batch with steps of no length, which copy the state; a state written
  // in the middle of a run leaves the other copy holding what was there, which the next step must
  // write over wherever it is.
  gfx::Device device;
  if (!open_device(device)) return;
  const WetScene s = water_live_test::dam_break();
  Forms f;
  load(f, device, s, Ops::native);
  std::string error;
  const u64 steps = f.whole.advance(0.5, &error);
  REQUIRE_MESSAGE(steps > 0u, error);
  CHECK(f.wet.advance(0.5, &error) == steps);
  same(f);
  // The water put back at the other end, where the older copy is dry, over ground the older copy
  // has water on.
  std::vector<f64> h(s.h.size(), 0.0);
  const std::vector<f64> still(s.h.size(), 0.0);
  for (u32 y = 0; y < 48; ++y)
    for (u32 x = 72; x < 80; ++x)
      h[usize{y} * 80 + x] = 0.5;
  f.both([&](DeviceStep& on, std::string* why) { return on.write_state(h, still, still, why); });
  same(f);
  for (u32 k = 0; k < 4; ++k)
    (void)checked_step(f, s);
  // In the last of five columns of workgroups, three rows of them, and nowhere else.
  CHECK(words_of(f).ran == 3u);
}

TEST_CASE("water_live: wet workgroups: a carried quantity keeps its workgroup") {
  // The dam with its foam, and then foam laid by hand on ground that has never been wet: a plane
  // with something in it is something to step, water or none.
  gfx::Device device;
  if (!open_device(device)) return;
  WetScene s = water_live_test::dam_break();
  s.config.carried = 1;
  s.config.carried_config[0] =
      water_state::foam_config(s.config, water_state::FoamWater::fresh, 0.25);
  Forms f;
  load(f, device, s, Ops::native);
  for (u32 k = 0; k < 8; ++k)
    (void)checked_step(f, s);
  std::vector<f64> foam(s.h.size(), 0.0);
  foam[usize{40} * 80 + 70] = 0.01;  // workgroup (4, 2)
  f.both([&](DeviceStep& step, std::string* why) { return step.write_carried(0, foam, why); });
  // Nothing said on the card where that landed, so every workgroup runs once, and once more to
  // clear the other copy's.
  CHECK(checked_step(f, s) == f.groups);
  for (u32 k = 0; k < 3; ++k)
    (void)checked_step(f, s);
  const Words w = words_of(f);
  CHECK(w.ran < f.groups);
  CHECK((part(w, f.groups, f.wet.current_copy())[4 + 2 * 5] & water_live::k_wet_any) != 0u);
}

TEST_CASE("water_live: wet workgroups: a fall lands in a workgroup that was dry") {
  // A grid that accepts feet runs whole until its falls name their cells; then the foot's workgroup
  // alone runs over dry ground, and what lands there spreads as it does over the whole grid.
  gfx::Device device;
  if (!open_device(device)) return;
  std::string error;
  WetScene lip = water_live_test::dry_scene("lip", 32, 12, 0);
  lip.config.cell_m = 0.25;
  lip.config.edges.west = Edge::flux;
  lip.config.edges.east = Edge::critical;
  lip.h.assign(lip.h.size(), 0.35);
  lip.hu.assign(lip.hu.size(), 1.0 / 3.0);
  Sides sides;
  sides.discharge[0] = 1.0;
  WetScene ground = water_live_test::dry_scene("ground", 48, 48, 0);
  ground.config.cell_m = 0.25;
  Forms upper, lower;
  load(upper, device, lip, Ops::native, sides);
  load(lower, device, ground, Ops::native, {}, true);
  lower.both([](DeviceStep& step, std::string* why) { return step.run_steps(1, k_dt, why); });
  same(lower);
  CHECK(words_of(lower).ran == 9u);
  std::vector<u32> cells;  // workgroup (2, 1) of three by three
  for (u32 y = 18; y < 30; ++y)
    cells.push_back(y * 48 + 40);

  const auto fall_of = [&](DeviceStep& from, DeviceStep& to) {
    water_live::DeviceFallDesc d;
    d.id = 1;
    d.upper = &from;
    d.side = 1;
    d.lower = &to;
    d.cells = cells;
    d.delay_s = water_state::free_fall_delay_s(10.0, d.gravity);
    d.entries = water_state::fall_ring_ticks(d.delay_s, 1.0);
    d.width_m = 3.0;
    d.solved_m3s = 1.0;
    d.direction_x = 1.0;
    return d;
  };
  water_live::DeviceFall whole, wet;
  REQUIRE_MESSAGE(whole.create(device, fall_of(upper.whole, lower.whole), &error), error);
  REQUIRE_MESSAGE(wet.create(device, fall_of(upper.wet, lower.wet), &error), error);
  lower.both([](DeviceStep& step, std::string* why) { return step.run_steps(1, k_dt, why); });
  same(lower);
  CHECK(words_of(lower).ran == 1u);

  const auto run = [&](Forms& up, Forms& down, water_live::DeviceFall& fall, bool wet_form,
                       water_live::FallRecorder& recorder) {
    DeviceStep& from = wet_form ? up.wet : up.whole;
    DeviceStep& to = wet_form ? down.wet : down.whole;
    const std::array<f32, 4> lengths{1.0f / 60.0f, 1.0f / 60.0f, 1.0f / 60.0f, 1.0f / 60.0f};
    const std::array<water_live::FallPlace, 2> places{water_live::FallPlace{&from, true},
                                                      water_live::FallPlace{&to, true}};
    const std::array<water_live::DeviceFall*, 1> falls{&fall};
    gfx::RenderGraph graph(device);
    REQUIRE(recorder.record(graph, places, falls, lengths, 6));
    REQUIRE_MESSAGE(graph.compile(&error), error);
    REQUIRE_MESSAGE(gfx::submit_immediate(
                        device, [&](gfx::CommandList c) { graph.execute(c); }, &error),
                    error);
  };
  water_live::FallRecorder whole_recorder, wet_recorder;
  // Ten metres are 1.43 s of falling, 86 ticks; 160 ticks leave 74 for the water to spread, at a
  // cell a sub-step at most, out of a workgroup whose edge is three cells from the foot.
  for (u32 frame = 0; frame < 40; ++frame) {
    run(upper, lower, whole, false, whole_recorder);
    run(upper, lower, wet, true, wet_recorder);
    same(upper);
    same(lower);
  }
  // Water landed, and it did not stay where it landed.
  const Words w = words_of(lower);
  CHECK(w.ran > 1u);
  const std::vector<f32> planes = copy_of(lower.wet, false);
  CHECK(planes[usize{24} * 48 + 40] > 0.0f);
}

TEST_CASE("water_live: wet workgroups: a scene's domain by the tunable is the same domain") {
  // What a flight turns on by name: the frame step's ticks, four slots each, the read-backs and the
  // state's hash.
  gfx::Device device;
  if (!open_device(device)) return;
  tunables::Tunable* named = tunables::find("water_live.step.wet_groups");
  REQUIRE(named != nullptr);
  struct Reset {
    tunables::Tunable* tunable;
    ~Reset() { tunable->reset(); }
  } const reset{named};
  water_live::DomainDesc d;
  d.name = "dam";
  d.live = true;
  d.grid.nx = 80;
  d.grid.ny = 48;
  d.grid.cell_m = 0.25f;
  const u32 cells = d.grid.nx * d.grid.ny;
  d.bed_m.resize(cells, 0.0);
  d.depth_m.resize(cells, 0.0);
  d.source_m_per_s.resize(cells, 0.0);
  for (u32 y = 0; y < 48; ++y)
    for (u32 x = 0; x < 12; ++x)
      d.depth_m[y * 80 + x] = 0.6;
  d.source_m_per_s[24 * 80 + 60] = 0.02;  // a spring on the dry side
  u64 hash[2] = {};
  u64 substeps[2] = {};
  f64 source[2] = {};
  std::string error;
  for (u32 form = 0; form < 2; ++form) {
    REQUIRE_MESSAGE(named->set_from_text(form == 0 ? "false" : "true", &error), error);
    water_live::LiveWater live;
    REQUIRE_MESSAGE(live.create(device, d, water_live::LiveOptions{}, &error), error);
    CHECK(live.step().runs_wet_groups() == (form == 1));
    gfx::RenderGraph graph(device);
    u32 frame = 0;
    for (u64 tick = 1; tick <= 48; ++tick, ++frame) {
      live.owe_tick(tick);
      live.prepare();
      graph.reset();
      REQUIRE_MESSAGE(live.record(graph, nullptr, "water_live", frame % 2, &error), error);
      REQUIRE_MESSAGE(graph.compile(&error), error);
      REQUIRE_MESSAGE(gfx::submit_immediate(
                          device, [&](gfx::CommandList c) { graph.execute(c); }, &error),
                      error);
      live.commit(frame % 2);
    }
    live.finish();
    hash[form] = live.step().state_hash(&error);
    substeps[form] = live.stats().substeps;
    source[form] = live.stats().source_m3;
  }
  CHECK(hash[0] != 0u);
  CHECK(hash[0] == hash[1]);
  CHECK(substeps[0] == substeps[1]);
  CHECK(source[0] == source[1]);
}
