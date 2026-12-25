#include "game_runner.h"

#include "time_controls.h"
#include "walk.h"

#include <core/json/json.h>
#include <core/schema/json_reflect.h>
#include <core/time/time.h>
#include <domain/gfx/display.h>
#include <foundation/hotload/module_host.h>
#include <foundation/image/decode.h>
#include <foundation/io/vfs.h>
#include <systems/renderer/clocks.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <schemas/game_tick.h>
#include <string>

namespace engine::view {

namespace {

constexpr const char* k_state_format = "engine.game.state";

void copy_text(char* out, u32 capacity, std::string_view text) noexcept {
  const usize n = text.size() < capacity - 1 ? text.size() : capacity - 1;
  if (n > 0) std::memcpy(out, text.data(), n);
  out[n] = '\0';
}

}  // namespace

// ---- the HUD -----------------------------------------------------------------------------------

void GameHud::clear() noexcept {
  for (Line& l : lines) {
    l.set = false;
    l.text[0] = '\0';
  }
  meter_count = 0;
}

void GameHud::clear_all() noexcept {
  clear();
  element_count = 0;
}

bool GameHud::stack_empty() const noexcept {
  if (meter_count > 0) return false;
  for (const Line& l : lines) {
    if (l.set) return false;
  }
  return true;
}

bool GameHud::empty() const noexcept {
  if (!stack_empty()) return false;
  for (u32 e = 0; e < element_count; ++e) {
    if (elements[e].visible) return false;
  }
  return true;
}

const GameHud::Element* GameHud::find_element(u32 id) const noexcept {
  for (u32 e = 0; e < element_count; ++e) {
    if (elements[e].id == id) return &elements[e];
  }
  return nullptr;
}

hotload::Result GameHud::set_element(const hotload::HudElement& in, u64 said) noexcept {
  Element* slot = nullptr;
  for (u32 e = 0; e < element_count && slot == nullptr; ++e) {
    if (elements[e].id == in.id) slot = &elements[e];
  }
  if (slot == nullptr) {
    if (element_count >= k_elements) return hotload::Result::OutOfRange;
    slot = &elements[element_count++];
  }
  *slot = Element{};
  slot->kind = Kind::Text;
  slot->id = in.id;
  slot->anchor = in.anchor;
  slot->align = in.align;
  slot->offset_px[0] = in.offset_px[0];
  slot->offset_px[1] = in.offset_px[1];
  slot->size_px = in.size_px;
  slot->outline_px = in.outline_px;
  std::memcpy(slot->color, in.color, 4);
  std::memcpy(slot->outline_color, in.outline_color, 4);
  slot->panel = in.panel;
  std::memcpy(slot->panel_color, in.panel_color, 4);
  slot->panel_padding_px = in.panel_padding_px;
  slot->visible = in.visible != 0;
  slot->tick = said;
  // ABI 6's fields, which the host left at their defaults for an older module's element.
  slot->font = in.font;
  slot->letter_spacing_px = in.letter_spacing_px;
  slot->shadow_offset_px[0] = in.shadow_offset_px[0];
  slot->shadow_offset_px[1] = in.shadow_offset_px[1];
  std::memcpy(slot->shadow_color, in.shadow_color, 4);
  // The text, cut at a character boundary when it is longer than the slot: a UTF-8 continuation
  // byte (10xxxxxx) is never left at the end without its lead.
  usize n = in.text != nullptr ? static_cast<usize>(in.text_length) : 0u;
  if (n > k_element_chars - 1) {
    n = k_element_chars - 1;
    while (n > 0 && (static_cast<u8>(in.text[n]) & 0xC0u) == 0x80u)
      --n;
  }
  if (n > 0) std::memcpy(slot->text, in.text, n);
  slot->text[n] = '\0';
  return hotload::Result::Ok;
}

hotload::Result GameHud::set_image(const hotload::HudImage& in, u32 image, u64 said) noexcept {
  Element* slot = nullptr;
  for (u32 e = 0; e < element_count && slot == nullptr; ++e) {
    if (elements[e].id == in.id) slot = &elements[e];
  }
  if (slot == nullptr) {
    if (element_count >= k_elements) return hotload::Result::OutOfRange;
    slot = &elements[element_count++];
  }
  *slot = Element{};
  slot->kind = Kind::Image;
  slot->id = in.id;
  slot->anchor = in.anchor;
  slot->align = in.align;
  slot->offset_px[0] = in.offset_px[0];
  slot->offset_px[1] = in.offset_px[1];
  slot->image = image;
  slot->image_size_px[0] = in.size_px[0];
  slot->image_size_px[1] = in.size_px[1];
  for (u32 k = 0; k < 4; ++k)
    slot->slice_px[k] = in.slice_px[k];
  std::memcpy(slot->tint, in.tint, 4);
  slot->visible = in.visible != 0;
  slot->tick = said;
  return hotload::Result::Ok;
}

hotload::Result GameHud::remove_element(u32 id) noexcept {
  for (u32 e = 0; e < element_count; ++e) {
    if (elements[e].id != id) continue;
    for (u32 k = e + 1; k < element_count; ++k)
      elements[k - 1] = elements[k];
    --element_count;
    return hotload::Result::Ok;
  }
  return hotload::Result::NotFound;
}

const char* hud_anchor_name(hotload::HudAnchor anchor) noexcept {
  switch (anchor) {
    case hotload::HudAnchor::TopLeft: return "top_left";
    case hotload::HudAnchor::Top: return "top";
    case hotload::HudAnchor::TopRight: return "top_right";
    case hotload::HudAnchor::Left: return "left";
    case hotload::HudAnchor::Centre: return "centre";
    case hotload::HudAnchor::Right: return "right";
    case hotload::HudAnchor::BottomLeft: return "bottom_left";
    case hotload::HudAnchor::Bottom: return "bottom";
    case hotload::HudAnchor::BottomRight: return "bottom_right";
  }
  return "?";
}

const char* hud_align_name(hotload::HudAlign align) noexcept {
  switch (align) {
    case hotload::HudAlign::Left: return "left";
    case hotload::HudAlign::Centre: return "centre";
    case hotload::HudAlign::Right: return "right";
  }
  return "?";
}

JsonValue GameHud::to_json() const {
  JsonValue out = JsonValue::object();
  JsonValue text = JsonValue::array();
  for (const Line& l : lines) {
    if (l.set) text.push_back(JsonValue(std::string_view(l.text)));
  }
  out.set("lines", std::move(text));
  JsonValue meters_json = JsonValue::array();
  for (u32 m = 0; m < meter_count; ++m) {
    JsonValue meter = JsonValue::object();
    meter.set("name", std::string_view(meters[m].name));
    meter.set("value", meters[m].value);
    meter.set("max", meters[m].max);
    meters_json.push_back(std::move(meter));
  }
  out.set("meters", std::move(meters_json));
  out.set("elements", element_count);
  out.set("images", image_count);
  out.set("fonts", font_count);
  out.set("tick", tick);
  return out;
}

// ---- the runner --------------------------------------------------------------------------------

struct GameRunner::Impl {
  Config config;
  std::unique_ptr<hotload::ModuleHost> host;
  hotload::FunctionId game_tick;
  hotload::FunctionId game_loading;  // ABI 7, optional
  u32 ready_milestone = static_cast<u32>(hotload::GameMilestone::PlayerControllable);
  bool held = false;
  u64 hold_until = 0;
  u64 held_ticks = 0;
  i64 tick_ns = 0;   // the module's ticks' wall time (`GameRunner::tick_ns`)
  i64 sound_ns = 0;  // the session's sound's (`GameRunner::sound_ns`, S112)
  u64 first_tick = 0;
  bool ticked = false;
  u64 loading_calls = 0;
  hotload::View view;
  game::GameTick state;  // the object the module's view reads
  const input::ActionMap* map = nullptr;
  u32 tick_hz = 240;
  f64 dt = 1.0 / 240.0;

  // The declared actions, by bit.
  struct Action {
    const char* name = nullptr;
    input::ActionId id = input::k_invalid_action;
  };
  Action actions[k_game_action_count];
  u32 action_count = 0;
  input::ActionId fast = input::k_invalid_action;

  // The clocks, a tick at a time (renderer/clocks.h): the sky's day at the sun rate per real
  // second, and the world's clock at the world rate per real second.
  f64 sun_offset_s = 0.0;
  f64 sun_rate = 0.0;
  f64 ground_time_s = 0.0;  // the scene's epoch: the ground's start, which the sky's hour adds to
  f64 clock_start_s = 0.0;  // the sky clock's seconds into its day at game time 0 (W185)
  f64 day_s = 0.0;          // the day's game seconds so far
  u32 rate_changes = 0;
  u32 last_slower = 0;  // the sun keys' presses acted on
  u32 last_faster = 0;
  f64 world_time_s = 0.0;  // the world clock: real seconds scaled by the world rate
  f64 world_rate = 1.0;
  f64 world_start_rate = 1.0;
  u32 world_rate_changes = 0;
  u32 last_world_slower = 0;  // the world keys' presses acted on
  u32 last_world_faster = 0;

  PlacementQuery placements = nullptr;
  PlacementStats placement_stats = nullptr;
  void* placements_user = nullptr;
  WorldPos feet{};  // this tick's, for `nearest_placement` and `nearest_prop`
  GameProps props;  // the module's objects (game_props.h)
  // The actors (ABI 5): the scene file's names, the animated world's table once it is bound, and
  // the ground the walker stands on.
  Vector<DeclaredActor> declared_actors;
  ActorHost* actors = nullptr;
  GroundQuery ground = nullptr;
  void* ground_user = nullptr;
  bool spawn_said = false;
  u64 ground_queries = 0;
  u64 ground_samples = 0;  // ABI 8's `ground_sample` answers
  // ABI 10 (A43): what a module can ask the world, and what the asking cost (wall time on the
  // tick's thread, for the summary's `world_queries`).
  const Walker* walker = nullptr;
  WaterQueryFn water = nullptr;
  const void* water_user = nullptr;
  u64 casts = 0;
  u64 cast_hits = 0;
  i64 cast_ns = 0;
  u64 water_queries = 0;
  i64 water_ns = 0;
  u64 support_queries = 0;
  u64 supports_returned = 0;
  i64 support_ns = 0;
  WalkSupport support_buffer[k_max_walk_supports];
  // The walker's services (ABI 3): the session they go to, and what they did.
  FlySession* session = nullptr;
  u64 walker_sets = 0;
  u64 teleports = 0;
  // ABI 13 (S91): the module's door service, if it exports one, and what the doors were asked.
  hotload::FunctionId game_door;
  u64 door_toggles = 0;
  u64 door_asks = 0;
  u64 door_refused = 0;
  u64 wind_sets = 0;  // W151: the module's `wind_set` calls taken
  f32 speed_scale = 1.0f;
  f32 sprint_scale = 1.0f;
  bool sound_said = false;
  GameSound sound;  // the session's stage (S111); empty in a build without one

  GameHud hud;
  u64 current_tick = 0;  // the tick being run, for the elements it says
  u64 hud_sets = 0;      // hud_element calls that placed or replaced an element
  u64 hud_removes = 0;
  u64 hud_refused = 0;  // hud_element calls refused (InvalidArgument, OutOfRange)
  u64 ticks = 0;
  u64 last_tick = 0;
  f64 walked_before = 0.0;

  bool ended = false;
  bool failed = false;
  std::string error;
  JsonValue result;                        // end_run's object
  u32 runs = 1;                            // this session's runs, the first included
  JsonValue results = JsonValue::array();  // the ended runs' results, in order (`new_run`)
  bool restored = false;
  JsonValue restored_from;  // the object restored from (the file's or the header's), or null
  // The session block (state file version 2): what was restored, and what the next save writes.
  SavedSession saved;
  bool has_saved = false;
  WorldPos last_eye{};
  f32 last_yaw = 0.0f;
  f32 last_pitch = 0.0f;
  bool last_walking = false;
  bool have_pose = false;
  f64 surface_time_s = 0.0;
  bool have_surface_time = false;
  f64 time_rate = 0.0;
  // The graphics state and the requests (ABI 4).
  hotload::GraphicsState graphics;
  bool have_graphics = false;
  bool rt_available = false;
  bool hdr_available = false;
  hotload::GraphicsRequest last_request;
  u32 requests = 0;
  u32 refused_requests = 0;
  std::string last_refused_request;
  // The scene's white (ABI 14, R400): what the session resolved, which a new run returns to, and
  // where the game has moved it. `graphics.white` always says the second.
  gfx::DisplayWhite scene_white = gfx::DisplayWhite::Off;
  f32 scene_white_degree = 1.0f;
  gfx::DisplayWhite white = gfx::DisplayWhite::Off;
  u32 white_requests = 0;
  void move_white(gfx::DisplayWhite to, f32 degree) noexcept {
    white = to;
    copy_text(graphics.white, sizeof(graphics.white), gfx::display_white_name(to));
    graphics.white_degree = degree;
  }
  GameAccumulation accumulation;  // ABI 15 (R496): the state's three fields are its own
  u32 reloads = 0;
  u32 refused_reloads = 0;
  std::string last_refusal;
  u64 placement_queries = 0;
  u64 placement_hits = 0;
  u64 placement_refused = 0;  // radii past k_max_placement_query_m

