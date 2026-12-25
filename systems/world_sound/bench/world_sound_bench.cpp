// Micro-benchmarks for the world_sound capability (docs/subsystems/world_sound.md, "Performance
// notes"; plan 11 §11.8). One iteration is one host tick of the stage under the null backend at 60
// ticks a second: the controlling thread's update and the audio thread's block of 800 frames (16.7
// ms of sound) with N clip voices sounding, which is what a game's clips cost a session.
#include <foundation/bench/bench.h>
#include <foundation/tunables/tunables.h>
#include <systems/world_sound/world_sound.h>

#include <cmath>
#include <schemas/scene.h>

using namespace engine;

ENGINE_BENCH_ARGS(world_sound_tick, "world_sound.tick_voices", 0, 8, 32, 64) {
  const u32 voices = static_cast<u32>(state.arg());
  scene::Sound block;
  scene::SoundClip tone;
  tone.name = "tone";
  scene::SoundRecipe recipe;
  recipe.kind = scene::SoundRecipeKind::Tone;
  recipe.frequency_hz = 440.0f;
  recipe.duration_s = 10.0f;
  tone.recipe = recipe;
  block.clips.push_back(tone);
  world_sound::SoundStage stage;
  world_sound::StageConfig config;
  config.mode = world_sound::AudioMode::Null;
  config.tick_hz = 60;
  config.voices = 64;
  std::string error;
  if (!stage.open(config, &block, &error)) return;
  stage.set_listener(WorldPos{0.0, 0.0, 0.0}, Vec3{0.0f, 0.0f, -1.0f}, Vec3{0.0f, 1.0f, 0.0f});
  u32 handles[64] = {};
  const auto start = [&] {
    for (u32 v = 0; v < voices; ++v) {
      if (handles[v] != 0) stage.stop(handles[v]);
      const WorldPos at{static_cast<f64>(v % 8) - 4.0, 0.0, -2.0 - static_cast<f64>(v / 8)};
      stage.play(0, &at, 0.1f, handles[v]);
    }
  };
  start();
  u32 ticks = 0;
  while (state.keep_running()) {
    if (++ticks == 500) {  // 8.3 s: before the 10 s tone runs out
      ticks = 0;
      start();
    }
    stage.tick();
    bench::keep(stage.last_block()[0]);
  }
  state.set_items(1);
}

namespace {

// A grove for `world_sound.world_tick`: N crowns on a 7 m grid round the listener, every tenth a
// conifer, so the six crowns of their own, the eight beds and the ears all sound.
struct Grove {
  Vector<world_sound::Crown> crowns;
  static void visit(void* user, const WorldPos& centre, f64 reach_m,
                    const world_sound::CrownSink& sink) {
    for (const world_sound::Crown& c : static_cast<Grove*>(user)->crowns) {
      const f64 dx = c.at.x - centre.x;
      const f64 dz = c.at.z - centre.z;
      if (dx * dx + dz * dz <= reach_m * reach_m) sink.emit(sink.user, c);
    }
  }
};

}  // namespace

