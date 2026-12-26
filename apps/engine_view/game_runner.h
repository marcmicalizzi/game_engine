#pragma once

// **The game runner** behind `engine-view --game <module>` (docs/subsystems/apps.md, "--game:
// running a game module"; roadmap P41): a hot-reloadable game module (foundation/hotload, built by
// `engine_game_module()`) run from the walking session, ticked on every tick after the walker and
// before the frame, and allowed to say a few things back — HUD lines and meters, log lines, "the
// run is over", and "where is the nearest ruin".
//
// **Why the contract is the hotload ABI's and nothing new.** A game lives in another repository
// (ADR-0047) and is rebuilt while the session runs; anything it shares with the engine has to
// survive the engine changing under it and a module being swapped under the engine. The hotload
// ABI already solves both: a module reads host data through views resolved by name (a field the
// engine renames is a refusal naming the path, not a wrong read), keeps its state in one schema
// struct the host migrates across a rebuild, and calls the engine only through `HostApi`. So a
// tick is a `GameTick` (`game_tick.schema`) bound as a view and handed to the module's
// `game_tick` export (`TickFn`), and the services are five `HostApi` functions (ABI 2). Nothing
// gives a module the document, the renderer or a file: what it may change is its own state and
// what the HUD shows.
//
// **Determinism.** Everything in a `GameTick` is a function of the session's ticks: the camera and
// the walker are the session's, the actions are the tick's input state, and the sky's clock is
// advanced a tick at a time here (by the time-lapse keys at the ticks they were pressed on, as the
// window's own clock is per frame) rather than read from a frame. So a recorded `--game` session
// replays to the same module state, offscreen or in the window. `nearest_placement` answers from
// the placements the scene generates by position and seed, never from what has streamed in.
//
// **Where the state lives, and what a tick allocates.** The module's state is one object the host
// allocated when it loaded the module (`ModuleContext::state`), migrated on a reload; the tick
// view, the HUD's lines and meters and the action table are fixed arrays in this object. A tick
// writes the view, calls the module, and copies HUD text into those arrays: nothing is allocated
// on a tick, by the host or (the module ABI's rule) by the module.

#include "fly_camera.h"
#include "game_accumulation.h"
#include "game_props.h"

#include <core/base/types.h>
#include <core/json/json_value.h>
#include <core/math/world.h>
#include <foundation/hotload/module_abi.h>
#include <foundation/input/input.h>

#include <memory>
#include <string>
#include <string_view>

namespace engine::gfx {
enum class DisplayWhite : u8;  // domain/gfx/display.h
}  // namespace engine::gfx

namespace engine::renderer {
class SceneRenderer;
struct ResolvedSettings;
struct SceneData;
}  // namespace engine::renderer

namespace engine::view {

class Walker;

// The game actions a module may declare (map revision 5, fly_camera.h): the only names
// `HostApi::game_action` accepts.
inline constexpr const char* k_game_actions[] = {"interact", "use",    "game_1",
                                                 "game_2",   "game_3", "game_4"};
inline constexpr u32 k_game_action_count = 6;

// The HUD a module asked for: up to `k_lines` text lines and `k_meters` meters said on its last
// tick (`hud_text`, `hud_meter`: the top-left stack, said again every tick), and up to
// `k_elements` **structured elements** (`hud_element`, ABI 4: anchored, styled, retained until
// removed). Each is a fixed buffer, so collecting it allocates nothing. The lines and meters are
// elements too, of the host's reserved ids (`hotload::k_hud_line_id + n`, `k_hud_meter_id + m`),
// and are laid out as the one panel they always were, so a module that calls only them draws the
// picture it drew (apps.md, "The HUD, provisional").
struct GameHud {
  static constexpr u32 k_lines = 16;
  static constexpr u32 k_line_chars = 96;
  static constexpr u32 k_meters = 8;
  static constexpr u32 k_name_chars = 32;
  static constexpr u32 k_elements = 64;
  static constexpr u32 k_element_chars = 128;
  struct Line {
    bool set = false;
    char text[k_line_chars] = {};
  };
  struct Meter {
    char name[k_name_chars] = {};
    f64 value = 0.0;
    f64 max = 0.0;
  };
  // **The images and fonts a module named** (ABI 6, `hud_image`, `hud_font`): each path as the
  // module said it, where the host found it (beside the scene, then beside the module), and what
  // it is. Fixed tables kept for the session — a path is looked up and validated once, the first
  // time it is named, a path that was not there is remembered as not there, and a new run keeps
  // them — so naming one again every tick costs a comparison of strings and allocates nothing.
  static constexpr u32 k_images = 16;
  static constexpr u32 k_fonts = 8;
  static constexpr u32 k_path_chars = 256;
  struct File {
    char path[k_path_chars] = {};      // as the module said it
    char resolved[k_path_chars] = {};  // native, where it was found; empty when it was not
    hotload::Result status = hotload::Result::Ok;  // what naming it answers: Ok, NotFound, ...
    u32 width = 0;                                 // an image's own pixels
    u32 height = 0;
    f32 size_px = 0.0f;  // a font's first size, 1080p pixels
  };
  File images[k_images];
  u32 image_count = 0;
  File fonts[k_fonts];
  u32 font_count = 0;

