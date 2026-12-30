#pragma once

// The boundary between the engine and a hot-reloadable game module (docs/subsystems/hotload.md).
//
// A game module is a shared library built by `engine_game_module()` (cmake/EngineGameModule.cmake)
// that links **no engine library**. This header is everything the two sides share, and it is
// written so that a module can include it with nothing but `core/base/types.h` beside it:
//
//   - the module exports one C function, `engine_hotload_describe`, which fills a `ModuleDesc`:
//     the ABI it was built against, its exported functions (name, signature, pointer) and the
//     schema type of its state;
//   - every call the module makes into the engine goes through the `HostApi` table of function
//     pointers it is handed — allocation, logging, the host's clock, and read-only views of schema
//     objects by descriptor — so the module never holds a second copy of the engine's log
//     categories, tunables or allocator registries;
//   - nothing crosses the boundary but C types, the host's own plain structs by value, and the
//     module's `schema::TypeInfo` by pointer (constant data plus the module's own construct and
//     destroy functions), which the host reads only while the module is loaded.
//
// Exceptions do not cross it either: the module is compiled like the engine (no exceptions on
// GCC and Clang, none used on MSVC), and every failure is a status code plus a line the module
// hands to `HostApi::fail`.

#include <core/base/types.h>

#include <cstddef>  // offsetof, for ENGINE_HOTLOAD_HAS

#if defined(_WIN32)
#define ENGINE_HOTLOAD_EXPORT __declspec(dllexport)
#else
#define ENGINE_HOTLOAD_EXPORT __attribute__((visibility("default")))
#endif

namespace engine::schema {
struct TypeInfo;
}

namespace engine::hotload {

// Bumped whenever anything in this header changes shape or meaning. A module built against
// another number is refused before any of its code but `describe` runs.
//
// **2** (2026-10-16): `HostApi` gained the game runner's five services at its end (`game_action`,
// `hud_text`, `hud_meter`, `end_run`, `nearest_placement`; docs/subsystems/apps.md, "The game
// contract"). Nothing before them moved, but a module built against 1 would hand the host a
// `ModuleDesc` it reads the same and call a table it believes is shorter, so it is refused all the
// same: one number, one layout.
//
// **3** (2026-10-17): `HostApi` gained, at its end, the services through which a game acts on the
// world (roadmap P43; apps.md, "The game contract"): props (`prop_mesh`, `prop_place`, `prop_move`,
// `prop_remove`, `nearest_prop`), the walker (`walker_set`, `walker_teleport`) and sound
// (`sound_clip`, `sound_play`, `sound_stop`). Additive again — nothing before them moved — and
// refused again for a module built against 2, for the same reason.
//
// **4** (2026-10-18): `HostApi` gained, at its end, the HUD's structured elements (`hud_element`,
// `hud_remove`) and the graphics state a game may read and ask to change (`graphics_state`,
// `request_graphics`; roadmap P47). **From 4 on, the table is additive for the module as well as
// the host: a module built against 3 loads on a host of 4 and runs unchanged** (`k_abi_oldest`),
// because nothing before the new entries moved and a module built against 3 calls only what 3 had.
// A module learns what the host it runs on has from `HostApi::size` (`has_entry` below; the
// helpers answer `Unsupported` for an entry the table does not reach). A module built against a
// newer ABI than the host's is still refused: it would call past the end of the host's table.
//
// **5** (2026-10-19): `HostApi` gained, at its end, the **actors** — the skinned instances of the
// scene a game moves and plays clips on (`actor_find`, `actor_spawn`, `actor_place`, `actor_play`,
// `actor_stop`, `actor_speed`, `actor_state`; roadmap S88; apps.md, "Actors: the characters a game
// moves") — and the scene's ground (`ground_height`). Additive, as 4 was: a module built against 3
// or 4 loads and runs unchanged, and `ActorState` leads with its own `size` like ABI 4's structs.
//
// **6** (2026-10-19): `HostApi` gained, at its end, the HUD's **images** and the **game's fonts**
// (`hud_image`, `hud_font`; roadmap P49; apps.md, "The HUD, provisional"), and `HudElement` grew at
// its end for the first time — `font`, `letter_spacing_px` and a drop shadow. The host reads an
// element only as far as the module's `size` says and leaves the rest at the defaults, so a module
// built against 3, 4 or 5 loads and its elements draw exactly as they drew.
//
// **7** (2026-10-25): two **optional exports** a host calls when a module has them, of two new
// signatures (roadmap W79; apps.md, "The loading presentation"): `game_loading` (`LoadingFn`),
// handed a `GameLoadProgress` every loading frame — the host's own loading screen steps aside
// and the module draws its own through the HUD it has — and `game_ready_milestone`
// (`MilestoneFn`), the `GameMilestone` the module wants reached before its `game_tick` starts and
// the player has control. `HostApi` did not change: a module built against 3 to 6 exports neither
// and loads and runs exactly as it did.
//
// **8** (2026-10-31): `HostApi` gained, at its end, **an actor placed on a slope** and **the ground
// under a point with its normal** (`actor_place_aligned`, `ground_sample`; roadmap P51; apps.md,
// "Actors: the characters a game moves"), and `ActorState` grew at its end by the orientation the
// actor holds (`up`, `tilt_rad`, `tilt_clamped`). Additive in the way 4 to 6 were, and for the one
// struct that grows the way 6's `HudElement` did: **the host copies an `ActorState` out only as
// far as the module's `size` reaches** (ABI 5 to 7 modules pass `k_actor_state_v5_size`), so a
// module built against 3 to 7 loads on a host of 8 and runs unchanged, `actor_place` still
// standing the actor level.
//
// **9** (2026-11-01): `HostApi` gained, at its end, **an actor's shape** — its static morph
// weights, its uniform scale and its channels' count and names (`actor_morph`, `actor_scale`,
// `actor_morph_info`; roadmap P52, the creator; apps.md, "Actors: the characters a game moves") —
// and `ActorState` grew at its end again, by the `scale` and the `morph_count` the actor holds,
// read as ABI 8's fields are: the host copies out only as far as the module's `size` (an ABI 8
// module passes `k_actor_state_v8_size`). Additive as 4 to 8 were: a module built against 3 to 8
// loads on a host of 9 and runs unchanged, and an actor nobody shapes is drawn exactly as it was.
//
// **10** (2026-11-14): `HostApi` gained, at its end, **what a module can ask the world** (roadmap
// A43; apps.md, "What a module can ask the world"): a ray and a sphere cast against what stops a
// walker (`cast_ray`, `cast_sphere`, a `CastHit`), the water at a point (`water_at`, a
// `WaterSample`) and the places a small animal can stand near a point (`supports_near`, a
// `SupportQuery` of `Support`s). Additive as 4 to 9 were: a module built against 3 to 9 loads on a
// host of 10 and runs unchanged, and each new struct is led by its size like ABI 4's.
//
// **11** (2026-11-14): `HostApi` gained, at its end, **an actor's animation detail and its clips**
// (`actor_lod_bias`, `actor_clip_info`, `actor_seek`; roadmap A44; apps.md, "Actors: the characters
// a game moves"; animation.md, "The LOD policy: what the eye can see"): a factor on the tier rule
// for an actor conspicuous beyond its limbs' travel or not worth its pixels, the clips its skeleton
// has with their durations, and a playhead put where a phase-matched fade needs it. Additive as 4
// to 10 were: a module built against 3 to 10 loads on a host of 11 and runs unchanged, and an
// actor nobody biases is tiered by the rule alone.
//
// **12** (2026-11-15): `Support` grew at its end, by the limb's axis at the point and the piece's
// name in the world (`along`, `placement`; roadmap A45; apps.md, "Supports"), and its `reserved`
// word became `flags`, saying which of the two the host filled. `HostApi` did not change. The host
// writes each record only as far as the module's `support_size` reaches, as ABI 8's `ActorState`
// is copied, so a module built against 3 to 11 loads on a host of 12 and runs unchanged.
//
// **Still 12, but not every module built against 3 to 12 loads** (2026-11-18): D27 and then D28
// grew `schema::TypeInfo` (D28: 112 to 144 bytes, a rename's former names), which is the schema
// runtime's and not this table's, so the number did not move. A module with state hands the host
// the `TypeInfo` size it was built against, and the host refuses any other with `AbiMismatch`: a
// stateful module built against an SDK from before the growth is refused and is rebuilt against
// this build's SDK; a module with no state is not asked, and loads as above (hotload.md).
//
// **13** (2026-11-18): **doors** (roadmap S91; apps.md, "Doors a module answers for"). `HostApi`
// gained, at its end, the doors the walker's collision holds — the nearest one to a point
// (`door_nearest`), one by its key (`door_state`) and a turn toward its other state at this tick
// (`door_toggle`), each answering in a `DoorState` led by its size — and modules one **optional
// export**, `game_door` (`DoorFn`), which the host calls when the walker's interact asks a door
// to open or to shut: nonzero lets it go, 0 refuses (a locked door). Additive as 4 to 12 were, as
// far as this table goes: a module built against 3 to 12 loads on a host of 13 and runs
// unchanged, and with no `game_door` every door the walker asks goes. The `TypeInfo` rule above
// still decides for a module with state (one built against 12 before the growth is refused by
// size); 13 is the first number given since that growth, so every module built against 13 carries
// the grown `TypeInfo`.
//
// 13, its second line (2026-11-20, before 13 shipped to anyone): **the wind** (roadmap W151;
// apps.md, "The wind a module reads and sets"). `HostApi` gained three more entries at its end:
// `wind_state` (the session's live wind now, in a `WindState` led by its size), `wind_set` (its
// mean and direction from this tick) and `wind_gust` (a forced gust held or let go). A module of
// the doors' 13 reads the first 448 bytes and asks for none of them.
//
// **14** (2026-12-22): **the scene's white** (roadmap R400; apps.md, "The scene's white, moved by a
// game"). `GraphicsState` and `GraphicsRequest` each grew at their end, by the white the picture is
// balanced to and its degree, and the state by whether a request may move it. `HostApi` did not
// change. The host writes a state only as far as the module's `size` reaches and reads a request
// only that far, the fields past it at their defaults, which ask for nothing; so a module built
// against 3 to 13 loads on a host of 14 and runs unchanged.
//
// **15** (2026-12-25): **the frame accumulation** (roadmap R496; apps.md, "The accumulation,
// switched by a game"). `GraphicsState` and `GraphicsRequest` each grew at their end again: the
// state by the accumulation's name, whether a request may move it and why it is off or fixed, the
// request by the name asked for. `HostApi` did not change. Copied as 14's are, so a module built
// against 3 to 14 loads on a host of 15, is told nothing of the accumulation and asks nothing of
// it.
inline constexpr u32 k_abi_version = 15;
// The oldest module ABI a host of this header loads (4, above, says why 3 and not 4).
inline constexpr u32 k_abi_oldest = 3;

// The one symbol the host looks up.
inline constexpr const char* k_entry_point = "engine_hotload_describe";

// ---- views: what a module reads, and how --------------------------------------------------------

// A host object the module may read: a slot and the version it had when the host bound it. A view
// whose object was unbound or rebound reads as an error, never as memory (the same rule as the
// Luau binding's views, docs/subsystems/scripting.md "Lifetime").
struct View {
  u32 slot = 0;
  u32 version = 0;
};

// A field path resolved once against a host type ("health", "attributes.strength"), by index into
// the host's table. Resolve in `on_load`, read by handle on every call.
struct FieldRef {
  u32 index = 0xFFFFFFFFu;
};

enum class ValueKind : u32 {
  Nil = 0,  // an empty optional
  Bool,
  Int,     // every signed integer, widened to i64
  UInt,    // every unsigned integer, widened to u64
  Float,   // f32 and f64, widened to f64
  String,  // borrowed: valid until the call that read it returns
  Enum,    // `i` is the value, `str` the enumerator's name (empty when it has none)
  Vector,  // vec2/vec3/vec4/quat in `v` (f32), worldpos/dvec3 in `d` (f64); `count` components
  Id128,   // `id`
  Array,   // an array or fixed array: `count` elements, read with HostApi::read_element
};

struct Value {
  ValueKind kind = ValueKind::Nil;
  u32 count = 0;
  union {
    bool b;
    i64 i;
    u64 u;
    f64 f;
    f32 v[4];
    f64 d[3];
    u64 id[2];
  };
  struct {
    const char* data;
    u64 length;
  } str = {nullptr, 0};