// **The world's sound, one host tick** (S112): the wind described at every world voice (the gust
// at each crown's and bed's place, the ears), a refresh of the canopy table every 7.5 ticks at 60
// a second (`audio.world.refresh_hz` 8), and the audio thread's 800-frame block of 16 shaped-noise
// voices: what a session's world sound costs the frame's thread and the audio thread together.
// Since S114 every crown's path is taken at a refresh (path.h).
void world_tick(bench::State& state, bool path) {
  // S114: the path's terms on (the default) or the spreading alone, S112's world, for the pair.
  tunables::Tunable* terms = tunables::find("audio.world.path");
  if (terms != nullptr) terms->set_from_text(path ? "true" : "false");
  const u32 n = static_cast<u32>(state.arg());
  Grove grove;
  const u32 side = 1 + static_cast<u32>(std::sqrt(static_cast<f64>(n)));
  for (u32 i = 0; i < n; ++i) {
    world_sound::Crown c;
    c.at = WorldPos{7.0 * (static_cast<f64>(i % side) - side / 2.0), 0.0,
                    7.0 * (static_cast<f64>(i / side) - side / 2.0)};
    c.height_m = 9.0f;
    c.leaf_area_m2 = 150.0f;
    c.kind = i % 10 == 0 ? world_sound::CanopyClass::Needle : world_sound::CanopyClass::Blade;
    grove.crowns.push_back(c);
  }
  world_sound::SoundStage stage;
  world_sound::StageConfig config;
  config.mode = world_sound::AudioMode::Null;
  config.tick_hz = 60;
  config.world = true;
  std::string error;
  if (!stage.open(config, nullptr, &error)) return;
  stage.set_canopy(world_sound::CanopySource{&grove, &Grove::visit});
  gfx::WindDesc wind;
  wind.kind = gfx::WindKind::fixed;
  wind.speed_m_s = 6.0;
  wind.to_deg = 30.0;
  world_sound::WorldWind frame;
  frame.scene = &wind;
  frame.sky_time_s = 3600.0;
  f64 x = 0.0;
  while (state.keep_running()) {
    x += 1.4 / 60.0;  // a walk
    stage.set_listener(WorldPos{x, 1.7, 0.0}, Vec3{0.0f, 0.0f, -1.0f}, Vec3{0.0f, 1.0f, 0.0f});
    frame.sky_time_s += 1.0 / 60.0;
    frame.world_time_s += 1.0 / 60.0;
    stage.set_wind(frame);
    stage.tick();
    bench::keep(stage.last_block()[0]);
  }
  state.set_items(1);
  if (terms != nullptr) terms->reset();
}

// **A sea's records joined, as a host does once at the attach** (S128): N records of a surf zone
// four rows deep, 16 m apart, the rows' crests an eighth of the period apart, along a shore that
// bends 90 degrees over its length; one iteration is the whole join. 4,000 is about the forest
// staging's 3,920. The two rows are S122's 64 m squares and S128's one line a stretch.
void join_surf_bench(bench::State& state, bool stretch) {
  tunables::Tunable* form = tunables::find("audio.world.surf_stretch");
  if (form == nullptr) return;
  form->set_from_text(stretch ? "true" : "false");
  const u32 n = static_cast<u32>(state.arg());
  const u32 columns = n / 4;
  const f64 radius = 16.0 * static_cast<f64>(columns) / 1.5707963267948966;
  Vector<world_sound::Surf> records;
  records.reserve(n);
  for (u32 i = 0; i < columns; ++i) {
    const f64 a = 1.5707963267948966 * static_cast<f64>(i) / static_cast<f64>(columns);
    for (u32 k = 0; k < 4; ++k) {
      const f64 r = radius + 16.0 * static_cast<f64>(k);
      world_sound::Surf s;
      s.at = WorldPos{r * std::sin(a), 0.0, r * std::cos(a)};
      s.along = Vec2{static_cast<f32>(std::cos(a)), static_cast<f32>(-std::sin(a))};
      s.length_m = 16.0f;
      s.power_w_m = 900.0f;
      s.height_m = 1.0f;
      s.surf_similarity = 0.6f;
      s.period_s = 8.0f;
      s.arrival_s = static_cast<f32>(k);
      records.push_back(s);
    }
  }
  Vector<world_sound::SurfLine> lines;
  Vector<world_sound::Surf> rows;
  lines.reserve(n);
  rows.reserve(n);
  while (state.keep_running()) {
    lines.clear();
    rows.clear();
    bench::keep(world_sound::join_surf(records.data(), n, lines, rows));
  }
  state.set_items(n);
  form->reset();
}

ENGINE_BENCH_ARGS(world_sound_join_surf, "world_sound.join_surf", 500, 4000) {
  join_surf_bench(state, false);
}

ENGINE_BENCH_ARGS(world_sound_join_surf_stretch, "world_sound.join_surf_stretch", 500, 4000) {
  join_surf_bench(state, true);
}

ENGINE_BENCH_ARGS(world_sound_world_tick, "world_sound.world_tick", 100, 1000, 8000) {
  world_tick(state, true);
}

// The same with the path's terms off: what S114's air, forest and ground cost a refresh.
ENGINE_BENCH_ARGS(world_sound_world_tick_spreading, "world_sound.world_tick_spreading", 100, 1000,
                  8000) {
  world_tick(state, false);
}
