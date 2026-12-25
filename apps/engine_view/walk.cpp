// The walk mode (walk.h; docs/subsystems/apps.md, "Walking").
#include "walk.h"

#include "fly_camera.h"

#include <core/hash/hash.h>
#include <core/log/log.h>
#include <core/math/world.h>
#include <core/time/time.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/flora_motion.h>
#include <systems/renderer/page_source.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/terrain.h>

#if ENGINE_VIEW_WALK_PHYSICS
#include <core/jobs/job_system.h>
#include <domain/physics/character.h>
#include <domain/physics/physics.h>
#include <systems/scene_collision/scene_collision.h>
#include <systems/world/world.h>
#endif
#if ENGINE_VIEW_TILESET
#include <domain/tileset/tileset.h>

#include <optional>

namespace engine::view {
namespace {

// **The read-ahead's seam to an authored ground** (W235), one block for a build with and without
// the capability: `ReadCount` adds the tiles this thread reads from disk inside a scope to `reads`,
// the tiles it waited for another thread's read of to `waits`, and every such wait's time to
// `wait_ns`; `SeenAsk` makes the drawn ground's ask answer from resident tiles alone while the
// read-ahead is on, and says whether it was refused; `HeldSet` is the set a provider or a source
// reads, whose regions `hold` posts and whose held tiles `add_held` counts.
using HeldSet = tileset::TileSet;
using AskPoint = tileset::TileSet::Point;
// `attribute`, for the frame's own scopes (a step, a game's query; never a drop): the reads by who
// asked, on the walker's own set `own`, and of a level other than the finest (W235; tileset.md,
// "Whose reads are on the frame's thread").
struct ReadCount {
  u64& reads;
  u64& waits;
  u64& wait_ns;
  WalkTiming* attribute = nullptr;
  const HeldSet* own = nullptr;
  tileset::TileSet::ReaderStats start = tileset::TileSet::thread_reader_stats();
  u64 own_start = attribute != nullptr && own != nullptr ? own->asked_misses() : 0;
  ~ReadCount() {
    const tileset::TileSet::ReaderStats now = tileset::TileSet::thread_reader_stats();
    reads += now.misses - start.misses;
    waits += now.waited_hits - start.waited_hits;
    wait_ns += now.load_wait_ns - start.load_wait_ns;
    if (attribute == nullptr) return;
    for (u32 k = 0; k < scene_gen::k_ground_asks; ++k)
      attribute->frame_asks[k] += now.asked[k] - start.asked[k];
    attribute->frame_far_reads += now.far_misses - start.far_misses;
    if (own != nullptr) attribute->frame_own_reads += own->asked_misses() - own_start;
  }
};
struct SeenAsk {
  explicit SeenAsk(bool on) noexcept {
    if (on) only.emplace();
  }
  bool refused() const noexcept { return tileset::TileSet::thread_reader_stats().unread != before; }
  std::optional<tileset::TileSet::ResidentOnly> only;
  u64 before = tileset::TileSet::thread_reader_stats().unread;
};
const HeldSet* held_set(const scene_gen::GroundProvider& ground) noexcept {
  return tileset::tile_set_of(ground);
}
const HeldSet* held_set(const scene_gen::TileSource& source) noexcept {
  return tileset::tile_set_of(source);
}
void hold(const HeldSet* set, u32 slot, f64 x, f64 z, i64 radius_mm) noexcept {
  set->hold(slot, scene_gen::nearest_mm(x), scene_gen::nearest_mm(z), radius_mm);
}
void hold_asked(const HeldSet* set, std::span<const AskPoint> points, f64 x, f64 z,
                u64 max_bytes) noexcept {
  set->hold_asked(points, scene_gen::nearest_mm(x), scene_gen::nearest_mm(z), max_bytes);
}
bool resident(const HeldSet* set, f64 x, f64 z, i64 radius_mm) noexcept {
  return set->resident(scene_gen::nearest_mm(x), scene_gen::nearest_mm(z), radius_mm);
}
void add_held(const HeldSet* set, WalkTiming& out) noexcept {
  const tileset::TileSet::HoldStats h = set->hold_stats();
  out.ahead_reads += h.reads;
  out.ahead_tiles += h.tiles + h.standin_tiles;
  out.ahead_bytes += h.bytes;
  out.ahead_asked += h.asked_tiles;
}

}  // namespace
}  // namespace engine::view
#else
namespace engine::view {
namespace {

struct HeldSet {};
struct AskPoint {
  i64 x_mm = 0;
  i64 z_mm = 0;
};
struct ReadCount {
  u64& reads;
  u64& waits;
  u64& wait_ns;
  WalkTiming* attribute = nullptr;
  const HeldSet* own = nullptr;
  ~ReadCount() {}
};
struct SeenAsk {
  explicit SeenAsk(bool) noexcept {}
  bool refused() const noexcept { return false; }
};
const HeldSet* held_set(const scene_gen::GroundProvider&) noexcept { return nullptr; }
const HeldSet* held_set(const scene_gen::TileSource&) noexcept { return nullptr; }
void hold(const HeldSet*, u32, f64, f64, i64) noexcept {}
void hold_asked(const HeldSet*, std::span<const AskPoint>, f64, f64, u64) noexcept {}
bool resident(const HeldSet*, f64, f64, i64) noexcept { return true; }
void add_held(const HeldSet*, WalkTiming&) noexcept {}

}  // namespace
}  // namespace engine::view
#endif

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <limits>
#include <optional>

