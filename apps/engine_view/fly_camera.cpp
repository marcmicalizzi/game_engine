#include "fly_camera.h"

#include <core/hash/hash.h>
#include <core/math/portable_trig.h>
#include <foundation/input/input_log.h>
#include <foundation/tunables/tunables.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <utility>

namespace engine::view {

namespace {

// SDL scancodes, the numbering a key binding's code is in (docs/subsystems/input.md).
constexpr u32 k_key_a = 4;
constexpr u32 k_key_c = 6;
constexpr u32 k_key_d = 7;
constexpr u32 k_key_e = 8;
constexpr u32 k_key_f = 9;
constexpr u32 k_key_g = 10;
constexpr u32 k_key_m = 16;
constexpr u32 k_key_q = 20;
constexpr u32 k_key_s = 22;
constexpr u32 k_key_w = 26;
constexpr u32 k_key_escape = 41;
constexpr u32 k_key_v = 25;
constexpr u32 k_key_space = 44;
constexpr u32 k_key_0 = 39;
constexpr u32 k_key_1 = 30;  // 1 to 4 are 30 to 33
constexpr u32 k_key_minus = 45;
constexpr u32 k_key_equals = 46;
constexpr u32 k_key_left_bracket = 47;
constexpr u32 k_key_right_bracket = 48;
constexpr u32 k_key_semicolon = 51;
constexpr u32 k_key_apostrophe = 52;
constexpr u32 k_key_comma = 54;
constexpr u32 k_key_period = 55;
constexpr u32 k_key_lctrl = 224;
constexpr u32 k_key_lshift = 225;
constexpr u32 k_key_lalt = 226;
constexpr u32 k_key_rshift = 229;
constexpr u32 k_key_ralt = 230;
// window::GamepadAxis and window::GamepadButton, spelled as numbers because this file is the
// camera and not the window: the map is data, and these are its values.
constexpr u32 k_pad_left_x = 0;
constexpr u32 k_pad_left_y = 1;
constexpr u32 k_pad_right_x = 2;
constexpr u32 k_pad_right_y = 3;
constexpr u32 k_pad_left_trigger = 4;
constexpr u32 k_pad_right_trigger = 5;
constexpr u32 k_pad_south = 1;
constexpr u32 k_pad_east = 2;
constexpr u32 k_pad_west = 3;
constexpr u32 k_pad_north = 4;
constexpr u32 k_pad_back = 5;
constexpr u32 k_pad_left_stick = 8;
constexpr u32 k_pad_right_stick = 9;
// A stick's rest wanders by a few percent on every pad; the radial deadzone takes it out.
constexpr f32 k_stick_deadzone = 0.15f;
constexpr f32 k_trigger_deadzone = 0.05f;

constexpr f32 k_pi_f = 3.14159265f;
constexpr f32 k_two_pi_f = 6.28318531f;

u32 bits(f32 v) noexcept {
  if (v == 0.0f) v = 0.0f;  // -0 and +0 are the same camera
  return std::bit_cast<u32>(v);
}

u64 bits64(f64 v) noexcept {
  if (v == 0.0) v = 0.0;
  return std::bit_cast<u64>(v);
}

// A position as three JSON doubles, which read back to the same bits.
JsonValue position_json(const WorldPos& p) {
  JsonValue out = JsonValue::array();
  out.push_back(JsonValue(p.x));
  out.push_back(JsonValue(p.y));
  out.push_back(JsonValue(p.z));
  return out;
}

bool read_f32(const JsonValue& object, const char* key, f32& out) {
  const JsonValue* v = object.find(key);
  f64 value = 0.0;
  if (v == nullptr || !v->get_f64(value)) return false;
  out = static_cast<f32>(value);
  return true;
}

bool read_u32(const JsonValue& object, const char* key, u32& out) {
  const JsonValue* v = object.find(key);
  u64 value = 0;
  if (v == nullptr || !v->get_u64(value) || value > 0xFFFFFFFFull) return false;
  out = static_cast<u32>(value);
  return true;
}

bool read_string(const JsonValue& object, const char* key, std::string& out) {
  const JsonValue* v = object.find(key);
  std::string_view text;
  if (v == nullptr || !v->get_string(text)) return false;
  out = std::string(text);
  return true;
}

// Three numbers as a world position, read as doubles (a version 1 session's float32 positions are
// exact in them), and only where a cell can name it: a file is input from outside (world.h).
bool read_position(const JsonValue& object, const char* key, WorldPos& out) {
  const JsonValue* v = object.find(key);
  if (v == nullptr || !v->is_array() || v->size() != 3) return false;
  f64 c[3] = {};
  for (u32 i = 0; i < 3; ++i) {
    if (!(*v)[i].get_f64(c[i])) return false;
  }
  const WorldPos p{c[0], c[1], c[2]};
  if (!world_cell_valid(p)) return false;
  out = p;
  return true;
}

JsonValue state_json(const FlyState& state) {
  JsonValue out = JsonValue::object();
  out.set("position", position_json(state.position));
  out.set("yaw", JsonValue(state.yaw));
  out.set("pitch", JsonValue(state.pitch));
  return out;
}

bool read_state(const JsonValue& object, FlyState& out) {
  return object.is_object() && read_position(object, "position", out.position) &&
         read_f32(object, "yaw", out.yaw) && read_f32(object, "pitch", out.pitch);
}

std::string hex16(u64 value) {
  char text[17];
  std::snprintf(text, sizeof(text), "%016llx", static_cast<unsigned long long>(value));
  return text;
}

}  // namespace

const char* view_control_name(ViewControl control) noexcept {
  switch (control) {
    case ViewControl::sun_slower: return "sun_slower";
    case ViewControl::sun_faster: return "sun_faster";
    case ViewControl::dunes_slower: return "dunes_slower";
    case ViewControl::dunes_faster: return "dunes_faster";
    case ViewControl::exposure_darker: return "exposure_darker";
    case ViewControl::exposure_brighter: return "exposure_brighter";
    case ViewControl::exposure_hold: return "exposure_hold";
    case ViewControl::wind_weaker: return "wind_weaker";
    case ViewControl::wind_stronger: return "wind_stronger";
  }
  return "unknown";
}

input::ActionMap default_fly_map(u32 revision) {
  using input::Binding;
  using input::Source;
  input::ActionMap map;
  // The order is the file's order and part of the hash: append, never reorder. A new revision
  // appends and moves the hash, and `default_fly_map_for` keeps every earlier revision replaying.
  const input::ActionId move = map.add_action("move", input::ActionKind::Axis2);
  map.bind(move, Binding{Source::Key, k_key_d, 1.0f}, 0);
  map.bind(move, Binding{Source::Key, k_key_a, -1.0f}, 0);
  map.bind(move, Binding{Source::Key, k_key_w, 1.0f}, 1);
  map.bind(move, Binding{Source::Key, k_key_s, -1.0f}, 1);
  map.bind(move, Binding{Source::GamepadAxis, k_pad_left_x, 1.0f, k_stick_deadzone}, 0);
  // SDL's stick y grows downwards (window.md), so forward on the stick is -1 scaled to +1.
  map.bind(move, Binding{Source::GamepadAxis, k_pad_left_y, -1.0f, k_stick_deadzone}, 1);

  const input::ActionId lift = map.add_action("lift", input::ActionKind::Axis);
  map.bind(lift, Binding{Source::Key, k_key_e, 1.0f});
  map.bind(lift, Binding{Source::Key, k_key_space, 1.0f});
  map.bind(lift, Binding{Source::Key, k_key_q, -1.0f});
  map.bind(lift, Binding{Source::Key, k_key_lctrl, -1.0f});
  map.bind(lift, Binding{Source::GamepadAxis, k_pad_right_trigger, 1.0f, k_trigger_deadzone});
  map.bind(lift, Binding{Source::GamepadAxis, k_pad_left_trigger, -1.0f, k_trigger_deadzone});

  // Pointer motion, read as a distance (`InputState::delta2`); window y grows downwards, so -1
  // makes "up" positive, and a player who wants it inverted edits this scale.
  const input::ActionId look = map.add_action("look", input::ActionKind::Axis2);
  map.bind(look, Binding{Source::MouseAxis, static_cast<u32>(input::MouseAxisCode::X), 1.0f}, 0);
  map.bind(look, Binding{Source::MouseAxis, static_cast<u32>(input::MouseAxisCode::Y), -1.0f}, 1);

  // The right stick, read as a rate (`InputState::axis2`, with the radial deadzone a pair of one
  // source's axes gets).
  const input::ActionId turn = map.add_action("turn", input::ActionKind::Axis2);
  map.bind(turn, Binding{Source::GamepadAxis, k_pad_right_x, 1.0f, k_stick_deadzone}, 0);
  map.bind(turn, Binding{Source::GamepadAxis, k_pad_right_y, -1.0f, k_stick_deadzone}, 1);

  const input::ActionId fast = map.add_action("fast", input::ActionKind::Button);
  map.bind(fast, Binding{Source::Key, k_key_lshift});
  map.bind(fast, Binding{Source::Key, k_key_rshift});
  map.bind(fast, Binding{Source::GamepadButton, k_pad_left_stick});

  const input::ActionId slow = map.add_action("slow", input::ActionKind::Button);
  map.bind(slow, Binding{Source::Key, k_key_lalt});
  map.bind(slow, Binding{Source::Key, k_key_ralt});
  map.bind(slow, Binding{Source::GamepadButton, k_pad_right_stick});

  const input::ActionId capture = map.add_action("capture", input::ActionKind::Button);
  map.bind(capture, Binding{Source::Key, k_key_escape});
  map.bind(capture, Binding{Source::GamepadButton, k_pad_back});

  const input::ActionId marker = map.add_action("marker", input::ActionKind::Button);
  map.bind(marker, Binding{Source::Key, k_key_m});
  map.bind(marker, Binding{Source::GamepadButton, k_pad_north});
  if (revision < 2) return map;

  // Revision 2 (2026-09-27): the time-lapse's two rates, keys only — a pad's d-pad is free for a
  // player's own map to bind.
  const u32 keys[k_rate_controls] = {k_key_left_bracket, k_key_right_bracket, k_key_comma,
                                     k_key_period};
  for (u32 c = 0; c < k_rate_controls; ++c) {
    const input::ActionId id =
        map.add_action(view_control_name(static_cast<ViewControl>(c)), input::ActionKind::Button);
    map.bind(id, Binding{Source::Key, keys[c]});
  }
  if (revision < 3) return map;

  // Revision 3 (2026-09-28): the walk mode (walk.h). F was bound to nothing — WASD, E and Q, Space
  // and the modifiers, Escape, M and the four rate keys were — and is where a hand on WASD already
  // is. Jump is Space, which `lift` also binds: a flying camera reads `lift` and never `jump`, a
  // walking one the reverse, so one key means the obvious thing in each. On a pad, jump is South;
  // the switch is the keyboard's alone.
  const input::ActionId walk = map.add_action("walk", input::ActionKind::Button);
  map.bind(walk, Binding{Source::Key, k_key_f});
  const input::ActionId jump = map.add_action("jump", input::ActionKind::Button);
  map.bind(jump, Binding{Source::Key, k_key_space});
  map.bind(jump, Binding{Source::GamepadButton, k_pad_south});
  if (revision < 4) return map;

  // Revision 4 (2026-09-30): a sky's exposure (renderer.md, "Exposure"), keys only. `-` and `=` are
  // a zoom's out and in on every keyboard layout that has them side by side, and `0` beside them
  // resets; none of the three was bound.
  const u32 exposure_keys[3] = {k_key_minus, k_key_equals, k_key_0};
  for (u32 c = k_rate_controls; c < k_exposure_controls_end; ++c) {
    const input::ActionId id =
        map.add_action(view_control_name(static_cast<ViewControl>(c)), input::ActionKind::Button);
    map.bind(id, Binding{Source::Key, exposure_keys[c - k_rate_controls]});
  }
  if (revision < 5) return map;

  // Revision 5 (2026-10-16): the game actions a module run by `--game` may ask for (apps.md, "The
  // game contract"), which the camera itself never reads. `interact` is E and `use` Q: a flying
  // camera reads both as `lift`, a walking one never reads `lift`, so as with Space and `jump` one
  // key means the obvious thing in each mode; on a pad `interact` is West, the face button nothing
  // else takes. `game_1`..`game_4` are the number row's 1 to 4, bound to nothing before.
  const input::ActionId interact = map.add_action("interact", input::ActionKind::Button);
  map.bind(interact, Binding{Source::Key, k_key_e});
  map.bind(interact, Binding{Source::GamepadButton, k_pad_west});
  const input::ActionId use = map.add_action("use", input::ActionKind::Button);
  map.bind(use, Binding{Source::Key, k_key_q});
  const char* const numbered[4] = {"game_1", "game_2", "game_3", "game_4"};
  for (u32 n = 0; n < 4; ++n) {
    const input::ActionId id = map.add_action(numbered[n], input::ActionKind::Button);
    map.bind(id, Binding{Source::Key, k_key_1 + n});
  }
  if (revision < 6) return map;

  // Revision 6 (2026-11-02): `camera`, first person or third person while walking (P53). V was
  // bound to nothing, sits beside WASD, and leaves C for crouching (P54); on a pad it is East, the
  // one face button nothing else takes (South jumps, West interacts, North marks).
  const input::ActionId camera = map.add_action("camera", input::ActionKind::Button);
  map.bind(camera, Binding{Source::Key, k_key_v});
  map.bind(camera, Binding{Source::GamepadButton, k_pad_east});
  if (revision < 7) return map;

  // Revision 7 (2026-11-17): `crouch`, held while walking (P54). C was left for it (above), and
  // Left Ctrl is the other key games crouch on; both mean `lift` down while flying, which a
  // walking session never reads, as Space means up flying and jump walking. On a pad the right
  // stick's click, the crouch of most pad games: `slow` while flying, which walking never reads.
  const input::ActionId crouch = map.add_action("crouch", input::ActionKind::Button);
  map.bind(crouch, Binding{Source::Key, k_key_c});
  map.bind(crouch, Binding{Source::Key, k_key_lctrl});
  map.bind(crouch, Binding{Source::GamepadButton, k_pad_right_stick});
  if (revision < 8) return map;

  // Revision 8 (2026-11-20): the wind (W151; wind_controls.h), keys only. `;` and `'` sit beside
  // each other under `[` and `]` (the day's) and were bound to nothing; G — for gust — neither.
  const input::ActionId weaker =
      map.add_action(view_control_name(ViewControl::wind_weaker), input::ActionKind::Button);
  map.bind(weaker, Binding{Source::Key, k_key_semicolon});
  const input::ActionId stronger =
      map.add_action(view_control_name(ViewControl::wind_stronger), input::ActionKind::Button);
  map.bind(stronger, Binding{Source::Key, k_key_apostrophe});
  const input::ActionId gust = map.add_action("gust", input::ActionKind::Button);
  map.bind(gust, Binding{Source::Key, k_key_g});
  return map;
}

bool default_fly_map_for(u64 hash, input::ActionMap& out) {
  for (u32 revision = k_fly_map_revision; revision >= 1; --revision) {
    input::ActionMap map = default_fly_map(revision);
    if (map.hash() == hash) {
      out = std::move(map);
      return true;
    }
  }
  return false;
}

bool resolve_fly_actions(const input::ActionMap& map, FlyActions& out, std::string* error) {
  struct Wanted {
    const char* name;
    input::ActionKind kind;
    input::ActionId* slot;
  };
  const Wanted wanted[] = {
      {"move", input::ActionKind::Axis2, &out.move},
      {"lift", input::ActionKind::Axis, &out.lift},
      {"look", input::ActionKind::Axis2, &out.look},
      {"turn", input::ActionKind::Axis2, &out.turn},
      {"fast", input::ActionKind::Button, &out.fast},
      {"slow", input::ActionKind::Button, &out.slow},
      {"capture", input::ActionKind::Button, &out.capture},
      {"marker", input::ActionKind::Button, &out.marker},
  };
  for (const Wanted& w : wanted) {
    const input::ActionId id = map.find_action(w.name);
    if (id == input::k_invalid_action || map.action_kind(id) != w.kind) {
      if (error != nullptr) {
        *error = std::string("the action map has no ") + input::action_kind_name(w.kind) +
                 " action named '" + w.name + "', which the fly camera reads";
      }
      return false;
    }
    *w.slot = id;
  }
  // The viewer's controls are optional: a map without them flies, and the keys do nothing. One
  // that has a control of the wrong kind is a mistake in the map, and is refused.
  for (u32 c = 0; c < k_view_controls; ++c) {
    const char* name = view_control_name(static_cast<ViewControl>(c));
    const input::ActionId id = map.find_action(name);
    out.controls[c] = input::k_invalid_action;
    if (id == input::k_invalid_action) continue;
    if (map.action_kind(id) != input::ActionKind::Button) {
      if (error != nullptr) {
        *error = std::string("the action map's '") + name + "' is not a button action";
      }
      return false;
    }
    out.controls[c] = id;
  }
  // The walk mode's, optional the same way: a map without them only flies.
  const struct {
    const char* name;
    input::ActionId* slot;
  } walking[] = {{"walk", &out.walk},     {"jump", &out.jump},         {"camera", &out.camera},
                 {"crouch", &out.crouch}, {"interact", &out.interact}, {"gust", &out.gust}};
  for (const auto& w : walking) {
    const input::ActionId id = map.find_action(w.name);
    *w.slot = input::k_invalid_action;
    if (id == input::k_invalid_action) continue;
    if (map.action_kind(id) != input::ActionKind::Button) {
      if (error != nullptr) {
        *error = std::string("the action map's '") + w.name + "' is not a button action";
      }
      return false;
    }
    *w.slot = id;
  }
  return true;
}

// Both moved to core/math (portable_trig.h) on 2026-11-19, unchanged, so a capability can use them
// (S35 stage 4); these names stay for engine-view's call sites and the fly integration's version.
f32 fly_atan2(f32 y, f32 x) noexcept { return portable_atan2(y, x); }

void fly_sin_cos(f32 angle, f32& sin_out, f32& cos_out) noexcept {
  portable_sin_cos(angle, sin_out, cos_out);
}

Vec3 fly_forward(const FlyState& state) noexcept {
  f32 sy = 0.0f;
  f32 cy = 0.0f;
  f32 sp = 0.0f;
  f32 cp = 0.0f;
  fly_sin_cos(state.yaw, sy, cy);
  fly_sin_cos(state.pitch, sp, cp);
  // rotate(quat(+y, yaw) * quat(+x, pitch), -z)
  return Vec3{-(cp * sy), sp, -(cp * cy)};
}

Vec3 fly_right(const FlyState& state) noexcept {
  f32 sy = 0.0f;
  f32 cy = 0.0f;
  fly_sin_cos(state.yaw, sy, cy);
  return Vec3{cy, 0.0f, -sy};  // rotate(quat(+y, yaw), +x)
}

void fly_look(FlyState& state, const input::InputState& input, const FlyActions& actions,
              const FlyParams& params) noexcept {
  const f32 dt = 1.0f / static_cast<f32>(params.tick_hz);
  // ---- orientation: a mouse says how far, a stick how fast ----
  const Vec2 look = input.delta2(actions.look);
  const Vec2 turn = input.axis2(actions.turn);
  const f32 turn_step = params.turn_rate * dt;
  // Pointer right turns right, which is a negative turn about +y; up is positive pitch.
  f32 yaw = state.yaw - (look.x * params.look + turn.x * turn_step);
  f32 pitch = state.pitch + (look.y * params.look + turn.y * turn_step);
  if (pitch > params.pitch_limit) pitch = params.pitch_limit;
  if (pitch < -params.pitch_limit) pitch = -params.pitch_limit;
  if (!(yaw >= -1.0e6f && yaw <= 1.0e6f)) yaw = 0.0f;
  while (yaw > k_pi_f)
    yaw -= k_two_pi_f;
  while (yaw < -k_pi_f)
    yaw += k_two_pi_f;
  state.yaw = yaw;
  state.pitch = pitch;
}

void fly_tick(FlyState& state, const input::InputState& input, const FlyActions& actions,
              const FlyParams& params) noexcept {
  fly_look(state, input, actions, params);
  const f32 dt = 1.0f / static_cast<f32>(params.tick_hz);

  // ---- position, along the orientation this tick ended with ----
  Vec2 move = input.axis2(actions.move);
  const f32 length2 = move.x * move.x + move.y * move.y;
  if (length2 > 1.0f) {
    // Two keys at once are a diagonal of length sqrt(2); flying faster sideways is a bug, not a
    // technique. A stick is already inside its disc and never gets here.
    const f32 inverse = 1.0f / std::sqrt(length2);
    move.x = move.x * inverse;
    move.y = move.y * inverse;
  }
  const f32 lift = input.axis(actions.lift);
  f32 speed = params.speed;
  if (input.held(actions.fast)) speed = speed * params.fast;
  if (input.held(actions.slow)) speed = speed * params.slow;
  const f32 step = speed * dt;
  const Vec3 forward = fly_forward(state);
  const Vec3 right = fly_right(state);
  // The tick's displacement in float32, the same arithmetic as ever; the sum in f64 (ADR-0053),
  // where a float32 sum 420 km out rounded a 4 mm tick away.
  const Vec3 moved{(forward.x * move.y + right.x * move.x) * step,
                   (forward.y * move.y + lift) * step,
                   (forward.z * move.y + right.z * move.x) * step};
  state.position += DVec3{moved};
}

renderer::Camera fly_view(const FlyState& state, f32 fov_y, f32 znear) noexcept {
  constexpr f64 k_reach = 100.0;
  const Vec3 forward = fly_forward(state);
  renderer::Camera camera;
  camera.position = state.position;
  camera.target = state.position + DVec3{forward} * k_reach;
  camera.fov_y = fov_y;
  camera.znear = znear;
  return camera;
}

namespace {
tunables::Float camera_boom{"view.camera.boom_m", 2.5, 0.0, 50.0,
                            "Third person (the camera action, V): metres behind the walker's eye "
                            "along the look the camera stands (--player; drawn only)"};
tunables::Float camera_boom_height{"view.camera.boom_height_m", 0.4, -5.0, 20.0,
                                   "Third person: metres above the walker's eye the camera "
                                   "stands, on top of the boom"};
// P14 (2026-11-03): the boom pulls in against the scene, and the orbit mode.
enum class BoomCollision : u32 { Pull, Off };
constexpr const char* k_collision_choices[] = {"pull", "off"};
tunables::Enum<BoomCollision> camera_collision{
    "view.camera.collision", BoomCollision::Pull, k_collision_choices,
    "Third person: pull the boom in against what stands behind the "
    "walker (a sphere cast), or off (P53's boom, which cuts through)"};
tunables::Float camera_boom_radius{"view.camera.boom_radius_m", 0.25, 0.01, 2.0,
                                   "Third person: the radius of the sphere the boom is cast with, "
                                   "metres: the near plane and a margin"};
tunables::Float camera_boom_min{"view.camera.boom_min_m", 0.3, 0.0, 50.0,
                                "Third person: the shortest the boom is pulled in to, metres"};
enum class CameraMode : u32 { Follow, Orbit };
constexpr const char* k_mode_choices[] = {"follow", "orbit"};
tunables::Enum<CameraMode> camera_mode{
    "view.camera.mode", CameraMode::Follow, k_mode_choices,
    "Walking: follow (the body faces the look) or orbit (the mouse turns "
    "the camera round the body, the keys move relative to the camera and "
    "the body turns to the way it walks); recorded in the session header"};
}  // namespace

FlyBoom fly_boom_from_tunables() noexcept {
  FlyBoom boom;
  boom.back_m = static_cast<f32>(camera_boom.get());
  boom.up_m = static_cast<f32>(camera_boom_height.get());
  boom.radius_m = static_cast<f32>(camera_boom_radius.get());
  boom.min_m = static_cast<f32>(camera_boom_min.get());
  boom.pull = camera_collision.get() == BoomCollision::Pull;
  return boom;
}

bool fly_orbit_from_tunables() { return camera_mode.get() == CameraMode::Orbit; }

f32 fly_boom_length(const FlyState& drawn, const FlyBoom& boom, const Walker* walker) noexcept {
  if (!boom.pull || walker == nullptr) return boom.back_m;
  // From the walker's eye, before the height: the point the body stands under, so whatever is
  // between the eye and the camera is what the cast meets, and the height is added at the end.
  const Vec3 back = fly_forward(drawn) * -1.0f;
  f32 free = boom.back_m;
  if (!walker->cast_boom(drawn.position, back, boom.back_m, free)) return boom.back_m;
  const f32 floor = boom.min_m < boom.back_m ? boom.min_m : boom.back_m;
  return free < floor ? floor : free;
}

renderer::Camera fly_boom_view(const FlyState& drawn, const FlyBoom& boom, f32 fov_y,
                               f32 znear) noexcept {
  const Vec3 forward = fly_forward(drawn);
  FlyState at = drawn;
  at.position = drawn.position + DVec3{forward} * -static_cast<f64>(boom.back_m) +
                DVec3{0.0, static_cast<f64>(boom.up_m), 0.0};
  return fly_view(at, fov_y, znear);
}

FlyState fly_interpolate(const FlyState& from, const FlyState& to, f32 t) noexcept {
  if (!(t > 0.0f)) return from;  // and a NaN, which is not a camera
  if (t >= 1.0f) return to;
  FlyState out;
  out.position = lerp(from.position, to.position, static_cast<f64>(t));
  out.pitch = from.pitch + (to.pitch - from.pitch) * t;
  // The yaw is kept in [-pi, pi], so a turn across the seam is a jump of nearly a whole turn in
  // the stored numbers and a few milliradians on the screen; interpolate the few milliradians.
  const auto between = [t](f32 a, f32 b) {
    f32 turn = b - a;
    if (turn > k_pi_f) turn -= k_two_pi_f;
    if (turn < -k_pi_f) turn += k_two_pi_f;
    f32 yaw = a + turn * t;
    if (yaw > k_pi_f) yaw -= k_two_pi_f;
    if (yaw < -k_pi_f) yaw += k_two_pi_f;
    return yaw;
  };
  out.yaw = between(from.yaw, to.yaw);
  out.look_yaw = between(from.look_yaw, to.look_yaw);  // an orbit session's camera (P14)
  return out;
}

FlyState fly_state_from_camera(const renderer::Camera& camera) noexcept {
  FlyState out;
  out.position = camera.position;
  // The look from the difference of two world positions, in f64 and then a float: by the origin
  // the same float the subtraction of two float32 points gave, and far out still the direction.
  const Vec3 d = narrow(camera.target - camera.position);
  const f32 length = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
  if (!(length > 0.0f)) return out;
  const f32 y = d.y / length;
  out.pitch = std::asin(y < -1.0f ? -1.0f : (y > 1.0f ? 1.0f : y));
  // forward = (-cos p sin yaw, sin p, -cos p cos yaw)
  out.yaw = std::atan2(-d.x, -d.z);
  return out;
}

// ---- the session header ----------------------------------------------------------------------

JsonValue session_to_json(const SessionHeader& header) {
  JsonValue out = JsonValue::object();
  out.set("format", k_session_format);
  out.set("version", static_cast<u64>(header.version));
  out.set("recorded_by", header.recorded_by);
  JsonValue engine = JsonValue::object();
  engine.set("commit", header.engine_commit);
  engine.set("dirty", header.engine_dirty);
  out.set("engine", std::move(engine));
  JsonValue scene = JsonValue::object();
  scene.set("scene", header.scene);
  scene.set("mesh", header.mesh);
  scene.set("procedural", header.procedural);
  scene.set("grid", static_cast<u64>(header.grid));
  scene.set("grid_instances", static_cast<u64>(header.grid_instances));
  out.set("scene", std::move(scene));
  out.set("start", state_json(header.start));
  JsonValue camera = JsonValue::object();
  camera.set("fov_y", JsonValue(header.fov_y));
  camera.set("znear", JsonValue(header.znear));
  out.set("camera", std::move(camera));
  JsonValue fly = JsonValue::object();
  fly.set("tick_hz", static_cast<u64>(header.params.tick_hz));
  fly.set("speed", JsonValue(header.params.speed));
  fly.set("fast", JsonValue(header.params.fast));
  fly.set("slow", JsonValue(header.params.slow));
  fly.set("look", JsonValue(header.params.look));
  fly.set("turn_rate", JsonValue(header.params.turn_rate));
  fly.set("pitch_limit", JsonValue(header.params.pitch_limit));
  out.set("fly", std::move(fly));
  out.set("ticks", header.ticks);
  if (header.has_walk) {
    JsonValue walk = walk_params_to_json(header.walk);
    walk.set("start_walking", header.walking);
    // The ticks each jump waited for its ground (W239), in order: what a replay lands them after.
    if (header.has_landings) {
      JsonValue landings = JsonValue::array();
      for (const u32 ticks : header.landings)
        landings.push_back(JsonValue(static_cast<u64>(ticks)));
      walk.set("landings", std::move(landings));
    }
    // The runs of ticks the walker was held (W200), in order: what a replay holds on.
    if (header.has_holds) {
      JsonValue holds = JsonValue::array();
      for (const HoldRun& run : header.holds) {
        JsonValue pair = JsonValue::array();
        pair.push_back(JsonValue(run.tick));
        pair.push_back(JsonValue(static_cast<u64>(run.ticks)));
        holds.push_back(std::move(pair));
      }
      walk.set("holds", std::move(holds));
    }
    out.set("walk", std::move(walk));
  }
  if (header.has_game) {
    JsonValue game = JsonValue::object();
    game.set("module", header.game_module);
    game.set("build", static_cast<u64>(header.game_build));
    if (header.game_restored.is_object()) game.set("restored", header.game_restored);
    if (header.game_release_tick != 0) game.set("release_tick", header.game_release_tick);
    if (header.game_accumulation.is_object()) game.set("accumulation", header.game_accumulation);
    out.set("game", std::move(game));
  }
  if (header.has_clock) {
    JsonValue clock = JsonValue::object();
    clock.set("sun_rate", header.sun_rate);
    clock.set("day_length_s", header.sun_rate > 0.0 ? 86'400.0 / header.sun_rate : 0.0);
    clock.set("world_rate", header.world_rate);
    clock.set("time_rate", header.time_rate);
    if (header.time_of_day_h >= 0.0) clock.set("time_of_day", header.time_of_day_h);
    out.set("clock", std::move(clock));
  }
  if (header.orbit) {
    JsonValue orbit = JsonValue::object();
    orbit.set("turn_rate_deg_s", JsonValue(header.turn_rate_deg_s));
    out.set("orbit", std::move(orbit));
  }
  if (header.has_wind) {
    JsonValue wind = JsonValue::object();
    wind.set("roughness_m", JsonValue(header.wind_roughness_m));
    wind.set("mean_m_s", JsonValue(header.wind_mean_m_s));
    wind.set("to_deg", JsonValue(header.wind_to_deg));
    out.set("wind", std::move(wind));
  }
  if (header.has_ground) {
    JsonValue ground = JsonValue::object();
    ground.set("steps", std::string(header.ground_behind ? "behind" : "waited"));
    out.set("ground", std::move(ground));
  }
  return out;
}

bool session_from_json(const JsonValue& value, SessionHeader& out, std::string* error) {
  auto fail = [&](const std::string& why) {
    if (error != nullptr) *error = "session header: " + why;
    return false;
  };
  if (!value.is_object()) {
    return fail(
        "the log carries no session block; it was not recorded by engine-view --record-input");
  }
  std::string format;
  if (!read_string(value, "format", format) || format != k_session_format) {
    return fail(std::string("the session block is not an ") + k_session_format + " block");
  }
  SessionHeader h;
  if (!read_u32(value, "version", h.version)) return fail("no version");
  // Version 1 is version 2 with float32 positions: its numbers read as the same doubles, and it
  // flies under version 2's arithmetic, its trajectory hash not comparable (fly_camera.h).
  if (h.version != k_fly_version && h.version != k_fly_version_f32) {
    return fail("recorded with fly camera integration version " + std::to_string(h.version) +
                ", and this engine-view integrates version " + std::to_string(k_fly_version) +
                " (and reads version " + std::to_string(k_fly_version_f32) +
                "); a trajectory from another version would go somewhere else without saying so, "
                "so the log is refused rather than misread");
  }
  (void)read_string(value, "recorded_by", h.recorded_by);
  if (const JsonValue* engine = value.find("engine"); engine != nullptr && engine->is_object()) {
    (void)read_string(*engine, "commit", h.engine_commit);
    if (const JsonValue* dirty = engine->find("dirty"); dirty != nullptr) {
      (void)dirty->get_bool(h.engine_dirty);
    }
  }
  const JsonValue* scene = value.find("scene");
  if (scene == nullptr || !scene->is_object() || !read_string(*scene, "scene", h.scene) ||
      !read_string(*scene, "mesh", h.mesh) || !read_string(*scene, "procedural", h.procedural) ||
      !read_u32(*scene, "grid", h.grid) || !read_u32(*scene, "grid_instances", h.grid_instances)) {
    return fail("'scene' is missing a field");
  }
  const JsonValue* start = value.find("start");
  if (start == nullptr || !read_state(*start, h.start)) {
    return fail("'start' is not a camera in the world (three numbers within " +
                std::to_string(static_cast<i64>(k_world_extent_m)) + " m, a yaw and a pitch)");
  }
  const JsonValue* camera = value.find("camera");
  if (camera == nullptr || !camera->is_object() || !read_f32(*camera, "fov_y", h.fov_y) ||
      !read_f32(*camera, "znear", h.znear)) {
    return fail("'camera' is missing its field of view or near plane");
  }
  const JsonValue* fly = value.find("fly");
  if (fly == nullptr || !fly->is_object() || !read_u32(*fly, "tick_hz", h.params.tick_hz) ||
      !read_f32(*fly, "speed", h.params.speed) || !read_f32(*fly, "fast", h.params.fast) ||
      !read_f32(*fly, "slow", h.params.slow) || !read_f32(*fly, "look", h.params.look) ||
      !read_f32(*fly, "turn_rate", h.params.turn_rate) ||
      !read_f32(*fly, "pitch_limit", h.params.pitch_limit)) {
    return fail("'fly' is missing a parameter");
  }
  if (h.params.tick_hz == 0 || h.params.tick_hz > 100000) return fail("'tick_hz' is out of range");
  const JsonValue* ticks = value.find("ticks");
  if (ticks == nullptr || !ticks->get_u64(h.ticks)) return fail("no 'ticks'");
  // The walk block, from 2026-09-28: absent in every session recorded before, which start flying
  // with the defaults and whose maps cannot walk. Present, it must be one this build walks by.
  if (const JsonValue* walk = value.find("walk"); walk != nullptr) {
    std::string why;
    if (!walk_params_from_json(*walk, h.walk, &why)) {
      if (error != nullptr) *error = why;
      return false;
    }
    const JsonValue* start_walking = walk->find("start_walking");
    if (start_walking == nullptr || !start_walking->get_bool(h.walking)) {
      return fail("the walk block does not say whether the session starts walking");
    }
    // The recorded landings (W239): absent, a replay decides each jump's tick as a live session.
    if (const JsonValue* landings = walk->find("landings"); landings != nullptr) {
      if (!landings->is_array()) return fail("the walk block's landings are not a list of ticks");
      for (usize k = 0; k < landings->size(); ++k) {
        u64 waited = 0;
        if (!(*landings)[k].get_u64(waited) || waited > 0xFFFFFFFFull)
          return fail("the walk block's landings are not a list of ticks");
        h.landings.push_back(static_cast<u32>(waited));
      }
      h.has_landings = true;
    }
    // The recorded holds (W200): runs in order, none empty and none over another, since a replay
    // walks the list once. Without the bound they were made under they are no recording of ours.
    if (const JsonValue* holds = walk->find("holds"); holds != nullptr) {
      const char* wrong = "the walk block's holds are not runs of ticks in order";
      if (!holds->is_array()) return fail(wrong);
      if (!(h.walk.hold_s > 0.0f)) return fail("the walk block has holds and no hold_s");
      u64 after = 0;
      for (usize k = 0; k < holds->size(); ++k) {
        const JsonValue& pair = (*holds)[k];
        u64 tick = 0;
        u64 held_ticks = 0;
        if (!pair.is_array() || pair.size() != 2 || !pair[0].get_u64(tick) ||
            !pair[1].get_u64(held_ticks) || tick < after || held_ticks == 0 ||
            held_ticks > 0xFFFFFFFFull || tick > ~u64{0} - held_ticks)
          return fail(wrong);
        after = tick + held_ticks;
        h.holds.push_back(HoldRun{tick, static_cast<u32>(held_ticks)});
      }
      h.has_holds = true;
    }
    h.has_walk = true;
  }
  // The game block, from 2026-10-17: the module whose calls the recording's walk may depend on.
  if (const JsonValue* game = value.find("game"); game != nullptr) {
    if (!game->is_object() || !read_string(*game, "module", h.game_module) ||
        !read_u32(*game, "build", h.game_build)) {
      return fail("the game block does not name its module and build");
    }
    h.has_game = true;
    // What the session restored before its first tick (2026-10-18); absent: it started fresh.
    if (const JsonValue* restored = game->find("restored"); restored != nullptr) {
      if (!restored->is_object()) return fail("the game block's restored state is not an object");
      h.game_restored = *restored;
    }
    if (const JsonValue* release = game->find("release_tick"); release != nullptr) {
      if (!release->get_u64(h.game_release_tick))
        return fail("the game block's release_tick is not a tick");
    }
    if (const JsonValue* said = game->find("accumulation"); said != nullptr) {  // R496
      if (!said->is_object()) return fail("the game block's accumulation is not an object");
      h.game_accumulation = *said;
    }
  }
  // The clock block, from 2026-10-20 (R88): the rates the session ran on. Absent: the flags'.
  if (const JsonValue* clock = value.find("clock"); clock != nullptr) {
    const auto rate = [&](const char* key, f64& to) {
      const JsonValue* f = clock->find(key);
      return f != nullptr && f->get_f64(to) && std::isfinite(to) && to >= 0.0;
    };
    if (!clock->is_object() || !rate("sun_rate", h.sun_rate) || !rate("world_rate", h.world_rate) ||
        !rate("time_rate", h.time_rate)) {
      return fail("the clock block does not give its sun, world and time-lapse rates");
    }
    if (const JsonValue* hour = clock->find("time_of_day"); hour != nullptr) {
      if (!hour->get_f64(h.time_of_day_h) || !(h.time_of_day_h >= 0.0 && h.time_of_day_h < 24.0))
        return fail("the clock block's time_of_day is not an hour");
    }
    h.has_clock = true;
  }
  // The orbit block, from 2026-11-03 (P14): the camera's mode. Absent: `follow`.
  if (const JsonValue* orbit = value.find("orbit"); orbit != nullptr) {
    if (!orbit->is_object() || !read_f32(*orbit, "turn_rate_deg_s", h.turn_rate_deg_s) ||
        !(h.turn_rate_deg_s > 0.0f)) {
      return fail("the orbit block does not give a turn rate above zero");
    }
    h.orbit = true;
  }
  // The wind block, from 2026-11-20 (W151): the live wind's start. Absent: unset, grassland's z0.
  if (const JsonValue* wind = value.find("wind"); wind != nullptr) {
    const JsonValue* z0 = wind->is_object() ? wind->find("roughness_m") : nullptr;
    const JsonValue* mean = wind->is_object() ? wind->find("mean_m_s") : nullptr;
    const JsonValue* to = wind->is_object() ? wind->find("to_deg") : nullptr;
    if (z0 == nullptr || !z0->get_f64(h.wind_roughness_m) || !(h.wind_roughness_m > 0.0) ||
        mean == nullptr || !mean->get_f64(h.wind_mean_m_s) || to == nullptr ||
        !to->get_f64(h.wind_to_deg)) {
      return fail("the wind block does not give its roughness, its mean and its direction");
    }
    h.has_wind = true;
  }
  // The ground block, from 2026-12-03 (W247): how the session stepped its ground's rebuilds.
  // Absent: as every replay before it, waiting offscreen.
  if (const JsonValue* ground = value.find("ground"); ground != nullptr) {
    std::string steps;
    if (!ground->is_object() || !read_string(*ground, "steps", steps) ||
        (steps != "behind" && steps != "waited")) {
      return fail("the ground block does not say \"behind\" or \"waited\" for its steps");
    }
    h.has_ground = true;
    h.ground_behind = steps == "behind";
  }
  out = std::move(h);
  return true;
}

bool run_journal_to(SessionHeader& header, u64 through) {
  header.ticks = std::max(header.ticks, through);
  if (!header.has_holds) return false;
  header.has_holds = false;
  header.holds.clear();
  header.has_landings = false;
  header.landings.clear();
  return true;
}

// ---- the trajectory ----------------------------------------------------------------------------

u64 hash_fly_state(u64 seed, const FlyState& state) noexcept {
  u64 h = hash_combine(seed, bits64(state.position.x));
  h = hash_combine(h, bits64(state.position.y));
  h = hash_combine(h, bits64(state.position.z));
  h = hash_combine(h, bits(state.yaw));
  return hash_combine(h, bits(state.pitch));
}

u64 trajectory_seed(const FlyState& start) noexcept {
  return hash_fly_state(hash_combine(k_hash_seed, k_fly_version), start);
}

JsonValue trajectory_to_json(const Trajectory& trajectory, u32 tick_hz, bool look_yaw) {
  const auto state = [look_yaw](const FlyState& s) {
    JsonValue o = state_json(s);
    if (look_yaw) o.set("look_yaw", static_cast<f64>(s.look_yaw));  // the orbit's camera (P14)
    return o;
  };
  JsonValue out = JsonValue::object();
  out.set("format", k_trajectory_format);
  out.set("version", static_cast<u64>(k_fly_version));
  out.set("tick_hz", static_cast<u64>(tick_hz));
  out.set("ticks", trajectory.ticks);
  out.set("hash", hex16(trajectory.hash));
  out.set("last", state(trajectory.last));
  JsonValue markers = JsonValue::array();
  for (const FlyMarker& marker : trajectory.markers) {
    JsonValue m = state(marker.state);
    m.set("tick", marker.tick);
    markers.push_back(std::move(m));
  }
  out.set("markers", std::move(markers));
  return out;
}

// ---- the session -------------------------------------------------------------------------------

bool FlySession::start(const input::ActionMap& map, const SessionHeader& header,
                       std::string* error) {
  if (!resolve_fly_actions(map, actions_, error)) return false;
  if (header.params.tick_hz == 0) {
    if (error != nullptr) *error = "the fly camera needs a tick rate above zero";
    return false;
  }
  input_.set_map(map);
  header_ = header;
  state_ = header.start;
  state_.look_yaw = state_.yaw;  // the camera starts where the body faces (P14)
  previous_ = state_;
  tick_ = SimTick{0};
  trajectory_ = Trajectory{};
  trajectory_.hash = trajectory_seed(state_);
  trajectory_.last = state_;
  capture_presses_ = 0;
  for (u32& presses : control_presses_)
    presses = 0;
  walking_ = false;
  mode_changes_ = 0;
  third_person_ = false;
  camera_toggles_ = 0;
  third_person_ticks_ = 0;
  turn_limited_ticks_ = 0;
  teleport_pending_ = false;
  teleports_ = 0;
  teleports_refused_ = 0;
  teleports_asked_ = 0;
  watch_teleport(0);
  // **A jump waits for its ground** (W239): the header's bound in ticks (0 lands at once), and
  // either the recording's ticks to land after or, live, a list this session records into.
  landing_ = Landing{};
  next_landing_ = 0;
  // A bound of the header's in ticks: 0 for none, and at least one above it.
  const auto bound_ticks = [&](f32 seconds) -> u32 {
    if (!header.has_walk || !(seconds > 0.0f)) return 0;
    const f64 ticks =
        std::ceil(static_cast<f64>(seconds) * static_cast<f64>(header.params.tick_hz));
    return ticks < 1.0 ? 1u : ticks > 1.0e9 ? 1'000'000'000u : static_cast<u32>(ticks);
  };
  // **The walker held, not the frame** (W200): its bound, the recording's runs to hold on or, live,
  // a list with room for the session's, and a jump's wait at least as long, since under a hold it
  // waits for its collision ring as well.
  hold_most_ = bound_ticks(header.walk.hold_s);
  hold_recorded_ = header.has_holds;
  hold_spent_ = false;
  next_hold_ = 0;
  if (!hold_recorded_ && hold_most_ > 0) {
    header_.has_holds = true;
    header_.holds.clear();
    header_.holds.reserve(k_hold_runs);
  }
  landing_most_ = std::max(bound_ticks(header.walk.landing_s), hold_most_);
  landing_recorded_ = header.has_landings;
  if (!landing_recorded_ && landing_most_ > 0) {
    header_.has_landings = true;
    header_.landings.clear();
  }
  wind_.start(header.wind_roughness_m, header.wind_mean_m_s, header.wind_to_deg);
  // A session that starts walking (`--walk`) stands on the ground under its start camera before
  // its first tick: the camera it starts from is the eye, and the trajectory's seed stays the
  // header's start, so a replay seeds the same chain and drops the walker the same way.
  if (header.walking && can_walk()) {
    // On a scene with no terrain a start over nothing is refused, and a collision that cannot be
    // made leaves no walker: either way the session flies (W303). Over a terrain both hold.
    state_.position = walker_->drop(state_.position);
    walking_ = walker_->player() && !walker_->refused();
    previous_ = state_;
    trajectory_.last = state_;
  }
  return true;
}

bool FlySession::can_walk() const noexcept { return walker_ != nullptr && walker_->available(); }

// ---- a jump waiting for its ground (W239; tileset.md, "A jump waits for its ground") ----------

void FlySession::begin_landing(const Landing& landing, u64 since, u64 now) {
  landing_ = landing;
  landing_.pending = true;
  landing_.since = since;
  bool resident = true;
  const u64 waited = now - since;
  if (landing_due(waited, resident)) land(waited, resident);
}

// Whether the jump lands now, `waited` ticks after it was asked for: at once with no bound; the
// recording's tick in a replay of one; else when its ground is resident or the bound has come.
// `resident` says which, for the counters. The walker is asked every tick the jump waits, which
// keeps the landing posted to its read-ahead, recorded or not. In a session that holds (W200) the
// jump waits for its collision ring's builds too, handed over from the tick it was asked for.
bool FlySession::landing_due(u64 waited, bool& resident) {
  if (landing_most_ == 0 && !landing_recorded_) {
    resident = true;
    return true;
  }
  resident = walker_->landing_ready(landing_.at);
  const bool built = hold_most_ == 0 || walker_->ring_ahead(landing_.at);
  if (landing_recorded_) {
    // The recorded wait; or, for a jump the recording forgot (`k_landing_never`) or ended with
    // still waiting (no entry left), the bound, which that forget or that end came before.
    if (next_landing_ < header_.landings.size() &&
        header_.landings[next_landing_] != k_landing_never)
      return waited >= header_.landings[next_landing_];
    return waited >= landing_most_;
  }
  if (resident && built) return true;
  if (waited < landing_most_) return false;
  if (!built) walker_->note_hold_expired();
  return true;
}

// ---- the walker held, not the frame (W200; scene_collision.md, "The walker held, not the frame")

// Asked once a walking tick, before its step. A held tick is a tick like any other: the look
// turned, the clocks run and the module asked, the walker where it was.
bool FlySession::hold_due(u64 tick, WalkHold& why) {
  // A teleport waiting while the walk goes on (a drop waits flying): the ticks its landing records.
  if (landing_.pending) {
    why = WalkHold::landing;
    return true;
  }
  Vector<HoldRun>& holds = header_.holds;
  if (hold_recorded_) {
    // The recording's ticks and no others: a build it did not hold for is waited for in the step.
    while (next_hold_ < holds.size() && tick >= holds[next_hold_].tick + holds[next_hold_].ticks)
      ++next_hold_;
    if (next_hold_ >= holds.size() || tick < holds[next_hold_].tick) return false;
    why = tick == holds[next_hold_].tick ? WalkHold::first : WalkHold::goes_on;
    return true;
  }
  if (walker_->step_ready()) {
    hold_spent_ = false;
    return false;
  }
  if (hold_spent_) return false;
  const bool goes_on = !holds.empty() && holds.back().tick + holds.back().ticks == tick;
  if (goes_on && holds.back().ticks >= hold_most_) {
    // The bound: this step builds what is missing or waits for it, as every step did before holds,
    // and so does each after it until the ring is whole, so one wait is never followed by another.
    hold_spent_ = true;
    walker_->note_hold_expired();
    return false;
  }
  if (!goes_on) {
    if (holds.size() >= k_hold_runs) return false;
    holds.push_back(HoldRun{tick, 0});
  }
  ++holds.back().ticks;
  why = goes_on ? WalkHold::goes_on : WalkHold::first;
  return true;
}

// A jump that will not land: a drop forgotten by a second press of `walk`, or a teleport taken as
// a flight's because the walk was left. A live session records it (`k_landing_never`), so that a
// replay's later jumps each read their own entry, and the landing's tiles are let go.
void FlySession::forget_landing() {
  landing_.pending = false;
  if (!landing_recorded_ && landing_most_ > 0) header_.landings.push_back(k_landing_never);
  ++next_landing_;
  walker_->forget_landing();
}

void FlySession::land(u64 waited, bool resident) {
  landing_.pending = false;
  const u32 ticks = waited >= k_landing_never ? k_landing_never - 1u : static_cast<u32>(waited);
  if (!landing_recorded_ && landing_most_ > 0) header_.landings.push_back(ticks);
  ++next_landing_;
  walker_->note_landing(ticks, resident);
  if (landing_.teleport) {
    const WorldPos landed = walker_->teleport(landing_.at);
    // **A teleport over nothing is no teleport** (W310; apps.md, "A scene with no terrain"): the
    // walker stands where it stood, so the camera keeps its place, heading and pitch, the frame
    // does not cut, and the session counts none (the walker's summary counts the refusal). The
    // landing's tick above is still recorded, so a replay reads the same entries. The refusal is
    // counted beside the teleports (W353), and each end is told of the request that asked, which
    // is what answers a door's write and no other's (W354).
    if (walker_->refused()) {
      ++teleports_refused_;
      end_teleport(landing_.number, TeleportEnd::refused);
      return;
    }
    ++teleports_;
    end_teleport(landing_.number, TeleportEnd::landed);
    teleport_view(landing_.heading, landing_.pitch);
    state_.position = landed;
    previous_ = state_;  // the frame cuts to the new place rather than smearing across
  } else {
    state_.position = walker_->drop(landing_.at);
    // Nothing under it, or no collision to be made (W303): flying on.
    walking_ = walker_->player() && !walker_->refused();
  }
}

void FlySession::teleport_view(f32 heading, f32 pitch) noexcept {
  const f32 limit = header_.params.pitch_limit;
  state_.yaw = heading;
  state_.look_yaw = heading;  // an orbit's camera cuts behind the heading
  state_.pitch = pitch > limit ? limit : pitch < -limit ? -limit : pitch;
}

f32 FlySession::eye_height() const noexcept {
  return walker_ != nullptr ? walker_->eye_height() : header_.walk.eye_height;
}

void FlySession::set_walk_scale(f32 speed, f32 sprint) noexcept {
  if (walker_ != nullptr) walker_->set_speed_scale(speed, sprint);
}

void FlySession::on_tick(void* user, SimTick tick, const input::InputState& state) {
  FlySession& self = *static_cast<FlySession*>(user);
  self.previous_ = self.state_;
  // **A jump waiting for its ground** (W239): taken at the head of the tick it is due on, so the
  // tick goes on as the one a press or a request landed on at once would.
  if (self.landing_.pending) {
    bool resident = true;
    const u64 waited = tick.value - self.landing_.since;
    if (self.landing_due(waited, resident)) self.land(waited, resident);
  }
  // **Flying or walking** (walk.h). `walk` switches at the tick it was pressed on: onto the ground
  // under the camera, or off it with the camera where it is. Walking, the look is the flight's and
  // the walker moves the camera, the eye at its eye height; flying, the tick is the flight's alone.
  // The drop lands when its ground is here (W239: at once, or a few ticks later); a press before
  // it has forgets it, and the session flies on.
  const input::ActionId walk = self.actions_.walk;
  if (walk != input::k_invalid_action && state.pressed(walk) && self.can_walk()) {
    ++self.mode_changes_;
    if (self.landing_.pending && !self.landing_.teleport) {
      self.forget_landing();
    } else if (!self.walking_) {
      Landing drop;
      drop.at = self.state_.position;
      self.begin_landing(drop, tick.value, tick.value);
    } else {
      self.walking_ = false;
      self.state_.yaw = self.state_.look_yaw;  // an orbit's flight goes on along the camera's look
      // A game's teleport still waiting lands as a flight's does, at once: no ground to wait for.
      if (self.landing_.pending) {
        self.forget_landing();
        ++self.teleports_;
        self.end_teleport(self.landing_.number, TeleportEnd::landed);
        self.teleport_view(self.landing_.heading, self.landing_.pitch);
        self.state_.position = self.landing_.at;
        self.previous_ = self.state_;
      }
    }
  }
  const bool orbit = self.header_.orbit;
  // **A tick the walker is held on** (W200): below, everything but its step and the body's turn.
  WalkHold why{};
  const bool held = self.walking_ && self.hold_most_ != 0 && self.hold_due(tick.value, why);
  if (self.walking_ && orbit) {
    // **The orbit mode** (P14; apps.md "Third person"): the mouse turns the camera (`look_yaw`,
    // and the pitch as ever); the keys are read relative to the camera's yaw, so the walker is fed
    // the camera's yaw and walks the way the keys point by `walk.*`'s own arithmetic; the body's
    // heading (`yaw`) turns toward that way at the header's rate, and keeps its last value while
    // nothing is pressed, so the camera orbits a standing body.
    FlyState look = self.state_;
    look.yaw = self.state_.look_yaw;
    fly_look(look, state, self.actions_, self.header_.params);
    self.state_.look_yaw = look.yaw;
    self.state_.pitch = look.pitch;
    WalkInput in;
    in.move = state.axis2(self.actions_.move);
    in.yaw = look.yaw;
    in.sprint = state.held(self.actions_.fast);
    in.jump = self.actions_.jump != input::k_invalid_action && state.pressed(self.actions_.jump);
    in.crouch = self.actions_.crouch != input::k_invalid_action && state.held(self.actions_.crouch);
    in.interact =
        self.actions_.interact != input::k_invalid_action && state.pressed(self.actions_.interact);
    self.state_.position = held ? self.walker_->hold_still(why) : self.walker_->step(in);
    f32 target = 0.0f;
    if (!held && walk_move_heading(in.move, look.yaw, target)) {
      constexpr f32 k_deg = 0.0174532925f;
      const f32 step =
          self.header_.turn_rate_deg_s * k_deg / static_cast<f32>(self.header_.params.tick_hz);
      const f32 turned = walk_turn_toward(self.state_.yaw, target, step);
      if (turned != target) ++self.turn_limited_ticks_;
      self.state_.yaw = turned;
    }
  } else if (self.walking_) {
    fly_look(self.state_, state, self.actions_, self.header_.params);
    WalkInput in;
    in.move = state.axis2(self.actions_.move);
    in.yaw = self.state_.yaw;
    in.sprint = state.held(self.actions_.fast);
    in.jump = self.actions_.jump != input::k_invalid_action && state.pressed(self.actions_.jump);
    // Crouching (P54): held, on the map's seventh revision; an earlier map's walk never crouches.
    in.crouch = self.actions_.crouch != input::k_invalid_action && state.held(self.actions_.crouch);
    in.interact =
        self.actions_.interact != input::k_invalid_action && state.pressed(self.actions_.interact);
    self.state_.position = held ? self.walker_->hold_still(why) : self.walker_->step(in);
    self.state_.look_yaw = self.state_.yaw;
  } else if (self.landing_.pending) {
    // **A drop waiting for its ground** (W239): the camera holds where `walk` was pressed and only
    // looks about, and the ground and placements under it are read and built ahead there.
    fly_look(self.state_, state, self.actions_, self.header_.params);
    self.state_.look_yaw = self.state_.yaw;
    self.walker_->look_ahead(self.landing_.at);
  } else {
    fly_tick(self.state_, state, self.actions_, self.header_.params);
    self.state_.look_yaw = self.state_.yaw;
    // The ground and placements under the camera built ahead, so that walking here starts on
    // tiles already made (walk.h, `look_ahead`); nothing of the flight depends on it.
    if (self.can_walk()) self.walker_->look_ahead(self.state_.position);
  }
  // **First person or third person** (P53): `camera` switches at the tick it was pressed on, and
  // only while the session walks. Nothing above or below reads the mode — the camera is drawn, not
  // simulated — so the state and the hash are the same in both, and a replay of the recorded
  // presses reaches the same mode at the same ticks.
  const input::ActionId camera = self.actions_.camera;
  if (camera != input::k_invalid_action && state.pressed(camera) && self.walking_) {
    self.third_person_ = !self.third_person_;
    ++self.camera_toggles_;
  }
  if (self.walking_ && self.third_person_) ++self.third_person_ticks_;
  self.tick_ = tick;
  // The capture and view-control presses are counted before the observer runs, so the game runner
  // reads this tick's presses (its sun ladder steps at the tick a key was pressed on, as the
  // window's does); the counts are input bookkeeping and depend on nothing the tick computes.
  if (state.pressed(self.actions_.capture)) ++self.capture_presses_;
  for (u32 c = 0; c < k_view_controls; ++c) {
    const input::ActionId id = self.actions_.controls[c];
    if (id != input::k_invalid_action && state.pressed(id)) ++self.control_presses_[c];
  }
  // **The live wind** (W151; wind_controls.h), at the tick its keys were pressed and held on: the
  // steps first, then the gust's envelope over the tick, both before the observer so a module
  // reads this tick's wind. A map before revision 8 binds none of them, and the wind stays unset.
  const u32 weaker = static_cast<u32>(ViewControl::wind_weaker);
  const u32 stronger = static_cast<u32>(ViewControl::wind_stronger);
  if (self.actions_.controls[weaker] != input::k_invalid_action &&
      state.pressed(self.actions_.controls[weaker]))
    (void)self.wind_.step(false);
  if (self.actions_.controls[stronger] != input::k_invalid_action &&
      state.pressed(self.actions_.controls[stronger]))
    (void)self.wind_.step(true);
  self.wind_.tick(1.0 / static_cast<f64>(self.header_.params.tick_hz),
                  self.actions_.gust != input::k_invalid_action && state.held(self.actions_.gust));
  // The observer — the game runner — sees this tick's camera and mode, and may ask for a teleport
  // or a walk scale (above); the teleport lands now, inside the tick, so the chain below hashes
  // where the tick ended. A session with no observer, or one that asks nothing, is untouched.
  if (self.observer_ != nullptr) self.observer_(self.observer_user_, self, state);
  if (self.teleport_pending_) {
    self.teleport_pending_ = false;
    if (self.walking_ && self.can_walk()) {
      // A walker's teleport lands when its ground is here (W239); a second request while one
      // waits moves where it lands and keeps when it was first asked: the first is replaced.
      if (self.landing_.pending) self.end_teleport(self.landing_.number, TeleportEnd::replaced);
      Landing teleport;
      teleport.teleport = true;
      teleport.number = self.teleports_asked_;
      teleport.at = self.teleport_position_;
      teleport.heading = self.teleport_heading_;
      teleport.pitch = self.teleport_pitch_;
      self.begin_landing(teleport, self.landing_.pending ? self.landing_.since : tick.value,
                         tick.value);
    } else {
      ++self.teleports_;
      self.end_teleport(self.teleports_asked_, TeleportEnd::landed);
      self.teleport_view(self.teleport_heading_, self.teleport_pitch_);
      self.state_.position = self.teleport_position_;
      self.previous_ = self.state_;  // the frame cuts to the new place rather than smearing across
      // A drop still waiting lands under the camera's new place.
      if (self.landing_.pending) self.landing_.at = self.state_.position;
    }
  }
  self.trajectory_.ticks = tick.value;
  self.trajectory_.hash = hash_fly_state(self.trajectory_.hash, self.state_);
  // A walking tick is marked in the chain, so a walk and a flight that happened to reach the same
  // camera still hash apart; a session that never walks hashes as it always did.
  if (self.walking_) self.trajectory_.hash = hash_combine(self.trajectory_.hash, 0x57414c4bull);
  // An orbit session's camera is its own state (P14): its yaw joins the chain, so two orbits that
  // walked alike and looked apart hash apart. A follow session hashes as it always did.
  if (orbit)
    self.trajectory_.hash = hash_combine(self.trajectory_.hash, bits(self.state_.look_yaw));
  self.trajectory_.last = self.state_;
  if (state.pressed(self.actions_.marker)) {
    self.trajectory_.markers.push_back(
        FlyMarker{tick.value, self.state_, self.walking_ && self.third_person_});
  }
}

u32 FlySession::run(std::span<const input::RawEvent> events, u32 cursor, SimTick to) {
  return input::feed_ticks(input_, events, cursor, next(), to,
                           input::ReplayOptions{&FlySession::on_tick, this});
}

}  // namespace engine::view
