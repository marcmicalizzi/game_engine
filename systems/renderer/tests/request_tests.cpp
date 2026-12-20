// One request, two hosts (docs/subsystems/renderer.md, "One request, two hosts"; request.h).
//
// The point of this file is the first case: every field of `renderer::RenderSettings` and of
// `renderer::FrameDesc` is named here, with the protocol field that reaches it or the reason none
// does, and the structured bindings below stop compiling the day either struct grows a field. So
// a setting that lands with an engine-view flag and nothing else fails the build here, and whoever
// adds it reads why: the sky's hour, the exposure, the ground's time and the ground's layout all
// landed in one host only before this test existed. Then every field of the wire's
// `engine.protocol.RenderSettings` (by the schema's own reflection) is set to something that is
// not its default and read through `read_protocol_settings`, and the renderer field it names has
// to change — a field decoded into a struct nobody reads fails here too. No device.
#include <core/json/json.h>
#include <core/schema/json_reflect.h>
#include <core/schema/type_info.h>
#include <systems/renderer/request.h>
#include <systems/renderer/scene.h>

#include <doctest/doctest.h>

#include <cmath>
#include <cstring>
#include <iterator>
#include <schemas/protocol.h>
#include <string>
#include <string_view>

using namespace engine;

namespace {

using renderer::RenderRequest;

// Where one renderer field comes from on the wire: the `engine.protocol.RenderSettings` field that
// reaches it, or null and the reason none does. `differs` compares the field in two requests.
struct Row {
  const char* field;
  const char* wire;
  const char* reason;
  bool (*differs)(const RenderRequest& a, const RenderRequest& b);
};

#define ENGINE_ROW(name, wire, reason)                                        \
  Row {                                                                       \
    #name, wire, reason, [](const RenderRequest& a, const RenderRequest& b) { \
      return !(a.settings.name == b.settings.name);                           \
    }                                                                         \
  }

// Every field of `RenderSettings`, in declaration order.
const Row k_settings_rows[] = {
    ENGINE_ROW(raster, "raster", ""),
    ENGINE_ROW(shadows, "shadows", ""),
    ENGINE_ROW(view_mode, "view", ""),
    ENGINE_ROW(lod_px, "lod_px", ""),
    ENGINE_ROW(
        foliage_px, nullptr,
        "the tunable renderer.lod.foliage_px a host sets (engine-view --foliage-lod); a call's "
        "foliage follows its lod_px in proportion, as a frame's override does (R91)"),
    ENGINE_ROW(
        lod_fade, nullptr,
        "the tunable renderer.lod.fade a host sets (engine-view --lod-fade); a capture of the "
        "band is the renderer tests' (impostor_view_tests.cpp)"),
    ENGINE_ROW(sw_px, "sw_px", ""),
    ENGINE_ROW(cull, "cull", ""),
    ENGINE_ROW(occlusion, "occlusion", ""),
    ENGINE_ROW(cone, "cone", ""),
    ENGINE_ROW(shadow_casters, "shadow_casters", ""),
    ENGINE_ROW(off_frustum_casters, nullptr,
               "the switch for the off-frustum casters' 'the picture is unchanged' test and their "
               "measurement; no flag (shadow_casters turns both kinds off)"),
    ENGINE_ROW(shadow_cascades, "shadow_cascades", ""),
    ENGINE_ROW(shadow_map, "shadow_map", ""),
    ENGINE_ROW(shadow_distance, "shadow_distance", ""),
    ENGINE_ROW(shadow_frustum, nullptr,
               "the switch for the maps' 'culling never changes the picture' test; no flag"),
    ENGINE_ROW(shadow_lod_scale, nullptr,
               "a measurement's knob for the maps' own LOD question; no flag"),
    ENGINE_ROW(shadow_texel_lod, nullptr,
               "camera-cut maps for a test (R103); hosts: renderer.shadow.texel_lod"),
    ENGINE_ROW(shadow_normal_offset, nullptr,
               "the maps' lookup offset, a tests' knob; no flag (k_shadow_normal_offset_texels)"),
    ENGINE_ROW(shadow_ray_distance_m, "shadow_ray_distance_m", ""),
    ENGINE_ROW(shadow_ray_band_m, "shadow_ray_band_m", ""),
    ENGINE_ROW(lights, "lights", ""),
    ENGINE_ROW(orbit_lights, "orbit_lights", ""),
    ENGINE_ROW(scene_lights, "scene_lights", ""),
    ENGINE_ROW(sun_azimuth_deg, "sun_azimuth_deg", ""),
    ENGINE_ROW(sun_elevation_deg, "sun_elevation_deg", ""),
    ENGINE_ROW(exposure_ev, "exposure_ev", ""),
    ENGINE_ROW(exposure_ev100, "exposure_ev100", ""),
    ENGINE_ROW(dither, "dither", ""),
    ENGINE_ROW(peak_nits, nullptr,
               "an HDR encode's display (E39): a call renders into the 8-bit SDR target, which "
               "reads none of it"),
    ENGINE_ROW(paper_white_nits, nullptr, "an HDR encode's display, as peak_nits"),
    ENGINE_ROW(display_peak_nits, nullptr,
               "what the display a presenting host's window is on reports; a call has no window"),
    ENGINE_ROW(display_paper_white_nits, nullptr, "as display_peak_nits"),
    ENGINE_ROW(display_min_nits, nullptr, "as display_peak_nits"),
    ENGINE_ROW(deform, "deform", ""),
    ENGINE_ROW(deform_kind, "deform", ""),
    ENGINE_ROW(deform_amplitude, "deform_amplitude", ""),
    ENGINE_ROW(
        flora_motion, nullptr,
        "on by default for a scene with generated trees; the renderer.flora.motion tunable "
        "is a host's switch, and a call draws them swaying (renderer.md, \"The flora stage\")"),
    ENGINE_ROW(deform_pool_kib, "deform_pool_mib", ""),
    // Resolved against the scene's channels (`settings_for`); the wire carries the request.
    Row{"morph_static_weights", "morph", "",
        [](const RenderRequest& a, const RenderRequest& b) { return !(a.morph == b.morph); }},
    ENGINE_ROW(static_shape_kib, "static_shape_kib", ""),
    ENGINE_ROW(rt_templates, "rt_templates", ""),
    ENGINE_ROW(rt_budget_mib, "rt_budget_mib", ""),
    ENGINE_ROW(rt_caster_horizon, nullptr,
               "the caster horizon's switch, off by default and measured against; the "
               "renderer.rt.caster_horizon tunable reaches it"),
    ENGINE_ROW(rt_static_forms, nullptr,
               "the per-frame build of rigid forms, to measure against and to test that the static "
               "structures trace the same bytes; the renderer.rt.static_forms tunable reaches it"),
    ENGINE_ROW(share_textures, "share_textures", ""),
    ENGINE_ROW(far_forest, nullptr,
               "read at the load (authored_rules), not per call: engine-view's --far-forest; "
               "engine-host's render.load takes the default, on (renderer.md, \"The far forest\")"),
    ENGINE_ROW(water_quality, "water_quality", ""),
    ENGINE_ROW(time_rate, "time_rate", ""),
    ENGINE_ROW(time_rate_live, nullptr,
               "a window's: the levels exist so the , and . keys can set the rate going; a call "
               "has no keys, and its rate is time_rate"),
    ENGINE_ROW(terrain_rings, "terrain_rings", ""),
    ENGINE_ROW(terrain_tiles, "terrain_tiles", ""),
    ENGINE_ROW(terrain_far_levels, "terrain_far_levels", ""),
    ENGINE_ROW(terrain_far_error_px, "terrain_far_error_px", ""),
    ENGINE_ROW(terrain_far_error_per_m, "terrain_far_error_per_m", ""),
    ENGINE_ROW(terrain_far_ratio, "terrain_far_ratio", ""),
    ENGINE_ROW(stream, "stream", ""),
    ENGINE_ROW(page_budget_bytes, "page_budget_mib", ""),
    ENGINE_ROW(upload_budget_bytes, "upload_budget_kib", ""),
    ENGINE_ROW(views, "views", ""),
    ENGINE_ROW(side_yaw, "side_yaw_deg", ""),
    ENGINE_ROW(panini_d, "panini_d", ""),
    ENGINE_ROW(peripheral_lod, "peripheral_lod", ""),
};
#undef ENGINE_ROW

