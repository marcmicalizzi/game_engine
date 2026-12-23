// engine-view's command line as a table (docs/subsystems/apps.md, "engine-view's flags are a
// table"; roadmap T243): every flag the app takes is one row of `flag_table()` — its name, what it
// takes, the function that lands it in `Options`, a value a test passes, and its block of the usage
// text — and both the parser and the usage are walks of that one table, so the two cannot
// disagree, and `tests/flags_tests.cpp` walks it with no device. The table is a constant array
// built at compile time; finding a flag compares names and allocates nothing.
//
// The checks that read one flag against another (a live session and `--offscreen`, `--scene` and
// `--mesh`, the capability refusals) are not the table's: they run in main.cpp's run_view once
// every flag has been read, as before, because a refusal there names the pair and needs them all.
#pragma once

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/math/world.h>
#include <domain/geometry/cluster_lod.h>
#include <domain/gfx/display.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/settings.h>

#include <cstdio>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace engine::view {

// Frames the window's loop records ahead of the GPU unless `--frames-in-flight` says otherwise.
inline constexpr u32 k_frames_in_flight = 2;

// Everything the flags say, filled by `parse_flags` and read by main.cpp's loops.
struct Options {
  u32 width = 1280;
  u32 height = 720;
  u32 frames = 0;
  std::string capture;
  // Offscreen: also capture every n-th frame of the run as <capture stem>-<frame>.png, drawn at
  // that frame (its camera, its time-lapse), not after the run. 0 captures the last frame only.
  u32 capture_every = 0;
  // Offscreen: the change between consecutive displayed frames from `temporal_from` on, written
  // as JSON (renderer::TemporalChange; R171 leg 4). Each such frame is drawn by a colour capture.
  std::string temporal;
  u32 temporal_from = 0;
  bool vsync = true;
  // The window's presentation (docs/subsystems/apps.md, "Pacing"): the present mode asked for by
  // name ("" is FIFO, or `--no-vsync`'s choice), the swapchain's images, the frames the loop keeps
  // in flight, and the pacer.
  std::string present;
  u32 swapchain_images = 3;
  u32 frames_in_flight = k_frames_in_flight;
  std::string pace = "auto";
  i64 present_max_hz = -1;     // --present-max-hz; -1 takes view.present.max_hz
  bool present_timing = true;  // --no-present-timing: a measured window asks for no display times
  // --terrain-async: an offscreen run's ground rebuilds behind the frames, as a window's
  // (apps.md, "The frame record's walk"), rather than waited for inside the frame.
  bool terrain_async = false;
  bool windowed = false;    // --windowed: a replay's --benchmark flies in the window
  bool borderless = false;  // --borderless: no decorations, at the primary display's corner
  bool fullscreen = false;  // --fullscreen: desktop fullscreen from the start (Alt+Enter toggles)
  // --present-bits: the bits a channel the window's swapchain asks for. 0 is `auto`, 10 where the
  // surface offers A2B10G10R10 in the sRGB non-linear colour space and 8 otherwise; the renderer's
  // colour target follows the swapchain (apps.md, "--dither on|off and --present-bits").
  u32 present_bits = 0;
  // --present-format (E39; docs/subsystems/apps.md, "--present-format"): `auto`, `sdr8` and
  // `sdr10` are `--present-bits auto`, 8 and 10; `hdr10` and `scrgb` ask the window's swapchain for
  // the HDR format and colour space exactly (refused, naming what the surface offers, where it
  // offers neither), and an offscreen run draws into that format with that encode.
  gfx::PresentFormat present_format = gfx::PresentFormat::Auto;
  bool present_format_set = false;
  u32 adapter = 0;
  bool validation = false;
  u32 grid = 257;
  std::string log_spec;
  std::string startup_trace;  // `--startup-trace <out.json>` (startup.h)
  // The window's loading presentation (loading.h; apps.md, "The loading presentation"; W79).
  bool loading_overlay = true;  // --no-loading-overlay
  bool load_on_main = false;    // --load-on-main: the load as it was, for the before
  u32 test_slow_load_ms = 0;    // --test-slow-load <ms>: a stage that sleeps on the load thread
  std::string shaders;
  std::string mesh;        // glTF or .clusters file; empty renders a procedural scene
  std::string procedural;  // which one: "" / "heightfield", or "shredded-atlas"
  // What the LOD builder is told (geometry.md, "What the simplifier is given, and why"). It is
  // part of the derived-data cache key, so `--uv-seams none` builds and addresses its own
  // container and `engine-content build --uv-seams none` writes exactly that one: a before and
  // after comparison of the seam rule is two command lines rather than two builds of the tree.
  geometry::ClusterLodOptions lod;
  std::string scene;       // a scene JSON file: meshes and instances of them
  std::string ddc;         // derived-data root; empty is found from the executable
  std::string materials;   // the material pack (materials.md); empty is the repository's
  u32 grid_instances = 0;  // n: place the one mesh n x n times
  bool cache = true;
  f32 orbit = 0.0f;  // 0: breathe
  // `--fly`: a scripted camera path. `fly_frames` of 0 is off, and `--fly` then also sets
  // `--frames` unless one was given, because a path shorter than itself says nothing.
  f32 fly_from = 0.0f;
  f32 fly_to = 0.0f;
  u32 fly_frames = 0;
  // Where a streamed page's bytes come from. `auto` takes the containers when every mesh has one;
  // `file` refuses to run without them, so a measurement cannot silently fall back; `host` is the
  // in-memory source, which is the A of the host-memory A/B.
  enum class PageSource : u8 { automatic, file, host };
  PageSource page_source = PageSource::automatic;
  // `--page-budget-pct`: the residency budget as a percentage of *this scene's* page bytes, which
  // is how a budget is actually thought about ("a quarter of the working set") and the only way to
  // say it before the scene is loaded and its page table counted. 0 leaves `--page-budget` alone.
  u32 page_budget_pct = 0;
  bool animate = false;
  std::string clip;  // --animate's optional value: a clip name or an index
  // `--morph <name|index>=<weight>`, repeatable: the **static shape** stage's weights, named the
  // way an author names them. They are resolved against the loaded mesh's channel names once the
  // scene exists, because a name is a property of the asset and not of the command line.
  Vector<std::string> morph_requests;
  // `--morph-animate [clip]`: play a clip's weight tracks through the **pose** stage. It is
  // separate from `--animate` because a clip may have weight tracks and no joint tracks (a facial
  // performance) and because a morphed mesh with no skin has no skeleton to animate — which is
  // also why it loads the file's clips itself when `--animate` is not given.
  bool morph_animate = false;
  std::string morph_clip;  // --morph-animate's optional value: a clip name or an index
  f32 anim_speed = 1.0f;
  bool anim_lod = true;       // let the camera decide each character's animation tier
  f32 anim_lod_scale = 1.0f;  // multiplies the capability's band boundaries
  // The reference renderer (docs/plan/04-renderer.md §4.8): spp > 0 takes the whole offscreen
  // path below instead of opening a window, because a converged picture is minutes of compute
  // with nothing to look at while it runs and because CI has no display.
  u32 reference = 0;
  u32 bounces = 3;
  u32 spp_batch = 8;
  bool finest = false;
  // The flythrough (docs/plan/09-testing-profiling.md §9.4, renderer.md "Scenes, camera paths and
  // flythroughs"). A camera path drives the camera in either frame path; `--offscreen` takes the
  // windowless one, and `--benchmark` implies it, because a composited window is a source of noise
  // a measurement does not need (E1 on Pascal) and because 11520x2160 does not fit most displays.
  std::string camera_path;
  std::string overlay;
  bool offscreen = false;
  std::string benchmark;  // the .jsonl the per-frame records and the summary go to
  u32 repeats = 3;
  u32 warmup = 240;
  f32 warmup_seconds = 2.0f;
  bool census = false;
  bool census_pixels = false;  // and the pixels each mesh covers, from an id capture per frame
  bool verify_occlusion = false;
  std::string marker_captures;
  // What an offscreen capture reads back beside the picture (`--capture-channels`): the id
  // buffer, depth, normals and the rest, in `renderer::write_capture`'s files next to each PNG.
  renderer::CaptureChannels capture_channels;
  bool capture_channels_set = false;  // `--capture-channels` was given
  // The picture is captured as its light, an EXR: `--capture` names an .exr, or the picture is
  // past 8 bits (an HDR or linear --present-format), whose marker captures are .exr too.
  bool capture_exr = false;
  bool require_quiet = false;
  u32 wait_quiet_s = 0;
  // A streamed world (world_view.h): `--world` asks for it on a scene file with no `world` block,
  // which has one of its own otherwise; the log and the handover pass are the measurements.
  bool world = false;
  // `--world-instances tiles|whole`: a streamed scene's own instances a tile at a time in their
  // distance forms, or in the prefix (renderer.md, "Authored instances per tile").
  bool world_instances = true;
  std::string world_log;
  std::string world_handover;
  // The participating medium (brief-volumetrics; systems/volumetrics): `--no-medium` leaves a
  // scene's `medium` block undrawn, `--medium-debug` draws one source alone.
  bool no_medium = false;
  std::string medium_debug;
  // The collision debug draw (P62): --collision-draw, and its radius in metres (0: the ring's).
  bool collision_draw = false;
  f32 collision_draw_radius = 0.0f;
  // The interactive camera (fly_camera.h). `--replay-input` implies `interactive`; `offscreen`
  // is resolved after parsing, because `--benchmark` means "offscreen" for a flythrough and a
  // replay and "measure the window" for a live session somebody is flying.
  bool interactive = false;
  // `--start <x,y,z> <yaw,pitch>`: where a live session's camera begins, in metres and degrees
  // (the camera paths' conventions: yaw about +y counter-clockwise from above, 0 looking along -z;
  // pitch up positive). Unset, it begins at the path's first frame or at the orbit.
  bool start_given = false;
  WorldPos start_position{};  // f64, and `world_cell_valid` (ADR-0053)
  f32 start_yaw_deg = 0.0f;
  f32 start_pitch_deg = 0.0f;
  // `--walk`: a live session starts walking (walk.h) — on the ground under its start camera — where
  // it would otherwise start flying; F switches either way.
  bool walk = false;
  std::string record_input;
  std::string replay_input;
  std::string inject_input;
  // `--listen <127.0.0.1:port>`: the protocol's listener for a camera from outside (camera_door.h,
  // roadmap T241), loopback only and off unless asked; `--roles`: the roles file its writes are
  // checked against.
  std::string listen;
  u16 listen_port = 0;
  std::string roles;
  // `--game`: a game module run from the session (game_runner.h); `--game-state`: its state file.
  std::string game;
  std::string game_state;
  // `--audio`, `--audio-out`: how a game's sound is heard (game_sound.h; roadmap S111).
  std::string audio = "auto";
  std::string audio_out;
  // `--player <rig.glb>`: the player's body, a load-time actor stood on the walker (player.h).
  std::string player;
  // `--on-end panel|quit` (brief P44): what a live window does when the module calls `end_run` —
  // stays on the result panel, or ends the session as a replay does. Empty: the panel for a
  // session somebody is at, and quit for an injected one (the tests depend on it).
  std::string on_end;
  std::string input_map;
  // `--dump-action-map <file>`: write the action map a session would fly with — `--input-map`'s,
  // or engine-view's own at its latest revision — and its hash, and exit (apps.md, "The game
  // contract"; roadmap P47). How a game repository pins the map it ships with, by the file.
  std::string dump_action_map;
  bool time_rate_given = false;  // --time-rate was on the command line
  std::string tunables_file;
  std::string tunable_overrides;
  bool procedural_given = false;  // --procedural or --grid: a replay then draws what it is told
  // `--sun-rate`: the sun's day in game seconds per real second (lighting.h, "The sun's day");
  // unset takes the `renderer.sun.rate` tunable. The day's clock is the host's: `view::SunDay`.
  // `--day-length <s>` says the same as the day's length in real seconds and is turned into it
  // (`renderer::sun_rate_of_day`) when the flags are read.
  std::optional<f64> sun_rate;
  // `--world-rate`: world seconds per real second (renderer/clocks.h), the clock every animation
  // and the dunes' time-lapse run on; unset, 1. A replay takes its recording's, a restored game
  // its state file's.
  std::optional<f64> world_rate;
  // `--time-rate` as given (game seconds of the dunes a world second): `settings.time_rate` is
  // made its product with the world's rate once the clocks are settled (`settle_world_rate`).
  f64 time_rate_base = 0.0;
  // `--sky-disc-scale`: the scene's `Sky.disc_scale` for looking (1 physical, up to 20).
  std::optional<f32> sky_disc_scale;
  // `--time-of-day`: a sky scene's hour to start at, on the day its epoch stands at (renderer.md,
  // "One world clock, and the day's length"); unset, the scene's own hour.
  std::optional<f64> time_of_day;
  // `--ground-time`: the game time a scene file's ground stands at, in place of its terrain's own
  // (renderer.md, "One request, two hosts"; `render.load`'s `ground_time_s`).
  std::optional<f64> ground_time_s;
  renderer::RenderSettings settings;
  // `--report <f>` and `--memory-report[-floor-mib <n>]` reach a global of main.cpp's (the report
  // main() writes at exit, the process's memory report) and not a field: run_view applies them once
  // the flags are read, whatever the parse ended with, so a report named before a refused flag is
  // still written, as it was when the chain set it in place.
  bool report_given = false;
  std::string report;
  bool memory_report = false;
  u32 memory_report_floor_mib = 0;  // 0: the report's own floor
};