namespace engine::view {

namespace {

ENGINE_LOG_CATEGORY_DEFINE(log_walk, "view.walk");

// **Something to stand on with no terrain** (W303; apps.md, "A scene with no terrain"): whatever
// the collision makes a body for — a streamed entry; an instance that does not declare `None` (one
// past the end of `instance_colliders`, or naming no entry of the table, collides by its mesh, as
// scene_collision.md, "How an instance collides", has it); or a prop the scene declares for a game
// to place, unless it declares `None` (scene_collision.md, "Props"). Until W310 the props were left
// out, so a scene of props alone, a level a game builds of what it places, had no walker.
bool scene_collides(const renderer::SceneData& scene) noexcept {
  if (!scene.streamed.empty()) return true;
  for (const renderer::SceneProp& prop : scene.props)
    if (prop.collider.shape != renderer::PropShape::none) return true;
  for (u32 i = 0; i < scene.instances.size(); ++i) {
    const u16 n = i < scene.instance_colliders.size() ? scene.instance_colliders[i] : u16{0};
    if (n == 0 || n > scene.colliders.size() ||
        scene.colliders[n - 1u].shape != renderer::PropShape::none)
      return true;
  }
  return false;
}

// **The ground read ahead of the walker** (W235; tileset.md, "Reading ahead of a walker"): the
// radius of authored ground kept resident round the feet (and round a flying camera, and round the
// points a game asked last frame), and how far ahead along the walker's velocity a second region
// is held. 0 m reads nothing ahead and lets the drawn ground's statistic read as it did. Neither
// changes an answer, so neither is in a session's header.
tunables::Float ground_ahead_m{"walk.ground.ahead_m", 96.0, 0.0, 4000.0,
                               "Authored ground kept read and resident round the walker, metres; "
                               "0 reads nothing ahead"};
tunables::Float ground_ahead_s{"walk.ground.ahead_s", 1.0, 0.0, 30.0,
                               "Seconds of the walker's velocity a second region is held ahead"};
// **A game's asks held by tile** (W235; tileset.md, "A game's actors far apart"): the payload of
// the tiles under the points a game asked since the last frame, held nearest the walker first on
// the walker's own set; at most a quarter of the set's cache whatever this says. 0 holds one box
// round every ask instead, the walker as batch 81 left it.
tunables::Int ground_asked_mib{"walk.ground.asked_mib", 16, 0, 4096,
                               "Tiles a game's asks stand on kept read and resident, MiB; 0 holds "
                               "one box round them"};
// The points of a game's asks a frame posts (`TileSet::k_hold_asked`); more are still answered
// exactly, only not held.
constexpr u32 k_ask_points = 4096;
// **A jump waits for its ground** (W239; tileset.md, "A jump waits for its ground"): the most a
// drop or a game's teleport waits for its landing's tiles to be read ahead, read once when a live
// session starts into its header's walk block (`landing_s`), so a replay lands where it did.
tunables::Float ground_landing_s{"walk.ground.landing_s", 0.5, 0.0, 10.0,
                                 "Seconds a drop or a teleport waits at most for its ground to be "
                                 "read ahead before it lands; 0 lands at once"};
// **The walker held, not the frame** (W200; scene_collision.md, "The walker held, not the frame"):
// the most a walker is held for its collision ring's tiles, read once when a live session starts
// into its header's walk block (`hold_s`), so a replay holds under the recording's.
tunables::Float collision_hold_s{"walk.collision.hold_s", 0.0, 0.0, 10.0,
                                 "Seconds the walker is held where it stands at most while a "
                                 "collision tile its ring wants is built on a worker, the frame "
                                 "going on; 0 never holds: the tick builds the tile or waits"};
// The read-ahead's slot a landing is posted in (slots 0 and 2 the feet and the lead, 1 a game's
// box: `TileSet::k_hold_slots`).
constexpr u32 k_landing_slot = 3;

// Read once, when a live session starts, into its header (apps.md, "Walking").
tunables::Float walk_height{"view.walk.height", 1.8, 0.5, 5.0,
                            "The walker's capsule, feet to crown, metres"};
tunables::Float walk_radius{"view.walk.radius", 0.3, 0.05, 2.0, "The walker's capsule's radius"};
tunables::Float walk_eye{"view.walk.eye_height", 1.65, 0.1, 5.0,
                         "The walking camera's height over the walker's feet, metres"};
tunables::Float walk_speed{"view.walk.speed", 1.5, 0.01, 100.0, "Walking speed, metres a second"};
tunables::Float walk_sprint{"view.walk.sprint", 5.0, 0.01, 100.0,
                            "Speed with the fast action (Shift) held while walking"};
tunables::Float walk_slope{"view.walk.max_slope_deg", 40.0, 1.0, 89.0,
                           "Ground steeper than this, degrees, cannot be walked up and is slid "
                           "down"};
tunables::Float walk_step{"view.walk.step_height", 0.35, 0.0, 2.0,
                          "A ledge up to this high, metres, is climbed by walking into it"};
tunables::Float walk_gravity{"view.walk.gravity", 9.81, 0.0, 100.0,
                             "Metres a second squared, down, on the walker"};
tunables::Float walk_jump{"view.walk.jump_speed", 4.0, 0.0, 50.0,
                          "The walker's upward speed at the start of a jump (Space)"};
// **Crouching** (apps.md, "Crouching"; docs/experiments/crouch-grounding-2026-11-17.md): the
// capsule at 70% of the standing one — the lower of the two headroom restrictions Hodgskiss and
// Zschernack walked subjects under, and the 1.2 m below which low-seam miners can no longer walk
// upright (Gallagher's NIOSH work) — its eye the standing eye's 0.15 m under the crown, and a
// crouched walk at 1 m/s, the 3.5 km/h those subjects held under the restriction and about where
// Grasso, Zago and Lacquaniti found bent walking's efficiency falls away.
tunables::Float walk_crouch_height{"view.walk.crouch_height", 1.25, 0.0, 5.0,
                                   "The walker's capsule while crouching (C, Ctrl), feet to crown, "
                                   "metres; 0: the walker cannot crouch"};
tunables::Float walk_crouch_eye{"view.walk.crouch_eye_height", 1.1, 0.1, 5.0,
                                "The walking camera's height over the feet while crouched, metres"};
tunables::Float walk_crouch_speed{"view.walk.crouch_speed", 1.0, 0.01, 100.0,
                                  "Walking speed crouched, metres a second (sprint or not)"};
tunables::Float walk_crouch_time{"view.walk.crouch_time_s", 0.25, 0.0, 5.0,
                                 "Seconds the walking eye takes between its standing and its "
                                 "crouched height"};
// The orbit mode's bounded turn (apps.md, "Third person"): 180 degrees a second, the top of the
// peak yaw velocities measured in healthy adults' 90 to 180 degree turns (Khobkhun, Hollands and
// Richards 2022, about 103 to 173 degrees a second). Recorded in the session header's orbit block.
tunables::Float walk_turn_rate{"view.walk.turn_rate_deg_s", 180.0, 1.0, 3600.0,
                               "Orbit mode (view.camera.mode=orbit): how fast the body turns to "
                               "the way it walks, degrees a second"};

constexpr f32 k_pi_f = 3.14159265f;
constexpr f32 k_two_pi_f = 6.28318531f;

u32 bits(f32 v) noexcept {
  if (v == 0.0f) v = 0.0f;
  return std::bit_cast<u32>(v);
}

u64 bits64(f64 v) noexcept {
  if (v == 0.0) v = 0.0;
  return std::bit_cast<u64>(v);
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

std::string hex16(u64 value) {
  char text[17];
  std::snprintf(text, sizeof(text), "%016llx", static_cast<unsigned long long>(value));
  return text;
}

// The ground's direction of travel from the look's yaw: forward along the heading (the camera's
// forward with its pitch taken out) and right, from `fly_sin_cos`, and the stick or the keys'
// diagonal brought back into the unit disc.
Vec3 heading_direction(const WalkInput& in) noexcept {
  f32 s = 0.0f;
  f32 c = 0.0f;
  fly_sin_cos(in.yaw, s, c);
  f32 mx = in.move.x;
  f32 my = in.move.y;
  const f32 length2 = mx * mx + my * my;
  if (length2 > 1.0f) {
    const f32 inverse = 1.0f / std::sqrt(length2);
    mx = mx * inverse;
    my = my * inverse;
  }
  // forward (-sin, 0, -cos) times y, plus right (cos, 0, -sin) times x
  return Vec3{-(s * my) + c * mx, 0.0f, -(c * my) - s * mx};
}

}  // namespace

WalkParams walk_params_from_tunables() {
  WalkParams p;
  p.height = static_cast<f32>(walk_height.get());
  p.radius = static_cast<f32>(walk_radius.get());
  p.eye_height = static_cast<f32>(walk_eye.get());
  p.speed = static_cast<f32>(walk_speed.get());
  p.sprint = static_cast<f32>(walk_sprint.get());
  p.max_slope_deg = static_cast<f32>(walk_slope.get());
  p.step_height = static_cast<f32>(walk_step.get());
  p.gravity = static_cast<f32>(walk_gravity.get());
  p.jump_speed = static_cast<f32>(walk_jump.get());
  p.crouch_height = static_cast<f32>(walk_crouch_height.get());
  p.crouch_eye_height = static_cast<f32>(walk_crouch_eye.get());
  p.crouch_speed = static_cast<f32>(walk_crouch_speed.get());
  p.crouch_time_s = static_cast<f32>(walk_crouch_time.get());
  p.landing_s = static_cast<f32>(ground_landing_s.get());
#if ENGINE_VIEW_WALK_PHYSICS
  p.spacing_m = scene_collision::spacing_tunable();
  p.radius_tiles = scene_collision::radius_tunable();
  p.max_tiles = scene_collision::max_tiles_tunable();
  p.mesh_error_m = scene_collision::mesh_error_tunable();
  p.ground_error_m = scene_collision::ground_error_tunable();
  p.max_refreshes = scene_collision::max_refreshes_tunable();
  p.hold_s = static_cast<f32>(collision_hold_s.get());
#endif
  return p;
}

JsonValue walk_params_to_json(const WalkParams& p) {
  JsonValue out = JsonValue::object();
  out.set("version", static_cast<u64>(walk_version(p)));
  out.set("height", JsonValue(p.height));
  out.set("radius", JsonValue(p.radius));
  out.set("eye_height", JsonValue(p.eye_height));
  out.set("speed", JsonValue(p.speed));
  out.set("sprint", JsonValue(p.sprint));
  out.set("max_slope_deg", JsonValue(p.max_slope_deg));
  out.set("step_height", JsonValue(p.step_height));
  out.set("gravity", JsonValue(p.gravity));
  out.set("jump_speed", JsonValue(p.jump_speed));
  JsonValue crouch = JsonValue::object();
  crouch.set("height", JsonValue(p.crouch_height));
  crouch.set("eye_height", JsonValue(p.crouch_eye_height));
  crouch.set("speed", JsonValue(p.crouch_speed));
  crouch.set("time_s", JsonValue(p.crouch_time_s));
  out.set("crouch", std::move(crouch));
  JsonValue c = JsonValue::object();
  c.set("spacing_m", JsonValue(p.spacing_m));
  c.set("radius_tiles", JsonValue(p.radius_tiles));
  c.set("max_tiles", static_cast<u64>(p.max_tiles));
  c.set("mesh_error_m", JsonValue(p.mesh_error_m));
  c.set("ground_error_m", JsonValue(p.ground_error_m));
  c.set("max_refreshes", static_cast<u64>(p.max_refreshes));
  out.set("collision", std::move(c));
  // Only above 0 (W239): a header without it lands every jump at once, as before the field.
  if (p.landing_s > 0.0f) out.set("landing_s", JsonValue(p.landing_s));
  // The same way (W200): a header without it holds no tick.
  if (p.hold_s > 0.0f) out.set("hold_s", JsonValue(p.hold_s));
  return out;
}

bool walk_params_from_json(const JsonValue& value, WalkParams& out, std::string* error) {
  auto fail = [&](const std::string& why) {
    if (error != nullptr) *error = "session header's walk block: " + why;
    return false;
  };
  if (!value.is_object()) return fail("not an object");
  u32 version = 0;
  if (!read_u32(value, "version", version)) return fail("no version");
  WalkParams p;
  // **The hold's bound** (W200), before the version it decides: absent, 0, no tick was held.
  if (value.find("hold_s") != nullptr &&
      (!read_f32(value, "hold_s", p.hold_s) || !(p.hold_s >= 0.0f) || !(p.hold_s <= 3600.0f))) {
    return fail("the hold_s field is not a number of seconds");
  }
  // One version, or its held twin for a block with a hold: a walk from before the floor under the
  // water is refused (walk.h, `k_walk_version` 4), and one from before the doors with it.
  if (version != walk_version(p)) {
    return fail("recorded with walk integration version " + std::to_string(version) +
                ", and this engine-view walks version " + std::to_string(walk_version(p)) +
                (p.hold_s > 0.0f ? " with a hold_s" : " without a hold_s") +
                "; a walk from another version would go somewhere else without saying so, so the "
                "log is refused rather than misread");
  }
  const JsonValue* c = value.find("collision");
  if (!read_f32(value, "height", p.height) || !read_f32(value, "radius", p.radius) ||
      !read_f32(value, "eye_height", p.eye_height) || !read_f32(value, "speed", p.speed) ||
      !read_f32(value, "sprint", p.sprint) || !read_f32(value, "max_slope_deg", p.max_slope_deg) ||
      !read_f32(value, "step_height", p.step_height) || !read_f32(value, "gravity", p.gravity) ||
      !read_f32(value, "jump_speed", p.jump_speed) || c == nullptr || !c->is_object() ||
      !read_f32(*c, "spacing_m", p.spacing_m) || !read_f32(*c, "radius_tiles", p.radius_tiles) ||
      !read_u32(*c, "max_tiles", p.max_tiles) || !read_f32(*c, "mesh_error_m", p.mesh_error_m) ||
      !read_f32(*c, "ground_error_m", p.ground_error_m) ||
      !read_u32(*c, "max_refreshes", p.max_refreshes)) {
    return fail("a field is missing or not a number");
  }
  // **The crouch** (walk.h): a block without one was recorded before crouching existed, against a
  // map with no `crouch` action, and walks as a walker that cannot crouch; one with it must carry
  // all four numbers.
  const JsonValue* crouch = value.find("crouch");
  if (crouch == nullptr) {
    p.crouch_height = 0.0f;
  } else if (!crouch->is_object() || !read_f32(*crouch, "height", p.crouch_height) ||
             !read_f32(*crouch, "eye_height", p.crouch_eye_height) ||
             !read_f32(*crouch, "speed", p.crouch_speed) ||
             !read_f32(*crouch, "time_s", p.crouch_time_s)) {
    return fail("the crouch's field is missing or not a number");
  }
  // **The landing's bound** (W239): absent, 0, every jump landed at once, as recorded before it.
  if (value.find("landing_s") != nullptr && (!read_f32(value, "landing_s", p.landing_s) ||
                                             !(p.landing_s >= 0.0f) || !(p.landing_s <= 3600.0f))) {
    return fail("the landing_s field is not a number of seconds");
  }
  out = p;
  return true;
}

struct Walker::Impl {
  WalkParams params;
  u32 tick_hz = 240;
  f32 dt = 1.0f / 240.0f;
  const renderer::SceneData* scene = nullptr;
  std::unique_ptr<renderer::TerrainSampler> terrain;
  const scene_gen::GroundProvider* ground = nullptr;
  const char* collision = "none";
  std::string why = "the walker has not started";
  // **Whether it can walk** (walk.h, `available`): over a terrain, or (W303) on the scene's own
  // collision alone, which is made at the first drop (`deferred`), so a session over a scene with
  // no terrain that only flies makes no physics world, no workers and no proxy.
  bool walkable = false;
  bool deferred = false;
  const scene_gen::TileSource* tiles = nullptr;
  const scene_collision::ProxySource* proxies = nullptr;
  // The drops and teleports refused because nothing was under them (no terrain, no collision; or a
  // space the scene declares under its terrain with no floor in it, W323), and the last one's
  // place.
  u32 refusals = 0;
  bool refused = false;
  WorldPos refused_at{};
  // **Inside a space under the terrain** (W323; terrain.md, "Spaces under the ground"), where the
  // heightfield is not the ground. A scene that declares none answers at the first test.
  bool in_space(WorldPos at) const noexcept {
    const scene_gen::TerrainSpaces& spaces = scene->terrain.spaces;
    return !spaces.empty() && spaces.contains(at);
  }
  DrawnGround drawn;
  WalkStats stats;
  WalkTiming timing;
  // **The ground read ahead** (W235; tileset.md, "Reading ahead of a walker"): the walker's own
  // set (its provider's, which its exact queries read) and the drawn one (the renderer's, which the
  // drawn ground and the collision read), each holding slot 0 round the feet or the flying camera
  // and slot 2 ahead along the velocity; the own set's slot 1 round the points a game asked since
  // the last frame. Posting reads nothing; the sets' threads read and pin.
  f64 ahead_m = 0.0;
  f64 ahead_s = 0.0;
  // A landing's radius (W239, `landing_ready`): `ahead_m`, or the collision ring's reach where it
  // is larger, so the drop's activations stand on tiles the landing read.
  f64 landing_m = 0.0;
  u64 ahead_ticks = 0;  // a tick walked or flown: the velocity's clock
  bool game_asked = false;
  f64 ask_x0 = 0.0, ask_x1 = 0.0, ask_z0 = 0.0, ask_z1 = 0.0;
  u64 asked_bytes = 0;    // `walk.ground.asked_mib` at the start: 0 the box
  Vector<AskPoint> asks;  // a game's asks since the last post, reserved at the start
  const HeldSet* own_set = nullptr;
  const HeldSet* drawn_set = nullptr;
  WorldPos posted_at{};
  u64 posted_tick = 0;
  bool posted = false;
  void post_ahead(WorldPos at) noexcept {
    if (!(ahead_m > 0.0)) return;
    // The velocity since the last post, by the walk's own ticks (a frame's are several), its lead
    // held to four radii: it decides only which tiles are read first, never an answer.
    f64 lx = 0.0, lz = 0.0;
    if (posted && ahead_ticks > posted_tick) {
      const f64 seconds = static_cast<f64>(ahead_ticks - posted_tick) * static_cast<f64>(dt);
      lx = (at.x - posted_at.x) / seconds * ahead_s;
      lz = (at.z - posted_at.z) / seconds * ahead_s;
      const f64 most = 4.0 * ahead_m;
      const f64 length = std::sqrt(lx * lx + lz * lz);
      if (length > most) {
        lx *= most / length;
        lz *= most / length;
      }
    }
    posted_at = at;
    posted_tick = ahead_ticks;
    posted = true;
    const i64 radius = scene_gen::nearest_mm(ahead_m);
    const bool leads = lx * lx + lz * lz > 1.0;
    for (const HeldSet* set : {own_set, drawn_set != own_set ? drawn_set : nullptr}) {
      if (set == nullptr) continue;
      hold(set, 0, at.x, at.z, radius);
      hold(set, 2, at.x + lx, at.z + lz, leads ? radius : -1);
    }
    if (own_set != nullptr && game_asked) {
      if (asked_bytes > 0) {
        // The tiles under each ask, nearest the walker first (W235): actors kilometres apart stand
        // on tiles one box round them all cannot hold.
        hold_asked(own_set, std::span<const AskPoint>(asks.data(), asks.size()), at.x, at.z,
                   asked_bytes);
        asks.clear();
      } else {
        // The box of a game's asks, a margin round it: its actors are near where they were.
        const f64 half = 0.5 * std::sqrt((ask_x1 - ask_x0) * (ask_x1 - ask_x0) +
                                         (ask_z1 - ask_z0) * (ask_z1 - ask_z0));
        hold(own_set, 1, 0.5 * (ask_x0 + ask_x1), 0.5 * (ask_z0 + ask_z1),
             scene_gen::nearest_mm(half + 16.0));
      }
      game_asked = false;
    }
  }
  // Lets go of every region this walker posted, on both sets, so neither keeps its tiles pinned for
  // a walker that is gone or starting again (the sets' threads let go at their next pass).
  void release_ahead() noexcept {
    for (const HeldSet* set : {own_set, drawn_set != own_set ? drawn_set : nullptr}) {
      if (set == nullptr) continue;
      for (u32 slot = 0; slot <= k_landing_slot; ++slot)
        hold(set, slot, 0.0, 0.0, -1);
      hold_asked(set, {}, 0.0, 0.0, 0);
    }
    asks.clear();
    own_set = nullptr;
    drawn_set = nullptr;
    posted = false;
  }
  ~Impl() { release_ahead(); }
  void note_ask(f64 x, f64 z) noexcept {
    if (asked_bytes > 0 && asks.size() < k_ask_points)
      asks.push_back(AskPoint{scene_gen::nearest_mm(x), scene_gen::nearest_mm(z)});
    if (!game_asked) {
      ask_x0 = ask_x1 = x;
      ask_z0 = ask_z1 = z;
      game_asked = true;
      return;
    }
    ask_x0 = std::min(ask_x0, x);
    ask_x1 = std::max(ask_x1, x);
    ask_z0 = std::min(ask_z0, z);
    ask_z1 = std::max(ask_z1, z);
  }
  // A game's props (walk.h `set_props`, P45): asked on the tick, handed to the collision when the
  // count moved.
  PropsFn props_fn = nullptr;
  void* props_context = nullptr;
  u64 props_version = ~u64{0};
  Vector<WalkProp> props_scratch;
  // **Every pending prop's proxy taken at once** (scene_collision.h `update_props(at_once)`): set
  // by a drop (a teleport is one) and cleared after the next step's ring, so the drop and the
  // walk's first tick find every body in reach — a scaled boulder under a drop is stood on, never
  // fallen into — and a replay, which drops and steps at the same ticks, takes the same proxies
  // there.
  bool props_now = false;
  // The doors (walk.h `set_door_service`, S91): a game's door service, a game's toggles waiting
  // for the next step (a fixed table, so a tick allocates nothing), and the interacts' counts.
  DoorAskFn door_ask = nullptr;
  void* door_context = nullptr;
  u64 door_toggles[k_walk_door_toggles] = {};
  u32 door_toggle_count = 0;
  u64 door_interacts = 0;
  u64 door_refusals = 0;
  // A ground query's wall time, into `timing` (walk.h, `WalkTiming`).
  struct Query {
    WalkTiming& into;
    i64 start = time::monotonic_ns();
    ~Query() {
      const i64 took = time::monotonic_ns() - start;
      ++into.ground_queries;
      into.ground_query_ns += took;
      into.max_ground_query_ns = std::max(into.max_ground_query_ns, took);
      into.recent_max_query_ns = std::max(into.recent_max_query_ns, took);
    }
  };
  WorldPos feet{};
  bool placed = false;
  // **The stance** (walk.h, `crouched`): crouched after the last step, and the eye's height now,
  // eased a fixed step a tick toward the stance's.
  bool crouched = false;
  f32 eye_now = 1.65f;
  void ease_eye() {
    const f32 target = crouched ? params.crouch_eye_height : params.eye_height;
    const f32 span = params.eye_height - params.crouch_eye_height;
    const f32 most = params.crouch_time_s > 0.0f
                         ? (span < 0.0f ? -span : span) * dt / params.crouch_time_s
                         : 1.0e30f;
    if (eye_now < target) {
      eye_now = target - eye_now > most ? eye_now + most : target;
    } else if (eye_now > target) {
      eye_now = eye_now - target > most ? eye_now - most : target;
    }
  }
  void note_stance(bool was) {
    if (crouched && !was) ++stats.crouches;
    if (crouched) ++stats.crouched_ticks;
    ease_eye();
  }
  // A game's scales on the speeds (walk.h, `set_speed_scale`); 1 leaves every float as it was.
  f32 speed_scale = 1.0f;
  f32 sprint_scale = 1.0f;
  // The water (walk.h, "Wading"): null, none.
  DepthFn depth = nullptr;
  const void* depth_context = nullptr;
  // **What the feet stand over** (W307; walk.h `WadeFloor`): the first surface the collision meets
  // straight down from `k_wade_lift_m` over `at` — the drop's own ray (`drop_at`), from the feet
  // rather than the camera — and the terrain's rule where that is the ground's heightfield, where
  // nothing is met over a terrain, and for the ground-follow, which stands on the terrain. False
  // with no terrain and nothing under the point: no floor for water to stand over, so dry. Reads
  // the collision as the last tick left it and changes nothing, so a replay finds the same floor.
  bool floor_under(WorldPos at, WadeFloor& out) const {
    out = WadeFloor{};
    return physical_floor(at, out) || ground != nullptr;
  }
  // This step's scale for the depth at the feet, and whether the chest's wall stops it: 1 and false
  // with no water, which multiplies nothing.
  f32 wade(WorldPos at, Vec3 direction) {
    // The depth over what the feet stand on (W307): the terrain's rule on the heightfield, the
    // level less a mesh's surface on a mesh, with or without a terrain under it.
    if (depth == nullptr) return 1.0f;
    const i64 asked = time::monotonic_ns();
    WadeFloor under;
    const f32 d = floor_under(at, under) ? depth(depth_context, at, under) : 0.0f;
    ++timing.water_queries;
    timing.water_ns += time::monotonic_ns() - asked;
    if (!(d > 0.0f)) return 1.0f;
    ++stats.wading_ticks;
    stats.max_depth_m = std::max(stats.max_depth_m, d);
    if (d >= k_wade_chest_m && (direction.x != 0.0f || direction.z != 0.0f)) {
      const WorldPos ahead{at.x + static_cast<f64>(direction.x * k_wade_probe_m), at.y,
                           at.z + static_cast<f64>(direction.z * k_wade_probe_m)};
      WadeFloor there;
      if (floor_under(ahead, there) && depth(depth_context, ahead, there) > d) {
        ++stats.stopped_ticks;
        return 0.0f;
      }
    }
    return wade_scale(d);
  }