// The wire's fields that reach the request beside its settings.
const Row k_request_rows[] = {
    Row{"page_budget_pct", "page_budget_pct", "",
        [](const RenderRequest& a, const RenderRequest& b) {
          return a.page_budget_pct != b.page_budget_pct;
        }},
};

// A value that is not the default, for every field of the wire's `RenderSettings`. A field the
// schema grows without one here fails the reverse check below.
struct WireValue {
  const char* field;
  const char* json;  // the object the field is set by, with a companion where one is required
};
const WireValue k_wire_values[] = {
    {"raster", R"({"raster":"rt"})"},
    {"shadows", R"({"shadows":"csm"})"},
    {"view", R"({"view":"normals"})"},
    {"lod_px", R"({"lod_px":2})"},
    {"sw_px", R"({"sw_px":16})"},
    {"cull", R"({"cull":false})"},
    {"occlusion", R"({"occlusion":false})"},
    {"cone", R"({"cone":false})"},
    {"lights", R"({"lights":false})"},
    {"orbit_lights", R"({"orbit_lights":true})"},
    {"scene_lights", R"({"scene_lights":false})"},
    {"sun_azimuth_deg", R"({"sun_azimuth_deg":10,"sun_elevation_deg":20})"},
    {"sun_elevation_deg", R"({"sun_azimuth_deg":10,"sun_elevation_deg":20})"},
    {"deform", R"({"deform":"wave"})"},
    {"deform_amplitude", R"({"deform_amplitude":0.5})"},
    {"rt_templates", R"({"rt_templates":true})"},
    {"views", R"({"views":"surround3"})"},
    {"side_yaw_deg", R"({"side_yaw_deg":10})"},
    {"panini_d", R"({"panini_d":0.5})"},
    {"peripheral_lod", R"({"peripheral_lod":2})"},
    {"stream", R"({"stream":true})"},
    {"page_budget_mib", R"({"page_budget_mib":64})"},
    {"upload_budget_kib", R"({"upload_budget_kib":512})"},
    {"shadow_casters", R"({"shadow_casters":false})"},
    {"rt_budget_mib", R"({"rt_budget_mib":256})"},
    {"shadow_cascades", R"({"shadow_cascades":2})"},
    {"shadow_map", R"({"shadow_map":1024})"},
    {"shadow_distance", R"({"shadow_distance":100})"},
    {"shadow_ray_distance_m", R"({"shadow_ray_distance_m":40})"},
    {"shadow_ray_band_m", R"({"shadow_ray_band_m":5})"},
    {"share_textures", R"({"share_textures":false})"},
    {"water_quality", R"({"water_quality":"low"})"},
    {"time_rate", R"({"time_rate":86400})"},
    {"exposure_ev", R"({"exposure_ev":1.5})"},
    {"exposure_ev100", R"({"exposure_ev100":12})"},
    {"dither", R"({"dither":false})"},
    {"terrain_rings", R"({"terrain_rings":true})"},
    {"terrain_tiles", R"({"terrain_tiles":true})"},
    {"terrain_far_levels", R"({"terrain_far_levels":2})"},
    {"terrain_far_error_px", R"({"terrain_far_error_px":2})"},
    {"terrain_far_error_per_m", R"({"terrain_far_error_per_m":0.71})"},
    {"terrain_far_ratio", R"({"terrain_far_ratio":2})"},
    {"deform_pool_mib", R"({"deform_pool_mib":16})"},
    {"static_shape_kib", R"({"static_shape_kib":1024})"},
    {"morph", R"({"morph":["0=0.5"]})"},
    {"page_budget_pct", R"({"page_budget_pct":25})"},
};

