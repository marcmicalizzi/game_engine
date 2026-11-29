// A scene's live domain on a device (docs/subsystems/water_live.md, "Where a step runs in a
// frame"): each case plays the host's part of a frame step — `prepare`, `record` into a graph of
// its own at the top, the submission, `commit` — the way engine-view adapts the renderer's frame
// step, and holds the state to the reference, to itself and to the same ticks handed over at
// another frame rate.
#include <core/memory/memory.h>
#include <domain/gfx/commands.h>
#include <domain/gfx/device.h>
#include <domain/gfx/gpu_timer.h>
#include <domain/gfx/render_graph.h>
#include <domain/water_state/water_state.h>
#include <systems/water_live/live_water.h>

#include <doctest/doctest.h>

#include <cmath>
#include <string>
#include <vector>

using namespace engine;
using water_live::DomainDesc;
using water_live::LiveOptions;
using water_live::LiveWater;

namespace {

constexpr f64 k_ulp_f32 = 1.0 / 16777216.0;  // 2^-24, as water_live_device_tests.cpp argues

bool open_device(gfx::Device& device) {
  std::string error;
  if (device.create(gfx::DeviceOptions{}, &error)) return true;
  MESSAGE("no Vulkan device: " << error);
  return false;
}

// A dam break in a closed basin over a box: 48 x 24 cells of 0.25 m, water 0.6 m deep over the
// western third, a box 0.3 m high in the east.
DomainDesc dam_domain() {
  DomainDesc d;
  d.name = "dam";
  d.live = true;
  d.grid.nx = 48;
  d.grid.ny = 24;
  d.grid.cell_m = 0.25f;
  const u32 cells = d.grid.nx * d.grid.ny;
  d.bed_m.resize(cells, 0.0);
  d.depth_m.resize(cells, 0.0);
  for (u32 y = 0; y < d.grid.ny; ++y) {
    for (u32 x = 0; x < d.grid.nx; ++x) {
      const u32 i = y * d.grid.nx + x;
      if (x >= 34 && x < 40 && y >= 8 && y < 16) d.bed_m[i] = 0.3;
      if (x < 16) d.depth_m[i] = 0.6;
    }
  }
  return d;
}

// One frame the host hands over: arm, record at the top of the graph, submit, commit.
bool frame(gfx::Device& device, gfx::RenderGraph& graph, LiveWater& live, u32 slot,
           std::string* error) {
  live.prepare();
  graph.reset();
  if (!live.record(graph, nullptr, "water_live", slot, error)) return false;
  if (!graph.compile(error)) return false;
  if (!gfx::submit_immediate(device, [&](gfx::CommandList c) { graph.execute(c); }, error))
    return false;
  live.commit(slot);
  return true;
}

// `ticks` ticks handed over `per_frame` at a time; the state's hash at the end.
u64 run(gfx::Device& device, u32 ticks, u32 per_frame, LiveWater& live,
        const LiveOptions& options = {}) {
  std::string error;
  REQUIRE_MESSAGE(live.create(device, dam_domain(), options, &error), error);
  gfx::RenderGraph graph(device);
  u64 tick = 0;
  u32 f = 0;
  while (tick < ticks || live.owed().size() != 0) {
    for (u32 k = 0; k < per_frame && tick < ticks; ++k)
      live.owe_tick(++tick);
    REQUIRE_MESSAGE(frame(device, graph, live, f % 2, &error), error);
    ++f;
  }
  live.finish();
  const u64 hash = live.step().state_hash(&error);
  REQUIRE_MESSAGE(hash != 0, error);
  return hash;
}

}  // namespace

