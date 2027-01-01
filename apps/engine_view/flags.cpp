// engine-view's flags as one table (flags.h; docs/subsystems/apps.md, "engine-view's flags are a
// table"; roadmap T243). Until T243 the parser was one else-if chain in main.cpp at MSVC's limit of
// nested blocks (C1061), so a new flag could not add a branch and three flags shared one for that
// reason; the usage was a separate string the chain could disagree with. Each land function below
// is one branch of that chain as it was, its checks and its lines word for word, and the table at
// the end says which flags it lands.
#include "flags.h"

#include "pacing.h"

#include <core/math/math.h>
#include <foundation/net/socket.h>
#include <foundation/tunables/override_flag.h>
#include <systems/renderer/clocks.h>
#include <systems/renderer/terrain_tiles.h>

#include <charconv>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace engine::view {
namespace {

int width_of(std::string_view text) { return static_cast<int>(text.size()); }

// A count is decimal digits and nothing else, within u32 (T265). `strtoul` was not that: where
// `unsigned long` is 32 bits (Windows) it saturates 4294967296 to 4294967295, so the range check
// never fired, and it reads "-1" as that same number on every platform and " 5" or "+5" as 5.
bool parse_u32(const char* text, u32& out) {
  const char* const last = text + std::strlen(text);
  u32 v = 0;
  const std::from_chars_result r = std::from_chars(text, last, v, 10);
  if (r.ec != std::errc{} || r.ptr != last || r.ptr == text) return false;
  out = v;
  return true;
}

bool parse_f32(const char* text, f32& out) {
  char* end = nullptr;
  const double v = std::strtod(text, &end);
  if (end == text || *end != '\0' || !(v > 0.0) || v > 1.0e6) return false;
  out = static_cast<f32>(v);
  return true;
}

// The same, for the flags whose zero is meaningful: a flat surround has no yaw, and Panini at
// d = 0 is the rectilinear picture, which is the comparison the d parameter is measured against.
bool parse_f32_zero_ok(const char* text, f32& out) {
  char* end = nullptr;
  const double v = std::strtod(text, &end);
  if (end == text || *end != '\0' || !(v >= 0.0) || v > 1.0e6) return false;
  out = static_cast<f32>(v);
  return true;
}

// A double the whole of `text` spells, or false.
bool parse_f64(const char* text, f64& out) {
  char* end = nullptr;
  out = std::strtod(text, &end);
  return end != text && *end == '\0';
}

// `count` numbers separated by commas, each within ±`limit` (so finite): `--start`'s position and
// angles, where a negative is as ordinary as a positive. Doubles, so a position 420 km out is the
// number typed and not the float32 three centimetres from it (ADR-0053).
bool parse_numbers(const char* text, f64* out, u32 count, f64 limit) {
  const char* at = text;
  for (u32 i = 0; i < count; ++i) {
    char* end = nullptr;
    const double v = std::strtod(at, &end);
    if (end == at || !(v >= -limit && v <= limit)) return false;
    out[i] = v;
    if (i + 1 < count) {
      if (*end != ',') return false;
      at = end + 1;
    } else if (*end != '\0') {
      return false;
    }
  }
  return true;
}

// `--capture-channels`: what a capture reads back beside the picture. The picture's own channel
// (color for a PNG, light for an EXR) is added by the flag's check, because the file `--capture`
// names is the picture; `color` and `light` listed here ask for the other one as well.
bool parse_capture_channels(std::string_view text, renderer::CaptureChannels& out) {
  out = renderer::CaptureChannels{};
  out.color = false;
  while (!text.empty()) {
    const size_t comma = text.find(',');
    const std::string_view name = text.substr(0, comma);
    if (name == "ids") {
      out.ids = true;
    } else if (name == "depth") {
      out.depth = true;
    } else if (name == "normals") {
      out.normals = true;
    } else if (name == "light") {
      out.light = true;
    } else if (name == "motion") {  // needs renderer.reconstruction.inputs; the capture says so
      out.motion = true;
    } else if (name == "color") {
      out.color = true;
    } else if (name == "depth_m") {
      out.depth_m = true;
    } else if (name == "position_from_eye") {
      out.position_from_eye = true;
    } else {
      return false;
    }
    if (comma == std::string_view::npos) break;
    text.remove_prefix(comma + 1);
  }
  return true;
}

// The protocol's own bounds for the two counts that land multiplied by 1024 in a u32 (request.cpp),
// so the flag and render.load take the same values and the product cannot wrap (T265).
constexpr u32 k_max_deform_pool_mib = 65536u;      // 64 GiB
constexpr u32 k_max_upload_budget_kib = 1048576u;  // 1 GiB

FlagResult refuse(const FlagArgs& in, const char* line) {
  std::fputs(line, in.err);
  return FlagResult::usage;
}

// ---- the land functions: one a branch of the chain they replace ------------------------------

FlagResult land_help(Options&, const FlagArgs&) { return FlagResult::help; }
FlagResult land_version(Options&, const FlagArgs&) { return FlagResult::version; }

FlagResult land_count(Options& o, const FlagArgs& in) {
  const std::string_view a = in.flag;
  u32 n = 0;
  if (!parse_u32(in.values[0], n)) {
    std::fprintf(in.err, "engine-view: %.*s expects a number\n", width_of(a), a.data());
    return FlagResult::usage;
  }
  // The pool's budget is kept in KiB in a u32: a MiB count past this wrapped to a small pool
  // (T265).
  if (a == "--deform-pool-mib" && n > k_max_deform_pool_mib)
    return refuse(in, "engine-view: --deform-pool-mib expects at most 65536 MiB\n");
  if (a == "--width") o.width = n;
  if (a == "--height") o.height = n;
  if (a == "--frames") o.frames = n;
  if (a == "--capture-every") o.capture_every = n;
  if (a == "--temporal-from") o.temporal_from = n;
  if (a == "--adapter") o.adapter = n;
  if (a == "--grid") o.grid = n;
  if (a == "--grid") o.procedural_given = true;
  if (a == "--grid-instances") o.grid_instances = n;
  // The flag is mebibytes, the setting kibibytes: a caller of the module may want a finer budget
  // than a whole MiB (and a test needs one), while a person at a command line does not.
  if (a == "--deform-pool-mib") o.settings.deform_pool_kib = n * 1024;
  if (a == "--rt-budget-mib") o.settings.rt_budget_mib = n;
  if (a == "--reference") o.reference = n;
  if (a == "--bounces") o.bounces = n;
  if (a == "--spp-batch") o.spp_batch = n;
  return FlagResult::run;
}

FlagResult land_time_rate(Options& o, const FlagArgs& in) {
  f64 v = 0.0;
  if (!parse_f64(in.values[0], v) || !(v >= 0.0) || v > 1.0e9)
    return refuse(in, "engine-view: --time-rate expects game seconds per real second, 0 to 1e9\n");
  o.settings.time_rate = v;
  o.time_rate_given = true;  // a restored game state's rate does not override it
  return FlagResult::run;
}

FlagResult land_terrain_rings(Options& o, const FlagArgs&) {
  o.settings.terrain_rings = true;
  return FlagResult::run;
}

FlagResult land_terrain_tiles(Options& o, const FlagArgs&) {
  o.settings.terrain_tiles = true;
  return FlagResult::run;
}

FlagResult land_terrain_far(Options& o, const FlagArgs& in) {
  u32 n = 0;
  if (!parse_u32(in.values[0], n) || n > renderer::k_max_far_levels) {
    std::fprintf(in.err, "engine-view: --terrain-far expects 0 to %u far levels\n",
                 renderer::k_max_far_levels);
    return FlagResult::usage;
  }
  o.settings.terrain_far_levels = static_cast<i32>(n);
  return FlagResult::run;
}

FlagResult land_terrain_far_ratio(Options& o, const FlagArgs& in) {
  u32 n = 0;
  // 0 is the setting's own "no override" (the error rule, the tunable, or ratio four), which the
  // wire's terrain_far_ratio takes too (request.cpp); until T78 the flag refused it.
  if (!parse_u32(in.values[0], n) || n > 128)
    return refuse(in, "engine-view: --terrain-far-ratio expects 0 (no override) to 128\n");
  o.settings.terrain_far_ratio = n;
  return FlagResult::run;
}

FlagResult land_terrain_far_error(Options& o, const FlagArgs& in) {
  const std::string_view a = in.flag;
  f32 v = 0.0f;
  if (!parse_f32_zero_ok(in.values[0], v) || !std::isfinite(v) || v > 1024.0f) {
    std::fprintf(in.err, "engine-view: %.*s expects 0 to 1024\n", width_of(a), a.data());
    return FlagResult::usage;
  }
  if (a == "--terrain-far-error-px")
    o.settings.terrain_far_error_px = v;
  else
    o.settings.terrain_far_error_per_m = v;
  return FlagResult::run;
}

FlagResult land_positive(Options& o, const FlagArgs& in) {
  const std::string_view a = in.flag;
  f32 px = 0.0f;
  if (!parse_f32(in.values[0], px)) {
    std::fprintf(in.err, "engine-view: %.*s expects a positive number\n", width_of(a), a.data());
    return FlagResult::usage;
  }
  (a == "--lod"     ? o.settings.lod_px
   : a == "--sw-px" ? o.settings.sw_px
   : a == "--orbit" ? o.orbit
                    : o.settings.deform_amplitude) = px;
  return FlagResult::run;
}

FlagResult land_not_negative(Options& o, const FlagArgs& in) {
  const std::string_view a = in.flag;
  f32 v = 0.0f;
  if (!parse_f32_zero_ok(in.values[0], v)) {
    std::fprintf(in.err, "engine-view: %.*s expects a number that is not negative\n", width_of(a),
                 a.data());
    return FlagResult::usage;
  }
  if (a == "--side-yaw") o.settings.side_yaw = radians(v);
  if (a == "--panini-d") o.settings.panini_d = v;
  if (a == "--peripheral-lod") o.settings.peripheral_lod = v;
  if (a == "--warmup-seconds") o.warmup_seconds = v;
  if (a == "--foliage-lod") o.settings.foliage_px = v;
  if (a == "--lod-fade") o.settings.lod_fade = v;
  return FlagResult::run;
}

FlagResult land_views(Options& o, const FlagArgs& in) {
  if (!renderer::parse_view_layout(in.values[0], o.settings.views))
    return refuse(in, "engine-view: --views expects single, surround3, or panini\n");
  return FlagResult::run;
}

FlagResult land_deform(Options& o, const FlagArgs& in) {
  if (!renderer::parse_deform_mode(in.values[0], o.settings.deform, o.settings.deform_kind))
    return refuse(in, "engine-view: --deform expects none, identity, wave, or lattice\n");
  return FlagResult::run;
}

// Repeatable: every `--morph` adds a request.
FlagResult land_morph(Options& o, const FlagArgs& in) {
  const std::string_view value = in.values[0];
  if (value.find('=') == std::string_view::npos)
    return refuse(in, "engine-view: --morph expects <name|index>=<weight>\n");
  o.morph_requests.push_back(std::string(value));
  return FlagResult::run;
}

// Optional value, read the way `--animate`'s is: a following argument is the clip unless it is
// another flag.
FlagResult land_morph_animate(Options& o, const FlagArgs& in) {
  o.morph_animate = true;
  if (in.count != 0) o.morph_clip = in.values[0];
  return FlagResult::run;
}

FlagResult land_static_shape_kib(Options& o, const FlagArgs& in) {
  if (!parse_u32(in.values[0], o.settings.static_shape_kib))
    return refuse(in, "engine-view: --static-shape-kib expects a number\n");
  return FlagResult::run;
}

FlagResult land_anim_lod(Options& o, const FlagArgs& in) {
  const std::string_view value = in.values[0];
  if (value != "on" && value != "off")
    return refuse(in, "engine-view: --anim-lod expects on or off\n");
  o.anim_lod = value == "on";
  return FlagResult::run;
}

FlagResult land_anim_lod_scale(Options& o, const FlagArgs& in) {
  if (!parse_f32(in.values[0], o.anim_lod_scale))
    return refuse(in, "engine-view: --anim-lod-scale expects a positive number\n");
  return FlagResult::run;
}

FlagResult land_anim_speed(Options& o, const FlagArgs& in) {
  if (!parse_f32(in.values[0], o.anim_speed))
    return refuse(in, "engine-view: --anim-speed expects a positive number\n");
  return FlagResult::run;
}

// The one flag whose value is optional (with `--morph-animate`): `--animate` plays the skin's first
// clip and `--animate Run` names one. A following argument is the clip unless it is another flag,
// which is what lets `--animate --frames 6` mean what it reads as.
FlagResult land_animate(Options& o, const FlagArgs& in) {
  o.animate = true;
  if (in.count != 0) o.clip = in.values[0];
  return FlagResult::run;
}

FlagResult land_finest(Options& o, const FlagArgs&) {
  o.finest = true;
  return FlagResult::run;
}

FlagResult land_rt_templates(Options& o, const FlagArgs&) {
  o.settings.rt_templates = true;
  return FlagResult::run;
}

FlagResult land_stream(Options& o, const FlagArgs&) {
  o.settings.stream = true;
  return FlagResult::run;
}

FlagResult land_page_budget(Options& o, const FlagArgs& in) {
  const std::string_view a = in.flag;
  u32 n = 0;
  if (!parse_u32(in.values[0], n)) {
    std::fprintf(in.err, "engine-view: %.*s expects a number\n", width_of(a), a.data());
    return FlagResult::usage;
  }
  // The upload budget is kept in bytes in a u32: a KiB count past this wrapped (T265).
  if (a == "--upload-budget" && n > k_max_upload_budget_kib)
    return refuse(in, "engine-view: --upload-budget expects at most 1048576 KiB\n");
  // Mebibytes for the residency budget and kibibytes for the per-frame upload, because that is the
  // scale each one is thought about at: a budget is a fraction of a scene and an upload is a
  // fraction of a frame.
  o.settings.stream = true;
  if (a == "--page-budget") o.settings.page_budget_bytes = u64{n} * 1024 * 1024;
  if (a == "--upload-budget") o.settings.upload_budget_bytes = n * 1024;
  return FlagResult::run;
}

FlagResult land_page_budget_pct(Options& o, const FlagArgs& in) {
  u32 n = 0;
  if (!parse_u32(in.values[0], n) || n == 0 || n > 100)
    return refuse(in, "engine-view: --page-budget-pct expects 1..100\n");
  o.page_budget_pct = n;
  o.settings.stream = true;
  return FlagResult::run;
}

FlagResult land_page_source(Options& o, const FlagArgs& in) {
  const std::string_view value = in.values[0];
  if (value == "auto") {
    o.page_source = Options::PageSource::automatic;
  } else if (value == "file") {
    o.page_source = Options::PageSource::file;
  } else if (value == "host") {
    o.page_source = Options::PageSource::host;
  } else {
    return refuse(in, "engine-view: --page-source expects auto, file, or host\n");
  }
  o.settings.stream = true;
  return FlagResult::run;
}

// Three values: the distance to start at, the distance to end at, and how many steps.
FlagResult land_fly(Options& o, const FlagArgs& in) {
  u32 steps = 0;
  if (!parse_f32(in.values[0], o.fly_from) || !parse_f32(in.values[1], o.fly_to) ||
      !parse_u32(in.values[2], steps) || steps < 2) {
    return refuse(in,
                  "engine-view: --fly expects two positive distances in mesh radii and a step "
                  "count of at least 2\n");
  }
  o.fly_frames = steps;
  return FlagResult::run;
}

FlagResult land_raster(Options& o, const FlagArgs& in) {
  if (!renderer::parse_raster_mode(in.values[0], o.settings.raster))
    return refuse(in, "engine-view: --raster expects direct, hw, vertex, sw, auto, or rt\n");
  return FlagResult::run;
}

FlagResult land_shadows(Options& o, const FlagArgs& in) {
  const std::string_view value = in.values[0];
  // `auto` is the default, not a spelling the flag takes: it is what no flag means.
  if (value == "auto" || !renderer::parse_shadow_mode(value, o.settings.shadows))
    return refuse(in, "engine-view: --shadows expects off, rt, csm, or hybrid\n");
  return FlagResult::run;
}

FlagResult land_shadow_ray(Options& o, const FlagArgs& in) {
  const std::string_view a = in.flag;
  f32 metres = 0.0f;
  // 0 is a setting as the line says (T265): no rays, or a hard switch with no band, which the
  // protocol's shadow_ray_distance_m and shadow_ray_band_m take too (request.cpp).
  if (!parse_f32_zero_ok(in.values[0], metres)) {
    std::fprintf(in.err, "engine-view: %.*s expects metres, 0 to 1000000\n", width_of(a), a.data());
    return FlagResult::usage;
  }
  (a == "--shadow-ray-distance" ? o.settings.shadow_ray_distance_m : o.settings.shadow_ray_band_m) =
      metres;
  return FlagResult::run;
}

FlagResult land_shadow_map(Options& o, const FlagArgs& in) {
  u32 n = 0;
  const bool cascades = in.flag == "--shadow-cascades";
  if (!parse_u32(in.values[0], n) || (cascades && (n < 1 || n > 4)) ||
      (!cascades && (n < 64 || n > renderer::k_max_shadow_map))) {
    return refuse(in, cascades ? "engine-view: --shadow-cascades expects 1 to 4\n"
                               : "engine-view: --shadow-map expects 64 to 4096 texels\n");
  }
  (cascades ? o.settings.shadow_cascades : o.settings.shadow_map) = n;
  return FlagResult::run;
}

FlagResult land_shadow_distance(Options& o, const FlagArgs& in) {
  if (!parse_f32(in.values[0], o.settings.shadow_distance))
    return refuse(in, "engine-view: --shadow-distance expects a positive distance\n");
  return FlagResult::run;
}

FlagResult land_view(Options& o, const FlagArgs& in) {
  if (!renderer::parse_view_mode(in.values[0], o.settings.view_mode)) {
    return refuse(in,
                  "engine-view: --view expects id, tri, depth, shaded, normals, uv, shadow, "
                  "albedo, occlusion, detail, ramp, sun-specular, or sun-specular-legacy\n");
  }
  return FlagResult::run;
}

// The flags that only name a file, a directory or a spec: the value is kept as typed.
FlagResult land_text(Options& o, const FlagArgs& in) {
  const std::string_view a = in.flag;
  std::string& named = a == "--capture"           ? o.capture
                       : a == "--log"             ? o.log_spec
                       : a == "--shaders"         ? o.shaders
                       : a == "--mesh"            ? o.mesh
                       : a == "--scene"           ? o.scene
                       : a == "--ddc"             ? o.ddc
                       : a == "--materials"       ? o.materials
                       : a == "--medium-debug"    ? o.medium_debug
                       : a == "--camera-path"     ? o.camera_path
                       : a == "--overlay"         ? o.overlay
                       : a == "--benchmark"       ? o.benchmark
                       : a == "--marker-captures" ? o.marker_captures
                       : a == "--temporal"        ? o.temporal
                       : a == "--record-input"    ? o.record_input
                       : a == "--startup-trace"   ? o.startup_trace
                       : a == "--player"          ? o.player
                       : a == "--game-state"      ? o.game_state
                       : a == "--audio"           ? o.audio
                       : a == "--audio-out"       ? o.audio_out
                       : a == "--inject-input"    ? o.inject_input
                       : a == "--input-map"       ? o.input_map
                       : a == "--tunables"        ? o.tunables_file
                       : a == "--world-log"       ? o.world_log
                       : a == "--world-handover"  ? o.world_handover
                       : a == "--roles"           ? o.roles
                                                  : o.dump_action_map;
  named = in.values[0];
  return FlagResult::run;
}

// `--listen`: loopback or nothing (AGENTS.md, a listener binds loopback unless the user opts in),
// refused here, before anything binds, in the net module's own words (camera_door.h, T241).
FlagResult land_listen(Options& o, const FlagArgs& in) {
  std::string why;
  if (!net::parse_loopback_address(in.values[0], o.listen_port, why)) {
    std::fprintf(in.err, "engine-view: --listen %s: %s\n", in.values[0], why.c_str());
    return FlagResult::usage;
  }
  o.listen = in.values[0];
  return FlagResult::run;
}

FlagResult land_procedural(Options& o, const FlagArgs& in) {
  o.procedural = in.values[0];
  o.procedural_given = true;
  return FlagResult::run;
}

FlagResult land_seams(Options& o, const FlagArgs& in) {
  const std::string_view rule = in.values[0];
  geometry::SeamRule seam = geometry::SeamRule::protect;
  if (rule == "none") {
    seam = geometry::SeamRule::none;
  } else if (rule == "lock") {
    seam = geometry::SeamRule::lock;
  } else if (rule != "protect") {
    return refuse(in, "engine-view: a seam rule is none, protect, or lock\n");
  }
  (in.flag == "--uv-seams" ? o.lod.uv_seams : o.lod.normal_seams) = seam;
  return FlagResult::run;
}

FlagResult land_weight(Options& o, const FlagArgs& in) {
  const std::string_view a = in.flag;
  f32 weight = 0.0f;
  if (!parse_f32_zero_ok(in.values[0], weight)) {
    std::fprintf(in.err, "engine-view: %.*s takes a weight in thousandths\n", width_of(a),
                 a.data());
    return FlagResult::usage;
  }
  (a == "--uv-weight" ? o.lod.uv_weight : o.lod.normal_weight) = weight / 1000.0f;
  return FlagResult::run;
}

// The switches that set one thing and take nothing.
FlagResult land_switch(Options& o, const FlagArgs& in) {
  const std::string_view a = in.flag;
  if (a == "--no-cache") o.cache = false;
  if (a == "--no-present-timing") o.present_timing = false;
  if (a == "--borderless") o.borderless = true;
  if (a == "--fullscreen") o.fullscreen = true;
  if (a == "--no-vsync") o.vsync = false;
  if (a == "--no-cull") o.settings.cull = false;
  if (a == "--no-occlusion") o.settings.occlusion = false;
  if (a == "--no-cone") o.settings.cone = false;
  if (a == "--no-shadow-casters") o.settings.shadow_casters = false;
  if (a == "--no-medium") o.no_medium = true;            // brief-volumetrics
  if (a == "--collision-draw") o.collision_draw = true;  // P62
  if (a == "--no-texture-sharing") o.settings.share_textures = false;
  if (a == "--terrain-async") o.terrain_async = true;
  if (a == "--orbit-lights") o.settings.orbit_lights = true;
  if (a == "--validation") o.validation = true;
  if (a == "--offscreen") o.offscreen = true;
  if (a == "--interactive") o.interactive = true;
  if (a == "--walk") o.walk = true;
  if (a == "--memory-report") o.memory_report = true;  // run_view enables it, before the load
  if (a == "--no-loading-overlay") o.loading_overlay = false;
  if (a == "--load-on-main") o.load_on_main = true;
  if (a == "--census") o.census = true;
  if (a == "--verify-occlusion") o.verify_occlusion = true;
  if (a == "--world") o.world = true;
  if (a == "--require-quiet") o.require_quiet = true;
  if (a == "--windowed") o.windowed = true;
  return FlagResult::run;
}

FlagResult land_collision_draw_radius(Options& o, const FlagArgs& in) {  // P62
  o.collision_draw = true;
  // The whole value is the number (T265: `strtof` alone took "5abc" as 5).
  if (!parse_f32(in.values[0], o.collision_draw_radius))
    return refuse(in,
                  "engine-view: --collision-draw-radius expects metres above 0, at most 1000000\n");
  return FlagResult::run;
}

// The three lights flags (R256): `--no-lights` is both halves, the stand-in's two and the scene's
// fires' lights and lamps (R239).
FlagResult land_lights(Options& o, const FlagArgs& in) {
  if (in.flag != "--no-scene-lights") o.settings.lights = false;
  if (in.flag != "--no-stand-in-lights") o.settings.scene_lights = false;
  return FlagResult::run;
}

FlagResult land_sun(Options& o, const FlagArgs& in) {
  const char* v = in.values[0];
  const char* comma = std::strchr(v, ',');
  char* end = nullptr;
  const f64 az = std::strtod(v, &end);
  const bool az_ok = comma != nullptr && end == comma;
  const f64 el = az_ok ? std::strtod(comma + 1, &end) : 0.0;
  if (!az_ok || *end != '\0' || !std::isfinite(az) || !(el >= -90.0 && el <= 90.0)) {
    return refuse(in,
                  "engine-view: --sun takes <azimuth,elevation> in degrees, the elevation "
                  "within -90..90\n");
  }
  o.settings.sun_azimuth_deg = static_cast<f32>(az);
  o.settings.sun_elevation_deg = static_cast<f32>(el);
  return FlagResult::run;
}

FlagResult land_sun_rate(Options& o, const FlagArgs& in) {
  f64 v = 0.0;
  if (!parse_f64(in.values[0], v) || !(v >= 0.0) || v > 1.0e7)
    return refuse(in, "engine-view: --sun-rate expects game seconds per real second, 0 to 1e7\n");
  o.sun_rate = v;
  return FlagResult::run;
}

// The day's length in real seconds (renderer/clocks.h): the sun rate said the other way round,
// 3,600 a sixty-minute day, 0 a still sky.
FlagResult land_day_length(Options& o, const FlagArgs& in) {
  f64 v = 0.0;
  if (!parse_f64(in.values[0], v) || !(v >= 0.0) || !std::isfinite(v) ||
      (v > 0.0 && v < 86'400.0 / 1.0e7)) {
    return refuse(in,
                  "engine-view: --day-length expects real seconds a day (3600 is a sixty-minute "
                  "day, 0 a still sky), at least 0.00864\n");
  }
  o.sun_rate = renderer::sun_rate_of_day(v);
  return FlagResult::run;
}

// World seconds a real second: what every animation and the dunes' time-lapse run at.
FlagResult land_world_rate(Options& o, const FlagArgs& in) {
  f64 v = 0.0;
  if (!parse_f64(in.values[0], v) || !(v >= 0.0) || v > 1.0e7) {
    return refuse(in,
                  "engine-view: --world-rate expects world seconds per real second, 0 to 1e7 "
                  "(0 pauses every animation, 1 is real time)\n");
  }
  o.world_rate = v;
  return FlagResult::run;
}

FlagResult land_sky_disc_scale(Options& o, const FlagArgs& in) {
  f64 v = 0.0;
  if (!parse_f64(in.values[0], v) || !(v >= 1.0 && v <= 20.0)) {
    return refuse(in,
                  "engine-view: --sky-disc-scale expects a factor on the sun's and the moon's "
                  "discs, 1 (physical) to 20\n");
  }
  o.sky_disc_scale = static_cast<f32>(v);
  return FlagResult::run;
}

FlagResult land_time_of_day(Options& o, const FlagArgs& in) {
  f64 v = 0.0;
  if (!parse_f64(in.values[0], v) || !(v >= 0.0 && v < 24.0))
    return refuse(in, "engine-view: --time-of-day expects an hour, 0 to 24 (17.5 is 17:30)\n");
  o.time_of_day = v;
  return FlagResult::run;
}

FlagResult land_ground_time(Options& o, const FlagArgs& in) {
  f64 v = 0.0;
  if (!parse_f64(in.values[0], v) || !std::isfinite(v))
    return refuse(in,
                  "engine-view: --ground-time expects game seconds (94608000 is three years)\n");
  o.ground_time_s = v;
  return FlagResult::run;
}

FlagResult land_exposure(Options& o, const FlagArgs& in) {
  const std::string_view a = in.flag;
  f64 v = 0.0;
  if (!parse_f64(in.values[0], v) || !(v >= -30.0 && v <= 30.0)) {
    std::fprintf(in.err, "engine-view: %.*s expects stops, -30 to 30\n", width_of(a), a.data());
    return FlagResult::usage;
  }
  if (a == "--exposure") {
    o.settings.exposure_ev = static_cast<f32>(v);
  } else {
    o.settings.exposure_ev100 = static_cast<f32>(v);
  }
  return FlagResult::run;
}

FlagResult land_capture_channels(Options& o, const FlagArgs& in) {
  if (!parse_capture_channels(in.values[0], o.capture_channels)) {
    return refuse(in,
                  "engine-view: --capture-channels expects a list of color, light, ids, depth, "
                  "normals, motion, depth_m and position_from_eye, e.g. ids,normals\n");
  }
  o.capture_channels_set = true;
  return FlagResult::run;
}

// Two values: a position and two angles.
FlagResult land_start(Options& o, const FlagArgs& in) {
  f64 p[3] = {};
  f64 yp[2] = {};
  if (!parse_numbers(in.values[0], p, 3, 1.0e300) || !parse_numbers(in.values[1], yp, 2, 720.0) ||
      !(yp[1] > -90.0 && yp[1] < 90.0)) {
    return refuse(in,
                  "engine-view: --start expects a position and two angles in degrees, e.g. "
                  "--start 0,4,900 0,-5 (x,y,z yaw,pitch; pitch within -90..90)\n");
  }
  // Anywhere a world cell can name (world.h): a world position is i32 cells of 64 m, 1.37e11 m
  // each way, and one past that has no cell for the renderer to put the eye in.
  const WorldPos at{p[0], p[1], p[2]};
  if (!world_cell_valid(at)) {
    std::fprintf(in.err,
                 "engine-view: --start %s is outside the world: a position's every coordinate "
                 "must be within %.0f m of the origin, where a 64 m cell's i32 index ends\n",
                 in.values[0], k_world_extent_m);
    return FlagResult::usage;
  }
  o.start_given = true;
  o.start_position = at;
  o.start_yaw_deg = static_cast<f32>(yp[0]);
  o.start_pitch_deg = static_cast<f32>(yp[1]);
  return FlagResult::run;
}

// The report main() writes at exit (report.h) is run_view's to name, once the flags are read.
FlagResult land_report(Options& o, const FlagArgs& in) {
  o.report_given = true;
  o.report = in.values[0];
  return FlagResult::run;
}

// The report, its block logs down to n MiB (apps.md). Until T265 a bad value was refused with no
// line, so the run ended with exit 2 and nothing saying why.
FlagResult land_memory_report_floor(Options& o, const FlagArgs& in) {
  u32 n = 0;
  if (!parse_u32(in.values[0], n) || n == 0)
    return refuse(in, "engine-view: --memory-report-floor-mib expects MiB, 1 or more\n");
  o.memory_report_floor_mib = n;
  return FlagResult::run;
}

// The one row that lands when its value is missing: that line is printed after "needs a value".
FlagResult land_test_slow_load(Options& o, const FlagArgs& in) {
  if (in.count == 0 || !parse_u32(in.values[0], o.test_slow_load_ms) ||
      o.test_slow_load_ms > 60000) {
    return refuse(in, "engine-view: --test-slow-load takes milliseconds, 0..60000\n");
  }
  return FlagResult::run;
}

// A game is played from the session, live or replayed; so is a replay.
FlagResult land_session_file(Options& o, const FlagArgs& in) {
  (in.flag == "--game" ? o.game : o.replay_input) = in.values[0];
  o.interactive = true;
  return FlagResult::run;
}

FlagResult land_on_end(Options& o, const FlagArgs& in) {  // brief P44: the run's end, seen
  o.on_end = in.values[0];
  if (o.on_end != "panel" && o.on_end != "quit") {
    std::fprintf(in.err, "engine-view: --on-end takes panel or quit, not %s\n", o.on_end.c_str());
    return FlagResult::usage;
  }
  return FlagResult::run;
}

// Repeated flags accumulate (override_flag.h); replacing the list dropped every earlier flag's
// settings without a word.
FlagResult land_tunable(Options& o, const FlagArgs& in) {
  tunables::add_override_flag(o.tunable_overrides, in.values[0]);
  return FlagResult::run;
}

FlagResult land_census_pixels(Options& o, const FlagArgs&) {
  o.census = true;
  o.census_pixels = true;
  return FlagResult::run;
}

FlagResult land_world_instances(Options& o, const FlagArgs& in) {
  const std::string_view how = in.values[0];
  if (how != "tiles" && how != "whole") {
    std::fprintf(in.err, "engine-view: --world-instances takes tiles or whole, not %s\n",
                 in.values[0]);
    return FlagResult::usage;
  }
  o.world_instances = how == "tiles";
  return FlagResult::run;
}

FlagResult land_far_forest(Options& o, const FlagArgs& in) {
  const std::string_view how = in.values[0];
  if (how != "on" && how != "off") {
    std::fprintf(in.err, "engine-view: --far-forest takes on or off, not %s\n", in.values[0]);
    return FlagResult::usage;
  }
  o.settings.far_forest = how == "on";
  return FlagResult::run;
}

FlagResult land_repeat(Options& o, const FlagArgs& in) {
  const std::string_view a = in.flag;
  u32 n = 0;
  if (!parse_u32(in.values[0], n) || (a == "--repeat" && (n == 0 || n > 100))) {
    std::fprintf(in.err, "engine-view: %.*s expects a number%s\n", width_of(a), a.data(),
                 a == "--repeat" ? " within 1..100" : "");
    return FlagResult::usage;
  }
  if (a == "--repeat") o.repeats = n;
  if (a == "--warmup") o.warmup = n;
  if (a == "--wait-quiet") o.wait_quiet_s = n;
  return FlagResult::run;
}

FlagResult land_swapchain(Options& o, const FlagArgs& in) {
  const std::string_view a = in.flag;
  u32 n = 0;
  const bool images = a == "--swapchain-images";
  if (!parse_u32(in.values[0], n) || n < (images ? 2u : 1u) || n > (images ? 8u : 3u)) {
    std::fprintf(in.err, "engine-view: %.*s expects a number within %s\n", width_of(a), a.data(),
                 images ? "2..8" : "1..3");
    return FlagResult::usage;
  }
  (images ? o.swapchain_images : o.frames_in_flight) = n;
  return FlagResult::run;
}

FlagResult land_present_max_hz(Options& o, const FlagArgs& in) {
  u32 n = 0;
  if (!parse_u32(in.values[0], n) || n > 100000u)
    return refuse(in, "engine-view: --present-max-hz expects a number within 0..100000\n");
  o.present_max_hz = static_cast<i64>(n);
  return FlagResult::run;
}

FlagResult land_present(Options& o, const FlagArgs& in) {
  o.present = in.values[0];
  if (!parse_present_mode(o.present, nullptr)) {
    return refuse(in,
                  "engine-view: --present expects fifo, fifo-relaxed, mailbox, immediate or "
                  "fifo-latest-ready\n");
  }
  return FlagResult::run;
}

FlagResult land_pace(Options& o, const FlagArgs& in) {
  o.pace = in.values[0];
  if (o.pace != "auto" && o.pace != "off" && o.pace != "display")
    return refuse(in, "engine-view: --pace expects auto, display or off\n");
  return FlagResult::run;
}

FlagResult land_present_bits(Options& o, const FlagArgs& in) {
  const std::string_view value = in.values[0];
  if (value == "auto") {
    o.present_bits = 0;
  } else if (value == "8" || value == "10") {
    o.present_bits = value == "8" ? 8u : 10u;
  } else {
    return refuse(in, "engine-view: --present-bits expects auto, 8 or 10\n");
  }
  return FlagResult::run;
}

FlagResult land_present_format(Options& o, const FlagArgs& in) {
  const std::string_view value = in.values[0];
  if (value == "auto") {
    o.present_format = gfx::PresentFormat::Auto;
  } else if (value == "sdr8") {
    o.present_format = gfx::PresentFormat::Sdr8;
  } else if (value == "sdr10") {
    o.present_format = gfx::PresentFormat::Sdr10;
  } else if (value == "hdr10") {
    o.present_format = gfx::PresentFormat::Hdr10;
  } else if (value == "scrgb") {
    o.present_format = gfx::PresentFormat::ScRgb;
  } else if (value == "linear") {
    o.present_format = gfx::PresentFormat::Linear;
  } else {
    return refuse(in,
                  "engine-view: --present-format expects auto, sdr8, sdr10, hdr10, scrgb or "
                  "linear\n");
  }
  o.present_format_set = true;
  return FlagResult::run;
}

FlagResult land_nits(Options& o, const FlagArgs& in) {
  const std::string_view a = in.flag;
  f64 nits = 0.0;
  if (!parse_f64(in.values[0], nits) || !(nits > 0.0) || nits > 10000.0) {
    std::fprintf(in.err, "engine-view: %.*s expects nits, more than 0 and at most 10000\n",
                 width_of(a), a.data());
    return FlagResult::usage;
  }
  (a == "--peak-nits" ? o.settings.peak_nits : o.settings.paper_white_nits) =
      static_cast<f32>(nits);
  return FlagResult::run;
}

FlagResult land_dither(Options& o, const FlagArgs& in) {
  const std::string_view value = in.values[0];
  if (value != "on" && value != "off")
    return refuse(in, "engine-view: --dither expects on or off\n");
  o.settings.dither = value == "on";
  return FlagResult::run;
}

FlagResult land_water_quality(Options& o, const FlagArgs& in) {
  if (!renderer::parse_water_quality(in.values[0], o.settings.water_quality))
    return refuse(in, "engine-view: --water-quality expects low or high\n");
  return FlagResult::run;
}

// clang-format off
constexpr std::string_view k_usage_synopsis =
    "usage: engine-view [--width <px>] [--height <px>] [--frames <n>] [--capture <file.png>]\n"
    "                   [--capture-every <n>] [--temporal <file.json> [--temporal-from <n>]]\n"
    "                   [--no-vsync] [--adapter <index>] [--validation] [--grid <n>] [--log <spec>]\n"
    "                   [--procedural <n>] [--uv-seams <r>] [--normal-seams <r>] [--uv-weight <n>]\n"
    "                   [--normal-weight <n>]\n"
    "                   [--shaders <manifest.json>] [--lod <px>] [--no-cull] [--no-occlusion] [--no-cone]\n"
    "                   [--foliage-lod <px>] [--lod-fade <f>]\n"
    "                   [--raster direct|hw|vertex|sw|auto|rt] [--sw-px <px>] [--view <mode>] [--orbit <d>]\n"
    "                   [--mesh <file.gltf|file.glb|file.clusters>] [--scene <file.json>]\n"
    "                   [--grid-instances <n>] [--no-cache] [--ddc <dir>] [--materials <dir>] [--no-lights]\n"
    "                   [--no-stand-in-lights] [--no-scene-lights]\n"
    "                   [--sun <azimuth,elevation>] [--sun-rate <game s per real s>] [--orbit-lights]\n"
    "                   [--day-length <s>] [--world-rate <r>] [--sky-disc-scale <k>]\n"
    "                   [--time-of-day <hours>] [--exposure <stops>] [--exposure-ev100 <ev>]\n"
    "                   [--ground-time <game s>] [--no-texture-sharing] [--dither on|off]\n"
    "                   [--water-quality low|high]\n"
    "                   [--no-medium] [--medium-debug froxels|plumes|clouds]\n"
    "                   [--collision-draw] [--collision-draw-radius <m>]\n"
    "                   [--deform none|identity|wave|lattice] [--deform-amplitude <a>] [--rt-templates]\n"
    "                   [--deform-pool-mib <n>] [--rt-budget-mib <n>] [--time-rate <game s per real s>]\n"
    "                   [--stream] [--page-budget <MiB>] [--upload-budget <KiB>]\n"
    "                   [--page-budget-pct <n>] [--page-source auto|file|host] [--fly <a> <b> <n>]\n"
    "                   [--terrain-rings] [--terrain-tiles] [--terrain-far <n>]\n"
    "                   [--terrain-far-error-px <px>] [--terrain-far-error-per-m <m/m>]\n"
    "                   [--terrain-far-ratio <n>]\n"
    "                   [--shadows off|rt|csm|hybrid] [--no-shadow-casters]\n"
    "                   [--shadow-ray-distance <m>] [--shadow-ray-band <m>]\n"
    "                   [--shadow-cascades <n>] [--shadow-map <texels>] [--shadow-distance <d>]\n"
    "                   [--views single|surround3|panini] [--side-yaw <deg>]\n"
    "                   [--panini-d <d>] [--peripheral-lod <mult>]\n"
    "                   [--animate [clip]] [--anim-speed <x>] [--anim-lod on|off]\n"
    "                   [--anim-lod-scale <x>]\n"
    "                   [--morph <name|index>=<weight>] [--morph-animate [clip]]\n"
    "                   [--static-shape-kib <n>]\n"
    "                   [--reference <spp>] [--bounces <n>] [--finest] [--spp-batch <n>]\n"
    "                   [--camera-path <file.json>] [--overlay <manifest.json>] [--offscreen]\n"
    "                   [--benchmark <out.jsonl>] [--repeat <n>] [--warmup <frames>] [--census]\n"
    "                   [--warmup-seconds <s>] [--census-pixels]\n"
    "                   [--verify-occlusion] [--marker-captures <dir>] [--capture-channels <list>]\n"
    "                   [--require-quiet] [--wait-quiet <seconds>] [--terrain-async]\n"
    "                   [--world] [--world-log <out.jsonl>] [--world-handover <out.jsonl>]\n"
    "                   [--world-instances tiles|whole] [--far-forest on|off]\n"
    "                   [--interactive] [--start <x,y,z> <yaw,pitch>] [--walk]\n"
    "                   [--record-input <log.jsonl>]\n"
    "                   [--replay-input <log.jsonl>] [--windowed]\n"
    "                   [--inject-input <log.jsonl>] [--input-map <map.json>]\n"
    "                   [--listen 127.0.0.1:<port> [--roles <roles.json>]]\n"
    "                   [--game <module.dll> [--game-state <state.json>]] [--report <report.json>]\n"
    "                   [--player <rig.glb>] [--audio auto|off|null|<device>] [--audio-out <f.wav>]\n"
    "                   [--on-end panel|quit] [--dump-action-map <f>]\n"
    "                   [--startup-trace <trace.json>] [--memory-report]\n"
    "                   [--memory-report-floor-mib <n>]\n"
    "                   [--no-loading-overlay] [--load-on-main] [--test-slow-load <ms>]\n"
    "                   [--present <mode>] [--swapchain-images <n>] [--frames-in-flight <n>]\n"
    "                   [--pace auto|display|off] [--present-max-hz <n>] [--borderless] [--fullscreen]\n"
    "                   [--no-present-timing]\n"
    "                   [--present-bits auto|8|10] [--present-format auto|sdr8|sdr10|hdr10|scrgb]\n"
    "                   [--peak-nits <n>] [--paper-white-nits <n>]\n"
    "                   [--tunables <file.json>] [--tunable <name=value,...>]\n"
    "       engine-view --version    the commit this binary was built from, as one JSON line\n"
    "       engine-view --help, -h   this text\n"
    "\n";
constexpr std::string_view k_usage_footer =
    "exit codes: 0 ok, 1 error, 2 usage, 3 unavailable (no display, no device, no 64-bit\n"
    "            buffer atomics, or rt asked of a device that cannot trace), 4 the machine was\n"
    "            busy and --require-quiet refused to measure\n";

// name, takes, land, example, help[, alias[, land_when_missing]]: in the order of the usage's
// descriptions, a row with no block of its own beside the row whose block says it.
constexpr Flag k_flags[] = {
    {"--help", FlagTakes::nothing, land_help, "", "", "-h"},
    {"--version", FlagTakes::nothing, land_version, "", ""},
    {"--width", FlagTakes::value, land_count, "640", ""},
    {"--height", FlagTakes::value, land_count, "480", ""},
    {"--adapter", FlagTakes::value, land_count, "0", ""},
    {"--validation", FlagTakes::nothing, land_switch, "", ""},
    {"--no-vsync", FlagTakes::nothing, land_switch, "", ""},
    {"--frames", FlagTakes::value, land_count, "4",
     "  --frames <n>     render n frames, then exit (0: until the window closes)\n"},
    {"--capture", FlagTakes::value, land_text, "out.png",
     "  --capture <file>  write the last frame (implies --frames 60 when unset): a PNG (.png), or\n"
     "                   its linear light as a half-float OpenEXR (.exr; 1.0 the picture's white)\n"
     "                   with <stem>.codes.json, the histogram of the codes it was stored in. An\n"
     "                   hdr10, scrgb or linear picture is captured as .exr only\n"},
    {"--capture-every", FlagTakes::value, land_count, "10",
     "  --capture-every <n>  offscreen, with --capture: also write every n-th frame, drawn at that\n"
     "                   frame, as <capture>-<frame>.png (a time-lapse's sand as it stood then)\n"},
    {"--temporal", FlagTakes::value, land_text, "temporal.json",
     "  --temporal <file>  plain offscreen run: the change between consecutive displayed frames\n"
     "                   from --temporal-from <n> (default 0) on, median to p99.9 by luma band,\n"
     "                   and each frame's mean level, as JSON (renderer.md, \"The change between\n"
     "                   frames, as the eye sees it\")\n"},
    {"--temporal-from", FlagTakes::value, land_count, "5", ""},
    {"--grid", FlagTakes::value, land_count, "65",
     "  --grid <n>       heightfield resolution, n x n vertices (default 257)\n"},
    {"--procedural", FlagTakes::value, land_procedural, "shredded-atlas",
     "  --procedural <n> which scene an absent --mesh builds: heightfield (default), or\n"
     "                   shredded-atlas, the UV-atlas LOD stress fixture (geometry.md)\n"},
    {"--uv-seams", FlagTakes::value, land_seams, "none",
     "  --uv-seams <r>   what a LOD collapse may do at a UV atlas island edge: none, protect\n"
     "                   (default), or lock. --normal-seams <r> is the same at a hard edge\n"},
    {"--normal-seams", FlagTakes::value, land_seams, "lock", ""},
    {"--uv-weight", FlagTakes::value, land_weight, "500",
     "  --uv-weight <n>  UV weight in the simplifier's error metric, in thousandths (default\n"
     "                   500); --normal-weight <n> the same for normals (default 0). All four\n"
     "                   are part of the derived-data cache key\n"},
    {"--normal-weight", FlagTakes::value, land_weight, "0", ""},
    {"--mesh", FlagTakes::value, land_text, "mesh.glb",
     "  --mesh <file>    render a mesh instead of the heightfield: a glTF 2.0 or GLB file (one\n"
     "                   cluster DAG per primitive; materials with their base-color,\n"
     "                   metallic-roughness, and normal textures from the file), or a .clusters\n"
     "                   container that already holds one\n"},
    {"--scene", FlagTakes::value, land_text, "scene.json",
     "  --scene <json>   {\"meshes\":[{\"path\":\"...\"}],\"instances\":[{\"mesh\":0,\"translation\":[x,y,z],\n"
     "                   \"rotation\":[x,y,z,w],\"scale\":[x,y,z]}]}; paths are relative to the file\n"},
    {"--grid-instances", FlagTakes::value, land_count, "3",
     "  --grid-instances <n>  place the loaded mesh n x n times with varied rotation and scale\n"},
    {"--no-cache", FlagTakes::nothing, land_switch, "",
     "  --no-cache       keep nothing: read no derived data the load could make itself and leave\n"
     "                   no file under any root, the scene's own ddc/ included; every mesh is\n"
     "                   built from source. A plan an entry names by its key is read, and refused\n"
     "                   by name when it is not there (docs/subsystems/scene_gen.md, which names\n"
     "                   the one generator that still writes)\n"},
    {"--ddc", FlagTakes::value, land_text, "ddc",
     "  --ddc <dir>      the derived-data root (default: <repo>/ddc, found beside AGENTS.md)\n"},
    {"--materials", FlagTakes::value, land_text, "materials",
     "  --materials <dir>  the material pack a generated mesh's parts fall back to (default:\n"
     "                   <repo>/content/materials, whatever --ddc says; none in a test)\n"},
    {"--no-texture-sharing", FlagTakes::nothing, land_switch, "",
     "  --no-texture-sharing  upload every mesh's own copy of its textures. By default the scene\n"
     "                   uploads one texture per distinct image content and every mesh that samples\n"
     "                   it shares it; this is the old behaviour, for measuring what that saves\n"},
    {"--lod", FlagTakes::value, land_positive, "1.5",
     "  --lod <px>       screen-space error threshold in pixels for LOD selection (default 1)\n"},
    {"--foliage-lod", FlagTakes::value, land_not_negative, "5",
     "  --foliage-lod <px>  the coverage errors' threshold: a leaf card replaces the leaves once what it\n"
     "                   changes projects to this or less (default renderer.lod.foliage_px, 5)\n"},
    {"--lod-fade", FlagTakes::value, land_not_negative, "0.1",
     "  --lod-fade <f>   the foliage switch's cross-fade half band, a fraction of the threshold\n"
     "                   (default renderer.lod.fade, 0.1; 0 switches at once)\n"},
    {"--no-cull", FlagTakes::nothing, land_switch, "",
     "  --no-cull        draw every leaf cluster; no GPU culling or LOD selection\n"},
    {"--no-occlusion", FlagTakes::nothing, land_switch, "",
     "  --no-occlusion   skip two-pass occlusion culling (hw mode only; on by default)\n"},
    {"--no-cone", FlagTakes::nothing, land_switch, "",
     "  --no-cone        skip backface culling of clusters by their normal cones (on by default)\n"},
    {"--no-lights", FlagTakes::nothing, land_lights, "",
     "  --no-lights      only the sun and the sky; no point lights: neither the stand-in's two nor\n"
     "                   the scene's fires' and lamps' (a fire still burns in the medium).\n"
     "                   render.*'s settings.lights and settings.scene_lights\n"},
    {"--no-stand-in-lights", FlagTakes::nothing, land_lights, "",
     "  --no-stand-in-lights, --no-scene-lights\n"
     "                   each half of --no-lights alone (R256): the stand-in's two point lights\n"
     "                   off and the scene's kept (settings.lights), or the scene's fires' lights\n"
     "                   and lamps off and the stand-in's kept (settings.scene_lights)\n"},
    {"--no-scene-lights", FlagTakes::nothing, land_lights, "", ""},
    {"--sun", FlagTakes::value, land_sun, "10,45",
     "  --sun <az,el>    where the sun starts, degrees: azimuth in the ground plane from +x towards\n"
     "                   +z, elevation above the horizon (default: the renderer.sun.* tunables,\n"
     "                   48.37,53.03), still unless its day runs (--sun-rate). Refused for a scene\n"
     "                   with a sky, whose sun stands where its hour puts it: give --time-of-day\n"},
    {"--sun-rate", FlagTakes::value, land_sun_rate, "60",
     "  --sun-rate <r>   run the sun's day at r game seconds per real second (default: the\n"
     "                   renderer.sun.rate tunable, 0): it turns once a game day round the pole on\n"
     "                   the arc through its start, tilted renderer.sun.arc_tilt_deg (40), and\n"
     "                   fades below the horizon. The day is in real seconds: --world-rate never\n"
     "                   moves it; [ and ] step it in an --interactive window. The summary's \"sun\"\n"
     "                   block says where it ended\n"},
    {"--day-length", FlagTakes::value, land_day_length, "3600",
     "  --day-length <s>  the same as the day's length in real seconds: --sun-rate 86400/s (3600\n"
     "                   is a sixty-minute day, 0 a still sky)\n"},
    {"--world-rate", FlagTakes::value, land_world_rate, "0",
     "  --world-rate <r>  world seconds per real second (default 1, real time): the clock the\n"
     "                   water, the fires and smoke, the trees' sway and the cloud drift run on, and\n"
     "                   the dunes' time-lapse with them (it runs --time-rate game seconds a world\n"
     "                   second); 0 pauses them all while the sky keeps its pace. , and . step it in\n"
     "                   an --interactive window (renderer.md, \"One world clock, and the day's\n"
     "                   length\")\n"},
    {"--sky-disc-scale", FlagTakes::value, land_sky_disc_scale, "2",
     "  --sky-disc-scale <k>  a scene with a sky: draw the sun's and the moon's discs k times their\n"
     "                   angular size (1 physical, to 20), each the dimmer by k squared so their\n"
     "                   light is unchanged (the scene's Sky.disc_scale)\n"},
    {"--time-of-day", FlagTakes::value, land_time_of_day, "17.5",
     "  --time-of-day <h>  a scene with a sky (renderer.md, \"The sky\"): start its clock at hour h\n"
     "                   (17.5 is 17:30) of the day its ground stands at, rather than the ground's\n"
     "                   own hour (a civil sky: hour h of its own clock); --sun-rate runs it on.\n"
     "                   The summary's \"sky\": the solar hour, the day, the sun, the moon, the EV\n"},
    {"--ground-time", FlagTakes::value, land_ground_time, "100",
     "  --ground-time <s>  a --scene file's ground at game time s, in place of its terrain's own\n"
     "                   `time` (94608000 is three years): the mesh is built there, whatever stands\n"
     "                   on the ground stands on it, and a sky's clock starts from it.\n"
     "                   render.load's ground_time_s\n"},
    {"--exposure", FlagTakes::value, land_exposure, "1",
     "  --exposure <s>   a sky's exposure s stops brighter than its rule (renderer.md,\n"
     "                   \"Exposure\"); --exposure-ev100 <ev> holds it at that exposure value\n"
     "                   instead (15 a sunlit scene, -3 a moonlit one); a scene with no sky\n"
     "                   has no exposure to set, and a line says so. - = and 0 in a window\n"},
    {"--exposure-ev100", FlagTakes::value, land_exposure, "15", ""},
    {"--dither", FlagTakes::value, land_dither, "off",
     "  --dither on|off  triangular noise of one code step of the colour target added to the picture\n"
     "                   at its output encode, a function of the pixel alone, so a slow gradient (a\n"
     "                   dusk sky) is a fine grain instead of bands (default on; renderer.md, \"The\n"
     "                   output encode\"). render.*'s settings.dither\n"},
    {"--water-quality", FlagTakes::value, land_water_quality, "low",
     "  --water-quality low|high  high (the default): water is translucent by volume, the ground\n"
     "                   under it seen through the surface, dimmed and tinted by each body's\n"
     "                   absorption and scattering; low: the surface alone, its bottom colour\n"
     "                   painted by the depth (water.md). render.*'s settings.water_quality\n"},
    {"--orbit-lights", FlagTakes::nothing, land_switch, "",
     "  --orbit-lights   the two point lights orbit the scene as the frame number advances (off:\n"
     "                   they stand where frame 0 puts them)\n"},
    {"--shadows", FlagTakes::value, land_shadows, "csm",
     "  --shadows <how>  off, rt, csm, or hybrid. rt: every light in the resolve casts a ray-traced\n"
     "                   shadow\n"
     "                   against the structures the frame built from its own visible list; in a\n"
     "                   raster mode the frame runs the acceleration structure chain as well, which\n"
     "                   turns two-pass occlusion culling off (one visible list to build from).\n"
     "                   csm: the sun casts through cascaded shadow maps, drawn from the light by\n"
     "                   the cull pass and the picture's own rasterizer and filtered (3x3 PCF) in\n"
     "                   the resolve; the point lights are unshadowed; hw and vertex paths only.\n"
     "                   hybrid: rt on a surface nearer the eye than --shadow-ray-distance, csm\n"
     "                   past it plus --shadow-ray-band, the two blended across the band; hw and\n"
     "                   vertex paths (the ray path traces alone). The default is rt where the\n"
     "                   device has cluster acceleration structures and ray queries, csm where it\n"
     "                   has not; an explicit rt on a device without them exits 3 with the\n"
     "                   sentence `engine-cli gpu.adapters` reports for it\n"},
    {"--shadow-ray-distance", FlagTakes::value, land_shadow_ray, "50",
     "  --shadow-ray-distance <m>  hybrid: metres from the eye the rays answer within, 0 to\n"
     "                   1000000 (default 100; 0 is the maps alone)\n"},
    {"--shadow-ray-band", FlagTakes::value, land_shadow_ray, "10",
     "  --shadow-ray-band <m>  hybrid: metres past that over which the maps take over, 0 to\n"
     "                   1000000 (default 20; 0 is a hard switch)\n"},
    {"--shadow-cascades", FlagTakes::value, land_shadow_map, "2",
     "  --shadow-cascades <n>  csm: cascades, 1 to 4 (default 4); a frame whose first cascades\n"
     "                   already hold the whole scene draws fewer\n"},
    {"--shadow-map", FlagTakes::value, land_shadow_map, "1024",
     "  --shadow-map <texels>  csm: texels a side per cascade, a power of two (default 2048)\n"},
    {"--shadow-distance", FlagTakes::value, land_shadow_distance, "100",
     "  --shadow-distance <d>  csm: how far from the camera the cascades reach (default: the far\n"
     "                   side of the scene's bounds)\n"},
    {"--no-medium", FlagTakes::nothing, land_switch, "",
     "  --no-medium     do not draw the scene's participating medium (its `medium` block: the dust\n"
     "                   haze, the crest plumes, the far clouds; docs/subsystems/volumetrics.md)\n"},
    {"--medium-debug", FlagTakes::value, land_text, "plumes",
     "  --medium-debug <froxels|plumes|clouds>  draw one of the medium's sources alone, for a look\n"},
    {"--collision-draw", FlagTakes::nothing, land_switch, "",
     "  --collision-draw  draw what the walker collides with over the picture, depth-tested: every\n"
     "                   held tile's proxy triangles as wireframe (a colour a body, the walker's\n"
     "                   tile brighter), the ground's collision lattice, the walker's capsule; the\n"
     "                   tiles round the walker, or round the eye in flight\n"
     "                   (docs/subsystems/scene_collision.md, \"Seeing the collision\")\n"},
    {"--collision-draw-radius", FlagTakes::value, land_collision_draw_radius, "5",
     "  --collision-draw-radius <m>  draw the tiles within this of the walker, above 0 and at\n"
     "                   most 1000000 (default: the collision ring's, walk.collision.radius_tiles)\n"},
    {"--no-shadow-casters", FlagTakes::nothing, land_switch, "",
     "  --no-shadow-casters  with rt shadows, drop what the normal-cone test culls from the\n"
     "                   shadows too. By default a cluster that faces away from the camera is\n"
     "                   kept out of the picture but still built into the frame's acceleration\n"
     "                   structures, so a card seen from behind casts its shadow; this is the old\n"
     "                   behaviour, for measuring what that costs and restores\n"},
    {"--raster", FlagTakes::value, land_raster, "vertex",
     "  --raster <mode>  direct: mesh shaders to color with a depth buffer; hw (default), vertex, sw,\n"
     "                   auto: the visibility buffer through mesh shaders, a vertex shader (the\n"
     "                   baseline tier, chosen automatically without mesh shaders), software, or\n"
     "                   both split by size; rt: ray queries against cluster acceleration structures\n"
     "                   built every frame from the cull output (NVIDIA RTX only; exit 3 elsewhere)\n"},
    {"--sw-px", FlagTakes::value, land_positive, "16",
     "  --sw-px <px>     auto mode: clusters narrower than this go to the software rasterizer (32)\n"},
    {"--view", FlagTakes::value, land_view, "normals",
     "  --view <mode>    id, tri, depth, shaded (default: materials with vertex normals, textures,\n"
     "                   and normal maps under a sun), normals, uv, shadow (the sun's shadow\n"
     "                   alone: white lit, black shadowed, grey facing away), albedo (the\n"
     "                   textured base colour, unlit: what filtering and mip selection alone do),\n"
     "                   occlusion (the material's ambient occlusion, unencoded: byte = AO * 255),\n"
     "                   detail (a terrain's sand detail as data: R ripple height, G the share\n"
     "                   drawn, B grain; black elsewhere), or ramp (a grey test pattern through the\n"
     "                   output encode in place of the scene: black to white, the darkest eighth,\n"
     "                   and four stops past white; E39's 10-bit ramp), sun-specular or\n"
     "                   sun-specular-legacy (linear ground probe: R sun-specular luminance,\n"
     "                   G ground mask, B roughness; capture as linear EXR)\n"},
    {"--orbit", FlagTakes::value, land_positive, "10",
     "  --orbit <d>    orbit at a fixed distance instead of breathing between 8 and 36 units;\n"
     "                   distances scale with the scene radius (10 for the heightfield)\n"},
    {"--deform", FlagTakes::value, land_deform, "wave",
     "  --deform <mode>  deform every instance through the per-frame deformed-vertex pool\n"
     "                   (experiment E25): identity writes the rest pose, wave displaces along the\n"
     "                   vertex normal, lattice runs a 3x3x3 cage over the mesh's bounds\n"},
    {"--deform-amplitude", FlagTakes::value, land_positive, "0.05",
     "  --deform-amplitude <a>  displacement as a fraction of the mesh's bounds (default 0.02)\n"},
    {"--deform-pool-mib", FlagTakes::value, land_count, "4",
     "  --deform-pool-mib <n>  the deformed-vertex pool's budget in MiB (default 8, at most\n"
     "                   65536). The pool is suballocated per frame from the visible list, so\n"
     "                   this bounds what the frame's cut may deform; pairs that do not fit draw\n"
     "                   their rest pose and are counted in deform_overflow_entries. Clamped\n"
     "                   down to what a block per instance's whole mesh would have taken\n"},
    {"--stream", FlagTakes::nothing, land_stream, "",
     "  --stream         geometry pages stream on demand (plan 04, 4.3 step 3 and 4.9): the GPU holds a\n"
     "                   budgeted subset of the scene's cluster pages, the cull pass draws what is\n"
     "                   resident and asks for what it is missing, and the picture converges. The\n"
     "                   summary's \"streaming\" block says what it cost. Refuses --deform, a\n"
     "                   skinned scene, and --rt-templates, each with a reason on stderr\n"},
    {"--page-budget", FlagTakes::value, land_page_budget, "64",
     "  --page-budget <MiB>    the residency budget over the scene's page bytes; 0 (the default) is\n"
     "                   every page, which is streaming with nothing to evict. Implies --stream\n"},
    {"--upload-budget", FlagTakes::value, land_page_budget, "128",
     "  --upload-budget <KiB>  page payload one frame may copy into the pool (default 256 KiB, at\n"
     "                   most 1048576); a value under the largest page is raised to it. Implies\n"
     "                   --stream\n"},
    {"--page-budget-pct", FlagTakes::value, land_page_budget_pct, "25",
     "  --page-budget-pct <n>  the same budget as a percentage of this scene's page bytes, which\n"
     "                   is how a budget is thought about and cannot be said before the load.\n"
     "                   Overrides --page-budget. Implies --stream\n"},
    {"--page-source", FlagTakes::value, land_page_source, "file",
     "  --page-source <s>  where a streamed page's bytes come from: auto (the default: the meshes'\n"
     "                   .clusters containers when every mesh has one, host memory otherwise),\n"
     "                   file (refuse to run if they do not), or host (the SceneData the load\n"
     "                   produced, which is what streaming saved no host memory with)\n"},
    {"--fly", FlagTakes::three_values, land_fly, "2 8 30",
     "  --fly <a> <b> <n>  a scripted fly-in over n frames, from a mesh radii to b, interpolated\n"
     "                   geometrically because what a LOD cut answers to is the ratio of\n"
     "                   distances. Overrides --orbit and sets --frames when it is not set\n"},
    {"--rt-templates", FlagTakes::nothing, land_rt_templates, "",
     "  --rt-templates   --raster rt: build one cluster template per cluster at load and\n"
     "                   instantiate the cut's templates each frame instead of rebuilding the CLAS\n"},
    {"--rt-budget-mib", FlagTakes::value, land_count, "512",
     "  --rt-budget-mib <n>  the most device memory the per-frame cluster acceleration structures\n"
     "                   may take (default: the renderer.rt.budget_mib tunable, or when that is 0,\n"
     "                   its default, a sixteenth of the device's memory, 512 to 4096). They are\n"
     "                   sized by what the frames build, a step above it; a frame that wants more\n"
     "                   than the budget holds drops whole instances' structures, shadow casters\n"
     "                   first, and the summary's \"rt\" block counts it\n"},
    {"--time-rate", FlagTakes::value, land_time_rate, "60",
     "  --time-rate <r>  run a dune terrain's game time at r game seconds per world second (a frame\n"
     "                   is 1/60 s; times --world-rate per real second, and the sky never follows\n"
     "                   it): the field is re-evaluated off the frame whenever its fastest\n"
     "                   band will have moved a quarter of a sample (renderer.terrain.move_fraction)\n"
     "                   and the terrain blended between the last two fields every frame, no vertex\n"
     "                   moving more than that fraction of the spacing in one frame. Offscreen a late\n"
     "                   field is waited for; in a window the sand runs a latency behind game time\n"
     "                   and slows for a late field. , and . step the world's rate it rides. The\n"
     "                   summary's \"time_lapse\" block says how often and what it cost\n"},
    {"--terrain-rings", FlagTakes::nothing, land_terrain_rings, "",
     "  --terrain-rings  draw a dune terrain's ground near the camera at the rings' finer grids\n"
     "                   (terrain.rings.*: 50 cm to 250 m, 1 m to 1 km by default) beside the\n"
     "                   scene's own, rebuilt round the camera as it moves and swapped in whole in\n"
     "                   one frame; with --time-rate they move with the rest of the sand. Built at\n"
     "                   load, round the camera's first position; the summary's \"time_lapse\"\n"
     "                   block counts the re-centres\n"},
    {"--terrain-tiles", FlagTakes::nothing, land_terrain_tiles, "",
     "  --terrain-tiles  draw the ground from the world's tiles: 32 m tiles by default, at a grid\n"
     "                   a ring of the world's tile ring (its \"ground_cells\"), handed over as the\n"
     "                   ring moves, so the ground never ends. A ground that is a tile set\n"
     "                   (terrain.tiles) or a world block's \"ground\": true is drawn so without it;\n"
     "                   this asks it of any other ground right to the millimetre (the dunes'). It\n"
     "                   replaces --terrain-rings; the walker's collision stands on the same tiles\n"},
    {"--terrain-far", FlagTakes::value, land_terrain_far, "2",
     "  --terrain-far <n>  far levels of ground past the world tiles' outermost ring, each twice\n"
     "                   the spacing and reach of the one inside it, out to where the air takes\n"
     "                   the ground (0 to 8; default renderer.terrain.far_levels, 6)\n"},
    {"--terrain-far-error-px", FlagTakes::value, land_terrain_far_error, "1.5",
     "  --terrain-far-error-px <px>  derive far spacing from a measured scene error (0: ratio 4)\n"},
    {"--terrain-far-error-per-m", FlagTakes::value, land_terrain_far_error, "0",
     "  --terrain-far-error-per-m <m/m>  measured height-error envelope per metre of spacing\n"},
    {"--terrain-far-ratio", FlagTakes::value, land_terrain_far_ratio, "4",
     "  --terrain-far-ratio <n>  explicit spacing / outer ring spacing; overrides the error rule\n"
     "                   (1 to 128; 0, the default, is no override)\n"},
    {"--animate", FlagTakes::optional_value, land_animate, "Run",
     "  --animate [clip] play a skinned glTF's animation: the skin becomes a skeleton, a clip is\n"
     "                   ticked at the fixed step, and every instance is skinned through the same\n"
     "                   deformed-vertex pool --deform uses. The optional value names the clip by\n"
     "                   name or by index among the skin's clips; with none, the first one plays.\n"
     "                   With --grid-instances every copy gets its own phase offset, so a crowd is\n"
     "                   not in lockstep. A scene file says it per instance, in an \"animation\"\n"
     "                   block: {\"clip\":\"Run\",\"speed\":1.5,\"phase\":0.4}\n"},
    {"--morph", FlagTakes::value, land_morph, "smile=0.5",
     "  --morph <n>=<w>  play morph channel <n> at weight <w> through the deform chain's **static\n"
     "                   shape** stage, which is cached per instance and costs nothing per frame.\n"
     "                   <n> is the channel's name (glTF's extras.targetNames) or its index.\n"
     "                   Repeatable; an unknown name is a usage error rather than a silent zero\n"},
    {"--morph-animate", FlagTakes::optional_value, land_morph_animate, "Talk",
     "  --morph-animate [clip]  play a clip's weight tracks through the **pose** stage, per frame,\n"
     "                   on top of whatever --morph set. Channels the clip does not name keep the\n"
     "                   asset's own default weights. The clips come from the mesh file, with or\n"
     "                   without a skin; the optional value names one by name or by index among\n"
     "                   the clips that have weight tracks, and with none the first one plays\n"},
    {"--static-shape-kib", FlagTakes::value, land_static_shape_kib, "1024",
     "  --static-shape-kib <n>  the budget for the static shape caches (default 4096). An instance\n"
     "                   that gets none runs its static stage every frame over the cut: the same\n"
     "                   picture, more work, and the summary says how many were cached\n"},
    {"--anim-speed", FlagTakes::value, land_anim_speed, "1.5",
     "  --anim-speed <x> multiply every animated instance's playback rate (default 1)\n"},
    {"--anim-lod", FlagTakes::value, land_anim_lod, "off",
     "  --anim-lod on|off  let the camera decide each character's animation tier (default on):\n"
     "                   an observer per view of the layout, the side monitors weighted below the\n"
     "                   centre, sim::TierAssignment over the animated instances' positions, and\n"
     "                   the changes through the animation capability's own hooks. Off animates\n"
     "                   every instance at LOD0, which is what every build before this one did\n"},
    {"--anim-lod-scale", FlagTakes::value, land_anim_lod_scale, "2",
     "  --anim-lod-scale <x>  multiply the tier band boundaries (default 1): 2 puts everything one\n"
     "                   band nearer and animates the crowd finer, 0.5 coarser\n"},
    {"--views", FlagTakes::value, land_views, "surround3",
     "  --views <how>    single (default: one rectilinear view over the whole target); surround3:\n"
     "                   three views with per-monitor off-axis frusta, the target divided in three;\n"
     "                   panini: one view rendered rectilinear into an oversampled source and\n"
     "                   resampled with a Panini projection (experiment E9, plan 04, section 4.6)\n"},
    {"--side-yaw", FlagTakes::value, land_not_negative, "10",
     "  --side-yaw <d>   surround3: degrees the side monitors are turned inward (default 0, flat)\n"},
    {"--panini-d", FlagTakes::value, land_not_negative, "1",
     "  --panini-d <d>   panini: 0 is the ordinary rectilinear picture, 1 the classic Pannini\n"
     "                   (default 1); larger d compresses the periphery harder and needs a wider\n"
     "                   source, which the summary reports as the oversampling factor\n"},
    {"--peripheral-lod", FlagTakes::value, land_not_negative, "2",
     "  --peripheral-lod <m>  multiply the LOD pixel threshold outside the attention region by m:\n"
     "                   surround3's side monitors, which a surround player reads peripherally\n"},
    {"--reference", FlagTakes::value, land_count, "16",
     "  --reference <n>  render the reference path tracer at n samples per pixel instead of the\n"
     "                   real-time frame (plan 04, section 4.8): no window, no swapchain, one converged\n"
     "                   picture written by --capture and one JSON summary line. Needs a device\n"
     "                   with cluster acceleration structures and ray queries, and settings that\n"
     "                   build them (the default --shadows auto does)\n"},
    {"--bounces", FlagTakes::value, land_count, "1",
     "  --bounces <n>    --reference: scattering events after the primary hit (default 3). 1 is\n"
     "                   direct lighting plus one bounce, which is what the resolve approximates\n"},
    {"--finest", FlagTakes::nothing, land_finest, "",
     "  --finest         --reference: build the acceleration structures from the finest clusters\n"
     "                   (LOD threshold 0) rather than from the frame's own cut, so the picture is\n"
     "                   a reference for the source geometry and not for the geometry LOD chose\n"},
    {"--spp-batch", FlagTakes::value, land_count, "4",
     "  --spp-batch <n>  --reference: samples per dispatch (default 8); smaller keeps each\n"
     "                   submission short and reports progress more often\n"},
    {"--camera-path", FlagTakes::value, land_text, "path.json",
     "  --camera-path <f>  fly a camera path (engine.scene.CameraPath): keyframes of position,\n"
     "                   look-at or orientation and field of view. --frames resamples it; without\n"
     "                   it the path's own frame count is flown\n"},
    {"--overlay", FlagTakes::value, land_text, "overlay.json",
     "  --overlay <m>    a landmark overlay (engine.scene.Overlay): a local manifest from content\n"
     "                   hashes to files, which replace the scene's meshes that name those hashes\n"},
    {"--offscreen", FlagTakes::nothing, land_switch, "",
     "  --offscreen      render without a window, into the renderer's own target, at --width x\n"
     "                   --height whatever the display is (11520x2160 on any machine)\n"},
    {"--benchmark", FlagTakes::value, land_text, "out.jsonl",
     "  --benchmark <f>  offscreen: fly the path and write one engine.scene.FrameRecord per frame\n"
     "                   to <f> (JSON lines: GPU ms per pass, visible pairs, page uploads and\n"
     "                   evictions), then an engine.scene.FlythroughSummary with the median, p95\n"
     "                   and p99 per pass, which is also the summary line on stdout\n"},
    {"--repeat", FlagTakes::value, land_repeat, "3",
     "  --repeat <n>     --benchmark: fly the path n times (default 3); a frame's figure is the\n"
     "                   median of its repeats\n"},
    {"--warmup", FlagTakes::value, land_repeat, "10",
     "  --warmup <n>     --benchmark: frames at the path's first camera before each repeat\n"
     "                   (default 240), so the clocks are up and the history is the same\n"},
    {"--warmup-seconds", FlagTakes::value, land_not_negative, "0.5",
     "  --warmup-seconds <s>  --benchmark: and at least s seconds of them (default 2): a fast\n"
     "                   card needs time, not frames, to bring its clocks up\n"},
    {"--census", FlagTakes::nothing, land_switch, "",
     "  --census         --benchmark: fly the path again, untimed, reading each frame's visible\n"
     "                   list back: visible pairs by DAG level and by mesh, per frame\n"},
    {"--census-pixels", FlagTakes::nothing, land_census_pixels, "",
     "  --census-pixels  --census, and the pixels each mesh covers from an id capture per frame:\n"
     "                   the frame a landmark comes into view is the frame its count leaves zero\n"},
    {"--verify-occlusion", FlagTakes::nothing, land_switch, "",
     "  --verify-occlusion  fly the path twice more, with and without occlusion culling, and\n"
     "                   compare the (instance, cluster) under every pixel and every colour byte\n"},
    {"--marker-captures", FlagTakes::value, land_text, "captures",
     "  --marker-captures <d>  offscreen: write a PNG of every marker frame of the path into <d>\n"},
    {"--capture-channels", FlagTakes::value, land_capture_channels, "ids,normals",
     "  --capture-channels <list>  offscreen --capture and --marker-captures: also read back ids,\n"
     "                   depth and/or normals (e.g. ids,normals), written beside each PNG as\n"
     "                   <stem>.ids.bin + .ids.json, <stem>.depth.png and <stem>.normals.png;\n"
     "                   motion (with renderer.reconstruction.inputs) as <stem>.motion.bin + .png;\n"
     "                   depth_m (metres along the view's axis) and position_from_eye (the point\n"
     "                   less the eye) as raw f32, <stem>.<channel>.bin + .json;\n"
     "                   color and light (also in a window) are the picture as <stem>.png and as\n"
     "                   <stem>.exr + <stem>.codes.json, so --capture x.png --capture-channels light\n"
     "                   writes both of one frame\n"},
    {"--require-quiet", FlagTakes::nothing, land_switch, "",
     "  --require-quiet  --benchmark: measure nothing on a busy machine; exit 4 instead\n"},
    {"--wait-quiet", FlagTakes::value, land_repeat, "5",
     "  --wait-quiet <s> --benchmark: wait up to s seconds for a quiet machine, then run anyway\n"},
    {"--terrain-async", FlagTakes::nothing, land_switch, "",
     "  --terrain-async  offscreen: the ground's rebuilds run behind the frames, as a window's do,\n"
     "                   instead of inside the frame that asks for them (a replay that measures\n"
     "                   what a window's walker meets)\n"},
    {"--world", FlagTakes::nothing, land_switch, "",
     "  --world          stream the scene tile by tile round the camera (the world capability,\n"
     "                   docs/subsystems/world.md): its ruins entries are assembled a tile at a time\n"
     "                   as the ring activates them (blocks in the inner ring, sections beyond)\n"
     "                   and dropped when it lets them go. A scene file's \"world\" block does the\n"
     "                   same with its own rings; without either the scene is read whole. Rigid and\n"
     "                   rasterized: refuses --raster rt, --shadows rt and --deform\n"},
    {"--world-instances", FlagTakes::value, land_world_instances, "whole",
     "  --world-instances <how>  a streamed scene's own instances: tiles (default), each tile's\n"
     "                   trees in the distance form its ring allows (renderer.md, \"Authored\n"
     "                   instances per tile\"); whole, every one in the scene's prefix as before\n"},
    {"--far-forest", FlagTakes::value, land_far_forest, "off",
     "  --far-forest <on|off>  a streamed scene's own trees past what the ring's tail draws, as\n"
     "                   their coarsest forms merged per world tile (renderer.md, \"The far\n"
     "                   forest\"); on by default\n"},
    {"--world-log", FlagTakes::value, land_text, "world.jsonl",
     "  --world-log <f>  --world: one engine.world.TileFrame per update (tiles, events, the ring's\n"
     "                   microseconds, each consumer's share), then the run's summary\n"},
    {"--world-handover", FlagTakes::value, land_text, "handover.jsonl",
     "  --world-handover <f>  --world offscreen: fly the path again, untimed, and at every tile that\n"
     "                   changes representation draw the frame with its old and its new instances;\n"
     "                   one engine.world.TileHandover per change: what popped\n"},
    {"--interactive", FlagTakes::nothing, land_switch, "",
     "  --interactive    fly the camera: WASD, E/Space up, Q/Ctrl down, the mouse to look while the\n"
     "                   window holds the pointer (a click or the window gaining focus takes it; Esc\n"
     "                   gives it back, and Esc with it given back ends the session), Shift fast,\n"
     "                   Alt slow, M drops a marker; [ and ] the sun's day slower and faster, , and .\n"
     "                   the dunes' time-lapse (0, 60, 600, 3600, 8640, 86400 game s a real s, and\n"
     "                   604800 for the dunes), - and = a sky's exposure half a stop darker and\n"
     "                   brighter and 0 to hold it; a gamepad's sticks, triggers, stick clicks, Back (as\n"
     "                   Esc) and North do the same. The camera integrates at a fixed tick\n"
     "                   (view.fly.tick_hz, 240) and never from frame time, and a frame draws it\n"
     "                   between the last two ticks; the title shows the two rates, the pointer,\n"
     "                   the last frame's ms and the p99 over the last second. Starts at --start,\n"
     "                   else at --camera-path's first frame, else at the first frame of the scene\n"
     "                   file's own camera_path, else at the orbit camera. --benchmark writes the\n"
     "                   flythrough JSONL of the session (one record per frame, ticks included).\n"
     "                   F walks: the camera at eye height on a walker dropped onto the ground under\n"
     "                   it, WASD along the ground, Shift to sprint, Space (a pad's South) to jump,\n"
     "                   the look as in flight; F again flies from where it stands. The walker is a\n"
     "                   capsule on the scene's collision (the ground, the ruins' walls) where the\n"
     "                   build has physics, and follows the ground without it; the title says which\n"},
    {"--start", FlagTakes::two_values, land_start, "0,4,900 0,-5",
     "  --start <x,y,z> <yaw,pitch>  --interactive: start the camera here, metres and degrees (yaw\n"
     "                   about +y counter-clockwise from above, 0 looking along -z; pitch up)\n"},
    {"--walk", FlagTakes::nothing, land_switch, "",
     "  --walk           --interactive: start walking, on the ground under the start camera\n"},
    {"--record-input", FlagTakes::value, land_text, "session.jsonl",
     "  --record-input <f>  --interactive: write the session's input log, with a header naming\n"
     "                   the scene, the start camera, the tick rate, the map and this build\n"},
    {"--replay-input", FlagTakes::value, land_session_file, "session.jsonl",
     "  --replay-input <f>  fly a recorded session instead of the window's input: the same camera\n"
     "                   to the last bit, until the log ends (or --frames). In the window at its\n"
     "                   recorded pace, or offscreen (--offscreen, --benchmark, --marker-captures)\n"
     "                   at one frame per four ticks; --marker-captures draws every marker. Names\n"
     "                   its own scene unless --scene or --mesh is given; refuses a log recorded\n"
     "                   against another action map or another camera integration version\n"},
    {"--game", FlagTakes::value, land_session_file, "game.dll",
     "  --game <module>  run a hot-reloadable game module (engine_game_module) from the session:\n"
     "                   implies --interactive; ticked every tick after the walker, rebuilt and\n"
     "                   swapped in while it runs, its HUD drawn, its result or error in the\n"
     "                   summary's interactive.game. A replay of a --game recording plays it again\n"},
    {"--player", FlagTakes::value, land_text, "rig.glb",
     "  --player <rig.glb>  stand a skinned character at the walker's feet as the actor `player`,\n"
     "                   scaled to view.walk.height x view.player.scale, its walk clip played\n"
     "                   while it walks, the first-person camera at its face\n"
     "                   (view.player.eye; V is third person); its numbers in the summary's\n"
     "                   interactive.player. Needs a session over a scene\n"},
    {"--game-state", FlagTakes::value, land_text, "state.json",
     "  --game-state <f> --game: restore the module's state from <f> at start when it exists, and\n"
     "                   save it there at exit, so a run can be left and resumed\n"},
    {"--audio", FlagTakes::value, land_text, "off",
     "  --audio auto|off|null|<device>  --game: how its sound is heard: the default device in a\n"
     "                   window whatever it records (auto, the default; off offscreen), mute, the\n"
     "                   null backend, or a device by name. The module hears the same in each\n"},
    {"--audio-out", FlagTakes::value, land_text, "out.wav",
     "  --audio-out <f.wav>  --audio null: keep the render as a 32-bit float WAV\n"},
    {"--on-end", FlagTakes::value, land_on_end, "quit",
     "  --on-end panel|quit  --game, in a live window: when the module ends the run, stay on a\n"
     "                   result panel (Enter or Esc quit, R starts a new run; the default for\n"
     "                   somebody at the window) or end the session as a replay does (the\n"
     "                   default for an injected session)\n"},
    {"--report", FlagTakes::value, land_report, "report.json",
     "  --report <f>     at exit, whether the run succeeded or not, write one JSON file a tester\n"
     "                   sends back: the summary line, the machine (adapter, driver, tier, OS,\n"
     "                   CPU baseline), frame times (median, p95, p99, worst), the walk, a\n"
     "                   --game module's result or error, and why the run ended\n"},
    {"--startup-trace", FlagTakes::value, land_text, "trace.json",
     "  --startup-trace <f>  record the startup from the process's launch: stages with wall,\n"
     "                   CPU, bytes read and waits on every thread, the process sampled every\n"
     "                   20 ms, and the milestones up to nearby_stable; written to <f> as Chrome\n"
     "                   trace JSON (chrome://tracing, Perfetto) and summarized as the summary's\n"
     "                   \"startup\" block\n"},
    {"--memory-report", FlagTakes::nothing, land_switch, "",
     "  --memory-report  where the process's commit is, at the first frame and at exit: the address\n"
     "                   space by kind, committed against resident, the owners the engine can name\n"
     "                   and the live blocks of 16 MiB or more by call stack; the summary's\n"
     "                   \"memory\" block and one log line each (apps.md, \"--memory-report\"); also once\n"
     "                   the scene is uploaded, before its host copy goes\n"},
    {"--memory-report-floor-mib", FlagTakes::value, land_memory_report_floor, "16",
     "  --memory-report-floor-mib <n>  the report, its block logs down to n MiB (1 or more)\n"},
    {"--no-loading-overlay", FlagTakes::nothing, land_switch, "",
     "  --no-loading-overlay  a window's load shows cleared frames, not its stage and bar (a\n"
     "                   --game module with game_loading draws its own either way)\n"},
    {"--load-on-main", FlagTakes::nothing, land_switch, "",
     "  --load-on-main   the window's load as it was before W79: every stage on the main thread,\n"
     "                   no messages pumped until the first frame (to measure the difference)\n"},
    {"--test-slow-load", FlagTakes::value, land_test_slow_load, "10",
     "  --test-slow-load <ms>  a test hook: the window's load sleeps <ms> on its load thread\n"
     "                   inside a stage of its own\n", "", true},
    {"--windowed", FlagTakes::nothing, land_switch, "",
     "  --windowed       --replay-input: fly the replay in the window at its recorded pace even\n"
     "                   with --benchmark, which then writes a record per presented frame like a\n"
     "                   live session's: the fair before and after of a presentation change;\n"
     "                   --camera-path: fly the path in the window at its own speed in real time\n"
     "                   (a slow frame skips path frames rather than slowing the camera), with\n"
     "                   --benchmark's records per presented frame\n"},
    {"--present", FlagTakes::value, land_present, "mailbox",
     "  --present <m>    the window's present mode: fifo (the default, with vsync), fifo-relaxed,\n"
     "                   mailbox, immediate or fifo-latest-ready, FIFO where the surface lacks it;\n"
     "                   --no-vsync is mailbox, else immediate\n"},
    {"--present-max-hz", FlagTakes::value, land_present_max_hz, "60",
     "  --present-max-hz <n>  the most presents a second a window makes when its display does\n"
     "                   not pace it (default view.present.max_hz, 120); 0 removes the ceiling,\n"
     "                   and a small window without one stops the whole desktop repainting\n"},
    {"--present-bits", FlagTakes::value, land_present_bits, "10",
     "  --present-bits <b>  a window's bits a colour channel: auto (the default) takes A2B10G10R10\n"
     "                   in the sRGB colour space where the surface offers it, else 8; 10 asks for\n"
     "                   it and says so when it is not offered; 8 takes 8. The renderer draws into\n"
     "                   the swapchain's own format, so the picture is quantized once, dithered at\n"
     "                   that depth; the summary's \"output\" block says what it got. A --capture of\n"
     "                   a 10-bit window is reduced to the 8-bit PNG through the same dither.\n"
     "                   Offscreen runs draw into 8 bits, as their PNGs are\n"},
    {"--present-format", FlagTakes::value, land_present_format, "hdr10",
     "  --present-format <f>  auto, sdr8 or sdr10 (--present-bits auto, 8, 10), or HDR for E39:\n"
     "                   hdr10 (A2B10G10R10 in HDR10_ST2084, the PQ encode) or scrgb\n"
     "                   (R16G16B16A16Sfloat in EXTENDED_SRGB_LINEAR, linear, 1.0 = 80 nits); a\n"
     "                   surface that offers neither is refused, naming what it offers. Offscreen,\n"
     "                   hdr10 and scrgb draw into that format; linear (offscreen only) draws the\n"
     "                   exposed radiance before any curve into R16G16B16A16Sfloat. All three are\n"
     "                   captured as an .exr\n"},
    {"--peak-nits", FlagTakes::value, land_nits, "1000",
     "  --peak-nits <n>  an HDR picture's peak (default: what the display reports, else 1000)\n"},
    {"--paper-white-nits", FlagTakes::value, land_nits, "200",
     "  --paper-white-nits <n>  where an HDR picture shows a diffuse white (default: Windows' SDR\n"
     "                   white level for the display, else 200)\n"},
    {"--swapchain-images", FlagTakes::value, land_swapchain, "3",
     "  --swapchain-images <n>  images to ask the window's swapchain for, 2..8 (default 3)\n"},
    {"--frames-in-flight", FlagTakes::value, land_swapchain, "2",
     "  --frames-in-flight <n>  frames the window's loop records ahead of the GPU, 1..3 (default 2)\n"},
    {"--borderless", FlagTakes::nothing, land_switch, "",
     "  --borderless     a window with no title bar or border at the primary display's top-left\n"
     "                   corner: --width and --height of the display cover it exactly (not an\n"
     "                   exclusive fullscreen; the display mode never changes)\n"},
    {"--fullscreen", FlagTakes::nothing, land_switch, "",
     "  --fullscreen     start the window fullscreen on its display, without a mode change;\n"
     "                   Alt+Enter switches a window between fullscreen and windowed either way\n"
     "                   (the chord is the window's: the game never sees its Enter)\n"},
    {"--pace", FlagTakes::value, land_pace, "display",
     "  --pace <m>       when a window's frame samples its input: display (when the frame before\n"
     "                   it has reached the display, one refresh later, at most one frame queued),\n"
     "                   off (as soon as a frame slot and an image are free: the swapchain's own\n"
     "                   waits set the cadence), or auto (the default: display on a FIFO-family\n"
     "                   present mode, off on mailbox and immediate); docs/subsystems/apps.md\n"},
    {"--no-present-timing", FlagTakes::nothing, land_switch, "",
     "  --no-present-timing  a window's --benchmark asks the driver for no display times, so its\n"
     "                   records carry no shown_ms or latency_ms (on NVIDIA's driver a chain that\n"
     "                   asks paces FIFO differently; this measures the one that does not)\n"},
    {"--listen", FlagTakes::value, land_listen, "127.0.0.1:0",
     "  --listen <127.0.0.1:port>  serve camera.get, camera.set and camera.teleport over the\n"
     "                   protocol's loopback WebSocket (port 0: a free one), the address and a\n"
     "                   token printed first on stdout; loopback only. Refused beside\n"
     "                   --record-input, --replay-input, --reference and --verify-occlusion.\n"
     "                   Offscreen with no camera path, the run waits for its first camera.set\n"},
    {"--roles", FlagTakes::value, land_text, "roles.json",
     "  --roles <f>      --listen: the roles file a write's role is checked against\n"},
    {"--inject-input", FlagTakes::value, land_text, "input.jsonl",
     "  --inject-input <f>  --interactive: push a log's keys and mouse motion into the window's own\n"
     "                   event queue at their ticks, as if typed, for a test or a smoke run with\n"
     "                   nobody at the keyboard; the real pointer is never taken\n"},
    {"--input-map", FlagTakes::value, land_text, "map.json",
     "  --input-map <f>  the action map to fly with (default: engine-view's own, the same as\n"
     "                   content/input-maps/engine-view.json)\n"},
    {"--dump-action-map", FlagTakes::value, land_text, "map-out.json",
     "  --dump-action-map <f>  write the action map a session would fly with (--input-map's, or\n"
     "                   engine-view's own) and its hash to <f>, and exit: the file a game pins\n"},
    {"--tunables", FlagTakes::value, land_text, "tunables.json",
     "  --tunables <f>   load tunable values from a JSON object file (view.fly.* among them)\n"},
    {"--tunable", FlagTakes::value, land_tunable, "view.fly.speed=20",
     "  --tunable <s>    set tunables: \"view.fly.speed=20,view.fly.look=0.003\"; repeatable, the\n"
     "                   flags combine in order and a later value for a name wins\n"},
    {"--log", FlagTakes::value, land_text, "info,gfx=debug",
     "  --log <spec>     log levels, e.g. \"info,gfx=debug\" (stderr shows warnings and up)\n"},
    {"--shaders", FlagTakes::value, land_text, "manifest.json",
     "  --shaders <m>    shader manifest (default: <exe dir>/../shaders/manifest.json when present);\n"
     "                   shaders recompile and reload when their .slang sources change\n"},
};
// clang-format on

}  // namespace

std::span<const Flag> flag_table() noexcept { return k_flags; }

const Flag* find_flag(std::string_view name) noexcept {
  for (const Flag& flag : k_flags) {
    if (flag.name == name || (!flag.alias.empty() && flag.alias == name)) return &flag;
  }
  return nullptr;
}

u32 values_taken(FlagTakes takes) noexcept {
  switch (takes) {
    case FlagTakes::nothing: return 0;
    case FlagTakes::value:
    case FlagTakes::optional_value: return 1;
    case FlagTakes::two_values: return 2;
    case FlagTakes::three_values: return 3;
  }
  return 0;
}

FlagResult parse_flags(int argc, const char* const* argv, Options& options, std::FILE* err) {
  for (int i = 1; i < argc; ++i) {
    const std::string_view a = argv[i];
    const Flag* flag = find_flag(a);
    if (flag == nullptr) {
      std::fprintf(err, "engine-view: unknown argument %.*s\n", width_of(a), a.data());
      print_usage(err);
      return FlagResult::usage;
    }
    const char* values[3] = {};
    FlagArgs in{a, values, 0, err};
    if (flag->takes == FlagTakes::optional_value) {
      // The next argument is the clip unless it is a flag: one that starts with `--`, or a row's
      // alias (T265: `--animate -h` took `-h` as the clip's name).
      const std::string_view next = i + 1 < argc ? std::string_view(argv[i + 1]) : "--";
      if (next.substr(0, 2) != "--" && find_flag(next) == nullptr) values[in.count++] = argv[++i];
    } else {
      for (const u32 wanted = values_taken(flag->takes); in.count < wanted; ++in.count) {
        if (i + 1 >= argc) {
          std::fprintf(err, "engine-view: %.*s needs a value\n", width_of(a), a.data());
          if (flag->land_when_missing) (void)flag->land(options, in);
          return FlagResult::usage;
        }
        values[in.count] = argv[++i];
      }
    }
    const FlagResult result = flag->land(options, in);
    if (result != FlagResult::run) return result;
  }
  return FlagResult::run;
}

void write_usage(UsagePut put, void* context) {
  put(k_usage_synopsis, context);
  for (const Flag& flag : k_flags) {
    if (!flag.help.empty()) put(flag.help, context);
  }
  put(k_usage_footer, context);
}

void print_usage(std::FILE* out) {
  write_usage(
      [](std::string_view text, void* context) {
        std::fwrite(text.data(), 1, text.size(), static_cast<std::FILE*>(context));
      },
      out);
}

std::string_view usage_synopsis() noexcept { return k_usage_synopsis; }
std::string_view usage_footer() noexcept { return k_usage_footer; }

}  // namespace engine::view