  Value() noexcept : d{0.0, 0.0, 0.0} {}
};

// What a HostApi function returns. Zero is success.
enum class Result : i32 {
  Ok = 0,
  NotFound = 1,     // a type, a field path or an enumerator name that does not exist
  StaleView = 2,    // the view's object was unbound or rebound
  WrongType = 3,    // a view of one type read with a field resolved against another
  Unsupported = 4,  // a field kind views do not read (json, bytes, maps)
  OutOfRange = 5,   // an element index past the end
  InvalidArgument = 6,
};

enum class LogLevel : u32 { Trace = 0, Debug = 1, Info = 2, Warn = 3, Error = 4 };

// ---- the HUD's structured elements (ABI 4; apps.md, "The HUD, provisional") --------------------

// Where an element stands: one of nine points of the picture's safe region (5 % in from each edge):
// its corners, the centres of its edges, and its centre.
enum class HudAnchor : u32 {
  TopLeft = 0,
  Top = 1,
  TopRight = 2,
  Left = 3,
  Centre = 4,
  Right = 5,
  BottomLeft = 6,
  Bottom = 7,
  BottomRight = 8,
};
// How the text's box sits on the anchor across: its left edge, its centre or its right edge there.
// Down, the anchor's row decides: a top anchor hangs the box from the point, a middle one centres
// it, a bottom one stands it on the point.
enum class HudAlign : u32 { Left = 0, Centre = 1, Right = 2 };
enum class HudPanel : u32 { None = 0, Solid = 1 };

// One element: a line of text the module places and the host keeps — **retained**, unlike
// `hud_text`'s lines: it stands from the tick that said it until the module says it again under
// the same id (which replaces it), hides it (`visible` 0), removes it (`hud_remove`), or a new run
// starts. **Every length is in pixels of a 1080-pixel-high picture at 100 %**: the host multiplies
// `size_px`, `offset_px`, `outline_px` and `panel_padding_px` by the HUD's scale (the picture's
// height over 1080, times the display's scale) and holds the font to a minimum, so a module never
// sees the window's size and an element is legible at any. Colours are RGBA, 8 bits a channel.
// `size` is the struct's size as the module built it, so the struct can grow the way `HostApi`
// does. The text is UTF-8, copied by the host (up to 127 bytes); nothing is kept past the call.
struct HudElement {
  u32 size = sizeof(HudElement);
  u32 id = 0;  // the module's own; ids from `k_hud_reserved` up are the host's
  HudAnchor anchor = HudAnchor::Centre;
  HudAlign align = HudAlign::Centre;
  f32 offset_px[2] = {0.0f, 0.0f};  // from the anchor: x right, y down
  f32 size_px = 18.0f;              // the font's size
  f32 outline_px = 0.0f;            // 0: no outline
  u8 color[4] = {255, 255, 255, 255};
  u8 outline_color[4] = {0, 0, 0, 255};
  HudPanel panel = HudPanel::None;
  u8 panel_color[4] = {0, 0, 0, 115};  // the legacy panel's 0.45 alpha
  f32 panel_padding_px = 6.0f;
  u32 visible = 1;
  const char* text = nullptr;
  u64 text_length = 0;
  // ---- ABI 6 (2026-10-19): read by the host only when `size` reaches them ----
  u32 font = 0;                            // 0: the HUD's own; else a handle `hud_font` returned
  f32 letter_spacing_px = 0.0f;            // added after each character; may be negative
  f32 shadow_offset_px[2] = {0.0f, 0.0f};  // a drop shadow, x right, y down; 0, 0: none
  u8 shadow_color[4] = {0, 0, 0, 160};
  u32 reserved = 0;  // zero: the next field's place
};
// ABI 4's (and 5's) element: everything before `font`. The host takes any element from this size
// up, copies it into its own up to the module's `size` and leaves the rest at the defaults.
inline constexpr u32 k_hud_element_v4_size = 72;

// **An image on the HUD** (ABI 6): an element of the same id space as `HudElement` (an id names one
// or the other), on the same nine anchors with the same alignment and 1080p offsets, drawing a PNG
// or JPEG from the **game's content directory**: `path` is `/`-separated and relative, looked up
// beside the scene file and then beside the module (an absolute path or a `..` is
// `InvalidArgument`). It is drawn `size_px` big — both 0: the image's own pixels as 1080p pixels;
// one 0: that side from the other by the image's aspect — times `tint`, and with **nine-slice
// borders** `slice_px` (left, top, right, bottom, in the image's pixels, drawn at the HUD's scale)
// the corners keep their size and the edges and the middle stretch, so one small PNG is a panel of
// any size. All zero: the whole image stretched. Retained like an element; `hud_remove` removes it.
// Led by its `size`.
struct HudImage {
  u32 size = sizeof(HudImage);
  u32 id = 0;  // the module's own, below `k_hud_reserved`, shared with the text elements
  HudAnchor anchor = HudAnchor::Centre;
  HudAlign align = HudAlign::Centre;
  f32 offset_px[2] = {0.0f, 0.0f};             // from the anchor: x right, y down
  f32 size_px[2] = {0.0f, 0.0f};               // width, height
  f32 slice_px[4] = {0.0f, 0.0f, 0.0f, 0.0f};  // left, top, right, bottom
  u8 tint[4] = {255, 255, 255, 255};
  u32 visible = 1;
  const char* path = nullptr;  // UTF-8, copied by the host (up to 255 bytes)
  u64 path_length = 0;
};

// Element ids from here up are the host's: `hud_text`'s line n is `k_hud_line_id + n` and
// `hud_meter`'s slot m is `k_hud_meter_id + m`, the top-left stack, so a report lists every element
// one way. `hud_element` and `hud_remove` refuse them (`InvalidArgument`).
inline constexpr u32 k_hud_reserved = 0xFFFF0000u;
inline constexpr u32 k_hud_line_id = 0xFFFF0000u;
inline constexpr u32 k_hud_meter_id = 0xFFFF0100u;

// ---- graphics, as the host resolved them (ABI 4) -----------------------------------------------

// What the session draws with — not what was asked for: the host's resolved settings, by name, and
// the reasons a setting is not what the command line or a request asked (`auto` became `csm`
// because the device has no ray queries, ...). Names, not numbers, so the engine can add a raster
// path without changing the ABI. Filled into the caller's struct up to its `size`.
struct GraphicsState {
  u32 size = sizeof(GraphicsState);
  u32 width = 0;  // the picture, pixels
  u32 height = 0;
  u32 ray_tracing =
      0;        // 1: the frame builds acceleration structures (traced shadows, the ray path)
  u32 hdr = 0;  // 1: the display is an HDR encoding
  u32 reason_count = 0;
  char raster[24] = {};   // "hw", "vertex", "rt", "sw", "direct"
  char shadows[24] = {};  // "rt", "csm", "off"
  char present[24] = {};  // "fifo", "mailbox", "fifo-latest-ready", "offscreen", ...
  char display[24] = {};  // "sdr", "hdr10", "scrgb", "linear"
  char tier[24] = {};     // the device's verdict: "raster", "rt", "rt-cluster"
  char reasons[4][96] = {};
  // ---- ABI 14 (R400) ----
  // The white balance: the colour of the light a white card is taken to be lit by. Not HDR's paper
  // white, which is a brightness and no field here.
  char white[24] = {};      // "off", "sky", "d50", "d55", "d65", "a"
  f32 white_degree = 1.0f;  // how far it goes, [0, 1]
  u32 white_movable = 0;    // 1: a request moves it: the scene named a white, the run did not
  // ---- ABI 15 (R496) ----
  // The frame accumulation, as it is **set**: "off", "on", or "mean" where the run named the
  // tests' own. A request the host took reads back here from the same tick on, though the picture
  // follows some frames later.
  char accumulation[24] = {};
  u32 accumulation_movable = 0;  // 1: a request switches it
  // Words for an options screen. While it is set on and the picture is drawn without it: why ("no
  // memory" where the card had no room). Else, where a request would be refused: why. Else empty.
  // The first is the machine's and not the session's, as `tier` is: a replay need not repeat it,
  // so nothing a game simulates may read it.
  char accumulation_reason[96] = {};
};
// The bytes of a `GraphicsState` before ABI 14's fields: what a module built against 4 to 13 passes
// as its `size`, and the least the host takes; and before ABI 15's, what one built against 14 does.
inline constexpr u32 k_graphics_state_v4_size = 528;
inline constexpr u32 k_graphics_state_v14_size = 560;

// A change a module asks for. The host **records** it and applies it at its next safe point — a
// restart of the session, today; nothing is rebuilt under a running frame — and answers
// `Unsupported` for what it cannot change at all. An empty name, or a zero size, leaves that
// setting as it is. **The white and the accumulation need no restart**: the next frame drawn is
// balanced to the white, and the accumulation is switched at a frame's start once what it needs is
// made, so a request naming only these is applied and not recorded as pending.
struct GraphicsRequest {
  u32 size = sizeof(GraphicsRequest);
  u32 width = 0;
  u32 height = 0;
  u32 reserved = 0;
  char raster[24] = {};
  char shadows[24] = {};
  char present[24] = {};
  char display[24] = {};
  // ---- ABI 14 (R400) ----
  // One of `GraphicsState::white`'s names, "off" included, with its degree; the degree is read only
  // with a name. A module that wants the change to take time asks again each tick with another
  // degree: the host fades nothing by itself.
  char white[24] = {};
  f32 white_degree = 1.0f;
  // ---- ABI 15 (R496) ----
  // "off" or "on"; empty leaves it. Asking for what is set already does nothing, so a module may
  // ask each tick. After "no memory" the setting stays on: ask off and then on to try again.
  char accumulation[24] = {};
};
// The bytes of a `GraphicsRequest` before ABI 14's fields and before ABI 15's, as above.
inline constexpr u32 k_graphics_request_v4_size = 112;
inline constexpr u32 k_graphics_request_v14_size = 140;

// ---- actors, as the host keeps them (ABI 5; apps.md, "Actors: the characters a game moves") ----

// One actor as it stands after the last tick: where, which way, which clip and where in it, and
// the hash of the pose the last animation step left — the summary's `pose_hash` as a number, so a
// module and a test that reads the report compare the same thing. Filled into the caller's struct
// up to its `size`, as `GraphicsState` is.
struct ActorState {
  u32 size = sizeof(ActorState);
  u32 instance = 0;                   // the scene instance the actor is
  f64 position[3] = {0.0, 0.0, 0.0};  // world metres: where the instance's origin stands
  f32 yaw = 0.0f;                     // radians about +y, as `prop_place` turns a prop
  f32 playhead_s = 0.0f;              // seconds into `clip`
  f32 speed = 1.0f;                   // the playback rate (`actor_speed`)
  f32 weight = 1.0f;                  // 1 the clip, toward 0 a fade to the rest pose
  u32 looping = 0;
  u32 tier = 0;        // the animation LOD tier, 0 the finest
  u32 playing = 0;     // 0: stopped, the rest pose
  u32 fading = 0;      // a cross-fade, a fade in or a fade to rest in flight
  u64 pose_hash = 0;   // over the joint matrices of the last step
  char clip[64] = {};  // the library's name ("bar/bend"); empty when stopped
  // ---- ABI 8 (2026-10-31): the orientation the actor holds, read by a module only when it passes
  // a `size` that reaches it (the host copies up to the module's size) ----
  f32 up[3] = {0.0f, 1.0f,
               0.0f};    // where the instance's +y points in the world: unit, (0,1,0) level
  f32 tilt_rad = 0.0f;   // the angle from vertical `up` makes, after the clamp
  u32 tilt_clamped = 0;  // 1 when the last aligned placement was held to its maximum
  u32 reserved = 0;
  // ---- ABI 9 (2026-11-01): the actor's shape, read by a module only when its `size` reaches it --
  f32 scale = 1.0f;     // `actor_scale`'s factor on the scene's own scale; 1 as the scene placed it
  u32 morph_count = 0;  // the morph channels its mesh has: the most `actor_morph` takes
};
// ABI 5's `ActorState` (to the end of `clip`): what a module built against 5 to 7 passes as `size`.
inline constexpr u32 k_actor_state_v5_size = 136;
// ABI 8's (to the end of `reserved`): what a module built against 8 passes as `size`.
inline constexpr u32 k_actor_state_v8_size = 160;

// **An actor's morph channels** (ABI 9; apps.md, "Actors"), led by its size like the other structs:
// `index` goes in, the rest comes out. `count` is the channels the actor's mesh has (0: none, and
// `actor_morph` answers `Unsupported`); `name` is channel `index`'s as the asset named it (glTF
// `extras.targetNames`; the content build's `<mesh>.<k>` where the file named none), borrowed —
// NUL-terminated, valid while the session's scene is loaded — and empty for an `index` past
// `count`.
struct MorphInfo {
  u32 size = sizeof(MorphInfo);
  u32 index = 0;               // in: the channel whose name is asked
  u32 count = 0;               // out: the actor's channels
  u32 reserved = 0;            // zero: the next field's place
  const char* name = nullptr;  // out: borrowed
  u64 name_length = 0;         // out: bytes, the NUL not counted
};
// **One of an actor's clips** (ABI 11; apps.md, "Actors"), led by its size like the other structs:
// `index` goes in, the rest comes out. `count` is the clips the actor's skeleton has (0: none, and
// it stands at its bind pose); `name` is clip `index`'s library name ("bar/bend", what
// `actor_play` takes), borrowed — NUL-terminated, valid while the session's scene is loaded — and
// empty, with `duration_s` 0, for an `index` past `count`. The order is the library's and stable
// for the scene, so `index` as digits is also a name `actor_play` takes.
struct ClipInfo {
  u32 size = sizeof(ClipInfo);
  u32 index = 0;               // in: the clip whose name and duration are asked
  u32 count = 0;               // out: the actor's clips
  u32 reserved = 0;            // zero: the next field's place
  f32 duration_s = 0.0f;       // out: clip `index`'s length, seconds
  u32 reserved2 = 0;           // zero
  const char* name = nullptr;  // out: borrowed
  u64 name_length = 0;         // out: bytes, the NUL not counted
};

// `actor_lod_bias`'s range: a factor on the animation tier's rule (0 the coarsest tier always, 1
// the rule alone, 64 a bird a kilometre up keeping its wingbeat); systems/animation/visibility.h.
inline constexpr f32 k_actor_lod_bias_max = 64.0f;

// `actor_scale`'s range: a factor on the scene's scale, so a typo cannot make a 100 m body.
inline constexpr f32 k_actor_scale_min = 0.25f;
inline constexpr f32 k_actor_scale_max = 4.0f;
// `actor_morph`'s range for one weight: glTF's weights live in [0, 1] and a creator may push a
// channel past it, but not so far that the cull's padding (|weight| x the channel's reach) is a
// building.
inline constexpr f32 k_morph_weight_limit = 4.0f;

// **The ground under a point** (ABI 8; apps.md, "Actors"), led by its size like the other structs.
// `footprint_m` goes in, the rest comes out. The height is `ground_height`'s to the bit; the normal
// is the surface's slope over a footprint, not the drawn triangle's: central differences of the
// same height function a half footprint either side of the point in x and z, so an animal's stance
// (about a metre) reads the hill it stands on and not a pebble.
struct GroundSample {
  u32 size = sizeof(GroundSample);
  f32 footprint_m = 0.0f;              // in: the baseline of the differences, metres; 0 the default
  f64 height = 0.0;                    // out: world metres, as `ground_height` answers
  f32 normal[3] = {0.0f, 1.0f, 0.0f};  // out: the unit upward normal, y > 0
  u32 reserved = 0;
};
inline constexpr f32 k_ground_footprint_default_m = 1.0f;
inline constexpr f32 k_ground_footprint_max_m = 64.0f;
// `actor_place_aligned`'s `max_tilt_rad` of 0: 30 degrees from vertical, an animal's legs and not a
// plank. The largest a call may ask for is a right angle.
inline constexpr f32 k_default_max_tilt_rad = 0.5235987756f;
inline constexpr f32 k_max_tilt_rad_limit = 1.5707963268f;

// ---- ABI 10: what a module can ask the world (roadmap A43; apps.md, "What a module can ask the
// world") ----

// What a cast met, or what a support belongs to.
enum class WorldHit : u32 {
  None = 0,
  Ground = 1,     // the scene's ground (its collision heightfield)
  Placement = 2,  // a piece a streamed placement entry put on a tile (`entry` names the entry)
  Instance = 3,   // one of the scene's own instances (`instance` names it)
  Water = 4,      // a water surface (`CastHit`, with `k_cast_water` asked)
};
// An index a struct below has none of.
inline constexpr u32 k_no_world_index = 0xFFFFFFFFu;
// `CastHit::flags` (in): a water body's or a channel's surface stops the cast as well, where the
// water is (`water_at`'s level, met along the cast's path).
inline constexpr u32 k_cast_water = 1u;
// The longest cast and the largest sphere a module may ask for, metres: a query is bounded.
inline constexpr f32 k_cast_max_m = 256.0f;
inline constexpr f32 k_cast_radius_max_m = 4.0f;

// **A cast's answer** (`cast_ray`, `cast_sphere`), led by its size like the other structs: `flags`
// goes in, the rest comes out. A cast sees **what stops a walker** — the ground's heightfield and
// the placements' collision proxies, a tree by its wood alone (its trunk and the limbs its
// structural table keeps; never a leaf, a frond or a twig) — and only over the tiles the collision
// holds round the walker; `covered` says whether the whole cast lay over them, so a miss with
// `covered` 0 is not a clear path. For a sphere, `position` is where its centre stood when it
// touched and `distance` how far its centre travelled; `normal` points out of what was hit.
struct CastHit {
  u32 size = sizeof(CastHit);
  u32 flags = 0;                       // in: `k_cast_water`
  f64 position[3] = {0.0, 0.0, 0.0};   // out: world metres
  f32 normal[3] = {0.0f, 1.0f, 0.0f};  // out: unit, facing the cast
  f32 distance = 0.0f;                 // out: metres along the cast from its origin
  u32 what = 0;                        // out: a `WorldHit`
  u32 instance = k_no_world_index;     // out: the scene instance (`Instance`)
  u32 entry = k_no_world_index;        // out: the streamed placement entry (`Placement`)
  u32 mesh = k_no_world_index;         // out: the scene mesh, where the piece has one
  u32 index = k_no_world_index;        // out: the water body or channel (`Water`), scene order
  u32 covered = 0;                     // out: 1 when the whole cast lay over held tiles
};

// `WaterSample::source`.
inline constexpr u32 k_water_none = 0;
inline constexpr u32 k_water_body = 1;     // a water body (`engine.scene.WaterBody`)
inline constexpr u32 k_water_channel = 2;  // a channel of flowing water (`WaterChannel`)
// **The water at a point** (`water_at`), all out but `size`. `wet` 1 where the point's (x, z) is
// under water: `level` the surface's height there (world metres), `depth` the surface less the bed,
// and `velocity` the water's in the ground plane (x, z, m/s): a channel's flow there, zero for a
// still body. Where two waters hold the point the deeper answers. Dry: `wet` 0, the rest at its
// defaults, and `Ok` all the same — dry is an answer.
struct WaterSample {
  u32 size = sizeof(WaterSample);
  u32 wet = 0;
  f64 level = 0.0;
  f32 depth = 0.0f;
  f32 velocity[2] = {0.0f, 0.0f};
  u32 source = k_water_none;
  u32 index = k_no_world_index;  // the body or channel, in the scene's order
  u32 reserved = 0;
};

// `Support::kind`, in the order a piece's supports come from (apps.md, "Supports"): the perches its
// mesh declares, else the limbs and branches of its structural table (a generated tree's), else the
// top of its bounds.
inline constexpr u32 k_support_perch = 1;
inline constexpr u32 k_support_limb = 2;
inline constexpr u32 k_support_top = 3;
// **A place a small animal can stand or land** (`supports_near`): where (`position`, world metres,
// on the surface), which way is up there (`up`, unit), how large a foot it holds (`size_m`: a
// perch's declared size, a limb's diameter there, a top's smaller width across — ABI 12; half of
// it before — so every kind is a width a foot spans), what it belongs to
// (`what`, `instance` or `entry`, `mesh`) and, for a tree's limb, `part`: the part's id in the
// mesh's motion table (cluster file section 35), which is what the renderer's flora poser moves a
// frame at a time — so a later row can let a perch ride its branch in the wind. A perch's `part` is
// its index among the mesh's declared perches; a top's is `k_no_world_index`.
//
// **ABI 12 grew it at its end** (roadmap A45; apps.md, "Supports"): `along`, the limb's axis at the
// point (unit, from the limb's base toward its tip) so a bird can face along the branch or across
// it, zero for a perch and a top, which hold a foot any way round; and `placement`, the piece's
// name in the world — a scene instance's index, else a streamed placement's, the same whenever its
// tile comes in — so two trees of one streamed entry no longer answer with one name for the same
// part. What was `reserved` is `flags`: `k_support_has_along | k_support_has_placement` from a host
// of 12, 0 from an older one. **The host writes a record only as far as the module's
// `support_size`** (at least `k_support_v10_size`), so a module built against 10 or 11 reads what
// it always read.
inline constexpr u32 k_support_has_along = 1u;
inline constexpr u32 k_support_has_placement = 2u;
struct Support {
  f64 position[3] = {0.0, 0.0, 0.0};
  f32 up[3] = {0.0f, 1.0f, 0.0f};
  f32 size_m = 0.0f;
  f32 distance = 0.0f;  // from the point asked, metres
  u32 kind = 0;         // `k_support_*`
  u32 what = 0;         // a `WorldHit`: Placement or Instance
  u32 instance = k_no_world_index;
  u32 entry = k_no_world_index;
  u32 mesh = k_no_world_index;
  u32 part = k_no_world_index;
  u32 flags = 0;  // `k_support_has_*` (ABI 12; `reserved`, always 0, before)
  // ---- ABI 12 ----
  f32 along[3] = {0.0f, 0.0f, 0.0f};
  u32 reserved = 0;
  u64 placement = 0;
};
// The size of a `Support` as ABI 10 and 11 built it: what a module built against them passes as
// `support_size`, and the least a host accepts.
inline constexpr u32 k_support_v10_size = 72;
// **The question and its answer** (`supports_near`): the supports whose point (`position`, on the
// surface) lies within `radius_m` of the point asked — a distance in three dimensions, so a limb
// 10 m up is not near a point on the ground under it — nearest first, whose `size_m` (a width
// across, see `Support`) is at least `min_size_m`, written into `out` (`capacity` of them, each
// `support_size` bytes as the module built `Support`) up to `count`; `found` is how many there were
// in all; `covered` 1 when the disc's bounding square in (x, z) lay over held tiles.
struct SupportQuery {
  u32 size = sizeof(SupportQuery);
  f32 radius_m = 0.0f;                 // in: at most `k_support_radius_max_m`
  f32 min_size_m = 0.0f;               // in: smaller supports are left out
  u32 capacity = 0;                    // in
  u32 support_size = sizeof(Support);  // in
  u32 count = 0;                       // out
  Support* out = nullptr;              // in: `capacity` records
  u32 found = 0;                       // out
  u32 covered = 0;                     // out
};
inline constexpr f32 k_support_radius_max_m = 64.0f;

// **The startup's milestones** (ABI 7; apps.md, "--startup-trace"), in the order a load reaches
// them: what `game_ready_milestone` names and `GameLoadProgress::milestones` has a bit for.
enum class GameMilestone : u32 {
  Main = 0,
  Device = 1,
  SceneLoaded = 2,
  GpuScene = 3,
  FirstFrame = 4,
  PlayerControllable = 5,  // the default: control as soon as the walker has taken a tick
  GroundCollisionReady = 6,
  NearbyStable = 7,
};
inline constexpr u32 k_game_milestones = 8;

// **Where the load is** (ABI 7), handed to `game_loading` every loading frame: the host's own
// `LoadProgress` (core/profiling/startup_trace.h) in the ABI's terms. The strings are borrowed,
// NUL-terminated, and valid for the call. Led by its `size`, as the host built it; a module reads
// no field past it.
struct GameLoadProgress {
  u32 size = sizeof(GameLoadProgress);
  u32 stages_done = 0;
  u32 stages_expected = 0;
  u32 milestones = 0;       // bit i: `GameMilestone` i has been reached
  f32 fraction = 0.0f;      // [0, 1], never falls during one load
  u32 ready = 0;            // 1 once the milestone the module asked for is reached (the last call)
  u64 bytes_read = 0;       // the process's reads since the load began
  u64 items = 0;            // what the load's stages counted: meshes, tiles, instances stood
  u64 elapsed_ns = 0;       // since the load began
  const char* stage = "";   // the load's stage now ("load scene")
  const char* detail = "";  // what it is doing inside ("cluster read: tree.clusters"), or ""
};

// **A door** (ABI 13; apps.md, "Doors a module answers for"), as the walker's collision holds it:
// its key (a host's, or a building's declared leaf's — a function of where the leaf is placed, the
// same in every session over that scene), its hinge's foot (world metres), whether it is heading
// open, the angle it has reached and the one it opens to (millidegrees from shut, signed: the side
// it swings to), and `flags` (`k_door_declared`: a building declared it). Led by its size; the host
// writes it as far as the module's `size` reaches.
inline constexpr u32 k_door_declared = 1u << 0;
inline constexpr f32 k_door_radius_max_m = 64.0f;  // `door_nearest`'s farthest
struct DoorState {
  u32 size = sizeof(DoorState);
  u32 flags = 0;
  u64 key = 0;
  f64 hinge[3] = {0.0, 0.0, 0.0};
  u32 open = 0;  // 1: heading open
  i32 angle_mdeg = 0;
  i32 open_mdeg = 0;
  u32 reserved = 0;
};
// **What the walker's interact asks** (ABI 13; `game_door`): the door, and which way it is asked to
// go (`open` 1: open it, 0: shut it). Led by its size, as the host built it.
struct DoorRequest {
  u32 size = sizeof(DoorRequest);
  u32 open = 0;
  DoorState door{};
};

// **The session's wind** (ABI 13, its second line; W151; apps.md, "The wind a module reads and
// sets"): the mean wind 10 m up (m/s, the ten-minute mean the Beaufort scale is written in), where
// it blows to (degrees in the ground plane from +x towards +z), the forced gust's level in [0, 1]
// and the wind with it (`speed_m_s`: the mean times 1 + level (G - 1), G the scene's 3 s gust
// factor), and `flags`: `k_wind_live` while the live wind is in force (a key or a module moved
// it; without it the numbers are the scene's own wind the readers draw), `k_wind_gust_held` while a
// gust is held by the key or a module. Led by its size; the host writes it as far as the module's
// `size` reaches.
inline constexpr u32 k_wind_live = 1u << 0;
inline constexpr u32 k_wind_gust_held = 1u << 1;
inline constexpr f64 k_wind_set_max_m_s = 60.0;  // `wind_set`'s strongest mean
struct WindState {
  u32 size = sizeof(WindState);
  u32 flags = 0;
  f64 mean_m_s = 0.0;
  f64 to_deg = 0.0;
  f64 gust = 0.0;
  f64 speed_m_s = 0.0;
};

// The engine as a module sees it. Every function takes the table's `host` first. The table and
// everything it points at outlive every call into the module; the module may keep the pointer.
struct HostApi {
  u32 abi_version;
  u32 size;  // sizeof(HostApi) as the host built it
  void* host;