  enum class Kind : u8 { Text = 0, Image = 1 };
  // A `hotload::HudElement` or `hotload::HudImage` as the host keeps it: the text copied, the
  // rest by value; an image names its file by its index in `images`.
  struct Element {
    Kind kind = Kind::Text;
    u32 id = 0;
    hotload::HudAnchor anchor = hotload::HudAnchor::Centre;
    hotload::HudAlign align = hotload::HudAlign::Centre;
    f32 offset_px[2] = {0.0f, 0.0f};
    f32 size_px = 18.0f;
    f32 outline_px = 0.0f;
    u8 color[4] = {255, 255, 255, 255};
    u8 outline_color[4] = {0, 0, 0, 255};
    hotload::HudPanel panel = hotload::HudPanel::None;
    u8 panel_color[4] = {0, 0, 0, 115};
    f32 panel_padding_px = 6.0f;
    bool visible = true;
    u64 tick = 0;  // the tick that last said it
    char text[k_element_chars] = {};
    // ABI 6's styled text: a font handle (0 the HUD's own), the spacing, the drop shadow.
    u32 font = 0;
    f32 letter_spacing_px = 0.0f;
    f32 shadow_offset_px[2] = {0.0f, 0.0f};
    u8 shadow_color[4] = {0, 0, 0, 160};
    // An image (`Kind::Image`): its file, its drawn size, its nine-slice borders and its tint.
    u32 image = 0;
    f32 image_size_px[2] = {0.0f, 0.0f};
    f32 slice_px[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    u8 tint[4] = {255, 255, 255, 255};
  };
  Line lines[k_lines];
  Meter meters[k_meters];
  u32 meter_count = 0;
  Element elements[k_elements];  // in the order they were first placed, which is drawing order
  u32 element_count = 0;
  u64 tick = 0;  // the tick that said the lines and meters