  // Following the ground.
  f32 vy = 0.0f;
  bool airborne = false;
  // The drawn pair's heights at a point, on a millimetre lattice, and at a cell of the drawn grid:
  // the last asked, because a walker asks the same point or cell many ticks running.
  struct Cache {
    i64 i = std::numeric_limits<i64>::min();
    i64 j = 0;
    f64 time_a = -1.0;
    f64 time_b = -1.0;
    bool moving = false;
    f32 a[4] = {};
    f32 b[4] = {};
  };
  Cache point;
  Cache cell;

#if ENGINE_VIEW_WALK_PHYSICS
  bool physical = false;
  // The worker the collision builds tiles' ground ahead of the ring on (scene_collision.h,
  // `prefetch`): before the consumer, so it outlives the builds the consumer waits for.
  std::unique_ptr<jobs::JobSystem> jobs;
  physics::World world;
  world::World ring;
  scene_collision::SceneCollision consumer;
  physics::CharacterBody body;
  sim::ObserverSet observers;
  u64 ring_tick = 0;
  // The third-person boom's sphere (`cast_boom`), made once at `start` so a session and its replay
  // make the same shapes in the same order whether a frame ever casts it.
  physics::ShapeId boom_sphere{};
  bool has_boom_sphere = false;
  // A module's supports (`supports`, A43): the consumer's answer, made once at `start`.
  mutable Vector<scene_collision::Support> support_scratch;

  physics::CharacterConfig character_config() const {
    physics::CharacterConfig c;
    c.height = params.height;
    c.radius = params.radius;
    c.eye_height = params.eye_height;
    c.walk_speed = params.speed;
    c.sprint_speed = params.sprint;
    c.max_slope_deg = params.max_slope_deg;
    c.step_height = params.step_height;
    c.gravity = params.gravity;
    c.jump_speed = params.jump_speed;
    c.step_hz = tick_hz;
    if (params.crouch_height > 0.0f) {
      c.crouch_height = params.crouch_height;
      c.crouch_eye_height = params.crouch_eye_height;
      c.crouch_speed = params.crouch_speed;
    }
    return c;
  }
  scene_collision::GroundTime ground_time() const {
    scene_collision::GroundTime t;
    t.moving = drawn.moving;
    t.time_a = drawn.time_a;
    t.time_b = drawn.time_b;
    t.blend = drawn.blend;
    return t;
  }
  // The ring round (x, z), before a step or a drop: at a fixed tick and from the walker's own
  // position, so a replay makes and lets go of the same bodies at the same ticks (walk.h,
  // "Determinism"). The ground's time goes to the consumer first, so a tile the ring makes now is
  // made at the sand this frame draws; until 2026-09-29 it was made at the last tick's, which after
  // a flight over moving sand was wherever the sand had been when the walker last walked.
  void move_ring(WorldPos at, bool unlimited) {
    observers.clear();        // kept, so a tick allocates nothing
    observers.add(at, 1.0f);  // the walker's own f64 place (ADR-0053)
    consumer.set_ground_time(ground_time());
    // The ground of the tiles about to come in, built ahead on the workers, along the walker's own
    // velocity (T166; a drop stands still); the bodies are still made by the update below, in its
    // order, so a replay makes the same ones.
    consumer.prefetch(at, unlimited ? still_ahead(at) : ahead_velocity(at));
    ring.update(observers, ring_tick++, unlimited);
    // A game's props after the ring (P45; scene_collision.h `update_props`): a prop's body is made
    // with its tile and let go with it, on this tick and in the props' order.
    if (props_fn != nullptr) {
      const u64 version = props_fn(props_context, nullptr);
      if (version != props_version) {
        props_version = version;
        props_scratch.clear();
        (void)props_fn(props_context, &props_scratch);
        prop_bodies.clear();
        for (const WalkProp& p : props_scratch)
          prop_bodies.push_back(
              scene_collision::PropBody{p.key, p.mesh, p.origin, p.rotation, p.scale, p.collider});
        consumer.set_props({prop_bodies.data(), prop_bodies.size()});
      }
    }
    (void)consumer.update_props(unlimited || props_now);
  }
  Vector<scene_collision::PropBody> prop_bodies;
  // **The doors at a step** (walk.h `set_door_service`; scene_collision.md, "Doors"): a game's
  // toggles in the order it made them, then the walker's interact — the nearest door in front of
  // it within reach, asked of the game's door service — then every door turned toward its state,
  // held where its leaf would enter the capsule, before the character moves; all at the tick and
  // from the tick's own state, so a replay opens the same doors at the same ticks.
  void step_doors(bool interact, f32 yaw) {
    for (u32 i = 0; i < door_toggle_count; ++i)
      (void)consumer.toggle_door(door_toggles[i]);
    door_toggle_count = 0;
    if (interact) {
      f32 s = 0.0f, c = 0.0f;
      fly_sin_cos(yaw, s, c);
      const u32 i = consumer.door_to_reach(body.feet(), Vec3{-s, 0.0f, -c}, k_walk_door_reach_m);
      // A door that stands (a streamed tile's) is reached and turned by no one: nobody is asked.
      if (i != scene_collision::k_no_index && !consumer.doors()[i].fixed) {
        const scene_collision::DoorBody& d = consumer.doors()[i];
        const bool open = !d.open;
        if (door_ask != nullptr && !door_ask(door_context, walk_door(d), open)) {
          ++door_refusals;
        } else if (consumer.toggle_door(d.key)) {
          ++door_interacts;
        }
      }
    }
    doors_moved += consumer.step_doors(&body);
  }
  static WalkDoor walk_door(const scene_collision::DoorBody& d) noexcept {
    WalkDoor out;
    out.key = d.key;
    out.hinge = d.hinge;
    out.open = d.open;
    out.angle_mdeg = d.angle_mdeg;
    out.open_mdeg = d.open_mdeg;
    out.declared = (d.key >> 63) != 0;
    out.fixed = d.fixed;
    return out;
  }
  // **The builds' lead** (T166; scene_collision.md, "Ahead of a running walker"): the walker's or
  // the flying camera's velocity from its place a tick ago, once a tick. It decides only which
  // tiles are built first, never a body.
  WorldPos last_ahead{};
  bool has_last_ahead = false;
  Vec3 ahead_velocity(WorldPos at) {
    Vec3 v{};
    if (has_last_ahead) {
      const DVec3 d = at - last_ahead;
      const f64 hz = static_cast<f64>(tick_hz);
      v = Vec3{static_cast<f32>(d.x * hz), static_cast<f32>(d.y * hz), static_cast<f32>(d.z * hz)};
    }
    last_ahead = at;
    has_last_ahead = true;
    return v;
  }
  Vec3 still_ahead(WorldPos at) {
    last_ahead = at;
    has_last_ahead = true;
    return Vec3{};
  }
  // **The drawn leaves** (walk.h `flush_leaves`, S91): each loaded leaf instance with its door's
  // key and the angle it is drawn at; the doors' moves counted by `step_doors`, and the count the
  // last flush saw, so a flush after no turn reads nothing. The scratch is sized at the start, so a
  // flush allocates nothing.
  struct DrawnLeaf {
    u64 key = 0;
    u32 instance = 0;
    u32 mesh = 0;
    f32 scale = 1.0f;
    i32 angle_mdeg = 0;
  };
  Vector<DrawnLeaf> leaves;
  Vector<u32> leaf_indices;
  Vector<renderer::SceneInstance> leaf_moves;
  u64 doors_moved = 0;
  u64 doors_flushed = 0;
  u64 leaf_writes = 0;
  void attach_leaves(const renderer::SceneData& data) {
    leaves.clear();
    for (const renderer::SceneLeaf& leaf : data.leaves) {
      // A scene instance's piece is named by its index (`support_placement`).
      const u64 key = scene_collision::declared_door_key(leaf.house, leaf.leaf);
      leaves.push_back(DrawnLeaf{key, leaf.instance, leaf.mesh, leaf.scale, leaf.angle_mdeg});
    }
    leaf_indices.reserve(leaves.size());
    leaf_moves.reserve(leaves.size());
  }
  // **The collision made**: at `start` over a terrain, and (W303) at the first drop on a scene with
  // none. The world, the ring, the consumer, its workers and the boom's sphere, in the order a walk
  // over a terrain has always made them, so a recorded walk meets the same bodies. False, `failed`
  // saying what, when the scene's collision cannot be made.
  bool make_collision(const renderer::SceneData& data, std::string& failed) {
    physics::WorldOptions options;
    options.max_bodies = 4096;
    options.max_body_pairs = 16384;
    options.max_contact_constraints = 8192;
    const f32 tile = data.world.enabled ? data.world.tile_size : 32.0f;
    // The ring activates tiles whose centre is within `radius_tiles` of the feet, so it reads
    // ground up to a tile's half-diagonal past that: a tile more covers it (W239).
    if (ahead_m > 0.0)
      landing_m = std::max(landing_m,
                           static_cast<f64>(params.radius_tiles + 1.0f) * static_cast<f64>(tile));
    scene_collision::Config config;
    config.tile_size = tile;
    config.spacing_m = params.spacing_m;
    config.mesh_error_m = params.mesh_error_m;
    config.ground_error_m = params.ground_error_m;
    config.max_refreshes = params.max_refreshes;
    // A prop's proxy off the tick (scene_collision.h, `Config::prop_build_updates`): a constant of
    // the walk, so a replay makes each prop's body at the tick the recording did.
    config.prop_build_updates = scene_collision::k_walk_prop_build_updates;
    // Built ahead a tile past the ring (`walk.collision.prefetch_tiles`): not in the walk's header,
    // since it changes no body and no step.
    const f32 ahead = scene_collision::prefetch_tunable();
    config.prefetch_radius_tiles = ahead > 0.0f ? params.radius_tiles + ahead : 0.0f;
    // The ring's own radius is told whether or not anything is built ahead: the collision holds a
    // cut triangle's one tile to what this ring keeps (W286, `Config::own_reach_m`), so left unsaid
    // a ring under a tile would leave triangles in no held tile, and a replay with another
    // `walk.collision.prefetch_tiles` would meet other bodies than its recording.
    config.ring_radius_tiles = params.radius_tiles;
    if (ahead > 0.0f) {
      // **Ahead of a running walker** (T166; scene_collision.md): several workers, so a drop's ring
      // is built at once rather than a tile after another on the tick, the builds handed over by
      // when the ring will want them, twice the workers at a time, along the walker's velocity, and
      // tile-handed meshes' copies kept between builds. Unpinned: they share the machine with the
      // renderer's and the terrain's.
      const u32 count = scene_collision::prefetch_workers_tunable();
      jobs::JobSystemConfig workers;
      workers.performance_workers = count;
      workers.pin_threads = false;
      jobs = std::make_unique<jobs::JobSystem>(workers);
      config.lead_s = scene_collision::lead_tunable();
      config.prefetch_slots = 2 * count;
      config.mesh_copy_bytes = scene_collision::mesh_copies_tunable();
      // The scene's own meshes' proxies built ahead round the walker or the flying camera, nearest
      // first (W200, `walk.collision.proxy_ahead_m`): a landing on a city finds them built.
      config.proxy_ahead_m = scene_collision::proxy_ahead_tunable();
    }
    world::RingParams rings;
    rings.tile_size = tile;
    rings.ring_count = 1;
    for (f32& r : rings.radius)
      r = 0.0f;
    rings.radius[0] = params.radius_tiles;
    rings.max_activations = params.max_tiles;
    rings.max_deactivations = 2 * params.max_tiles;
    const char* ring_error = nullptr;
    if (world.init(options) != physics::Status::Ok) {
      failed = "the physics world could not be made";
      return false;
    }
    if (!ring.configure(rings, &ring_error)) {
      failed = std::string("the collision ring: ") + ring_error;
      return false;
    }
    if (!consumer.create(world, data, ground, config, &failed, tiles, jobs.get(), proxies))
      return false;
    ring.add_consumer(consumer.consumer());
    // The boom's sphere (`cast_boom`): its radius is drawn-only, read now and never recorded.
    const f32 boom_radius = fly_boom_from_tunables().radius_m;
    has_boom_sphere =
        boom_radius > 0.0f && world.create_sphere(boom_radius, boom_sphere) == physics::Status::Ok;
    support_scratch.resize(k_max_walk_supports);
    attach_leaves(data);
    physical = true;
    collision = "physics";
    stats.hash = hash_combine(stats.hash, 1);
    ENGINE_LOG_INFO(log_walk, "walker", log::field("collision", "physics"),
                    log::field("tile", tile), log::field("spacing_m", params.spacing_m),
                    log::field("radius_tiles", params.radius_tiles));
    return true;
  }
  // **The collision of a scene with no terrain, made where the walker is first put down** (W303),
  // or, under a hold, where that drop first waits for its ring (`ring_ahead`, W200). True where
  // there is nothing to make; false, and nothing to walk on from then, when it cannot be made.
  bool make_deferred() {
    if (!deferred) return true;
    deferred = false;
    std::string failed;
    if (make_collision(*scene, failed)) return true;
    walkable = false;
    collision = "none";
    why = "the scene has no terrain and its collision could not be made (" + failed + ")";
    ENGINE_LOG_WARN(log_walk, "nothing to walk on", log::field("why", failed));
    return false;
  }
  // **The walker held** (W200; walk.h, `step_ready`, `hold_still`, `ring_ahead`), each with the
  // drawn ground's time first, as before the ring's update: under a time-lapse nothing is built
  // ahead, so nothing is waited for.
  bool feet_ready() {
    if (!physical || !placed) return true;
    consumer.set_ground_time(ground_time());
    return consumer.ring_ready(feet);
  }
  // As for a walker standing still, so no build is held back as outrun (`submit_builds`) and the
  // tiles the ring wants now go first. The question is for what it brings on, the missing tiles'
  // builds (`ring_ready`), which a replay, that never asks `step_ready`, wants as much.
  void build_held() {
    if (!physical) return;
    const i64 start = time::monotonic_ns();
    consumer.set_ground_time(ground_time());
    (void)consumer.ring_ready(feet);
    consumer.prefetch(feet, still_ahead(feet));
    timing.ring_ns += time::monotonic_ns() - start;
  }
  bool landing_built(WorldPos at) {
    if (!walkable || !make_deferred() || !physical) return true;
    consumer.set_ground_time(ground_time());
    consumer.prefetch(at, still_ahead(at));
    return consumer.ring_ready(at);
  }
  // The physical walker's half of `floor_under` (W307): the drop's own ray, from over the feet.
  // False where it meets nothing; `out` the terrain's rule where it meets the heightfield.
  bool physical_floor(WorldPos at, WadeFloor& out) const {
    if (!physical) return false;
    physics::RayHit hit;
    if (!world.cast_ray(at + DVec3{0.0, static_cast<f64>(k_wade_lift_m), 0.0},
                        Vec3{0.0f, -20000.0f, 0.0f}, hit, scene_collision::k_scene_surfaces))
      return false;
    if (consumer.describe_hit(hit.body, hit.child).kind != scene_collision::HitKind::ground) {
      out.terrain = false;
      out.height_m = hit.position.y;
    }
    return true;
  }
#else
  // No physics: the ground-follow stands on the terrain wherever it is (`floor_under`).
  bool physical_floor(WorldPos, WadeFloor&) const { return false; }
  // And has no ring to wait for (W200).
  bool feet_ready() { return true; }
  void build_held() {}
  bool landing_built(WorldPos) { return true; }
#endif