  // The engine heap, under the hotload tag. Never malloc in a module and free in the host, or the
  // reverse: on Windows a DLL may carry its own C runtime and its own heap.
  void* (*allocate)(void* host, u64 bytes, u64 align);
  void (*deallocate)(void* host, void* p, u64 bytes, u64 align);
  // A record in the `hotload` category with the module's name as a field. No fatal level: a module
  // does not get to stop the engine.
  void (*log)(void* host, LogLevel level, const char* message, u64 length);
  // The host's fixed-step clock, never the wall clock (what `engine.tick()` is to a Luau script).
  u64 (*tick)(void* host);
  f64 (*fixed_step)(void* host);

  // Resolves a dotted path through nested structs of a registered schema type. A failure is
  // remembered: when `on_load` returns, every path that did not resolve is listed in the
  // refusal, so a module with three misspelt names hears about all three at once.
  Result (*resolve)(void* host, const char* type, u64 type_length, const char* path,
                    u64 path_length, FieldRef* out);
  // An enumerator's value by name, for an enum-typed field; remembered like `resolve`.
  Result (*enum_value)(void* host, FieldRef field, const char* name, u64 length, i64* out);
  // Reads one field of a viewed object. On any failure `out` is Nil.
  Result (*read)(void* host, View view, FieldRef field, Value* out);
  // Element `index` of an array field (scalar elements only).
  Result (*read_element)(void* host, View view, FieldRef field, u64 index, Value* out);