  // ---- the state file's session block ----
  static JsonValue session_json(const Impl& g) {
    JsonValue s = JsonValue::object();
    s.set("version", k_session_version);
    JsonValue position = JsonValue::array();
    for (const f64 v : {g.last_eye.x, g.last_eye.y, g.last_eye.z})
      position.push_back(JsonValue(v));
    s.set("position", std::move(position));
    s.set("yaw", JsonValue(g.last_yaw));
    s.set("pitch", JsonValue(g.last_pitch));
    s.set("walking", g.last_walking);
    s.set("speed_scale", JsonValue(g.speed_scale));
    s.set("sprint_scale", JsonValue(g.sprint_scale));
    JsonValue clock = JsonValue::object();
    clock.set("sun_time_s", g.sun_offset_s + g.day_s);
    clock.set("sun_offset_s", g.sun_offset_s);
    clock.set("day_s", g.day_s);
    clock.set("sun_rate", g.sun_rate);
    clock.set("ground_time_s", g.ground_time_s);
    if (g.have_surface_time) clock.set("surface_time_s", g.surface_time_s);
    clock.set("time_rate", g.time_rate);
    // Session version 2 (2026-10-20, R88): the day's length the sun rate is, and the world clock.
    clock.set("sky_time_s", g.ground_time_s + (g.sun_offset_s + g.day_s));
    clock.set("day_length_s", renderer::day_length_of_rate(g.sun_rate));
    clock.set("world_time_s", g.world_time_s);
    clock.set("world_rate", g.world_rate);
    s.set("clock", std::move(clock));
    return s;
  }
  static bool read_session(const JsonValue& s, SavedSession& out, std::string& why) {
    u64 version = 0;
    const JsonValue* v = s.find("version");
    if (!s.is_object() || v == nullptr || !v->get_u64(version)) {
      why = "not an object with a version";
      return false;
    }
    if (version != k_session_version && version != 1) {
      why = "version " + std::to_string(version) + ", and this build reads 1 to " +
            std::to_string(k_session_version);
      return false;
    }
    const auto number = [&](const JsonValue& o, const char* key, f64& to) {
      const JsonValue* f = o.find(key);
      return f != nullptr && f->get_f64(to) && std::isfinite(to);
    };
    const JsonValue* position = s.find("position");
    f64 p[3] = {0.0, 0.0, 0.0};
    if (position == nullptr || !position->is_array() || position->size() != 3) {
      why = "no position";
      return false;
    }
    for (u32 i = 0; i < 3; ++i) {
      if (!(*position)[i].get_f64(p[i]) || !std::isfinite(p[i])) {
        why = "a position that is not three finite numbers";
        return false;
      }
    }
    f64 yaw = 0.0, pitch = 0.0, speed = 1.0, sprint = 1.0;
    const JsonValue* walking = s.find("walking");
    const JsonValue* clock = s.find("clock");
    if (!number(s, "yaw", yaw) || !number(s, "pitch", pitch) || !number(s, "speed_scale", speed) ||
        !number(s, "sprint_scale", sprint) || walking == nullptr || !walking->is_bool() ||
        clock == nullptr || !clock->is_object()) {
      why = "the yaw, pitch, walking, speed scales or clock are missing";
      return false;
    }
    out.eye = WorldPos{p[0], p[1], p[2]};
    if (!world_cell_valid(out.eye)) {
      why = "a position outside the world";
      return false;
    }
    out.yaw = static_cast<f32>(yaw);
    out.pitch = static_cast<f32>(pitch);
    out.walking = walking->as_bool();
    const auto held = [](f64 x) { return static_cast<f32>(x < 0.0 ? 0.0 : x > 4.0 ? 4.0 : x); };
    out.speed_scale = held(speed);
    out.sprint_scale = held(sprint);
    if (!number(*clock, "sun_time_s", out.sun_time_s) ||
        !number(*clock, "sun_rate", out.sun_rate) ||
        !number(*clock, "ground_time_s", out.ground_time_s) ||
        !number(*clock, "time_rate", out.time_rate)) {
      why = "the clock's sun_time_s, sun_rate, ground_time_s or time_rate is missing";
      return false;
    }
    out.has_surface_time = number(*clock, "surface_time_s", out.surface_time_s);
    // Version 2's world clock; a version 1 session starts the world at 0 at real time. The sun
    // rate is what is restored (to its bits): `day_length_s` is written beside it for a reader.
    out.world_time_s = 0.0;
    out.world_rate = 1.0;
    // The sky's hour, absolute: version 1 kept it as the one clock did, the ground's time plus
    // the sky's offset on it.
    out.sky_time_s = out.ground_time_s + out.sun_time_s;
    if (version >= 2 && (!number(*clock, "world_time_s", out.world_time_s) ||
                         !number(*clock, "world_rate", out.world_rate) ||
                         !number(*clock, "sky_time_s", out.sky_time_s))) {
      why = "the clock's world_time_s, world_rate or sky_time_s is missing";
      return false;
    }
    if (out.world_rate < 0.0) out.world_rate = 0.0;
    return true;
  }

  // ---- HostApi's game services (GameServices) ----
  static hotload::Result action(void* user, std::string_view name, u32* out_bit, std::string* why) {
    Impl& self = *static_cast<Impl*>(user);
    for (u32 a = 0; a < self.action_count; ++a) {
      if (name == self.actions[a].name) {
        *out_bit = a;
        return hotload::Result::Ok;
      }
    }
    for (const char* known : k_game_actions) {
      if (name != known) continue;
      if (self.action_count >= k_game_action_count) return hotload::Result::OutOfRange;
      Action& slot = self.actions[self.action_count];
      slot.name = known;
      slot.id = self.map != nullptr ? self.map->find_action(name) : input::k_invalid_action;
      *out_bit = self.action_count++;
      return hotload::Result::Ok;
    }
    if (why != nullptr) {
      *why = "no game action '" + std::string(name) + "' (a module may read";
      for (const char* known : k_game_actions)
        *why += std::string(" ") + known;
      *why += ")";
    }
    return hotload::Result::NotFound;
  }
  static void hud_text(void* user, u32 line, std::string_view text) {
    Impl& self = *static_cast<Impl*>(user);
    if (line >= GameHud::k_lines) return;
    GameHud::Line& l = self.hud.lines[line];
    l.set = true;
    copy_text(l.text, GameHud::k_line_chars, text);
  }
  static void hud_meter(void* user, std::string_view name, f64 value, f64 max) {
    Impl& self = *static_cast<Impl*>(user);
    // A name said again this tick updates its meter; a new one takes the next slot.
    for (u32 m = 0; m < self.hud.meter_count; ++m) {
      GameHud::Meter& meter = self.hud.meters[m];
      if (name == std::string_view(meter.name)) {
        meter.value = value;
        meter.max = max;
        return;
      }
    }
    if (self.hud.meter_count >= GameHud::k_meters) return;
    GameHud::Meter& meter = self.hud.meters[self.hud.meter_count++];
    copy_text(meter.name, GameHud::k_name_chars, name);
    meter.value = value;
    meter.max = max;
  }
  static void end_run(void* user, std::string_view json) {
    Impl& self = *static_cast<Impl*>(user);
    if (self.ended) return;  // the first word stands
    self.ended = true;
    JsonValue parsed;
    if (!parse_json(json, parsed).ok || !parsed.is_object()) {
      self.failed = true;
      self.error = "end_run: the result is not a JSON object: " + std::string(json);
      return;
    }
    self.result = std::move(parsed);
  }
  static hotload::Result nearest(void* user, std::string_view kind, f64 radius, f64* out_position,
                                 f64* out_distance) {
    Impl& self = *static_cast<Impl*>(user);
    ++self.placement_queries;
    if (radius > k_max_placement_query_m) {
      ++self.placement_refused;
      return hotload::Result::InvalidArgument;
    }
    if (self.placements == nullptr || !(radius > 0.0)) return hotload::Result::NotFound;
    WorldPos at{};
    f64 distance = 0.0;
    if (!self.placements(self.placements_user, kind, self.feet, radius, at, distance))
      return hotload::Result::NotFound;
    ++self.placement_hits;
    out_position[0] = at.x;
    out_position[1] = at.y;
    out_position[2] = at.z;
    *out_distance = distance;
    return hotload::Result::Ok;
  }