// What a row takes after its name. `optional_value` takes the next argument unless it starts with
// `--` or is a row's alias (`--animate [clip]`, `--morph-animate [clip]`; `--animate -h` is help);
// the others take exactly that many, whatever the arguments look like.
enum class FlagTakes : u8 { nothing, value, optional_value, two_values, three_values };

// How a flag ended: `run` reads on; `help` and `version` stop the parse for main to print and exit
// 0; `usage` stops it with the refusal already printed (exit 2).
enum class FlagResult : u8 { run, help, version, usage };

// What a row's land function is handed: the flag as typed, its values (pointers into argv, `count`
// of them; fewer than it takes only for a row that lands when its value is missing), and the stream
// a refusal is printed to.
struct FlagArgs {
  std::string_view flag;
  const char* const* values = nullptr;
  u32 count = 0;
  std::FILE* err = nullptr;
};

using FlagLand = FlagResult (*)(Options& options, const FlagArgs& in);

// One row. `help` is the flag's block of the usage's descriptions, starting "  <name>" and ending
// in a newline, or empty where another row's block or the synopsis alone says it (`--normal-seams`
// in `--uv-seams`'s, `--width` in the synopsis); the descriptions are the non-empty blocks in table
// order. `example` is a value list a test passes, space-separated, one per value taken. `alias` is
// a second spelling (`-h`). `land_when_missing`: the land function is called with the values it got
// when the last is missing, after the "needs a value" line (one row prints a line of its own too).
struct Flag {
  // A constructor rather than an aggregate's defaults: Clang's -Wmissing-field-initializers refuses
  // a braced row that leaves the last two out, and most rows have neither.
  constexpr Flag(std::string_view flag_name, FlagTakes flag_takes, FlagLand flag_land,
                 std::string_view flag_example, std::string_view flag_help,
                 std::string_view flag_alias = {}, bool lands_missing = false) noexcept
      : name(flag_name),
        takes(flag_takes),
        land(flag_land),
        example(flag_example),
        help(flag_help),
        alias(flag_alias),
        land_when_missing(lands_missing) {}

  std::string_view name;
  FlagTakes takes = FlagTakes::nothing;
  FlagLand land = nullptr;
  std::string_view example;
  std::string_view help;
  std::string_view alias;
  bool land_when_missing = false;
};

// The table, in the order of the usage's descriptions.
std::span<const Flag> flag_table() noexcept;
// The row named `name` (or aliased), or null.
const Flag* find_flag(std::string_view name) noexcept;
// How many values a row takes (the most, for `optional_value`).
u32 values_taken(FlagTakes takes) noexcept;

// Reads argv[1..argc) into `options`, row by row, refusing an unknown argument with its line and
// the usage. Stops at the first flag whose result is not `run`.
FlagResult parse_flags(int argc, const char* const* argv, Options& options, std::FILE* err);

// The usage text: the synopsis, every row's block in table order, and the exit codes. `put` is
// called with each piece in order.
using UsagePut = void (*)(std::string_view text, void* context);
void write_usage(UsagePut put, void* context);
void print_usage(std::FILE* out);
// The pieces around the descriptions, for the test that reads the descriptions alone.
std::string_view usage_synopsis() noexcept;
std::string_view usage_footer() noexcept;

}  // namespace engine::view