  // The line a failing `describe` or `on_load` leaves for the host to report. Called from any
  // other export, it is that export's failure: a game runner ends its session with the line
  // (docs/subsystems/apps.md, "The game contract"), and a host that runs no game ignores it.
  void (*fail)(void* host, const char* message, u64 length);

  // ---- a game runner's services (ABI 2; docs/subsystems/apps.md, "The game contract") ----
  // engine-view's `--game` answers them; a host that runs no game answers `Unsupported` and
  // ignores the rest. Everything is by value or into the caller's memory: nothing the host
  // returns needs freeing, and nothing a module passes is kept past the call.

  // Declares a game action the module reads (`interact`, `use`, `game_1`..`game_4`): `out_bit` is
  // its bit in `GameTick`'s `actions_pressed`, `actions_held` and `actions_released`. In `on_load`
  // only; an unknown name is remembered like a field path that does not resolve, so the load is
  // refused naming it.
  Result (*game_action)(void* host, const char* name, u64 length, u32* out_bit);
  // This tick's HUD: text line `line` (0 at the top), and a horizontal meter `value` of `max`
  // under a name. The host clears both at the start of every tick, so a module says each tick
  // what the HUD shows; the last tick before a frame is what the frame draws.
  void (*hud_text)(void* host, u32 line, const char* text, u64 length);
  void (*hud_meter)(void* host, const char* name, u64 length, f64 value, f64 max);
  // Ends the run after this tick's frame, with `json` (an object, as text) as the run's result in
  // the summary and the report. Text that is not a JSON object ends the run with an error.
  void (*end_run)(void* host, const char* json, u64 length);
  // The nearest placement of a kind (a scatter's or the ruins', by name) within `radius` metres
  // of the walker's feet: its position (world, three f64) and its distance. `NotFound` when the
  // session streams no world, or nothing of that kind is that near.
  Result (*nearest_placement)(void* host, const char* kind, u64 length, f64 radius,
                              f64* out_position, f64* out_distance);