  // ---- ABI 3: a game acts on the world (game_props.h, fly_camera.h) ----
  static hotload::Result prop_mesh(void* user, std::string_view name, u32* out, std::string* why) {
    Impl& self = *static_cast<Impl*>(user);
    const hotload::Result r = self.props.mesh_of(name, *out);
    if (r == hotload::Result::NotFound && why != nullptr) {
      *why = "no prop '" + std::string(name) + "' in the scene (it declares";
      for (u32 p = 0; p < self.props.declared_count(); ++p)
        *why += " " + self.props.name_of(p);
      *why += ")";
    }
    return r;
  }
  static hotload::Result prop_place(void* user, u32 mesh, const f64* position, f32 yaw, f32 scale,
                                    u32* out_prop) {
    return static_cast<Impl*>(user)->props.place(mesh, position, yaw, scale, *out_prop);
  }
  static hotload::Result prop_move(void* user, u32 prop, const f64* position, f32 yaw) {
    return static_cast<Impl*>(user)->props.move(prop, position, yaw);
  }
  static hotload::Result prop_remove(void* user, u32 prop) {
    return static_cast<Impl*>(user)->props.remove(prop);
  }
  static hotload::Result nearest_prop(void* user, u32 mesh, f64 radius, u32* out_prop,
                                      f64* out_position, f64* out_distance) {
    Impl& self = *static_cast<Impl*>(user);
    WorldPos at{};
    const hotload::Result r =
        self.props.nearest(mesh, self.feet, radius, *out_prop, at, *out_distance);
    if (r != hotload::Result::Ok) return r;
    out_position[0] = at.x;
    out_position[1] = at.y;
    out_position[2] = at.z;
    return r;
  }
  // The scales are held to [0, 4] here and again in the walker; the summary says what stands.
  static hotload::Result walker_set(void* user, f32 speed_scale, f32 sprint_scale) {
    Impl& self = *static_cast<Impl*>(user);
    if (!std::isfinite(speed_scale) || !std::isfinite(sprint_scale))
      return hotload::Result::InvalidArgument;
    if (self.session == nullptr) return hotload::Result::Unsupported;
    const auto held = [](f32 s) { return s < 0.0f ? 0.0f : s > 4.0f ? 4.0f : s; };
    self.speed_scale = held(speed_scale);
    self.sprint_scale = held(sprint_scale);
    self.session->set_walk_scale(self.speed_scale, self.sprint_scale);
    ++self.walker_sets;
    return hotload::Result::Ok;
  }
  static hotload::Result walker_teleport(void* user, const f64* position, f32 heading, f32 pitch) {
    Impl& self = *static_cast<Impl*>(user);
    const WorldPos at{position[0], position[1], position[2]};
    if (!std::isfinite(at.x) || !std::isfinite(at.y) || !std::isfinite(at.z) ||
        !std::isfinite(heading) || !std::isfinite(pitch) || !world_cell_valid(at)) {
      return hotload::Result::InvalidArgument;
    }
    if (self.session == nullptr) return hotload::Result::Unsupported;
    self.session->request_teleport(at, heading, pitch);
    ++self.teleports;
    return hotload::Result::Ok;
  }
  // ---- ABI 13: the doors (S91; apps.md, "Doors a module answers for") ----
  // The walker's collision's doors: read through the session's walker, toggled through the session
  // so the toggle lands at the walker's next step, before its interact.
  // Whether the session's walker has a collision to hold doors: a walker that follows the ground
  // has none, and the doors' entries answer `Unsupported` there, as module_abi.h says.
  static bool has_doors(const Impl& self) noexcept {
    return self.walker != nullptr && std::strcmp(self.walker->collision(), "physics") == 0;
  }
  static hotload::DoorState door_state_of(const WalkDoor& d) noexcept {
    hotload::DoorState out;
    out.flags = d.declared ? hotload::k_door_declared : 0u;
    out.key = d.key;
    out.hinge[0] = d.hinge.x;
    out.hinge[1] = d.hinge.y;
    out.hinge[2] = d.hinge.z;
    out.open = d.open ? 1u : 0u;
    out.angle_mdeg = d.angle_mdeg;
    out.open_mdeg = d.open_mdeg;
    return out;
  }
  static hotload::Result door_nearest(void* user, const f64* point, f32 radius_m,
                                      hotload::DoorState& out) {
    Impl& self = *static_cast<Impl*>(user);
    if (!finite3(point) || !std::isfinite(radius_m) || !(radius_m > 0.0f) ||
        radius_m > hotload::k_door_radius_max_m) {
      return hotload::Result::InvalidArgument;
    }
    if (!has_doors(self)) return hotload::Result::Unsupported;
    const u32 i = self.walker->door_nearest(WorldPos{point[0], point[1], point[2]}, radius_m);
    WalkDoor d;
    if (i == k_no_walk_index || !self.walker->door(i, d)) return hotload::Result::NotFound;
    out = door_state_of(d);
    return hotload::Result::Ok;
  }
  static hotload::Result door_state(void* user, u64 key, hotload::DoorState& out) {
    Impl& self = *static_cast<Impl*>(user);
    if (!has_doors(self)) return hotload::Result::Unsupported;
    WalkDoor d;
    if (!self.walker->door_by_key(key, d)) return hotload::Result::NotFound;
    out = door_state_of(d);
    return hotload::Result::Ok;
  }
  static hotload::Result door_toggle(void* user, u64 key) {
    Impl& self = *static_cast<Impl*>(user);
    if (self.session == nullptr || !has_doors(self)) return hotload::Result::Unsupported;
    WalkDoor d;
    if (!self.walker->door_by_key(key, d)) return hotload::Result::NotFound;
    // A door that stands (a streamed tile's, drawn at its declared angle) cannot be turned at all.
    if (d.fixed) return hotload::Result::Unsupported;
    if (!self.session->request_door_toggle(key)) return hotload::Result::OutOfRange;
    ++self.door_toggles;
    return hotload::Result::Ok;
  }
  // ---- ABI 13, its second line: the wind (W151; apps.md, "The wind a module reads and sets") ----
  // The session's live wind (wind_controls.h): read as it stands at this tick, set from this tick.
  static hotload::Result wind_state(void* user, hotload::WindState& out) {
    Impl& self = *static_cast<Impl*>(user);
    if (self.session == nullptr) return hotload::Result::Unsupported;
    const WindControls& w = self.session->wind();
    out = hotload::WindState{};
    out.flags = (w.set_now() ? hotload::k_wind_live : 0u) |
                (w.gust_held() ? hotload::k_wind_gust_held : 0u);
    out.mean_m_s = w.mean_m_s();
    out.to_deg = w.to_deg();
    out.gust = w.set_now() ? w.gust_level() : 0.0;
    out.speed_m_s = w.set_now() ? w.speed_m_s() : w.mean_m_s();
    return hotload::Result::Ok;
  }
  static hotload::Result wind_set(void* user, f64 mean_m_s, f64 to_deg) {
    Impl& self = *static_cast<Impl*>(user);
    if (!std::isfinite(mean_m_s) || !std::isfinite(to_deg) || mean_m_s < 0.0 ||
        mean_m_s > hotload::k_wind_set_max_m_s)
      return hotload::Result::InvalidArgument;
    if (self.session == nullptr) return hotload::Result::Unsupported;
    self.session->wind().set(mean_m_s, to_deg);
    ++self.wind_sets;
    return hotload::Result::Ok;
  }
  static hotload::Result wind_gust(void* user, u32 held) {
    Impl& self = *static_cast<Impl*>(user);
    if (self.session == nullptr) return hotload::Result::Unsupported;
    self.session->wind().set_game_gust(held != 0);
    return hotload::Result::Ok;
  }
  // ---- ABI 4: the HUD's structured elements (GameHud) ----
  // The judgement is here and not in the HUD: a reserved id, an enum out of range, a length that is
  // not a finite size, or text the length overruns is `InvalidArgument`, said once on stderr with
  // the first such call's reason, so a module's mistake is seen without a line every tick.
  static hotload::Result hud_element(void* user, const hotload::HudElement& e) {
    Impl& self = *static_cast<Impl*>(user);
    const char* why = nullptr;
    const auto finite = [](f32 v) { return std::isfinite(v); };
    if (e.id >= hotload::k_hud_reserved) {
      why = "an id from k_hud_reserved up is the host's (hud_text's and hud_meter's)";
    } else if (static_cast<u32>(e.anchor) > static_cast<u32>(hotload::HudAnchor::BottomRight) ||
               static_cast<u32>(e.align) > static_cast<u32>(hotload::HudAlign::Right) ||
               static_cast<u32>(e.panel) > static_cast<u32>(hotload::HudPanel::Solid)) {
      why = "an anchor, an alignment or a panel outside its enum";
    } else if (!finite(e.offset_px[0]) || !finite(e.offset_px[1]) || !finite(e.size_px) ||
               !finite(e.outline_px) || !finite(e.panel_padding_px) || !(e.size_px > 0.0f) ||
               e.outline_px < 0.0f || e.panel_padding_px < 0.0f) {
      why =
          "a length that is not finite, a size at or below zero, or a negative outline or padding";
    } else if (e.text == nullptr && e.text_length > 0) {
      why = "a text length with no text";
    } else if (e.font > self.hud.font_count ||
               (e.font > 0 && self.hud.fonts[e.font - 1].status != hotload::Result::Ok)) {
      why = "a font no hud_font returned";
    } else if (!finite(e.letter_spacing_px) || !finite(e.shadow_offset_px[0]) ||
               !finite(e.shadow_offset_px[1])) {
      why = "a letter spacing or a shadow offset that is not finite";
    } else {
      for (u64 i = 0; i < e.text_length && why == nullptr; ++i) {
        if (e.text[i] == '\0') why = "text shorter than its length says (a NUL inside it)";
      }
    }
    if (why != nullptr) {
      ++self.hud_refused;
      if (self.hud_refused == 1) {
        std::fprintf(stderr, "engine-view: game: hud_element %u refused: %s\n", e.id, why);
      }
      return hotload::Result::InvalidArgument;
    }
    const hotload::Result r = self.hud.set_element(e, self.current_tick);
    if (r == hotload::Result::Ok) {
      ++self.hud_sets;
    } else {
      ++self.hud_refused;
    }
    return r;
  }
  static hotload::Result hud_remove(void* user, u32 id) {
    Impl& self = *static_cast<Impl*>(user);
    if (id >= hotload::k_hud_reserved) return hotload::Result::InvalidArgument;
    const hotload::Result r = self.hud.remove_element(id);
    if (r == hotload::Result::Ok) ++self.hud_removes;
    return r;
  }

  // ---- ABI 6: the HUD's images and the game's fonts ----
  // **Where a module's file is** (`Config::scene`; apps.md, "The HUD, provisional"): a relative,
  // `/`-separated path, never absolute and never through `..`, beside the scene file and then
  // beside the module. Looked up and judged once, the first time the path is named, and the answer
  // kept in `table` — found or not — so a module that names it every tick allocates nothing more.
  // `judge` decides what a found file is (an image that decodes, a font by its signature).
  using Judge = hotload::Result (*)(const std::string& native, GameHud::File& file);
  static hotload::Result find_file(Impl& self, std::string_view path, GameHud::File* table,
                                   u32& count, u32 capacity, Judge judge, u32& index) {
    for (u32 i = 0; i < count; ++i) {
      if (path == table[i].path) {
        index = i;
        return table[i].status;
      }
    }
    if (path.empty() || path.size() >= GameHud::k_path_chars || path.front() == '/' ||
        path.find('\\') != std::string_view::npos || path.find(':') != std::string_view::npos ||
        path.find('\0') != std::string_view::npos) {
      return hotload::Result::InvalidArgument;
    }
    for (usize at = 0; at <= path.size();) {
      const usize end =
          path.find('/', at) == std::string_view::npos ? path.size() : path.find('/', at);
      if (path.substr(at, end - at) == "..") return hotload::Result::InvalidArgument;
      at = end + 1;
    }
    if (count >= capacity) return hotload::Result::OutOfRange;
    GameHud::File& file = table[count];
    file = GameHud::File{};
    copy_text(file.path, GameHud::k_path_chars, path);
    file.status = hotload::Result::NotFound;
    const std::string_view roots[2] = {io::parent_path(self.config.scene),
                                       io::parent_path(self.config.module)};
    for (u32 r = 0; r < 2; ++r) {
      if (r == 0 && self.config.scene.empty()) continue;
      const std::string native = io::join_path(roots[r], path);
      if (!io::exists(native)) continue;
      file.status = judge(native, file);
      if (native.size() < GameHud::k_path_chars) {
        copy_text(file.resolved, GameHud::k_path_chars, native);
      } else {
        file.status = hotload::Result::InvalidArgument;  // a root too deep to keep the path
      }
      break;
    }
    index = count++;
    return file.status;
  }
  static hotload::Result judge_image(const std::string& native, GameHud::File& file) {
    image::Image decoded;
    if (image::read_image(native, decoded) != io::Status::Ok || decoded.width == 0)
      return hotload::Result::InvalidArgument;
    file.width = decoded.width;
    file.height = decoded.height;
    return hotload::Result::Ok;
  }
  // TrueType (0x00010000 or "true"), OpenType with CFF outlines ("OTTO") or a collection ("ttcf").
  static hotload::Result judge_font(const std::string& native, GameHud::File&) {
    std::string bytes;
    if (io::read_file(native, bytes) != io::Status::Ok || bytes.size() < 12)
      return hotload::Result::InvalidArgument;
    const std::string_view tag(bytes.data(), 4);
    const bool font =
        tag == std::string_view("\0\1\0\0", 4) || tag == "true" || tag == "OTTO" || tag == "ttcf";
    return font ? hotload::Result::Ok : hotload::Result::InvalidArgument;
  }
  static void said_refusal(Impl& self, const char* what, u32 id, const char* why) {
    ++self.hud_refused;
    if (self.hud_refused == 1)
      std::fprintf(stderr, "engine-view: game: %s %u refused: %s\n", what, id, why);
  }
  static hotload::Result hud_image(void* user, const hotload::HudImage& e) {
    Impl& self = *static_cast<Impl*>(user);
    const auto finite = [](f32 v) { return std::isfinite(v); };
    const char* why = nullptr;
    if (e.id >= hotload::k_hud_reserved) {
      why = "an id from k_hud_reserved up is the host's";
    } else if (static_cast<u32>(e.anchor) > static_cast<u32>(hotload::HudAnchor::BottomRight) ||
               static_cast<u32>(e.align) > static_cast<u32>(hotload::HudAlign::Right)) {
      why = "an anchor or an alignment outside its enum";
    } else {
      bool ok = finite(e.offset_px[0]) && finite(e.offset_px[1]);
      for (u32 k = 0; k < 2; ++k)
        ok = ok && finite(e.size_px[k]) && e.size_px[k] >= 0.0f;
      for (u32 k = 0; k < 4; ++k)
        ok = ok && finite(e.slice_px[k]) && e.slice_px[k] >= 0.0f;
      if (!ok) why = "a length that is not finite, or a negative size or border";
    }
    if (why != nullptr) {
      said_refusal(self, "hud_image", e.id, why);
      return hotload::Result::InvalidArgument;
    }
    const std::string_view path(e.path != nullptr ? e.path : "", static_cast<usize>(e.path_length));
    u32 index = 0;
    const hotload::Result found = find_file(self, path, self.hud.images, self.hud.image_count,
                                            GameHud::k_images, &judge_image, index);
    if (found != hotload::Result::Ok) {
      if (found != hotload::Result::NotFound)
        said_refusal(self, "hud_image", e.id, "a path that is not a relative path to an image");
      return found;
    }
    const hotload::Result r = self.hud.set_image(e, index, self.current_tick);
    if (r == hotload::Result::Ok) {
      ++self.hud_sets;
    } else {
      ++self.hud_refused;
    }
    return r;
  }
  static hotload::Result hud_font(void* user, std::string_view path, f32 size_px, u32* out) {
    Impl& self = *static_cast<Impl*>(user);
    if (!std::isfinite(size_px) || !(size_px > 0.0f) || size_px > 128.0f)
      return hotload::Result::InvalidArgument;
    u32 index = 0;
    const hotload::Result found = find_file(self, path, self.hud.fonts, self.hud.font_count,
                                            GameHud::k_fonts, &judge_font, index);
    if (found != hotload::Result::Ok) return found;
    if (self.hud.fonts[index].size_px == 0.0f) self.hud.fonts[index].size_px = size_px;
    *out = index + 1;
    return hotload::Result::Ok;
  }