  // The lines and meters, at the start of every tick; the elements stay.
  void clear() noexcept;
  // Everything, the elements too (a new run).
  void clear_all() noexcept;
  // Whether there is nothing to draw: no line, no meter and no visible element.
  bool empty() const noexcept;
  // Whether the top-left stack — the lines and meters — is empty.
  bool stack_empty() const noexcept;
  // Places or replaces an element by its id (the runner has judged it), or removes one.
  hotload::Result set_element(const hotload::HudElement& element, u64 tick) noexcept;
  // Places or replaces an image element by its id; `image` an index into `images` already judged.
  hotload::Result set_image(const hotload::HudImage& element, u32 image, u64 tick) noexcept;
  hotload::Result remove_element(u32 id) noexcept;
  const Element* find_element(u32 id) const noexcept;
  JsonValue to_json() const;
};

// The element's anchor and alignment by name, as the report writes them ("top_left", "centre").
const char* hud_anchor_name(hotload::HudAnchor anchor) noexcept;
const char* hud_align_name(hotload::HudAlign align) noexcept;

// One tick, as the runner reads it from the session (or a test makes it).
struct GameTickInput {
  u64 tick = 0;
  WorldPos eye{};
  WorldPos feet{};
  f32 heading = 0.0f;
  f32 pitch = 0.0f;
  bool walking = false;
  bool on_ground = false;
  bool sprinting = false;
  f64 moved_m = 0.0;
  const input::InputState* input = nullptr;  // null: no action is pressed
  // Rate key presses so far, running counts (fly_camera.h `ViewControl`): the game's clocks step
  // the rates as the window's do — `[`/`]` the day's length (`sun_slower`, `sun_faster`), `,`/`.`
  // the world's rate (the `dunes_slower`/`dunes_faster` controls, whose names the map keeps).
  u32 sun_slower = 0;
  u32 sun_faster = 0;
  u32 world_slower = 0;
  u32 world_faster = 0;
};

// Where the nearest placement of a kind is: answered by whoever has the streamed world
// (world_view.h); false when there is none within `radius` of `from`, or no world.
using PlacementQuery = bool (*)(void* user, std::string_view kind, const WorldPos& from, f64 radius,
                                WorldPos& out, f64& distance);
// The query's cost so far, for the summary: tiles generated from the scene for queries, and their
// wall time (world_view.h `query_stats`).
using PlacementStats = void (*)(void* user, u64& generated_tiles, f64& generate_ms);
// **The cap on a query's radius** (apps.md "The game contract"; roadmap P44): a query past it is
// `InvalidArgument` — a `Result` a module already handles — because the answer is a function of the
// scene (world.md "The consumers"): every tile the search reaches that the cache does not hold is
// generated, which at this cap over 32 m tiles is up to 33² tiles cold when nothing of the kind
// is near. The fixture looks 400 m for its HUD line.
inline constexpr f64 k_max_placement_query_m = 512.0;

// **The sound a module plays** (roadmap S111; apps.md "Sound a module plays"): whoever hosts audio
// for the session (main.cpp's `world_sound::SoundStage`, in a build with the capability) answers
// the three calls, and is ticked once a session tick after the module with the camera as the
// listener. Unset (a build without the capability), the three calls answer `Unsupported`. The
// stage counts the handles itself, so what a module hears does not depend on whether anything is
// heard (ADR-0079 decision 5).
struct GameSound {
  void* user = nullptr;
  hotload::Result (*clip)(void* user, std::string_view name, u32& out) = nullptr;
  hotload::Result (*play)(void* user, u32 clip, const f64* position, f32 gain, u32& out) = nullptr;
  hotload::Result (*stop)(void* user, u32 voice) = nullptr;
  void (*tick)(void* user, const WorldPos& eye, f32 heading, f32 pitch) = nullptr;
  // **The world's sound** (S112): the frame's wind as every reader has it — the session's live
  // state, the sky's clock and the world's (S118: the gust's) — handed before `tick`; the loaded
  // scene's crowns once the session is attached (`attach_sound`), and a streamed world's placements
  // when there is one (an opaque `world::PlacementTiles*`, `attach_sound_tiles`).
  void (*wind)(void* user, const gfx::WindLive& live, f64 sky_time_s, f64 world_time_s) = nullptr;
  void (*scene)(void* user, const renderer::SceneData& scene) = nullptr;
  void (*tiles)(void* user, void* placements) = nullptr;
  JsonValue (*summary)(const void* user) = nullptr;          // the game block's `sound`
  bool (*finish)(void* user, std::string* error) = nullptr;  // at `GameRunner::finish`
  // The session's walker (S114), handed before `wind` every tick, for the ears' shelter: null when
  // the session flies (`FlySession::walking`; the session's walker stays attached while it flies).
  void (*walker)(void* user, const Walker* walker) = nullptr;
};

class GameRunner {
 public:
  GameRunner();
  ~GameRunner();
  GameRunner(const GameRunner&) = delete;
  GameRunner& operator=(const GameRunner&) = delete;

  struct Config {
    std::string module;      // the library the host loads and watches
    std::string state_file;  // --game-state: restored at start when present, saved at finish
    // Where the per-load copies go; empty: beside the module ("<module>.hotload").
    std::string shadow_directory;
    // **A replay of a `--game` recording restores from its header**, never from `state_file`
    // (which the live session overwrote at its end): `restore_from_header` set, and `restore` the
    // header's `game.restored` object or null for a recording that started fresh. Unset, the state
    // file restores when it exists.
    bool restore_from_header = false;
    const JsonValue* restore = nullptr;
    // **The game's content directory** (ABI 6's images and fonts): a path a module names is looked
    // up beside this scene file, then beside the module. Empty: beside the module only.
    std::string scene;
    // Who runs, as the frame accumulation asks it (ABI 15, game_accumulation.h). Left alone: a host
    // whose pictures stay as they were loaded, which refuses a game's request with that reason.
    AccumulationRun accumulation;
  };