  // ---- a game acts on the world (ABI 3; apps.md, "The game contract"; roadmap P43) ----
  // The same style: `host` first, by value or into the caller's memory, nothing kept past the call.
  // A host that runs no game answers `Unsupported` to every one.

  // **Props**: instances of the meshes the scene file declared as `props` (`engine.scene.Prop`),
  // loaded with the scene and placed by nothing but the module. `prop_mesh`, in `on_load` only, is
  // the index of a declared prop by name: `NotFound` is remembered like a field path that does not
  // resolve, so the load is refused naming it; `Unsupported` — the session's scene declares no
  // props at all, as `nearest_placement` has no world — is not, so a module runs on any scene and
  // places nothing there. `prop_place` makes a new prop of that mesh at `position` (world metres,
  // three f64), turned `yaw` radians about +y, at uniform `scale`, and hands back its id:
  // `OutOfRange` when the table is full (1,024 props; `view::k_max_props`), `InvalidArgument` for a
  // non-finite number, a scale at or below zero or a position outside the world. `prop_move` and
  // `prop_remove` take the id, and `NotFound` is an id that is not placed (a removed prop's id
  // stays dead). `nearest_prop` is the nearest placed prop of a mesh (or of any, `k_any_prop`)
  // within `radius` metres of the walker's feet over the ground, like `nearest_placement`: its id,
  // its position and its distance. A prop is visual — the walker walks through it — and reaches the
  // picture on the frame after the tick that changed it.
  Result (*prop_mesh)(void* host, const char* name, u64 length, u32* out_mesh);
  Result (*prop_place)(void* host, u32 mesh, const f64* position, f32 yaw, f32 scale,
                       u32* out_prop);
  Result (*prop_move)(void* host, u32 prop, const f64* position, f32 yaw);
  Result (*prop_remove)(void* host, u32 prop);
  Result (*nearest_prop)(void* host, u32 mesh, f64 radius, u32* out_prop, f64* out_position,
                         f64* out_distance);
  // **The walker.** `walker_set` scales its walking and sprinting speeds — each clamped to [0, 4],
  // 1 the recording's own `WalkParams` to the bit — from the next tick on; `InvalidArgument` for a
  // non-finite number. `walker_teleport` puts the walker's feet at `position` on this tick,
  // standing on the ground under it, the camera with it at `heading` and `pitch` (radians, as
  // `GameTick` gives them; the pitch held to the session's limit); flying, the camera itself goes
  // there. `InvalidArgument` for a non-finite number or a position outside the world. Both are
  // module calls at a tick and so in the recording as what they are: a recorded `--game` session
  // replays to the same trajectory **with the same module**, and is refused without it. A module
  // reads the effect through `feet` and `moved_m` next tick; `GameTick` gains nothing.
  Result (*walker_set)(void* host, f32 speed_scale, f32 sprint_scale);
  Result (*walker_teleport)(void* host, const f64* position, f32 heading, f32 pitch);
  // **Sound**: clips the scene file's `sound` block declares (`engine.scene.Sound`'s `clips`),
  // decoded with the scene. `sound_clip`, in `on_load` only, is a declared clip's index by name,
  // remembered and refused like `prop_mesh` (`Unsupported`, not remembered, on a scene with none or
  // in a build without audio). `sound_play` plays it at `position` (world, three f64), or on the
  // listener with `k_sound_2d`, at `gain` (in [0, 16]), and hands back a voice: the host's count,
  // `Ok` whether or not anything sounded; `sound_stop` stops one, `Ok` for any voice issued. The
  // commands are output: nothing flows back into the module, so a replay is the same replay with
  // or without a device. Answered by engine-view since 2026-11-21 (roadmap S111; docs/subsystems/
  // apps.md "Sound a module plays") with no change of the ABI.
  Result (*sound_clip)(void* host, const char* name, u64 length, u32* out_clip);
  Result (*sound_play)(void* host, u32 clip, const f64* position, f32 gain, u32* out_voice);
  Result (*sound_stop)(void* host, u32 voice);

  // ---- ABI 4: the HUD's structured elements and the graphics state (roadmap P47) ----
  // A module built against 3 never reaches these; one built against 4 checks `size` (`has_entry`)
  // before it calls them on a host it does not know, which the helpers below do for it.

  // **A HUD element** (`HudElement` above), placed or replaced by its id, retained until removed.
  // `InvalidArgument` for a reserved id, an anchor, alignment or panel outside its enum, a
  // non-finite length, a size at or below zero, a negative outline or padding, a NUL inside the
  // text's length, or a struct smaller than ABI 4's; `OutOfRange` when the host's table is full
  // (64 elements). `hud_remove`: `NotFound` for an id that is not placed.
  Result (*hud_element)(void* host, const HudElement* element);
  Result (*hud_remove)(void* host, u32 id);
  // **The graphics the session resolved** (`GraphicsState`), read-only, into the caller's struct;
  // and a request the host records for its next safe point (`GraphicsRequest`).
  // `request_graphics` answers `Ok` for a request recorded, `Unsupported` for one asking what the
  // host cannot change (a raster path the device lacks, HDR on an SDR display, a white where
  // `white_movable` is 0, an accumulation where `accumulation_movable` is 0, a name it does not
  // know), and `InvalidArgument` for a malformed struct.
  // A request is taken whole or not at all.
  Result (*graphics_state)(void* host, GraphicsState* out);
  Result (*request_graphics)(void* host, const GraphicsRequest* request);

  // ---- ABI 5: actors and the ground (roadmap S88; apps.md, "Actors: the characters a game
  // moves") ----
  // An **actor** is a skinned instance the scene file names (`"name"` on an instance that animates:
  // an `animation` block, or any under `--animate`). Its handle is its scene instance's index —
  // stable for the scene file, and what a module keeps in its state. A command is applied **at the
  // tick the module made it**, before that tick's animation step, so a recorded session replays to
  // the same poses with the same module; the picture takes a move on the next frame, as it does a
  // prop's. A module built against 3 or 4 never reaches these, and the helpers below answer
  // `Unsupported` on a host whose table ends before them.

  // The actor named `name`, in `on_load` or at any tick. `NotFound` — the scene has actors and not
  // this one — is remembered in `on_load` like a field path that does not resolve, so the load is
  // refused naming it; `Unsupported` — the session has no actors at all (the scene names none, or
  // the build has no animation) — is a plain answer, so one module runs on any scene.
  Result (*actor_find)(void* host, const char* name, u64 length, u32* out_actor);
  // **A new actor at run time**: a skinned instance of a scene mesh made by the module. Answered
  // `Unsupported` by every host until the renderer draws a deformed instance in its dynamic tail
  // (roadmap R84's remainder); the entry is here so that landing it does not change the ABI again.
  Result (*actor_spawn)(void* host, const char* mesh, u64 length, const f64* position, f32 yaw,
                        u32* out_actor);
  // Stands the actor's origin at `position` (world metres, three f64) turned `yaw` radians about
  // +y, level — the scene's pitch and roll are dropped, its scale kept — at this tick. Every actor
  // moved in a tick reaches the renderer in one write before the next frame. `NotFound` for a
  // handle that is not an actor, `InvalidArgument` for a non-finite number or a position outside
  // the world, `Unsupported` before the scene is loaded (`on_load`) or in a session whose renderer
  // cannot move a loaded instance (a scene that also declares props, or streams a world: the
  // renderer's tail owns those instances' table, apps.md says what it needs).
  Result (*actor_place)(void* host, u32 actor, const f64* position, f32 yaw);
  // Plays the actor's clip `clip` (its library name "bar/bend", the name without the file's prefix
  // "bend", or its index among the skeleton's clips as digits), cross-fading over `fade_s` seconds
  // from whatever plays (0 a cut; from the rest pose a fade in), looping or not. `NotFound` for an
  // actor or a clip its skeleton has not, `InvalidArgument` for a negative or non-finite fade.
  Result (*actor_play)(void* host, u32 actor, const char* clip, u64 length, f32 fade_s,
                       u32 looping);
  // Fades the actor to its rest pose over `fade_s` seconds (0 at once) and stops its clip.
  Result (*actor_stop)(void* host, u32 actor, f32 fade_s);
  // The playback rate: 1 the clip's own, 0 holds the pose, negative plays backwards.
  Result (*actor_speed)(void* host, u32 actor, f32 speed);
  // The actor as the last tick left it (`ActorState`), into the caller's struct up to its size.
  // `InvalidArgument` for a struct smaller than ABI 5's.
  Result (*actor_state)(void* host, u32 actor, ActorState* out);
  // **The ground's height at (x, z)**, world metres: the scene's ground provider at the nearest
  // millimetre, the function the walker stands on — deterministic, a function of the scene and the
  // ground's time. `Unsupported` for a scene with no ground, `InvalidArgument` for a non-finite
  // coordinate.
  Result (*ground_height)(void* host, f64 x, f64 z, f64* out_height);