  // ---- ABI 4: the graphics state, read-only, and requests recorded; ABI 14's white and ABI 15's
  // accumulation, applied ----
  static hotload::Result graphics_state(void* user, hotload::GraphicsState& out) {
    Impl& self = *static_cast<Impl*>(user);
    if (!self.have_graphics) return hotload::Result::Unsupported;  // no device yet (on_load)
    out = self.graphics;
    return hotload::Result::Ok;
  }
  static hotload::Result request_graphics(void* user, const hotload::GraphicsRequest& r) {
    Impl& self = *static_cast<Impl*>(user);
    // A name is one of the host's words or empty (leave it), NUL-terminated inside its array.
    const auto name = [](const char (&field)[24], std::string_view& out) {
      for (u32 i = 0; i < 24; ++i) {
        if (field[i] == '\0') {
          out = std::string_view(field, i);
          return true;
        }
      }
      return false;
    };
    std::string_view raster, shadows, present, display, white_name, accumulation;
    if (!name(r.raster, raster) || !name(r.shadows, shadows) || !name(r.present, present) ||
        !name(r.display, display) || !name(r.white, white_name) ||
        !name(r.accumulation, accumulation) || r.width > 16384 || r.height > 16384) {
      return hotload::Result::InvalidArgument;
    }
    // The degree is read only with a white; written so that a NaN is refused.
    if (!white_name.empty() && !(r.white_degree >= 0.0f && r.white_degree <= 1.0f))
      return hotload::Result::InvalidArgument;
    gfx::DisplayWhite asked_white = gfx::DisplayWhite::Off;
    const auto one_of = [](std::string_view v, std::initializer_list<std::string_view> words) {
      if (v.empty()) return true;
      for (const std::string_view w : words)
        if (v == w) return true;
      return false;
    };
    const char* why = nullptr;
    if (!one_of(raster, {"direct", "hw", "sw", "auto", "vertex", "rt"})) {
      why = "a raster path engine-view does not have";
    } else if (!one_of(shadows, {"auto", "off", "rt", "csm"})) {
      why = "a shadow mode engine-view does not have";
    } else if (!one_of(present, {"auto", "fifo", "fifo-relaxed", "mailbox", "immediate",
                                 "fifo-latest-ready"})) {
      why = "a present mode engine-view does not have";
    } else if (!one_of(display, {"sdr", "hdr10", "scrgb"})) {
      why = "a display encoding engine-view does not have";
    } else if (!self.rt_available && (raster == "rt" || shadows == "rt")) {
      why = "ray tracing, which this device cannot do";
    } else if (!self.hdr_available && (display == "hdr10" || display == "scrgb")) {
      why = "HDR output, which this session's display cannot show";
    } else if (!white_name.empty() && !gfx::parse_display_white(white_name, asked_white)) {
      why = "a white engine-view does not have";
    } else if (!white_name.empty() && !self.have_graphics) {
      why = "a white before the session has a device";
    } else if (!white_name.empty() && self.graphics.white_movable == 0) {
      why = "a white, where the scene names none (Sky.white) or the run named its own";
    } else {
      why = self.accumulation.refuses(accumulation, self.have_graphics);
    }
    if (why != nullptr) {
      ++self.refused_requests;
      self.last_refused_request = why;
      return hotload::Result::Unsupported;
    }
    // The white and the accumulation need no restart: engine-view hands both to the renderer with
    // the frame's overlay. A request naming nothing else leaves what is pending as it was, so a
    // fade said every tick does not bury a request for the next session.
    if (!white_name.empty()) {
      self.move_white(asked_white, r.white_degree);
      ++self.white_requests;
    }
    if (!accumulation.empty()) self.accumulation.set(accumulation, self.graphics);
    if ((!white_name.empty() || !accumulation.empty()) && raster.empty() && shadows.empty() &&
        present.empty() && display.empty() && r.width == 0 && r.height == 0) {
      return hotload::Result::Ok;
    }
    self.last_request = r;
    ++self.requests;
    return hotload::Result::Ok;
  }

  // ---- ABI 5: actors (game_props.h `ActorHost`) and the ground ----
  // The runner judges the handle — a declared actor's scene instance, or `NotFound` — and the
  // animated world everything else, so a handle the module made up never reaches the world.
  bool is_actor(u32 instance) const noexcept {
    for (const DeclaredActor& a : declared_actors) {
      if (a.instance == instance) return true;
    }
    return false;
  }
  static hotload::Result actor_find(void* user, std::string_view name, u32* out, std::string* why) {
    Impl& self = *static_cast<Impl*>(user);
    if (self.declared_actors.empty()) return hotload::Result::Unsupported;
    for (const DeclaredActor& a : self.declared_actors) {
      if (name == a.name) {
        *out = a.instance;
        return hotload::Result::Ok;
      }
    }
    if (why != nullptr) {
      *why = "no actor '" + std::string(name) + "' in the scene (it names";
      for (const DeclaredActor& a : self.declared_actors)
        *why += " " + a.name;
      *why += ")";
    }
    return hotload::Result::NotFound;
  }
  // Spawning: not built (apps.md "Actors", what it needs). `Unsupported`, said once.
  static hotload::Result actor_spawn(void* user, std::string_view, const f64*, f32, u32*) {
    Impl& self = *static_cast<Impl*>(user);
    if (!self.spawn_said) {
      self.spawn_said = true;
      std::fprintf(stderr,
                   "engine-view: game: the module spawns an actor, which engine-view cannot draw "
                   "yet (a deformed instance in the renderer's dynamic tail, roadmap R84); "
                   "actor_spawn hears Unsupported\n");
    }
    return hotload::Result::Unsupported;
  }
  // The handle first, then whether there is a world to act on (`on_load`, or a build without one).
  hotload::Result actor_host(u32 actor, ActorHost*& out) const noexcept {
    if (!is_actor(actor)) return hotload::Result::NotFound;
    if (actors == nullptr) return hotload::Result::Unsupported;
    out = actors;
    return hotload::Result::Ok;
  }
  static hotload::Result actor_place(void* user, u32 actor, const f64* position, f32 yaw) {
    ActorHost* host = nullptr;
    const hotload::Result r = static_cast<Impl*>(user)->actor_host(actor, host);
    return r == hotload::Result::Ok ? host->place(actor, position, yaw) : r;
  }
  static hotload::Result actor_play(void* user, u32 actor, std::string_view clip, f32 fade_s,
                                    bool looping) {
    ActorHost* host = nullptr;
    const hotload::Result r = static_cast<Impl*>(user)->actor_host(actor, host);
    return r == hotload::Result::Ok ? host->play(actor, clip, fade_s, looping) : r;
  }
  static hotload::Result actor_stop(void* user, u32 actor, f32 fade_s) {
    ActorHost* host = nullptr;
    const hotload::Result r = static_cast<Impl*>(user)->actor_host(actor, host);
    return r == hotload::Result::Ok ? host->stop(actor, fade_s) : r;
  }
  static hotload::Result actor_speed(void* user, u32 actor, f32 speed) {
    ActorHost* host = nullptr;
    const hotload::Result r = static_cast<Impl*>(user)->actor_host(actor, host);
    return r == hotload::Result::Ok ? host->speed(actor, speed) : r;
  }
  static hotload::Result actor_state(void* user, u32 actor, hotload::ActorState& out) {
    ActorHost* host = nullptr;
    const hotload::Result r = static_cast<Impl*>(user)->actor_host(actor, host);
    return r == hotload::Result::Ok ? host->state(actor, out) : r;
  }
  static hotload::Result ground_height(void* user, f64 x, f64 z, f64* out) {
    Impl& self = *static_cast<Impl*>(user);
    if (!std::isfinite(x) || !std::isfinite(z)) return hotload::Result::InvalidArgument;
    if (self.ground == nullptr) return hotload::Result::Unsupported;
    ++self.ground_queries;
    return self.ground(self.ground_user, x, z, *out) ? hotload::Result::Ok
                                                     : hotload::Result::Unsupported;
  }
  // ABI 8: the height and the normal. The normal is central differences of the same height
  // function a half footprint either side of the point in x and z (the Walker's `ground_at` at
  // the nearest millimetre, so a slope is the one the walker would walk) rather than the drawn
  // triangle's: an animal's stance spans about a metre, and the lattice triangle under a point
  // tilts with every cell. The height is the centre's own query, `ground_height`'s to the bit.
  static hotload::Result ground_sample(void* user, f64 x, f64 z, hotload::GroundSample& io) {
    Impl& self = *static_cast<Impl*>(user);
    if (!std::isfinite(x) || !std::isfinite(z)) return hotload::Result::InvalidArgument;
    const f32 footprint =
        io.footprint_m == 0.0f ? hotload::k_ground_footprint_default_m : io.footprint_m;
    if (!(footprint > 0.0f) || footprint > hotload::k_ground_footprint_max_m)
      return hotload::Result::InvalidArgument;
    if (self.ground == nullptr) return hotload::Result::Unsupported;
    const f64 d = 0.5 * static_cast<f64>(footprint);
    f64 centre = 0.0, east = 0.0, west = 0.0, north = 0.0, south = 0.0;
    if (!self.ground(self.ground_user, x, z, centre) ||
        !self.ground(self.ground_user, x + d, z, east) ||
        !self.ground(self.ground_user, x - d, z, west) ||
        !self.ground(self.ground_user, x, z + d, north) ||
        !self.ground(self.ground_user, x, z - d, south)) {
      return hotload::Result::Unsupported;
    }
    ++self.ground_samples;
    const f64 baseline = 2.0 * d;
    const f64 gx = (east - west) / baseline;    // d(height)/dx
    const f64 gz = (north - south) / baseline;  // d(height)/dz
    const f64 inverse = 1.0 / std::sqrt(gx * gx + 1.0 + gz * gz);
    io.height = centre;
    io.normal[0] = static_cast<f32>(-gx * inverse);
    io.normal[1] = static_cast<f32>(inverse);
    io.normal[2] = static_cast<f32>(-gz * inverse);
    return hotload::Result::Ok;
  }
  static hotload::Result actor_place_aligned(void* user, u32 actor, const f64* position, f32 yaw,
                                             const f32* up, f32 max_tilt_rad) {
    ActorHost* host = nullptr;
    const hotload::Result r = static_cast<Impl*>(user)->actor_host(actor, host);
    return r == hotload::Result::Ok ? host->place_aligned(actor, position, yaw, up, max_tilt_rad)
                                    : r;
  }
  // ---- ABI 9: an actor's shape (apps.md, "Actors": the creator's services) ----
  // The runner judges what the ABI promises before anything reaches the animated world: the
  // handle, the count against the channels the actor's mesh has (`morph_info`), each weight finite
  // and within `k_morph_weight_limit`, the scale finite and within its range. A refusal leaves the
  // actor as it was. `GameActors` checks the same again for a caller that is not the runner.
  static hotload::Result actor_morph(void* user, u32 actor, const f32* weights, u32 count) {
    ActorHost* host = nullptr;
    const hotload::Result r = static_cast<Impl*>(user)->actor_host(actor, host);
    if (r != hotload::Result::Ok) return r;
    hotload::MorphInfo info;
    const hotload::Result channels = host->morph_info(actor, info);
    if (channels != hotload::Result::Ok) return channels;
    if (info.count == 0) return hotload::Result::Unsupported;
    if (count > info.count || (weights == nullptr && count > 0)) {
      return hotload::Result::InvalidArgument;
    }
    for (u32 c = 0; c < count; ++c) {
      if (!std::isfinite(weights[c]) || std::abs(weights[c]) > hotload::k_morph_weight_limit) {
        return hotload::Result::InvalidArgument;
      }
    }
    return host->morph(actor, weights, count);
  }
  static hotload::Result actor_scale(void* user, u32 actor, f32 scale) {
    ActorHost* host = nullptr;
    const hotload::Result r = static_cast<Impl*>(user)->actor_host(actor, host);
    if (r != hotload::Result::Ok) return r;
    if (!std::isfinite(scale) || scale < hotload::k_actor_scale_min ||
        scale > hotload::k_actor_scale_max) {
      return hotload::Result::InvalidArgument;
    }
    return host->scale(actor, scale);
  }
  static hotload::Result actor_morph_info(void* user, u32 actor, hotload::MorphInfo& io) {
    ActorHost* host = nullptr;
    const hotload::Result r = static_cast<Impl*>(user)->actor_host(actor, host);
    return r == hotload::Result::Ok ? host->morph_info(actor, io) : r;
  }
  // ---- ABI 11: an actor's animation detail and its clips (apps.md, "Actors"; A44) ----
  // The runner judges what the ABI promises before anything reaches the animated world: the
  // handle, a bias finite and within [0, k_actor_lod_bias_max], a seek's time finite.
  static hotload::Result actor_lod_bias(void* user, u32 actor, f32 bias) {
    ActorHost* host = nullptr;
    const hotload::Result r = static_cast<Impl*>(user)->actor_host(actor, host);
    if (r != hotload::Result::Ok) return r;
    if (!std::isfinite(bias) || bias < 0.0f || bias > hotload::k_actor_lod_bias_max) {
      return hotload::Result::InvalidArgument;
    }
    return host->lod_bias(actor, bias);
  }
  static hotload::Result actor_clip_info(void* user, u32 actor, hotload::ClipInfo& io) {
    ActorHost* host = nullptr;
    const hotload::Result r = static_cast<Impl*>(user)->actor_host(actor, host);
    return r == hotload::Result::Ok ? host->clip_info(actor, io) : r;
  }
  static hotload::Result actor_seek(void* user, u32 actor, f32 seconds) {
    ActorHost* host = nullptr;
    const hotload::Result r = static_cast<Impl*>(user)->actor_host(actor, host);
    if (r != hotload::Result::Ok) return r;
    if (!std::isfinite(seconds)) return hotload::Result::InvalidArgument;
    return host->seek(actor, seconds);
  }