TEST_CASE("water_live: a live domain's ticks give the reference's state") {
  gfx::Device device;
  if (!open_device(device)) return;
  constexpr u32 k_ticks = 60;
  LiveWater live;
  (void)run(device, k_ticks, 1, live);
  const water_live::LiveStats& s = live.stats();
  CHECK(s.ticks_read == k_ticks);
  CHECK(s.overruns == 0);
  CHECK(live.owed().dropped() == 0);
  CHECK(s.substeps >= k_ticks);
  // The ledger's time is the ticks' (each 1/60 s in float).
  CHECK(std::fabs(s.time_s - k_ticks * static_cast<f64>(static_cast<f32>(1.0 / 60.0))) < 1e-5);

  const DomainDesc d = dam_domain();
  water_state::Config config;
  config.nx = d.grid.nx;
  config.ny = d.grid.ny;
  config.cell_m = static_cast<f64>(d.grid.cell_m);
  water_state::Solver reference(config);
  for (u32 i = 0; i < d.depth_m.size(); ++i)
    reference.depth()[i] = static_cast<f64>(static_cast<f32>(d.depth_m[i]));
  water_state::Inputs in;
  in.bed_m = {d.bed_m.data(), d.bed_m.size()};
  for (u32 t = 0; t < k_ticks; ++t)
    reference.advance(in, static_cast<f64>(static_cast<f32>(1.0 / 60.0)));

  const usize cells = d.depth_m.size();
  std::vector<f64> h(cells), hu(cells), hv(cells);
  std::string error;
  live.step().set_current_copy(live.step().current_copy());
  REQUIRE_MESSAGE(live.step().read_state(h, hu, hv, &error), error);
  f64 diff = 0.0, norm = 0.0, after = 0.0;
  for (usize i = 0; i < cells; ++i) {
    diff += std::fabs(h[i] - reference.depth()[i]);
    norm += reference.depth()[i];
    after += h[i];
  }
  const f64 before = live.initial_volume_m3() / (0.25 * 0.25);
  // W175's bounds: what single precision adds is at most about an ulp of the water involved a step.
  const f64 steps = static_cast<f64>(s.substeps);
  CHECK(diff / norm <= steps * 2.0 * k_ulp_f32);
  CHECK(std::fabs(after - before) / before <= steps * k_ulp_f32);
  f64 volume = 0.0;
  REQUIRE_MESSAGE(live.read_volume(volume, &error), error);
  CHECK(std::fabs(volume - live.initial_volume_m3()) / live.initial_volume_m3() <=
        steps * k_ulp_f32);
}

TEST_CASE("water_live: the same ticks give the same bytes twice and at two frame rates") {
  // ADR-0081 decision 8: the state is a function of the ticks, never of how the frames carried
  // them, while no tick was dropped and none ran out of slots.
  gfx::Device device;
  if (!open_device(device)) return;
  constexpr u32 k_ticks = 48;
  LiveWater a, b, c, e;
  const u64 one = run(device, k_ticks, 1, a);
  const u64 again = run(device, k_ticks, 1, b);
  const u64 four = run(device, k_ticks, 4, c);  // four ticks a frame: 15 frames a second
  LiveOptions wide;
  wide.slots_per_tick = 6;  // more empty slots after each tick lands: still the same bytes
  wide.max_slots = 18;
  const u64 three_wide = run(device, k_ticks, 3, e, wide);
  CHECK(one == again);
  CHECK(one == four);
  CHECK(one == three_wide);
  for (const LiveWater* live : {&a, &b, &c, &e}) {
    CHECK(live->stats().overruns == 0);
    CHECK(live->owed().dropped() == 0);
    CHECK(live->stats().ticks_read == k_ticks);
  }
  CHECK(c.stats().commits == k_ticks / 4);
}