bool read_wire(std::string_view text, protocol::RenderSettings& out) {
  JsonValue json;
  if (!parse_json(text, json).ok) return false;
  schema::ReadContext ctx;
  return schema::from_json(out, json, ctx) && ctx.ok();
}

// Every field of `FrameDesc`, in declaration order: where a call says it, or why it does not.
struct FrameRow {
  const char* field;
  const char* source;
};
const FrameRow k_frame_rows[] = {
    {"camera", "camera, orbit, or a camera_path's frame"},
    {"frame_index", "frame (capture, evaluate), the frame's number (benchmark)"},
    {"world_time_s", "clock.world_rate and the frame's number, through renderer::frame_clock"},
    {"sky_time_s",
     "clock.time_of_day and clock.sun_rate or clock.day_length_s, through renderer::frame_clock"},
    {"exposure",
     "a window's - = and 0 keys; a call asks through settings.exposure_ev and "
     "settings.exposure_ev100, which the frame's request adds to"},
    {"view_mode", "the renderer's own override (the normals channel); a call's is settings.view"},
    {"lod_px",
     "the reference renderer's own override (its finest cut); a call's is settings.lod_px"},
    {"lod_fade", "the reference renderer's own (its rays have no fade table)"},
    {"rt_complete", "the reference renderer's own"},
    {"color", "a presenting host's swapchain image; render.* draws into the renderer's own target"},
    {"color_view", "a presenting host's swapchain view (F34); the renderer keeps its own target's"},
    {"final_layout", "a presenting host's"},
    {"wait", "a presenting host's"},
    {"signal", "a presenting host's"},
    {"joints", "the animation capability's (engine-view --animate); render.* draws the bind pose"},
    {"instance_joints", "the animation capability's, beside joints"},
    {"morph_weights",
     "the pose stage's (engine-view --morph-animate, the animation capability's); "
     "a call's static weights are settings.morph"},
    {"overlay",
     "a host's own tools UI (engine-editor's Dear ImGui panels, ADR-0054); render.* captures "
     "the scene, not a host's chrome"},
    {"flora",
     "a walking host's capsule and a host's own wind (renderer.md, \"The flora stage\"); a call's "
     "trees sway in the scene ground's wind at its frame index, and no call walks"},
    {"dt_s",
     "a host's own step, for the frame passes (frame_pass.h); render.* registers none, so "
     "no call draws a medium (systems/volumetrics; engine-host's render.* is a later stage)"},
    {"wind",
     "a host's live wind (engine-view's wind keys, a game's wind_set; gfx.md, \"The live wind\"); "
     "a call draws the scene's wind or the hand tunables'"},
    {"history_reset",
     "a host's own, on a camera cut, a teleport or a load (renderer.md, \"Sampling over time: the "
     "inputs\"); read only under renderer.reconstruction.inputs, which no call sets, and a call's "
     "frames are each their own picture"},
    {"eye_water",
     "a host's own answer at the eye from its water query (water_eye.h; water.md, \"An eye under "
     "the water\"); a call's eye is taken for dry, and draws what it drew"},
};

}  // namespace