  // The provider's height where the walker follows the ground: its own time on still ground, the
  // drawn pair blended as drawn on moving ground. Asked at the nearest millimetre of the f64 place,
  // an i64 that is never a lattice index and never a float32 metre (ADR-0053;
  // `scene_gen::GroundProvider::height_mm`): until 2026-10-05 it was an i32 index on a 1 mm
  // lattice, which overflows past 2,147 km, and the provider's float32 `height` on still ground.
  f32 ground_at(f64 x, f64 z) {
    const Query query{timing};
    const i64 i = scene_gen::nearest_mm(x);
    const i64 j = scene_gen::nearest_mm(z);
    if (!drawn.moving || !ground->moves()) return ground->height_mm(scene->terrain.time_s, i, j);
    if (point.i != i || point.j != j || point.time_a != drawn.time_a ||
        point.time_b != drawn.time_b) {
      point.a[0] = ground->height_mm(drawn.time_a, i, j);
      point.b[0] = ground->height_mm(drawn.time_b, i, j);
      point.i = i;
      point.j = j;
      point.time_a = drawn.time_a;
      point.time_b = drawn.time_b;
    }
    const f32 t = static_cast<f32>(drawn.blend);
    return point.a[0] * (1.0f - t) + point.b[0] * t;
  }

  // The ground as drawn at (x, z): the scene's grid cell under it, as the renderer triangulates a
  // quad (the (x + 1, z)-(x, z + 1) diagonal), at the drawn time. NaN off the grid. On the world's
  // tiles, the finest tile level's cell, which has no edge, from the tiles' own source (a tile is
  // triangulated with the grid's diagonal).
  f32 drawn_at(f64 x, f64 z) {
    if (ground == nullptr) return std::numeric_limits<f32>::quiet_NaN();  // no terrain (W303)
    const scene_gen::Lattice& l = drawn.lattice;
    const bool tiled = drawn.tiles != nullptr && l.spacing_mm > 0;
    if (!tiled && l.size < 2) return std::numeric_limits<f32>::quiet_NaN();
    // On the world's tiles, the cell and the fractions from the point's millimetres and the
    // lattice's integer spacing, so a lattice point is a whole number anywhere (ADR-0053).
    const f64 fx =
        tiled ? (x * 1000.0) / static_cast<f64>(l.spacing_mm) : (x - l.origin_x) / l.spacing;
    const f64 fz =
        tiled ? (z * 1000.0) / static_cast<f64>(l.spacing_mm) : (z - l.origin_z) / l.spacing;
    const i64 i = static_cast<i64>(std::floor(fx));
    const i64 j = static_cast<i64>(std::floor(fz));
    if (!tiled && (i < 0 || j < 0 || i + 1 >= l.size || j + 1 >= l.size)) {
      return std::numeric_limits<f32>::quiet_NaN();
    }
    // The tile source's window is indexed in i32 (2.1e9 m at a metre, 5.4e8 m at 25 cm): past
    // that the drawn ground has no cell to ask for.
    constexpr i64 k_i32_max = static_cast<i64>(std::numeric_limits<i32>::max());
    if (i < -k_i32_max || j < -k_i32_max || i >= k_i32_max || j >= k_i32_max) {
      return std::numeric_limits<f32>::quiet_NaN();
    }
    const bool moving = drawn.moving && ground->moves();
    if (cell.i != i || cell.j != j || cell.moving != moving ||
        (moving && (cell.time_a != drawn.time_a || cell.time_b != drawn.time_b))) {
      const Query query{timing};
      const i32 ci = static_cast<i32>(i);
      const i32 cj = static_cast<i32>(j);
      // The cell names no cell until both asks answer: a refused ask may have written part of
      // `a` or all of it, and a cell still naming the last one would answer it with these.
      cell.i = std::numeric_limits<i64>::min();
      if (tiled) {
        const f64 still = scene->terrain.time_s;
        const std::span<f32> a(cell.a, 4);
        const std::span<f32> b(cell.b, 4);
        // **Only seen, so never read** (W235; tileset.md, "What may be answered approximately"):
        // the drawn ground here feeds the error statistic alone, so with the read-ahead on, a cell
        // whose tiles are not resident is skipped this tick rather than read on the frame's thread.
        const SeenAsk seen(ahead_m > 0.0);
        const scene_gen::AskingGround asking(scene_gen::GroundAsk::drawn);
        if (!drawn.tiles->heights(moving ? drawn.time_a : still, l.spacing_mm, ci, cj, 2, 2, a) ||
            !drawn.tiles->heights(moving ? drawn.time_b : still, l.spacing_mm, ci, cj, 2, 2, b)) {
          if (seen.refused()) ++timing.unread;
          return std::numeric_limits<f32>::quiet_NaN();
        }
      } else if (moving) {
        (void)ground->evaluate(drawn.time_a, l, ci, cj, 2, 2, 0, 1, std::span<f32>(cell.a, 4));
        (void)ground->evaluate(drawn.time_b, l, ci, cj, 2, 2, 0, 1, std::span<f32>(cell.b, 4));
      } else {
        ground->grid(l, ci, cj, 2, 2, std::span<f32>(cell.a, 4));
        for (u32 k = 0; k < 4; ++k)
          cell.b[k] = cell.a[k];
      }
      cell.i = i;
      cell.j = j;
      cell.moving = moving;
      cell.time_a = drawn.time_a;
      cell.time_b = drawn.time_b;
    }
    const f32 t = moving ? static_cast<f32>(drawn.blend) : 0.0f;
    f32 h[4];
    for (u32 k = 0; k < 4; ++k)
      h[k] = cell.a[k] * (1.0f - t) + cell.b[k] * t;
    return drawn_triangle(h, static_cast<f32>(fx - static_cast<f64>(i)),
                          static_cast<f32>(fz - static_cast<f64>(j)));
  }