  // ---- ABI 6: the HUD's images and the game's fonts (roadmap P49; apps.md, "The HUD,
  // provisional") ----
  // **An image** (`HudImage` above), placed or replaced by its id like `hud_element`. The host
  // decodes a path once, the first time it is named (so a bad file is answered here), and uploads
  // it when a frame first draws it. `InvalidArgument` for what `hud_element` refuses, a size or a
  // border that is negative or not finite, an empty, absolute or `..` path, a NUL inside its
  // length, a file `foundation/image` cannot decode, or a struct smaller than ABI 6's; `NotFound`
  // for a path in neither the scene's directory nor the module's; `OutOfRange` past the element
  // table (64) or sixteen paths.
  Result (*hud_image)(void* host, const HudImage* image);
  // **A font the game ships**: a TrueType or OpenType file by path (looked up as an image's is),
  // added to the HUD's atlas and baked at each element's size on the host's scale ladder; `size_px`
  // (1080p pixels, in (0, 128]) is the size it is baked at first. Answers a handle for
  // `HudElement::font`; the same path twice is the same handle. `NotFound` as for an image,
  // `InvalidArgument` for a file that is not a font or a bad size or path, `OutOfRange` past eight.
  Result (*hud_font)(void* host, const char* path, u64 length, f32 size_px, u32* out_font);

  // ---- ABI 8: actors on a slope (roadmap P51; apps.md, "Actors: the characters a game moves")
  // ----
  // **Stands the actor at `position` on the ground whose upward normal is `up`** (three f32, unit
  // length), turned `yaw` radians about +y as `actor_place` turns it and then **tipped from +y
  // toward `up` by the shortest arc, held to `max_tilt_rad`** (0: `k_default_max_tilt_rad`, 30
  // degrees; at most `k_max_tilt_rad_limit`): so on level ground, or with `up` = (0,1,0), the
  // placement is `actor_place`'s to the bit. The scene's scale is kept. The ground's normal is what
  // a game has (`ground_sample`, a physics contact), and the pitch and roll it implies depend on
  // the heading, so the host derives them from `up` and `yaw` rather than asking the module to.
  // `NotFound` for a handle that is not an actor, `InvalidArgument` for a non-finite number, an
  // `up` whose length is not 1 within 1e-3, a maximum outside [0, k_max_tilt_rad_limit] or a
  // position outside the world, `Unsupported` where `actor_place` is.
  Result (*actor_place_aligned)(void* host, u32 actor, const f64* position, f32 yaw, const f32* up,
                                f32 max_tilt_rad);
  // **The ground under (x, z) with its normal** (`GroundSample`), into the caller's struct up to
  // its size; `InvalidArgument` for a struct smaller than ABI 8's, a non-finite coordinate or a
  // footprint outside [0, k_ground_footprint_max_m], `Unsupported` for a scene with no ground.
  // `ground_height` is unchanged and costs what it did; this asks the same height function five
  // times (the point, and a half footprint either side in x and in z).
  Result (*ground_sample)(void* host, f64 x, f64 z, GroundSample* io);

  // ---- ABI 9: an actor's shape (roadmap P52, the creator; apps.md, "Actors: the characters a
  // game moves") ----
  // **The actor's static morph weights**: `weights[k]` for channel k of its mesh, `count` of them
  // (at most the mesh's channels; the channels past `count` go to 0, so `count` 0 is the rest
  // shape). They are the shape the actor keeps — the half of the renderer's weights its static
  // shape cache serves — so a change costs the cache one dispatch over the mesh on the next frame
  // and then nothing; the clip's own weight tracks still play on top of them, as the renderer
  // composes the two halves. `NotFound` for a handle that is not an actor, `InvalidArgument` for a
  // `count` past the mesh's channels, a null `weights` with a `count`, or a weight that is not
  // finite or past `k_morph_weight_limit`, `Unsupported` for an actor whose mesh has no channels.
  Result (*actor_morph)(void* host, u32 actor, const f32* weights, u32 count);
  // **The actor's uniform scale**, a factor on the scene's own (1 as the scene placed it), within
  // [`k_actor_scale_min`, `k_actor_scale_max`]; kept by every later `actor_place` and
  // `actor_place_aligned` as the scene's scale is. The picture takes it on the next frame, as a
  // move. `NotFound` for a handle that is not an actor, `InvalidArgument` outside the range or not
  // finite, leaving the actor as it was; `Unsupported` where `actor_place` is.
  Result (*actor_scale)(void* host, u32 actor, f32 scale);
  // **The actor's morph channels** (`MorphInfo`): their count, and channel `index`'s name, into the
  // caller's struct up to its size. `NotFound` for a handle that is not an actor, `InvalidArgument`
  // for a struct smaller than ABI 9's.
  Result (*actor_morph_info)(void* host, u32 actor, MorphInfo* io);

  // ---- ABI 10: what a module can ask the world (roadmap A43; apps.md, "What a module can ask the
  // world") ----
  // **A ray** from `origin` (world metres, three f64) along `direction` (three f32, unit within
  // 1e-3) for `length` metres (at most `k_cast_max_m`), and **a sphere** of `radius` (at most
  // `k_cast_radius_max_m`) swept the same way, into `hit` (`CastHit`, up to its size). `Ok`: it
  // hit, `hit` says what; `NotFound`: nothing within the length (`hit->covered` says whether all of
  // it was looked at); `InvalidArgument` for a non-finite or out-of-range number, a direction that
  // is not unit, or a struct smaller than ABI 10's; `Unsupported` where the session holds no
  // collision (a build without physics, a scene with no ground, or before the walker's first tick).
  Result (*cast_ray)(void* host, const f64* origin, const f32* direction, f32 length, CastHit* hit);
  Result (*cast_sphere)(void* host, const f64* origin, const f32* direction, f32 length, f32 radius,
                        CastHit* hit);
  // **The water at (x, z)** (`WaterSample`): `Ok` wet or dry; `InvalidArgument` for a non-finite
  // coordinate or a struct smaller than ABI 10's; `Unsupported` in a build without the water
  // capability. A function of the point and the scene, so asking it changes nothing a replay walks.
  Result (*water_at)(void* host, f64 x, f64 z, WaterSample* io);
  // **Supports near `point`** (world metres, three f64; `SupportQuery`). `Ok` with `count` written
  // (0 is an answer); `InvalidArgument` for a non-finite point, a radius outside (0,
  // k_support_radius_max_m], a null `out` with a capacity, a `support_size` smaller than ABI 10's
  // `Support` (`k_support_v10_size`), or a query struct smaller than ABI 10's; `Unsupported` where
  // `cast_ray` is. Each record is written as far as `support_size` reaches and no further.
  Result (*supports_near)(void* host, const f64* point, SupportQuery* io);

  // ---- ABI 11: an actor's animation detail and its clips (roadmap A44; apps.md, "Actors: the
  // characters a game moves") ----
  // **A factor on the animation tier's rule** for this actor (animation.md, "The LOD policy: what
  // the eye can see"): the tier follows how many pixels its limbs travel on the screen, and `bias`
  // multiplies that — above 1 for an actor conspicuous beyond its size (a bird against the sky),
  // below 1 for one not worth its pixels (a prop's idle), 0 for the coarsest tier always; 1 is the
  // rule alone, and a scene's `animation.lod_bias` is where an actor starts. Applied from the next
  // tier decision, before the tick's step; the budget still ranks a biased actor by its biased
  // score. `NotFound` for a handle that is not an actor, `InvalidArgument` for a bias that is not
  // finite or outside [0, k_actor_lod_bias_max], leaving it as it was.
  Result (*actor_lod_bias)(void* host, u32 actor, f32 bias);
  // **The actor's clips** (`ClipInfo`): their count, and clip `index`'s name and duration, into the
  // caller's struct up to its size. `NotFound` for a handle that is not an actor, `InvalidArgument`
  // for a struct smaller than ABI 11's.
  Result (*actor_clip_info)(void* host, u32 actor, ClipInfo* io);
  // **Puts the playhead** of the clip the actor is heading for — the one fading in while a fade is
  // in flight, else the one playing; `ActorState::playhead_s` is the same one — at `seconds`,
  // wrapped into the clip for a looping one and held to [0, duration] otherwise, at this tick and
  // before its step, the rate kept. What a phase-matched fade needs: `actor_play` the new clip with
  // a fade, then seek it to the phase the old one stands at. `NotFound` for a handle that is not an
  // actor or one standing at rest (no clip), `InvalidArgument` for a time that is not finite.
  Result (*actor_seek)(void* host, u32 actor, f32 seconds);

  // ---- ABI 13: doors (roadmap S91; apps.md, "Doors a module answers for") ----
  // **The door nearest `point`** (world metres, three f64) whose hinge is within `radius_m`, into
  // the caller's struct up to its size; ties go to the smaller key. `NotFound` when none is,
  // `InvalidArgument` for a non-finite point, a radius outside (0, k_door_radius_max_m] or a struct
  // smaller than ABI 13's, `Unsupported` where the session has no walker's collision.
  Result (*door_nearest)(void* host, const f64* point, f32 radius_m, DoorState* io);
  // **Door `key` now**, into the caller's struct up to its size. `NotFound` for a key no door has.
  Result (*door_state)(void* host, u64 key, DoorState* io);
  // **Door `key` heads for its other state** at this tick — a game's own door: a lever, a script —
  // without `game_door` being asked. `NotFound` for a key no door has.
  Result (*door_toggle)(void* host, u64 key);