TEST_CASE("water_live: a frame owing more than a quarter second drops the rest and counts it") {
  gfx::Device device;
  if (!open_device(device)) return;
  LiveWater live;
  std::string error;
  REQUIRE_MESSAGE(live.create(device, dam_domain(), LiveOptions{}, &error), error);
  gfx::RenderGraph graph(device);
  for (u64 t = 1; t <= 20; ++t)
    live.owe_tick(t);  // a hitch: 20 ticks owed at once
  CHECK(live.owed().frozen());
  CHECK(live.owed().dropped() == 20 - water_live::k_freeze_lag_ticks);
  u32 f = 0;
  while (live.owed().size() != 0) {
    REQUIRE_MESSAGE(frame(device, graph, live, f % 2, &error), error);
    if (live.owed().size() != 0) live.owe_tick(100 + f);  // owed while frozen: dropped
    ++f;
  }
  CHECK_FALSE(live.owed().frozen());
  REQUIRE_MESSAGE(frame(device, graph, live, f % 2, &error), error);
  live.finish();
  CHECK(live.stats().ticks_read == water_live::k_freeze_lag_ticks);
  CHECK(live.owed().dropped() == 20 - water_live::k_freeze_lag_ticks + (f - 1));
  CHECK(live.stats().overruns == 0);
}

TEST_CASE("water_live: a recording that was not submitted is recorded again from the same state") {
  // ADR-0081 decision 4: the armed ticks belong to the next recording the queue accepts.
  gfx::Device device;
  if (!open_device(device)) return;
  LiveWater a, b;
  const u64 expected = run(device, 6, 1, a);
  std::string error;
  REQUIRE_MESSAGE(b.create(device, dam_domain(), LiveOptions{}, &error), error);
  gfx::RenderGraph graph(device);
  for (u64 t = 1; t <= 6; ++t) {
    b.owe_tick(t);
    b.prepare();
    graph.reset();
    REQUIRE(b.record(graph, nullptr, "water_live", 0, &error));  // recorded, never submitted
    REQUIRE_MESSAGE(frame(device, graph, b, 1, &error), error);  // the frame recorded again
    // A redraw of the same frame after its commit records no step.
    graph.reset();
    REQUIRE(b.record(graph, nullptr, "water_live", 1, &error));
    CHECK(graph.pass_count() == 0);
    // Its reader still finds the state: the committed copy, imported for it, at the frame's tick.
    const water_live::StateView view = b.reader(graph);
    CHECK(view.state_address == b.step().state_buffer(b.step().current_copy()).address);
    CHECK(view.bed_address == b.step().bed_buffer().address);
    CHECK(view.tick == t);
  }
  b.finish();
  CHECK(b.step().state_hash(&error) == expected);
  CHECK(b.stats().ticks_read == 6);
}

TEST_CASE("water_live: a steady frame's record and commit allocate nothing") {
  // ADR-0081 decision 11: the list, the read-back blocks and the pipelines are made at create.
  gfx::Device device;
  if (!open_device(device)) return;
  LiveWater live;
  std::string error;
  REQUIRE_MESSAGE(live.create(device, dam_domain(), LiveOptions{}, &error), error);
  gfx::RenderGraph graph(device);
  for (u64 t = 1; t <= 4; ++t) {  // warm: the graph's own lists grow to the frame's passes
    live.owe_tick(t);
    REQUIRE_MESSAGE(frame(device, graph, live, static_cast<u32>(t % 2), &error), error);
  }
  u64 counted = 0;
  for (u64 t = 5; t <= 12; ++t) {
    live.owe_tick(t);
    const u64 before = mem::allocations_on_thread();
    live.prepare();
    graph.reset();
    REQUIRE(live.record(graph, nullptr, "water_live", static_cast<u32>(t % 2), &error));
    counted += mem::allocations_on_thread() - before;
    REQUIRE(graph.compile(&error));
    REQUIRE(gfx::submit_immediate(device, [&](gfx::CommandList c) { graph.execute(c); }, &error));
    const u64 before_commit = mem::allocations_on_thread();
    live.commit(static_cast<u32>(t % 2));
    counted += mem::allocations_on_thread() - before_commit;
  }
  CHECK(counted == 0);
}