  // ---- ABI 10: what a module can ask the world (apps.md, "What a module can ask the world") ----
  // The runner judges what the ABI promises — finite numbers, a unit direction, the ranges — and
  // the walker's collision and the water answer the rest.
  static bool finite3(const f64* p) noexcept {
    return std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2]);
  }
  // **The water along a cast** (`k_cast_water`): the segment sampled every quarter metre up to
  // `limit`, the first sample whose bottom (the centre less the radius) is at or below a wet
  // point's level found, and the crossing refined by eight halvings between it and the sample
  // before. Bounded: a 256 m cast is 1,025 water samples at most.
  bool water_along(WorldPos origin, Vec3 direction, f32 limit, f32 radius,
                   hotload::CastHit& hit) const noexcept {
    if (water == nullptr || !(limit > 0.0f)) return false;
    const auto under = [&](f32 s, hotload::WaterSample& sample) {
      const WorldPos p = origin + DVec3{direction * s};
      sample = hotload::WaterSample{};
      return water(water_user, p.x, p.z, sample) && sample.wet != 0 &&
             p.y - static_cast<f64>(radius) <= sample.level;
    };
    constexpr f32 k_step = 0.25f;
    const u32 steps = static_cast<u32>(std::ceil(limit / k_step));
    hotload::WaterSample sample;
    f32 before = 0.0f;
    for (u32 i = 0; i <= steps; ++i) {
      const f32 s = std::min(limit, static_cast<f32>(i) * k_step);
      if (!under(s, sample)) {
        before = s;
        continue;
      }
      f32 lo = before;
      f32 hi = s;
      if (i > 0) {
        hotload::WaterSample probe;
        for (u32 k = 0; k < 8; ++k) {
          const f32 mid = 0.5f * (lo + hi);
          if (under(mid, probe)) {
            hi = mid;
            sample = probe;
          } else {
            lo = mid;
          }
        }
      } else {
        hi = 0.0f;
      }
      const WorldPos p = origin + DVec3{direction * hi};
      hit.position[0] = p.x;
      hit.position[1] = p.y;
      hit.position[2] = p.z;
      hit.normal[0] = 0.0f;
      hit.normal[1] = 1.0f;
      hit.normal[2] = 0.0f;
      hit.distance = hi;
      hit.what = static_cast<u32>(hotload::WorldHit::Water);
      hit.index = sample.index;
      hit.instance = hotload::k_no_world_index;
      hit.entry = hotload::k_no_world_index;
      hit.mesh = hotload::k_no_world_index;
      return true;
    }
    return false;
  }
  static hotload::Result cast_any(void* user, const f64* origin, const f32* direction, f32 length,
                                  f32 radius, bool sphere, hotload::CastHit& hit) {
    Impl& self = *static_cast<Impl*>(user);
    const Vec3 d{direction[0], direction[1], direction[2]};
    const f32 norm = length_of(d);
    if (!finite3(origin) || !std::isfinite(d.x) || !std::isfinite(d.y) || !std::isfinite(d.z) ||
        !(std::fabs(norm - 1.0f) <= 1.0e-3f) || !std::isfinite(length) || !(length > 0.0f) ||
        length > hotload::k_cast_max_m ||
        (sphere &&
         (!std::isfinite(radius) || !(radius > 0.0f) || radius > hotload::k_cast_radius_max_m))) {
      return hotload::Result::InvalidArgument;
    }
    if (self.walker == nullptr) return hotload::Result::Unsupported;
    const i64 started = time::monotonic_ns();
    const WorldPos from{origin[0], origin[1], origin[2]};
    WalkCast c;
    if (!self.walker->cast(from, d, length, sphere ? radius : 0.0f, c)) {
      self.cast_ns += time::monotonic_ns() - started;
      return hotload::Result::Unsupported;
    }
    ++self.casts;
    hit.covered = c.covered ? 1u : 0u;
    hit.index = hotload::k_no_world_index;
    bool met = false;
    if (c.hit) {
      met = true;
      hit.position[0] = c.position.x;
      hit.position[1] = c.position.y;
      hit.position[2] = c.position.z;
      hit.normal[0] = c.normal.x;
      hit.normal[1] = c.normal.y;
      hit.normal[2] = c.normal.z;
      hit.distance = c.distance;
      hit.mesh = c.mesh;
      hit.instance = c.instance;
      hit.entry = c.entry;
      hit.what = c.what == 1   ? static_cast<u32>(hotload::WorldHit::Ground)
                 : c.what == 2 ? static_cast<u32>(c.instance != k_no_walk_index
                                                      ? hotload::WorldHit::Instance
                                                      : hotload::WorldHit::Placement)
                               : static_cast<u32>(hotload::WorldHit::None);
    }
    // The water's surface, when asked, short of whatever the collision met.
    if ((hit.flags & hotload::k_cast_water) != 0 &&
        self.water_along(from, d, c.hit ? c.distance : length, sphere ? radius : 0.0f, hit)) {
      met = true;
    }
    if (met) ++self.cast_hits;
    self.cast_ns += time::monotonic_ns() - started;
    return met ? hotload::Result::Ok : hotload::Result::NotFound;
  }
  static f32 length_of(Vec3 v) noexcept { return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z); }
  static hotload::Result cast_ray(void* user, const f64* origin, const f32* direction, f32 length,
                                  hotload::CastHit& hit) {
    return cast_any(user, origin, direction, length, 0.0f, false, hit);
  }
  static hotload::Result cast_sphere(void* user, const f64* origin, const f32* direction,
                                     f32 length, f32 radius, hotload::CastHit& hit) {
    return cast_any(user, origin, direction, length, radius, true, hit);
  }
  static hotload::Result water_at(void* user, f64 x, f64 z, hotload::WaterSample& io) {
    Impl& self = *static_cast<Impl*>(user);
    if (!std::isfinite(x) || !std::isfinite(z)) return hotload::Result::InvalidArgument;
    if (self.water == nullptr) return hotload::Result::Unsupported;
    const i64 started = time::monotonic_ns();
    const bool ok = self.water(self.water_user, x, z, io);
    ++self.water_queries;
    self.water_ns += time::monotonic_ns() - started;
    return ok ? hotload::Result::Ok : hotload::Result::Unsupported;
  }
  static hotload::Result supports_near(void* user, const f64* point, hotload::SupportQuery& q) {
    Impl& self = *static_cast<Impl*>(user);
    if (!finite3(point) || !std::isfinite(q.radius_m) || !(q.radius_m > 0.0f) ||
        q.radius_m > hotload::k_support_radius_max_m || !std::isfinite(q.min_size_m) ||
        q.min_size_m < 0.0f) {
      return hotload::Result::InvalidArgument;
    }
    if (self.walker == nullptr) return hotload::Result::Unsupported;
    const i64 started = time::monotonic_ns();
    const u32 room = q.capacity < k_max_walk_supports ? q.capacity : k_max_walk_supports;
    WalkSupports answer;
    if (!self.walker->supports(WorldPos{point[0], point[1], point[2]}, q.radius_m, q.min_size_m,
                               std::span<WalkSupport>(self.support_buffer, room), answer)) {
      self.support_ns += time::monotonic_ns() - started;
      return hotload::Result::Unsupported;
    }
    for (u32 i = 0; i < answer.count; ++i) {
      const WalkSupport& s = self.support_buffer[i];
      hotload::Support& o = q.out[i];
      o = hotload::Support{};
      o.position[0] = s.position.x;
      o.position[1] = s.position.y;
      o.position[2] = s.position.z;
      o.up[0] = s.up.x;
      o.up[1] = s.up.y;
      o.up[2] = s.up.z;
      o.size_m = s.size_m;
      o.distance = s.distance;
      o.kind = s.kind;
      o.what = static_cast<u32>(s.instance != k_no_walk_index ? hotload::WorldHit::Instance
                                                              : hotload::WorldHit::Placement);
      o.instance = s.instance;
      o.entry = s.entry;
      o.mesh = s.mesh;
      o.part = s.part;
      // ABI 12 (A45): the limb's axis there and the piece's name in the world; the module holder
      // writes them only to a module whose records reach them.
      o.along[0] = s.along.x;
      o.along[1] = s.along.y;
      o.along[2] = s.along.z;
      o.placement = s.placement;
      o.flags = hotload::k_support_has_along | hotload::k_support_has_placement;
    }
    q.count = answer.count;
    q.found = answer.found;
    q.covered = answer.covered ? 1u : 0u;
    ++self.support_queries;
    self.supports_returned += answer.count;
    self.support_ns += time::monotonic_ns() - started;
    return hotload::Result::Ok;
  }

  // Sound (roadmap S111): the session's stage answers (`GameSound`). A build without one hears
  // `Unsupported`, said once.
  static hotload::Result sound_clip(void* user, std::string_view name, u32* out, std::string*) {
    Impl& self = *static_cast<Impl*>(user);
    if (self.sound.clip != nullptr) return self.sound.clip(self.sound.user, name, *out);
    if (!self.sound_said) {
      self.sound_said = true;
      std::fprintf(stderr,
                   "engine-view: game: the module asks for sound, which this build does not "
                   "carry (the world_sound capability); its sound calls hear Unsupported\n");
    }
    return hotload::Result::Unsupported;
  }
  static hotload::Result sound_play(void* user, u32 clip, const f64* position, f32 gain, u32* out) {
    Impl& self = *static_cast<Impl*>(user);
    if (self.sound.play == nullptr) return hotload::Result::Unsupported;
    return self.sound.play(self.sound.user, clip, position, gain, *out);
  }
  static hotload::Result sound_stop(void* user, u32 voice) {
    Impl& self = *static_cast<Impl*>(user);
    if (self.sound.stop == nullptr) return hotload::Result::Unsupported;
    return self.sound.stop(self.sound.user, voice);
  }
};

GameRunner::GameRunner() : impl_(std::make_unique<Impl>()) {}
GameRunner::~GameRunner() {
  if (impl_->host) impl_->host->unload();
}