  void note(WorldPos before, WorldPos after, f32 held) {
    ++stats.ticks;
    const DVec3 d = after - before;
    stats.distance_m += std::sqrt(d.x * d.x + d.z * d.z);
    if (d.y > 0.0) stats.climb_m += d.y;
    const f32 drawn_h = drawn_at(after.x, after.z);
    if (drawn_h == drawn_h && held == held) {
      const f32 e = std::fabs(held - drawn_h);
      stats.max_ground_error_m = e > stats.max_ground_error_m ? e : stats.max_ground_error_m;
    }
  }
};

Walker::Walker() : impl_(std::make_unique<Impl>()) {}
Walker::~Walker() = default;

bool Walker::start(const WalkParams& params, u32 tick_hz, const renderer::SceneData& scene,
                   std::string* error, const scene_gen::TileSource* tiles,
                   const scene_collision::ProxySource* proxies) {
  (void)error;
  (void)tiles;    // the collision's, where the build has it
  (void)proxies;  // likewise
  Impl& w = *impl_;
  w.release_ahead();  // a walker started again lets go of its last start's regions (W235)
  w.params = params;
  w.eye_now = params.eye_height;
  w.crouched = false;
  w.tick_hz = tick_hz > 0 ? tick_hz : 240u;
  w.dt = 1.0f / static_cast<f32>(w.tick_hz);
  w.scene = &scene;
  w.tiles = tiles;
  w.proxies = proxies;
  w.walkable = false;
  w.deferred = false;
  const bool terrain = scene.terrain.enabled;
  if (terrain) {
    w.terrain = std::make_unique<renderer::TerrainSampler>(scene.terrain);
    if (!w.terrain->ok()) {
      w.collision = "none";
      w.why = w.terrain->error();
      w.terrain.reset();
      return true;
    }
    w.ground = &w.terrain->provider();
    w.ahead_m = ground_ahead_m.get();
    w.asked_bytes = static_cast<u64>(ground_asked_mib.get()) * 1024 * 1024;
    w.asks.reserve(k_ask_points);
    w.ahead_s = ground_ahead_s.get();
    w.landing_m = w.ahead_m;
    w.own_set = held_set(*w.ground);
    w.drawn_set = tiles != nullptr ? held_set(*tiles) : nullptr;
    w.drawn.lattice = renderer::terrain_scene_lattice(scene.terrain);
    w.collision = "ground-follow";
  } else if (!scene_collides(scene)) {
    w.collision = "none";
    w.why = "the scene has no terrain, and nothing in it collides: there is nothing to walk on";
    return true;
  }
  w.stats.hash = hash_combine(k_hash_seed, k_walk_version);
  w.walkable = true;
#if ENGINE_VIEW_WALK_PHYSICS
  if (!terrain) {
    // **On the scene's collision alone** (W303; apps.md, "A scene with no terrain"): made at the
    // first drop, where the walker is first put down.
    w.deferred = true;
    w.collision = "physics";
    w.why = "the scene has no terrain: the walker stands on the scene's collision alone";
    return true;
  }
  std::string why;
  if (w.make_collision(scene, why)) {
    w.why.clear();
    return true;
  }
  w.why = "the scene's collision could not be made (" + why + "): the walker follows the ground";
  ENGINE_LOG_WARN(log_walk, "the walker follows the ground", log::field("why", why));
#else
  if (!terrain) {
    w.walkable = false;
    w.collision = "none";
    w.why =
        "this build has no physics (the physics or scene_collision capability is off) and the "
        "scene no terrain to follow: there is nothing to walk on";
    return true;
  }
  w.why =
      "this build has no physics (the physics or scene_collision capability is off): the walker "
      "follows the ground and walks through what stands on it";
#endif
  return true;
}

bool Walker::available() const noexcept { return impl_->walkable; }
bool Walker::player() const noexcept {
  // Over a terrain before its first drop too, but not after one a space refused (W323).
  const Impl& w = *impl_;
  return w.walkable && (w.placed || (w.ground != nullptr && !w.refused));
}
const char* Walker::collision() const noexcept { return impl_->collision; }
const std::string& Walker::why() const noexcept { return impl_->why; }
const WalkParams& Walker::params() const noexcept { return impl_->params; }
const WalkStats& Walker::stats() const noexcept { return impl_->stats; }

WalkTiming Walker::timing() const noexcept {
  WalkTiming out = impl_->timing;
#if ENGINE_VIEW_WALK_PHYSICS
  if (impl_->physical) {
    const scene_collision::Stats& c = impl_->consumer.stats();
    out.activations = c.activated;
    out.activate_ns = c.activate_ns;
    out.max_activate_ns = c.max_activate_ns;
    out.ground_sample_ns = c.ground_sample_ns;
    out.placement_ns = c.placement_ns;
    out.body_ns = c.body_ns;
    out.prefetched = c.prefetched;
    out.prefetch_waits = c.prefetch_waits;
    out.prefetch_wait_ns = c.prefetch_wait_ns;
    out.prefetch_inline = c.prefetch_inline;
  }
#endif
  if (impl_->own_set != nullptr) add_held(impl_->own_set, out);
  if (impl_->drawn_set != nullptr && impl_->drawn_set != impl_->own_set)
    add_held(impl_->drawn_set, out);
  return out;
}

void Walker::set_drawn(const DrawnGround& drawn) noexcept {
  const scene_gen::Lattice lattice = impl_->drawn.lattice;
  impl_->drawn = drawn;
  // The caller's may be empty; a tile level's has no edge, so no size.
  if (drawn.tiles == nullptr && drawn.lattice.size < 2) impl_->drawn.lattice = lattice;
  // Once a frame, before its ticks: the ground round the feet read ahead (W235).
  if (drawn.tiles != nullptr) impl_->drawn_set = held_set(*drawn.tiles);
  if (impl_->placed) impl_->post_ahead(impl_->feet);
}

WorldPos Walker::eye() const noexcept {
  return impl_->feet + DVec3{0.0, static_cast<f64>(impl_->eye_now), 0.0};
}

bool Walker::crouched() const noexcept { return impl_->crouched; }
f32 Walker::eye_height() const noexcept { return impl_->eye_now; }
f32 Walker::crouch_amount() const noexcept {
  const Impl& w = *impl_;
  const f32 span = w.params.eye_height - w.params.crouch_eye_height;
  if (!(span > 0.0f) || w.params.crouch_height <= 0.0f) return 0.0f;
  const f32 a = (w.params.eye_height - w.eye_now) / span;
  return a < 0.0f ? 0.0f : a > 1.0f ? 1.0f : a;
}

WorldPos Walker::feet() const noexcept { return impl_->feet; }

// **The drawn leaves** (walk.h; scene_collision.md, "What is drawn swings with what collides"):
// read only after a step that moved a door, and then only the leaves whose door's angle is not the
// one they are drawn at, each at the pose its door's box stands at — so what is drawn swings with
// what collides, by the same function.
void Walker::leaf_moves(std::span<const u32>& indices,
                        std::span<const renderer::SceneInstance>& placements) noexcept {
  indices = {};
  placements = {};
#if ENGINE_VIEW_WALK_PHYSICS
  Impl& w = *impl_;
  if (!w.physical || w.doors_moved == w.doors_flushed) return;
  w.doors_flushed = w.doors_moved;
  w.leaf_indices.clear();
  w.leaf_moves.clear();
  for (Impl::DrawnLeaf& leaf : w.leaves) {
    scene_collision::DoorBody door;
    if (!w.consumer.door(leaf.key, door) || door.angle_mdeg == leaf.angle_mdeg) continue;
    leaf.angle_mdeg = door.angle_mdeg;
    const scene_collision::DoorLeafPose pose = scene_collision::door_leaf_pose(door);
    renderer::SceneInstance placed;
    placed.mesh = leaf.mesh;
    placed.transform = Transform3{Vec3{}, pose.rotation, Vec3{leaf.scale, leaf.scale, leaf.scale}};
    placed.origin = pose.origin;
    w.leaf_indices.push_back(leaf.instance);
    w.leaf_moves.push_back(placed);
  }
  w.leaf_writes += w.leaf_indices.size();
  indices = std::span<const u32>(w.leaf_indices.data(), w.leaf_indices.size());
  placements = std::span<const renderer::SceneInstance>(w.leaf_moves.data(), w.leaf_moves.size());
#endif
}

bool Walker::flush_leaves(renderer::SceneRenderer& renderer, std::string* error) {
  std::span<const u32> indices;
  std::span<const renderer::SceneInstance> placements;
  leaf_moves(indices, placements);
  return indices.empty() || renderer.move_instances(indices, placements, error);
}

u64 Walker::leaf_writes() const noexcept {
#if ENGINE_VIEW_WALK_PHYSICS
  return impl_->leaf_writes;
#else
  return 0;
#endif
}

bool Walker::cast_boom(WorldPos from, Vec3 direction, f32 length, f32& out) const noexcept {
#if ENGINE_VIEW_WALK_PHYSICS
  const Impl& w = *impl_;
  if (!w.physical || !w.has_boom_sphere) return false;
  if (!(length > 0.0f)) {
    out = 0.0f;
    return true;
  }
  physics::BodyTransform start;
  start.position = from;
  physics::ShapeHit hit;
  // The collision's bodies alone (`scene_collision::k_scene_surfaces`): the ground, the
  // placements, the scene's meshes and the props, a moved one's kinematic box too. The character's
  // capsule is not a body of the world, so the cast never meets the walker it starts inside.
  if (!w.world.cast_shape(w.boom_sphere, start, direction * length, hit,
                          scene_collision::k_scene_surfaces)) {
    out = length;
    return true;
  }
  const f32 f = hit.fraction < 0.0f ? 0.0f : (hit.fraction > 1.0f ? 1.0f : hit.fraction);
  out = f * length;
  return true;
#else
  (void)from;
  (void)direction;
  (void)length;
  (void)out;
  return false;
#endif
}

// A module's cast (A43; walk.h): the physics world's ray, or its sphere of the call's own radius,
// against the static bodies, and the collision's word for what the body and child were. Without
// physics both of a module's questions answer that there is no collision to ask.
#if ENGINE_VIEW_WALK_PHYSICS
bool Walker::cast(WorldPos origin, Vec3 direction, f32 length, f32 radius,
                  WalkCast& out) const noexcept {
  const Impl& w = *impl_;
  if (!w.physical) return false;
  out = WalkCast{};
  const Vec3 sweep = direction * length;
  out.covered = w.consumer.covers_segment(origin, origin + DVec3{sweep}, radius);
  // What the collision made, a moved prop's kinematic box included (scene_collision.h).
  const physics::LayerMask statics = scene_collision::k_scene_surfaces;
  physics::BodyId body{};
  u32 child = 0;
  f32 fraction = 0.0f;
  if (radius > 0.0f) {
    physics::ShapeHit hit;
    if (!w.world.cast_sphere(origin, radius, sweep, hit, statics)) return true;
    body = hit.body;
    child = hit.child;
    fraction = hit.fraction < 0.0f ? 0.0f : (hit.fraction > 1.0f ? 1.0f : hit.fraction);
    out.normal = hit.normal;
    // The centre where the sphere touched, not the deepest point of the contact.
    out.position = origin + DVec3{sweep * fraction};
  } else {
    physics::RayHit hit;
    if (!w.world.cast_ray(origin, sweep, hit, statics)) return true;
    body = hit.body;
    child = hit.child;
    fraction = hit.fraction;
    out.normal = hit.normal;
    out.position = hit.position;
  }
  // A triangle's normal is its winding's, and an asset may wind either way: the answer's faces the
  // cast, out of what it met.
  const f32 facing =
      out.normal.x * direction.x + out.normal.y * direction.y + out.normal.z * direction.z;
  if (facing > 0.0f) out.normal = out.normal * -1.0f;
  out.hit = true;
  out.distance = fraction * length;
  const scene_collision::HitInfo info = w.consumer.describe_hit(body, child);
  out.what = static_cast<u8>(info.kind);
  out.mesh = info.mesh;
  out.instance = info.instance;
  out.entry = info.entry;
  return true;
}

bool Walker::collision_ground(f64 x, f64 z, f64& out) const noexcept {
  const Impl& w = *impl_;
  if (!w.physical) return false;
  f32 height = 0.0f;
  if (!w.consumer.ground_height(WorldPos{x, 0.0, z}, height)) return false;
  out = static_cast<f64>(height);
  return true;
}

bool Walker::supports(WorldPos at, f32 radius, f32 min_size, std::span<WalkSupport> out,
                      WalkSupports& answer) const noexcept {
  const Impl& w = *impl_;
  if (!w.physical || w.support_scratch.empty()) return false;
  const usize room = out.size() < w.support_scratch.size() ? out.size() : w.support_scratch.size();
  scene_collision::Support* scratch = w.support_scratch.data();  // scratch, not state
  const scene_collision::SupportAnswer a = w.consumer.supports_near(
      at, radius, min_size, std::span<scene_collision::Support>(scratch, room));
  answer.count = a.count;
  answer.found = a.found;
  answer.covered = a.covered;
  for (u32 i = 0; i < a.count; ++i) {
    const scene_collision::Support& s = scratch[i];
    WalkSupport& o = out[i];
    o.position = s.position;
    o.up = s.up;
    o.size_m = s.size_m;
    o.distance = s.distance;
    o.kind = s.kind;
    o.mesh = s.piece.mesh;
    o.instance = s.piece.instance;
    o.entry = s.piece.entry;
    o.part = s.part;
    o.along = s.along;
    o.placement = s.placement;
  }
  return true;
}
u32 Walker::door_count() const noexcept { return static_cast<u32>(impl_->consumer.doors().size()); }
bool Walker::door(u32 index, WalkDoor& out) const noexcept {
  const std::span<const scene_collision::DoorBody> doors = impl_->consumer.doors();
  if (index >= doors.size()) return false;
  out = Impl::walk_door(doors[index]);
  return true;
}
bool Walker::door_by_key(u64 key, WalkDoor& out) const noexcept {
  scene_collision::DoorBody d;
  if (!impl_->consumer.door(key, d)) return false;
  out = Impl::walk_door(d);
  return true;
}
u32 Walker::door_nearest(WorldPos point, f32 radius) const noexcept {
  const u32 i = impl_->consumer.door_nearest(point, radius);
  return i == scene_collision::k_no_index ? k_no_walk_index : i;
}
bool Walker::request_door_toggle(u64 key) noexcept {
  Impl& w = *impl_;
  scene_collision::DoorBody d;
  if (w.door_toggle_count >= k_walk_door_toggles || !w.consumer.door(key, d)) return false;
  w.door_toggles[w.door_toggle_count++] = key;
  return true;
}
// The collision's workers parked and settled for a test (T285; walk.h).
void Walker::pause_collision_ahead(bool paused) {
  if (impl_->physical) impl_->consumer.pause_ahead(paused);
}
void Walker::settle_collision_ahead() {
  if (impl_->physical) impl_->consumer.settle_ahead();
}
#else
void Walker::pause_collision_ahead(bool) {}
void Walker::settle_collision_ahead() {}
u32 Walker::door_count() const noexcept { return 0; }
bool Walker::door(u32, WalkDoor&) const noexcept { return false; }
bool Walker::door_by_key(u64, WalkDoor&) const noexcept { return false; }
u32 Walker::door_nearest(WorldPos, f32) const noexcept { return k_no_walk_index; }
bool Walker::request_door_toggle(u64) noexcept { return false; }
bool Walker::cast(WorldPos, Vec3, f32, f32, WalkCast&) const noexcept { return false; }
bool Walker::collision_ground(f64, f64, f64&) const noexcept { return false; }
bool Walker::supports(WorldPos, f32, f32, std::span<WalkSupport>, WalkSupports&) const noexcept {
  return false;
}
#endif

f32 walk_turn_rate_from_tunables() { return static_cast<f32>(walk_turn_rate.get()); }

// The orbit mode's heading (walk.h): the move's direction from the camera, by `fly_atan2`.
bool walk_move_heading(Vec2 move, f32 look_yaw, f32& out) noexcept {
  if (move.x == 0.0f && move.y == 0.0f) return false;
  // Forward at yaw is (-sin yaw, 0, -cos yaw) and right (cos yaw, 0, -sin yaw): a move of x right
  // and y forward is the look turned by atan2(-x, y) (a turn to the right is a smaller yaw).
  f32 yaw = look_yaw + fly_atan2(-move.x, move.y);
  if (yaw > k_pi_f) yaw -= k_two_pi_f;
  if (yaw < -k_pi_f) yaw += k_two_pi_f;
  out = yaw;
  return true;
}

f32 walk_turn_toward(f32 heading, f32 target, f32 max_step) noexcept {
  f32 turn = target - heading;
  if (turn > k_pi_f) turn -= k_two_pi_f;
  if (turn < -k_pi_f) turn += k_two_pi_f;
  f32 out = target;
  if (turn > max_step) {
    out = heading + max_step;
  } else if (turn < -max_step) {
    out = heading - max_step;
  }
  if (out > k_pi_f) out -= k_two_pi_f;
  if (out < -k_pi_f) out += k_two_pi_f;
  return out;
}

// The ground-follow's own `ground_at`, so a game's answer is the height the walker would stand on
// there. Its one-point cache is a cache: asked elsewhere, the walker's next look recomputes the
// same numbers.
bool Walker::ground_height(f64 x, f64 z, f64& out) {
  Impl& w = *impl_;
  if (w.ground == nullptr) return false;
  // **Exact, always** (W235; tileset.md, "What may be answered approximately"): a game's state
  // reads it, so it is never a stand-in; its place joins the region read ahead for the next frame,
  // and a read it still makes here is counted as the fault it is.
  w.note_ask(x, z);
  const scene_gen::AskingGround asking(scene_gen::GroundAsk::game);
  const ReadCount counted{w.timing.frame_reads, w.timing.frame_waits, w.timing.frame_wait_ns,
                          &w.timing, w.own_set};
  out = static_cast<f64>(w.ground_at(x, z));
  return true;
}

bool Walker::on_ground() const noexcept {
  const Impl& w = *impl_;
  if (!w.walkable || !w.placed) return false;
#if ENGINE_VIEW_WALK_PHYSICS
  if (w.physical) return w.body.state().ground == physics::Ground::OnGround;
#endif
  return !w.airborne;
}

bool Walker::ground_ready() const noexcept {
  const Impl& w = *impl_;
  if (!w.walkable || !w.placed) return false;
#if ENGINE_VIEW_WALK_PHYSICS
  if (w.physical) {
    // With no terrain there is no ground tile: a held tile under the feet (W303), and those that
    // may keep a cut mesh's triangle under them (W286). In a declared space there is a ground tile
    // and it is not the feet's ground, so the same is asked (W323).
    if (w.ground == nullptr || w.in_space(w.feet)) return w.consumer.covers_segment(w.feet, w.feet);
    f32 height = 0.0f;
    return w.consumer.ground_under(w.feet, height);
  }
#endif
  return true;
}

void Walker::set_speed_scale(f32 walk, f32 sprint) noexcept {
  const auto held = [](f32 s) { return s < 0.0f ? 0.0f : s > 4.0f ? 4.0f : s; };
  impl_->speed_scale = held(walk);
  impl_->sprint_scale = held(sprint);
}

f32 Walker::speed_scale() const noexcept { return impl_->speed_scale; }
f32 Walker::sprint_scale() const noexcept { return impl_->sprint_scale; }

void Walker::set_water(DepthFn depth, const void* context) noexcept {
  impl_->depth = depth;
  impl_->depth_context = context;
}

void Walker::set_props(PropsFn props, void* context) noexcept {
  impl_->props_fn = props;
  impl_->props_context = context;
  impl_->props_version = ~u64{0};
}

void Walker::set_door_service(DoorAskFn ask, void* context) noexcept {
  impl_->door_ask = ask;
  impl_->door_context = context;
}
u64 Walker::door_interacts() const noexcept { return impl_->door_interacts; }
u64 Walker::door_refusals() const noexcept { return impl_->door_refusals; }

f32 wade_scale(f32 depth) noexcept {
  if (depth <= k_wade_ankle_m) return 1.0f;
  if (depth <= k_wade_waist_m)
    return 1.0f - 0.5f * (depth - k_wade_ankle_m) / (k_wade_waist_m - k_wade_ankle_m);
  if (depth <= k_wade_chest_m)
    return 0.5f - 0.25f * (depth - k_wade_waist_m) / (k_wade_chest_m - k_wade_waist_m);
  return 0.25f;
}

WorldPos Walker::teleport(WorldPos at) {
  const WorldPos out = drop_at(at, true);
  if (impl_->walkable && !impl_->refused) ++impl_->stats.teleports;
  return out;
}

void Walker::look_ahead(WorldPos camera) {
  // The authored ground round a flying camera read ahead (W235), so a switch to walking here finds
  // it resident.
  if (impl_->ground != nullptr) {
    ++impl_->ahead_ticks;
    impl_->post_ahead(camera);
  }
#if ENGINE_VIEW_WALK_PHYSICS
  Impl& w = *impl_;
  if (!w.physical) return;  // over a terrain, or on collision alone once made (W303)
  // The drawn ground's time first, as before the ring's update: under a time-lapse nothing is
  // built ahead, and the consumer must know.
  w.consumer.set_ground_time(w.ground_time());
  w.consumer.prefetch(camera, w.ahead_velocity(camera));
#else
  (void)camera;
#endif
}

bool Walker::landing_ready(WorldPos at) noexcept {
  Impl& w = *impl_;
  if (w.ground == nullptr || !(w.ahead_m > 0.0)) return true;
  // Posted every tick the jump waits (a post of the same tiles wakes nothing), on both sets: the
  // walker's own (the ground-follow's feet, a game's queries) and the drawn one (the collision).
  const i64 radius = scene_gen::nearest_mm(w.landing_m);
  bool here = true;
  for (const HeldSet* set : {w.own_set, w.drawn_set != w.own_set ? w.drawn_set : nullptr}) {
    if (set == nullptr) continue;
    hold(set, k_landing_slot, at.x, at.z, radius);
    here = resident(set, at.x, at.z, radius) && here;
  }
  return here;
}

void Walker::note_landing(u32 ticks, bool resident_now) noexcept {
  WalkTiming& t = impl_->timing;
  if (ticks > 0) {
    ++t.landing_waits;
    t.landing_ticks += ticks;
  }
  if (!resident_now) ++t.landing_unread;
}

void Walker::forget_landing() noexcept {
  Impl& w = *impl_;
  for (const HeldSet* set : {w.own_set, w.drawn_set != w.own_set ? w.drawn_set : nullptr})
    if (set != nullptr) hold(set, k_landing_slot, 0.0, 0.0, -1);
}

WorldPos Walker::drop(WorldPos camera) { return drop_at(camera, false); }

bool Walker::refused() const noexcept { return impl_->refused; }

WorldPos Walker::drop_at(WorldPos camera, bool stay) {
  Impl& w = *impl_;
  w.refused = false;
  if (!w.walkable) return camera;
  ++w.stats.drops;
  // **Nothing to stand on** (W303, W323): the walk is refused at the place, naming it. A drop
  // leaves the camera flying where it was, a teleport (`stay`) leaves the walker standing where it
  // stood, its ring put back round its feet. `in_space` is the point a declared space holds, the
  // camera's or the landing's, whose space the log names; null where no space is why.
  const auto refuse = [&](const WorldPos* in_space) -> WorldPos {
    --w.stats.drops;
    ++w.refusals;
    w.refused = true;
    w.refused_at = camera;
    if (in_space != nullptr) {
      const scene_gen::TerrainSpaces& spaces = w.scene->terrain.spaces;
      const u32 space = spaces.find(*in_space);
      ENGINE_LOG_WARN(log_walk, "nothing to stand on here: a space under the terrain with no floor",
                      log::field("space", space == scene_gen::TerrainSpaces::k_none
                                              ? std::string()
                                              : std::string(spaces.name(space))),
                      log::field("x", camera.x), log::field("y", camera.y),
                      log::field("z", camera.z));
    } else {
      ENGINE_LOG_WARN(log_walk, "nothing to stand on here: no terrain and no collision under it",
                      log::field("x", camera.x), log::field("y", camera.y),
                      log::field("z", camera.z));
    }
    if (!stay) {
      // **A refused drop leaves nobody standing** (W310): the session flies on, so `player()`
      // says no player, over a terrain too, even where an earlier drop had put one down; the body
      // stays where it stood, and the next drop that finds ground moves it there.
      w.placed = false;
      return camera;
    }
    if (!w.placed) return camera;
#if ENGINE_VIEW_WALK_PHYSICS
    if (w.physical) {
      w.move_ring(w.feet, true);
      while (w.consumer.refresh(w.feet, w.params.radius) > 0) {
      }
    }
#endif
    return eye();
  };
  // A drop or a teleport stands on ground it may never have read: its reads are the jump's
  // (W239), counted apart from a step's; the region round it is posted for the frames after, and
  // a landing's own post is let go (the tiles stay resident; slot 0 holds them from here).
  const scene_gen::AskingGround asking(scene_gen::GroundAsk::drop);
  const ReadCount counted{w.timing.drop_reads, w.timing.drop_waits, w.timing.drop_wait_ns};
  w.post_ahead(camera);
  for (const HeldSet* set : {w.own_set, w.drawn_set != w.own_set ? w.drawn_set : nullptr})
    if (set != nullptr) hold(set, k_landing_slot, 0.0, 0.0, -1);
#if ENGINE_VIEW_WALK_PHYSICS
  if (!w.make_deferred()) {
    --w.stats.drops;
    return camera;
  }
  if (w.physical) {
    // Every tile round the camera, and its ground as drawn, before anything is looked for; and
    // every prop's proxy in reach, here and at the walk's first tick (`props_now`).
    w.props_now = true;
    w.move_ring(camera, true);
    while (w.consumer.refresh(camera, w.params.radius) > 0) {
    }
    // The highest surface below the camera; a camera under the ground (a flight below the sand)
    // comes up to the surface above it; nothing at all, the ground's own height. Every body the
    // collision made (scene_collision.h `k_scene_surfaces`), so a teleport onto a moved crate
    // stands on it.
    const physics::LayerMask statics = scene_collision::k_scene_surfaces;
    physics::RayHit hit;
    WorldPos feet{camera.x, 0.0, camera.z};
    if (w.world.cast_ray(camera + DVec3{0.0, 0.01, 0.0}, Vec3{0.0f, -20000.0f, 0.0f}, hit,
                         statics)) {
      feet.y = hit.position.y;
    } else if (w.in_space(camera)) {
      // **A camera in a declared space with no floor under it** (W323): what is over it is the
      // street, which the look from 20 km up and the ground's own height would both put it on.
      return refuse(&camera);
    } else if (w.world.cast_ray(camera + DVec3{0.0, 20000.0, 0.0}, Vec3{0.0f, -40000.0f, 0.0f}, hit,
                                statics)) {
      feet.y = hit.position.y;
    } else if (w.ground == nullptr) {
      // **Nothing under it** (W303): no terrain and no collision above or below the place.
      return refuse(nullptr);
    } else {
      feet.y = static_cast<f64>(w.ground_at(camera.x, camera.z));
    }
    feet.y = feet.y + 0.02;
    if (!w.body.valid()) {
      if (w.body.create(w.world, w.character_config(), feet) != physics::Status::Ok) {
        w.physical = false;
        w.collision = w.ground != nullptr ? "ground-follow" : "none";
        w.why = w.ground != nullptr
                    ? "the walker's capsule could not be made from the header's numbers: the "
                      "walker follows the ground"
                    : "the walker's capsule could not be made from the header's numbers, and the "
                      "scene has no terrain to follow: there is nothing to walk on";
      }
    } else {
      (void)w.body.teleport(feet);
    }
    if (w.physical) {
      w.feet = w.body.feet();
      w.placed = true;
      w.stats.hash = hash_combine(w.stats.hash, w.body.hash());
      return eye();
    }
  }
#endif
  if (w.ground == nullptr) {
    // No terrain and no physical walker: nothing to follow (only a capsule the header's numbers
    // cannot make reaches here).
    w.walkable = false;
    --w.stats.drops;
    return camera;
  }
  // Following the ground, there is none to follow in a declared space (W323): a walker without
  // physics cannot know a room's floor, so it is not put down from inside one, nor on a place whose
  // surface is one's (a dock open to the sky).
  const WorldPos landing{camera.x, static_cast<f64>(w.ground_at(camera.x, camera.z)), camera.z};
  if (w.in_space(camera)) return refuse(&camera);
  if (w.in_space(landing)) return refuse(&landing);
  w.feet = landing;
  w.vy = 0.0f;
  w.airborne = false;
  w.placed = true;
  w.stats.hash = hash_combine(hash_combine(w.stats.hash, bits64(w.feet.x)), bits64(w.feet.z));
  return eye();
}

// ---- the walker held, not the frame (W200; scene_collision.md, "The walker held, not the frame")

bool Walker::step_ready() { return impl_->feet_ready(); }

WorldPos Walker::hold_still(WalkHold why) {
  Impl& w = *impl_;
  ++w.timing.held_ticks;
  if (why == WalkHold::first) ++w.timing.hold_runs;
  if (why == WalkHold::landing) ++w.timing.held_landing_ticks;
  ++w.ahead_ticks;
  if (why != WalkHold::landing) w.build_held();
  return eye();
}

bool Walker::ring_ahead(WorldPos at) { return impl_->landing_built(at); }

void Walker::note_hold_expired() noexcept { ++impl_->timing.holds_expired; }

WorldPos Walker::step(const WalkInput& input) {
  Impl& w = *impl_;
  if (!w.walkable || !w.placed) return eye();
  struct Step {
    WalkTiming& into;
    i64 start = time::monotonic_ns();
    ~Step() {
      const i64 took = time::monotonic_ns() - start;
      ++into.steps;
      into.step_ns += took;
      into.max_step_ns = std::max(into.max_step_ns, took);
      into.recent_max_step_ns = std::max(into.recent_max_step_ns, took);
    }
  } const timed{w.timing};
  // A step's reads from disk on this thread are the fault W235 holds at zero.
  const scene_gen::AskingGround asking(scene_gen::GroundAsk::step);
  const ReadCount counted{w.timing.frame_reads, w.timing.frame_waits, w.timing.frame_wait_ns,
                          &w.timing, w.own_set};
  ++w.ahead_ticks;
  const Vec3 direction = heading_direction(input);
  const WorldPos before = w.feet;
  // Wading (walk.h): the depth at the feet before the step scales it, and at the chest a step that
  // leads deeper is not taken. 1 with no water, which leaves every float below as it was.
  const f32 wade = w.wade(before, direction);
#if ENGINE_VIEW_WALK_PHYSICS
  if (w.physical) {
    // The ground round the feet as this frame draws it, and the walker with it: carried by what a
    // refresh changed under it, never left under it (scene_collision.h, `follow`).
    const i64 ring_start = time::monotonic_ns();
    {
      const scene_gen::AskingGround ring(scene_gen::GroundAsk::ring);
      w.move_ring(before, false);
      w.props_now = false;  // the walk's first tick took them (`drop`)
      (void)w.consumer.follow(w.body);
      w.step_doors(input.interact, input.yaw);  // S91: after the ring, before the character moves
    }
    w.timing.ring_ns += time::monotonic_ns() - ring_start;
    // What the step did, from where the sand left it: being carried up a rising dune is not
    // climbing it.
    const WorldPos from = w.body.feet();
    physics::CharacterInput in;
    in.move = direction;
    in.sprint = input.sprint;
    in.jump = input.jump;
    in.crouch = input.crouch && w.params.crouch_height > 0.0f;
    // A game's scale (walk.h): the character's speed times it; 1, the same floats. Crouched (or
    // about to be), the walk's scale: the crouch's speed is a walk's.
    const bool low = in.crouch || w.crouched;
    in.speed_scale = (input.sprint && !low ? w.sprint_scale : w.speed_scale) * wade;
    (void)w.body.step(in);
    const bool was = w.crouched;
    w.crouched = w.body.crouched();
    w.stats.stand_refusals = w.body.stand_refusals();
    w.note_stance(was);
    w.feet = w.body.feet();
    f32 held = std::numeric_limits<f32>::quiet_NaN();
    if (w.body.state().ground == physics::Ground::OnGround) {
      // The feet's own ground: in a declared space there is none, and the ground overhead is not
      // held against the ground as drawn there (W323).
      f32 h = 0.0f;
      if (w.consumer.ground_under(w.feet, h)) held = h;
    }
    w.note(from, w.feet, held);
    w.stats.hash = w.body.hash();
    return eye();
  }
#endif
  // Following the ground: along the heading at the speed, the feet on the ground's height, and a
  // jump an arc of the header's gravity back down onto it. A tick's step is float32, as it always
  // was, and is added to the feet in f64 (ADR-0053).
  // A game's scale on the speed (walk.h): at 1 the product is the header's number to the bit.
  // Crouched, the crouch's speed; with nothing in the way, standing again is never refused.
  const bool was = w.crouched;
  w.crouched = input.crouch && w.params.crouch_height > 0.0f;
  w.note_stance(was);
  const f32 speed = (w.crouched     ? w.params.crouch_speed * w.speed_scale
                     : input.sprint ? w.params.sprint * w.sprint_scale
                                    : w.params.speed * w.speed_scale) *
                    wade;
  w.feet.x = w.feet.x + static_cast<f64>(direction.x * speed * w.dt);
  w.feet.z = w.feet.z + static_cast<f64>(direction.z * speed * w.dt);
  f32 ground = w.ground_at(w.feet.x, w.feet.z);
  if (w.in_space(WorldPos{w.feet.x, static_cast<f64>(ground), w.feet.z})) {
    // The surface there is a declared space's air (a dock open to the sky, W323): no ground to
    // follow, so the step is not taken, as one into the chest's water is not.
    w.feet.x = before.x;
    w.feet.z = before.z;
    ground = w.ground_at(w.feet.x, w.feet.z);
  }
  if (!w.airborne && input.jump) {
    w.airborne = true;
    w.vy = w.params.jump_speed;
  }
  if (w.airborne) {
    w.vy = w.vy - w.params.gravity * w.dt;
    w.feet.y = w.feet.y + static_cast<f64>(w.vy * w.dt);
    if (w.feet.y <= static_cast<f64>(ground) && w.vy <= 0.0f) {
      w.feet.y = static_cast<f64>(ground);
      w.vy = 0.0f;
      w.airborne = false;
    }
  } else {
    w.feet.y = static_cast<f64>(ground);
  }
  w.note(before, w.feet, w.airborne ? std::numeric_limits<f32>::quiet_NaN() : ground);
  u64 h = hash_combine(w.stats.hash, bits64(w.feet.x));
  h = hash_combine(h, bits64(w.feet.y));
  h = hash_combine(h, bits64(w.feet.z));
  w.stats.hash = hash_combine(h, bits(w.vy));
  return eye();
}

JsonValue Walker::summary_json() const {
  const Impl& w = *impl_;
  JsonValue out = JsonValue::object();
  out.set("collision", w.collision);
  out.set("why", w.why);
  out.set("version", static_cast<u64>(walk_version(w.params)));
  out.set("params", walk_params_to_json(w.params));
  out.set("ticks", w.stats.ticks);
  out.set("distance_m", w.stats.distance_m);
  out.set("climb_m", w.stats.climb_m);
  out.set("drops", static_cast<u64>(w.stats.drops));
  out.set("teleports", static_cast<u64>(w.stats.teleports));
  out.set("speed_scale", JsonValue(w.speed_scale));
  out.set("sprint_scale", JsonValue(w.sprint_scale));
  out.set("max_ground_error_m", JsonValue(w.stats.max_ground_error_m));
  out.set("hash", hex16(w.stats.hash));
  if (w.walkable && w.ground == nullptr) {
    // **What the terrain's readers answer without one** (W303; apps.md, "A scene with no terrain"),
    // by name: no number stands in for a ground that is not there.
    out.set("max_ground_error_m", JsonValue());
    JsonValue none = JsonValue::object();
    none.set("ground_error", "none: there is no drawn ground to hold the collision against");
    none.set("ground_height", "none: a game's ground_height answers Unsupported");
    none.set("wading", "measured to the collision's surface under the feet (W307)");
    none.set("ground_follow", "none: with no physics there is nothing to follow");
    out.set("without_terrain", std::move(none));
  }
  if (w.refusals > 0) {
    // The drops and teleports refused for nothing under them, and the last one's place (W303).
    out.set("refusals", static_cast<u64>(w.refusals));
    JsonValue at = JsonValue::array();
    at.push_back(JsonValue(w.refused_at.x));
    at.push_back(JsonValue(w.refused_at.y));
    at.push_back(JsonValue(w.refused_at.z));
    out.set("refused_at", std::move(at));
  }
  // Crouching (walk.h): how often, how long, and the stands a ceiling refused.
  JsonValue crouch = JsonValue::object();
  crouch.set("available", w.params.crouch_height > 0.0f);
  crouch.set("crouches", static_cast<u64>(w.stats.crouches));
  crouch.set("ticks", w.stats.crouched_ticks);
  crouch.set("stand_refusals", w.stats.stand_refusals);
  crouch.set("crouched", w.crouched);
  out.set("crouch", std::move(crouch));
  // Wading (walk.h), only where there is water to wade in: a summary of a scene without any is the
  // one it always was.
  if (w.depth != nullptr) {
    JsonValue wading = JsonValue::object();
    wading.set("max_depth_m", JsonValue(w.stats.max_depth_m));
    wading.set("ticks", w.stats.wading_ticks);
    wading.set("stopped_ticks", w.stats.stopped_ticks);
    out.set("wading", std::move(wading));
  }
  JsonValue bodies = JsonValue::object();
  JsonValue ground = JsonValue::object();
  JsonValue ms = JsonValue::object();
  u64 live = 0;
#if ENGINE_VIEW_WALK_PHYSICS
  if (w.physical) {
    const scene_collision::Stats& s = w.consumer.stats();
    live = s.bodies;
    bodies.set("max", static_cast<u64>(s.max_bodies));
    bodies.set("created", s.bodies_created);
    bodies.set("destroyed", s.bodies_destroyed);
    bodies.set("tiles", static_cast<u64>(s.tiles));
    bodies.set("activated", s.activated);
    bodies.set("deactivated", s.deactivated);
    bodies.set("placements", static_cast<u64>(s.placements));
    bodies.set("max_placements", static_cast<u64>(s.max_placements));
    bodies.set("proxies", static_cast<u64>(s.proxies));
    bodies.set("proxy_triangles", static_cast<u64>(s.proxy_triangles));
    bodies.set("streamed", w.consumer.streamed());
    bodies.set("ground_bytes", s.ground_bytes);
    bodies.set("compound_bytes", s.compound_bytes);
    bodies.set("proxy_bytes", s.proxy_bytes);
    ground.set("samples", s.ground_samples);
    ground.set("refreshes", s.refreshes);
    ground.set("field_evaluations", s.field_evaluations);
    ground.set("max_stale_m", s.max_stale_m);
    ground.set("max_kept_m", s.max_kept_m);
    ground.set("carries", s.carries);
    ground.set("max_carry_m", s.max_carry_m);
    ground.set("lifts", s.lifts);
    ground.set("max_lift_m", s.max_lift_m);
    ms.set("activate_total", static_cast<f64>(s.activate_ns) / 1.0e6);
    ms.set("activate_max", static_cast<f64>(s.max_activate_ns) / 1.0e6);
    ms.set("deactivate_total", static_cast<f64>(s.deactivate_ns) / 1.0e6);
    ms.set("refresh_total", static_cast<f64>(s.refresh_ns) / 1.0e6);
    ms.set("refresh_max", static_cast<f64>(s.max_refresh_ns) / 1.0e6);
    ms.set("proxy_total", static_cast<f64>(s.proxy_ns) / 1.0e6);
    ms.set("ground_sample_total", static_cast<f64>(s.ground_sample_ns) / 1.0e6);
    ms.set("ground_sample_max", static_cast<f64>(s.max_ground_sample_ns) / 1.0e6);
    ms.set("placement_total", static_cast<f64>(s.placement_ns) / 1.0e6);
    ms.set("body_total", static_cast<f64>(s.body_ns) / 1.0e6);
    ms.set("prefetch_wait_total", static_cast<f64>(s.prefetch_wait_ns) / 1.0e6);
    ms.set("prefetch_wait_max", static_cast<f64>(s.max_prefetch_wait_ns) / 1.0e6);
    // The worker's share of the builds ahead, off every tick (scene_collision.md, "The placements
    // built ahead").
    ms.set("ahead_ground_total", static_cast<f64>(s.ahead_ground_ns) / 1.0e6);
    ms.set("ahead_placement_total", static_cast<f64>(s.ahead_placement_ns) / 1.0e6);
    ground.set("placements_ahead", s.placements_ahead);
    ground.set("prefetch_submitted", s.prefetch_submitted);
    ground.set("prefetched", s.prefetched);
    ground.set("prefetch_waits", s.prefetch_waits);
    ground.set("prefetch_inline", s.prefetch_inline);
    ground.set("prefetch_dropped", s.prefetch_dropped);
    // The scene's own meshes' proxies (W200; scene_collision.md, "A scene of authored meshes"):
    // the two halves of their build over every thread, and those built ahead — handed over, built
    // by a job, waited for by a build or the tick, and taken from a job not started.
    ms.set("proxy_cut_total", static_cast<f64>(s.proxy_cut_ns) / 1.0e6);
    ms.set("proxy_shape_total", static_cast<f64>(s.proxy_shape_ns) / 1.0e6);
    ms.set("proxy_ahead_wait_total", static_cast<f64>(s.proxy_ahead_wait_ns) / 1.0e6);
    ms.set("proxy_ahead_wait_max", static_cast<f64>(s.max_proxy_ahead_wait_ns) / 1.0e6);
    ground.set("proxies_handed_ahead", s.proxy_ahead_submitted);
    ground.set("proxies_built_ahead", s.proxy_ahead_built);
    ground.set("proxy_ahead_waits", s.proxy_ahead_waits);
    ground.set("proxy_ahead_taken", s.proxy_ahead_claimed);
    ground.set("proxies_withdrawn_ahead", s.proxy_ahead_withdrawn);
  }
#endif
  bodies.set("live", live);
  out.set("bodies", std::move(bodies));
  out.set("ground", std::move(ground));
  out.set("ms", std::move(ms));
  // **The ground's reads on the walker's thread** (W235; tileset.md, "Reading ahead of a
  // walker"): `frame` is the fault, held at zero by the case that walks into unread ground with a
  // cold reader; `drop` the drops' and teleports' (the jump's, W239); `unread` the drawn ground's
  // asks skipped rather than read; `ahead` what the read-ahead read and holds.
  const WalkTiming t = timing();
  JsonValue reads = JsonValue::object();
  reads.set("frame", t.frame_reads);
  reads.set("frame_waits", t.frame_waits);
  reads.set("frame_wait_ms", JsonValue(static_cast<f64>(t.frame_wait_ns) * 1.0e-6));
  reads.set("drop", t.drop_reads);
  reads.set("drop_waits", t.drop_waits);
  reads.set("unread", t.unread);
  // Whose the frame's were (W235; tileset.md, "Whose reads are on the frame's thread"), on which
  // set and level; `untagged` is zero by construction and says so.
  JsonValue by = JsonValue::object();
  const auto ask = [&](scene_gen::GroundAsk kind) { return t.frame_asks[static_cast<u32>(kind)]; };
  by.set("step", ask(scene_gen::GroundAsk::step));
  by.set("drawn", ask(scene_gen::GroundAsk::drawn));
  by.set("ring", ask(scene_gen::GroundAsk::ring));
  by.set("activation_ground", ask(scene_gen::GroundAsk::activation_ground));
  by.set("activation_placements", ask(scene_gen::GroundAsk::activation_placements));
  by.set("game", ask(scene_gen::GroundAsk::game));
  by.set("untagged", ask(scene_gen::GroundAsk::none));
  reads.set("by", std::move(by));
  reads.set("own_set", t.frame_own_reads);
  reads.set("far", t.frame_far_reads);
  JsonValue ahead = JsonValue::object();
  ahead.set("radius_m", JsonValue(w.ahead_m));
  ahead.set("lead_s", JsonValue(w.ahead_s));
  ahead.set("asked_mib", JsonValue(static_cast<f64>(w.asked_bytes) / (1024.0 * 1024.0)));
  ahead.set("reads", t.ahead_reads);
  ahead.set("tiles", static_cast<u64>(t.ahead_tiles));
  ahead.set("asked_tiles", static_cast<u64>(t.ahead_asked));
  ahead.set("bytes", t.ahead_bytes);
  reads.set("ahead", std::move(ahead));
  // The jumps that waited for their ground (W239; tileset.md, "A jump waits for its ground"): the
  // bound, the jumps that waited, their ticks together, and those taken with it not resident.
  JsonValue landing = JsonValue::object();
  landing.set("bound_s", JsonValue(w.params.landing_s));
  landing.set("radius_m", JsonValue(w.landing_m));
  landing.set("waited", t.landing_waits);
  landing.set("ticks", t.landing_ticks);
  landing.set("unread", t.landing_unread);
  reads.set("landing", std::move(landing));
  out.set("ground_reads", std::move(reads));
  // The ticks the walker was held (W200), only in a session that may hold: every other summary is
  // the one it always was.
  if (w.params.hold_s > 0.0f) {
    JsonValue held = JsonValue::object();
    held.set("bound_s", JsonValue(w.params.hold_s));
    held.set("runs", t.hold_runs);
    held.set("ticks", t.held_ticks);
    held.set("landing_ticks", t.held_landing_ticks);
    held.set("expired", t.holds_expired);
    out.set("hold", std::move(held));
  }
  return out;
}

void set_frame_walker(const Walker& walker, bool walking, renderer::FrameFlora& out) noexcept {
  out.walker = walking && walker.available();
  if (!out.walker) return;
  out.walker_feet = walker.feet();
  out.walker_grounded = walker.on_ground();  // W222: no trail from the air
  out.walker_radius = walker.params().radius;
  // Crouched, the shorter capsule: the fronds a crouching walker passes under stay where they are.
  out.walker_height = walker.crouched() ? walker.params().crouch_height : walker.params().height;
}

const scene_gen::GroundProvider* Walker::ground() const noexcept { return impl_->ground; }

void Walker::take_max_ns(i64& step, i64& query) noexcept {
  step = impl_->timing.recent_max_step_ns;
  query = impl_->timing.recent_max_query_ns;
  impl_->timing.recent_max_step_ns = 0;
  impl_->timing.recent_max_query_ns = 0;
}

namespace {

f64 ms_of(i64 ns) noexcept { return static_cast<f64>(ns) / 1.0e6; }
f64 ms_of(u64 ns) noexcept { return static_cast<f64>(ns) / 1.0e6; }
u32 count_of(u64 n) noexcept { return n > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<u32>(n); }

}  // namespace

void WalkProbe::start(Walker& walker, const scene_gen::TileSource* drawn) noexcept {
  walker_ = &walker;
  started_ns_ = time::monotonic_ns();
  sets_[0] = sets_[1] = nullptr;
#if ENGINE_VIEW_TILESET
  // The renderer's set, which the terrain's workers read, and the walker's own provider's when it
  // is another; the same set once.
  if (drawn != nullptr) sets_[0] = tileset::tile_set_of(*drawn);
  if (walker.ground() != nullptr) {
    const tileset::TileSet* own = tileset::tile_set_of(*walker.ground());
    if (own != sets_[0]) sets_[1] = own;
  }
#else
  (void)drawn;
#endif
  timing_ = walker.timing();
  thread_ = thread_reader();
  all_ = all_readers();
}

WalkProbe::Reader WalkProbe::thread_reader() const noexcept {
  Reader out;
#if ENGINE_VIEW_TILESET
  const tileset::TileSet::ReaderStats t = tileset::TileSet::thread_reader_stats(true);
  out = Reader{t.locks,    t.lock_wait_ns, t.max_lock_wait_ns, t.lock_hold_ns, t.hits, t.misses,
               t.io_bytes, t.io_ns,        t.load_waits};
#endif
  return out;
}

WalkProbe::Reader WalkProbe::all_readers() const noexcept {
  Reader out;
#if ENGINE_VIEW_TILESET
  for (const void* set : sets_) {
    if (set == nullptr) continue;
    const tileset::TileSet::ReaderStats t =
        static_cast<const tileset::TileSet*>(set)->reader_stats();
    out.locks += t.locks;
    out.wait_ns += t.lock_wait_ns;
    out.hold_ns += t.lock_hold_ns;
    out.hits += t.hits;
    out.misses += t.misses;
    out.io_bytes += t.io_bytes;
    out.io_ns += t.io_ns;
    out.load_waits += t.load_waits;
  }
#endif
  return out;
}

void WalkProbe::begin(u32 terrain_stage) noexcept {
  if (walker_ == nullptr) return;
  stage_ = terrain_stage;
  timing_ = walker_->timing();
  i64 step = 0;
  i64 query = 0;
  walker_->take_max_ns(step, query);
  thread_ = thread_reader();
  all_ = all_readers();
  ticks_ns_ = time::monotonic_ns();
}

scene::FrameWalk WalkProbe::end() noexcept {
  scene::FrameWalk out;
  if (walker_ == nullptr) return out;
  const i64 now = time::monotonic_ns();
  const WalkTiming t = walker_->timing();
  i64 max_step = 0;
  i64 max_query = 0;
  walker_->take_max_ns(max_step, max_query);
  const Reader thread = thread_reader();
  const Reader all = all_readers();
  out.wall_s = static_cast<f64>(now - started_ns_) / 1.0e9;
  out.ticks_ms = ms_of(now - ticks_ns_);
  out.steps = count_of(t.steps - timing_.steps);
  out.max_step_ms = ms_of(max_step);
  out.ground_queries = count_of(t.ground_queries - timing_.ground_queries);
  out.ground_query_ms = ms_of(t.ground_query_ns - timing_.ground_query_ns);
  out.max_ground_query_ms = ms_of(max_query);
  out.water_queries = count_of(t.water_queries - timing_.water_queries);
  out.water_ms = ms_of(t.water_ns - timing_.water_ns);
  out.ring_ms = ms_of(t.ring_ns - timing_.ring_ns);
  out.activations = count_of(t.activations - timing_.activations);
  out.activate_ms = ms_of(t.activate_ns - timing_.activate_ns);
  out.activate_ground_ms = ms_of(t.ground_sample_ns - timing_.ground_sample_ns);
  out.activate_placements_ms = ms_of(t.placement_ns - timing_.placement_ns);
  out.activate_bodies_ms = ms_of(t.body_ns - timing_.body_ns);
  out.prefetched = count_of(t.prefetched - timing_.prefetched);
  out.prefetch_waits = count_of(t.prefetch_waits - timing_.prefetch_waits);
  out.prefetch_wait_ms = ms_of(t.prefetch_wait_ns - timing_.prefetch_wait_ns);
  out.prefetch_inline = count_of(t.prefetch_inline - timing_.prefetch_inline);
  out.reader_locks = count_of(thread.locks - thread_.locks);
  out.reader_wait_ms = ms_of(thread.wait_ns - thread_.wait_ns);
  out.reader_max_wait_ms = ms_of(thread.max_wait_ns);
  out.reader_hold_ms = ms_of(thread.hold_ns - thread_.hold_ns);
  out.reader_misses = count_of(thread.misses - thread_.misses);
  out.all_reader_locks = all.locks - all_.locks;
  out.all_reader_wait_ms = ms_of(all.wait_ns - all_.wait_ns);
  out.all_reader_hold_ms = ms_of(all.hold_ns - all_.hold_ns);
  out.all_reader_hits = all.hits - all_.hits;
  out.all_reader_misses = count_of(all.misses - all_.misses);
  out.all_reader_io_bytes = all.io_bytes - all_.io_bytes;
  out.all_reader_io_ms = ms_of(all.io_ns - all_.io_ns);
  out.all_reader_load_waits = count_of(all.load_waits - all_.load_waits);
  out.terrain_stage = stage_;
  out.frame_reads = count_of(t.frame_reads - timing_.frame_reads);
  out.drop_reads = count_of(t.drop_reads - timing_.drop_reads);
  out.unread = count_of(t.unread - timing_.unread);
  out.ahead_reads = count_of(t.ahead_reads - timing_.ahead_reads);
  out.ahead_tiles = t.ahead_tiles;
  out.frame_waits = count_of(t.frame_waits - timing_.frame_waits);
  out.frame_wait_ms = ms_of(t.frame_wait_ns - timing_.frame_wait_ns);
  // Version 4 (W235): whose they were, which set and level, and the thread's reads outside a step,
  // a query and a drop.
  const auto asks = [&](scene_gen::GroundAsk kind) {
    const u32 k = static_cast<u32>(kind);
    return count_of(t.frame_asks[k] - timing_.frame_asks[k]);
  };
  out.step_reads = asks(scene_gen::GroundAsk::step);
  out.drawn_reads = asks(scene_gen::GroundAsk::drawn);
  out.ring_reads = asks(scene_gen::GroundAsk::ring);
  out.activation_ground_reads = asks(scene_gen::GroundAsk::activation_ground);
  out.activation_placement_reads = asks(scene_gen::GroundAsk::activation_placements);
  out.game_reads = asks(scene_gen::GroundAsk::game);
  out.own_set_reads = count_of(t.frame_own_reads - timing_.frame_own_reads);
  out.far_reads = count_of(t.frame_far_reads - timing_.frame_far_reads);
  const u64 counted = u64{out.frame_reads} + out.drop_reads;
  out.other_reads = out.reader_misses > counted ? count_of(out.reader_misses - counted) : 0;
  out.ahead_asked = t.ahead_asked;
  timing_ = t;
  thread_ = thread;
  all_ = all;
  return out;
}

#if ENGINE_VIEW_WALK_PHYSICS
struct CollisionCopy::Impl {
  scene_collision::ProxySource source;
};
const scene_collision::ProxySource* CollisionCopy::get() const noexcept {
  return impl_ != nullptr ? &impl_->source : nullptr;
}
void copy_collision_geometry(const renderer::SceneData& scene, const WalkParams* walk,
                             bool collision_draw, CollisionCopy& out) {
  if (walk == nullptr && !collision_draw) return;
  f32 error = walk != nullptr ? walk->mesh_error_m : scene_collision::mesh_error_tunable();
  if (collision_draw) error = std::min(error, scene_collision::mesh_error_tunable());
  out.impl_ = std::make_unique<CollisionCopy::Impl>();
  out.impl_->source.build(scene, error);
}
#else
struct CollisionCopy::Impl {};
const scene_collision::ProxySource* CollisionCopy::get() const noexcept { return nullptr; }
void copy_collision_geometry(const renderer::SceneData&, const WalkParams*, bool, CollisionCopy&) {}
#endif
CollisionCopy::CollisionCopy() = default;
CollisionCopy::~CollisionCopy() = default;

u64 release_host_geometry(renderer::SceneData& scene) {
  return renderer::release_uploaded_streams(scene, renderer::HostReaders::none);
}

}  // namespace engine::view
