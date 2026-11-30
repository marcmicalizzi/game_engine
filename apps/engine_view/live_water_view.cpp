#include "live_water_view.h"

#include "fly_camera.h"
#include "walk.h"

#include <core/json/json.h>
#include <systems/renderer/scene.h>

#include <cmath>
#include <cstdio>
#include <memory>
#include <schemas/scene.h>

// docs/subsystems/water_live.md, "A scene's domain"; ADR-0081 decisions 5, 13 and 15. The one
// place engine-view reads ENGINE_VIEW_WATER_LIVE, once: the capability's half below, the build
// without it after the `#else`. The block comes from the renderer's one read of the scene's file
// (`renderer::SceneData::live_water`): this file opens no scene file of its own.

#if ENGINE_VIEW_WATER_LIVE

#include <domain/scene_gen/scene_gen.h>
#include <domain/scene_gen/tile_source.h>
#include <domain/sim/scheduler.h>
#include <systems/renderer/frame_step.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/terrain.h>
#include <systems/renderer/terrain_tiles.h>
#include <systems/water_live/live_water.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <span>

namespace engine::view {

namespace {

constexpr const char* k_zone = "water_live";

// ---- W211: the drawn ground under a domain, the scene's baked water
// ------------------------------

// The drawn ground over the domain's footprint (water_live.md, "A domain over a scene's own
// ground"): the window of the finest drawn lattice's points under it, asked for once, and the cell
// of that lattice under a point split by the grid's diagonal, as walk.cpp's `drawn_at` holds the
// walker to the drawn ground.
struct DrawnWindow {
  scene_gen::Lattice lattice;
  bool tiled = false;
  i64 i0 = 0;
  i64 j0 = 0;
  u32 nx = 0;
  u32 nz = 0;
  Vector<f32> heights;
};

bool drawn_height(const void* context, f64 x, f64 z, f64& out) {
  const auto& w = *static_cast<const DrawnWindow*>(context);
  const scene_gen::Lattice& l = w.lattice;
  const f64 fx =
      w.tiled ? (x * 1000.0) / static_cast<f64>(l.spacing_mm) : (x - l.origin_x) / l.spacing;
  const f64 fz =
      w.tiled ? (z * 1000.0) / static_cast<f64>(l.spacing_mm) : (z - l.origin_z) / l.spacing;
  const i64 i = static_cast<i64>(std::floor(fx));
  const i64 j = static_cast<i64>(std::floor(fz));
  const i64 li = i - w.i0;
  const i64 lj = j - w.j0;
  if (li < 0 || lj < 0 || li + 1 >= i64{w.nx} || lj + 1 >= i64{w.nz}) return false;
  const u32 row = w.nx;
  const u32 at = static_cast<u32>(lj) * row + static_cast<u32>(li);
  const f32 h[4] = {w.heights[at], w.heights[at + 1], w.heights[at + row], w.heights[at + row + 1]};
  for (const f32 corner : h)
    if (!(corner == corner)) return false;
  out = static_cast<f64>(drawn_triangle(h, static_cast<f32>(fx - static_cast<f64>(i)),
                                        static_cast<f32>(fz - static_cast<f64>(j))));
  return true;
}

// Whether the ground is drawn from the world's tiles: a tiles ground (the forest's kind), or a
// world that asks for its ground as tiles.
bool drawn_from_tiles(const renderer::SceneData& data) {
  return renderer::terrain_provider(data.terrain) == "tiles" || data.world.ground;
}

// The finest drawn lattice's index of world metres `m` along one axis.
i64 lattice_index(const DrawnWindow& w, f64 m, bool z_axis) {
  const scene_gen::Lattice& l = w.lattice;
  const f64 f = w.tiled ? (m * 1000.0) / static_cast<f64>(l.spacing_mm)
                        : (m - (z_axis ? l.origin_z : l.origin_x)) / l.spacing;
  return static_cast<i64>(std::floor(f));
}

// The window of the finest drawn lattice under the domain, asked for once: a tiles ground's tile
// source at its finest world ring's spacing, a terrain grid's provider on its own lattice (the
// part of the window off the grid is left NaN, so a cell there refuses the load by name).
bool make_window(const renderer::SceneData& data, const scene::LiveWater& block,
                 const renderer::TerrainSampler& sampler, DrawnWindow& w, std::string* error) {
  const renderer::TerrainDesc& terrain = data.terrain;
  w.tiled = drawn_from_tiles(data);
  if (w.tiled) {
    const renderer::TerrainTilesDesc tiles = renderer::terrain_tiles_desc(data.world);
    const i64 tile_mm = static_cast<i64>(std::llround(static_cast<f64>(tiles.tile_size) * 1000.0));
    const u32 cells = renderer::terrain_tile_cells(tiles, 0);
    w.lattice = renderer::terrain_ring_lattice(tile_mm / static_cast<i64>(cells == 0 ? 1 : cells));
  } else {
    w.lattice = renderer::terrain_scene_lattice(terrain);
  }
  const f64 x1 = block.origin.x + static_cast<f64>(block.size.x);
  const f64 z1 = block.origin.z + static_cast<f64>(block.size.y);
  w.i0 = lattice_index(w, block.origin.x, false);
  w.j0 = lattice_index(w, block.origin.z, true);
  const i64 nx = lattice_index(w, x1, false) + 2 - w.i0;
  const i64 nz = lattice_index(w, z1, true) + 2 - w.j0;
  constexpr i64 k_most_points = i64{1} << 26;  // 256 MiB of heights
  if (nx < 2 || nz < 2 || nx * nz > k_most_points) {
    if (error != nullptr)
      *error =
          "live_water.bed_from_ground: the domain's footprint spans too many of the ground's "
          "points";
    return false;
  }
  w.nx = static_cast<u32>(nx);
  w.nz = static_cast<u32>(nz);
  w.heights.resize(static_cast<u32>(nx * nz), std::numeric_limits<f32>::quiet_NaN());
  const f64 time = terrain.time_s;
  if (w.tiled) {
    const scene_gen::TileSource source = sampler.provider().tiles();
    if (!source.valid()) {
      if (error != nullptr)
        *error = "live_water.bed_from_ground: the ground is drawn from tiles, but its provider \"" +
                 std::string(renderer::terrain_provider(terrain)) +
                 "\" gives no tile source to sample";
      return false;
    }
    constexpr i64 k_i32 = std::numeric_limits<i32>::max();
    if (w.i0 < -k_i32 || w.j0 < -k_i32 || w.i0 + nx > k_i32 || w.j0 + nz > k_i32 ||
        !source.heights(time, w.lattice.spacing_mm, static_cast<i32>(w.i0), static_cast<i32>(w.j0),
                        w.nx, w.nz, std::span<f32>(w.heights.data(), w.heights.size()))) {
      // The set has nothing somewhere under the window: each cell then asks for its own corners,
      // and the first with none refuses the load by name.
      std::fill(w.heights.begin(), w.heights.end(), std::numeric_limits<f32>::quiet_NaN());
      for (i64 j = 0; j + 1 < nz; ++j) {
        for (i64 i = 0; i + 1 < nx; ++i) {
          f32 corners[4];
          if (!source.heights(time, w.lattice.spacing_mm, static_cast<i32>(w.i0 + i),
                              static_cast<i32>(w.j0 + j), 2, 2, std::span<f32>(corners, 4)))
            continue;
          const u32 at = static_cast<u32>(j * nx + i);
          w.heights[at] = corners[0];
          w.heights[at + 1] = corners[1];
          w.heights[at + w.nx] = corners[2];
          w.heights[at + w.nx + 1] = corners[3];
        }
      }
    }
    return true;
  }
  // The grid: the part of the window on it, row by row.
  const i64 size = static_cast<i64>(w.lattice.size);
  const i64 a0 = std::max<i64>(w.i0, 0);
  const i64 a1 = std::min<i64>(w.i0 + nx, size);
  const i64 b0 = std::max<i64>(w.j0, 0);
  const i64 b1 = std::min<i64>(w.j0 + nz, size);
  if (a1 <= a0 || b1 <= b0) return true;
  Vector<f32> part;
  part.resize(static_cast<u32>((a1 - a0) * (b1 - b0)), 0.0f);
  sampler.provider().grid(w.lattice, static_cast<i32>(a0), static_cast<i32>(b0),
                          static_cast<u32>(a1 - a0), static_cast<u32>(b1 - b0),
                          std::span<f32>(part.data(), part.size()));
  for (i64 j = b0; j < b1; ++j)
    for (i64 i = a0; i < a1; ++i)
      w.heights[static_cast<u32>((j - w.j0) * nx + (i - w.i0))] =
          part[static_cast<u32>((j - b0) * (a1 - a0) + (i - a0))];
  return true;
}

struct State {
  std::string name;
  bool live = false;
  std::string baked;  // why a live domain runs baked, or empty
  water_live::DomainGrid grid;
  water_live::LiveWater water;
  std::unique_ptr<sim::SimScheduler> scheduler;
  bool registered = false;
  // A session's tick observer (live_water_attach).
  FlySession::TickObserver next = nullptr;
  void* next_user = nullptr;
  u32 session_hz = 0;
  // W211: what the bed was taken from and what it cost (water_live.md, "A domain over a scene's
  // own ground").
  bool bed_from_ground = false;
  bool bed_tiled = false;
  f64 bed_spacing_m = 0.0;
  u64 bed_points = 0;
  f64 bed_load_ms = 0.0;
  f64 bed_point_diff_max_m = 0.0;
  std::string start_body;
  bool start_claimed = false;  // R266: the reader made no mesh of it (`live_water_start`)
  std::string start_baked;     // R266: why an unclaimed start body stays drawn baked, or empty
  std::string body_not_drawn;  // W212: why the scene's grid body stays parked, or empty
  const f64* world_rate = nullptr;
  bool said_freeze = false;
  // W192: the renderer, and the scene's body drawn from this domain (its live body index), or ~0u.
  renderer::SceneRenderer* renderer = nullptr;
  u32 body = ~0u;
};

std::unique_ptr<State> g_state;

bool record_step(const renderer::FrameStepContext& context, void* user, std::string* error) {
  State& state = *static_cast<State*>(user);
  if (!state.water.record(*context.graph, context.timer, k_zone, context.slot, error)) return false;
  // W192 (water.md, "A body drawn from the live state"): the body's grid reads this recording's
  // current copy, and the pool pass declares the step's buffers as reads.
  if (state.body != ~0u && state.renderer != nullptr) {
    const water_live::StateView view = state.water.reader(*context.graph);
    const renderer::GpuScene& scene = state.renderer->scene();
    scene.set_water_live_source(state.body, view.state_address, view.bed_address, context.slot,
                                water_live::StepParams{}.dry_depth_m);  // the solver's default
    scene.set_water_live_reads(context.graph, view.state, view.bed);
  }
  return true;
}

void commit_step(const renderer::FrameStepCommit& commit, void* user) {
  static_cast<State*>(user)->water.commit(commit.slot);
}

// The owner's decision A, said once (ADR-0081): the first freeze, and what it dropped from.
void arm(State& s) {
  s.water.prepare();
  if (s.said_freeze || s.water.owed().freezes() == 0) return;
  s.said_freeze = true;
  std::fprintf(stderr,
               "engine-view: live water \"%s\" fell a quarter second behind its ticks and froze "
               "at tick %llu: ticks owed while it is frozen are dropped and counted\n",
               s.name.c_str(), static_cast<unsigned long long>(s.water.owed().first_dropped()));
}

// After the observers chained before it, as the animated world's clock does (animation.h): step k
// of the world falls due at session tick k * session_hz / 60, integer arithmetic.
void observe_tick(void* user, const FlySession& session, const input::InputState& input) {
  auto* s = static_cast<State*>(user);
  if (s->next != nullptr) s->next(s->next_user, session, input);
  const u64 due = session.tick().value * water_live::k_tick_hz / s->session_hz;
  while (s->scheduler->tick().value < due) {
    if (s->world_rate != nullptr) s->water.set_world_rate(*s->world_rate);
    s->scheduler->step();
  }
}

}  // namespace

bool live_water_claims(bool lifts_grid) noexcept { return lifts_grid; }

bool live_water_flight(bool restart_here, bool recorded, f64 world_rate, std::string* error) {
  if (!g_state || !g_state->scheduler) return true;
  State& s = *g_state;
  if (restart_here && !s.water.restart(error)) return false;
  if (recorded) {
    s.water.set_world_rate(world_rate);
    s.scheduler->step();
  }
  arm(s);
  return true;
}

void live_water_attach(FlySession& session, u32 session_hz, const f64* world_rate) {
  if (!g_state || !g_state->scheduler) return;
  State& s = *g_state;
  s.session_hz = session_hz > 0 ? session_hz : 1u;
  s.world_rate = world_rate;
  s.next = session.tick_observer();
  s.next_user = session.tick_observer_user();
  session.set_tick_observer(&observe_tick, &s);
}

bool live_water_load(const renderer::SceneData& data, const std::string& scene_path,
                     const gfx::Device& device, renderer::SceneRenderer& renderer,
                     std::string* error) {
  if (!data.live_water) {
    // W192: a water body whose shape is a grid is drawn from a live domain, and with none it would
    // stand parked under the ground for the whole run: refused, as a grid no domain matches is.
    if (renderer.scene().water_live_count() > 0) {
      if (error != nullptr)
        *error = scene_path + ": a water body's shape is a grid, which is drawn from a live domain, " +
                 "and the scene names none (its live_water block)";
      return false;
    }
    return true;
  }
  // A baked block steps nothing, so it takes nothing from the ground.
  scene::LiveWater local = *data.live_water;
  if (local.tier != scene::LiveWaterTier::Live) local.bed_from_ground = false;
  const scene::LiveWater* block = &local;
  auto state = std::make_unique<State>();
  // W211: the bed from the drawn ground, the scene's baked water (water_live.md, "A domain over a
  // scene's own ground"). Only for a block that asks, so a scene with none samples nothing.
  std::unique_ptr<renderer::TerrainSampler> sampler;
  std::unique_ptr<DrawnWindow> window;
  water_live::DomainGround ground;
  const auto bed_start = std::chrono::steady_clock::now();
  if (block->bed_from_ground && data.terrain.enabled) {
    sampler = std::make_unique<renderer::TerrainSampler>(data.terrain);
    if (!sampler->ok()) {
      if (error != nullptr)
        *error = scene_path + ": live_water.bed_from_ground: " + sampler->error();
      return false;
    }
    window = std::make_unique<DrawnWindow>();
    if (!make_window(data, *block, *sampler, *window, error)) {
      if (error != nullptr) *error = scene_path + ": " + *error;
      return false;
    }
    ground = water_live::DomainGround{&drawn_height, window.get()};
  }
  Vector<scene::WaterBody> bodies;
  Vector<scene::WaterChannel> channels;
  std::string grid_body;
  for (const renderer::SceneMeshInfo& info : data.mesh_info) {
    if (!info.water) continue;
    if (info.water->channel)
      channels.push_back(info.water->channel_source);
    else if (!info.water->body.shape.grid)  // W192's grid body is the domain's drawing, not baked
      bodies.push_back(info.water->body);
    else if (grid_body.empty())
      grid_body = info.water->body.name;
  }
  // R266: the body the domain starts from, which the reader left out of the drawing for it.
  if (data.live_water_start) bodies.push_back(*data.live_water_start);
  water_live::DomainWaters waters;
  waters.bodies = {bodies.data(), bodies.size()};
  waters.channels = {channels.data(), channels.size()};
  water_live::DomainDesc domain;
  if (!water_live::domain_from_block(*block, domain, error, ground.height ? &ground : nullptr,
                                     &waters)) {
    if (error != nullptr) *error = scene_path + ": " + *error;
    return false;
  }
  if (window) {
    state->bed_from_ground = true;
    state->bed_tiled = window->tiled;
    state->bed_spacing_m = window->tiled ? static_cast<f64>(window->lattice.spacing_mm) / 1000.0
                                         : window->lattice.spacing;
    state->bed_points = u64{window->nx} * window->nz;
    state->bed_load_ms =
        std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - bed_start)
            .count();
    // How far the provider's own surface at the cells' centres (what the ground-follow stands on)
    // lies from the drawn ground the bed is: at most 65,536 cells, evenly strided.
    const u32 cells = domain.grid.nx * domain.grid.ny;
    const u32 stride = cells > 65536u ? cells / 65536u : 1u;
    const f64 cell = static_cast<f64>(domain.grid.cell_m);
    for (u32 c = 0; c < cells; c += stride) {
      const f64 x = block->origin.x + (c % domain.grid.nx + 0.5) * cell;
      const f64 z = block->origin.z + (c / domain.grid.nx + 0.5) * cell;
      const f64 point = static_cast<f64>(sampler->provider().height_mm(
          data.terrain.time_s, scene_gen::nearest_mm(x), scene_gen::nearest_mm(z)));
      const f64 diff = std::fabs(point - (domain.bed_m[c] + block->origin.y));
      state->bed_point_diff_max_m = std::max(state->bed_point_diff_max_m, diff);
    }
  }
  state->start_body = domain.start_body;
  state->start_claimed = data.live_water_start.has_value();
  state->name = domain.name;
  state->live = domain.live;
  state->grid = domain.grid;
  if (domain.live) {
    std::string why;
    if (!state->water.create(device, domain, water_live::LiveOptions{}, &why)) {
      // R266: the body it starts from was left out of the scene's drawing for the live domain, so
      // running baked would draw that pool nowhere: refused, naming both.
      if (state->start_claimed) {
        if (error != nullptr)
          *error = scene_path + ": live water \"" + domain.name +
                   "\" cannot run live on this device (" + why + "), and the baked body \"" +
                   domain.start_body +
                   "\" it starts from is not drawn baked while its domain is live: set the "
                   "domain's tier to Baked to draw the body";
        return false;
      }
      // ADR-0081 decision 12: said once, and the scene runs without it.
      state->baked = why;
      std::fprintf(stderr, "engine-view: live water \"%s\" runs baked: %s\n", domain.name.c_str(),
                   why.c_str());
    } else {
      // ADR-0081 decision 5: a scheduler only where a capability installs a system in it.
      sim::SimSchedulerConfig config;
      config.hz = water_live::k_tick_hz;
      state->scheduler = std::make_unique<sim::SimScheduler>(config);
      state->water.install(*state->scheduler);
      if (!renderer.add_frame_step(&record_step, &commit_step, state.get(), k_zone, error)) {
        if (error != nullptr) *error = "live water: " + *error;
        return false;
      }
      state->registered = true;
      // W192: the body drawn from this domain is the grid body whose grid is the domain's.
      const renderer::GpuScene& scene = renderer.scene();
      u32 lifted = ~0u;
      for (u32 k = 0; k < scene.water_live_count(); ++k) {
        const gfx::WaterLiveGrid* g = scene.water_live_grid(k);
        const WorldPos c = scene.water_live_corner(k);
        const bool same = g->nx == domain.grid.nx && g->ny == domain.grid.ny &&
                          g->cell_m == domain.grid.cell_m &&
                          std::fabs(c.x - domain.grid.origin.x) < 1e-6 &&
                          std::fabs(c.y - domain.grid.origin.y) < 1e-6 &&
                          std::fabs(c.z - domain.grid.origin.z) < 1e-6;
        if (same) {
          lifted = k;
          break;
        }
      }
      if (scene.water_live_count() > 0 && lifted == ~0u) {
        if (error != nullptr)
          *error = scene_path + ": no water body's grid is live domain \"" + domain.name +
                   "\"'s (the same corner, cells and cell size)";
        renderer.remove_frame_step(&record_step, state.get());
        return false;
      }
      state->renderer = &renderer;
      // R266: a start body the read kept (streaming was asked for) is drawn baked, so a grid body
      // the run lifted after all (streaming refused) stays parked rather than draw the pool twice.
      if (state->start_claimed || domain.start_body.empty()) state->body = lifted;
      // R266: said once, what the scene's drawing left out; the reader claims the body only where
      // a grid body draws the domain, so an unclaimed one stays drawn baked, and why is said.
      if (state->start_claimed)
        std::fprintf(stderr,
                     "engine-view: live water \"%s\" starts from the baked body \"%s\", which is "
                     "its water at tick 0 and is not drawn baked\n",
                     domain.name.c_str(), domain.start_body.c_str());
      else if (!domain.start_body.empty() && state->body == ~0u) {
        state->start_baked = grid_body.empty()  ? "the scene has no grid body"
                             : lifted == ~0u    ? "this run lifts no grid body"
                                                : "streaming was asked for, so the grid body "
                                                  "the run lifted after all is left parked";
        std::fprintf(stderr,
                     "engine-view: live water \"%s\" starts from the baked body \"%s\", which "
                     "stays drawn baked: nothing draws the live domain (%s)\n",
                     domain.name.c_str(), domain.start_body.c_str(), state->start_baked.c_str());
      }
    }
  }
  // W212: a grid body nothing lifts stays parked under the ground; said, not silent. The state
  // still steps where it can.
  if (!grid_body.empty() && state->body == ~0u) {
    // R266: lifted, and kept parked under the start body drawn baked.
    const bool kept = !state->start_baked.empty() && renderer.scene().water_live_count() > 0;
    state->body_not_drawn = !domain.live           ? "the domain's tier is baked"
                            : !state->baked.empty() ? "the domain runs baked: " + state->baked
                            : kept ? "the baked body \"" + domain.start_body + "\" is drawn instead"
                                   : "this run lifts no grid body (a streamed scene's pool pass "
                                     "does not)";
    std::fprintf(stderr, "engine-view: water body \"%s\" is not drawn: %s\n", grid_body.c_str(),
                 state->body_not_drawn.c_str());
  }
  g_state = std::move(state);
  return true;
}