  // ---- ABI 13, its second line: the wind (roadmap W151; apps.md, "The wind a module reads and
  // sets") ----
  // **The session's wind now**, into the caller's struct up to its size. `InvalidArgument` for a
  // struct smaller than ABI 13's, `Unsupported` where the session has no live wind (no host keeps
  // one).
  Result (*wind_state)(void* host, WindState* io);
  // **The mean wind from this tick**: `mean_m_s` in [0, k_wind_set_max_m_s], and where it blows to,
  // degrees (below 0 keeps the direction). The live wind is in force from then; the keys step it
  // from where the module left it. `InvalidArgument` for a mean outside the range or a non-finite
  // number.
  Result (*wind_set)(void* host, f64 mean_m_s, f64 to_deg);
  // **A forced gust held** (`held` nonzero) **or let go**: held, it rises over the gust's rise time
  // and stands for as long as it is held, beside the gust key; let go, it dies away.
  Result (*wind_gust)(void* host, u32 held);
};

// Whether the host's table reaches the entry at `offset` (`offsetof(HostApi, hud_element)`): a
// module built against a newer header asks before it calls an entry an older host may not have.
// `ENGINE_HOTLOAD_HAS(api, hud_element)` spells it.
inline bool has_entry(const HostApi* api, u64 offset) noexcept {
  return api != nullptr && api->size >= offset + sizeof(void (*)());
}
#define ENGINE_HOTLOAD_HAS(api, entry) \
  ::engine::hotload::has_entry((api), offsetof(::engine::hotload::HostApi, entry))

// `nearest_prop`'s "a prop of any mesh", and `sound_play`'s "on the listener".
inline constexpr u32 k_any_prop = 0xFFFFFFFFu;
inline constexpr const f64* k_sound_2d = nullptr;

// What every exported function receives first. Owned by the host, at the same address for the
// module's whole life across reloads; `state` points at the module's state object (null for a
// module without one) and changes when a reload migrates it.
struct ModuleContext {
  const HostApi* api;
  void* state;
};

// ---- exported functions: a closed set of signatures ---------------------------------------------

using VoidFn = void (*)(ModuleContext*);
using NumberFn = f64 (*)(ModuleContext*, f64);
using ViewNumberFn = f64 (*)(ModuleContext*, View);
using TickFn = void (*)(ModuleContext*, View self, f32 dt);
using ConditionFn = bool (*)(ModuleContext*, View a, View b);
// ABI 7's optional exports: `game_loading` and `game_ready_milestone` (a `GameMilestone`).
using LoadingFn = void (*)(ModuleContext*, const GameLoadProgress* progress);
using MilestoneFn = u32 (*)(ModuleContext*);
// ABI 13's optional export `game_door`: the walker's interact asks door `request->door` to go
// `request->open`; nonzero lets it, 0 refuses. Called on the tick, before the walker's step.
using DoorFn = u32 (*)(ModuleContext*, const DoorRequest* request);

// A signature's number. A function type that is not in the list does not compile into an export
// table, and the host refuses to hand out a function under a signature it was not exported with,
// so a module and a host that disagree about a call are stopped before the call.
template <class F>
inline constexpr u32 k_signature = 0;
template <>
inline constexpr u32 k_signature<VoidFn> = 1;
template <>
inline constexpr u32 k_signature<NumberFn> = 2;
template <>
inline constexpr u32 k_signature<ViewNumberFn> = 3;
template <>
inline constexpr u32 k_signature<TickFn> = 4;
template <>
inline constexpr u32 k_signature<ConditionFn> = 5;
template <>
inline constexpr u32 k_signature<LoadingFn> = 6;
template <>
inline constexpr u32 k_signature<MilestoneFn> = 7;
template <>
inline constexpr u32 k_signature<DoorFn> = 8;
// The largest signature number this header knows (an export naming a larger one is refused).
inline constexpr u32 k_signature_max = 8;

struct Export {
  const char* name;
  u32 signature;
  void (*function)();
};

template <class F>
Export export_function(const char* name, F function) noexcept {
  static_assert(k_signature<F> != 0,
                "engine hotload: this function's type is not one of the export signatures in "
                "module_abi.h (VoidFn, NumberFn, ViewNumberFn, TickFn, ConditionFn, LoadingFn, "
                "MilestoneFn, DoorFn)");
  return Export{name, k_signature<F>, reinterpret_cast<void (*)()>(function)};
}

// ---- the description --------------------------------------------------------------------------

struct ModuleDesc {
  u32 abi_version;     // k_abi_version as the module saw it
  u32 desc_size;       // sizeof(ModuleDesc) as the module saw it
  u32 type_info_size;  // sizeof(schema::TypeInfo) the state type was built against (0: no state)
  u32 export_count;
  const char* name;
  const schema::TypeInfo* state_type;  // null: the module keeps no state
  const Export* exports;
  // Called on the new build before it replaces the old one, with the new state already
  // migrated: resolve field paths here. Non-zero, or any path that did not resolve, refuses
  // the load and keeps the old module running.
  i32 (*on_load)(ModuleContext*);
  // Called on the old build once its replacement has loaded, before its state is destroyed.
  void (*on_unload)(ModuleContext*);
};

using DescribeFn = i32 (*)(const HostApi* api, ModuleDesc* out);

// ---- module-side conveniences (header-only, so a module needs nothing else) ---------------------

inline void fail(const ModuleContext* context, const char* message) noexcept {
  u64 n = 0;
  while (message[n] != '\0')
    ++n;
  context->api->fail(context->api->host, message, n);
}

inline void fail(const HostApi* api, const char* message) noexcept {
  u64 n = 0;
  while (message[n] != '\0')
    ++n;
  api->fail(api->host, message, n);
}

inline Result resolve(const ModuleContext* context, const char* type, const char* path,
                      FieldRef& out) noexcept {
  u64 t = 0;
  while (type[t] != '\0')
    ++t;
  u64 p = 0;
  while (path[p] != '\0')
    ++p;
  return context->api->resolve(context->api->host, type, t, path, p, &out);
}

inline Result enum_value(const ModuleContext* context, FieldRef field, const char* name,
                         i64& out) noexcept {
  u64 n = 0;
  while (name[n] != '\0')
    ++n;
  return context->api->enum_value(context->api->host, field, name, n, &out);
}

inline Result read(const ModuleContext* context, View view, FieldRef field, Value& out) noexcept {
  return context->api->read(context->api->host, view, field, &out);
}

inline Result read_element(const ModuleContext* context, View view, FieldRef field, u64 index,
                           Value& out) noexcept {
  return context->api->read_element(context->api->host, view, field, index, &out);
}

inline void log(const ModuleContext* context, LogLevel level, const char* message) noexcept {
  u64 n = 0;
  while (message[n] != '\0')
    ++n;
  context->api->log(context->api->host, level, message, n);
}

// ---- the game runner's services (ABI 2) ----

inline u64 text_length(const char* text) noexcept {
  u64 n = 0;
  while (text[n] != '\0')
    ++n;
  return n;
}

inline Result game_action(const ModuleContext* context, const char* name, u32& bit) noexcept {
  return context->api->game_action(context->api->host, name, text_length(name), &bit);
}

// Whether action `bit` (from `game_action`) is set in one of `GameTick`'s three masks.
inline bool action_set(const Value& mask, u32 bit) noexcept {
  return bit < 64 && ((mask.u >> bit) & 1u) != 0;
}

inline void hud_text(const ModuleContext* context, u32 line, const char* text) noexcept {
  context->api->hud_text(context->api->host, line, text, text_length(text));
}

inline void hud_meter(const ModuleContext* context, const char* name, f64 value, f64 max) noexcept {
  context->api->hud_meter(context->api->host, name, text_length(name), value, max);
}

inline void end_run(const ModuleContext* context, const char* json) noexcept {
  context->api->end_run(context->api->host, json, text_length(json));
}

inline Result nearest_placement(const ModuleContext* context, const char* kind, f64 radius,
                                f64 (&position)[3], f64& distance) noexcept {
  return context->api->nearest_placement(context->api->host, kind, text_length(kind), radius,
                                         position, &distance);
}

// ---- a game acts on the world (ABI 3) ----

inline Result prop_mesh(const ModuleContext* context, const char* name, u32& mesh) noexcept {
  return context->api->prop_mesh(context->api->host, name, text_length(name), &mesh);
}

inline Result prop_place(const ModuleContext* context, u32 mesh, const f64 (&position)[3], f32 yaw,
                         f32 scale, u32& prop) noexcept {
  return context->api->prop_place(context->api->host, mesh, position, yaw, scale, &prop);
}

inline Result prop_move(const ModuleContext* context, u32 prop, const f64 (&position)[3],
                        f32 yaw) noexcept {
  return context->api->prop_move(context->api->host, prop, position, yaw);
}

inline Result prop_remove(const ModuleContext* context, u32 prop) noexcept {
  return context->api->prop_remove(context->api->host, prop);
}

inline Result nearest_prop(const ModuleContext* context, u32 mesh, f64 radius, u32& prop,
                           f64 (&position)[3], f64& distance) noexcept {
  return context->api->nearest_prop(context->api->host, mesh, radius, &prop, position, &distance);
}

inline Result walker_set(const ModuleContext* context, f32 speed_scale, f32 sprint_scale) noexcept {
  return context->api->walker_set(context->api->host, speed_scale, sprint_scale);
}

inline Result walker_teleport(const ModuleContext* context, const f64 (&position)[3], f32 heading,
                              f32 pitch) noexcept {
  return context->api->walker_teleport(context->api->host, position, heading, pitch);
}

inline Result sound_clip(const ModuleContext* context, const char* name, u32& clip) noexcept {
  return context->api->sound_clip(context->api->host, name, text_length(name), &clip);
}

// `position` null (`k_sound_2d`) plays on the listener.
inline Result sound_play(const ModuleContext* context, u32 clip, const f64* position, f32 gain,
                         u32& voice) noexcept {
  return context->api->sound_play(context->api->host, clip, position, gain, &voice);
}

inline Result sound_stop(const ModuleContext* context, u32 voice) noexcept {
  return context->api->sound_stop(context->api->host, voice);
}

// ---- the HUD's elements and the graphics state (ABI 4) ----
// Each answers `Unsupported` on a host whose table ends before the entry.

// `element.text` from a C string when `text_length` is left at zero.
inline Result hud_element(const ModuleContext* context, const HudElement& element) noexcept {
  if (!ENGINE_HOTLOAD_HAS(context->api, hud_element)) return Result::Unsupported;
  HudElement e = element;
  if (e.text != nullptr && e.text_length == 0) e.text_length = text_length(e.text);
  return context->api->hud_element(context->api->host, &e);
}

inline Result hud_remove(const ModuleContext* context, u32 id) noexcept {
  if (!ENGINE_HOTLOAD_HAS(context->api, hud_remove)) return Result::Unsupported;
  return context->api->hud_remove(context->api->host, id);
}

inline Result graphics_state(const ModuleContext* context, GraphicsState& out) noexcept {
  if (!ENGINE_HOTLOAD_HAS(context->api, graphics_state)) return Result::Unsupported;
  return context->api->graphics_state(context->api->host, &out);
}

inline Result request_graphics(const ModuleContext* context,
                               const GraphicsRequest& request) noexcept {
  if (!ENGINE_HOTLOAD_HAS(context->api, request_graphics)) return Result::Unsupported;
  return context->api->request_graphics(context->api->host, &request);
}

// ---- actors and the ground (ABI 5) ----
// Each answers `Unsupported` on a host whose table ends before the entry.

inline Result actor_find(const ModuleContext* context, const char* name, u32& actor) noexcept {
  if (!ENGINE_HOTLOAD_HAS(context->api, actor_find)) return Result::Unsupported;
  return context->api->actor_find(context->api->host, name, text_length(name), &actor);
}

inline Result actor_spawn(const ModuleContext* context, const char* mesh, const f64 (&position)[3],
                          f32 yaw, u32& actor) noexcept {
  if (!ENGINE_HOTLOAD_HAS(context->api, actor_spawn)) return Result::Unsupported;
  return context->api->actor_spawn(context->api->host, mesh, text_length(mesh), position, yaw,
                                   &actor);
}

inline Result actor_place(const ModuleContext* context, u32 actor, const f64 (&position)[3],
                          f32 yaw) noexcept {
  if (!ENGINE_HOTLOAD_HAS(context->api, actor_place)) return Result::Unsupported;
  return context->api->actor_place(context->api->host, actor, position, yaw);
}

inline Result actor_play(const ModuleContext* context, u32 actor, const char* clip, f32 fade_s,
                         bool looping) noexcept {
  if (!ENGINE_HOTLOAD_HAS(context->api, actor_play)) return Result::Unsupported;
  return context->api->actor_play(context->api->host, actor, clip, text_length(clip), fade_s,
                                  looping ? 1u : 0u);
}

inline Result actor_stop(const ModuleContext* context, u32 actor, f32 fade_s) noexcept {
  if (!ENGINE_HOTLOAD_HAS(context->api, actor_stop)) return Result::Unsupported;
  return context->api->actor_stop(context->api->host, actor, fade_s);
}

inline Result actor_speed(const ModuleContext* context, u32 actor, f32 speed) noexcept {
  if (!ENGINE_HOTLOAD_HAS(context->api, actor_speed)) return Result::Unsupported;
  return context->api->actor_speed(context->api->host, actor, speed);
}

inline Result actor_state(const ModuleContext* context, u32 actor, ActorState& out) noexcept {
  if (!ENGINE_HOTLOAD_HAS(context->api, actor_state)) return Result::Unsupported;
  return context->api->actor_state(context->api->host, actor, &out);
}

inline Result ground_height(const ModuleContext* context, f64 x, f64 z, f64& height) noexcept {
  if (!ENGINE_HOTLOAD_HAS(context->api, ground_height)) return Result::Unsupported;
  return context->api->ground_height(context->api->host, x, z, &height);
}

// ---- actors on a slope, and the ground's normal (ABI 8) ----

// `Unsupported` on a host whose table ends before the entry (ABI 7 or older), where the module
// places the actor level with `actor_place`.
inline Result actor_place_aligned(const ModuleContext* context, u32 actor, const f64 (&position)[3],
                                  f32 yaw, const f32 (&up)[3], f32 max_tilt_rad = 0.0f) noexcept {
  if (!ENGINE_HOTLOAD_HAS(context->api, actor_place_aligned)) return Result::Unsupported;
  return context->api->actor_place_aligned(context->api->host, actor, position, yaw, up,
                                           max_tilt_rad);
}

inline Result ground_sample(const ModuleContext* context, f64 x, f64 z, GroundSample& sample,
                            f32 footprint_m = 0.0f) noexcept {
  if (!ENGINE_HOTLOAD_HAS(context->api, ground_sample)) return Result::Unsupported;
  sample = GroundSample{};
  sample.footprint_m = footprint_m;
  return context->api->ground_sample(context->api->host, x, z, &sample);
}

// ---- an actor's shape (ABI 9) ----
// Each answers `Unsupported` on a host whose table ends before the entry (ABI 8 or older), where
// the actor keeps the scene's shape and size.

inline Result actor_morph(const ModuleContext* context, u32 actor, const f32* weights,
                          u32 count) noexcept {
  if (!ENGINE_HOTLOAD_HAS(context->api, actor_morph)) return Result::Unsupported;
  return context->api->actor_morph(context->api->host, actor, weights, count);
}

inline Result actor_scale(const ModuleContext* context, u32 actor, f32 scale) noexcept {
  if (!ENGINE_HOTLOAD_HAS(context->api, actor_scale)) return Result::Unsupported;
  return context->api->actor_scale(context->api->host, actor, scale);
}

// `info.count` and channel `index`'s name; `info` is reset first, so only `index` is the caller's.
inline Result actor_morph_info(const ModuleContext* context, u32 actor, u32 index,
                               MorphInfo& info) noexcept {
  if (!ENGINE_HOTLOAD_HAS(context->api, actor_morph_info)) return Result::Unsupported;
  info = MorphInfo{};
  info.index = index;
  return context->api->actor_morph_info(context->api->host, actor, &info);
}

// ---- an actor's animation detail and its clips (ABI 11) ----
// Each answers `Unsupported` on a host whose table ends before the entry (ABI 10 or older), where
// the actor is tiered by the rule alone and a module still names its clips by trying them.

inline Result actor_lod_bias(const ModuleContext* context, u32 actor, f32 bias) noexcept {
  if (!ENGINE_HOTLOAD_HAS(context->api, actor_lod_bias)) return Result::Unsupported;
  return context->api->actor_lod_bias(context->api->host, actor, bias);
}

// `info.count`, and clip `index`'s name and duration; `info` is reset first, so only `index` is the
// caller's.
inline Result actor_clip_info(const ModuleContext* context, u32 actor, u32 index,
                              ClipInfo& info) noexcept {
  if (!ENGINE_HOTLOAD_HAS(context->api, actor_clip_info)) return Result::Unsupported;
  info = ClipInfo{};
  info.index = index;
  return context->api->actor_clip_info(context->api->host, actor, &info);
}

inline Result actor_seek(const ModuleContext* context, u32 actor, f32 seconds) noexcept {
  if (!ENGINE_HOTLOAD_HAS(context->api, actor_seek)) return Result::Unsupported;
  return context->api->actor_seek(context->api->host, actor, seconds);
}

// ---- the session's wind (ABI 13, its second line; W151) ----
// Each answers `Unsupported` on a host whose table ends before the entry (the doors' 13 or older).

// `state` is reset first, so its size is this header's.
inline Result wind_state(const ModuleContext* context, WindState& state) noexcept {
  if (!ENGINE_HOTLOAD_HAS(context->api, wind_state)) return Result::Unsupported;
  state = WindState{};
  return context->api->wind_state(context->api->host, &state);
}

inline Result wind_set(const ModuleContext* context, f64 mean_m_s, f64 to_deg = -1.0) noexcept {
  if (!ENGINE_HOTLOAD_HAS(context->api, wind_set)) return Result::Unsupported;
  return context->api->wind_set(context->api->host, mean_m_s, to_deg);
}

inline Result wind_gust(const ModuleContext* context, bool held) noexcept {
  if (!ENGINE_HOTLOAD_HAS(context->api, wind_gust)) return Result::Unsupported;
  return context->api->wind_gust(context->api->host, held ? 1u : 0u);
}

// ---- the HUD's images and fonts (ABI 6) ----
// Each answers `Unsupported` on a host whose table ends before the entry.

// `image.path` from a C string when `path_length` is left at zero.
inline Result hud_image(const ModuleContext* context, const HudImage& image) noexcept {
  if (!ENGINE_HOTLOAD_HAS(context->api, hud_image)) return Result::Unsupported;
  HudImage i = image;
  if (i.path != nullptr && i.path_length == 0) i.path_length = text_length(i.path);
  return context->api->hud_image(context->api->host, &i);
}

inline Result hud_font(const ModuleContext* context, const char* path, f32 size_px,
                       u32& font) noexcept {
  if (!ENGINE_HOTLOAD_HAS(context->api, hud_font)) return Result::Unsupported;
  return context->api->hud_font(context->api->host, path, text_length(path), size_px, &font);
}

// ---- what a module can ask the world (ABI 10) ----
// Each answers `Unsupported` on a host whose table ends before the entry (ABI 9 or older).

inline Result cast_ray(const ModuleContext* context, const f64* origin, const f32* direction,
                       f32 length, CastHit& hit) noexcept {
  if (!ENGINE_HOTLOAD_HAS(context->api, cast_ray)) return Result::Unsupported;
  return context->api->cast_ray(context->api->host, origin, direction, length, &hit);
}

inline Result cast_sphere(const ModuleContext* context, const f64* origin, const f32* direction,
                          f32 length, f32 radius, CastHit& hit) noexcept {
  if (!ENGINE_HOTLOAD_HAS(context->api, cast_sphere)) return Result::Unsupported;
  return context->api->cast_sphere(context->api->host, origin, direction, length, radius, &hit);
}

inline Result water_at(const ModuleContext* context, f64 x, f64 z, WaterSample& io) noexcept {
  if (!ENGINE_HOTLOAD_HAS(context->api, water_at)) return Result::Unsupported;
  return context->api->water_at(context->api->host, x, z, &io);
}

// The supports within `radius_m` of `point`, at least `min_size_m` large, into `out[0..capacity)`;
// `count` the ones written. `query` is the whole answer (`found`, `covered`).
inline Result supports_near(const ModuleContext* context, const f64* point, f32 radius_m,
                            f32 min_size_m, Support* out, u32 capacity,
                            SupportQuery& query) noexcept {
  if (!ENGINE_HOTLOAD_HAS(context->api, supports_near)) return Result::Unsupported;
  query = SupportQuery{};
  query.radius_m = radius_m;
  query.min_size_m = min_size_m;
  query.capacity = capacity;
  query.out = out;
  return context->api->supports_near(context->api->host, point, &query);
}

template <class State>
State& state(ModuleContext* context) noexcept {
  return *static_cast<State*>(context->state);
}

}  // namespace engine::hotload

// Opens the module's entry point:
//
//   ENGINE_HOTLOAD_DESCRIBE(api, out) {
//     out->name = "sandbox_npc";
//     ...
//     return 0;
//   }
#define ENGINE_HOTLOAD_DESCRIBE(api, out)                                 \
  extern "C" ENGINE_HOTLOAD_EXPORT ::engine::i32 engine_hotload_describe( \
      const ::engine::hotload::HostApi* api, ::engine::hotload::ModuleDesc* out)