bool GameRunner::started() const noexcept { return impl_->host != nullptr; }
bool GameRunner::ended() const noexcept { return impl_->ended; }
bool GameRunner::failed() const noexcept { return impl_->failed; }
const std::string& GameRunner::error() const noexcept { return impl_->error; }
const JsonValue& GameRunner::result() const noexcept { return impl_->result; }
u32 GameRunner::runs() const noexcept { return impl_->runs; }
const GameHud& GameRunner::hud() const noexcept { return impl_->hud; }

bool GameRunner::new_run() {
  Impl& g = *impl_;
  if (!g.host || !g.ended || g.failed) return false;
  if (!g.host->reset_state()) return false;
  g.results.push_back(std::move(g.result));
  g.result = JsonValue();
  g.ended = false;
  g.hud.clear_all();  // the next tick says the new run's, its elements too
  g.move_white(g.scene_white, g.scene_white_degree);  // the state that moved it is gone (R400)
  g.accumulation.restart(g.graphics);                 // and the setting's (R496)
  ++g.runs;
  return true;
}
u64 GameRunner::ticks() const noexcept { return impl_->ticks; }

bool GameRunner::start(const Config& config, const input::ActionMap& map, u32 tick_hz,
                       std::string* error) {
  Impl& g = *impl_;
  g.config = config;
  g.accumulation.begin(config.accumulation);
  g.map = &map;
  g.tick_hz = tick_hz > 0 ? tick_hz : 240u;
  g.dt = 1.0 / static_cast<f64>(g.tick_hz);
  g.fast = map.find_action("fast");

  hotload::HostConfig host_config;
  host_config.shadow_directory = config.shadow_directory;
  host_config.fixed_step = g.dt;
  g.host = std::make_unique<hotload::ModuleHost>(std::move(host_config));
  hotload::ModuleHost& host = *g.host;
  hotload::GameServices services;
  services.user = &g;
  services.action = &Impl::action;
  services.hud_text = &Impl::hud_text;
  services.hud_meter = &Impl::hud_meter;
  services.end_run = &Impl::end_run;
  services.nearest_placement = &Impl::nearest;
  services.prop_mesh = &Impl::prop_mesh;
  services.prop_place = &Impl::prop_place;
  services.prop_move = &Impl::prop_move;
  services.prop_remove = &Impl::prop_remove;
  services.nearest_prop = &Impl::nearest_prop;
  services.walker_set = &Impl::walker_set;
  services.walker_teleport = &Impl::walker_teleport;
  services.sound_clip = &Impl::sound_clip;
  services.sound_play = &Impl::sound_play;
  services.sound_stop = &Impl::sound_stop;
  services.hud_element = &Impl::hud_element;
  services.hud_remove = &Impl::hud_remove;
  services.graphics_state = &Impl::graphics_state;
  services.request_graphics = &Impl::request_graphics;
  services.actor_find = &Impl::actor_find;
  services.actor_spawn = &Impl::actor_spawn;
  services.actor_place = &Impl::actor_place;
  services.actor_play = &Impl::actor_play;
  services.actor_stop = &Impl::actor_stop;
  services.actor_speed = &Impl::actor_speed;
  services.actor_state = &Impl::actor_state;
  services.ground_height = &Impl::ground_height;
  services.hud_image = &Impl::hud_image;
  services.hud_font = &Impl::hud_font;
  services.actor_place_aligned = &Impl::actor_place_aligned;
  services.ground_sample = &Impl::ground_sample;
  services.actor_morph = &Impl::actor_morph;
  services.actor_scale = &Impl::actor_scale;
  services.actor_morph_info = &Impl::actor_morph_info;
  services.cast_ray = &Impl::cast_ray;
  services.cast_sphere = &Impl::cast_sphere;
  services.water_at = &Impl::water_at;
  services.supports_near = &Impl::supports_near;
  services.actor_lod_bias = &Impl::actor_lod_bias;
  services.actor_clip_info = &Impl::actor_clip_info;
  services.actor_seek = &Impl::actor_seek;
  services.door_nearest = &Impl::door_nearest;
  services.door_state = &Impl::door_state;
  services.door_toggle = &Impl::door_toggle;
  services.wind_state = &Impl::wind_state;
  services.wind_set = &Impl::wind_set;
  services.wind_gust = &Impl::wind_gust;
  host.set_game_services(services);

  const auto refuse = [&](const std::string& why) {
    if (error != nullptr) *error = why;
    host.unload();
    g.host.reset();
    return false;
  };
  const hotload::Status status = host.load(config.module);
  if (status != hotload::Status::Ok) {
    return refuse("the module host refused " + config.module + " (" + hotload::status_name(status) +
                  "): " + host.last_error());
  }
  if (host.find<hotload::TickFn>("game_tick", g.game_tick) != hotload::Status::Ok) {
    return refuse(config.module +
                  " exports no game_tick (a TickFn: void(ModuleContext*, View, "
                  "f32)), which is what the runner calls every tick");
  }
  g.view = host.bind(g.state);
  // ABI 7's optional exports: absent is the default, a module of 3 to 6 has neither.
  if (host.find<hotload::LoadingFn>("game_loading", g.game_loading) != hotload::Status::Ok)
    g.game_loading = hotload::FunctionId{};
  // ABI 13's optional export: absent, every door the walker's interact asks goes.
  if (host.find<hotload::DoorFn>("game_door", g.game_door) != hotload::Status::Ok)
    g.game_door = hotload::FunctionId{};
  hotload::FunctionId milestone;
  if (host.find<hotload::MilestoneFn>("game_ready_milestone", milestone) == hotload::Status::Ok) {
    const u32 m = host.function<hotload::MilestoneFn>(milestone)(host.context());
    if (m >= hotload::k_game_milestones) {
      return refuse(config.module + "'s game_ready_milestone named " + std::to_string(m) +
                    ", which is no milestone (0..7)");
    }
    g.ready_milestone = m;
  }

  // --game-state: the state as the last run left it, through the descriptor (unknown fields
  // ignored, missing ones at their defaults: the reload's rules). A replay of a `--game` recording
  // restores what its header says the live session restored, and never the file.
  JsonValue file;
  bool have_file = false;
  std::string source = "--game-state " + config.state_file;
  if (config.restore_from_header) {
    source = "the recording's restored state";
    if (config.restore != nullptr && config.restore->is_object()) {
      file = *config.restore;
      have_file = true;
    }
    if (!config.state_file.empty() && io::exists(config.state_file)) {
      std::fprintf(stderr,
                   "engine-view: game: replaying a --game recording restores what the recording "
                   "restored, not %s (which is written at the end)\n",
                   config.state_file.c_str());
    }
  } else if (!config.state_file.empty() && io::exists(config.state_file)) {
    std::string text;
    if (io::read_file(config.state_file, text) != io::Status::Ok || !parse_json(text, file).ok ||
        !file.is_object()) {
      return refuse("--game-state " + config.state_file + " is not a JSON object");
    }
    have_file = true;
  }
  if (have_file) {
    const JsonValue* format = file.find("format");
    const JsonValue* type = file.find("type");
    const JsonValue* saved = file.find("state");
    const schema::TypeInfo* state_type = host.state_type();
    if (format == nullptr || !format->is_string() || format->as_string() != k_state_format ||
        saved == nullptr) {
      return refuse(source + " is not an " + k_state_format + " file");
    }
    if (state_type == nullptr || type == nullptr || !type->is_string() ||
        type->as_string() != std::string_view(state_type->qualified_name)) {
      return refuse(source + " holds " +
                    (type != nullptr && type->is_string() ? std::string(type->as_string())
                                                          : std::string("no type")) +
                    ", and the module keeps " +
                    (state_type != nullptr ? state_type->qualified_name : "no state"));
    }
    schema::ReadContext context;
    context.options.ignore_unknown_fields = true;
    if (!schema::from_json(*state_type, host.context()->state, *saved, context) || !context.ok()) {
      return refuse(source + ": " +
                    (context.diagnostics.empty() ? std::string("the state did not read")
                                                 : context.diagnostics.front().path + ": " +
                                                       context.diagnostics.front().message));
    }
    // The props the last run left placed (game_props.h), back in their slots at their ids before
    // the first tick, so the module's state — which may hold those ids — means what it meant.
    if (const JsonValue* props = file.find("props"); props != nullptr) {
      std::string why;
      if (!g.props.from_json(*props, &why)) {
        return refuse(source + ": " + why);
      }
    }
    // The actors (ABI 5) are applied by the animated world once it is bound (`restored_actors`);
    // here only their names, so a file naming an actor the scene does not is refused before any
    // device, as a prop is.
    if (const JsonValue* actors = file.find("actors"); actors != nullptr) {
      if (!actors->is_array()) return refuse(source + ": actors: not an array");
      for (u32 i = 0; i < actors->size(); ++i) {
        const JsonValue* name = (*actors)[i].find("name");
        if (name == nullptr || !name->is_string()) {
          return refuse(source + ": actors[" + std::to_string(i) + "] has no name");
        }
        bool declared = false;
        for (const DeclaredActor& a : g.declared_actors)
          declared = declared || a.name == name->as_string();
        if (!declared) {
          return refuse(source + ": actors[" + std::to_string(i) + "] is '" +
                        std::string(name->as_string()) + "', which the scene does not name");
        }
      }
    }
    // The session (version 2): the walker's pose and scales and the clock. A version 1 file has
    // none, and its session starts where the flags say; a block of a later version is refused
    // rather than half read.
    if (const JsonValue* session = file.find("session"); session != nullptr) {
      std::string why;
      if (!Impl::read_session(*session, g.saved, why)) return refuse(source + ": session: " + why);
      g.has_saved = true;
    }
    g.restored_from = file;
    g.restored = true;
  }
  return true;
}

void GameRunner::set_clock(f64 sun_offset_s, f64 sun_rate, f64 epoch_s, f64 world_rate,
                           f64 clock_start_s) noexcept {
  Impl& g = *impl_;
  g.clock_start_s = clock_start_s;
  g.sun_offset_s = sun_offset_s;
  g.sun_rate = sun_rate > 0.0 ? sun_rate : 0.0;
  g.ground_time_s = epoch_s;
  g.world_rate = world_rate > 0.0 ? world_rate : 0.0;
  g.world_start_rate = g.world_rate;
  // A restored clock: the sky's hour where it stood whatever this session's epoch (a restored
  // ground starts at the saved surface time) and `--time-of-day` offset are — the day's seconds are
  // what is left of the saved hour past them — at the rates the keys had left, and the world clock
  // where it stood, so the waves, the smoke and the sway carry on from their phase.
  if (g.has_saved) {
    g.day_s = (g.saved.sky_time_s - epoch_s) - sun_offset_s;
    g.sun_rate = g.saved.sun_rate > 0.0 ? g.saved.sun_rate : 0.0;
    g.world_time_s = g.saved.world_time_s;
    g.world_rate = g.saved.world_rate;
    g.world_start_rate = g.world_rate;
  }
}

const GameRunner::SavedSession* GameRunner::restored_session() const noexcept {
  return impl_->has_saved ? &impl_->saved : nullptr;
}

const JsonValue& GameRunner::restored_json() const noexcept { return impl_->restored_from; }

void GameRunner::apply_pose(const SavedSession& saved, SessionHeader& header) noexcept {
  header.start.position = saved.eye;
  header.start.yaw = saved.yaw;
  header.start.pitch = saved.pitch;
  header.walking = saved.walking;
}

void GameRunner::note_surface_time(f64 surface_time_s) noexcept {
  impl_->surface_time_s = surface_time_s;
  impl_->have_surface_time = true;
}

void GameRunner::set_time_rate(f64 time_rate) noexcept { impl_->time_rate = time_rate; }

void GameRunner::set_graphics(const hotload::GraphicsState& state, bool ray_tracing_available,
                              bool hdr_available) noexcept {
  Impl& g = *impl_;
  g.graphics = state;
  g.graphics.size = sizeof(hotload::GraphicsState);
  g.have_graphics = true;
  g.rt_available = ray_tracing_available;
  g.hdr_available = hdr_available;
  // A state naming no white is one that is off.
  g.scene_white = gfx::DisplayWhite::Off;
  (void)gfx::parse_display_white(state.white, g.scene_white);
  g.scene_white_degree = state.white_degree;
  g.move_white(g.scene_white, g.scene_white_degree);
  g.accumulation.said(g.graphics);
}

bool GameRunner::moved_white(gfx::DisplayWhite& white, f32& degree) const noexcept {
  const Impl& g = *impl_;
  if (!g.have_graphics || g.graphics.white_movable == 0) return false;
  white = g.white;
  degree = g.graphics.white_degree;
  return true;
}