TEST_CASE("request: every RenderSettings and FrameDesc field says how a request reaches it") {
  // **Adding a field to `RenderSettings` stops this line compiling.** Name it in
  // `k_settings_rows` with the `engine.protocol.RenderSettings` field that reaches it — add that
  // field to schemas/protocol.schema and read it in `read_protocol_settings` — or with the reason a
  // call has no business asking for it; then put the binding's count up by one.
  renderer::RenderSettings settings;
  [[maybe_unused]] auto& [s00, s01, s02, s03, s04, s05, s06, s07, s08, s09, s10, s11, s12, s13, s14,
                          s15, s16, s17, s18, s19, s20, s21, s22, s23, s24, s25, s26, s27, s28, s29,
                          s30, s31, s32, s33, s34, s35, s36, s37, s38, s39, s40, s41, s42, s43, s44,
                          s45, s46, s47, s48, s49, s50, s51, s52, s53, s54, s55, s56, s57, s58, s59,
                          s60, s61, s62] = settings;
  static_assert(std::size(k_settings_rows) == 63, "one row per RenderSettings field");
  // The same for `FrameDesc`: a new per-frame input is a call's parameter or a host's own, and
  // the row says which.
  renderer::FrameDesc frame;
  [[maybe_unused]] auto& [f00, f01, f02, f03, f04, f05, f06, f07, f08, f09, f10, f11, f12, f13, f14,
                          f15, f16, f17, f18, f19, f20, f21, f22] = frame;
  static_assert(std::size(k_frame_rows) == 23, "one row per FrameDesc field");
  for (const FrameRow& row : k_frame_rows) {
    CHECK_MESSAGE(std::strlen(row.source) > 0, row.field);
  }

  const schema::TypeInfo& wire = schema::type_of<protocol::RenderSettings>();
  for (const Row& row : k_settings_rows) {
    INFO("renderer field " << row.field);
    if (row.wire == nullptr) {
      CHECK(std::strlen(row.reason) > 0);
    } else {
      CHECK(wire.find_field(row.wire) != nullptr);
    }
  }

  // Every wire field, set to something that is not its default, changes what it names.
  const RenderRequest base = [] {
    RenderRequest r;
    std::string error;
    REQUIRE(renderer::read_protocol_settings(protocol::RenderSettings{}, r, error));
    return r;
  }();
  for (const schema::FieldInfo& field : wire.fields) {
    INFO("wire field " << field.name);
    const WireValue* value = nullptr;
    for (const WireValue& v : k_wire_values)
      if (std::string_view(v.field) == field.name) value = &v;
    REQUIRE_MESSAGE(value != nullptr, "give the new wire field a value in k_wire_values");
    protocol::RenderSettings in;
    REQUIRE(read_wire(value->json, in));
    RenderRequest read;
    std::string error;
    REQUIRE_MESSAGE(renderer::read_protocol_settings(in, read, error), error);
    bool named = false;
    bool reached = false;
    for (const Row& row : k_settings_rows) {
      if (row.wire == nullptr || std::string_view(row.wire) != field.name) continue;
      named = true;
      reached = reached || row.differs(read, base);
    }
    for (const Row& row : k_request_rows) {
      if (std::string_view(row.wire) != field.name) continue;
      named = true;
      reached = reached || row.differs(read, base);
    }
    CHECK_MESSAGE(named, "no renderer field names this wire field");
    CHECK_MESSAGE(reached, "the field is read into nothing");
  }
}

TEST_CASE("request: a wire request that names nothing is the renderer's defaults, exactly") {
  // What keeps a call that names none of the new fields drawing the bytes it drew: the defaults
  // of the wire's settings are `RenderSettings{}` field for field, and the clock is still.
  RenderRequest request;
  std::string error;
  REQUIRE(renderer::read_protocol_settings(protocol::RenderSettings{}, request, error));
  CHECK(request.settings == renderer::RenderSettings{});
  CHECK(request.page_budget_pct == 0);
  CHECK(request.morph.empty());
  REQUIRE(renderer::read_protocol_clock(protocol::RenderClock{}, request.clock, error));
  CHECK(!request.clock.time_of_day_h.has_value());
  CHECK(!request.clock.sun_rate.has_value());
  CHECK(!request.clock.day_length_s.has_value());
  CHECK(!request.clock.world_rate.has_value());
  // And an empty JSON object reads as the defaults: what an agent's `{}` is.
  protocol::RenderSettings empty;
  REQUIRE(read_wire("{}", empty));
  RenderRequest from_empty;
  REQUIRE(renderer::read_protocol_settings(empty, from_empty, error));
  CHECK(from_empty.settings == renderer::RenderSettings{});
}

TEST_CASE("request: the wire's refusals") {
  const auto refused = [](std::string_view json) {
    protocol::RenderSettings in;
    REQUIRE(read_wire(json, in));
    RenderRequest out;
    std::string error;
    const bool ok = renderer::read_protocol_settings(in, out, error);
    CHECK(!error.empty() == !ok);
    return !ok;
  };
  CHECK(refused(R"({"raster":"fast"})"));
  CHECK(refused(R"({"exposure_ev":31})"));
  CHECK(refused(R"({"exposure_ev100":-31})"));
  CHECK(refused(R"({"page_budget_pct":101})"));
  CHECK(refused(R"({"deform_pool_mib":70000})"));
  CHECK(refused(R"({"morph":["smile"]})"));
  CHECK(refused(R"({"sun_azimuth_deg":10})"));
  CHECK(refused(R"({"terrain_far_levels":9})"));
  CHECK(!refused(R"({"terrain_far_levels":0})"));
  // The same range as engine-view's `--terrain-far-ratio` (T78): 0, no override, to 128.
  CHECK(!refused(R"({"terrain_far_ratio":0})"));
  CHECK(!refused(R"({"terrain_far_ratio":128})"));
  CHECK(refused(R"({"terrain_far_ratio":129})"));
  CHECK(!refused(R"({"exposure_ev":-2.5,"exposure_ev100":-3})"));

  const auto clock_refused = [](std::optional<f64> hour, std::optional<f64> rate) {
    protocol::RenderClock in;
    in.time_of_day = hour;
    in.sun_rate = rate;
    renderer::ClockRequest out;
    std::string error;
    return !renderer::read_protocol_clock(in, out, error);
  };
  CHECK(clock_refused(24.0, std::nullopt));
  CHECK(clock_refused(-0.5, std::nullopt));
  CHECK(clock_refused(std::nullopt, -1.0));
  CHECK(clock_refused(std::nullopt, 2.0e7));
  CHECK(!clock_refused(23.99, 86400.0));
  // The day's length and the world's rate (R88).
  const auto rates_refused = [](std::optional<f64> day, std::optional<f64> world) {
    protocol::RenderClock in;
    in.day_length_s = day;
    in.world_rate = world;
    renderer::ClockRequest out;
    std::string error;
    return !renderer::read_protocol_clock(in, out, error);
  };
  CHECK(rates_refused(-1.0, std::nullopt));
  CHECK(rates_refused(1.0e-3, std::nullopt));  // a rate past the ceiling
  CHECK(rates_refused(std::nullopt, -0.5));
  CHECK(rates_refused(std::nullopt, 2.0e7));
  CHECK(!rates_refused(3600.0, 0.0));
  CHECK(!rates_refused(0.0, 0.125));
}