  // **The session as the state file keeps it** (version 2 of `engine.game.state`, 2026-10-18,
  // roadmap P47): where the walker stood and looked, whether it walked, its speed scales, and the
  // clock — the sky's time and rate, the ground's time and the time-lapse's rate. A file of
  // version 1 has none, and a session from it starts where its flags say, as before.
  struct SavedSession {
    WorldPos eye{};  // the camera, world metres (the eye: a walker is dropped from it to its feet)
    f32 yaw = 0.0f;
    f32 pitch = 0.0f;
    bool walking = false;
    f32 speed_scale = 1.0f;
    f32 sprint_scale = 1.0f;
    f64 sun_time_s = 0.0;      // the sky's offset from the epoch: `--time-of-day`'s plus the day's
    f64 sun_rate = 0.0;        // game seconds of the day a real second, as the keys had left it
    f64 ground_time_s = 0.0;   // the scene's epoch the sky's hour stood on
    f64 surface_time_s = 0.0;  // the moving ground's time the last frame drew (the time-lapse's)
    bool has_surface_time = false;
    f64 time_rate = 0.0;  // the time-lapse's rate (`--time-rate`), game seconds a world second
    // Session version 2 (2026-10-20, R88): the sky's hour, absolute (version 1's is its epoch plus
    // its offset), the world clock and the world's rate. The file writes `day_length_s` beside the
    // sun rate for a reader; the rate is what is restored, to its bits.
    f64 sky_time_s = 0.0;
    f64 world_time_s = 0.0;
    f64 world_rate = 1.0;
  };
  static constexpr u32 k_state_version = 2;
  static constexpr u32 k_session_version = 2;
  // The restored session, or null (no file, a version 1 file, a replay of a fresh recording).
  const SavedSession* restored_session() const noexcept;
  // The object the runner restored from (the file's, or the header's), for a live recording's
  // header (`SessionHeader::game_restored`); null when it restored nothing.
  const JsonValue& restored_json() const noexcept;
  // The restored pose onto a live session's header: its start and whether it starts walking. A
  // replay's header is the recording's and is never changed.
  static void apply_pose(const SavedSession& saved, SessionHeader& header) noexcept;
  // What the runner cannot see from a tick and the state file keeps: the ground's surface time as
  // the frame drew it (once a frame), and the time-lapse's rate (once).
  void note_surface_time(f64 surface_time_s) noexcept;
  void set_time_rate(f64 time_rate) noexcept;

