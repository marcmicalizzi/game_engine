#include "live_water_view.h"

#include "fly_camera.h"

#include <core/json/json.h>
#include <schemas/scene.h>

#include <cmath>
#include <cstdio>
#include <memory>

// docs/subsystems/water_live.md, "A scene's domain"; ADR-0081 decisions 5, 13 and 15. The one
// place engine-view reads ENGINE_VIEW_WATER_LIVE, once: the capability's half below, the build
// without it after the `#else`. The block comes from the renderer's one read of the scene's file
// (`renderer::SceneData::live_water`): this file opens no scene file of its own.

#if ENGINE_VIEW_WATER_LIVE

#include <domain/sim/scheduler.h>
#include <systems/renderer/frame_step.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/water_live/live_water.h>

namespace engine::view {

namespace {

constexpr const char* k_zone = "water_live";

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

bool live_water_load(const scene::LiveWater* block, const std::string& scene_path,
                     const gfx::Device& device, renderer::SceneRenderer& renderer,
                     std::string* error) {
  if (block == nullptr) {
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
  auto state = std::make_unique<State>();
  water_live::DomainDesc domain;
  if (!water_live::domain_from_block(*block, domain, error)) {
    if (error != nullptr) *error = scene_path + ": " + *error;
    return false;
  }
  state->name = domain.name;
  state->live = domain.live;
  state->grid = domain.grid;
  if (domain.live) {
    std::string why;
    if (!state->water.create(device, domain, water_live::LiveOptions{}, &why)) {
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
      for (u32 k = 0; k < scene.water_live_count(); ++k) {
        const gfx::WaterLiveGrid* g = scene.water_live_grid(k);
        const WorldPos c = scene.water_live_corner(k);
        const bool same = g->nx == domain.grid.nx && g->ny == domain.grid.ny &&
                          g->cell_m == domain.grid.cell_m &&
                          std::fabs(c.x - domain.grid.origin.x) < 1e-6 &&
                          std::fabs(c.y - domain.grid.origin.y) < 1e-6 &&
                          std::fabs(c.z - domain.grid.origin.z) < 1e-6;
        if (same) {
          state->body = k;
          break;
        }
      }
      if (scene.water_live_count() > 0 && state->body == ~0u) {
        if (error != nullptr)
          *error = scene_path + ": no water body's grid is live domain \"" + domain.name +
                   "\"'s (the same corner, cells and cell size)";
        renderer.remove_frame_step(&record_step, state.get());
        return false;
      }
      state->renderer = &renderer;
    }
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
  f64 volume = 0.0;
  std::string error;
  if (s.water.read_volume(volume, &error)) {
    out.set("volume_m3", volume);
    out.set("volume_drift_m3", volume - s.water.initial_volume_m3());
    out.set("volume_drift_relative",
            s.water.initial_volume_m3() > 0.0
                ? (volume - s.water.initial_volume_m3()) / s.water.initial_volume_m3()
                : 0.0);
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

bool live_water_load(const scene::LiveWater* block, const std::string& scene_path,
                     const gfx::Device&, renderer::SceneRenderer&, std::string* error) {
  if (block == nullptr || block->tier != scene::LiveWaterTier::Live) return true;
  if (error != nullptr)
    *error = scene_path +
             ": live_water names a live domain, which this build does not have: its capability "
             "(water_live) is switched off or not linked into this executable";
  return false;
}

void live_water_frame(u64, f64) {}
bool live_water_flight(bool, bool, f64, std::string*) { return true; }
void live_water_attach(FlySession&, u32, const f64*) {}
JsonValue live_water_summary() { return JsonValue::null(); }
void live_water_end(renderer::SceneRenderer&) {}
water_live::LiveWater* live_water() noexcept { return nullptr; }

}  // namespace engine::view

#endif
