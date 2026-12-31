#include <core/log/log.h>
#include <domain/gfx/cluster_cull.h>
#include <domain/gfx/display.h>
#include <domain/gfx/gi_cache.h>
#include <domain/gfx/opacity_micromap.h>
#include <domain/gfx/requirements.h>
#include <domain/gfx/visibility_resolve.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/accumulation_off.h>
#include <systems/renderer/flora_motion.h>
#include <systems/renderer/gi_read_one.h>
#include <systems/renderer/lamp_shadow_maps.h>
#include <systems/renderer/look.h>
#include <systems/renderer/rt_capacity.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/view_set.h>

#include <algorithm>
#include <cstring>
#include <iterator>
#include <string>

namespace engine::renderer {

ENGINE_LOG_CATEGORY_DEFINE(log_renderer, "renderer");

namespace {
tunables::Bool shadow_texel_lod{
    "renderer.shadow.texel_lod", true,
    "The sun's cascades also accept a transition by their own texels (R103); false draws every "
    "cascade from the picture's cut alone"};
tunables::Float shadow_texel_error{
    "renderer.shadow.texel_error", static_cast<f64>(k_shadow_texel_error_texels), 0.0, 64.0,
    "The world error a cascade accepts, in its own texels (R103; a measurement's knob)"};
tunables::Float shadow_texel_cover{
    "renderer.shadow.texel_cover", static_cast<f64>(k_shadow_texel_cover_texels), 0.0, 64.0,
    "The coverage error a cascade accepts, in its own texels (R103; a measurement's knob)"};
tunables::Float shadow_opaque_coverage{
    "renderer.shadow.opaque_coverage", static_cast<f64>(k_shadow_opaque_coverage), 0.0, 1.0,
    "With ray-traced shadows, an alpha-tested cluster whose baked coverage is at least this "
    "fraction is solid to a shadow ray, without its mask (R109); 0 is off"};
}  // namespace

const char* raster_name(RasterMode mode) noexcept {
  switch (mode) {
    case RasterMode::Direct: return "direct";
    case RasterMode::Hardware: return "hw";
    case RasterMode::Software: return "sw";
    case RasterMode::Auto: return "auto";
    case RasterMode::Vertex: return "vertex";
    case RasterMode::RayTrace: return "rt";
  }
  return "?";
}

bool parse_raster_mode(std::string_view text, RasterMode& out) noexcept {
  if (text == "direct") {
    out = RasterMode::Direct;
  } else if (text == "hw") {
    out = RasterMode::Hardware;
  } else if (text == "sw") {
    out = RasterMode::Software;
  } else if (text == "auto") {
    out = RasterMode::Auto;
  } else if (text == "vertex") {
    out = RasterMode::Vertex;
  } else if (text == "rt") {
    out = RasterMode::RayTrace;
  } else {
    return false;
  }
  return true;
}

const char* shadow_name(ShadowMode mode) noexcept {
  switch (mode) {
    case ShadowMode::Auto: return "auto";
    case ShadowMode::Off: return "off";
    case ShadowMode::RayTraced: return "rt";
    case ShadowMode::Cascaded: return "csm";
    case ShadowMode::Hybrid: return "hybrid";
  }
  return "?";
}

bool parse_shadow_mode(std::string_view text, ShadowMode& out) noexcept {
  if (text == "off") {
    out = ShadowMode::Off;
  } else if (text == "rt") {
    out = ShadowMode::RayTraced;
  } else if (text == "csm") {
    out = ShadowMode::Cascaded;
  } else if (text == "auto") {
    out = ShadowMode::Auto;
  } else if (text == "hybrid") {
    out = ShadowMode::Hybrid;
  } else {
    return false;
  }
  return true;
}

const char* reconstruction_provider_name(ReconstructionProvider provider) noexcept {
  return provider == ReconstructionProvider::Engine       ? "engine"
         : provider == ReconstructionProvider::Registered ? "registered"
                                                          : "off";
}

const char* water_quality_name(WaterQuality quality) noexcept {
  return quality == WaterQuality::Low ? "low" : "high";
}

bool parse_water_quality(std::string_view text, WaterQuality& out) noexcept {
  if (text == "low") {
    out = WaterQuality::Low;
  } else if (text == "high") {
    out = WaterQuality::High;
  } else {
    return false;
  }
  return true;
}

const char* resolved_shadow_name(const ResolvedSettings& resolved) noexcept {
  if (resolved.hybrid) return "hybrid";
  return resolved.shadows ? "rt" : (resolved.csm ? "csm" : "off");
}

const char* deform_name(const RenderSettings& settings) noexcept {
  if (!settings.deform) return "none";
  switch (settings.deform_kind) {
    case gfx::k_deform_wave: return "wave";
    case gfx::k_deform_lattice: return "lattice";
    default: return "identity";
  }
}

bool parse_deform_mode(std::string_view text, bool& deform, u32& kind) noexcept {
  if (text == "none") {
    deform = false;
  } else if (text == "identity") {
    deform = true;
    kind = gfx::k_deform_identity;
  } else if (text == "wave") {
    deform = true;
    kind = gfx::k_deform_wave;
  } else if (text == "lattice") {
    deform = true;
    kind = gfx::k_deform_lattice;
  } else {
    return false;
  }
  return true;
}

const char* view_mode_name(u32 mode) noexcept {
  switch (mode) {
    case 0: return "id";
    case 1: return "tri";
    case 2: return "depth";
    case 3: return "shaded";
    case 4: return "normals";
    case 5: return "uv";
    case 6: return "shadow";
    case 7: return "albedo";
    case 8: return "occlusion";
    case 9: return "detail";
    case 10: return "ramp";
    case 11: return "sun-specular";
    case 12: return "sun-specular-legacy";
    default: return "?";
  }
}

bool parse_view_mode(std::string_view text, u32& out) noexcept {
  if (text == "id") {
    out = 0;
  } else if (text == "tri") {
    out = 1;
  } else if (text == "depth") {
    out = 2;
  } else if (text == "shaded") {
    out = 3;
  } else if (text == "normals") {
    out = 4;
  } else if (text == "uv") {
    out = 5;
  } else if (text == "shadow") {
    out = 6;
  } else if (text == "albedo") {
    out = 7;
  } else if (text == "occlusion") {
    out = 8;
  } else if (text == "detail") {
    out = 9;  // the sand's detail as data (gfx::ResolveMode::GroundDetail)
  } else if (text == "ramp") {
    out = 10;  // the output encode's test pattern (gfx::ResolveMode::Ramp, E39)
  } else if (text == "sun-specular") {
    out = 11;
  } else if (text == "sun-specular-legacy") {
    out = 12;
  } else {
    return false;
  }
  return true;
}

const char* view_layout_name(ViewLayout layout) noexcept {
  switch (layout) {
    case ViewLayout::Single: return "single";
    case ViewLayout::Surround3: return "surround3";
    case ViewLayout::Panini: return "panini";
  }
  return "?";
}

bool parse_view_layout(std::string_view text, ViewLayout& out) noexcept {
  if (text == "single") {
    out = ViewLayout::Single;
  } else if (text == "surround3") {
    out = ViewLayout::Surround3;
  } else if (text == "panini") {
    out = ViewLayout::Panini;
  } else {
    return false;
  }
  return true;
}

namespace {

// The HDR output's display, for a run that names none (E39; `display_levels`). 0 is "not set":
// what the display reports, then the defaults.
tunables::Float display_peak{"renderer.display.peak_nits", 0.0, 0.0, 10000.0,
                             "The peak luminance an HDR picture rolls off towards, nits (0: what "
                             "the display reports, else 1000)"};
// The foliage LOD's two numbers (RenderSettings::foliage_px and lod_fade; R91).
tunables::Float lod_foliage_px{
    "renderer.lod.foliage_px", static_cast<f64>(geometry::k_default_foliage_px), 0.0, 1000.0,
    "The pixels a coverage error (a leaf card's) may project to before "
    "the finer foliage is drawn instead (renderer.md, The foliage threshold)"};
tunables::Float lod_fade{"renderer.lod.fade", 0.1, 0.0, 0.5,
                         "The cross-fade's half band at a foliage switch, a fraction of the "
                         "threshold; 0 switches at once"};
// R118, the occlusion term of the LOD threshold (renderer.md, "Occlusion-aware LOD"): k, the most a
// wholly hidden transition's thresholds are multiplied by is 1 + k; the term's footprint's mip
// bias; and two measurement switches, never defaults — k cycled over a flight, and the debug
// counters.
tunables::Float lod_occluded_k{
    "renderer.lod.occluded_scale", static_cast<f64>(k_lod_occluded_scale), 0.0, 64.0,
    "The LOD thresholds of a transition the Hi-Z shows hidden by a share h are multiplied by "
    "1 + k h, so a crown behind nearer leaves is drawn coarser; 0 is off (renderer.md, "
    "Occlusion-aware LOD)"};
tunables::Int lod_occluded_bias{
    "renderer.lod.occluded_bias", static_cast<i64>(k_lod_occluded_bias), 0, 4,
    "How many mips finer than the occlusion test's the term reads a transition's hidden share at; "
    "each is up to four times the reads"};
tunables::Bool lod_occluded_foliage_only{
    "renderer.lod.occluded_foliage_only", true,
    "The occlusion term moves the foliage (coverage) threshold alone, so a trunk or the ground "
    "keeps its geometric threshold whatever stands in front of it; false moves both"};
tunables::Int lod_occluded_cycle{
    "renderer.lod.occluded_cycle", 0, 0, 1 << 20,
    "Measurement only: n > 0 holds k at 0, k/2 and k for n frames each in turn (frame f takes "
    "(f / n) % 3), so one flight measures the three"};
tunables::Bool lod_occluded_histogram{
    "renderer.lod.occluded_histogram", false,
    "Measurement only: count the drawn pairs' hidden shares and what the occlusion term changed, "
    "one log line a frame, building the Hi-Z where nothing else does"};
}  // namespace

f32 lod_occluded_scale_tunable(u64 frame_index) noexcept {
  const f32 k = static_cast<f32>(lod_occluded_k.get());
  const i64 cycle = lod_occluded_cycle.get();
  if (cycle <= 0) return k;
  return k * 0.5f * static_cast<f32>((frame_index / static_cast<u64>(cycle)) % 3);
}
bool lod_occluded_active_tunable() noexcept {
  return lod_occluded_k.get() > 0.0 || lod_occluded_histogram.get();
}
u32 lod_occluded_bias_tunable() noexcept { return static_cast<u32>(lod_occluded_bias.get()); }
bool lod_occluded_histogram_tunable() noexcept { return lod_occluded_histogram.get(); }
bool lod_occluded_foliage_only_tunable() noexcept { return lod_occluded_foliage_only.get(); }

namespace {
// **The cull's read of the pair table** (W6; renderer.md, "Where the table costs more than the
// search: a card at idle clocks"): off from batch 66, when one locked 1080p budget read it slower;
// on since R173 (2026-11-17), which flew it faster than the search locked and unlocked from 1 to
// 16.7 M pairs. It matters only to a run over every pair: the instance pass looks nothing up.
tunables::Bool cull_pair_table{
    "renderer.cull.pair_table", true,
    "The cull and the cascades' cull read a pair's instance from the pair table instead of "
    "searching first_pair (W6); false searches, as before W6"};
// **The pipeline queue** (R402; renderer.md, "A tile's mesh waits for its pipelines"): read once,
// at the load (`SceneRenderer::create`). On by default since batch 100 (the owner, 2026-12-19: a
// new tile waits for its own pipeline). Off: a tile's mesh that brings a fact the load's
// pipelines lack draws by its fallback and the fact is recorded for the next load (R378).
tunables::Bool pipelines_queue{
    "renderer.pipelines.queue", true,
    "A tile's mesh that needs pipelines the load did not make is held, its tile drawing what it "
    "drew, while a queue on a thread of its own makes them (R402); false draws it by its "
    "fallback, as before"};
// **A settings change swapped at a frame's boundary** (R405; renderer.md, "A settings change
// swapped at a frame's boundary"): read by a host when the settings change. On by default (the
// owner, 2026-12-19: the view keeps the old look until the new pipelines are ready); off, a change
// is the rebuild it was.
tunables::Bool pipelines_swap{
    "renderer.pipelines.swap", true,
    "A change of the shadow maps' mode in a running host makes the new pipelines on a thread of "
    "their own while the old ones draw, and swaps them in at a frame's start (R405); false "
    "rebuilds the scene and the renderer, as before"};
// **A pipeline cache a list** (R381; gfx.md, "A file a list"): read by a host when it makes its
// device (`gfx::DeviceOptions::pipeline_cache_by_list`), so a value set after that is the next
// device's. Off: one file a device and driver, as before.
tunables::Bool pipelines_cache_by_list{
    "renderer.pipelines.cache_by_list", false,
    "The engine's pipeline cache is a file a scene's pipeline list, and a load reads its own "
    "list's alone (R381); false is one file for every pipeline drawn under the root, as before"};
// **Instances culled before their pairs** (R16, R173; renderer.md, "The cull culls instances
// first"): read once a frame in `record_frame`.
tunables::Bool cull_instances{
    "renderer.cull.instances", true,
    "Every cull run tests each instance's sphere first and culls only the survivors' pairs "
    "(R16, R173); false runs the pass over every pair, as before"};
// **Nodes before instances** (R188 stage 1; renderer.md, "Nodes before instances"): off until its
// pair is flown and holds the culled set to the frame. Read once a frame.
tunables::Bool cull_nodes{
    "renderer.cull.nodes", false,
    "With renderer.cull.instances, every cull run first tests nodes of up to 64 slots of one "
    "block and runs the instance pass over the surviving nodes' slots alone (R188 stage 1)"};
#ifdef NDEBUG
constexpr bool k_node_guard_default = false;
#else
constexpr bool k_node_guard_default = true;
#endif
tunables::Bool cull_node_guard{
    "renderer.cull.node_guard", k_node_guard_default,
    "With renderer.cull.nodes, check every frame that each live instance's sphere is inside its "
    "node's and count those that are not (R188's guard; on in debug builds)"};
// **R188 stages 0 and 2** (docs/experiments/instance-hierarchy.md, "Stages 0 and 2 as written"):
// both off, both read once a frame. The census changes nothing drawn and nothing timed but its
// copies; the retest changes which instances (or nodes) a second occlusion pass tests, never which
// pairs it keeps.
tunables::Bool cull_census{
    "renderer.cull.census", false,
    "Count what every cull run's node and instance passes tested, kept and appended, read back "
    "and summed (SceneRenderer::cull_census; R188 stage 0)"};
tunables::Bool cull_retest{
    "renderer.cull.retest", false,
    "With occlusion's two passes, the second tests only the instances (or, with "
    "renderer.cull.nodes, the nodes) the first kept or rejected by the Hi-Z alone (R188 stage 2)"};
// R435: off until its flight; keyed on the instance's own flag, whatever put it in the scene.
tunables::Bool cull_kept_unlisted{
    "renderer.cull.kept_unlisted", false,
    "With traced primary rays, the cull lists no cluster of an instance whose structure is kept "
    "between frames (renderer.rt.static_forms); false lists them like any other's. No effect where "
    "the picture is rasterized (renderer.md, A kept structure's instance leaves the traced lists; "
    "read at load)"};
}  // namespace
bool cull_census_tunable() noexcept { return cull_census.get(); }
bool cull_retest_tunable() noexcept { return cull_retest.get(); }
bool pipeline_queue_tunable() noexcept { return pipelines_queue.get(); }
bool pipeline_swap_tunable() noexcept { return pipelines_swap.get(); }
bool pipeline_cache_by_list_tunable() noexcept { return pipelines_cache_by_list.get(); }
bool cull_pair_table_tunable() noexcept { return cull_pair_table.get(); }
bool cull_instances_tunable() noexcept { return cull_instances.get(); }
bool cull_nodes_tunable() noexcept { return cull_nodes.get(); }
bool cull_node_guard_tunable() noexcept { return cull_node_guard.get(); }

namespace {
tunables::Float display_paper_white{"renderer.display.paper_white_nits", 0.0, 0.0, 10000.0,
                                    "The luminance an HDR picture shows a diffuse white at, nits "
                                    "(0: Windows' SDR white level for the display, else 200)"};
// A measurement switch, never a default (R102): what the alpha-tested casters' masks cost the
// shadow rays, read off the same frame with every caster opaque.
tunables::Bool shadow_opaque_rays{
    "renderer.shadow.opaque_rays", false,
    "Measurement only: the shadow rays treat every caster as opaque, so an alpha-tested leaf "
    "casts its whole card (renderer.md, Rays near, maps far)"};
// A measurement switch, never a default (R115): the resolve ends its work after the named stage,
// so its milliseconds split by stage (renderer.md, "Where the resolve's time goes"). The choices
// are indexed by `gfx::ResolveStop`, and `cycle`, one past them, steps through every stage a frame
// at a time — frame f draws stage f % k_resolve_stops — so one flight measures the whole curve.
constexpr const char* k_resolve_stop_choices[] = {"none",          "decode",   "reconstruct",
                                                  "material",      "lighting", "sun_shadow",
                                                  "light_shadows", "sky",      "cycle"};
static_assert(std::size(k_resolve_stop_choices) == gfx::k_resolve_stops + 1);
tunables::Enum<gfx::ResolveStop> resolve_stop_after{
    "renderer.resolve.stop_after", gfx::ResolveStop::None, k_resolve_stop_choices,
    "Measurement only: the resolve ends each pixel's work after this stage and writes what it has "
    "(none: the picture; cycle: frame f stops after stage f % 8; renderer.md, Where the resolve's "
    "time goes)"};
// R151: the resolve drawn once per pixel class (renderer.md, "The resolve by pixel class"). Indexed
// by `ResolveClassMode`.
constexpr const char* k_resolve_class_choices[] = {"off", "draws", "modules", "cycle", "auto"};
tunables::Enum<ResolveClassMode> resolve_classes{
    "renderer.resolve.classes", ResolveClassMode::Off, k_resolve_class_choices,
    "The material resolve by pixel class: off, one fullscreen draw; draws, a classify pass writes "
    "each pixel's class as depth and the resolve is drawn once per class, depth-equal; modules, "
    "the same with the classes that cannot touch water drawn by the module without it; auto, "
    "draws on a scene with alpha-tested materials and off on every other; cycle, measurement "
    "only: frame f draws by (f / 16) % 3, off, draws, modules (read when the pipelines are made "
    "and once a frame; renderer.md, The resolve by pixel class)"};
tunables::Int resolve_class_mask{
    "renderer.resolve.class_mask", 127, 0, 127,
    "Measurement only: the pixel classes the split resolve draws, a bit a class (sky 1, rigid 2, "
    "ground 4, masked 8, deformed 16, water 32, wet 64); a class left out keeps the clear"};
tunables::Bool resolve_class_census{
    "renderer.resolve.class_census", false,
    "Measurement only: a capture logs the pixels and 2x2 quads its frame's classify pass gave "
    "each class (a blocking read of the class image)"};
tunables::Bool resolve_class_wet_plain{
    "renderer.resolve.class_wet_plain", false,
    "Measurement only: the classify pass writes no wet class, so under modules the wet reach's "
    "ground is drawn by the module without water and the pixels that differ from the picture are "
    "the ones the water module wets"};
// R126: a shading rate by region (renderer.md, "A shading rate by region"). The sides' default is
// a rule rather than a number, so a surround gets its outer thirds and every other frame nothing.
tunables::Float resolve_half_rate_sides{
    "renderer.resolve.half_rate_sides", -1.0, -1.0, 0.5,
    "The share of the frame's width at each side whose sun ray is asked once per 2x2 block of one "
    "pair; negative: a third on a frame wider than 2.5:1, none otherwise (renderer.md, A shading "
    "rate by region)"};
// R283 (docs/experiments/resolve-in-passes.md): the resolve's diagnostic mask, a measurement's, and
// the sun's shadow in a pass of its own; both key the resolve's pipeline
// (gfx::k_spec_resolve_diagnose).
tunables::Int resolve_diagnose{
    "renderer.resolve.diagnose", 0, 0, 2147483647,
    "Measurement only, a wrong picture by design: parts of the resolve taken out at its compile, "
    "a bit each (the sun's shadow rays 1, the lights' 2, reflection, refraction and through rays "
    "4, R283; the material's layers 32, the lights loop's shading 64, the water tier 128, R287; "
    "the layered ground 8192, foliage's optics 16384, the bounce's read 32768, the sky's terms "
    "65536, R316; the water's own pixels 131072, the wet ground 262144, the open sea's test "
    "524288, R319; the water's reflection not traced 1048576, its hit a constant 2097152, R325; "
    "the reflected hit's ambient without the bounce's cache 134217728, its ground's root material "
    "268435456, R329; the wet ground's walk counted into the pixel's codes 536870912, R330, the "
    "one bit kept where the resolve does not trace; the layered ground's parts 1073741824 with a "
    "code times 131072 (1 its blend, 2 its detail, 3 its projection, 4 its lattice tiles, 5 the "
    "projection and the tiles, 6 all four, R384; 7 the bounce's read counted into the pixel's "
    "codes, R224), read only by the measurement module a --shaders manifest swaps in; 8, 16, "
    "256 to 4095 and 4194304 to 134217727 are not this tunable's: bits 22 and 26 R325's and "
    "R329's halves of the reflection's shortcut, 23 R273's live water, 24 and 25 the lamps' hits "
    "and webs)"};
// R316 (docs/experiments/resolve-in-passes.md, "Each term timed out"): the measurement form of the
// resolve's pipeline, and the word it takes out at run time frame by frame.
tunables::Int resolve_sweep{
    "renderer.resolve.sweep", 0, -20, 1000000,
    "Measurement only, a wrong picture by design on every frame but the word 0's: n > 0 steps the "
    "resolve's run-time word every n frames through 0 and each of twenty terms (every ray, the "
    "sun's ray, the bounce's read, the layered ground, every material texture, the lights loop, "
    "foliage's optics, the sky's terms, the water tier, R316; the water's own pixels, the wet "
    "ground, the open sea's test, the water's pixels with the sea's test, the water's pixels with "
    "every ray, the three parts together, R319; the water's reflection not traced, its hit a "
    "constant, the water's pixels with the sun's ray, R325; the reflected hit's ambient without "
    "the bounce's cache, its ground's root material, R329); -t holds term t; the record's "
    "resolve_sweep names the word"};
// R287 (docs/experiments/resolve-in-passes.md, "What holds the state"): under
// `renderer.resolve.classes`, each class drawn by a pipeline of its own with the class a constant.
tunables::Bool resolve_class_fold{
    "renderer.resolve.class_fold", false,
    "Under renderer.resolve.classes, each class's draw by a pipeline of its own compiled with the "
    "class as a constant, so what the class cannot reach is not in it; the same picture (R287)"};
// R373 (docs/experiments/resolve-in-passes.md, "A class in a module of its own"): the same fold
// made by slangc for the classes that have a module of their own.
tunables::Bool resolve_class_module{
    "renderer.resolve.class_module", false,
    "Under renderer.resolve.class_fold, a class that has a module of its own (the sky and the "
    "ground of the traced layered-ground and water variants, the class folded by slangc) is drawn "
    "by that module's pipeline, every other class as the fold draws it; the same picture (R373)"};
tunables::Bool shadow_sun_pass{
    "renderer.shadow.sun_pass", false,
    "The sun's shadow ray in a pass of its own before the resolve, a bit a pixel, which the "
    "resolve reads instead of tracing; the picture is the same (R283; renderer.md, Shadows)"};
tunables::Bool shadow_sun_alternate{
    "renderer.shadow.sun_alternate", false,
    "The sun pass's ray on alternating pixels while frames accumulate: a pixel traces every other "
    "frame and takes its surface's last answer between; needs renderer.shadow.sun_pass, traced "
    "shadows and renderer.reconstruction.accumulation=on, not mean, with light_moments 0 (R162; "
    "renderer.md, The sun's ray on alternating pixels)"};
tunables::Bool resolve_half_rate_centre{
    "renderer.resolve.half_rate_centre", false,
    "The centre's sun ray at half rate too, so the whole frame's (renderer.md, A shading rate by "
    "region)"};
// A measurement switch, never a default (R126): the sides by the frame, so one flight under
// `renderer.resolve.stop_after=cycle` measures every stage at every share.
tunables::Bool resolve_half_rate_sweep{
    "renderer.resolve.half_rate_sweep", false,
    "Measurement only: frame f takes the sides' share (f / 8) % 3 - none, as set, a half "
    "(renderer.md, A shading rate by region)"};

// R115: a light whose contribution is this small a fraction of the rest of the pixel's light is not
// tested for its shadow (renderer.md, "A light too faint to test"; Ward 1991). 2^-12 is a
// thirty-sixth of the finest code step of the 8-bit and the PQ encodes (0.87% and 0.90%), so six
// lights skipped at the bound move a pixel a sixth of a step.
tunables::Float shadow_light_tolerance{
    "renderer.shadow.light_tolerance", 1.0 / 4096.0, 0.0, 1.0,
    "A traced light whose unshadowed contribution is at most this fraction of the pixel's light "
    "from the sun, the ambient and the emission takes the sun ray's answer instead of a ray of its "
    "own; 0 traces every light (renderer.md, A light too faint to test)"};
// R213: the cap on the lights' shadow rays a pixel traces (renderer.md, "A cap on the shadow rays a
// pixel traces"; docs/experiments/lights-by-reach.md, "The cap").
tunables::Int shadow_light_rays{
    "renderer.shadow.light_rays", 8, 0, static_cast<i64>(gfx::k_max_light_cap_rays),
    "At most this many of the lights' shadow rays a pixel, spent on the lights of most irradiance "
    "there; 0 traces every light that reaches it (renderer.md, A cap on the shadow rays a pixel "
    "traces)"};
tunables::Float shadow_light_cap_share{
    "renderer.shadow.light_cap_share", 0.002, 0.0, 1.0,
    "Under the cap, a pixel traces fewer than its rays once the untraced lights' irradiance is at "
    "most this share of the traced lights' (0.2%; R213 measured 2% as too coarse, the share the "
    "Lightcuts paper's authors took from experience; the paper puts Weber's law at just under 1% "
    "at worst)"};
tunables::Int shadow_light_cap_fill{
    "renderer.shadow.light_cap_fill", 0, 0, 2,
    "What the lights past the cap are added at: 0 the traced lights' visibility weighted by their "
    "irradiance, 1 unshadowed, 2 not at all"};
// R347: the lamps at a traced hit (renderer.md, "What a traced hit is lit by"). Off by default:
// off leaves bit 24 of the resolve's word unset, and against the base's binary (2026-12-10,
// lamp-room and glass-street) the resolve's and the bounce's sample pipelines kept every driver
// statistic and the captures their bytes; what every build pays is the SPIR-V the traced modules
// compile and embed (renderer.md has the numbers).
constexpr const char* k_hit_lamps_choices[] = {"off", "unshadowed", "shadowed"};
tunables::Enum<HitLamps> lights_hits{
    "renderer.lights.hits", HitLamps::Off, k_hit_lamps_choices,
    "The fires' and lamps' light at the bounce's and the traced reflection's hits: off, the sun "
    "and the cache alone; unshadowed, every one reaching the hit; shadowed, the same with one "
    "shadow ray a hit toward one lamp chosen by its light there (an unbiased estimate over "
    "frames, whose choice repeats every 64 frames where the world's clock is held and the bounce "
    "is off). Only with traced shadows and a scene that names a fire or a lamp (renderer.md, What "
    "a traced hit is lit by; read when the renderer is made)"};
// W139: the white water's tier (water.md, "Shading"; docs/experiments/white-water.md). The low
// tier is the white W130 drew, kept whole for low graphics settings; the top tier is the default.
tunables::Int water_white_tier{
    "renderer.water.white_tier", 1, 0, 1,
    "The white water's tier: 0 the low tier's (the Froude rule and the steep bed's broken share), "
    "1 the top tier's (white where the air goes in, lit as a layer of bubbly water)"};
// R177: the backlit sun's tier (renderer.md, "Foliage lit from both sides", "The backlit sun's
// tier"; docs/experiments/foliage-two-sided-light.md). The top tier traces the ray R164 added from
// the light's side of a backlit sheet; the low tier takes the cache's measure instead.
tunables::Int foliage_backlit_tier{
    "renderer.foliage.backlit_tier", 1, 0, 1,
    "A foliage sheet lit from behind: 1 (the top tier) traces its sun ray from the light's side, "
    "0 asks no ray and takes the sun at the share of the sky the world-space cache measured at "
    "the point (only where the frame reads the cache; elsewhere it traces)"};
// R97: a normal map's variance chain widens the GGX roughness (renderer.md, "Normal filtering").
tunables::Bool material_normal_filter{
    "renderer.material.normal_filter", true,
    "Upload a built normal map's normal-variance chain and widen the GGX roughness by the normal "
    "variation a pixel no longer resolves; false draws every material as before R97 (read at "
    "load)"};
tunables::Float shadow_rest_texels{
    "renderer.shadow.rest_texels", static_cast<f64>(k_shadow_rest_texels), 0.0, 64.0,
    "A cascade past the nearest draws a deformed instance at rest when its reach from the rest "
    "pose is under this many of its texels (R103); 0 poses every cascade"};
// R115 stage 2: the measurement sweep over the sun ray's rules (renderer.md, "Where the resolve's
// time goes").
tunables::Bool shadow_sweep{
    "renderer.shadow.sweep", false,
    "Measurement only: frame f takes the sun ray's rule (f / 8) % 6 — as set, opaque, the proxy "
    "at 0.5, 0.3, 0.2, as set counting the sun ray's work (renderer.md, Where the resolve's time "
    "goes; the proxy's table is baked at load)"};
// R120: opacity micromaps on the alpha-tested clusters' structures (renderer.md, "Opacity
// micromaps"). The budget's default is from the v25 forest's bake (forest-resolve-2026-11-01.md,
// stage 4).
tunables::Bool shadow_micromaps{
    "renderer.shadow.micromaps", true,
    "Bake opacity micromaps for the alpha-tested clusters and attach them to the ray tracing "
    "chain's structures where the device has VK_EXT_opacity_micromap; the picture is the same "
    "at the same chain capacity, and the device's default chain budget grows by their slot cost "
    "so the capacity is the same too. On since R120 batch 53: with the shadow rays' two-state "
    "answer at level 6 the v25 walk's GPU frame went 41.3 to 34.2 ms at 11520x2160, for 715 MB "
    "resident and a bake of about 5 s at load; false is the old picture and cost. Not with the "
    "opaque shadow proxy on (R120; renderer.md, Opacity micromaps; read at load)"};
// R140: the shadow casters in top-level records of their own (renderer.md, "The casters in
// instances of their own").
tunables::Bool rt_caster_instances{
    "renderer.rt.caster_instances", false,
    "With shadow casters on, give each instance's casters a bottom-level structure and a "
    "top-level record of their own, under the caster bit alone, so the camera's rays never enter "
    "them and a caster's record is built as a drawn one's, opaque or with the drawn record's "
    "opacity micromap; the picture's ids are unchanged and the shadows are the micromaps'. Off "
    "by default: at 3840x2160 it gains nothing and costs the top-level build 0.4 ms, the "
    "bounce's rays up to 2.9 ms and 0.65 GB of chain memory; a session at 11520x2160 opts in "
    "(R140; renderer.md, The casters in instances of their own; read when a scene is made)"};
// R293: the primary rays' second look (gfx.md, "The tie rule"; primary-rays-second-look.md).
tunables::Bool trace_tie_scan{
    "renderer.trace.tie_scan", true,
    "With --raster rt, look again over each hit's distance so a tie at equal depth goes to the "
    "larger (pair, triangle), as every rasterizer gives it. Measurement only when false: no "
    "second query, so a tie goes to whichever surface the traversal met first, a wrong tie by "
    "design (R293; docs/experiments/primary-rays-second-look.md; read when a renderer is made)"};
// R321: the sward out of the primary rays (frame-waits-on-the-card.md, "The walk without the
// sward").
tunables::Bool trace_field_out{
    "renderer.trace.field_out", false,
    "Measurement only, a wrong picture by design: with --raster rt, the field kinds (instances "
    "untraced and shadowed at rest: the sward, the litter) are left out of the frame's drawn "
    "structures, so the primary rays and every other ray that reads them pass through where the "
    "sward stands; their casters are kept. What the sward costs the trace (R321; "
    "docs/experiments/frame-waits-on-the-card.md; read when a renderer is made)"};
// R298: how many second looks a frame makes and how many change a pixel.
tunables::Bool trace_tie_count{
    "renderer.trace.tie_count", false,
    "With --raster rt, count per view and frame the hit pixels (each takes the second look), the "
    "pixels the second look changed, and of them those it gave to another triangle of the first "
    "hit's own cluster; logged as ray tie counters when a slot is read again. The picture is the "
    "rule's (R298; primary-rays-second-look.md, Where a tie can exist; read when a renderer is "
    "made)"};
tunables::Bool shadow_micromap_2state{
    "renderer.shadow.micromap_2state", true,
    "With opacity micromaps on, the shadow rays read them two-state "
    "(RAY_FLAG_FORCE_OMM_2_STATE): an unknown micro-triangle is decided by its centre sample in "
    "the traversal and never reaches the mask loop, for a shadow edge at most a micro-triangle "
    "wide; primary rays keep the four states (R120 stage 3; renderer.md, Opacity micromaps; read "
    "at load)"};
tunables::Int micromap_mib{
    "renderer.rt.micromap_mib", 1024, 0, 65536,
    "The opacity micromaps' bake budget in MiB, states, indices and triangle "
    "records together: a level is dropped until it fits (0: no budget)"};
tunables::Float micromap_texels{
    "renderer.rt.micromap_texels", static_cast<f64>(gfx::k_micromap_target_texels), 0.01, 4096.0,
    "The opacity micromaps' level per triangle: the smallest whose micro-triangles cover at most "
    "this many of the mask's level-0 texels (then the level cap)"};
tunables::Int micromap_level{
    "renderer.rt.micromap_level", 6, 0, 12,
    "The opacity micromaps' subdivision level cap (each level is four times "
    "the micro-triangles; at most the device's)"};
tunables::Int micromap_store_min{
    "renderer.rt.micromap_store_min", 0, 0, 1 << 30,
    "The fewest masked triangles whose opacity micromaps are stored under the derived-data root "
    "and read back: a scene with fewer bakes them at load and stores nothing. 0: every scene, "
    "since measured, a read cost a sixth of a bake even at four triangles (R208; renderer.md, The "
    "bake is read back)"};
// R69 stage 1: indirect light from the world-space cache (renderer.md, "Indirect light: the
// world-space cache"; docs/experiments/gi-cache-2026-11-07.md has the numbers the defaults rest
// on).
constexpr const char* k_gi_mode_choices[] = {"off", "sky", "bounce"};
tunables::Enum<GiMode> gi_mode{
    "renderer.gi.mode", GiMode::Off, k_gi_mode_choices,
    "Indirect light: off, the sky's harmonics as before; sky, a world-space cache fed by rays "
    "against the frame's structures, read in their place; bounce, a ray that hits takes the hit's "
    "light too, the sun on its albedo and the cache at its cell. Only with traced shadows "
    "(renderer.md, Indirect light: the world-space "
    "cache; read at load)"};
// 128 MiB is four million cells (R69 stage 4). 32 MiB, a million, was stage 1's: v37's held
// south-lake view holds 384,000 to 414,000 cells, but its buckets fill unevenly, so a million
// turned 2,600 inserts a frame away when held and many more on a turn, and the turn's first frame
// stood 1.68 luma steps from converged against 1.30 with four million (renderer.md, "Stage 4").
tunables::Int gi_cache_mib{
    "renderer.gi.cache_mib", 128, 1, 4096,
    "The world-space cache's size in MiB, made once at load: 32 bytes a cell, a power of two of "
    "cells and a 4-byte key each, and a 64-byte header (renderer.md, Indirect light: the "
    "world-space cache; read at load)"};
// A diagnostic (R331; frame-waits-on-the-card.md §14): the cache made after a pad buffer of this
// many MiB, held as long as the cache, so the cache's device address may move with nothing else of
// it changed (the pages behind an address are never seen). 0, the default, makes none.
tunables::Int gi_cache_pad_mib{
    "renderer.gi.cache_pad_mib", 0, 0, 4096,
    "A diagnostic: a device-local pad of this many MiB made just before the world-space cache and "
    "kept as long as it, which may move the cache's device address; 0 makes none (frame-waits-on-"
    "the-card.md section 14; read at load)"};
// A diagnostic (R343, R359; frame-waits-on-the-card.md §16): where the motion pass is recorded. No
// pass between its places reads what it writes or writes what it reads (scene_renderer.cpp, at the
// motion pass), so the picture is the same bytes; what moves is the screen-sized write the passes
// after it follow.
constexpr const char* k_motion_place_choices[] = {"before_light", "after_light", "after_resolve"};
tunables::Enum<MotionPlace> motion_place{
    "renderer.motion.place", MotionPlace::BeforeLight, k_motion_place_choices,
    "A diagnostic: where the motion pass is recorded. before_light, the frame's order as it was, "
    "after the sky's passes; after_light, after the indirect light's clear, sample and fold passes "
    "(where the bounce's cache runs; elsewhere as before_light); after_resolve, after the resolve "
    "and before the frame's registered passes. Every place draws the same bytes "
    "(frame-waits-on-the-card.md section 16; read at load)"};
// Two million rays: R127's primary trace on the forest is 15.4 ms for 24.9 million at full width,
// so about 1.2 ms of traversal if these cost what those do; one pixel in every stride is sampled.
tunables::Int gi_rays_per_frame{
    "renderer.gi.rays_per_frame", 2000000, 1, 1 << 28,
    "The cache's sample pass: rays a frame over every view, half of them a trickle every cell "
    "keeps and the rest for young cells (renderer.md, Indirect light: the world-space cache; read "
    "at load)"};
// A cell about ten pixels wide at 3840x2160 and 90 degrees (a pixel is 4.1e-4 radians), rounded up
// to the level: 25 mm to 6 m from the eye, 10 cm at 20 m, 40 cm at 100 m, 6.4 m past 800 m.
tunables::Float gi_cell_scale{
    "renderer.gi.cell_scale", 0.004, 0.0001, 1.0,
    "The cache's cell size per metre of distance from the eye, rounded up to a level of 25 mm "
    "times a power of two up to 6.4 m (renderer.md, Indirect light: the world-space cache; read "
    "at load)"};
// Rounded rocks and trunks drew the cells a block at a time where the dominant axis of their
// normals changed (R69 stage 2): the read takes the next face's cells too near a face's edge.
tunables::Bool gi_face_blend{
    "renderer.gi.face_blend", true,
    "The cache's read blends the next face's cells where the normal is near a face's edge, so a "
    "rounded surface does not step between faces (renderer.md, Indirect light: the world-space "
    "cache; read at load)"};
// Stage 2's levers (R69; renderer.md, "Indirect light: the world-space cache", "Stage 2"), each a
// knob so it can be judged against the stage before it: 1, 0, false and false are stage 1's read.
tunables::Int gi_confident{
    "renderer.gi.confident", 255, 1, 255,
    "The samples at which a cache cell is read whole; below it the read takes the cell by samples "
    "over this and the rest from the coarser levels of the ladder (255 since stage 5, the "
    "history's length: a mean of fewer arriving is what read as the light filling in) "
    "(renderer.md, Indirect light, Stage 5; read at load)"};
tunables::Int gi_evict_age{
    "renderer.gi.evict_age", 16, 0, 31,
    "Frames without a sample after which a cache cell whose bucket turned an insert away is freed "
    "(0: only by the 240-frame age, as stage 1) (renderer.md, Indirect light: the world-space "
    "cache; read at load)"};
tunables::Bool gi_young_rays{
    "renderer.gi.young_rays", true,
    "Half the cache's rays are a trickle every cell keeps and half go to pixels whose cell is "
    "young "
    "(false: every ray a stride pixel's, as stage 1) (renderer.md, Indirect light: the world-space "
    "cache; read at load)"};
tunables::Bool gi_hit_fallback{
    "renderer.gi.hit_fallback", true,
    "Where the levels of the cache a bounce's hit reads hold a handful of samples or none, it "
    "takes the sky's harmonics times the ray's openness in proportion (false: nothing in its "
    "place; the levels read are the same, and renderer.gi.hit_two_levels says how many) "
    "(renderer.md, Indirect light: the world-space cache; read at load)"};
// **Stage 6** (R69; renderer.md, "Indirect light", "Stage 6"): the lever and the diagnostic.
tunables::Bool gi_reveal{
    "renderer.gi.reveal", true,
    "A level of the cache's ladder that is not yet read whole by its samples is taken by what its "
    "difference from the next level up shows beyond their samples' noise, so a crown's shade is "
    "shown in its first frames in place of the coarser level's flatter light (false: by its "
    "samples alone, as stage 5) (renderer.md, Indirect light, Stage 6; read at load)"};
tunables::Int gi_show_level{
    "renderer.gi.show_level", -1, -1, 3,
    "A diagnostic: the resolve's read of the cache takes one level of the ladder whole, the "
    "surface's own plus this many, with the cache filled as ever (-1: the walk) (renderer.md, "
    "Indirect light, Stage 6; read at load)"};
// **R171** (renderer.md, "Indirect light", "R171: the grain on a plain wall"): the read's
// shrinkage by the cells' measured spreads. Off: it costs 0.5 ms indoors and 0.9 ms on an open lane
// at 3840 x 2160 for six-tenths of the grain indoors. The fold measures the spread either way.
tunables::Bool gi_spread{
    "renderer.gi.spread", false,
    "The cache's read is compared with the ladder's last level by the cells' measured spreads and "
    "shows the coarser light wherever the two agree within that noise, so a plain wall lit through "
    "an opening is not grained by its cells' heavy samples (false: the walk's answer as stage 8 "
    "left it) (renderer.md, Indirect light, R171: the grain on a plain wall; read at load)"};
// **R171's third leg** (renderer.md, "Indirect light", "R171: a cell's memory by its own spread").
// The fourth leg ("R171: the memory made right") mended the half's rounding, the blobs and the
// small change that trailed at their causes and turned it on; batch 67's fixes turned it off ("Off
// again: the pre-roll's promise": the long mean kept the pre-roll's and the first frames' unsettled
// samples). The fifth leg answered that in part — a fold of a cold frame's steps and of the frames
// just after it holds every count at today's history (`gfx::k_gi_step_hold`), which brings a cut's
// frames within today's history's floor — and passed the pre-roll's case with it on only by
// holding it to that floor. **Off** still, after the sixth leg (renderer.md, "R171: the cases,
// each by its cause"): the pre-roll's case is main's again, twice the run's own floor, and with
// the memory on a cut's furthest frame stands 2.65 of them; three of the cache's cases fail on
// main's own code where that leg ran them, so a defaults-on tree could not be shown clean; and
// under the memory the rounded rock's case lost its margin in two msvc-release runs of three.
tunables::Bool gi_memory{
    "renderer.gi.memory", false,
    "A face's cache cell remembers up to sixteen times today's history while its light holds "
    "still, "
    "and goes back to today's at once when its long mean leaves the band its measured spread "
    "predicts, or a coarser cell of its ladder's does (false: today's history, as stage 8 left it) "
    "(renderer.md, Indirect light, R171: a cell's memory by its own spread; read at load)"};
// **R171's fifth leg** (renderer.md, "Indirect light", "R171: where a dark room's light comes
// from"): the guide. Built, measured and **off**. The sixth leg ("R171: the cases, each by its
// cause") found none of the cases the fifth saw fail to be the guide's, trained it by degrees
// (`gfx::gi_guide_alpha`) and left it off for two things: the three cases that fail on main's own
// code, without which no run shows it clean, and a guided wall that stands 0.5 % under the cosine
// rays' under the sky alone, which the weight's arithmetic does not allow and is not explained.
tunables::Bool gi_guide{
    "renderer.gi.guide", false,
    "The cache's samples learn where a coarse cell's light comes from and half of them are drawn "
    "there, each weighted by its lobe's density over the mixture's, so a room lit through an "
    "opening is not sampled by a few heavy rays among many dark ones (false: every sample is a "
    "cosine ray, as stage 8 left it, and the cache's buffer has no guides behind its cells) "
    "(renderer.md, Indirect light, R171: where a dark room's light comes from; read at load)"};
// **Stage 7** (R69; renderer.md, "Indirect light", "Stage 7"): a crown's shade as a prior.
tunables::Bool gi_crown_prior{
    "renderer.gi.crown_prior", true,
    "Foliage on a mesh with a crown is lit through its tree's own shade as a prior: the cache "
    "holds its light over the fraction the tree's own leaves let through, in cells of no face, "
    "and a foliage pixel reads one coarse level times its own prior (false: foliage is read as "
    "everything else, as stage 6) (renderer.md, Indirect light, Stage 7; read at load)"};
tunables::Float gi_far_lift{
    "renderer.gi.far_lift", 0.0, 0.0, 1.0,
    "How far a coarse cache cell's read (1.6 m and up, past 400 m) is lifted towards the sky's "
    "harmonics, a third a level past the fifth: a crown's lit and shaded leaves the eye cannot "
    "resolve there (renderer.md, Indirect light: the world-space cache; read at load)"};
// **Stage 4: the light round the eye** (R69; renderer.md, "Indirect light", "Stage 4";
// docs/experiments/gi-cache-2026-11-07.md has the costs and the curves the defaults rest on). A
// caster volume round the eye puts the geometry within this many metres into the frame's ray
// tracing structures whatever the frustum, so the cache's rays meet the forest behind the eye; 0
// is no volume, the structures the frame's frustum and lights alone ask for. On since stage 5,
// whose ladder is what made the samples below show: 48 m and 65,536 were stage 4's measured
// setting. **24 m since stage 8**: on the forest the ring from 24 to 48 m behind the eye is
// swaying trees, 9,300 clusters the chain instantiates every frame for 0.2 ms, and what a turn
// shows of a tree that far is held by the ladder and the crown's prior without them (renderer.md,
// "Stage 8").
tunables::Float gi_shell_m{
    "renderer.gi.shell_m", 24.0, 0.0, 1024.0,
    "Metres round the eye whose geometry the frame's ray tracing structures hold as casters "
    "whatever the frustum, for the cache's rays, where the cache is on (0: none) (renderer.md, "
    "Indirect light, Stage 4; read at load)"};
// Directions a view samples from its eye over the whole sphere a frame, each a stride pixel's
// sample of the surface it meets, added to the three levels above that surface's own (the
// arithmetic is renderer.md's, "Stage 5": the coarsest of them warm over the whole sphere in a
// few frames, the one below it in under two seconds).
tunables::Int gi_shell_rays{
    "renderer.gi.shell_rays", 65536, 0, 1 << 22,
    "Directions over the sphere round each view's eye the cache samples a frame, two rays each out "
    "of the young half of renderer.gi.rays_per_frame (0: none) (renderer.md, Indirect light, "
    "Stage 4; read at load)"};
// **Stage 8** (R69; renderer.md, "Indirect light", "Stage 8"): two stated levers on what a
// direction round the eye stops at, both off. The directions' cost was where they were
// dispatched, not what they traced (`renderer.gi.shell_first` below), and with that mended
// neither lever buys what it gives up: a direction kept at the eye's ray while its cells are
// whole samples the sphere less (the still picture's floor moves under the box's turn), and a
// ray stopped at the volume's reach no longer warms what the sun's sweep holds past it (the
// stand of trees at 16 m stands two steps further off on a turn's first frame).
tunables::Int gi_shell_refresh{
    "renderer.gi.shell_refresh", 1, 0, 255,
    "Frames between the bounces of a direction round the eye whose surface's cells are already "
    "whole: between them it stops at the eye's ray and stamps its cells (1: a bounce every frame; "
    "0: never) (renderer.md, Indirect light, Stage 8; read at load)"};
// A measurement (R431; frame-waits-on-the-card.md §20): the sample pass timed with its terms out,
// which says what part of its program the card waits in. The word is the sample pipeline's
// specialization constant and no other's; 0 gives the pipeline no value at all.
tunables::Int gi_diagnose{
    "renderer.gi.diagnose", 0, 0, static_cast<i64>(gfx::k_gi_diagnose_all),
    "Measurement only, a wrong picture by design: terms out of the cache's sample pass, added: 1 "
    "everything after the ray, 2 the hit's material, 4 the sun's ray at the hit, 8 the hit's read "
    "of the cache, 16 the samples round the eye; 1 to 8 act under renderer.gi.mode=bounce; 0, the "
    "default, none (frame-waits-on-the-card.md section 20; read at load)"};
tunables::Bool gi_hit_read_one{
    "renderer.gi.hit_read_one", false,
    "A bounce's hit reads the world-space cache by one probe a level, its cell and face drawn at "
    "random by the weights the full read blends with, instead of eight cells a face a level: fewer "
    "dependent reads for a biased light, a look against its cost: a cell with few samples sends "
    "more of its share to the coarser cells than the full read does; acts under "
    "renderer.gi.mode=bounce (renderer.md, Indirect light; read at load)"};
tunables::Bool gi_hit_sky_ray{
    "renderer.gi.hit_sky_ray", false,
    "A bounce's hit whose cache cells hold too little light casts one ray more, which brings the "
    "sky along it where nothing stands before it and nothing where something does, instead of the "
    "sky's harmonics by the length of the ray that met the hit; the rays are outside "
    "renderer.gi.rays_per_frame and counted in the frame's record (gi_sky_rays); acts under "
    "renderer.gi.mode=bounce with renderer.gi.hit_fallback, in a scene that names a sky "
    "(renderer.md, Indirect light, A hit that asks the sky; read at load)"};
tunables::Bool gi_hit_coarse_start{
    "renderer.gi.hit_coarse_start", false,
    "A bounce's hit reads the world-space cache from the coarsest level whose cell is no wider "
    "than "
    "a quarter of the ray that met it, not from the hit's own level: fewer reads of wider cells, "
    "which carry light further through walls; not judged by the leak and dark-room cases, and no "
    "default before it is; acts under renderer.gi.mode=bounce (renderer.md, Indirect light; read "
    "at load)"};
tunables::Bool gi_hit_two_levels{
    "renderer.gi.hit_two_levels", false,
    "A bounce's hit reads the world-space cache at its own level and the next one up alone, as "
    "stage 1 did, instead of up to three coarser: a hit whose cells are empty finds less of the "
    "light a coarse cell holds. For comparisons: with renderer.gi.hit_fallback=false beside it a "
    "hit is stage 1's; a hit on foliage reads two levels either way; acts under "
    "renderer.gi.mode=bounce (renderer.md, Indirect light; read at load)"};
tunables::Bool reconstruction_inputs{
    "renderer.reconstruction.inputs", false,
    "Draw every frame at a sub-pixel offset (Halton 2,3 over eight frames), write the motion "
    "pass's "
    "vectors and keep last frame's views, visibility buffer and deformed positions: what sampling "
    "over time reads, with nothing reading it yet (false: none of it exists and the frame is "
    "unchanged to the byte) (ADR-0064; renderer.md, Sampling over time: the inputs; read at load)"};
// **White balance** (R391; white_balance_pass.h; renderer.md, "White balance";
// docs/experiments/chromatic-adaptation-grounding.md). What a run may say: `gfx::DisplayWhite`'s
// six in their order, then `scene`, the default, which leaves the white to the scene file (R400).
// A choice of its own, so that `off` is a run's word against a scene that names a white.
enum class RunWhite : u8 { Off = 0, Sky, D50, D55, D65, A, Scene };
static_assert(static_cast<u8>(RunWhite::Off) == static_cast<u8>(gfx::DisplayWhite::Off) &&
                  static_cast<u8>(RunWhite::A) == static_cast<u8>(gfx::DisplayWhite::A),
              "a run's white is gfx::DisplayWhite's, by number");
constexpr const char* k_display_white_choices[] = {"off", "sky", "d50", "d55", "d65", "a", "scene"};
tunables::Enum<RunWhite> display_white{
    "renderer.display.white", RunWhite::Scene, k_display_white_choices,
    "White balance: take the scene's white to the display's D65 by linear Bradford before the "
    "display's curve. scene, the white the scene file names, and nothing where it names none (no "
    "pass, the frame to the byte); off, nothing, whatever the scene names; sky, the sky's light on "
    "an up-facing white card at the eye, every frame; d50, d55, d65, a, that CIE illuminant "
    "(renderer.md, White balance; read at load)"};
tunables::Float display_white_degree{
    "renderer.display.white_degree", 1.0, 0.0, 1.0,
    "The degree of adaptation D of the white renderer.display.white names: 1 discounts the white "
    "completely, as a camera's white balance does; 0 not at all. Not read under scene, whose white "
    "brings its own degree (read at load)"};
// **Glare** (R473; glare_pass.h; renderer.md, "Glare"; docs/experiments/glare-grounding.md).
// Indexed by `Glare`.
constexpr const char* k_glare_choices[] = {"off", "lens"};
tunables::Enum<Glare> display_glare{
    "renderer.display.glare", Glare::Off, k_glare_choices,
    "Spread the finished picture's light before the display's curve, every pixel's by the same "
    "share and with no threshold: off, nothing (no pass, the frame to the byte); lens, as the "
    "surfaces of a camera's lens scatter it (renderer.md, Glare; read at load)"};
tunables::Int display_glare_surfaces{
    "renderer.display.glare_surfaces", 12, 0, 40,
    "The lens's surfaces under renderer.display.glare=lens, two for each element: each scatters "
    "0.18 % of the light that meets it, so 12, the median of the lenses the law was measured on, "
    "scatter 2.1 % (glare-grounding.md; read at load)"};
// The edge filter (R478; edge_filter_pass.h; docs/experiments/one-frame-edge-filter.md).
tunables::Bool edge_filter{
    "renderer.edge_filter", false,
    "Smooth the staircase of silhouettes, leaves' cut outlines and creases in one frame: the edges "
    "are found in the visibility buffer and mixed in the output encode, and nothing inside one "
    "triangle is touched, so text and texture stay as drawn (false: no pass, the frame to the "
    "byte). Stands aside under renderer.reconstruction.accumulation and a reconstruction provider, "
    "and on --raster direct (renderer.md, The edge filter; read at load)"};
// **The look** (R472; gfx/look.h; renderer.md, "The look"): whether a run draws one. The numbers are
// the scene's and data, so there is no tunable for them.
enum class RunLook : u8 { Off = 0, On, Scene };
constexpr const char* k_display_look_choices[] = {"off", "on", "scene"};
tunables::Enum<RunLook> display_look{
    "renderer.display.look", RunLook::Scene, k_display_look_choices,
    "The look: a toe, a contrast and a shoulder on a colour's largest channel, and a bright "
    "colour's way to white at constant hue, in place of the per-channel shoulder. scene, the look "
    "the scene file names, and nothing where it names none (no linear image, the frame to the "
    "byte); off, none, whatever the scene names; on, the scene's, or the default numbers where it "
    "names none (renderer.md, The look; read at load)"};
// The engine's own accumulation (accumulation_pass.h; renderer.md, "Sampling over time: the
// accumulation"; R158). Indexed by `Accumulation`.
constexpr const char* k_accumulation_choices[] = {"off", "on", "mean"};
tunables::Enum<Accumulation> reconstruction_accumulation{
    "renderer.reconstruction.accumulation", Accumulation::Off, k_accumulation_choices,
    "The engine's own accumulation at native resolution: off, the frame as drawn, to the byte; on, "
    "each frame blended into the frames before it, looked up by the motion pass's vectors, held to "
    "last frame's visibility buffer and clipped to the pixel's neighbourhood; mean, the plain mean "
    "of the frames since the last reset at the pixel's own place, which after one cycle of offsets "
    "is a function of the scene (a capture draws one cycle). Turns the inputs on; a frame drawn "
    "with it is a reconstructed frame and its record has no cost. Where the device has no memory "
    "for it, at the load or at a resize, on falls to off for the session with a warning in the "
    "log, and mean fails (ADR-0064; renderer.md, Sampling over time: the accumulation; read at "
    "load)"};
// R495 (renderer.md, "The budget asked first"). Chosen, not measured: one block of the device
// allocator's, which takes a large heap's memory 256 MiB at a time, so the next small buffer may
// want that much at once.
tunables::Int reconstruction_accumulation_reserve_mib{
    "renderer.reconstruction.accumulation_reserve_mib", 256, 0, 65536,
    "MiB of the card's memory budget that must be left beside the accumulation for it to be made, "
    "at the load, at a resize to a larger target and at a switch on: with less, on falls to off as "
    "where the device refuses it, with nothing made. A chosen number. 0 asks for the "
    "accumulation's own bytes alone. Nothing where the device reports no budget (renderer.md, The "
    "budget asked first; read at load)"};
tunables::Int reconstruction_phases{
    "renderer.reconstruction.phases", 16, 1, 64,
    "The sub-pixel offsets a cycle holds under the accumulation, Halton(2,3)'s first of them (the "
    "inputs alone keep eight) (renderer.md, Sampling over time: the accumulation; read at load)"};
tunables::Float reconstruction_weight{
    "renderer.reconstruction.weight", 0.1, 0.01, 1.0,
    "A new frame's share of an accumulated pixel once its history is longer than one over this; "
    "before that every frame since the reset weighs alike (renderer.md, Sampling over time: the "
    "accumulation; read at load)"};
tunables::Float reconstruction_clip_still{
    "renderer.reconstruction.clip_still", 0.0, 0.0, 64.0,
    "The colour clip's width for a pixel whose surface moved no further across the picture than "
    "renderer.reconstruction.motion_match, in standard deviations of its 3x3 round the mean; 0, "
    "the default: no clip there (at 3 a still crown stands 10.6 codes from its reference where "
    "it stands 6.2 without) (renderer.md, Sampling over time: the accumulation; read at load)"};
tunables::Float reconstruction_clip_moving{
    "renderer.reconstruction.clip_moving", 1.25, 0.0, 64.0,
    "The colour clip's width for a pixel whose surface moved further than "
    "renderer.reconstruction.motion_match since the last frame; 0: no clip (renderer.md, Sampling "
    "over time: the accumulation; read at load)"};
tunables::Float reconstruction_motion_match{
    "renderer.reconstruction.motion_match", 0.25, 0.0, 8.0,
    "Pixels a frame: a history tap whose surface was moving last frame within this of the pixel's "
    "motion now is taken as the pixel's own without asking what it names (a held view, a pan, a "
    "sway under it uncover nothing); past it the names decide; 0: the names always decide "
    "(renderer.md, Sampling over time: the accumulation; read at load)"};
// R158 leg 3. Indexed by the accumulation pass's `k_accumulate_filter_*`.
enum class HistoryFilter : u32 { Bilinear = 0, CatmullRom = 1 };
constexpr const char* k_history_filter_choices[] = {"bilinear", "catmull_rom"};
tunables::Enum<HistoryFilter> reconstruction_history_filter{
    "renderer.reconstruction.history_filter", HistoryFilter::CatmullRom, k_history_filter_choices,
    "How the accumulation reads its history between texels: catmull_rom, the default, the 4x4 "
    "round it where the four nearest all held, held between those four; bilinear, the four alone, "
    "which softens what moves by fractions of a pixel over the blend's length (renderer.md, "
    "Sampling over time: the accumulation; read at load)"};
tunables::Float reconstruction_reactive_weight{
    "renderer.reconstruction.reactive_weight", 0.25, 0.01, 1.0,
    "The least share of the new frame a reactive pixel takes under the accumulation: one whose "
    "material is water, whose colour is its reflection's and what it refracts as much as its "
    "surface's; such a pixel is also always clipped (renderer.md, Sampling over time: the "
    "accumulation; read at load)"};
// A reconstruction provider by name (R159; reconstruction.h).
tunables::String reconstruction_provider{
    "renderer.reconstruction.provider", "",
    "A reconstruction provider registered by name (reconstruction.h): null, the built-in one that "
    "hands the frame on, or one a host's capability registered; empty, the default, is the "
    "engine's own accumulation when renderer.reconstruction.accumulation is on, and engine names "
    "it outright. A frame drawn through any is a reconstructed frame (ADR-0064; renderer.md, "
    "Sampling over time: a reconstruction provider; read at load)",
    31};
// The cross-fade's screen door turned with the phase (R158 leg 3; alpha_mask.slang, `fade_keeps`).
tunables::Bool reconstruction_fade_turn{
    "renderer.reconstruction.fade_turn", true,
    "Under the accumulation, turn the cross-fade's per-pixel threshold by 1/n of its range at each "
    "of the cycle's n phases, so a pixel in a fade band is kept in its band's share of the frames "
    "and the two levels blend; false: the screen door is the pixel's alone and is never blended "
    "(renderer.md, Sampling over time: the accumulation; read at load)"};
// What a streamed world's layout change costs the history (R194 leg 2; renderer.md, "What a layout
// change costs the accumulation").
tunables::Bool reconstruction_layout_follow{
    "renderer.reconstruction.layout_follow", true,
    "On a frame whose streamed tables wrote some instance slots and no more, hold only those "
    "slots' instances to their depth and keep every other instance's vectors, names and deform "
    "inputs; false: every pixel of such a frame is held to its depth, as R194's first leg did (a "
    "measurement's other side) (renderer.md, What a layout change costs the accumulation; read at "
    "load)"};
tunables::Bool reconstruction_census{
    "renderer.reconstruction.census", false,
    "Under the accumulation, count per frame the pixels that had a history, took one, took one "
    "with "
    "their vectors trusted, and were of an instance new to its slot, into the frame record's "
    "history_* fields; a measurement's switch, which costs the pass milliseconds at 4K "
    "(renderer.md, "
    "What a layout change costs the accumulation; read at load)"};
// What a pixel does whose light changed over a still surface (R272; renderer.md, "Light that moves
// over a still surface"). Indexed by the accumulation pass's `k_accumulate_light_*`.
enum class LightFollow : u32 { Off = 0, Clip = 1, Cut = 2 };
constexpr const char* k_light_follow_choices[] = {"off", "clip", "cut"};
tunables::Enum<LightFollow> reconstruction_light_follow{
    "renderer.reconstruction.light_follow", LightFollow::Off, k_light_follow_choices,
    "Under the accumulation, where a pixel's surface is the one it was last frame, rigid and still, "
    "and last frame's sample there lies outside this frame's 3x3 by more than "
    "renderer.reconstruction.light_margin (a shadow swept over it): clip, its history is clipped "
    "as a moving pixel's is; cut, this frame's sample stands alone; off, the default, the history "
    "is kept and the light follows over the blend's length. Only on frames where something that "
    "casts can move (a deformed-vertex pool, an instance the host moved); keeps 8 bytes a pixel "
    "(renderer.md, Light that moves over a still surface; read at load)"};
tunables::Float reconstruction_light_margin{
    "renderer.reconstruction.light_margin", 0.25, 0.0, 4.0,
    "The light witness's slack: last frame's sample must lie outside this frame's 3x3 by more "
    "than this share of the brighter of the two (renderer.md, Light that moves over a still "
    "surface; read at load)"};
// R317 (docs/experiments/light-in-the-sward.md): the second witness, which thin moving shadows (a
// sward's blades' on the soil) do not slip past, because it holds a sample to the pixel's own
// samples over time and not to this frame's 3x3.
tunables::Float reconstruction_light_moments{
    "renderer.reconstruction.light_moments", 0.0, 0.0, 16.0,
    "Under the accumulation, where a pixel's surface is the one it was last frame and still on the "
    "screen, rigid and never moved by the host: keep the mean and spread of its own samples over "
    "time, and where two frames running stray the same way from the mean by more than this many "
    "standard deviations (and by more than renderer.reconstruction.light_margin of the brighter), "
    "start its history again from this "
    "frame's sample; 0, the default: off. Only on frames where something that casts can move; "
    "keeps 8 bytes a pixel (renderer.md, Light that moves over a still surface; read at load)"};
// R317's second leg (docs/experiments/light-in-the-sward.md, "Where the witnesses stop"): which
// test refused a soil pixel, drawn, so a capture counts them by colour.
tunables::Bool reconstruction_witness_view{
    "renderer.reconstruction.witness_view", false,
    "A measurement, not a picture: under the accumulation, draw each pixel of a terrain level's "
    "ground as the colour of where the light's witnesses' still test stopped (red: neither witness "
    "asks this frame; green: no names, a fresh slot or no vector; blue: deformed, a terrain whose "
    "levels moved this frame included; yellow: another instance there last frame; magenta: moved "
    "past the match or by the host; cyan: asked; white: taken) and every other pixel black. Off by "
    "default (light-in-the-sward.md; read at load)"};
// R342 (docs/experiments/frame-waits-on-the-card.md, section 15): where a slow accumulate frame's
// time goes, by a zone that holds a wait before the pass's work whole whatever its length.
tunables::Int reconstruction_accumulate_head_rows{
    "renderer.reconstruction.accumulate_head_rows", 0, 0, 1024,
    "A measurement, not a picture: under the accumulation, time each view's first this many rows "
    "of workgroups (eight pixels a row) as the zone `accumulate head` and the rest as "
    "`accumulate`, so a wait that comes before the pass's work lands in the head whatever its "
    "length and work spread over the pass lands in it by its share; the picture is the same to "
    "the byte. 0: one dispatch a view and one zone, as without it (frame-waits-on-the-card.md, "
    "section 15; read at load)"};
tunables::Bool gi_shell_clip{
    "renderer.gi.shell_clip", false,
    "The rays the cache traces from the eye stop at renderer.gi.shell_m, the reach of the volume "
    "that holds the geometry round the eye (false: they run to the scene's end) (renderer.md, "
    "Indirect light, Stage 8; read at load)"};
tunables::Bool gi_tile_windows{
    "renderer.gi.tile_windows", false,
    "The bounce's sample pass takes the picture's windows in blocks of 4 by 8, a wave a block, "
    "instead of along a row: the same samples, nearer each other, but for the ones the threads' "
    "order picks where the young half of the rays runs out or a bucket or a guide's probe is full "
    "(renderer.md, Indirect light, The windows in blocks; read at load)"};
tunables::Bool gi_split{
    "renderer.gi.split", false,
    "The bounce's sample pass stops at each ray's hit and lists it, and a second pass, a thread a "
    "hit, lights them, instead of one program that does both: less time where many rays escape and "
    "more where nearly all hit; acts under renderer.gi.mode=bounce, and is refused above 4193216 "
    "renderer.gi.rays_per_frame or 65536 renderer.gi.shell_rays (renderer.md, Indirect light, The "
    "bounce in two passes; read at load)"};
tunables::Bool gi_shell_first{
    "renderer.gi.shell_first", true,
    "The directions round the eye are the sample pass's first threads, so their long rays run "
    "beside the pixels' samples (false: its last, as stage 4, where the pass waited for the "
    "slowest of them) (renderer.md, Indirect light, Stage 8; read at load)"};
// **Stage 5: the pre-roll** (gi_preroll.h; renderer.md, "Indirect light", "Stage 5"). Thirty-two
// steps: the trickle samples one pixel in nine at 3840x2160, so nine steps reach every pixel once
// and thirty-two give a cell ten pixels wide about 350 samples, past `renderer.gi.confident`, and
// the bounce thirty-two rounds of its own light (sixteen left the box's first frame at 2.3 floors
// from its long-held picture); the experiment page has what they cost the first frame.
tunables::Int gi_preroll{
    "renderer.gi.preroll", 32, 0, 64,
    "Sample and fold pairs the cache records before a cold frame's own — its first frame, and one "
    "whose eye jumped (renderer.gi.cut_m) — so the picture after a load or a cut is already lit "
    "(0: none, the cache fills in view) (renderer.md, Indirect light, Stage 5; read at load)"};
tunables::Float gi_cut_m{
    "renderer.gi.cut_m", 8.0, 0.0, 100000.0,
    "Metres the eye moves between two frames past which the second starts cold and pre-rolls the "
    "cache: a cut, a teleport, fast travel (0: never) (renderer.md, Indirect light, Stage 5; read "
    "at load)"};
// One log line a frame of the cache's counts (R69 stage 2): how a walk fills it is read from them.
tunables::Bool gi_log{
    "renderer.gi.log", false,
    "Log the world-space cache's counts every frame: rays, samples and young ones, dropped "
    "inserts, cells held and young, cells freed (renderer.md, Indirect light: the world-space "
    "cache; read at load)"};
tunables::Bool shadow_hybrid_fit{
    "renderer.shadow.hybrid_fit", false,
    "Under the hybrid, fit the cascades from the ray distance out rather than from the near plane "
    "(R103; renderer.md, Rays near, maps far)"};
tunables::Bool shadow_cascade_volume{
    "renderer.shadow.cascade_volume", true,
    "A cascade draws only the casters inside some view's frustum swept towards the light, widened "
    "by its filter's texels; false draws its whole box (R49; renderer.md, Cascaded shadow maps)"};
tunables::Bool shadow_sweep_ground{
    "renderer.shadow.sweep_ground", false,
    "The sun's sweep for casters outside the frustum, and the cascades' fit, reach the world's "
    "tiles and far ground drawn round the eye; false stops them at the bounds of what the scene "
    "was loaded with (R436; renderer.md, Ray-traced; read at load)"};

// ---- R139: the sun's masks by region and by distance (renderer.md, "The sun's masks by region
// and by distance"). Off by default: the sides return the milliseconds and move crown-sized
// blocks of shade, the grounded distance moves almost nothing and returns nothing (the page).
tunables::Float shadow_solid_far{
    "renderer.shadow.solid_far", 0.0, 0.0, 1000.0,
    "The sun's ray takes its casters as opaque from a receiver whose pixel covers this many of the "
    "sun's penumbrae under a canopy renderer.shadow.canopy_m up; 0 never (renderer.md, The sun's "
    "masks by region and by distance)"};
tunables::Float shadow_canopy_m{
    "renderer.shadow.canopy_m", 10.0, 0.0, 1000.0,
    "The canopy's height over its receivers, metres, for renderer.shadow.solid_far: a leaf's "
    "shadow is blurred over this times the sun's 9.3 mrad"};
tunables::Float shadow_solid_sides{
    "renderer.shadow.solid_sides", -1.0, -1.0, 100000.0,
    "In the side columns (renderer.resolve.half_rate_sides' columns where the half pass has any, "
    "else the frame's outer thirds) the sun's ray takes its casters as opaque from a receiver this "
    "many metres from the eye; 0 everywhere in the sides, negative never (renderer.md, The sun's "
    "masks by region and by distance)"};
enum class SunRegionChoice : u32 { AsSet, None, Sides, Far, Both, Cycle };
constexpr const char* k_sun_region_choices[] = {"as_set", "none", "sides", "far", "both", "cycle"};
tunables::Enum<SunRegionChoice> shadow_region_rule{
    "renderer.shadow.region_rule", SunRegionChoice::AsSet, k_sun_region_choices,
    "Measurement only: the sun's solid-caster regions this frame takes - as set, none, the sides "
    "alone, the distance alone, both; cycle: frame f takes (f / 8) % 4 of none, sides, far, both "
    "(renderer.md, The sun's masks by region and by distance)"};

tunables::Bool water_wet_film{
    "renderer.water.wet_film", true,
    "Measurement only: false draws the wet ground's darkening and damp roughness without the film "
    "that stands on saturated ground (its roughness and its reflection), so a check can tell what "
    "the film adds (water.md, The shore)"};

enum class WaterBanksChoice : u32 { On, Off, Cycle };
constexpr const char* k_water_banks_choices[] = {"on", "off", "cycle"};
tunables::Enum<WaterBanksChoice> water_banks{
    "renderer.water.banks", WaterBanksChoice::On, k_water_banks_choices,
    "Measurement only: off skips the channels' banks in the resolve (no bank wets the ground); "
    "cycle: frame f walks them when (f / 8) % 2 is 0, so one flight pairs the two (water.md, "
    "The banks)"};

}  // namespace

bool water_wet_film_tunable() noexcept { return water_wet_film.get(); }
bool water_banks_tunable(u64 frame_index) noexcept {
  const WaterBanksChoice choice = water_banks.get();
  if (choice == WaterBanksChoice::Cycle) return (frame_index / 8u) % 2u == 0u;
  return choice == WaterBanksChoice::On;
}
u32 wet_ground_flags(u64 frame_index) noexcept {
  return (water_wet_film_tunable() ? 0u : gfx::k_shadow_wet_film_off) |
         (water_banks_tunable(frame_index) ? 0u : gfx::k_shadow_wet_banks_off);
}

SunRegionRule sun_region_rule(u64 frame_index) noexcept {
  SunRegionRule set;
  set.far_factor = static_cast<f32>(shadow_solid_far.get());
  set.canopy_m = static_cast<f32>(shadow_canopy_m.get());
  set.side_m = static_cast<f32>(shadow_solid_sides.get());
  SunRegionChoice choice = shadow_region_rule.get();
  if (choice == SunRegionChoice::AsSet) return set;
  if (choice == SunRegionChoice::Cycle) {
    choice = static_cast<SunRegionChoice>(
        1u + static_cast<u32>((frame_index / gfx::k_resolve_stops) % k_sun_region_sweeps));
  }
  SunRegionRule out = set;
  if (choice == SunRegionChoice::None || choice == SunRegionChoice::Far) out.side_m = -1.0f;
  if (choice == SunRegionChoice::None || choice == SunRegionChoice::Sides) out.far_factor = 0.0f;
  return out;
}

bool shadow_opaque_rays_tunable() noexcept { return shadow_opaque_rays.get(); }
f32 shadow_light_tolerance_tunable() noexcept {
  return static_cast<f32>(shadow_light_tolerance.get());
}
u32 shadow_light_cap_tunable() noexcept {
  return static_cast<u32>(shadow_light_rays.get()) |
         (static_cast<u32>(shadow_light_cap_fill.get()) << gfx::k_light_cap_fill_shift);
}
f32 shadow_light_cap_share_tunable() noexcept {
  return static_cast<f32>(shadow_light_cap_share.get());
}
bool shadow_light_cap_compiled(u64 fires, u64 lamps, bool props_light) noexcept {
  const u64 rays = static_cast<u64>(shadow_light_rays.get());
  return rays != 0 && (props_light || k_light_cap_leading + fires + lamps > rays);
}
HitLamps hit_lamps_tunable() noexcept { return lights_hits.get(); }
bool hit_lamps_compiled(bool traced, u64 fires, u64 lamps, bool props_light) noexcept {
  return traced && lights_hits.get() != HitLamps::Off && (props_light || fires + lamps > 0);
}
u32 water_white_tier_tunable() noexcept { return static_cast<u32>(water_white_tier.get()); }
u32 foliage_backlit_tier_tunable() noexcept { return static_cast<u32>(foliage_backlit_tier.get()); }
f32 half_rate_sides_tunable(u64 frame_index) noexcept {
  const f32 as_set = static_cast<f32>(resolve_half_rate_sides.get());
  if (!resolve_half_rate_sweep.get()) return as_set;
  switch ((frame_index / gfx::k_resolve_stops) % k_half_rate_sweeps) {
    case 0: return 0.0f;
    case 1: return as_set;
    default: return 0.5f;
  }
}
bool half_rate_centre_tunable() noexcept { return resolve_half_rate_centre.get(); }

u32 resolve_diagnose_tunable() noexcept { return static_cast<u32>(resolve_diagnose.get()); }
bool resolve_sweep_tunable() noexcept { return resolve_sweep.get() != 0; }
u32 resolve_sweep_word(u64 frame_index) noexcept {
  const i64 choice = resolve_sweep.get();
  if (choice == 0) return 0u;
  if (choice < 0) return gfx::k_resolve_sweep_terms[static_cast<u64>(-choice) - 1u];
  const u64 step =
      (frame_index / static_cast<u64>(choice)) % (gfx::k_resolve_sweep_term_count + 1u);
  return step == 0u ? 0u : gfx::k_resolve_sweep_terms[step - 1u];
}
u32 resolve_stop_word(u64 frame_index) noexcept {
  // R329: the two bits above 26 ride the run-time word at 3 and 4 (`gfx::resolve_sweep_pack`).
  return resolve_stop_tunable(frame_index) |
         (gfx::resolve_sweep_pack(resolve_sweep_word(frame_index)) << gfx::k_resolve_sweep_shift);
}
bool sun_pass_tunable() noexcept { return shadow_sun_pass.get(); }
ResolveClassMode resolve_classes_tunable() noexcept { return resolve_classes.get(); }
bool resolve_class_fold_tunable() noexcept { return resolve_class_fold.get(); }
bool resolve_class_module_tunable() noexcept { return resolve_class_module.get(); }
ResolveClassMode resolve_classes_tunable(u64 frame_index) noexcept {
  const ResolveClassMode mode = resolve_classes.get();
  if (mode != ResolveClassMode::Cycle) return mode;
  return static_cast<ResolveClassMode>((frame_index / k_resolve_class_cycle_frames) % 3);
}
ResolveClassMeasure resolve_class_measure_tunables() noexcept {
  ResolveClassMeasure measure;
  measure.mask = static_cast<u32>(resolve_class_mask.get());
  measure.census = resolve_class_census.get();
  measure.wet_plain = resolve_class_wet_plain.get();
  return measure;
}
u32 resolve_stop_tunable(u64 frame_index) noexcept {
  const u32 choice = static_cast<u32>(resolve_stop_after.get());
  if (choice < gfx::k_resolve_stops) return choice;
  return static_cast<u32>(frame_index % gfx::k_resolve_stops);
}
ShadowRayRule shadow_ray_rule(u64 frame_index, f32 opaque_coverage) noexcept {
  ShadowRayRule rule;
  rule.opaque = shadow_opaque_rays.get();
  rule.opaque_coverage = opaque_coverage;
  if (!shadow_sweep.get()) return rule;
  const u32 index = static_cast<u32>((frame_index / gfx::k_resolve_stops) % k_shadow_sweeps);
  switch (index) {
    case 1:
      rule = ShadowRayRule{};
      rule.opaque = true;
      break;
    case 2:
      rule = ShadowRayRule{};
      rule.opaque_coverage = 0.5f;
      break;
    case 3:
      rule = ShadowRayRule{};
      rule.opaque_coverage = 0.3f;
      break;
    case 4:
      rule = ShadowRayRule{};
      rule.opaque_coverage = 0.2f;
      break;
    case 5: rule.count = true; break;
    default: break;  // the frame as set
  }
  rule.index = index;
  return rule;
}
bool normal_filter_tunable() noexcept { return material_normal_filter.get(); }
f32 shadow_rest_texels_tunable() noexcept { return static_cast<f32>(shadow_rest_texels.get()); }
bool shadow_hybrid_fit_tunable() noexcept { return shadow_hybrid_fit.get(); }
bool shadow_cascade_volume_tunable() noexcept { return shadow_cascade_volume.get(); }
bool shadow_sweep_ground_tunable() noexcept { return shadow_sweep_ground.get(); }

DisplayLevels display_levels(const RenderSettings& settings) {
  DisplayLevels out;
  const auto pick = [](f32 setting, f64 tunable, f32 reported, f32 fallback, f32& value,
                       const char*& source) {
    if (setting > 0.0f) {
      value = setting;
      source = "setting";
    } else if (tunable > 0.0) {
      value = static_cast<f32>(tunable);
      source = "tunable";
    } else if (reported > 0.0f) {
      value = reported;
      source = "display";
    } else {
      value = fallback;
      source = "default";
    }
  };
  pick(settings.peak_nits, display_peak.get(), settings.display_peak_nits, gfx::k_default_peak_nits,
       out.peak_nits, out.peak_source);
  pick(settings.paper_white_nits, display_paper_white.get(), settings.display_paper_white_nits,
       gfx::k_default_paper_white_nits, out.paper_white_nits, out.paper_white_source);
  return out;
}

// The order here is the order the decisions depend on each other in, and changing it changes
// pictures: the mesh-shader fallback decides which path runs, the path decides whether shadows
// can be traced at all, and shadows decide whether two-pass occlusion culling may run (the
// acceleration structures are built from one visible list, and pass 2's survivors are in a
// second one). Everything after that only ever forces a switch *on*, never off.
void authored_rules(const RenderSettings& settings, u32 height, f32 fov_y,
                    AuthoredStreaming& out) noexcept {
  const f32 tan_half = std::tan(0.5f * fov_y);
  if (height > 0 && tan_half > 0.0f) out.proj_scale = static_cast<f32>(height) * 0.5f / tan_half;
  out.threshold_px = settings.lod_px;
  out.foliage_px =
      settings.foliage_px >= 0.0f ? settings.foliage_px : static_cast<f32>(lod_foliage_px.get());
  const f32 fade = settings.lod_fade >= 0.0f ? settings.lod_fade : static_cast<f32>(lod_fade.get());
  out.fade = fade > 0.5f ? 0.5f : fade;
  out.far_forest = settings.far_forest;
  // A form sways only where the trees do (renderer.md, "Streamed trees sway"), and a streamed
  // (paged) scene's never do.
  out.sway_m =
      settings.flora_motion && !settings.stream && flora_motion_tunable() && flora_tail_tunable()
          ? flora_sway_m_tunable()
          : 0.0f;
}

namespace {

// **Whose white the frame is balanced to** (R391, R400; renderer.md, "White balance"): the run's
// where it names one, `off` included, with the run's degree; otherwise the scene's with the
// scene's; otherwise none. The degree always comes from whoever named the white, so a run's white
// is never drawn at a scene's degree nor the other way round.
void resolve_white(RasterMode raster, const SceneData* data, ResolvedSettings& out) {
  static_assert(
      static_cast<u8>(scene::SkyWhite::None) == static_cast<u8>(gfx::DisplayWhite::Off) &&
          static_cast<u8>(scene::SkyWhite::Sky) == static_cast<u8>(gfx::DisplayWhite::Sky) &&
          static_cast<u8>(scene::SkyWhite::D50) == static_cast<u8>(gfx::DisplayWhite::D50) &&
          static_cast<u8>(scene::SkyWhite::D55) == static_cast<u8>(gfx::DisplayWhite::D55) &&
          static_cast<u8>(scene::SkyWhite::D65) == static_cast<u8>(gfx::DisplayWhite::D65) &&
          static_cast<u8>(scene::SkyWhite::A) == static_cast<u8>(gfx::DisplayWhite::A),
      "a scene's white is gfx::DisplayWhite's, by number");
  out.white_degree = static_cast<f32>(display_white_degree.get());
  if (raster == RasterMode::Direct) return;  // no frame passes to carry it
  if (const RunWhite run = display_white.get(); run != RunWhite::Scene) {
    out.white = static_cast<gfx::DisplayWhite>(run);
    return;
  }
  if (data == nullptr || !data->sky.has_value() || data->sky->white == scene::SkyWhite::None)
    return;
  out.white = static_cast<gfx::DisplayWhite>(data->sky->white);
  out.white_degree = data->sky->white_degree;
  out.white_by_scene = true;
}

// R162: why `renderer.shadow.sun_alternate` is refused under `out`; null where it stands.
const char* sun_alternate_refused(const ResolvedSettings& out, RasterMode raster) noexcept {
  if (!out.shadows || raster == RasterMode::Direct) return "the resolve traces no sun ray";
  if (!shadow_sun_pass.get()) return "renderer.shadow.sun_pass is off";
  if (out.accumulation == Accumulation::Mean)
    return "renderer.reconstruction.accumulation is mean, the reference: it has every ray";
  if (out.accumulation != Accumulation::On)
    return "the accumulation is off, or a named provider stands in its place";
  if (out.accumulation_light_moments > 0.0f)
    return "renderer.reconstruction.light_moments is on, and reads a carried answer as change";
  return nullptr;
}

// R564: why `renderer.gi.split` is refused under `out`, and the bounce drawn in its one pass; null
// where it stands. A rule of who asks for a young ray that gi_split.slang does not implement is
// refused here too, by a line of its own: today there is one rule, shared by both forms
// (gi_update.slang, `gi_young_asks`).
const char* gi_split_refused(const ResolvedSettings& out) noexcept {
  if (out.gi_mode != GiMode::Bounce)
    return "renderer.gi.mode is not bounce, so no hit brings light back";
  if (out.gi_rays_per_frame > gfx::k_gi_split_max_rays)
    return "renderer.gi.rays_per_frame is over 4193216, more hits than one dispatch may light";
  if (out.gi_shell_rays > gfx::k_gi_split_max_shell)
    return "renderer.gi.shell_rays is over 65536, more than a hit's record can number";
  return nullptr;
}

// **Whether the frame has a look, and whose numbers** (R472; renderer.md, "The look"): none where
// the run says `off` or the path has no linear image to encode from; the scene's where it names one;
// the default numbers where the run says `on` over a scene that names none. Numbers that make no
// curve were refused with the file, and here, where data came another way, they are no look.
void resolve_look(RasterMode raster, const SceneData* data, ResolvedSettings& out) {
  const RunLook run = display_look.get();
  if (raster == RasterMode::Direct || run == RunLook::Off) return;
  const bool named = data != nullptr && data->sky.has_value() && data->sky->look.has_value();
  if (!named && run != RunLook::On) return;
  const gfx::LookNumbers numbers = named ? look_numbers(*data->sky->look) : gfx::LookNumbers{};
  if (const char* refusal = gfx::look_refusal(numbers); refusal != nullptr) {
    ENGINE_LOG_WARN(log_renderer, "look refused", log::field("reason", refusal));
    return;
  }
  out.look = true;
  out.look_numbers = numbers;
}

}  // namespace

// What `resolve_settings` gives these with the accumulation on, from the same tunables; the case
// "accumulation switch: on is what a load that asked resolves to" holds the two together.
void accumulation_on(ResolvedSettings& resolved) noexcept {
  if (resolved.direct || resolved.reconstruction_provider[0] != '\0') return;
  resolved.accumulation = Accumulation::On;
  resolved.reconstruction_inputs = true;
  resolved.reconstruction_phases = static_cast<u32>(reconstruction_phases.get());
  resolved.accumulation_fade_turn = reconstruction_fade_turn.get();
  resolved.sun_alternate = shadow_sun_alternate.get() &&
                           sun_alternate_refused(resolved, resolved.settings.raster) == nullptr;
}

void resolve_settings(const RenderSettings& requested, const gfx::DeviceFeatures& features,
                      const SceneData* scene, ResolvedSettings& out, const PairAccount* account) {
  out = ResolvedSettings{};
  RenderSettings s = requested;
  if (s.foliage_px < 0.0f) s.foliage_px = static_cast<f32>(lod_foliage_px.get());
  if (s.lod_fade < 0.0f) s.lod_fade = static_cast<f32>(lod_fade.get());
  if (s.lod_fade > 0.5f) s.lod_fade = 0.5f;
  if (!s.cull && s.raster == RasterMode::Auto) s.raster = RasterMode::Hardware;
  if (!features.mesh_shader && (s.raster == RasterMode::Direct ||
                                s.raster == RasterMode::Hardware || s.raster == RasterMode::Auto)) {
    s.raster = RasterMode::Vertex;  // the baseline tier
  }
  // **A scene whose instances come and go between frames** — a streamed world's — is traced and
  // has the deformed-vertex pool since 2026-10-12: a block of the tail writes its own slots of the
  // chain's per-instance tables, and the pool's per-frame suballocation walks the visible list,
  // which a hole never reaches (GpuScene, renderer.md "Instances that come and go"); since
  // 2026-10-18 its loaded instances may be skinned or morphed, since the deform table is laid out
  // for them once and their slots never move. What it still has not is a deformed *tail*:
  // `--deform` deforms every instance and a tail instance has no entry in the pool's table, so it
  // is off with a warning; a skinned or morphed tail instance is refused by name when it is handed
  // over (`GpuScene::set_dynamic_instances`), and cluster templates are off below.
  const bool dynamic = scene != nullptr && scene->dynamic;
  if (dynamic && s.deform) {
    s.deform = false;
    ENGINE_LOG_WARN(log_renderer, "deformation off",
                    log::field("reason", "a scene whose instances come and go draws them rigid"));
  }
  // Final admission waits for GpuScene's terrain reservations. Compact records name only
  // eligible pairs; the per-frame capacity bounds the actual geometry index.
  if (account != nullptr) out.pairs = *account;
  const u32 index_limit = features.cluster_max_geometry_index;
  const bool index_known =
      account != nullptr && index_limit != 0 && features.cluster_acceleration_structure;
  const u32 index_views = view_count_of(s.views);
  out.direct = s.raster == RasterMode::Direct;
  out.vertex_path = s.raster == RasterMode::Vertex;
  out.ray_path = s.raster == RasterMode::RayTrace;
  out.trace_tie_scan = trace_tie_scan.get();  // R293: false is a wrong tie, for measurement
  out.trace_field_out = out.ray_path && trace_field_out.get();  // R321: measurement only
  // R226: the drawn-only entries by the mesh rasterizer, which the device must have.
  out.trace_raster_drawn_only =
      out.ray_path && features.mesh_shader && trace_raster_drawn_only_tunable();
  out.trace_tie_count = trace_tie_count.get();                  // R298: a measurement, off

  // Ray-traced shadows want the same per-frame structures --raster rt builds, so they need the
  // same device and the same cull output. The resolve is where they are shaded, which rules out
  // the direct path, and they are built from one visible list, which rules out the modes that
  // produce more than one: the software split's second list, and occlusion culling's second
  // pass.
  const bool shadow_device = features.cluster_acceleration_structure && features.ray_query;
  const bool shadow_mode = out.ray_path || s.raster == RasterMode::Hardware || out.vertex_path;
  const bool wants_rays = s.shadows == ShadowMode::RayTraced || s.shadows == ShadowMode::Auto ||
                          s.shadows == ShadowMode::Hybrid;
  out.shadows = wants_rays && shadow_device && shadow_mode;
  // **Cascaded shadow maps** are the baseline tier's shadow (04 §4.4, the 2026-09-23 direction
  // note). They are drawn by the cull pass and the rasterizers from the light and read by the
  // resolve, so they need a path that rasterizes the picture into the visibility buffer and
  // resolves it: hw (the mesh path, or the vertex path it fell back to) and vertex. The ray path
  // traces its picture and has its own shadows, and the direct, sw and auto paths are refused for
  // the reason rt is: `auto` resolves to maps exactly where it cannot trace.
  const bool map_mode = s.raster == RasterMode::Hardware || out.vertex_path;
  // **Rays near, maps far** (renderer.md, "Rays near, maps far"; R102): both, on a path that
  // rasterizes its picture and a device that traces. The ray path draws no maps, so the hybrid is
  // its rays alone; a device that cannot trace has the maps. Asked for only: `auto` stays the rays
  // where the device traces, because on the forest it was measured against the hybrid's frame cost
  // two to three times the rays' (the cascades it draws beside them), and the page says when that
  // changes.
  const bool hybrid_asked = s.shadows == ShadowMode::Hybrid;
  out.hybrid = hybrid_asked && out.shadows && map_mode;
  const bool maps_instead = (hybrid_asked || s.shadows == ShadowMode::Auto) && !out.shadows;
  out.csm = map_mode && (s.shadows == ShadowMode::Cascaded || out.hybrid || maps_instead);
  if (out.hybrid) {
    if (!(s.shadow_ray_distance_m >= 0.0f)) s.shadow_ray_distance_m = 0.0f;
    if (!(s.shadow_ray_band_m >= 0.0f)) s.shadow_ray_band_m = 0.0f;
  }
  // An explicit `rt` on a device that cannot trace is not a warning here: `check_availability`
  // refuses it, and the host prints the device's own verdict (`unavailable_reason`).
  if (s.shadows == ShadowMode::RayTraced && !out.shadows && shadow_device) {
    ENGINE_LOG_WARN(log_renderer, "ray-traced shadows off",
                    log::field("reason", "the direct, sw, and auto paths do not build them"));
  } else if (s.shadows == ShadowMode::Hybrid && !out.hybrid) {
    ENGINE_LOG_WARN(log_renderer, "shadows not hybrid",
                    log::field("reason", out.shadows ? "the ray path draws no maps: rays alone"
                                         : out.csm   ? "no cluster acceleration structures or "
                                                       "ray queries: maps alone"
                                                     : "the direct, sw, and auto paths draw "
                                                       "neither"));
  } else if (s.shadows == ShadowMode::Auto && out.csm && !out.hybrid) {
    ENGINE_LOG_INFO(log_renderer, "cascaded shadow maps instead of ray-traced shadows",
                    log::field("reason", dynamic ? "a scene whose instances come and go"
                                                 : "no cluster acceleration structures or ray "
                                                   "queries"));
  } else if (s.shadows == ShadowMode::Cascaded && !out.csm) {
    ENGINE_LOG_WARN(log_renderer, "cascaded shadow maps off",
                    log::field("reason", "the direct, sw, auto, and rt paths do not draw them"));
  }
  if (out.csm) {
    const u32 cascades = s.shadow_cascades;
    s.shadow_cascades = cascades < 1                            ? 1u
                        : cascades > gfx::k_max_shadow_cascades ? gfx::k_max_shadow_cascades
                                                                : cascades;
    // A power of two keeps the atlas's texel grid exact in the resolve's arithmetic; the size
    // is clamped to what one atlas row of four cascades can hold on any device.
    u32 map = 64;
    while (map < s.shadow_map && map < k_max_shadow_map)
      map <<= 1;
    if (map != s.shadow_map) {
      ENGINE_LOG_INFO(log_renderer, "shadow map size rounded", log::field("asked", s.shadow_map),
                      log::field("texels", map));
    }
    s.shadow_map = map;
    if (!(s.shadow_distance >= 0.0f)) s.shadow_distance = 0.0f;
    out.shadow_cascades = s.shadow_cascades;
    out.shadow_texel_error = static_cast<f32>(shadow_texel_error.get());
    out.shadow_texel_cover = static_cast<f32>(shadow_texel_cover.get());
    out.shadow_texel_lod =
        s.shadow_texel_lod && shadow_texel_lod.get() && out.shadow_texel_error > 0.0f;
    out.lamp_maps = resolve_lamp_maps(out.hybrid, out.shadow_cascades, s.shadow_map);  // R461
  }
  out.rt_chain = out.ray_path || out.shadows;
  // The opaque shadow proxy is the shadow rays' (R109): read once, here, so a scene bakes its
  // clusters' coverage when it is made and every frame of it reads the same threshold.
  out.shadow_opaque_coverage = out.shadows ? static_cast<f32>(shadow_opaque_coverage.get()) : 0.0f;
  // The proxy's table, baked at load, which the measurement sweep's proxy rules read too (R115).
  out.shadow_coverage_table =
      out.shadows && (out.shadow_opaque_coverage > 0.0f || shadow_sweep.get());
  // Opacity micromaps (R120), read once: a scene bakes them when it is made. Not under the opaque
  // proxy: it makes a cluster solid in the loop, and the traversal never hands the loop a
  // micromap's transparent micro-triangle to make solid.
  out.shadow_micromaps = out.rt_chain && features.cluster_acceleration_structure &&
                         features.opacity_micromap && shadow_micromaps.get() &&
                         out.shadow_opaque_coverage <= 0.0f;
  out.micromap_2state = out.shadow_micromaps && shadow_micromap_2state.get();
  out.micromap_level = static_cast<u32>(micromap_level.get());
  out.micromap_budget_bytes = static_cast<u64>(micromap_mib.get()) << 20;
  out.micromap_texels = static_cast<f32>(micromap_texels.get());
  out.micromap_store_min = static_cast<u64>(micromap_store_min.get());
  // Indirect light (R69): read once, here, so the cache is made at load and never in a frame. It
  // traces the shadow rays' query, so it needs them.
  out.gi_mode = out.shadows && !out.direct ? gi_mode.get() : GiMode::Off;
  out.gi_cache_bytes = static_cast<u64>(gi_cache_mib.get()) << 20;
  out.gi_cache_pad_bytes = static_cast<u64>(gi_cache_pad_mib.get()) << 20;
  out.motion_place = motion_place.get();
  out.gi_rays_per_frame = static_cast<u32>(gi_rays_per_frame.get());
  out.gi_cell_scale = static_cast<f32>(gi_cell_scale.get());
  out.gi_log = gi_log.get();
  out.gi_face_blend = gi_face_blend.get();
  out.gi_confident = static_cast<u32>(gi_confident.get());
  out.gi_evict_age = static_cast<u32>(gi_evict_age.get());
  out.gi_young_rays = gi_young_rays.get();
  out.gi_hit_fallback = gi_hit_fallback.get();
  // R586: only where a hit is shaded at all, and in the place of the fallback alone.
  out.gi_hit_sky_ray = out.gi_mode == GiMode::Bounce && out.gi_hit_fallback && gi_hit_sky_ray.get();
  out.gi_hit_coarse_start = out.gi_mode == GiMode::Bounce && gi_hit_coarse_start.get();  // R588
  out.gi_far_lift = static_cast<f32>(gi_far_lift.get());
  out.gi_reveal = gi_reveal.get();
  out.gi_spread = gi_spread.get();
  out.gi_memory = gi_memory.get();
  out.gi_guide = gi_guide.get();
  out.gi_crown_prior = gi_crown_prior.get();
  out.gi_show_level = static_cast<i32>(gi_show_level.get());
  out.gi_shell_m = static_cast<f32>(gi_shell_m.get());
  out.gi_shell_rays = static_cast<u32>(gi_shell_rays.get());
  out.gi_shell_refresh = static_cast<u32>(gi_shell_refresh.get());
  out.gi_diagnose = out.gi_mode != GiMode::Off ? static_cast<u32>(gi_diagnose.get()) : 0u;
  out.gi_hit_read_one = out.gi_mode != GiMode::Off && gi_hit_read_one.get();
  out.gi_resolve_read_one = out.gi_mode != GiMode::Off && gi_resolve_read_one_tunable();
  if (const char* refused = gi_resolve_read_one_refused(out.shadows)) {
    ENGINE_LOG_WARN(log_renderer, "the ambient not read by one probe a level",
                    log::field("switch", "renderer.gi.resolve_read_one"),
                    log::field("reason", refused));
  }
  out.gi_hit_two_levels = out.gi_mode != GiMode::Off && gi_hit_two_levels.get();
  // The accumulation reads the inputs, so it turns them on; neither on the direct path.
  // (`s`, the settings being resolved: `out.settings` is still the caller's until the end.)
  out.accumulation =
      s.raster != RasterMode::Direct ? reconstruction_accumulation.get() : Accumulation::Off;
  // The white balance (R391, R400): a frame pass, so not on the direct path either.
  resolve_white(s.raster, scene, out);
  // The glare (R473), a frame pass too.
  if (s.raster != RasterMode::Direct) {
    out.glare = display_glare.get();
    out.glare_surfaces = static_cast<u32>(display_glare_surfaces.get());
  }
  resolve_look(s.raster, scene, out);
  // A provider named outright (R159): `engine` is the accumulation; any other turns it off and the
  // inputs on, and the renderer finds it in the registry at load.
  std::memset(out.reconstruction_provider, 0, sizeof(out.reconstruction_provider));
  if (const std::string named = reconstruction_provider.get();
      !named.empty() && s.raster != RasterMode::Direct) {
    if (named == "engine") {
      if (out.accumulation == Accumulation::Off) out.accumulation = Accumulation::On;
    } else {
      std::memcpy(out.reconstruction_provider, named.data(),
                  named.size() < sizeof(out.reconstruction_provider)
                      ? named.size()
                      : sizeof(out.reconstruction_provider) - 1);
      out.accumulation = Accumulation::Off;
    }
  }
  out.reconstruction_inputs_asked =  // without the accumulation: `accumulation_off` (R495)
      (reconstruction_inputs.get() || out.reconstruction_provider[0] != '\0') &&
      s.raster != RasterMode::Direct;
  out.reconstruction_inputs =
      out.reconstruction_inputs_asked || out.accumulation != Accumulation::Off;
  // Whichever side the load draws: a switch in play asks too (R496).
  out.accumulation_reserve_bytes =
      static_cast<u64>(reconstruction_accumulation_reserve_mib.get()) << 20;
  // The edge filter (R478): a frame pass, and one frame's own picture alone — where frames are
  // sampled over time the word under a pixel is one offset's, and the picture is not. The inputs
  // by themselves are such a picture still, one frame at an offset.
  out.edge_filter = edge_filter.get() && s.raster != RasterMode::Direct &&
                    out.accumulation == Accumulation::Off && out.reconstruction_provider[0] == '\0';
  out.reconstruction_phases = out.accumulation != Accumulation::Off
                                  ? static_cast<u32>(reconstruction_phases.get())
                                  : k_sample_phases;
  out.accumulation_weight = static_cast<f32>(reconstruction_weight.get());
  out.accumulation_clip_still = static_cast<f32>(reconstruction_clip_still.get());
  out.accumulation_clip_moving = static_cast<f32>(reconstruction_clip_moving.get());
  out.accumulation_motion_match = static_cast<f32>(reconstruction_motion_match.get());
  out.accumulation_filter = static_cast<u32>(reconstruction_history_filter.get());
  out.accumulation_reactive_weight = static_cast<f32>(reconstruction_reactive_weight.get());
  out.accumulation_fade_turn =
      out.accumulation != Accumulation::Off && reconstruction_fade_turn.get();
  out.accumulation_layout_follow = reconstruction_layout_follow.get();
  out.accumulation_census = reconstruction_census.get();
  out.accumulation_light_follow = static_cast<u32>(reconstruction_light_follow.get());
  out.accumulation_light_margin = static_cast<f32>(reconstruction_light_margin.get());
  out.accumulation_light_moments = static_cast<f32>(reconstruction_light_moments.get());
  out.accumulation_witness_view = reconstruction_witness_view.get();
  out.accumulation_head_rows = static_cast<u32>(reconstruction_accumulate_head_rows.get());
  // R162: half the sun pass's rays, which only a blend can answer for. Refused with its reason, and
  // the frame is then the one the other switches give. `mean` is what a picture is held to, and a
  // pixel under the switch sees half the cycle's offsets; the second light witness restarts a pixel
  // whose sample strays two frames running, and a carried answer repeats every stray.
  if (shadow_sun_alternate.get()) {
    const char* refused = sun_alternate_refused(out, s.raster);
    out.sun_alternate = refused == nullptr;
    if (refused != nullptr) {
      ENGINE_LOG_WARN(log_renderer, "the sun's ray not on alternating pixels",
                      log::field("reason", refused));
    }
  }
  out.gi_shell_clip = gi_shell_clip.get();
  out.gi_shell_first = gi_shell_first.get();
  out.gi_tile_windows = gi_tile_windows.get();
  if (gi_split.get() && out.gi_mode != GiMode::Off) {
    const char* refused = gi_split_refused(out);
    out.gi_split = refused == nullptr;
    if (refused != nullptr) {
      ENGINE_LOG_WARN(log_renderer, "the bounce not in two passes", log::field("reason", refused));
    }
  }
  out.gi_preroll = static_cast<u32>(gi_preroll.get());
  out.gi_cut_m = static_cast<f32>(gi_cut_m.get());
  // More than one view needs the cull pass: every view's draw reads its own run of the visible
  // list, and there is no run without one. The direct path draws one view and one only, because
  // it writes color rather than a visibility buffer and has nowhere to put a second rectangle.
  out.view_count = view_count_of(s.views);
  if (out.direct && s.views != ViewLayout::Single) {
    s.views = ViewLayout::Single;
    out.view_count = 1;
    ENGINE_LOG_WARN(
        log_renderer, "one view only on the direct path",
        log::field("reason", "it draws straight to color and has no visibility buffer"));
  }
  if (s.views != ViewLayout::Single && !s.cull) {
    s.cull = true;
    ENGINE_LOG_WARN(log_renderer, "culling forced on with more than one view");
  }
  out.occlusion = s.occlusion && s.cull && !out.shadows &&
                  (s.raster == RasterMode::Hardware || out.vertex_path);
  if (out.shadows && s.occlusion && !out.ray_path) {
    ENGINE_LOG_INFO(log_renderer, "two-pass occlusion culling off with ray-traced shadows",
                    log::field("reason", "the structures are built from one visible list"));
  }
  if (out.rt_chain && !s.cull) {
    s.cull = true;  // the ray tracing geometry is built from the cull output
    ENGINE_LOG_WARN(log_renderer, "culling forced on", log::field("raster", raster_name(s.raster)),
                    log::field("shadows", out.shadows));
  }
  if (out.csm && !s.cull) {
    s.cull = true;  // every cascade is the cull pass's output, run from the light
    ENGINE_LOG_WARN(log_renderer, "culling forced on with cascaded shadow maps");
  }
  // The deformed-vertex pool pass runs when the settings deform every instance *or* when the
  // scene has a skinned one, and those are the same pass: skinning is `deform.slang`'s third
  // kind, not a path beside it. Deciding it here rather than at each use is what keeps
  // renderer.md's "every device- and scene-driven override lives in one function" true.
  // **A moving terrain is a deformed one** (renderer.md, "The dunes in time-lapse"): a terrain
  // whose ground provider moves with game time (the dunes; `terrain_moves`, from the registry)
  // under a time-lapse draws its heights out of the pool, blended between two evaluated fields.
  // A scene whose instances come and go has them too since 2026-10-12: the levels are its load's
  // prefix and the tail's blocks follow them. A rate that may change while
  // it runs (`time_rate_live`) needs the levels at zero too; a scene that cannot have them is only
  // warned about when something asked for motion now.
  // **The world's tiles** (renderer.md, "The ground from the world's tiles") are terrain levels
  // too: asked for by the settings or by the scene's `world` block, they need the levels at any
  // rate, and they take the rings' place.
  const bool tiles_asked =
      s.terrain_tiles || (scene != nullptr && scene->world.enabled && scene->world.ground);
  const bool millimetres = scene != nullptr && terrain_has_millimetres(scene->terrain);
  // Streamed terrain is a layout, independent of time (ADR-0057). The native source and its
  // supported filters are checked when MovingGround builds the layout through the registry.
  out.terrain_levels = scene != nullptr && scene->terrain.enabled && scene->terrain_mesh != ~0u &&
                       ((tiles_asked && millimetres) ||
                        (terrain_moves(scene->terrain) && (s.time_rate > 0.0 || s.terrain_rings ||
                                                           s.time_rate_live || tiles_asked)));
  // The rings and the tiles are more meshes in the scene, laid out once beside its own: not for a
  // streamed scene, whose clusters live in pages, and not with cluster templates, which are built
  // once per mesh from a rest pose a slot does not have.
  const bool paged = s.stream && scene != nullptr && scene->paged();
  // **The world's tiles go wherever the camera does, so their ground must be right there**
  // (ADR-0053; renderer.md, "The ground from the world's tiles"): a provider that says its heights
  // are right wherever a cell reaches (`scene_gen::k_ground_millimetres`, the dunes). The waves
  // are the stand-in ground of a scene that names no generator, float arithmetic of absolute
  // metres drawn as the scene's grid round the origin, and are refused here rather than given
  // millimetre entries (scene_gen.md, "Far from the origin", says why that is the line).
  out.terrain_tiles = out.terrain_levels && tiles_asked && !paged && millimetres;
  if (tiles_asked && !out.terrain_tiles && scene != nullptr) {
    ENGINE_LOG_WARN(
        log_renderer, "the ground is not drawn from the world's tiles",
        log::field("reason", paged          ? "a scene streamed in pages"
                             : !millimetres ? "its terrain's ground provider has no millimetre "
                                              "entries: a tile past 16 km would stand on the "
                                              "heights of a float32 metre"
                                            : "the scene has no terrain mesh"));
  }
  out.terrain_rings = out.terrain_levels && s.terrain_rings && !paged && !out.terrain_tiles &&
                      terrain_has_rings(scene->terrain);
  if (s.terrain_rings && out.terrain_tiles) {
    s.terrain_rings = false;
    ENGINE_LOG_WARN(log_renderer, "terrain rings ignored",
                    log::field("reason", "the ground is drawn from the world's tiles"));
  }
  if ((out.terrain_rings || out.terrain_tiles) && s.rt_templates) {
    s.rt_templates = false;
    ENGINE_LOG_WARN(log_renderer, out.terrain_tiles
                                      ? "cluster templates ignored with world tiles"
                                      : "cluster templates ignored with terrain rings");
  }
  // **Trees sway** (renderer.md, "The flora stage"): a scene whose meshes carry the motion contract
  // draws them through the pool's flora stage — unless streaming was asked for, which indexes the
  // vertices by page and wins, since asking for it is deliberate and swaying is the default.
  bool any_motion = false;
  if (scene != nullptr) {
    for (const SourceMesh& source : scene->sources)
      any_motion = any_motion || source.has_motion();
  }
  out.flora_motion = any_motion && s.flora_motion && flora_motion_tunable() && !s.stream;
  if (any_motion && s.flora_motion && s.stream) {
    ENGINE_LOG_WARN(log_renderer, "trees drawn rigid",
                    log::field("reason", "a streamed scene indexes its vertices by page"));
  }
  // **Water moves too** (S100; water.md, "The mesh"): a body with a depth map and a wind — a closed
  // body's own, an open body's or its tide — is lifted by the pool's water stage, so its scene has
  // the pass whatever else it holds. (Until 2026-11-09 only a scene that already deformed something
  // else lifted its water: the swash scene's windy basin stood flat, its GPU case failing.) The
  // GPU scene decides body by body from the run-up the wind makes; a body this counts that comes
  // out with none costs the pass's buffers and no record.
  bool lifts_water = false;
  if (scene != nullptr && !s.stream) {
    for (const SceneMeshInfo& info : scene->mesh_info) {
      if (!info.water.has_value() || info.water->channel) continue;
      // W192: a body drawn from a live state stands on the pool whatever its wind.
      lifts_water = lifts_water || info.water->body.shape.grid.has_value();
      if (info.water->depth.size < 2) continue;
      const auto& body = info.water->body;
      lifts_water = lifts_water || body.wind_m_s > 0.0f ||
                    (body.open && (info.water->wind_m_s > 0.0f || body.tide_m > 0.0f ||
                                   info.water->swell_train_m > 0.0f));  // W136-3: own or sky's
    }
  }
  out.deform_pass = s.deform || out.terrain_levels || out.flora_motion || lifts_water ||
                    (scene != nullptr && (scene->skinned() || scene->morphed()));
  if (out.deform_pass && !s.cull) {
    s.cull = true;  // the pool pass walks the cull's visible list, which is the point
    ENGINE_LOG_WARN(log_renderer, "culling forced on with a deformed scene");
  }
  if (s.rt_templates && !out.rt_chain) {
    s.rt_templates = false;
    ENGINE_LOG_WARN(log_renderer, "cluster templates ignored without ray tracing");
  }
  // Cluster templates are built once from the load's clusters; a tail's blocks are not laid out
  // with them yet, so a scene whose instances come and go builds its clusters' structures from the
  // records every frame (renderer.md, "Instances that come and go").
  if (s.rt_templates && dynamic) {
    s.rt_templates = false;
    ENGINE_LOG_WARN(log_renderer, "cluster templates ignored",
                    log::field("reason", "a scene whose instances come and go"));
  }
  if (scene != nullptr) {
    if (scene->instances.size() > 1 && !s.cull) {
      s.cull = true;  // a scene draws through the cull pass; there is no direct draw of one
      ENGINE_LOG_WARN(log_renderer, "culling forced on with more than one instance");
    }
    // A mesh laid out in streaming pages is ordered coarse to fine, so its leaves are the *last*
    // clusters rather than the first and the direct draw's "clusters 0..leaf_count" would draw
    // the root. The cull pass tests every cluster on its own and does not care which end they
    // are at.
    if (!s.cull && !scene->lod.lod.empty() && scene->lod.lod[0].level != 0) {
      s.cull = true;
      ENGINE_LOG_WARN(log_renderer, "culling forced on for a paged mesh: its leaves are not first");
    }
  }
  // ---- geometry streaming (04 §4.3 step 3, §4.9) ----------------------------------------------
  //
  // Streaming is refused rather than half-applied, and each of the four refusals is a statement
  // about what the cut means. Without a page table there is nothing to stream. Without the cull
  // pass there is no cut, and the drawing rule's fallback clause *is* the cut. A **deformed or
  // skinned** instance reads the deformed-vertex pool at a scene-wide vertex index, and a streamed
  // scene's vertices live at slot-relative ones, so the two index spaces disagree — joining them is
  // a change to the pool's allocation, which is E25's open suballocation item and not this one.
  // And **cluster templates** are built once at load from every cluster's float positions, which a
  // streamed scene does not hold: a template has to be built when its page arrives and dropped when
  // it leaves, which is a second residency problem with its own budget.
  if (s.stream) {
    const char* refused = nullptr;
    if (scene != nullptr && !scene->paged()) {
      refused = "the scene carries no page table; load it with SceneDesc::stream";
    } else if (out.deform_pass) {
      refused = "a deformed or skinned instance indexes the vertex pool scene-wide";
    }
    if (refused != nullptr) {
      s.stream = false;
      ENGINE_LOG_WARN(log_renderer, "geometry streaming off", log::field("reason", refused));
    } else {
      if (!s.cull) {
        s.cull = true;
        ENGINE_LOG_WARN(log_renderer, "culling forced on with geometry streaming",
                        log::field("reason", "the drawing rule falls back to the LOD cut"));
      }
      if (s.rt_templates) {
        s.rt_templates = false;
        ENGINE_LOG_WARN(
            log_renderer, "cluster templates off with geometry streaming",
            log::field("reason", "a template is built from a page's positions when it arrives"));
      }
    }
  }
  out.stream = s.stream;
  // **No cull pass, no cross-fade.** The fade's table is the cull pass's output (renderer.md, "The
  // cross-fade"), and a frame drawn with culling off — one mesh, every cluster — has no cut to
  // fade between. Left on, its masked readers were handed a table nothing had written and kept no
  // pixel: the masked quad of alpha_mask_tests.cpp, once an import carried coverage errors (T147).
  // Here, after the last rule that can force the pass on.
  if (!s.cull) s.lod_fade = 0.0f;
  // **Shadow casters.** The cone test drops a cluster that faces away from the *camera*, and the
  // shadow rays trace what the cull pass kept, so without this a card seen from behind casts no
  // shadow and a lit box seen from its dark side loses part of its own (docs/subsystems/
  // geometry.md, "Normal cones"). The pass keeps those clusters instead, in a run no rasterizer
  // reads, and the chain builds them non-opaque so the primary rays pass through them. Only where
  // it means something: shadows traced, the cone test on, and build records rather than template
  // instantiations — an instantiated cluster takes its flags from its template, which is opaque,
  // so a caster could not be kept out of a primary ray. Templates are for deforming meshes, whose
  // instances are never cone-tested at all, so what they give up is a rigid instance's casters.
  out.casters = out.shadows && s.cone && s.shadow_casters && !s.rt_templates;
  // Drawn and caster entries partition each view's pairs. Past the compact bound, drop
  // casters first; the capacity counts any remaining drops without refusing the scene.
  if (out.casters && index_known) {
    const u64 caster_index =
        rt_max_geometry_index(out.pairs.frame_pairs(out.ray_path), index_views, true);
    if (caster_index > index_limit) {
      out.caster_index_fallback = true;
      out.casters = false;
      s.shadow_casters = false;
      ENGINE_LOG_WARN(log_renderer, "shadow casters off",
                      log::field("reason",
                                 "the scene's pairs in every view need more cluster "
                                 "geometry indices than the device has"),
                      log::field("pairs", scene->pair_count), log::field("views", index_views),
                      log::field("geometry_index", caster_index),
                      log::field("device_limit", index_limit));
    }
  }
  // **The casters in structures of their own** (R140; renderer.md, "The casters in instances of
  // their own"): only where there are casters to put there.
  out.caster_instances = out.casters && rt_caster_instances.get();
  // G269's coarser caster needs a radius, the ray path and those records. A run that asks for it
  // without one of them casts the drawn blades with no other sign, so it is said here.
  if (sward_caster_error_m_tunable() > 0.0f &&
      !(sward_caster_m_tunable() > 0.0f && out.ray_path && out.caster_instances))
    ENGINE_LOG_WARN(log_renderer, "renderer.sward.caster_error_m off, the drawn blades cast",
                    log::field("reason", "it needs renderer.sward.caster_m above 0, --raster rt "
                                         "and renderer.rt.caster_instances"));
  // **Static structures for rigid forms** (renderer.md, "Static structures for rigid forms"). A
  // streamed world's ring-1-and-beyond forms are rigid and, drawn at their frontier, a fixed cut:
  // their structures are built once and referenced per instance, and the frame builds the rest.
  // It needs the cut (a form's frontier is a cut the cull selects), and build records, since a
  // template instantiation is the per-frame path for a deforming mesh.
  // **The caster horizon**: the cascades' bound for the rays' casters, when there is one.
  // **The hybrid's casters end where its rays do** (R102): a surface past the ray distance and the
  // band asks the maps, so a caster farther than that from the eye is in no structure. A caster
  // nearer can still be met by a ray from a near receiver, which is the horizon's one approximation
  // (renderer.md, "Rays near, maps far").
  const bool distance_horizon =
      (s.rt_caster_horizon || rt_caster_horizon_tunable()) && s.shadow_distance > 0.0f;
  out.caster_horizon = out.casters && (distance_horizon || out.hybrid);
  if (out.caster_horizon) {
    f32 horizon = distance_horizon ? s.shadow_distance : 0.0f;
    if (out.hybrid) {
      // Never 0, which the cull reads as no horizon: a hybrid whose rays reach nowhere keeps none.
      const f32 reach = std::max(s.shadow_ray_distance_m + s.shadow_ray_band_m, 1.0e-3f);
      horizon = horizon > 0.0f ? std::min(horizon, reach) : reach;
    }
    out.caster_horizon_m = horizon;
  }
  out.static_forms = out.rt_chain && s.cull && s.rt_static_forms && rt_static_forms_tunable() &&
                     !s.rt_templates && !out.stream;
  out.kept_unlisted = out.ray_path && out.static_forms && cull_kept_unlisted.get();  // R435
  // **A morphed mesh is not streamed**, and the reason is said out loud rather than discovered as
  // a wrong picture. A page's payload is the cluster's positions, attributes, triangles and
  // bindings; the morph stream is keyed by cluster too, but its slice directory indexes a
  // scene-wide delta array whose offsets a page copy would have to patch the way it patches
  // `ClusterDesc::vertex_offset`. That is the same work and belongs with it. Until then the whole
  // stream is resident (`ClusterFileReader`'s resident list says so), and a scene that asks for
  // both gets the one that draws the right picture.
  if (out.stream && scene != nullptr && scene->morphed()) {
    out.stream = false;
    ENGINE_LOG_WARN(log_renderer, "streaming refused",
                    log::field("reason", "the scene has morph channels, which are not paged yet"));
  }
  // **The vertex path draws a culled cut indexed** (cluster_vertex_indexed.slang): one draw of the
  // cut's own triangles, whose indices let the vertex cache share a cluster's vertices. Its
  // fragment stage reads SV_PrimitiveID, which a vertex pipeline only has with geometryShader, and
  // an index carries the visible slot above the local vertex, which past 65,536 clusters in a run
  // needs fullDrawIndexUint32. Without either, or without the cull pass to allocate from, the path
  // draws every cluster's whole capacity instead — the same picture, one vertex invocation per
  // corner of every triangle it could hold (gfx.md, "Baseline tier").
  out.vertex_indexed =
      out.vertex_path && s.cull && features.geometry_shader && features.full_draw_index_uint32;
  out.settings = s;
  out.settings.stream = out.stream;
}

u64 rt_max_geometry_index(u64 pair_count, u32 views, bool casters) noexcept {
  const u64 drawn = pair_count * (views > 0 ? views : 1u);
  if (drawn == 0) return 0;
  (void)casters;  // drawn and caster entries partition the same pairs
  return drawn - 1;
}

u32 flora_tail_device_budget_mib(u64 device_local_bytes) noexcept {
  const u64 share = device_local_bytes / k_flora_tail_device_share / (u64{1} << 20);
  if (share < k_flora_tail_floor_mib) return k_flora_tail_floor_mib;
  if (share > k_flora_tail_ceiling_mib) return k_flora_tail_ceiling_mib;
  return static_cast<u32>(share);
}

FloraTailBudget resolve_flora_tail_budget(u32 tunable_mib, u64 device_local_bytes) noexcept {
  if (tunable_mib != 0) return {tunable_mib, false};
  return {flora_tail_device_budget_mib(device_local_bytes), true};
}

RenderAvailability check_availability(const ResolvedSettings& resolved,
                                      const gfx::DeviceFeatures& features) noexcept {
  if (!features.buffer_int64_atomics) return RenderAvailability::NoVisibilityBuffer;
  // An explicit request the device cannot meet is refused rather than dropped. `--raster rt`
  // always was; `--shadows rt` is too, because a picture without the shadows somebody asked for
  // reads as a shadowing bug, and the adapter report already says the device cannot trace. `auto`
  // is the request that degrades quietly. The same flag on a *path* that builds no structures
  // (direct, sw, auto) is a settings conflict rather than a device one, and stays a warning in
  // `resolve_settings`.
  const bool can_trace = features.cluster_acceleration_structure && features.ray_query;
  if (!can_trace && (resolved.ray_path || resolved.settings.shadows == ShadowMode::RayTraced)) {
    return RenderAvailability::NoAccelerationStructures;
  }
  return RenderAvailability::Ok;
}

std::string unavailable_reason(RenderAvailability availability, const gfx::Device& device) {
  std::string text(device.adapter().name);
  if (availability == RenderAvailability::NoAccelerationStructures) {
    const std::string sentence = gfx::ray_tracing_degradation(device.caps());
    if (!sentence.empty()) return text + " cannot trace rays: " + sentence;
  }
  return text + " " + availability_message(availability);
}

const char* availability_message(RenderAvailability availability) noexcept {
  switch (availability) {
    case RenderAvailability::Ok: return "";
    case RenderAvailability::NoVisibilityBuffer: return "has no 64-bit buffer atomics";
    case RenderAvailability::NoAccelerationStructures:
      return "has no cluster acceleration structures or ray queries";
  }
  return "";
}

}  // namespace engine::renderer