TEST_CASE("request: --time-of-day over a sky by place and civil time is its clock's hour") {
  // W185 (sky.md, "The sky by place and civil time"): the sky's clock starts at the scene's own
  // time of day, so 18:00 asked over a 15:00 scene is three hours on, and 09:00 six hours back.
  renderer::SceneData scene;
  scene.sky.emplace();
  scene.sky->longitude_deg = -79.38;
  scene.sky->date = scene::SkyDate{};
  scene.sky->time_of_day_h = 15.0;
  scene.sky->utc_offset_h = -4.0;
  renderer::ClockRequest clock;
  clock.time_of_day_h = 18.0;
  CHECK(renderer::frame_clock(clock, scene).sky_start_s == 3.0 * 3600.0);
  clock.time_of_day_h = 9.0;
  CHECK(renderer::frame_clock(clock, scene).sky_start_s == -6.0 * 3600.0);
  // No hour asked: the scene's own moment.
  CHECK(renderer::frame_clock(renderer::ClockRequest{}, scene).sky_start_s == 0.0);
  // A game's day (`GameTick::day_fraction`) is that clock's: 0.625 at game time 0 of a 15:00
  // scene, 0 again at its midnight nine hours on, 0.125 three hours past it.
  const f64 start = renderer::scene_clock_start_s(scene);
  CHECK(start == 15.0 * 3600.0);
  CHECK(renderer::day_fraction_of(0.0, start) == 0.625);
  CHECK(renderer::day_fraction_of(9.0 * 3600.0, start) == 0.0);
  CHECK(renderer::day_fraction_of(12.0 * 3600.0, start) == 0.125);
  // The solar form is untouched: the hour from its midnight, and its day from its game time 0, the
  // bits `sky_time_s / 86400`'s fraction gave.
  scene.sky.emplace();
  CHECK(renderer::frame_clock(clock, scene).sky_start_s == 9.0 * 3600.0);
  CHECK(renderer::scene_clock_start_s(scene) == 0.0);
  for (const f64 t : {0.0, 1234.5678, 94'608'000.0 + 5.0 * 3600.0, 3.3e9}) {
    const f64 days = t / 86'400.0;
    CHECK(renderer::day_fraction_of(t, 0.0) == days - std::floor(days));
  }
}