  // **The graphics a module reads and asks for** (ABI 4's `graphics_state`, `request_graphics`;
  // apps.md "The game contract"): the session's resolved settings and the reasons they are not
  // what was asked, set by whoever made the device, and what that device could draw instead —
  // traced shadows and the ray path, HDR output — which a request is judged against. Until it is
  // set (in `on_load`, before any device) `graphics_state` answers `Unsupported`.
  void set_graphics(const hotload::GraphicsState& state, bool ray_tracing_available,
                    bool hdr_available) noexcept;
  // The requests recorded, for the summary; none is applied to a running session (the next safe
  // point is a restart of the session, and engine-view does not restart one yet). A request naming
  // only a white or the accumulation is applied and not counted here.
  u32 graphics_requests() const noexcept;
  // **The scene's white as the game has it** (ABI 14, R400; apps.md, "The scene's white, moved by a
  // game"): what the next frame is to be balanced to. The scene's own until a request moves it, and
  // again after a new run. False, and nothing written, where no request may move it
  // (`GraphicsState::white_movable`).
  bool moved_white(gfx::DisplayWhite& white, f32& degree) const noexcept;
  // `moved_white` to `SceneRenderer::move_white`: the host says it before every frame it submits.
  void hand_white(renderer::SceneRenderer& renderer) const noexcept;
  // Both settings a game moves without a restart, before every frame the host submits: the white,
  // and the accumulation (ABI 15, `GameAccumulation::hand`), whose answer the state then says.
  void hand_graphics(renderer::SceneRenderer& renderer);
  // What the game was told of the accumulation at the session's start, for a live recording's
  // header (`SessionHeader::game_accumulation`).
  JsonValue accumulation_recording() const;
  // The white's three fields of a `GraphicsState`, from what the session resolved: a request may
  // move only a white the scene named and the run did not (renderer.md, "White balance").
  static void say_white(const renderer::ResolvedSettings& resolved,
                        hotload::GraphicsState& state) noexcept;
  // The display encoding the frames are drawn for ("sdr", "hdr10", "scrgb", "linear"), known once
  // there is a renderer: an HDR one makes an HDR request answerable.
  void set_graphics_display(std::string_view name, bool hdr) noexcept;
  // Observational start-to-start timing; never advances simulation or persisted state.
  void note_render_frame(f64 interval_ms) noexcept;
  // The wall time the module's ticks have taken on the frame's thread so far, nanoseconds: what a
  // frame record's `world.game_ms` is the difference of across the frame's ticks (W82).
  i64 tick_ns() const noexcept;
  void set_graphics_size(u32 width, u32 height) noexcept;
  // Loads the module through `hotload::ModuleHost` (refusals in the host's own words), resolves
  // its `game_tick`, and restores the state file when there is one. `map` is the session's, which
  // the declared actions are looked up in; an action the map lacks (a log recorded before revision
  // 5) is accepted and never pressed. False with `error`.
  bool start(const Config& config, const input::ActionMap& map, u32 tick_hz, std::string* error);
  bool started() const noexcept;
  // The clocks at the session's start (renderer/clocks.h): the sky's `--time-of-day` offset from
  // the epoch, the day's rate in game seconds a real second, the scene's epoch, and the world's
  // rate. A restored session's clocks replace them.
  // `clock_start_s`: the sky clock's seconds into its day at game time 0 (renderer's
  // `scene_clock_start_s`), which a GameTick's `day_fraction` counts from.
  void set_clock(f64 sun_offset_s, f64 sun_rate, f64 epoch_s, f64 world_rate = 1.0,
                 f64 clock_start_s = 0.0) noexcept;
  // **The clocks as the frame draws them** (renderer.md "One world clock, and the day's length";
  // roadmap P44, R88): a `--game` session's frames take `FrameDesc::sky_time_s` (`sun_time_s`:
  // the offset plus the day's game seconds so far) and `FrameDesc::world_time_s` from here, each
  // stepped a tick at a time by the ticks that ran at the rate the keys had set by each — in the
  // window, in an offscreen replay and in a `--capture` alike, so a replay of a recording in which
  // `]` or `.` was pressed draws the sky and the world where the live session drew them. The clocks
  // run on after `end_run`: the result panel's sky keeps turning while the module is not ticked.
  f64 sun_time_s() const noexcept;
  f64 day_s() const noexcept;         // the day's game seconds so far
  f64 sun_rate() const noexcept;      // the rate now
  u32 rate_changes() const noexcept;  // ladder steps taken
  f64 world_time_s() const noexcept;  // the world clock
  f64 world_rate() const noexcept;    // the world's rate now, at the start, and its changes
  f64 world_start_rate() const noexcept;
  u32 world_rate_changes() const noexcept;
  void set_placements(PlacementQuery query, void* user, PlacementStats stats = nullptr) noexcept;
  // **The props the module places** (game_props.h): declare the scene's before `start`, since the
  // module's `on_load` names them, and `attach` the loaded scene after it. The host hands the live
  // props to the renderer's tail (main.cpp) and this holds the table.
  GameProps& props() noexcept;
  const GameProps& props() const noexcept;
  // **The actors the module moves** (game_props.h, ABI 5; apps.md "Actors"): the scene file's
  // named animated instances, declared before `start` since the module's `on_load` may find them,
  // and the animated world's table (`ActorHost`, animation.h `GameActors`) set once the scene has
  // loaded; until then a found actor's commands answer `Unsupported`. The restored state's
  // `actors` (the state file's, or a replay's header's) is the host's to apply when it binds; null
  // when nothing restored any.
  void declare_actors(const Vector<DeclaredActor>& actors);
  const Vector<DeclaredActor>& declared_actors() const noexcept;
  void set_actors(ActorHost* actors) noexcept;
  const JsonValue* restored_actors() const noexcept;
  // **The ground a module asks** (`ground_height`): the walker's own (walk.h
  // `Walker::ground_height`), set by whoever attaches the runner to a session. Without one the
  // module hears `Unsupported`.
  using GroundQuery = bool (*)(void* user, f64 x, f64 z, f64& out_height);
  void set_ground(GroundQuery query, void* user) noexcept;
  // **What a module can ask the world** (ABI 10; apps.md, "What a module can ask the world";
  // roadmap A43): the casts and the supports are the walker's collision (walk.h, `Walker::cast`,
  // `Walker::supports`), set by whoever attaches the runner to a session; the water at a point is
  // whoever holds the scene's water (main.cpp's, the water capability's `WaterQuery`). Without
  // either the module hears `Unsupported`. Asking changes nothing a replay walks.
  void set_walker(const Walker* walker) noexcept;
  using WaterQueryFn = bool (*)(const void* user, f64 x, f64 z, hotload::WaterSample& out) noexcept;
  void set_water(WaterQueryFn query, const void* user) noexcept;
  // The session's sound (`GameSound`): set before `start`, since `on_load` names its clips.
  void set_sound(const GameSound& sound) noexcept;
  // The world the sound hears (S112): the loaded scene, and a streamed world's placements (an
  // opaque `world::PlacementTiles*`). Nothing without a sound that takes them.
  void attach_sound(const renderer::SceneData& scene) noexcept;
  void attach_sound_tiles(void* placements) noexcept;
  // The wall time the session's sound has taken on the frame's thread so far, nanoseconds: its
  // world described and its stage ticked (`FrameWorld::sound_ms`), apart from the module's.
  i64 sound_ns() const noexcept;
  // The loaded module's name and build (the host's generation), for a recording's header.
  const std::string& module_name() const noexcept;
  u32 build() const noexcept;
  // **The session the walker's services act on** (`walker_set`, `walker_teleport`;
  // fly_camera.h, "A game's requests at a tick"): set by whoever attaches the runner to a session.
  // Without one the two answer `Unsupported`.
  void set_session(FlySession* session) noexcept;