void live_water_frame(u64 world_ticks, f64 world_rate) {
  if (!g_state || !g_state->scheduler) return;
  g_state->water.set_world_rate(world_rate);
  while (g_state->scheduler->tick().value < world_ticks)
    g_state->scheduler->step();
  arm(*g_state);
}

JsonValue live_water_summary() {
  if (!g_state) return JsonValue::null();
  State& s = *g_state;
  JsonValue out = JsonValue::object();
  out.set("name", s.name);
  out.set("tier", s.live && s.baked.empty() ? "live" : "baked");
  if (!s.baked.empty()) out.set("baked_because", s.baked);
  if (!s.body_not_drawn.empty()) out.set("body_not_drawn", s.body_not_drawn);  // W212
  out.set("nx", u64{s.grid.nx});
  out.set("ny", u64{s.grid.ny});
  out.set("cell_m", static_cast<f64>(s.grid.cell_m));
  JsonValue origin = JsonValue::array();
  origin.push_back(s.grid.origin.x);
  origin.push_back(s.grid.origin.y);
  origin.push_back(s.grid.origin.z);
  out.set("origin", std::move(origin));
  if (!s.water.stepping()) return out;
  s.water.finish();
  const water_live::LiveStats& st = s.water.stats();
  const water_live::OwedTicks& owed = s.water.owed();
  out.set("world_ticks", s.scheduler ? s.scheduler->tick().value : u64{0});
  out.set("ticks_owed", st.ticks_owed);
  out.set("ticks_committed", st.ticks_committed);
  out.set("ticks_stepped", st.ticks_read);
  out.set("ticks_still", st.ticks_still);
  out.set("ticks_dropped", owed.dropped());
  out.set("first_dropped", owed.first_dropped());
  out.set("freezes", owed.freezes());
  out.set("ticks_waiting", u64{owed.size()});
  out.set("last_tick", st.last_tick_read);
  out.set("substeps", st.substeps);
  out.set("most_substeps", u64{st.most_substeps});
  out.set("overruns", st.overruns);
  out.set("most_lag_ticks", u64{st.most_lag});
  out.set("time_s", st.time_s);
  out.set("recordings", st.recordings);
  out.set("commits", st.commits);
  out.set("restarts", u64{st.restarts});
  out.set("ticks_unread", st.ticks_unread);
  out.set("slots_per_tick", u64{s.water.options().slots_per_tick});
  out.set("max_slots", u64{s.water.options().max_slots});
  out.set("freeze_lag_ticks", u64{water_live::k_freeze_lag_ticks});
  out.set("volume_m3_tick0", s.water.initial_volume_m3());
  // W211 (water_live.md, "A domain over a scene's own ground"): the bed, the edges, the sources
  // and the whole account.
  out.set("bed", s.bed_from_ground ? "ground" : "floor");
  if (s.bed_from_ground) {
    out.set("bed_ground", s.bed_tiled ? "tiles" : "grid");
    out.set("bed_spacing_m", s.bed_spacing_m);
    out.set("bed_points", s.bed_points);
    out.set("bed_load_ms", s.bed_load_ms);
    out.set("bed_point_diff_max_m", s.bed_point_diff_max_m);
  }
  const water_state::Edges& edges = s.water.edges();
  std::string open;
  const auto edge = [&open](water_state::Edge e, const char* name) {
    if (e != water_state::Edge::open) return;
    if (!open.empty()) open += ",";
    open += name;
  };
  edge(edges.west, "west");
  edge(edges.east, "east");
  edge(edges.south, "south");
  edge(edges.north, "north");
  out.set("open_edges", open);
  out.set("discharge_m3s", s.water.discharge_m3s());
  out.set("source_m3", st.source_m3);
  out.set("source_owed_m3", s.water.discharge_m3s() * st.time_s);
  out.set("open_out_m3", st.open_out_m3);
  out.set("roundoff_m3", st.roundoff_m3);
  if (!s.start_body.empty()) {
    out.set("start_body", s.start_body);
    out.set("start_body_claimed", s.start_claimed);  // R266: not drawn baked
    if (!s.start_baked.empty()) out.set("start_body_baked_because", s.start_baked);
  }
  water_live::Account account;
  std::string error;
  if (s.water.read_account(account, &error)) {
    const f64 volume = account.volume_m3;
    out.set("volume_m3", volume);
    out.set("volume_drift_m3", volume - s.water.initial_volume_m3());
    out.set("volume_drift_relative",
            s.water.initial_volume_m3() > 0.0
                ? (volume - s.water.initial_volume_m3()) / s.water.initial_volume_m3()
                : 0.0);
    out.set("source_remainder_m3", account.remainder_m3);
    out.set("max_depth_m", account.max_depth_m);
    out.set("wet_cells", account.wet_cells);
    // held + out == tick 0 + sources + round-off, to the update's own rounding (water_live.md,
    // "Invariants": S x cells x 2^-24 x h_max x area).
    out.set("account_drift_m3",
            volume + st.open_out_m3 - s.water.initial_volume_m3() - st.source_m3 - st.roundoff_m3);
    const f64 area = static_cast<f64>(s.grid.cell_m) * static_cast<f64>(s.grid.cell_m);
    out.set("account_bound_m3", static_cast<f64>(st.substeps) * static_cast<f64>(s.grid.nx) *
                                    static_cast<f64>(s.grid.ny) * account.max_depth_m * area /
                                    16777216.0);
  } else {
    out.set("volume_error", error);
  }
  // The state's bytes (FNV-1a over every plane), for a case comparing two runs on one device.
  char hash[17];
  std::snprintf(hash, sizeof hash, "%016llx",
                static_cast<unsigned long long>(s.water.step().state_hash(&error)));
  out.set("state_hash", std::string(hash));
  return out;
}