void GameRunner::say_white(const renderer::ResolvedSettings& resolved,
                           hotload::GraphicsState& state) noexcept {
  copy_text(state.white, sizeof(state.white), gfx::display_white_name(resolved.white));
  state.white_degree = resolved.white_degree;
  state.white_movable = resolved.white_by_scene ? 1u : 0u;  // the run's own white is not a game's
}

void GameRunner::hand_white(renderer::SceneRenderer& renderer) const noexcept {
  gfx::DisplayWhite white = gfx::DisplayWhite::Off;
  f32 degree = 1.0f;
  if (moved_white(white, degree)) (void)renderer.move_white(white, degree);
}

void GameRunner::hand_graphics(renderer::SceneRenderer& renderer) {
  hand_white(renderer);
  if (impl_->have_graphics) impl_->accumulation.hand(renderer, impl_->graphics);
}

JsonValue GameRunner::accumulation_recording() const {
  return impl_->have_graphics ? impl_->accumulation.recording() : JsonValue();
}

u32 GameRunner::graphics_requests() const noexcept { return impl_->requests; }

void GameRunner::note_render_frame(f64 interval_ms) noexcept {
  if (!std::isfinite(interval_ms) || interval_ms <= 0.0) return;
  auto& s = impl_->state;
  s.render_frame_ms = interval_ms;
  ++s.render_frame_serial;
  s.render_elapsed_s += interval_ms / 1000.0;
}
void GameRunner::set_graphics_size(u32 width, u32 height) noexcept {
  impl_->graphics.width = width;
  impl_->graphics.height = height;
}
void GameRunner::set_graphics_display(std::string_view name, bool hdr) noexcept {
  Impl& g = *impl_;
  if (!g.have_graphics) return;
  copy_text(g.graphics.display, sizeof(g.graphics.display), name);
  g.graphics.hdr = hdr ? 1u : 0u;
  g.hdr_available = hdr;
}

f64 GameRunner::sun_time_s() const noexcept { return impl_->sun_offset_s + impl_->day_s; }
f64 GameRunner::day_s() const noexcept { return impl_->day_s; }
f64 GameRunner::sun_rate() const noexcept { return impl_->sun_rate; }
u32 GameRunner::rate_changes() const noexcept { return impl_->rate_changes; }
f64 GameRunner::world_time_s() const noexcept { return impl_->world_time_s; }
f64 GameRunner::world_rate() const noexcept { return impl_->world_rate; }
f64 GameRunner::world_start_rate() const noexcept { return impl_->world_start_rate; }
u32 GameRunner::world_rate_changes() const noexcept { return impl_->world_rate_changes; }

void GameRunner::set_placements(PlacementQuery query, void* user, PlacementStats stats) noexcept {
  impl_->placements = query;
  impl_->placements_user = user;
  impl_->placement_stats = stats;
}

GameProps& GameRunner::props() noexcept { return impl_->props; }
const GameProps& GameRunner::props() const noexcept { return impl_->props; }

void GameRunner::declare_actors(const Vector<DeclaredActor>& actors) {
  impl_->declared_actors = actors;
}
const Vector<DeclaredActor>& GameRunner::declared_actors() const noexcept {
  return impl_->declared_actors;
}
void GameRunner::set_actors(ActorHost* actors) noexcept { impl_->actors = actors; }
const JsonValue* GameRunner::restored_actors() const noexcept {
  const Impl& g = *impl_;
  if (!g.restored || !g.restored_from.is_object()) return nullptr;
  return g.restored_from.find("actors");
}
void GameRunner::set_ground(GroundQuery query, void* user) noexcept {
  impl_->ground = query;
  impl_->ground_user = user;
}

void GameRunner::set_walker(const Walker* walker) noexcept { impl_->walker = walker; }

void GameRunner::set_water(WaterQueryFn query, const void* user) noexcept {
  impl_->water = query;
  impl_->water_user = user;
}

const std::string& GameRunner::module_name() const noexcept {
  static const std::string none;
  return impl_->host ? impl_->host->module_name() : none;
}

u32 GameRunner::build() const noexcept { return impl_->host ? impl_->host->generation() : 0u; }

void GameRunner::set_session(FlySession* session) noexcept {
  Impl& g = *impl_;
  g.session = session;
  // The restored speed scales, on the walker before the session's first tick, in a live session
  // and its replay alike (both restore the same block), so the first tick walks as the saved run's
  // last did. 1 and 1 — every session that restored nothing — leaves the walker untouched.
  if (session != nullptr && g.has_saved &&
      (g.saved.speed_scale != 1.0f || g.saved.sprint_scale != 1.0f)) {
    g.speed_scale = g.saved.speed_scale;
    g.sprint_scale = g.saved.sprint_scale;
    session->set_walk_scale(g.speed_scale, g.sprint_scale);
  }
}

void GameRunner::observe(void* user, const FlySession& session, const input::InputState& input) {
  GameRunner& self = *static_cast<GameRunner*>(user);
  Impl& g = *self.impl_;
  GameTickInput in;
  in.tick = session.tick().value;
  in.eye = session.state().position;
  in.feet = in.eye;
  in.heading = session.state().yaw;
  in.pitch = session.state().pitch;
  in.walking = session.walking();
  in.input = &input;
  const Walker* walker = session.walker();
  // The casts and the supports (ABI 10) are the session's walker's collision, whether it walks or
  // flies: its ring is updated from its own feet, so it holds the tiles round where it stands.
  if (walker != nullptr) g.walker = walker;
  if (walker != nullptr && session.walking()) {
    in.feet = walker->feet();
    in.on_ground = walker->on_ground();
    in.sprinting = g.fast != input::k_invalid_action && input.held(g.fast);
    const f64 walked = walker->stats().distance_m;
    in.moved_m = walked - g.walked_before;
    g.walked_before = walked;
  } else if (walker != nullptr) {
    g.walked_before = walker->stats().distance_m;
  }
  in.sun_slower = session.control_presses(ViewControl::sun_slower);
  in.sun_faster = session.control_presses(ViewControl::sun_faster);
  in.world_slower = session.control_presses(ViewControl::dunes_slower);
  in.world_faster = session.control_presses(ViewControl::dunes_faster);
  const i64 started = time::monotonic_ns();
  self.tick(in);
  g.tick_ns += time::monotonic_ns() - started;
  // The session's sound, after the module: this tick's plays sound in this tick's block, heard
  // from the camera, and the world's voices described from this tick's wind (S112). Every tick,
  // held or ended: the sound runs on as the clocks do.
  const i64 sound_started = time::monotonic_ns();
  // The walker only while the session walks: a flying session keeps its walker attached, and
  // its eye is no walker's (S114-M2).
  if (g.sound.walker != nullptr)
    g.sound.walker(g.sound.user, session.walking() ? session.walker() : nullptr);
  if (g.sound.wind != nullptr)
    g.sound.wind(g.sound.user, session.wind().live(), self.sun_time_s(), self.world_time_s());
  if (g.sound.tick != nullptr) g.sound.tick(g.sound.user, in.eye, in.heading, in.pitch);
  g.sound_ns += time::monotonic_ns() - sound_started;
}

void GameRunner::set_sound(const GameSound& sound) noexcept { impl_->sound = sound; }
void GameRunner::attach_sound(const renderer::SceneData& scene) noexcept {
  if (impl_->sound.scene != nullptr) impl_->sound.scene(impl_->sound.user, scene);
}
void GameRunner::attach_sound_tiles(void* placements) noexcept {
  if (impl_->sound.tiles != nullptr) impl_->sound.tiles(impl_->sound.user, placements);
}
i64 GameRunner::sound_ns() const noexcept { return impl_->sound_ns; }

i64 GameRunner::tick_ns() const noexcept { return impl_->tick_ns; }

bool GameRunner::has_loading() const noexcept { return impl_->host && impl_->game_loading.valid(); }

void GameRunner::loading(const hotload::GameLoadProgress& progress) {
  Impl& g = *impl_;
  if (!g.host || !g.game_loading.valid() || g.failed) return;
  hotload::ModuleHost& host = *g.host;
  host.function<hotload::LoadingFn>(g.game_loading)(host.context(), &progress);
  ++g.loading_calls;
  std::string failure = host.take_failure();
  if (!failure.empty()) {
    g.failed = true;
    g.ended = true;
    g.error = "game_loading failed: " + failure;
  }
}

bool GameRunner::walk_door_ask(void* context, const WalkDoor& door, bool open) {
  Impl& g = *static_cast<GameRunner*>(context)->impl_;
  if (!g.host || !g.game_door.valid() || g.failed) return true;
  hotload::ModuleHost& host = *g.host;
  hotload::DoorRequest request;
  request.open = open ? 1u : 0u;
  request.door = Impl::door_state_of(door);
  ++g.door_asks;
  const u32 yes = host.function<hotload::DoorFn>(g.game_door)(host.context(), &request);
  std::string failure = host.take_failure();
  if (!failure.empty()) {
    g.failed = true;
    g.ended = true;
    g.error = "game_door failed: " + failure;
    return false;
  }
  if (yes == 0) ++g.door_refused;
  return yes != 0;
}
u32 GameRunner::ready_milestone() const noexcept { return impl_->ready_milestone; }

void GameRunner::hold(u64 until_tick) noexcept {
  impl_->held = true;
  impl_->hold_until = until_tick;
}

void GameRunner::release() noexcept { impl_->held = false; }

bool GameRunner::held() const noexcept { return impl_->held; }

u64 GameRunner::first_tick() const noexcept { return impl_->first_tick; }

void GameRunner::tick(const GameTickInput& in) {
  Impl& g = *impl_;
  if (!g.host) return;
  // ABI 7's hold: nothing of the module runs until the milestone it asked for (or, replayed, the
  // tick the live session released it at).
  if (g.held && g.hold_until != 0 && in.tick >= g.hold_until) g.held = false;
  if (g.held) {
    ++g.held_ticks;
    return;
  }
  if (!g.ticked) {
    g.ticked = true;
    g.first_tick = in.tick;
  }
  // The rate keys at the ticks they were pressed on: a rung of the day's ladder (`[`, `]`) or of
  // the world's (`,`, `.`) each, as the window's `step_rate` does (time_controls.h); then the day
  // moves by this tick's real seconds at the sun rate now, and the world by them at the world rate
  // now. The presses arrive as running counts; anything past the count already acted on is new. The
  // clocks step whether or not the run has ended: the frame draws the sky and the world from them,
  // and a result panel's sky keeps turning; only the module is not ticked past `end_run`.
  while (g.last_slower < in.sun_slower) {
    ++g.last_slower;
    g.sun_rate = ladder_step(k_sun_ladder, g.sun_rate, false);
    ++g.rate_changes;
  }
  while (g.last_faster < in.sun_faster) {
    ++g.last_faster;
    g.sun_rate = ladder_step(k_sun_ladder, g.sun_rate, true);
    ++g.rate_changes;
  }
  while (g.last_world_slower < in.world_slower) {
    ++g.last_world_slower;
    const f64 next = ladder_step(k_world_ladder, g.world_rate, false);
    if (next != g.world_rate) ++g.world_rate_changes;
    g.world_rate = next;
  }
  while (g.last_world_faster < in.world_faster) {
    ++g.last_world_faster;
    const f64 next = ladder_step(k_world_ladder, g.world_rate, true);
    if (next != g.world_rate) ++g.world_rate_changes;
    g.world_rate = next;
  }
  g.day_s += g.sun_rate * g.dt;
  g.world_time_s += g.world_rate * g.dt;

  game::GameTick& t = g.state;
  // The clock's fields first, so the summary's `clock` is the frame's whether or not the module
  // is ticked below.
  // `world_time_s` is the world clock (R88; until 2026-10-20 it was the sky's hour, which is
  // `sky_time_s` now); `day_fraction` is the sky's.
  t.sun_time_s = g.sun_offset_s + g.day_s;
  t.sky_time_s = g.ground_time_s + t.sun_time_s;
  t.world_time_s = g.world_time_s;
  // The sky clock's own day (clocks.h): 0 at its midnight, which under a sky by place and civil
  // time (W185) is the scene's clock's and not its game time 0.
  t.day_fraction = renderer::day_fraction_of(t.sky_time_s, g.clock_start_s);
  t.day_length_s = renderer::day_length_of_rate(g.sun_rate);
  t.world_rate = g.world_rate;
  // The pose the state file keeps (`SavedSession`), the tick's whether or not the module runs.
  g.last_eye = in.eye;
  g.last_yaw = in.heading;
  g.last_pitch = in.pitch;
  g.last_walking = in.walking;
  g.have_pose = true;
  if (g.ended) return;  // the run is over: the module said so, or failed
  t.tick = in.tick;
  t.dt = g.dt;
  t.eye = DVec3{in.eye.x, in.eye.y, in.eye.z};
  t.feet = DVec3{in.feet.x, in.feet.y, in.feet.z};
  t.heading = in.heading;
  t.pitch = in.pitch;
  t.walking = in.walking;
  t.on_ground = in.on_ground;
  t.sprinting = in.sprinting;
  t.moved_m = in.moved_m;
  u64 pressed = 0;
  u64 held = 0;
  u64 released = 0;
  if (in.input != nullptr) {
    for (u32 a = 0; a < g.action_count; ++a) {
      const input::ActionId id = g.actions[a].id;
      if (id == input::k_invalid_action) continue;
      const u64 bit = u64{1} << a;
      if (in.input->pressed(id)) pressed |= bit;
      if (in.input->held(id)) held |= bit;
      if (in.input->released(id)) released |= bit;
    }
  }
  t.actions_pressed = pressed;
  t.actions_held = held;
  t.actions_released = released;
  g.feet = in.feet;

  // This tick's HUD is the module's to say again.
  g.hud.clear();  // the lines and meters; the elements are retained until the module removes them
  g.hud.tick = in.tick;
  g.current_tick = in.tick;
  hotload::ModuleHost& host = *g.host;
  host.set_time(in.tick, g.dt);
  host.function<hotload::TickFn>(g.game_tick)(host.context(), g.view, static_cast<f32>(g.dt));
  ++g.ticks;
  g.last_tick = in.tick;
  std::string failure = host.take_failure();
  if (!failure.empty() && !g.failed) {
    g.failed = true;
    g.ended = true;
    g.error = "game_tick failed at tick " + std::to_string(in.tick) + ": " + failure;
  }
}