  // **The session's tick observer** (`FlySession::set_tick_observer`): one `tick` a session tick.
  static void observe(void* user, const FlySession& session, const input::InputState& input);
  void tick(const GameTickInput& in);

  // ---- ABI 7: the load and the hand-over (apps.md, "The loading presentation") ------------------
  // Whether the module exports `game_loading`; if so the host's own loading screen steps aside.
  bool has_loading() const noexcept;
  // **A module's door service** (ABI 13 `game_door`; S91; apps.md, "Doors a module answers for"):
  // walk.h's `DoorAskFn`, `context` a `GameRunner`. The walker's interact asks door `door` to go
  // `open`; a module that exports `game_door` answers (0 refuses: a locked door), and one that
  // does not, or none, lets it go.
  static bool walk_door_ask(void* context, const WalkDoor& door, bool open);
  // Calls `game_loading` with `progress` (nothing when the module has none). The module says its
  // HUD from inside it; a failure there ends the session as a tick's would.
  void loading(const hotload::GameLoadProgress& progress);
  // The `GameMilestone` the module wants reached before its first `game_tick` and the player's
  // control (`game_ready_milestone`), or `PlayerControllable` — today's hand-over — without one.
  u32 ready_milestone() const noexcept;
  // **The hold**: until `release`, the session's ticks reach the module no further than here (its
  // clocks do not run and `game_tick` is not called), counted in `held_ticks`. With `until_tick`
  // non-zero the hold also ends by itself at that session tick: a replay releases where the live
  // session did (its header's `game.release_tick`), whatever its own milestones say.
  void hold(u64 until_tick) noexcept;
  void release() noexcept;
  bool held() const noexcept;
  // The session tick the first `game_tick` was called at (0 when none has been yet).
  u64 first_tick() const noexcept;

  // Between frames: stats the module's file and swaps a rebuild in with its state carried. 1 when
  // it did; a refused rebuild keeps the old build running and is said once on stderr and counted.
  u32 poll();

  // Whether the module ended the run (`end_run`) or failed (`fail` from an export, or a result
  // that is not a JSON object). A replay, an injected session and an offscreen run end after this
  // frame; a live window stays on the result panel (apps.md "--game", "Ending").
  bool ended() const noexcept;
  bool failed() const noexcept;
  const std::string& error() const noexcept;
  // `end_run`'s object (null until it is called), and the runs this session has started.
  const JsonValue& result() const noexcept;
  u32 runs() const noexcept;
  // **A new run** (the result panel's R; roadmap P44): after `end_run`, the module's state object
  // is put back at its descriptor's defaults through the host (`ModuleHost::reset_state`), the HUD
  // cleared, the run counted and the ended run's result kept in the summary's `results`. Nothing
  // else moves: the walker stands where it stands, the clock runs on, the module is not reloaded.
  // False when the run has not ended, or ended by a failure.
  bool new_run();
  const GameHud& hud() const noexcept;
  u64 ticks() const noexcept;
  // The module's state as its descriptor writes it.
  JsonValue state_json() const;

  // Saves the state file (when configured) and unloads the module. False with `error` when the
  // state could not be written.
  bool finish(std::string* error);
  // The summary's and the report's `game` block.
  JsonValue summary_json() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace engine::view