void live_water_end(renderer::SceneRenderer& renderer) {
  if (!g_state) return;
  if (g_state->registered) renderer.remove_frame_step(&record_step, g_state.get());
  g_state.reset();
}

water_live::LiveWater* live_water() noexcept {
  return g_state && g_state->water.stepping() ? &g_state->water : nullptr;
}

}  // namespace engine::view

#else  // a build without the capability: a baked block is carried, a live one refused

namespace engine::view {

bool live_water_load(const renderer::SceneData& data, const std::string& scene_path,
                     const gfx::Device&, renderer::SceneRenderer&, std::string* error) {
  if (!data.live_water || data.live_water->tier != scene::LiveWaterTier::Live) return true;
  if (error != nullptr)
    *error = scene_path +
             ": live_water names a live domain, which this build does not have: its capability "
             "(water_live) is switched off or not linked into this executable";
  return false;
}

bool live_water_claims(bool) noexcept { return false; }
void live_water_frame(u64, f64) {}
bool live_water_flight(bool, bool, f64, std::string*) { return true; }
void live_water_attach(FlySession&, u32, const f64*) {}
JsonValue live_water_summary() { return JsonValue::null(); }
void live_water_end(renderer::SceneRenderer&) {}
water_live::LiveWater* live_water() noexcept { return nullptr; }

}  // namespace engine::view

#endif