TEST_CASE("water_live: a frame owing the most ticks it carries takes one timer zone") {
  // The renderer's timer holds one zone a registered frame step (R252): however many ticks, slots
  // and passes a frame records, the step opens its zone in its first pass and closes it in its
  // last, with nothing nested. A timer with room for two zones keeps both the step's and the one
  // recorded after it.
  gfx::Device device;
  if (!open_device(device)) return;
  LiveWater live;
  std::string error;
  REQUIRE_MESSAGE(live.create(device, dam_domain(), LiveOptions{}, &error), error);
  gfx::GpuTimer timer;
  REQUIRE_MESSAGE(timer.create(device, 1, 2, &error), error);
  if (!timer.supported()) {
    MESSAGE("no timestamps on this device");
    return;
  }
  gfx::RenderGraph graph(device);
  for (u64 t = 1; t <= 4; ++t)
    live.owe_tick(t);  // max_slots / slots_per_tick: four a frame
  for (u32 f = 0; f < 2; ++f) {
    live.prepare();
    graph.reset();
    REQUIRE(live.record(graph, &timer, "water_live", 0, &error));
    REQUIRE(graph.compile(&error));
    REQUIRE(gfx::submit_immediate(
        device,
        [&](gfx::CommandList c) {
          timer.begin_frame(c, 0);
          graph.execute(c);
          timer.begin(c, "after");
          timer.end(c);
          timer.end_frame(c);
        },
        &error));
    live.commit(0);
  }
  // The second frame's begin_frame read the first's zones.
  REQUIRE(timer.results().size() == 2);
  CHECK(std::string(timer.results()[0].name) == "water_live");
  CHECK(std::string(timer.results()[1].name) == "after");
  CHECK(timer.ms("water_live") > 0.0);
  CHECK(live.stats().ticks_committed == 4);
}

TEST_CASE("water_live: a reader of another graph reads the committed copy, not an unsent one") {
  // Three slots a tick flip the copy an odd number of times, so a recording that never reached
  // the queue leaves the host's flag on the copy it did not write.
  gfx::Device device;
  if (!open_device(device)) return;
  LiveWater live;
  std::string error;
  LiveOptions odd;
  odd.slots_per_tick = 3;
  odd.max_slots = 12;
  REQUIRE_MESSAGE(live.create(device, dam_domain(), odd, &error), error);
  const u32 committed = live.step().current_copy();
  live.owe_tick(1);
  live.prepare();
  gfx::RenderGraph a(device);
  REQUIRE(live.record(a, nullptr, "water_live", 0, &error));  // never submitted
  REQUIRE(live.step().current_copy() != committed);
  CHECK(live.reader(a).state_address ==
        live.step().state_buffer(live.step().current_copy()).address);
  CHECK(live.reader(a).tick == 1);
  gfx::RenderGraph b(device);
  const water_live::StateView view = live.reader(b);
  CHECK(view.state_address == live.step().state_buffer(committed).address);
  CHECK(view.tick == 0);
}

namespace {

// A slope falling east, 0.1 m a metre from 1.0 m at world x = 10 (W211's ground, as a host's
// height function gives it).
bool slope_ground(const void*, f64 x, f64, f64& out) {
  out = 1.0 - 0.1 * (x - 10.0);
  return true;
}

}  // namespace