TEST_CASE("request: the frame's clock is the one engine-view's --time-of-day and --sun-rate set") {
  renderer::SceneData scene;
  renderer::ClockRequest clock;
  clock.time_of_day_h = 18.0;
  clock.sun_rate = 600.0;
  // No sky: the stand-in sun has no hour, so the offset is zero whatever is asked.
  renderer::FrameClock c = renderer::frame_clock(clock, scene);
  CHECK(c.sky_start_s == 0.0);
  CHECK(c.epoch_s == 0.0);
  CHECK(c.sun_rate == 600.0);
  CHECK(c.sky_at(60) == 600.0);
  // The world runs at real time whatever the day does: frame 60 is a second in.
  CHECK(c.world_rate == 1.0);
  CHECK(c.world_at(60) == 1.0);
  CHECK(c.world_at(7) == 7.0 / 60.0);  // to the bit: the flora's frame index at 60 Hz
  // A sky over ground three years and five hours in: 18:00 is thirteen hours on.
  scene.sky.emplace();
  scene.terrain.enabled = true;
  const f64 epoch = 94'608'000.0 + 5.0 * 3600.0;
  scene.terrain.time_s = epoch;
  c = renderer::frame_clock(clock, scene);
  CHECK(c.epoch_s == epoch);
  CHECK(c.sky_start_s == 13.0 * 3600.0);
  CHECK(c.sky_at(0) == epoch + 13.0 * 3600.0);
  CHECK(c.sky_at(120) == epoch + (13.0 * 3600.0 + 1200.0));
  // The frame and the flight read the same numbers.
  renderer::Camera camera;
  camera.position = absolute(WorldPos::origin(), Vec3{1.0f, 2.0f, 3.0f});
  const renderer::FrameDesc frame = renderer::frame_at(c, camera, 120);
  CHECK(frame.frame_index == 120);
  CHECK(frame.sky_time_s == c.sky_offset_at(120));
  CHECK(frame.sky_time_s == 13.0 * 3600.0 + 1200.0);
  CHECK(frame.world_time_s == 2.0);
  CHECK(frame.camera.position.y == 2.0);
  CHECK(frame.view_mode == renderer::FrameDesc{}.view_mode);
  renderer::FlightOptions flight;
  renderer::flight_clock(c, flight);
  CHECK(flight.sun_rate == 600.0);
  CHECK(flight.sky_start_s == c.sky_start_s);
  CHECK(flight.world_rate == 1.0);
  // A clock that asks for nothing holds the sky: the `renderer.sun.rate` tunable's 0 and no
  // offset, the sky at the scene's epoch; the world still runs.
  const renderer::FrameClock still = renderer::frame_clock(renderer::ClockRequest{}, scene);
  CHECK(still.sky_start_s == 0.0);
  CHECK(still.sky_at(1000) == epoch);
  CHECK(still.world_at(1200) == 20.0);
  // The day's length is the rate said the other way round, and wins over a rate beside it.
  renderer::ClockRequest day;
  day.sun_rate = 600.0;
  day.day_length_s = 3600.0;
  CHECK(renderer::frame_clock(day, scene).sun_rate == 24.0);
  CHECK(renderer::frame_clock(day, scene).day_length_s() == 3600.0);
  // (a) A sixty-minute day and a real one put frame f at the same world time, to the bit: the
  // water, the smoke and the sway are drawn alike, and only the sky moves faster.
  renderer::ClockRequest real_day;
  real_day.day_length_s = 86'400.0;
  for (const u64 f : {u64{0}, u64{7}, u64{6'000}, u64{1'000'003}}) {
    CHECK(renderer::frame_clock(day, scene).world_at(f) ==
          renderer::frame_clock(real_day, scene).world_at(f));
    CHECK(renderer::frame_at(renderer::frame_clock(day, scene), camera, f).world_time_s ==
          static_cast<f64>(f) / 60.0);
  }
  day.day_length_s = 0.0;  // a held sky
  CHECK(renderer::frame_clock(day, scene).sun_rate == 0.0);
  // A world rate scales the world clock and leaves the sky's alone (the day is in real seconds).
  renderer::ClockRequest fast;
  fast.sun_rate = 60.0;
  fast.world_rate = 8.0;
  const renderer::FrameClock f8 = renderer::frame_clock(fast, scene);
  fast.world_rate = 0.0;
  const renderer::FrameClock f0 = renderer::frame_clock(fast, scene);
  CHECK(f8.world_at(60) == 8.0);
  CHECK(f0.world_at(60) == 0.0);
  CHECK(f8.sky_at(60) == f0.sky_at(60));
  CHECK(f8.sky_at(60) == epoch + 60.0);
  CHECK(renderer::day_length_of_rate(60.0) == 1440.0);
  CHECK(renderer::sun_rate_of_day(1440.0) == 60.0);
  CHECK(renderer::day_length_of_rate(0.0) == 0.0);
}

namespace {

bool same_bits(f32 a, f32 b) { return std::memcmp(&a, &b, sizeof(f32)) == 0; }
// A camera's position and target are f64 (ADR-0053): the same comparison at their width.
bool same_bits(f64 a, f64 b) { return std::memcmp(&a, &b, sizeof(f64)) == 0; }

bool same_camera(const renderer::Camera& a, const renderer::Camera& b) {
  return same_bits(a.position.x, b.position.x) && same_bits(a.position.y, b.position.y) &&
         same_bits(a.position.z, b.position.z) && same_bits(a.target.x, b.target.x) &&
         same_bits(a.target.y, b.target.y) && same_bits(a.target.z, b.target.z) &&
         same_bits(a.fov_y, b.fov_y) && same_bits(a.znear, b.znear) && same_bits(a.roll, b.roll);
}

}  // namespace

TEST_CASE("request: an orbit on the wire is engine-view's --orbit camera, to the bit") {
  // The erg as the end-to-end comparison shrinks it (apps/engine_cli/tests/render_tests.cpp): the
  // centre and radius `render.load` reported for it. Until the two hosts shared one orbit, the
  // protocol's rose tan(radians(24.2277)) of its distance and engine-view's 0.45: 32 float steps,
  // 0.8 mm here, which the sky's exposure — metered from the eye's altitude — turned into a
  // different seventh digit and a channel byte at a pixel or two (renderer.md, "One request, two
  // hosts").
  renderer::SceneData scene;
  scene.center =
      absolute(WorldPos::origin(), Vec3{1.692535400390625f, 36.8192138671875f, 4.50701904296875f});
  scene.radius = 368.3621520996094f;
  CHECK(protocol::RenderOrbit{}.pitch_deg == renderer::k_orbit_pitch_deg);
  CHECK(same_bits(radians(protocol::RenderOrbit{}.pitch_deg), renderer::k_orbit_pitch));
  for (const f32 distance : {22.0f, 0.0f, 40.0f, 3.5f}) {
    CAPTURE(distance);
    protocol::RenderOrbit orbit;
    orbit.distance = distance;
    const renderer::Camera view = renderer::orbit_camera(scene.center, scene.radius, distance, 0);
    const renderer::Camera host = renderer::read_protocol_camera(scene, nullptr, &orbit);
    INFO("engine-view y " << view.position.y << ", the protocol's " << host.position.y);
    CHECK(same_camera(view, host));
  }
  // A call that names neither a camera nor an orbit is the orbit's defaults: the rest distance.
  CHECK(same_camera(renderer::read_protocol_camera(scene, nullptr, nullptr),
                    renderer::orbit_camera(scene.center, scene.radius, 22.0f, 0)));
  // An explicit camera is taken as it is, its near plane the scene's when it names none.
  protocol::RenderCamera explicit_camera;
  // `RenderCamera` is a `worldpos` on the wire (version 2, ADR-0053), read without a float between
  // the request and the camera.
  explicit_camera.position = WorldPos{812.08923, 401.49774, 4.507019};
  explicit_camera.target = scene.center;
  const renderer::Camera taken = renderer::read_protocol_camera(scene, &explicit_camera, nullptr);
  CHECK(same_bits(taken.position.y, 401.49774));
  CHECK(taken.target == scene.center);
  CHECK(same_bits(taken.fov_y, radians(55.0f)));
  CHECK(same_bits(taken.znear, 0.01f * scene.radius));
  // 10,000 km out, where a float32 steps by a metre, a camera a 1024th of a metre past a whole
  // metre is taken as it was asked for, from the request's JSON.
  {
    JsonValue json;
    REQUIRE(parse_json(R"({"position":[10000000.0009765625,401.5,-2403.7099609375],)"
                       R"("target":[10000000,0,-2500],"fov_deg":60})",
                       json)
                .ok);
    protocol::RenderCamera far_camera;
    schema::ReadContext ctx;
    REQUIRE(schema::from_json(far_camera, json, ctx));
    REQUIRE(ctx.ok());
    const renderer::Camera far = renderer::read_protocol_camera(scene, &far_camera, nullptr);
    CHECK(far.position == WorldPos{10'000'000.0 + 1.0 / 1024.0, 401.5, -2403.7099609375});
    CHECK(far.target == WorldPos{10'000'000.0, 0.0, -2500.0});
    CHECK(far.position.x != static_cast<f64>(static_cast<f32>(far.position.x)));
  }
  // A request written for version 1, whose numbers were float32s widened, names the same camera.
  {
    JsonValue json;
    REQUIRE(parse_json(R"({"position":[812.0892333984375,401.49774169921875,4.50701904296875],)"
                       R"("target":[0,0,0]})",
                       json)
                .ok);
    protocol::RenderCamera old_camera;
    schema::ReadContext ctx;
    REQUIRE(schema::from_json(old_camera, json, ctx));
    REQUIRE(ctx.ok());
    const renderer::Camera old = renderer::read_protocol_camera(scene, &old_camera, nullptr);
    CHECK(old.position == absolute(WorldPos::origin(), Vec3{812.08923f, 401.49774f, 4.507019f}));
  }

  // The rise is tan to within a float step of the C library's over every pitch an orbit takes
  // (it is plain arithmetic rather than `std::tan`, so a folded constant and a pitch off the wire
  // round alike, view_set.h), and it is odd, as tan is.
  for (i32 tenth = -850; tenth <= 850; tenth += 5) {
    const f32 pitch = radians(static_cast<f32>(tenth) * 0.1f);
    const f32 rise = renderer::orbit_rise(pitch);
    const f32 libm = std::tan(pitch);
    const f32 step = std::nextafter(std::fabs(libm), 1.0e30f) - std::fabs(libm);
    CAPTURE(tenth);
    CHECK(std::fabs(rise - libm) <= step);
  }
  CHECK(renderer::orbit_rise(0.0f) == 0.0f);
  CHECK(renderer::orbit_rise(-renderer::k_orbit_pitch) ==
        -renderer::orbit_rise(renderer::k_orbit_pitch));
}

TEST_CASE("request: settings_for resolves the page budget's share and the morph weights") {
  renderer::SceneData scene;
  RenderRequest request;
  renderer::RenderSettings out;
  std::string error;
  // Nothing asked and nothing authored: the request's settings, untouched.
  REQUIRE(renderer::settings_for(request, scene, out, &error));
  CHECK(out == request.settings);

  geometry::ClusterPageDesc page;
  page.bytes = 3000;
  scene.pages.pages.push_back(page);
  page.bytes = 1000;
  scene.pages.pages.push_back(page);
  request.page_budget_pct = 25;
  REQUIRE(renderer::settings_for(request, scene, out, &error));
  CHECK(out.page_budget_bytes == 1000);

  // Two channels, the second authored at 0.5: it starts there unless a pose stage plays them.
  scene.lod.mesh.morph_channels.resize(2);
  scene.lod.mesh.morph_channels[1].default_weight = 0.5f;
  scene.lod.mesh.morph_names.push_back(std::string("smile"));
  scene.lod.mesh.morph_names.push_back(std::string("frown"));
  REQUIRE(renderer::settings_for(request, scene, out, &error));
  REQUIRE(out.morph_static_weights.size() == 2);
  CHECK(out.morph_static_weights[0] == 0.0f);
  CHECK(out.morph_static_weights[1] == 0.5f);
  request.morph.push_back(std::string("smile=0.25"));
  request.morph.push_back(std::string("1=-0.5"));
  REQUIRE(renderer::settings_for(request, scene, out, &error));
  CHECK(out.morph_static_weights[0] == 0.25f);
  CHECK(out.morph_static_weights[1] == -0.5f);
  request.morph_defaults = false;
  request.morph.clear();
  REQUIRE(renderer::settings_for(request, scene, out, &error));
  CHECK(out.morph_static_weights.empty());
  request.morph.push_back(std::string("grin=1"));
  CHECK(!renderer::settings_for(request, scene, out, &error));
  CHECK(error.find("grin") != std::string::npos);
}

// **A sun direction asked of a scene with a sky is refused** (T111; renderer.md, "The sky"): the
// sky's sun stands where its hour puts it and the stand-in's direction is never read under it, so
// `--sun` (and `render.*`'s `sun_azimuth_deg`/`sun_elevation_deg`) changed nothing and said
// nothing. Without a sky the direction is the stand-in sun's, as it always was.
TEST_CASE("request: a sun direction is refused for a scene whose sky places its sun") {
  renderer::SceneData scene;
  RenderRequest request;
  request.settings.sun_azimuth_deg = 120.0f;
  request.settings.sun_elevation_deg = 35.0f;
  renderer::RenderSettings out;
  std::string error;
  REQUIRE_MESSAGE(renderer::settings_for(request, scene, out, &error), error);
  CHECK(out.sun_elevation_deg == 35.0f);
  scene.sky.emplace();
  CHECK_FALSE(renderer::settings_for(request, scene, out, &error));
  CHECK(error.find("--time-of-day") != std::string::npos);
  // The hour is what moves it, and is not refused.
  request.settings.sun_azimuth_deg.reset();
  request.settings.sun_elevation_deg.reset();
  request.clock.time_of_day_h = 17.5;
  CHECK(renderer::settings_for(request, scene, out, &error));
}

TEST_CASE("request: the view layout and the ground's file options come from the request") {
  renderer::RenderSettings s;
  s.views = renderer::ViewLayout::Surround3;
  s.side_yaw = 0.25f;
  s.panini_d = 0.75f;
  s.peripheral_lod = 2.0f;
  const renderer::ViewSetDesc views = renderer::view_set_desc(s);
  CHECK(views.layout == renderer::ViewLayout::Surround3);
  CHECK(views.surround.side_yaw == 0.25f);
  CHECK(views.panini_d == 0.75f);
  CHECK(views.peripheral_lod == 2.0f);

  RenderRequest request;
  renderer::SceneFileOptions options;
  renderer::scene_file_options(request, options);
  CHECK(!options.ground_time_s.has_value());
  request.ground_time_s = 189'216'000.0;
  renderer::scene_file_options(request, options);
  REQUIRE(options.ground_time_s.has_value());
  CHECK(*options.ground_time_s == 189'216'000.0);

  // A ground with no levels does nothing and lays nothing out.
  renderer::MovingGround ground;
  CHECK(!ground.active());
  CHECK(!ground.moving());
  CHECK(ground.level_set() == nullptr);
  CHECK(std::string_view(renderer::ground_layout(ground.motion())).empty());
}

// T239 (G-T65): a capture's date is a day of the Gregorian calendar within the ephemeris's years,
// and moves the sky by whole days from the day it stands in — counted from `sky.day_of_year` for
// the solar form and from `sky.date` for the civil one, the days the clock has already run
// included. On the CPU, so the calendar is held apart from any picture.
TEST_CASE("request: a capture's date is a calendar day and moves the sky by whole days") {
  const auto date = [](i32 y, u32 m, u32 d) {
    scene::SkyDate out;
    out.year = y;
    out.month = m;
    out.day = d;
    return out;
  };
  CHECK(renderer::valid_sky_date(date(2024, 2, 29)));
  CHECK(renderer::valid_sky_date(date(2000, 2, 29)));        // every fourth century is a leap year
  CHECK_FALSE(renderer::valid_sky_date(date(1900, 2, 29)));  // and the others are not
  CHECK_FALSE(renderer::valid_sky_date(date(2100, 2, 29)));
  CHECK_FALSE(renderer::valid_sky_date(date(2023, 2, 29)));
  CHECK(renderer::valid_sky_date(date(2024, 12, 31)));  // a leap year's last day
  CHECK_FALSE(renderer::valid_sky_date(date(2024, 12, 32)));
  CHECK_FALSE(renderer::valid_sky_date(date(2023, 4, 31)));
  CHECK(renderer::valid_sky_date(date(1900, 1, 1)));
  CHECK(renderer::valid_sky_date(date(2100, 12, 31)));
  CHECK_FALSE(renderer::valid_sky_date(date(1899, 12, 31)));
  CHECK_FALSE(renderer::valid_sky_date(date(2101, 1, 1)));
  CHECK_FALSE(renderer::valid_sky_date(date(2024, 0, 1)));
  CHECK_FALSE(renderer::valid_sky_date(date(2024, 13, 1)));
  CHECK_FALSE(renderer::valid_sky_date(date(2024, 1, 0)));

  constexpr f64 k_day = 86400.0;
  const renderer::SceneData none;
  CHECK(renderer::sky_day_offset_s(date(2024, 6, 1), none, 0.0) == 0.0);  // no sky, nothing
  // The solar form: the sky's day is its day of the year, and a date names its own.
  renderer::SceneData solar;
  solar.sky.emplace();
  solar.sky->day_of_year = 1.0f;
  CHECK(renderer::sky_day_offset_s(date(2024, 1, 1), solar, 0.0) == 0.0);
  CHECK(renderer::sky_day_offset_s(date(2024, 12, 31), solar, 0.0) == 365.0 * k_day);  // day 366
  CHECK(renderer::sky_day_offset_s(date(2023, 12, 31), solar, 0.0) == 364.0 * k_day);
  // Two and a half days run: the clock stands on the third, so the first is two days back.
  CHECK(renderer::sky_day_offset_s(date(2024, 1, 1), solar, 2.5 * k_day) == -2.0 * k_day);
  // The civil form: civil days from `sky.date`, the clock starting at its `time_of_day_h`.
  renderer::SceneData civil;
  civil.sky.emplace();
  civil.sky->date = date(2024, 2, 28);
  civil.sky->time_of_day_h = 18.0;
  CHECK(renderer::sky_day_offset_s(date(2024, 3, 1), civil, 0.0) == 2.0 * k_day);  // the 29th
  CHECK(renderer::sky_day_offset_s(date(2023, 3, 1), civil, 0.0) == -364.0 * k_day);
  CHECK(renderer::sky_day_offset_s(date(2024, 12, 31), civil, 0.0) == 307.0 * k_day);
  // Seven hours on from 18:00 is past midnight: the clock stands on the 29th.
  CHECK(renderer::sky_day_offset_s(date(2024, 3, 1), civil, 7.0 * 3600.0) == 1.0 * k_day);
}