u32 GameRunner::poll() {
  Impl& g = *impl_;
  if (!g.host) return 0;
  const hotload::HostStats stats_before = g.host->stats();
  const u32 swapped = g.host->poll_changes();
  if (swapped != 0) {
    ++g.reloads;
    const hotload::ReloadReport& r = g.host->last_report();
    std::string added;
    for (const std::string& f : r.added)
      added += (added.empty() ? "" : ", ") + f;
    std::fprintf(stderr, "engine-view: game: %s rebuilt and swapped in (build %u%s%s)\n",
                 g.host->module_name().c_str(), r.generation, added.empty() ? "" : "; added ",
                 added.c_str());
    return 1;
  }
  if (g.host->stats().failed_loads != stats_before.failed_loads) {
    ++g.refused_reloads;
    g.last_refusal = g.host->last_error();
    std::fprintf(stderr, "engine-view: game: a rebuild was refused, the old build runs on: %s\n",
                 g.last_refusal.c_str());
  }
  return 0;
}

JsonValue GameRunner::state_json() const {
  JsonValue out;
  if (impl_->host) (void)impl_->host->state_json(out);
  return out;
}

bool GameRunner::finish(std::string* error) {
  Impl& g = *impl_;
  if (!g.host) return true;
  bool ok = true;
  // The sound's WAV (`--audio-out`) finished first, so a failure to write it is said with the rest.
  if (g.sound.finish != nullptr && !g.sound.finish(g.sound.user, error)) ok = false;
  if (!g.config.state_file.empty() && g.host->state_type() != nullptr) {
    JsonValue file = JsonValue::object();
    file.set("format", k_state_format);
    file.set("version", k_state_version);
    file.set("module", g.host->module_name());
    file.set("type", g.host->state_type()->qualified_name);
    file.set("tick", g.last_tick);
    file.set("state", state_json());
    file.set("props", g.props.to_json());
    // The actors (ABI 5): each one's placement and player as the last tick left them, for a cold
    // restore; a session whose world never bound keeps what it restored, as the session block does.
    if (g.actors != nullptr) {
      file.set("actors", g.actors->to_json());
    } else if (const JsonValue* restored =
                   g.restored_from.is_object() ? g.restored_from.find("actors") : nullptr;
               restored != nullptr) {
      file.set("actors", *restored);
    }
    // The session (version 2): only once a tick has said where the walker is, so a run that never
    // ticked does not save a pose of zeros over a good one.
    if (g.have_pose) {
      file.set("session", Impl::session_json(g));
    } else if (g.has_saved && g.restored_from.find("session") != nullptr) {
      file.set("session", *g.restored_from.find("session"));
    }
    const io::Status status = io::write_file(
        g.config.state_file, write_json(file, JsonWriteOptions{.pretty = true}) + "\n");
    if (status != io::Status::Ok) {
      ok = false;
      if (error != nullptr) {
        *error = "cannot write --game-state " + g.config.state_file + ": " +
                 std::string(io::status_name(status));
      }
    }
  }
  return ok;
}

JsonValue GameRunner::summary_json() const {
  const Impl& g = *impl_;
  JsonValue out = JsonValue::object();
  out.set("module", g.config.module);
  if (!g.host) {
    out.set("loaded", false);
    out.set("error", g.error);
    return out;
  }
  out.set("loaded", true);
  out.set("name", g.host->module_name());
  out.set("build", g.host->generation());
  out.set("reloads", g.reloads);
  // ABI 7: the module's own loading screen and the hand-over it asked for.
  out.set("loading_calls", g.loading_calls);
  out.set("ready_milestone", g.ready_milestone);
  out.set("held_ticks", g.held_ticks);
  out.set("first_tick", g.first_tick);
  out.set("refused_reloads", g.refused_reloads);
  out.set("last_refusal", g.last_refusal);
  out.set("ticks", g.ticks);
  out.set("last_tick", g.last_tick);
  JsonValue actions = JsonValue::array();
  for (u32 a = 0; a < g.action_count; ++a)
    actions.push_back(JsonValue(g.actions[a].name));
  out.set("actions", std::move(actions));
  out.set("ended", g.ended);
  out.set("result", g.result);
  out.set("runs", g.runs);
  out.set("results", g.results);
  out.set("error", g.error);
  out.set("state_file", g.config.state_file);
  out.set("restored", g.restored);
  out.set("restored_session", g.has_saved);
  // What the next save writes as the session block (state file version 2).
  if (g.have_pose) out.set("session", Impl::session_json(g));
  out.set("state", state_json());
  JsonValue hud = g.hud.to_json();
  hud.set("element_sets", g.hud_sets);
  hud.set("element_removes", g.hud_removes);
  hud.set("element_refused", g.hud_refused);
  out.set("hud", std::move(hud));
  out.set("abi", g.host->module_abi());
  JsonValue clock = JsonValue::object();
  clock.set("sun_time_s", g.state.sun_time_s);
  clock.set("world_time_s", g.state.world_time_s);
  clock.set("sky_time_s", g.state.sky_time_s);
  clock.set("day_fraction", g.state.day_fraction);
  clock.set("sun_rate", g.sun_rate);
  clock.set("day_length_s", g.state.day_length_s);
  clock.set("world_rate", g.world_rate);
  clock.set("world_rate_changes", g.world_rate_changes);
  clock.set("rate_changes", g.rate_changes);
  out.set("clock", std::move(clock));
  JsonValue placements = JsonValue::object();
  placements.set("queries", g.placement_queries);
  placements.set("found", g.placement_hits);
  placements.set("refused", g.placement_refused);
  placements.set("max_radius_m", k_max_placement_query_m);
  u64 generated = 0;
  f64 generate_ms = 0.0;
  if (g.placement_stats != nullptr) g.placement_stats(g.placements_user, generated, generate_ms);
  placements.set("generated", generated);
  placements.set("generate_ms", generate_ms);
  placements.set("world", g.placements != nullptr);
  out.set("placements", std::move(placements));
  out.set("props", g.props.summary_json());
  // The sound (S111): the stage's mode, clips and counts; null in a build without one.
  out.set("sound", g.sound.summary != nullptr ? g.sound.summary(g.sound.user) : JsonValue());
  // The actors (ABI 5): every bound actor where it stands, its clip, playhead and pose hash, and
  // its path sampled a quarter-second at a time; and what the module called. Without a bound
  // world, the names the scene declared.
  if (g.actors != nullptr) {
    out.set("actors", g.actors->summary_json());
    JsonValue calls = g.actors->calls_json();
    calls.set("ground_queries", g.ground_queries);
    calls.set("ground_samples", g.ground_samples);
    out.set("actor_calls", std::move(calls));
  } else {
    JsonValue names = JsonValue::array();
    for (const DeclaredActor& a : g.declared_actors) {
      JsonValue actor = JsonValue::object();
      actor.set("name", a.name);
      actor.set("instance", a.instance);
      names.push_back(std::move(actor));
    }
    out.set("actors", std::move(names));
    JsonValue calls = JsonValue::object();
    calls.set("bound", false);
    calls.set("ground_queries", g.ground_queries);
    calls.set("ground_samples", g.ground_samples);
    out.set("actor_calls", std::move(calls));
  }
  out.set("ground", g.ground != nullptr);
  // What the module asked of the world (ABI 10, A43), and the wall time on the tick's thread.
  JsonValue world = JsonValue::object();
  world.set("collision", g.walker != nullptr);
  world.set("water", g.water != nullptr);
  world.set("casts", g.casts);
  world.set("cast_hits", g.cast_hits);
  world.set("cast_us", static_cast<f64>(g.cast_ns) / 1000.0);
  world.set("water_queries", g.water_queries);
  world.set("water_us", static_cast<f64>(g.water_ns) / 1000.0);
  world.set("support_queries", g.support_queries);
  world.set("supports_returned", g.supports_returned);
  world.set("support_us", static_cast<f64>(g.support_ns) / 1000.0);
  out.set("world_queries", std::move(world));
  JsonValue walker = JsonValue::object();
  walker.set("sets", g.walker_sets);
  walker.set("teleports", g.teleports);
  walker.set("speed_scale", JsonValue(g.speed_scale));
  walker.set("sprint_scale", JsonValue(g.sprint_scale));
  walker.set("session", g.session != nullptr);
  out.set("walker", std::move(walker));
  // The graphics a module reads (ABI 4) and what it asked for: recorded, and applied by nothing yet
  // but the white (ABI 14) and the accumulation (ABI 15), which are where the game last moved them.
  JsonValue graphics = JsonValue::object();
  graphics.set("known", g.have_graphics);
  graphics.set("render_frame_ms", g.state.render_frame_ms);
  graphics.set("render_frame_serial", g.state.render_frame_serial);
  graphics.set("render_elapsed_s", g.state.render_elapsed_s);
  if (g.have_graphics) {
    const hotload::GraphicsState& s = g.graphics;
    graphics.set("raster", std::string_view(s.raster));
    graphics.set("shadows", std::string_view(s.shadows));
    graphics.set("present", std::string_view(s.present));
    graphics.set("display", std::string_view(s.display));
    graphics.set("tier", std::string_view(s.tier));
    graphics.set("width", s.width);
    graphics.set("height", s.height);
    graphics.set("ray_tracing", s.ray_tracing != 0);
    graphics.set("hdr", s.hdr != 0);
    graphics.set("white", std::string_view(s.white));
    graphics.set("white_degree", JsonValue(s.white_degree));
    graphics.set("white_movable", s.white_movable != 0);
    g.accumulation.summary(graphics, s);
    JsonValue reasons = JsonValue::array();
    for (u32 i = 0; i < s.reason_count && i < 4; ++i)
      reasons.push_back(JsonValue(std::string_view(s.reasons[i])));
    graphics.set("reasons", std::move(reasons));
  }
  graphics.set("requests", g.requests);
  graphics.set("white_requests", g.white_requests);
  graphics.set("refused_requests", g.refused_requests);
  graphics.set("last_refused", g.last_refused_request);
  if (g.requests > 0) {
    const hotload::GraphicsRequest& r = g.last_request;
    JsonValue pending = JsonValue::object();
    pending.set("raster", std::string_view(r.raster));
    pending.set("shadows", std::string_view(r.shadows));
    pending.set("present", std::string_view(r.present));
    pending.set("display", std::string_view(r.display));
    pending.set("width", r.width);
    pending.set("height", r.height);
    graphics.set("pending", std::move(pending));
  }
  out.set("graphics", std::move(graphics));
  return out;
}

}  // namespace engine::view