TEST_CASE("water_live: a source on the ground's slope leaves through the open edge, counted") {
  // W211 (water_live.md, "A domain over a scene's own ground"): the bed from a host's ground, a
  // source of 0.05 m^3/s in the west, the east edge open. Held to the reference's own count of the
  // same domain (water_state's source and open edge), and to its own account: held + out == tick 0
  // + sources + round-off, and what the sources gave plus the remainders still owed is the
  // discharge times the time.
  gfx::Device device;
  if (!open_device(device)) return;
  scene::LiveWater block;
  block.name = "slope";
  block.tier = scene::LiveWaterTier::Live;
  block.origin = WorldPos{10.0, 0.0, -2.0};
  block.size = Vec2{8.0f, 4.0f};
  block.cell_m = 0.25f;
  block.bed_from_ground = true;
  block.open_east = true;
  scene::LiveWaterSource source;
  source.min = Vec2{0.0f, 1.0f};
  source.max = Vec2{1.0f, 3.0f};
  source.discharge_m3s = 0.05f;
  block.sources.push_back(source);
  water_live::DomainGround ground{&slope_ground, nullptr};
  DomainDesc d;
  std::string error;
  REQUIRE_MESSAGE(water_live::domain_from_block(block, d, &error, &ground), error);
  constexpr u32 k_ticks = 480;
  LiveWater live;
  REQUIRE_MESSAGE(live.create(device, d, LiveOptions{}, &error), error);
  gfx::RenderGraph graph(device);
  for (u32 t = 1; t <= k_ticks; ++t) {
    live.owe_tick(t);
    REQUIRE_MESSAGE(frame(device, graph, live, t % 2, &error), error);
  }
  live.finish();
  const water_live::LiveStats& s = live.stats();
  REQUIRE(s.ticks_read == k_ticks);
  CHECK(s.overruns == 0);
  water_live::Account account;
  REQUIRE_MESSAGE(live.read_account(account, &error), error);
  const f64 steps = static_cast<f64>(s.substeps);
  const f64 area = 0.25 * 0.25;
  const f64 cells = static_cast<f64>(d.bed_m.size());
  MESSAGE("source " << s.source_m3 << " out " << s.open_out_m3 << " held " << account.volume_m3
                    << " remainder " << account.remainder_m3 << " substeps " << steps);
  CHECK(s.open_out_m3 > 0.0);
  // The account closes to the update's own rounding (water_live.md, "Invariants": a closed basin's
  // bound, S x cells x 2^-24 x h_max x area).
  const f64 bound = steps * cells * k_ulp_f32 * account.max_depth_m * area;
  CHECK(std::fabs(account.volume_m3 + s.open_out_m3 - live.initial_volume_m3() - s.source_m3 -
                  s.roundoff_m3) <= bound);
  // The sources gave the block's discharge over the state's time, less what is still owed.
  const f64 owed = 0.05 * s.time_s;
  CHECK(std::fabs(s.source_m3 + account.remainder_m3 - owed) <= steps * k_ulp_f32 * owed);

  // The reference's count of the same domain over the same ticks.
  water_state::Config config;
  config.nx = d.grid.nx;
  config.ny = d.grid.ny;
  config.cell_m = static_cast<f64>(d.grid.cell_m);
  config.edges = d.edges;
  water_state::Solver reference(config);
  water_state::Inputs in;
  std::vector<f64> bed(d.bed_m.size());
  std::vector<f64> rate(d.bed_m.size());
  for (u32 i = 0; i < static_cast<u32>(bed.size()); ++i) {
    bed[i] = static_cast<f64>(static_cast<f32>(d.bed_m[i]));
    rate[i] = static_cast<f64>(static_cast<f32>(d.source_m_per_s[i]));
  }
  in.bed_m = {bed.data(), bed.size()};
  in.source_m_per_s = {rate.data(), rate.size()};
  for (u32 t = 0; t < k_ticks; ++t)
    reference.advance(in, static_cast<f64>(static_cast<f32>(1.0 / 60.0)));
  f64 ref_volume = 0.0;
  for (usize i = 0; i < bed.size(); ++i)
    ref_volume += reference.depth()[i] * area;
  const water_state::Ledger& ref = reference.ledger();
  MESSAGE("reference source " << ref.source_m3 << " out " << ref.open_edge_out_m3 << " held "
                              << ref_volume);
  // W175's bound for the count's flow: the volume and the outflow within S x 2^-23 of the
  // reference's, of the water involved.
  const f64 involved = ref.source_m3;
  CHECK(std::fabs(account.volume_m3 - ref_volume) <= steps * 2.0 * k_ulp_f32 * involved);
  CHECK(std::fabs(s.open_out_m3 - ref.open_edge_out_m3) <= steps * 2.0 * k_ulp_f32 * involved);
}
